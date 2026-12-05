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

enum class SlotSource : uint8_t { Direct, Programmatic, House };

// A programmatic bid from a demand partner.
struct Bid {
  std::string crid;
  std::string url;
  std::string adomain;
  std::string category;
  int duration_s = 0;
  double price = 0.0;  // CPM, USD
};

struct PodSlot {
  // Direct: index into catalog creatives. Programmatic: index into
  // Decision::prog. House: index into catalog house spots.
  uint32_t creative = 0;
  SlotSource source = SlotSource::Direct;
  int duration_s = 0;
  int64_t price_micros = 0;
  uint16_t category = 0;
  int sequence = 0;  // 1-based position in the break
};

struct Decision {
  std::vector<PodSlot> slots;
  int pod_s = 0;
  int paid_s = 0;   // direct plus programmatic
  int prog_s = 0;
  int house_s = 0;
  int slate_s = 0;
  int64_t revenue_micros = 0;
  int eligible = 0;  // best spot per (category, duration) handed to the solver
  int scanned = 0;   // spots looked at to find them
  uint64_t decide_ns = 0;  // CPU time in the engine, excluding upstream waits
  std::vector<Bid> prog;
  std::vector<uint16_t> used_categories;
};

struct EngineOptions {
  size_t freq_capacity = 200000;  // household slots
};

struct EngineStats {
  metrics::Counter requests;
  metrics::Counter pod_seconds;
  metrics::Counter paid_seconds;
  metrics::Counter prog_seconds;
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

  // Direct-sold spots only. Follow with fill_programmatic (optional) and finish.
  // With commit=false nothing is recorded (no exposures, no spend, no stats):
  // a dry run used to forecast what a future break will need.
  Decision decide_direct(const PodRequest& req, uint32_t now_unix, bool commit = true);
  // Adds the best subset of bids that fits the remaining time and slots and
  // keeps separation with what is already in the pod. Returns spots added.
  int fill_programmatic(Decision& d, const PodRequest& req, const std::vector<Bid>& bids);
  // House fill, slate, ordering, separation guard and metrics.
  void finish(Decision& d, const PodRequest& req);
  // decide_direct + finish.
  Decision decide(const PodRequest& req, uint32_t now_unix);

  // Category index used for a bid's category name.
  uint16_t bid_category(std::string_view name) const;

  const Catalog& catalog() const { return *catalog_; }
  const FreqStore& freq() const { return freq_; }
  EngineStats& stats() { return stats_; }

  int64_t spent_micros(uint32_t campaign) const { return spent_[campaign].load(std::memory_order_relaxed); }

  // Appends engine metrics in Prometheus text format.
  void write_metrics(std::string& out) const;

 private:
  bool reserve_budget(uint32_t campaign, int64_t price);

  // Compact copy of the fields the eligibility scan reads, laid out so the
  // whole catalog's hot data stays in cache (64 bytes per campaign).
  enum : uint8_t { kHasSegments = 1, kHasMetros = 2, kHasEvent = 4 };
  struct alignas(64) HotCampaign {
    SegMask segments;
    int64_t price_micros = 0;
    int64_t budget_micros = 0;
    uint32_t first_creative = 0;
    uint16_t category = 0;
    uint8_t n_creatives = 0;
    uint8_t cap_max = 0;
    uint8_t flags = 0;
  };
  struct HotCreative {
    uint16_t duration_s = 0;
    uint16_t dur_slot = 0;  // dense index of this duration, for the reduction table
  };

  // Spots bucketed by (category, duration) and sorted by price, best first.
  // The first eligible spot in a bucket is the only one from that bucket an
  // optimal pod can use, so the scan stops there.
  struct BucketItem {
    uint32_t creative = 0;
    uint32_t campaign = 0;
  };

  std::shared_ptr<const Catalog> catalog_;
  std::vector<HotCampaign> hot_;
  std::vector<HotCreative> hot_creatives_;
  int n_dur_slots_ = 0;
  std::vector<int> slot_duration_;       // duration slot -> seconds
  std::vector<uint32_t> bucket_start_;   // (category * n_dur_slots + slot) -> offset
  std::vector<BucketItem> bucket_items_;
  FreqStore freq_;
  std::unique_ptr<std::atomic<int64_t>[]> spent_;
  HouseFiller house_;
  mutable EngineStats stats_;
};

}  // namespace bs
