// Per-worker event loop services available to code running on a worker
// thread: timers, extra file descriptors (upstream sockets) and tasks posted
// from other threads. Everything here runs on the worker that owns the loop,
// so callbacks never need locks for loop-local state.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <unordered_map>
#include <vector>

namespace bs::http {

class Loop {
 public:
  using TimerId = uint64_t;

  explicit Loop(int epoll_fd, int wake_fd) : epoll_fd_(epoll_fd), wake_fd_(wake_fd) {}

  static uint64_t now_ns();
  // Loop of the calling worker thread, nullptr elsewhere.
  static Loop* current();

  TimerId add_timer(uint64_t delay_ns, std::function<void()> cb);
  void cancel_timer(TimerId id);

  // Watch an fd that is not an HTTP connection. Events are EPOLLIN/EPOLLOUT.
  void watch(int fd, uint32_t events, std::function<void(uint32_t)> cb);
  void modify(int fd, uint32_t events);
  void unwatch(int fd);

  // Thread-safe: run fn on this loop's thread soon.
  void post(std::function<void()> fn);

  // Used by the server.
  bool owns(int fd) const { return fd >= 0 && static_cast<size_t>(fd) < watchers_.size() && watchers_[fd] != nullptr; }
  void dispatch(int fd, uint32_t events);
  int next_timeout_ms(int max_ms) const;
  void run_due_timers();
  void run_posted();
  static void set_current(Loop* l);

 private:
  struct Timer {
    uint64_t deadline;
    TimerId id;
    bool operator>(const Timer& o) const { return deadline > o.deadline; }
  };

  int epoll_fd_;
  int wake_fd_;
  TimerId next_id_ = 1;
  std::priority_queue<Timer, std::vector<Timer>, std::greater<Timer>> timers_;
  std::unordered_map<TimerId, std::function<void()>> timer_cbs_;  // erased on cancel
  std::vector<std::shared_ptr<std::function<void(uint32_t)>>> watchers_;  // indexed by fd

  std::mutex post_mu_;
  std::vector<std::function<void()>> posted_;
};

}  // namespace bs::http
