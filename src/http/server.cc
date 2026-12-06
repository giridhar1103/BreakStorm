#include "http/server.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <exception>

namespace bs::http {

namespace {

thread_local int tl_worker = -1;

constexpr size_t kReadChunk = 16 * 1024;
constexpr size_t kMaxPendingOut = 8 * 1024 * 1024;

int64_t now_s() {
  using namespace std::chrono;
  return duration_cast<seconds>(steady_clock::now().time_since_epoch()).count();
}

int make_listener(const std::string& host, uint16_t port, int backlog, uint16_t* bound, std::string* err) {
  int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    *err = std::string("socket: ") + std::strerror(errno);
    return -1;
  }
  int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  if (::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one) < 0) {
    *err = std::string("SO_REUSEPORT: ") + std::strerror(errno);
    ::close(fd);
    return -1;
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
    *err = "bad listen address: " + host;
    ::close(fd);
    return -1;
  }
  if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) {
    *err = std::string("bind: ") + std::strerror(errno);
    ::close(fd);
    return -1;
  }
  if (::listen(fd, backlog) < 0) {
    *err = std::string("listen: ") + std::strerror(errno);
    ::close(fd);
    return -1;
  }
  socklen_t len = sizeof addr;
  ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
  *bound = ntohs(addr.sin_port);
  return fd;
}

}  // namespace

struct Conn {
  int fd = -1;
  uint64_t gen = 0;
  bool waiting = false;        // a deferred response is outstanding
  bool deferred_keep = true;   // keep-alive flag of the deferred request
  bool has_early = false;      // send() ran before the handler returned
  Response early;
  std::string in;
  size_t in_off = 0;
  std::string out;
  size_t out_off = 0;
  bool want_write = false;
  bool close_after_write = false;
  int64_t last_active = 0;
};

struct Server::Worker {
  int index = 0;
  int listen_fd = -1;
  int epoll_fd = -1;
  int wake_fd = -1;
  uint64_t next_gen = 1;
  std::unique_ptr<Loop> loop;
  std::vector<std::unique_ptr<Conn>> conns;  // indexed by fd

  // Set while a handler runs so defer() knows which connection it is for.
  Conn* current = nullptr;
  bool deferred = false;

  // Connection plumbing, bound in run_worker and reused by complete().
  std::function<void(Conn*)> close_conn;
  std::function<bool(Conn*)> flush;
  std::function<void(Conn*)> process;
};

namespace {
thread_local Server* tl_server = nullptr;
}

Responder defer() {
  Responder r;
  Server* s = tl_server;
  int wi = tl_worker;
  if (!s || wi < 0) return r;
  auto& w = *s->workers_[static_cast<size_t>(wi)];
  if (!w.current) return r;
  w.deferred = true;
  w.current->waiting = true;
  r.server_ = s;
  r.worker_ = wi;
  r.fd_ = w.current->fd;
  r.gen_ = w.current->gen;
  return r;
}

void Responder::send(Response resp) const {
  if (server_) server_->complete(worker_, fd_, gen_, std::move(resp));
}

Loop& Server::loop(int i) { return *workers_[static_cast<size_t>(i)]->loop; }

void Server::complete(int worker, int fd, uint64_t gen, Response resp) {
  Worker& w = *workers_[static_cast<size_t>(worker)];
  if (fd < 0 || static_cast<size_t>(fd) >= w.conns.size() || !w.conns[fd]) return;
  Conn* c = w.conns[fd].get();
  if (c->gen != gen || !c->waiting) return;  // client went away, fd reused
  if (w.current == c) {
    // Still inside the handler that deferred; process() picks this up.
    c->early = std::move(resp);
    c->has_early = true;
    return;
  }
  c->waiting = false;
  serialize(resp, c->deferred_keep, c->out);
  if (!c->deferred_keep) c->close_after_write = true;
  if (!w.flush(c)) return;
  w.process(c);
  if (!c->out.empty()) w.flush(c);
}

Server::Server(ServerOptions opts, Handler handler) : opts_(std::move(opts)), handler_(std::move(handler)) {}

Server::~Server() {
  stop();
  wait();
  for (auto& w : workers_) {
    if (w->listen_fd >= 0) ::close(w->listen_fd);
    if (w->epoll_fd >= 0) ::close(w->epoll_fd);
    if (w->wake_fd >= 0) ::close(w->wake_fd);
  }
}

