#include "freq/freq_store.h"

#include "common/hash.h"

namespace bs {

namespace {
size_t round_up_pow2(size_t v) {
  size_t p = 1;
  while (p < v) p <<= 1;
  return p;
}
}  // namespace

FreqStore::FreqStore(size_t capacity, uint32_t max_window_s)
    : per_shard_(round_up_pow2(capacity / kShards < kProbe ? kProbe : capacity / kShards)),
      mask_(per_shard_ - 1),
      shards_(new Shard[kShards]),
      max_window_s_(max_window_s) {
  for (int i = 0; i < kShards; ++i) shards_[i].slots.resize(per_shard_);
}

int FreqStore::snapshot(uint64_t household, uint32_t now, Exposure* out) const {
  uint64_t key = key_of(household);
  uint64_t h = mix64(key);
  const Shard& sh = shards_[h & (kShards - 1)];
  size_t start = (h >> 8) & mask_;
  uint32_t window = max_window();
  uint32_t floor_ts = now > window ? now - window : 0;

  std::lock_guard<std::mutex> lock(sh.mu);
  for (int i = 0; i < kProbe; ++i) {
    const Slot& s = sh.slots[(start + static_cast<size_t>(i)) & mask_];
    if (s.key != key) continue;
    int n = 0;
    for (int j = 0; j < s.count; ++j) {
      const Exposure& e = s.ring[j];
      if (e.ts >= floor_ts) out[n++] = e;
    }
    return n;
  }
  return 0;
}

void FreqStore::record(uint64_t household, const Exposure* ev, int n) {
  if (n <= 0) return;
  uint64_t key = key_of(household);
  uint64_t h = mix64(key);
  Shard& sh = shards_[h & (kShards - 1)];
  size_t start = (h >> 8) & mask_;
  uint32_t now = ev[n - 1].ts;
  uint32_t window = max_window();
  uint32_t floor_ts = now > window ? now - window : 0;

  std::lock_guard<std::mutex> lock(sh.mu);
  Slot* target = nullptr;
  Slot* reusable = nullptr;
  Slot* stalest = nullptr;
  for (int i = 0; i < kProbe; ++i) {
    Slot& s = sh.slots[(start + static_cast<size_t>(i)) & mask_];
    if (s.key == key) {
      target = &s;
      break;
    }
    if (!reusable && (s.key == 0 || s.newest < floor_ts)) reusable = &s;
    if (!stalest || s.newest < stalest->newest) stalest = &s;
  }
  if (!target) {
    if (reusable) {
      target = reusable;
      if (target->key == 0) ++sh.used;
    } else {
      target = stalest;
      evictions_.fetch_add(1, std::memory_order_relaxed);
    }
    *target = Slot{};
    target->key = key;
  }
  for (int i = 0; i < n; ++i) {
    target->ring[target->head] = ev[i];
    target->head = static_cast<uint8_t>((target->head + 1) % kRing);
    if (target->count < kRing) ++target->count;
    if (ev[i].ts > target->newest) target->newest = ev[i].ts;
  }
}

size_t FreqStore::occupied() const {
  size_t t = 0;
  for (int i = 0; i < kShards; ++i) {
    std::lock_guard<std::mutex> lock(shards_[i].mu);
    t += shards_[i].used;
  }
  return t;
}

}  // namespace bs
