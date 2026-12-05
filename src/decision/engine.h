// Turns a pod request into an ordered pod.
//
// Pipeline per request:
//   1. snapshot the household's recent exposures
//   2. filter campaigns: live event, segments, metro, price floor, budget,
//      frequency cap, creative cooldown, allowed durations
//   3. solve the pod exactly (PodBuilder)
//   4. commit spend atomically; a spot that loses the budget race is dropped
//   5. fill leftover seconds with house spots; what still remains is slate
//   6. record exposures and check separation as a guard
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "catalog/catalog.h"
#include "decision/pod_builder.h"
#include "decision/request.h"
#include "freq/freq_store.h"
#include "metrics/metrics.h"

namespace bs {

struct PodSlot {
  uint32_t creative = 0;  // index into catalog creatives, or house list when house
  bool house = false;
  int duration_s = 0;
  int64_t price_micros = 0;
  int sequence = 0;  // 1-based position in the break
};

struct Decision {
  std::vector<PodSlot> slots;
  int pod_s = 0;
  int paid_s = 0;
  int house_s = 0;
  int slate_s = 0;
  int64_t revenue_micros = 0;
  int eligible = 0;  // candidates that survived filtering
  uint64_t decide_ns = 0;
};

struct EngineOptions {
  size_t freq_capacity = 200000;  // household slots
};

struct EngineStats {
  metrics::Counter requests;
  metrics::Counter pod_seconds;
  metrics::Counter paid_seconds;
  metrics::Counter house_seconds;
  metrics::Counter slate_seconds;
  metrics::Counter pods_with_slate;
  metrics::Counter revenue_micros;
  metrics::Counter skipped_budget;
  metrics::Counter skipped_freq_cap;
  metrics::Counter skipped_cooldown;
  metrics::Counter lost_budget_race;
  metrics::Counter separation_violations;
  metrics::Histogram decide_ns;
};

class Engine {
 public:
  Engine(std::shared_ptr<const Catalog> catalog, EngineOptions opts = {});

  Decision decide(const PodRequest& req, uint32_t now_unix);

  const Catalog& catalog() const { return *catalog_; }
  const FreqStore& freq() const { return freq_; }
  EngineStats& stats() { return stats_; }

  int64_t spent_micros(uint32_t campaign) const { return spent_[campaign].load(std::memory_order_relaxed); }

  // Appends engine metrics in Prometheus text format.
  void write_metrics(std::string& out) const;

 private:
  bool reserve_budget(uint32_t campaign, int64_t price);

  std::shared_ptr<const Catalog> catalog_;
  FreqStore freq_;
  std::unique_ptr<std::atomic<int64_t>[]> spent_;
  HouseFiller house_;
  mutable EngineStats stats_;
};

}  // namespace bs