int Server::current_worker() { return tl_worker; }

bool Server::start(std::string* err) {
  std::string scratch;
  if (!err) err = &scratch;
  int n = opts_.threads < 1 ? 1 : opts_.threads;
  uint16_t port = opts_.port;
  for (int i = 0; i < n; ++i) {
    auto w = std::make_unique<Worker>();
    w->index = i;
    uint16_t bound = 0;
    w->listen_fd = make_listener(opts_.host, port, opts_.backlog, &bound, err);
    if (w->listen_fd < 0) return false;
    port = bound;  // later workers share the port the first one got
    w->epoll_fd = ::epoll_create1(EPOLL_CLOEXEC);
    w->wake_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (w->epoll_fd < 0 || w->wake_fd < 0) {
      *err = std::string("epoll/eventfd: ") + std::strerror(errno);
      return false;
    }
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = w->listen_fd;
    ::epoll_ctl(w->epoll_fd, EPOLL_CTL_ADD, w->listen_fd, &ev);
    ev.data.fd = w->wake_fd;
    ::epoll_ctl(w->epoll_fd, EPOLL_CTL_ADD, w->wake_fd, &ev);
    w->loop = std::make_unique<Loop>(w->epoll_fd, w->wake_fd);
    workers_.push_back(std::move(w));
  }
  bound_port_ = port;
  running_.store(true);
  for (auto& w : workers_) {
    threads_.emplace_back([this, wp = w.get()] { run_worker(*wp); });
  }
  return true;
}

void Server::stop() {
  if (!running_.exchange(false)) return;
  for (auto& w : workers_) {
    uint64_t one = 1;
    ssize_t r = ::write(w->wake_fd, &one, sizeof one);
    (void)r;
  }
}

void Server::wait() {
  for (auto& t : threads_) {
    if (t.joinable()) t.join();
  }
  threads_.clear();
}

