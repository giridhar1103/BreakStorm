// Single-threaded decision benchmark: random households, segments, metros
// and pod shapes against a catalog file. Reports per-decision latency.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

#include "catalog/catalog.h"
#include "common/hash.h"
#include "decision/engine.h"
#include "metrics/metrics.h"

int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : "data/catalog.json";
  int iters = argc > 2 ? std::atoi(argv[2]) : 200000;
  int households = argc > 3 ? std::atoi(argv[3]) : 50000;

  std::string err;
  auto cat = bs::Catalog::load_file(path, &err);
  if (!cat) {
    std::fprintf(stderr, "%s\n", err.c_str());
    return 1;
  }
  bs::Engine engine(cat);
  std::mt19937_64 rng(42);
  const int pods[] = {60, 90, 120, 120, 150, 180};
  const uint32_t metros[] = {501, 803, 602, 504, 623, 807, 511, 618, 506, 524, 0};

  std::vector<bs::PodRequest> reqs(4096);
  for (auto& r : reqs) {
    r.request_id = "bench";
    r.pod_dur_s = pods[rng() % 6];
    r.max_slots = 6;
    r.rqddurs = {15, 30, 60};
    r.min_cpm_per_sec = 0.3;
    r.metro = metros[rng() % 11];
    int nseg = static_cast<int>(rng() % 4);
    for (int i = 0; i < nseg; ++i) r.segments.set(static_cast<int>(rng() % cat->segment_names.size()));
    r.event_id = (rng() % 4 == 0) ? "evt-nfl-sun-late" : "";
    r.live = !r.event_id.empty();
  }

  bs::metrics::HistogramSnapshot snap;
  snap.buckets.assign(bs::metrics::Histogram::kBuckets, 0);
  uint32_t now = 1'800'000'000;
  uint64_t paid = 0, total = 0, slate = 0;
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < iters; ++i) {
    bs::PodRequest& r = reqs[static_cast<size_t>(i) & 4095];
    r.household = bs::mix64(static_cast<uint64_t>(rng() % households) + 1);
    if ((i & 1023) == 0) ++now;
    bs::Decision d = engine.decide(r, now);
    snap.buckets[bs::metrics::Histogram::bucket_of(d.decide_ns)]++;
    snap.count++;
    snap.sum += d.decide_ns;
    snap.max = std::max(snap.max, d.decide_ns);
    paid += static_cast<uint64_t>(d.paid_s);
    total += static_cast<uint64_t>(d.pod_s);
    slate += static_cast<uint64_t>(d.slate_s);
  }
  double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("catalog %s: %zu campaigns, %zu creatives\n", cat->version.c_str(), cat->campaigns.size(),
              cat->creatives.size());
  std::printf("%d decisions in %.2fs = %.0f/s on one core\n", iters, secs, static_cast<double>(iters) / secs);
  std::printf("latency us  p50 %.1f  p90 %.1f  p99 %.1f  p99.9 %.1f  max %.1f\n", static_cast<double>(snap.quantile(0.5)) / 1e3,
              static_cast<double>(snap.quantile(0.9)) / 1e3, static_cast<double>(snap.quantile(0.99)) / 1e3, static_cast<double>(snap.quantile(0.999)) / 1e3, static_cast<double>(snap.max) / 1e3);
  std::printf("paid fill %.1f%%  slate %.2f%%\n", 100.0 * static_cast<double>(paid) / static_cast<double>(total),
              100.0 * static_cast<double>(slate) / static_cast<double>(total));
  return 0;
}
