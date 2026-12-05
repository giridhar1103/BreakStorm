#include "http/client.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>

namespace bs::http {

namespace {

size_t find_ci(const std::string& s, size_t end, const char* needle) {
  size_t n = std::strlen(needle);
  for (size_t i = 0; i + n <= end; ++i) {
    if (strncasecmp(s.data() + i, needle, n) == 0) return i;
  }
  return std::string::npos;
}

}  // namespace

Upstream::Upstream(Loop& loop, UpstreamOptions opts) : loop_(loop), opts_(std::move(opts)) {
  if (opts_.max_conns < 1) opts_.max_conns = 1;
  conns_.resize(static_cast<size_t>(opts_.max_conns));  // fixed: callbacks may re-enter post()
}

Upstream::~Upstream() {
  *alive_ = false;
  for (auto& c : conns_) {
    if (c.fd >= 0) {
      loop_.unwatch(c.fd);
      ::close(c.fd);
    }
    if (c.req) loop_.cancel_timer(c.req->timer);
  }
  for (auto& r : queue_) loop_.cancel_timer(r->timer);
}

int Upstream::in_flight() const {
  int n = 0;
  for (const auto& c : conns_) n += c.busy ? 1 : 0;
  return n;
}

int Upstream::draining() const {
  int n = 0;
  for (const auto& c : conns_) n += c.draining ? 1 : 0;
  return n;
}

int Upstream::open_conns() const {
  int n = 0;
  for (const auto& c : conns_) n += c.fd >= 0 ? 1 : 0;
  return n;
}

void Upstream::post(const std::string& path, std::string body, uint64_t timeout_ns, Callback cb) {
  auto r = std::make_shared<Req>();
  r->id = next_id_++;
  r->start_ns = Loop::now_ns();
  r->cb = std::move(cb);
  r->wire.reserve(body.size() + 160);
  r->wire = "POST " + path + " HTTP/1.1\r\nHost: " + opts_.host +
            "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n";
  r->wire += body;
  std::weak_ptr<bool> alive = alive_;
  uint64_t id = r->id;
  r->timer = loop_.add_timer(timeout_ns, [this, alive, id] {
    if (auto a = alive.lock(); a && *a) on_timeout(id);
  });
  queue_.push_back(std::move(r));
  pump();
}

void Upstream::pump() {
  while (!queue_.empty()) {
    Conn* idle = nullptr;
    int connecting = 0, open = 0;
    for (auto& c : conns_) {
      if (c.fd < 0) continue;
      ++open;
      if (c.connecting) {
        ++connecting;
      } else if (!c.busy && !idle) {
        idle = &c;
      }
    }
    if (idle) {
      auto r = std::move(queue_.front());
      queue_.pop_front();
      start_on(*idle, std::move(r));
      continue;
    }
    // Open more connections only for requests no pending connect will serve.
    if (open < opts_.max_conns && static_cast<size_t>(connecting) < queue_.size()) {
      if (!open_conn()) return;
      continue;
    }
    return;
  }
}

bool Upstream::open_conn() {
  size_t idx = 0;
  while (idx < conns_.size() && conns_[idx].fd >= 0) ++idx;
  if (idx == conns_.size()) return false;
  int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) return false;
  int one = 1;
  ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(opts_.port);
  if (::inet_pton(AF_INET, opts_.host.c_str(), &a.sin_addr) != 1) {
    ::close(fd);
    return false;
  }
  int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a);
  if (rc < 0 && errno != EINPROGRESS) {
    ::close(fd);
    return false;
  }
  Conn& c = conns_[idx];
  c = Conn{};
  c.fd = fd;
  c.connecting = true;
  std::weak_ptr<bool> alive = alive_;
  loop_.watch(fd, EPOLLOUT | EPOLLIN, [this, alive, idx](uint32_t ev) {
    if (auto live = alive.lock(); live && *live) on_event(idx, ev);
  });
  return true;
}

void Upstream::set_events(Conn& c, bool want_write) {
  loop_.modify(c.fd, EPOLLIN | (want_write ? EPOLLOUT : 0u));
}

void Upstream::start_on(Conn& c, std::shared_ptr<Req> r) {
  c.req = std::move(r);
  c.out = c.req->wire;
  c.off = 0;
  c.in.clear();
  c.busy = true;
  ssize_t n = ::send(c.fd, c.out.data(), c.out.size(), MSG_NOSIGNAL);
  if (n > 0) c.off = static_cast<size_t>(n);
  set_events(c, c.off < c.out.size());
}