void Server::run_worker(Worker& w) {
  tl_worker = w.index;
  tl_server = this;
  Loop::set_current(w.loop.get());
  std::vector<epoll_event> events(256);
  char rbuf[kReadChunk];
  int64_t last_sweep = now_s();

  w.close_conn = [&](Conn* c) {
    ::epoll_ctl(w.epoll_fd, EPOLL_CTL_DEL, c->fd, nullptr);
    ::close(c->fd);
    w.conns[c->fd].reset();
  };

  auto set_interest = [&w](Conn* c, bool write) {
    if (c->want_write == write) return;
    c->want_write = write;
    epoll_event ev{};
    ev.events = EPOLLIN | EPOLLRDHUP | (write ? EPOLLOUT : 0u);
    ev.data.fd = c->fd;
    ::epoll_ctl(w.epoll_fd, EPOLL_CTL_MOD, c->fd, &ev);
  };

  auto& close_conn = w.close_conn;
  // Returns false when the connection was closed.
  w.flush = [&](Conn* c) -> bool {
    while (c->out_off < c->out.size()) {
      ssize_t n = ::send(c->fd, c->out.data() + c->out_off, c->out.size() - c->out_off, MSG_NOSIGNAL);
      if (n > 0) {
        c->out_off += static_cast<size_t>(n);
        continue;
      }
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        set_interest(c, true);
        return true;
      }
      close_conn(c);
      return false;
    }
    c->out.clear();
    c->out_off = 0;
    set_interest(c, false);
    if (c->close_after_write) {
      close_conn(c);
      return false;
    }
    return true;
  };

  auto& flush = w.flush;
  w.process = [&](Conn* c) {
    while (!c->waiting && !c->close_after_write && c->in_off < c->in.size()) {
      std::string_view buf(c->in.data() + c->in_off, c->in.size() - c->in_off);
      Request req;
      ParseResult pr = parse_request(buf, req, opts_.limits);
      if (pr.status == ParseStatus::Incomplete) break;
      Response resp;
      bool keep = false;
      bool head = false;
      if (pr.status == ParseStatus::Error) {
        resp.status = pr.error_status;
        resp.body = std::string("{\"error\":\"") + pr.error + "\"}";
      } else {
        keep = req.keep_alive;
        head = req.method == "HEAD";
        w.current = c;
        w.deferred = false;
        try {
          handler_(req, resp);
        } catch (const std::exception& e) {
          resp = Response{};
          resp.status = 500;
          resp.body = "{\"error\":\"internal\"}";
          w.deferred = false;
          c->waiting = false;
          c->has_early = false;
        }
        w.current = nullptr;
        c->in_off += pr.consumed;
        if (w.deferred) {
          if (c->has_early) {
            resp = std::move(c->early);
            c->has_early = false;
            c->waiting = false;
          } else {
            // The request bytes are consumed; the body views are gone with them.
            c->deferred_keep = keep;
            break;
          }
        }
      }
      serialize(resp, keep, c->out, head);
      if (!keep) c->close_after_write = true;
      if (c->out.size() - c->out_off > kMaxPendingOut) break;
    }
    if (c->in_off == c->in.size()) {
      c->in.clear();
      c->in_off = 0;
    } else if (c->in_off > c->in.size() / 2) {
      c->in.erase(0, c->in_off);
      c->in_off = 0;
    }
  };

  auto& process = w.process;

  while (running_.load(std::memory_order_relaxed)) {
    int n = ::epoll_wait(w.epoll_fd, events.data(), static_cast<int>(events.size()), w.loop->next_timeout_ms(1000));
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }
    int64_t now = now_s();
    for (int i = 0; i < n; ++i) {
      int fd = events[i].data.fd;
      uint32_t ev = events[i].events;

      if (fd == w.wake_fd) {
        uint64_t v;
        ssize_t r = ::read(w.wake_fd, &v, sizeof v);
        (void)r;
        w.loop->run_posted();
        continue;
      }

      if (w.loop->owns(fd)) {
        w.loop->dispatch(fd, ev);
        continue;
      }

      if (fd == w.listen_fd) {
        for (;;) {
          int cfd = ::accept4(w.listen_fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
          if (cfd < 0) {
            if (errno == EINTR) continue;
            break;  // EAGAIN, or EMFILE and friends: try again next wakeup
          }
          int one = 1;
          ::setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
          if (static_cast<size_t>(cfd) >= w.conns.size()) w.conns.resize(static_cast<size_t>(cfd) * 2 + 16);
          auto c = std::make_unique<Conn>();
          c->fd = cfd;
          c->gen = w.next_gen++;
          c->last_active = now;
          epoll_event cev{};
          cev.events = EPOLLIN | EPOLLRDHUP;
          cev.data.fd = cfd;
          ::epoll_ctl(w.epoll_fd, EPOLL_CTL_ADD, cfd, &cev);
          w.conns[cfd] = std::move(c);
        }
        continue;
      }

      if (static_cast<size_t>(fd) >= w.conns.size() || !w.conns[fd]) continue;
      Conn* c = w.conns[fd].get();
      c->last_active = now;

      if (ev & (EPOLLERR | EPOLLHUP)) {
        close_conn(c);
        continue;
      }

      if (ev & EPOLLOUT) {
        if (!flush(c)) continue;
        // A backlog of pipelined requests may be waiting on output room.
        process(c);
        if (!c->out.empty() && !flush(c)) continue;
      }

      if (ev & (EPOLLIN | EPOLLRDHUP)) {
        bool peer_closed = false;
        for (;;) {
          ssize_t r = ::recv(fd, rbuf, sizeof rbuf, 0);
          if (r > 0) {
            c->in.append(rbuf, static_cast<size_t>(r));
            if (c->in.size() - c->in_off > opts_.limits.max_header_bytes + opts_.limits.max_body_bytes + 4096) {
              break;  // parser will reject it; stop buffering
            }
            continue;
          }
          if (r == 0) {
            peer_closed = true;
            break;
          }
          if (errno == EINTR) continue;
          if (errno != EAGAIN && errno != EWOULDBLOCK) peer_closed = true;
          break;
        }
        process(c);
        if (!c->out.empty()) {
          if (!flush(c)) continue;
        }
        if (peer_closed && c->out.empty()) {
          close_conn(c);
          continue;
        }
      }
    }

    w.loop->run_due_timers();

    if (now - last_sweep >= 1) {
      last_sweep = now;
      for (auto& slot : w.conns) {
        if (slot && !slot->waiting && now - slot->last_active > opts_.idle_timeout_s) close_conn(slot.get());
      }
    }
  }

  for (auto& slot : w.conns) {
    if (slot) {
      ::close(slot->fd);
      slot.reset();
    }
  }
}

}  // namespace bs::http
