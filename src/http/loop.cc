#include "http/loop.h"

#include <sys/epoll.h>
#include <unistd.h>

#include <chrono>

namespace bs::http {

namespace {
thread_local Loop* tl_loop = nullptr;
}

uint64_t Loop::now_ns() {
  using namespace std::chrono;
  return static_cast<uint64_t>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

Loop* Loop::current() { return tl_loop; }
void Loop::set_current(Loop* l) { tl_loop = l; }

Loop::TimerId Loop::add_timer(uint64_t delay_ns, std::function<void()> cb) {
  TimerId id = next_id_++;
  timers_.push(Timer{now_ns() + delay_ns, id});
  timer_cbs_.emplace(id, std::move(cb));
  return id;
}

void Loop::cancel_timer(TimerId id) { timer_cbs_.erase(id); }

void Loop::watch(int fd, uint32_t events, std::function<void(uint32_t)> cb) {
  if (static_cast<size_t>(fd) >= watchers_.size()) watchers_.resize(static_cast<size_t>(fd) * 2 + 16);
  watchers_[fd] = std::make_shared<std::function<void(uint32_t)>>(std::move(cb));
  epoll_event ev{};
  ev.events = events;
  ev.data.fd = fd;
  ::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev);
}

void Loop::modify(int fd, uint32_t events) {
  epoll_event ev{};
  ev.events = events;
  ev.data.fd = fd;
  ::epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &ev);
}

void Loop::unwatch(int fd) {
  if (!owns(fd)) return;
  ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
  watchers_[fd].reset();
}

void Loop::dispatch(int fd, uint32_t events) {
  auto cb = watchers_[fd];  // keep alive even if the callback unwatches itself
  (*cb)(events);
}

int Loop::next_timeout_ms(int max_ms) const {
  if (timers_.empty()) return max_ms;
  uint64_t now = now_ns();
  uint64_t dl = timers_.top().deadline;
  if (dl <= now) return 0;
  uint64_t ms = (dl - now + 999'999) / 1'000'000;
  return ms < static_cast<uint64_t>(max_ms) ? static_cast<int>(ms) : max_ms;
}

void Loop::run_due_timers() {
  uint64_t now = now_ns();
  while (!timers_.empty() && timers_.top().deadline <= now) {
    TimerId id = timers_.top().id;
    timers_.pop();
    auto it = timer_cbs_.find(id);
    if (it == timer_cbs_.end()) continue;  // cancelled
    auto cb = std::move(it->second);
    timer_cbs_.erase(it);
    cb();
  }
}

void Loop::post(std::function<void()> fn) {
  {
    std::lock_guard<std::mutex> lock(post_mu_);
    posted_.push_back(std::move(fn));
  }
  uint64_t one = 1;
  ssize_t r = ::write(wake_fd_, &one, sizeof one);
  (void)r;
}

void Loop::run_posted() {
  std::vector<std::function<void()>> batch;
  {
    std::lock_guard<std::mutex> lock(post_mu_);
    batch.swap(posted_);
  }
  for (auto& fn : batch) fn();
}

}  // namespace bs::http
