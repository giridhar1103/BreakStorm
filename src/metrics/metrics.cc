#include "metrics/metrics.h"

#include <bit>
#include <cstdio>

#include "http/server.h"

namespace bs::metrics {

int shard_index() {
  int w = http::Server::current_worker();
  return w < 0 ? 0 : (w % kShards);
}

uint64_t Counter::value() const {
  uint64_t t = 0;
  for (const auto& s : shards_) t += s.v.load(std::memory_order_relaxed);
  return t;
}

int Histogram::bucket_of(uint64_t v) {
  if (v < static_cast<uint64_t>(kSub)) return static_cast<int>(v);
  int msb = 63 - std::countl_zero(v);
  int shift = msb - kSubBits;
  int sub = static_cast<int>((v >> shift) & (kSub - 1));
  return (msb - kSubBits + 1) * kSub + sub;
}

uint64_t Histogram::bucket_upper(int b) {
  if (b < kSub) return static_cast<uint64_t>(b);
  int group = b / kSub;  // >= 1
  int sub = b % kSub;
  int msb = group + kSubBits - 1;
  int shift = msb - kSubBits;
  uint64_t lo = (static_cast<uint64_t>(kSub + sub)) << shift;
  uint64_t width = uint64_t{1} << shift;
  return lo + width - 1;
}

void Histogram::record(uint64_t v) {
  Shard& s = shards_[shard_index()];
  s.b[bucket_of(v)].fetch_add(1, std::memory_order_relaxed);
  s.count.fetch_add(1, std::memory_order_relaxed);
  s.sum.fetch_add(v, std::memory_order_relaxed);
  uint64_t m = s.max.load(std::memory_order_relaxed);
  while (v > m && !s.max.compare_exchange_weak(m, v, std::memory_order_relaxed)) {
  }
}

HistogramSnapshot Histogram::snapshot() const {
  HistogramSnapshot out;
  out.buckets.assign(kBuckets, 0);
  for (const auto& s : shards_) {
    for (int i = 0; i < kBuckets; ++i) out.buckets[i] += s.b[i].load(std::memory_order_relaxed);
    out.count += s.count.load(std::memory_order_relaxed);
    out.sum += s.sum.load(std::memory_order_relaxed);
    uint64_t m = s.max.load(std::memory_order_relaxed);
    if (m > out.max) out.max = m;
  }
  return out;
}

void Histogram::reset() {
  for (auto& s : shards_) {
    for (auto& b : s.b) b.store(0, std::memory_order_relaxed);
    s.count.store(0, std::memory_order_relaxed);
    s.sum.store(0, std::memory_order_relaxed);
    s.max.store(0, std::memory_order_relaxed);
  }
}

uint64_t HistogramSnapshot::quantile(double q) const {
  if (count == 0) return 0;
  if (q <= 0) q = 0;
  if (q >= 1) return max;
  uint64_t rank = static_cast<uint64_t>(q * static_cast<double>(count));
  if (rank >= count) rank = count - 1;
  uint64_t seen = 0;
  for (size_t i = 0; i < buckets.size(); ++i) {
    seen += buckets[i];
    if (seen > rank) {
      uint64_t up = Histogram::bucket_upper(static_cast<int>(i));
      return up < max ? up : max;
    }
  }
  return max;
}

void HistogramSnapshot::merge(const HistogramSnapshot& other) {
  if (buckets.size() < other.buckets.size()) buckets.resize(other.buckets.size(), 0);
  for (size_t i = 0; i < other.buckets.size(); ++i) buckets[i] += other.buckets[i];
  count += other.count;
  sum += other.sum;
  if (other.max > max) max = other.max;
}

void prom_counter(std::string& out, const char* name, const char* help, uint64_t v) {
  char buf[512];
  std::snprintf(buf, sizeof buf, "# HELP %s %s\n# TYPE %s counter\n%s %llu\n", name, help, name, name,
                static_cast<unsigned long long>(v));
  out += buf;
}

void prom_gauge(std::string& out, const char* name, const char* help, double v) {
  char buf[512];
  std::snprintf(buf, sizeof buf, "# HELP %s %s\n# TYPE %s gauge\n%s %.6g\n", name, help, name, name, v);
  out += buf;
}

void prom_latency_summary(std::string& out, const char* name, const char* help, const HistogramSnapshot& s) {
  char buf[256];
  std::snprintf(buf, sizeof buf, "# HELP %s %s\n# TYPE %s summary\n", name, help, name);
  out += buf;
  for (double q : {0.5, 0.9, 0.99, 0.999}) {
    std::snprintf(buf, sizeof buf, "%s{quantile=\"%g\"} %.9f\n", name, q, static_cast<double>(s.quantile(q)) / 1e9);
    out += buf;
  }
  std::snprintf(buf, sizeof buf, "%s_sum %.9f\n%s_count %llu\n", name, static_cast<double>(s.sum) / 1e9, name,
                static_cast<unsigned long long>(s.count));
  out += buf;
}

}  // namespace bs::metrics
