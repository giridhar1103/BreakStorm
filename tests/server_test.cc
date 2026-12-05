#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <string>
#include <thread>

#include "check.h"
#include "http/server.h"

using namespace bs::http;

namespace {

int dial(uint16_t port) {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  ::inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0) {
    ::close(fd);
    return -1;
  }
  timeval tv{2, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  return fd;
}

// Reads until `count` complete responses (by Content-Length) have arrived.
std::string read_responses(int fd, int count) {
  std::string in;
  char buf[4096];
  for (;;) {
    int seen = 0;
    size_t pos = 0;
    for (;;) {
      size_t he = in.find("\r\n\r\n", pos);
      if (he == std::string::npos) break;
      size_t cl = in.find("Content-Length: ", pos);
      size_t len = static_cast<size_t>(std::atoi(in.c_str() + cl + 16));
      if (in.size() < he + 4 + len) break;
      pos = he + 4 + len;
      ++seen;
    }
    if (seen >= count) return in;
    ssize_t n = ::recv(fd, buf, sizeof buf, 0);
    if (n <= 0) return in;
    in.append(buf, static_cast<size_t>(n));
  }
}

Handler test_handler() {
  return [](const Request& req, Response& resp) {
    if (req.path == "/slow") {
      Responder r = defer();
      Loop::current()->add_timer(30'000'000, [r] {
        Response out;
        out.body = "slow";
        r.send(out);
      });
      return;
    }
    if (req.path == "/sync") {
      Responder r = defer();
      Response out;
      out.body = "sync";
      r.send(out);  // completes before the handler returns
      return;
    }
    resp.body = "fast";
  };
}

}  // namespace

TEST(server_deferred_response_arrives) {
  ServerOptions o;
  o.port = 0;
  o.threads = 1;
  Server s(o, test_handler());
  CHECK(s.start(nullptr));
  int fd = dial(s.port());
  CHECK(fd >= 0);
  std::string req = "GET /slow HTTP/1.1\r\n\r\n";
  ::send(fd, req.data(), req.size(), 0);
  auto t0 = std::chrono::steady_clock::now();
  std::string out = read_responses(fd, 1);
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  CHECK(out.find("slow") != std::string::npos);
  CHECK(ms >= 25);
  ::close(fd);
  s.stop();
  s.wait();
}

TEST(server_sync_send_inside_handler) {
  ServerOptions o;
  o.port = 0;
  o.threads = 1;
  Server s(o, test_handler());
  CHECK(s.start(nullptr));
  int fd = dial(s.port());
  std::string req = "GET /sync HTTP/1.1\r\n\r\nGET /fast HTTP/1.1\r\n\r\n";
  ::send(fd, req.data(), req.size(), 0);
  std::string out = read_responses(fd, 2);
  CHECK(out.find("sync") != std::string::npos);
  CHECK(out.find("sync") < out.find("fast"));
  ::close(fd);
  s.stop();
  s.wait();
}

TEST(server_keeps_pipelined_order_behind_deferred) {
  ServerOptions o;
  o.port = 0;
  o.threads = 2;
  Server s(o, test_handler());
  CHECK(s.start(nullptr));
  int fd = dial(s.port());
  std::string req = "GET /slow HTTP/1.1\r\n\r\nGET /fast HTTP/1.1\r\n\r\nGET /slow HTTP/1.1\r\n\r\nGET /fast HTTP/1.1\r\n\r\n";
  ::send(fd, req.data(), req.size(), 0);
  std::string out = read_responses(fd, 4);
  size_t a = out.find("slow"), b = out.find("fast"), c = out.find("slow", a + 1), d = out.find("fast", b + 1);
  CHECK(a != std::string::npos && b != std::string::npos && c != std::string::npos && d != std::string::npos);
  CHECK(a < b && b < c && c < d);
  ::close(fd);
  s.stop();
  s.wait();
}

TEST(server_survives_client_leaving_before_deferred_reply) {
  ServerOptions o;
  o.port = 0;
  o.threads = 1;
  Server s(o, test_handler());
  CHECK(s.start(nullptr));
  for (int i = 0; i < 20; ++i) {
    int fd = dial(s.port());
    std::string req = "GET /slow HTTP/1.1\r\n\r\n";
    ::send(fd, req.data(), req.size(), 0);
    ::close(fd);  // gone before the timer fires; the fd may be reused
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  int fd = dial(s.port());
  std::string req = "GET /fast HTTP/1.1\r\n\r\n";
  ::send(fd, req.data(), req.size(), 0);
  std::string out = read_responses(fd, 1);
  CHECK(out.find("fast") != std::string::npos);
  CHECK(out.find("slow") == std::string::npos);
  ::close(fd);
  s.stop();
  s.wait();
}
