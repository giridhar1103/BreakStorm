// Asynchronous HTTP/1.1 client bound to one worker loop.
//
// Keeps a small pool of keep-alive connections to a single upstream. When
// every connection is busy, requests wait in a queue; the deadline covers
// that wait too, which is exactly how a saturated demand partner shows up
// to an ad server. A request that times out while on the wire leaves its
// connection "draining": the late reply is read and thrown away, then the
// connection is reused. Closing it instead would turn every timeout into a
// reconnect, and under overload that churn makes things worse.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "http/loop.h"

namespace bs::http {

struct UpstreamOptions {
  std::string host = "127.0.0.1";
  uint16_t port = 0;
  int max_conns = 32;
};

struct UpstreamResult {
  int status = 0;           // HTTP status, 0 when no response
  std::string body;
  bool timed_out = false;
  bool failed = false;      // connect or socket error
  uint64_t latency_ns = 0;
};

class Upstream {
 public:
  using Callback = std::function<void(UpstreamResult)>;

  Upstream(Loop& loop, UpstreamOptions opts);
  ~Upstream();
  Upstream(const Upstream&) = delete;
  Upstream& operator=(const Upstream&) = delete;

  // Sends POST path with a JSON body. cb runs exactly once, on the loop.
  void post(const std::string& path, std::string body, uint64_t timeout_ns, Callback cb);

  size_t queued() const { return queue_.size(); }
  int in_flight() const;
  int open_conns() const;
  int draining() const;

 private:
  struct Req {
    uint64_t id = 0;
    std::string wire;
    uint64_t start_ns = 0;
    Loop::TimerId timer = 0;
    Callback cb;
  };
  struct Conn {
    int fd = -1;
    bool connecting = false;
    bool busy = false;
    std::string out;
    size_t off = 0;
    std::string in;
    std::shared_ptr<Req> req;
    bool draining = false;        // owner gave up; discard the reply when it lands
    Loop::TimerId drain_timer = 0;
  };

  void pump();
  bool open_conn();
  void start_on(Conn& c, std::shared_ptr<Req> r);
  void on_event(size_t idx, uint32_t events);
  void finish(Conn& c, UpstreamResult res);
  void drop(size_t idx, bool fail_request);
  void on_timeout(uint64_t id);
  void set_events(Conn& c, bool want_write);

  Loop& loop_;
  UpstreamOptions opts_;
  uint64_t next_id_ = 1;
  std::vector<Conn> conns_;  // slots; fd == -1 means free
  std::deque<std::shared_ptr<Req>> queue_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace bs::http
