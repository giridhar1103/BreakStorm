// Multi-threaded HTTP/1.1 server on epoll.
//
// Each worker thread owns its own listening socket (SO_REUSEPORT), its own
// epoll instance and its own connections, so the request path takes no
// locks and the kernel spreads new connections across workers. Handlers run
// inline on the worker thread and must not block.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "http/loop.h"
#include "http/parser.h"

namespace bs::http {

struct ServerOptions {
  std::string host = "127.0.0.1";
  uint16_t port = 8040;
  int threads = 2;
  int idle_timeout_s = 60;
  int backlog = 4096;
  Limits limits;
};

using Handler = std::function<void(const Request&, Response&)>;

class Server;

// Lets a handler answer after it returns, e.g. once an upstream call
// finishes. send() must run on the worker thread that created it; when the
// client has gone away by then, send() does nothing.
class Responder {
 public:
  Responder() = default;
  void send(Response resp) const;
  explicit operator bool() const { return server_ != nullptr; }

 private:
  friend class Server;
  friend Responder defer();
  Server* server_ = nullptr;
  int worker_ = -1;
  int fd_ = -1;
  uint64_t gen_ = 0;
};

// Call inside a handler to take over the response. The Response passed to
// the handler is then ignored and the connection waits for Responder::send.
Responder defer();

class Server {
 public:
  Server(ServerOptions opts, Handler handler);
  ~Server();
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  // Binds every worker socket and starts the threads.
  bool start(std::string* err);
  // Asks all workers to exit. Safe to call from a signal-handling thread.
  void stop();
  // Blocks until every worker has exited.
  void wait();

  // Port actually bound (useful when options asked for port 0).
  uint16_t port() const { return bound_port_; }

  // Index of the worker running the calling thread, or -1 off-worker.
  static int current_worker();
  int worker_count() const { return static_cast<int>(workers_.size()); }
  // Loop of worker i, for posting work onto it from other threads.
  Loop& loop(int i);

 private:
  friend class Responder;
  friend Responder defer();
  struct Worker;
  void run_worker(Worker& w);
  void complete(int worker, int fd, uint64_t gen, Response resp);

  ServerOptions opts_;
  Handler handler_;
  std::vector<std::unique_ptr<Worker>> workers_;
  std::vector<std::thread> threads_;
  std::atomic<bool> running_{false};
  uint16_t bound_port_ = 0;
};

}  // namespace bs::http
