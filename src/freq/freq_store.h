// Per-household exposure history for frequency caps and creative cooldowns.
//
// Fixed memory: an open-addressed table split into mutex-guarded shards.
// Each household keeps a ring of its last kRing exposures. A slot whose newest
// exposure is older than the longest window any rule looks at is free for
// reuse, and when a probe window is full the stalest household is evicted.
// Losing a household's history can only make the server more permissive for
// that household, never stricter.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace bs {

struct Exposure {
  uint32_t campaign = 0;
  uint32_t creative = 0;
  uint32_t ts = 0;  // unix seconds
};

class FreqStore {
 public:
  static constexpr int kRing = 16;
  static constexpr int kShards = 256;
  static constexpr int kProbe = 16;

  // capacity: total household slots, rounded up per shard to a power of two.
  FreqStore(size_t capacity, uint32_t max_window_s);

  // Copies the household's exposures newer than now - max_window into out
  // (room for kRing entries). Returns how many were copied.
  int snapshot(uint64_t household, uint32_t now, Exposure* out) const;

  // Appends exposures to the household's ring.
  void record(uint64_t household, const Exposure* ev, int n);

  void set_max_window(uint32_t s) { max_window_s_.store(s, std::memory_order_relaxed); }
  uint32_t max_window() const { return max_window_s_.load(std::memory_order_relaxed); }

  size_t capacity() const { return per_shard_ * kShards; }
  size_t occupied() const;
  uint64_t evictions() const { return evictions_.load(std::memory_order_relaxed); }

 private:
  struct Slot {
    uint64_t key = 0;  // 0 marks an empty slot
    uint32_t newest = 0;
    uint8_t head = 0;  // next write position
    uint8_t count = 0;
    Exposure ring[kRing];
  };
  struct alignas(64) Shard {
    mutable std::mutex mu;
    std::vector<Slot> slots;
    size_t used = 0;
  };

  static uint64_t key_of(uint64_t household) { return household == 0 ? 1 : household; }

  size_t per_shard_;
  size_t mask_;
  std::unique_ptr<Shard[]> shards_;
  std::atomic<uint32_t> max_window_s_;
  std::atomic<uint64_t> evictions_{0};
};

}  // namespace bs
