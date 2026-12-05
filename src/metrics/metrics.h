// Lock-free counters and latency histograms.
//
// Histograms use log-linear buckets: 16 sub-buckets per power of two, so
// any recorded value lands within about 6% of its bucket bounds. Each metric
// is split into cache-line-aligned shards picked by worker index, which keeps
// hot-path recording to a relaxed atomic add with no cross-core contention.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace bs::metrics {

constexpr int kShards = 16;

int shard_index();  // derived from the HTTP worker index, 0 off-worker

class Counter {
 public:
  void add(uint64_t n = 1) { shards_[shard_index()].v.fetch_add(n, std::memory_order_relaxed); }
  uint64_t value() const;

 private:
  struct alignas(64) Shard {
    std::atomic<uint64_t> v{0};
  };
  std::array<Shard, kShards> shards_{};
};

class Gauge {
 public:
  void set(int64_t v) { v_.store(v, std::memory_order_relaxed); }
  void add(int64_t d) { v_.fetch_add(d, std::memory_order_relaxed); }
  int64_t value() const { return v_.load(std::memory_order_relaxed); }

 private:
  std::atomic<int64_t> v_{0};
};

struct HistogramSnapshot {
  std::vector<uint64_t> buckets;
  uint64_t count = 0;
  uint64_t sum = 0;
  uint64_t max = 0;

  // Value at quantile q in [0,1], reported as the bucket's upper bound.
  uint64_t quantile(double q) const;
  void merge(const HistogramSnapshot& other);
};

class Histogram {
 public:
  static constexpr int kSubBits = 4;
  static constexpr int kSub = 1 << kSubBits;
  static constexpr int kBuckets = (64 - kSubBits + 1) * kSub;

  static int bucket_of(uint64_t v);
  static uint64_t bucket_upper(int b);

  void record(uint64_t v);
  HistogramSnapshot snapshot() const;
  void reset();

 private:
  struct alignas(64) Shard {
    std::array<std::atomic<uint64_t>, kBuckets> b{};
    std::atomic<uint64_t> count{0};
    std::atomic<uint64_t> sum{0};
    std::atomic<uint64_t> max{0};
  };
  std::array<Shard, kShards> shards_{};
};

// Prometheus text helpers.
void prom_counter(std::string& out, const char* name, const char* help, uint64_t v);
void prom_gauge(std::string& out, const char* name, const char* help, double v);
// Emits a summary with fixed quantiles, values converted from ns to seconds.
void prom_latency_summary(std::string& out, const char* name, const char* help, const HistogramSnapshot& s);

}  // namespace bs::metrics