void Upstream::on_event(size_t idx, uint32_t ev) {
  Conn& c = conns_[idx];
  if (c.fd < 0) return;

  if (c.connecting) {
    int err = 0;
    socklen_t len = sizeof err;
    ::getsockopt(c.fd, SOL_SOCKET, SO_ERROR, &err, &len);
    if (err != 0 || (ev & (EPOLLERR | EPOLLHUP))) {
      drop(idx, false);
      // Nobody is listening: fail one waiting request now rather than let
      // every caller sit out its full timeout.
      if (!queue_.empty()) {
        auto r = std::move(queue_.front());
        queue_.pop_front();
        loop_.cancel_timer(r->timer);
        UpstreamResult res;
        res.failed = true;
        res.latency_ns = Loop::now_ns() - r->start_ns;
        auto cb = std::move(r->cb);
        cb(std::move(res));
      }
      return;
    }
    c.connecting = false;
    set_events(c, false);
    pump();
    return;
  }

  if (ev & (EPOLLERR | EPOLLHUP)) {
    drop(idx, true);
    pump();
    return;
  }

  if ((ev & EPOLLOUT) && c.busy && c.off < c.out.size()) {
    ssize_t n = ::send(c.fd, c.out.data() + c.off, c.out.size() - c.off, MSG_NOSIGNAL);
    if (n > 0) c.off += static_cast<size_t>(n);
    if (c.off >= c.out.size()) set_events(c, false);
  }

  if (ev & EPOLLIN) {
    char buf[16384];
    bool closed = false;
    for (;;) {
      ssize_t n = ::recv(c.fd, buf, sizeof buf, 0);
      if (n > 0) {
        c.in.append(buf, static_cast<size_t>(n));
        continue;
      }
      if (n == 0) closed = true;
      else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) closed = true;
      break;
    }
    if (c.busy) {
      size_t he = c.in.find("\r\n\r\n");
      if (he != std::string::npos) {
        size_t cl_pos = find_ci(c.in, he, "content-length:");
        size_t cl = cl_pos == std::string::npos ? 0 : static_cast<size_t>(std::atoll(c.in.c_str() + cl_pos + 15));
        if (c.in.size() >= he + 4 + cl) {
          if (c.draining) {
            c.in.erase(0, he + 4 + cl);
            c.draining = false;
            c.busy = false;
            loop_.cancel_timer(c.drain_timer);
            if (closed) drop(idx, false);
            pump();
            return;
          }
          UpstreamResult res;
          res.status = c.in.size() > 12 ? std::atoi(c.in.c_str() + 9) : 0;
          res.body = c.in.substr(he + 4, cl);
          c.in.erase(0, he + 4 + cl);
          finish(c, std::move(res));
          if (closed) drop(idx, false);
          pump();
          return;
        }
      }
    }
    if (closed) {
      drop(idx, true);
      pump();
    }
  }
}

void Upstream::finish(Conn& c, UpstreamResult res) {
  auto r = std::move(c.req);
  c.busy = false;
  loop_.cancel_timer(r->timer);
  res.latency_ns = Loop::now_ns() - r->start_ns;
  auto cb = std::move(r->cb);
  cb(std::move(res));  // may call post(); conns_ never reallocates
}

void Upstream::drop(size_t idx, bool fail_request) {
  Conn& c = conns_[idx];
  if (c.fd >= 0) {
    loop_.unwatch(c.fd);
    ::close(c.fd);
  }
  if (c.draining) loop_.cancel_timer(c.drain_timer);
  auto r = std::move(c.req);
  c = Conn{};
  if (r && fail_request) {
    loop_.cancel_timer(r->timer);
    UpstreamResult res;
    res.failed = true;
    res.latency_ns = Loop::now_ns() - r->start_ns;
    auto cb = std::move(r->cb);
    cb(std::move(res));
  }
}

void Upstream::on_timeout(uint64_t id) {
  for (auto it = queue_.begin(); it != queue_.end(); ++it) {
    if ((*it)->id != id) continue;
    auto r = std::move(*it);
    queue_.erase(it);
    UpstreamResult res;
    res.timed_out = true;
    res.latency_ns = Loop::now_ns() - r->start_ns;
    auto cb = std::move(r->cb);
    cb(std::move(res));
    return;
  }
  for (size_t i = 0; i < conns_.size(); ++i) {
    Conn& c = conns_[i];
    if (!c.req || c.req->id != id) continue;
    auto r = c.req;
    c.req.reset();
    if (c.off < c.out.size()) {
      drop(i, false);  // request not even fully sent: nothing to drain
    } else {
      // Keep the socket; the late reply is discarded when it arrives. If it
      // never does, give up on the connection after a while.
      c.draining = true;
      std::weak_ptr<bool> alive = alive_;
      c.drain_timer = loop_.add_timer(2'000'000'000ull, [this, alive, i] {
        if (auto live = alive.lock(); live && *live && conns_[i].draining) drop(i, false);
      });
    }
    UpstreamResult res;
    res.timed_out = true;
    res.latency_ns = Loop::now_ns() - r->start_ns;
    auto cb = std::move(r->cb);
    cb(std::move(res));
    pump();
    return;
  }
}

}  // namespace bs::http
