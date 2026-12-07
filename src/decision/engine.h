// Turns a pod request into an ordered, priced pod.
//
// Per request:
//   1. snapshot the household's recent exposures (caps, cooldowns, fatigue)
//   2. scan (category, duration) buckets, sorted by the most each campaign
//      could ever be worth, and keep the most valuable eligible spot in each.
//      Value depends on how the campaign buys: fixed deals pay their CPM,
//      auction CPM bids are scaled by the pacing multiplier, and CPC or CPA
//      bids are worth bid x predicted response rate (online FTRL model).
//      Once a spot's upper bound cannot beat the bucket's best, stop.
//   3. solve the pod exactly (PodBuilder)
//   4. price auction winners by VCG: each pays the value it displaces from
//      everyone else, found by solving the pod again without it
//   5. commit spend; a spot that loses the budget race is dropped
//   6. fill leftover seconds with house spots; what still remains is slate
#pragma once

#include <array>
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
#include "model/ftrl.h"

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
  uint32_t campaign = UINT32_MAX;  // Direct only
  SlotSource source = SlotSource::Direct;
  BidType bid_type = BidType::Fixed;
  int duration_s = 0;
  int64_t value_micros = 0;   // what the spot was worth when ranked
  int64_t price_micros = 0;   // what it pays (VCG for auction spots)
  float response = 0;         // predicted response rate when ranked
  uint8_t exposures = 0;      // household exposures to this campaign before now
  uint16_t category = 0;
  int sequence = 0;           // 1-based position in the break
};

// A spot that would have run but did not, because this household is in the
// campaign's holdout group. Logged so the holdout can be compared with exactly
// the viewers who would have been reached (ghost ads).
struct Ghost {
  uint32_t campaign = 0;
  uint32_t creative = 0;
};

struct Decision {
  std::vector<PodSlot> slots;
  std::vector<Ghost> ghosts;
  int pod_s = 0;
  int paid_s = 0;   // direct plus programmatic
  int prog_s = 0;
  int house_s = 0;
  int slate_s = 0;
  int64_t revenue_micros = 0;  // sum of prices paid
  int64_t welfare_micros = 0;  // sum of values of paid spots
  int eligible = 0;  // best spot per (category, duration) handed to the solver
  int scanned = 0;   // spots looked at to find them
  uint64_t decide_ns = 0;  // CPU time in the engine, excluding upstream waits
  std::vector<Bid> prog;
  std::vector<uint16_t> used_categories;
};

// Why a creative did or did not make it into the pod.
enum class Verdict : uint8_t {
  Won, Outranked, NotChosen, Event, Audience, Market, Budget, FreqCap, Cooldown, Duration, BelowFloor, Holdout,
};
const char* verdict_name(Verdict v);

struct ExplainRow {
  uint32_t campaign = 0;
  uint32_t creative = 0;
  Verdict verdict = Verdict::NotChosen;
  int64_t value_micros = 0;
  int64_t price_micros = 0;
  float response = 0;
  float pace = 1;
  uint32_t beaten_by = UINT32_MAX;  // campaign that took the bucket
  int64_t beat_value_micros = 0;    // that campaign's value: what this one had to exceed
  int slot = 0;
};

struct Explanation {
  Decision decision;
  std::vector<ExplainRow> rows;
};

struct EngineOptions {
  size_t freq_capacity = 200000;  // household slots
  FtrlOptions model;
  bool vcg = true;  // false: auction winners pay their own value (first price)
  double holdout = 0;  // share of households held out of each campaign, for lift measurement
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
  metrics::Counter welfare_micros;
  metrics::Counter skipped_budget;
  metrics::Counter skipped_freq_cap;
  metrics::Counter skipped_cooldown;
  metrics::Counter lost_budget_race;
  metrics::Counter separation_violations;
  metrics::Counter learned;
  metrics::Counter responses;
  metrics::Counter ghosts;
  metrics::Histogram decide_ns;
};

// Delivery for one campaign in the current flight.
struct CampaignStats {
  uint64_t impressions = 0;
  uint64_t responses = 0;
  int64_t spent_micros = 0;
  float pace = 1;
};

// Incrementality for one campaign since measurement started: conversions
// among viewers who saw it, and among held-out viewers who would have.
struct LiftStats {
  uint64_t exposed = 0, exposed_conv = 0;
  uint64_t ghosts = 0, ghost_conv = 0;
  // Simulation only: expected incremental and total conversions over the
  // exposed opportunities, for checking the estimate against the truth.
  double true_incremental = 0, true_total = 0;
};

struct PacingRow {
  uint32_t campaign = 0;
  int64_t budget_micros = 0;
  int64_t spent_micros = 0;
  int64_t target_micros = 0;  // where even delivery would be by now
  float pace = 1;
};

class Engine {
 public:
  Engine(std::shared_ptr<const Catalog> catalog, EngineOptions opts = {});

  // Direct-sold and auction spots. Follow with fill_programmatic (optional) and finish.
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
  // A dry-run decision plus the fate of every creative in the catalog.
  Explanation explain(const PodRequest& req, uint32_t now_unix);

  // Feed back whether the viewer responded to a spot that ran.
  void learn(const PodRequest& req, const PodSlot& slot, bool responded, uint32_t now_unix);
  // Predicted response rate as if in slot 1 (what ranking uses).
  double predict(const PodRequest& req, uint32_t campaign, uint32_t creative, int exposures, uint32_t now_unix) const;

  // Budget pacing: call about once a second. Moves each auction campaign's
  // multiplier so spend tracks an even line over the flight.
  void tick(uint32_t now_unix);
  std::vector<PacingRow> pacing(uint32_t now_unix) const;
  float pace(uint32_t campaign) const { return pace_[campaign].load(std::memory_order_relaxed); }
  // Bid shading: the share of its value an auction campaign actually bids.
  // 1.0 (the default) is truthful, which is optimal under VCG. Under first
  // price a bidder pays what it bids, so it gains by shading below 1.
  void set_shade(uint32_t campaign, float s) {
    // Never above 1: values must stay under each campaign's ceiling for exact pruning.
    shade_[campaign].store(s < 0.01f ? 0.01f : (s > 1.0f ? 1.0f : s), std::memory_order_relaxed);
  }
  float shade(uint32_t campaign) const { return shade_[campaign].load(std::memory_order_relaxed); }
  uint32_t flights_completed() const { return flights_.load(std::memory_order_relaxed); }
  uint32_t flight_start() const { return flight_start_.load(std::memory_order_relaxed); }

  // Category index used for a bid's category name.
  uint16_t bid_category(std::string_view name) const;

  const Catalog& catalog() const { return *catalog_; }
  const FreqStore& freq() const { return freq_; }
  const Ftrl& model() const { return model_; }
  Ftrl& model() { return model_; }
  EngineStats& stats() { return stats_; }
  // Auction format, switchable while serving: VCG (second price) or first price.
  bool vcg() const { return vcg_.load(std::memory_order_relaxed); }
  void set_vcg(bool on) { vcg_.store(on, std::memory_order_relaxed); }
  // Online bid shading: each auction campaign learns how much of its value to bid
  // (an epsilon-greedy bandit over a few levels, scored by realized surplus).
  // Only useful under first price; under VCG truthful bidding is already optimal.
  bool learn_shading() const { return learn_shading_.load(std::memory_order_relaxed); }
  void set_learn_shading(bool on) { learn_shading_.store(on, std::memory_order_relaxed); }
  int64_t surplus_micros(uint32_t campaign) const { return surplus_[campaign].load(std::memory_order_relaxed); }

  // Holdouts: a fixed share of households, chosen by hashing (household,
  // campaign), never see that campaign. The pod is re-solved without it and
  // the spot it would have taken is logged as a ghost.
  double holdout() const { return holdout_bp_.load(std::memory_order_relaxed) / 10000.0; }
  void set_holdout(double frac);
  bool held_out(uint64_t household, uint32_t campaign) const;
  // Feed back a conversion outcome for a spot that ran (exposed) or a ghost.
  void record_outcome(uint32_t campaign, bool exposed, bool converted, double true_incremental = 0,
                      double true_total = 0);
  LiftStats lift(uint32_t campaign) const;
  // An exposure another node recorded: counts toward caps and cooldowns here.
  void apply_remote_exposure(uint64_t household, uint32_t campaign, uint32_t creative, uint32_t ts);

  int64_t spent_micros(uint32_t campaign) const { return spent_[campaign].load(std::memory_order_relaxed); }
  CampaignStats campaign_stats(uint32_t campaign) const;

  // Appends engine metrics in Prometheus text format.
  void write_metrics(std::string& out) const;

 private:
  Decision decide_impl(const PodRequest& req, uint32_t now, bool commit, Explanation* ex);
  bool reserve_budget(uint32_t campaign, int64_t price);

  // Compact copy of the fields the scan reads, so the hot data stays in cache.
  enum : uint8_t { kHasSegments = 1, kHasMetros = 2, kHasEvent = 4 };
  struct alignas(64) HotCampaign {
    SegMask segments;
    int64_t price_micros = 0;   // Fixed and Cpm
    int64_t upper_micros = 0;   // most this campaign can be worth per impression
    int64_t budget_micros = 0;
    double bid = 0;             // Cpc and Cpa
    uint32_t first_creative = 0;
    uint16_t category = 0;
    uint8_t n_creatives = 0;
    uint8_t cap_max = 0;
    uint8_t flags = 0;
    BidType bid_type = BidType::Fixed;
  };
  struct HotCreative {
    uint16_t duration_s = 0;
    uint16_t dur_slot = 0;  // dense index of this duration
  };
  // Spots bucketed by (category, duration), sorted by upper bound, best first.
  struct BucketItem {
    uint32_t creative = 0;
    uint32_t campaign = 0;
  };

  std::shared_ptr<const Catalog> catalog_;
  EngineOptions opts_;
  std::vector<HotCampaign> hot_;
  std::vector<HotCreative> hot_creatives_;
  int n_dur_slots_ = 0;
  std::vector<int> slot_duration_;
  std::vector<uint32_t> bucket_start_;
  std::vector<BucketItem> bucket_items_;
  FreqStore freq_;
  std::unique_ptr<std::atomic<int64_t>[]> spent_;
  std::unique_ptr<std::atomic<float>[]> pace_;
  std::unique_ptr<std::atomic<float>[]> shade_;
  std::unique_ptr<std::atomic<int64_t>[]> surplus_;  // value minus price, this flight
  std::atomic<bool> vcg_{true};
  std::atomic<bool> learn_shading_{false};
  std::atomic<uint32_t> holdout_bp_{0};  // basis points
  struct LiftCell {
    std::atomic<uint64_t> exposed{0}, exposed_conv{0}, ghosts{0}, ghost_conv{0};
    std::atomic<uint64_t> true_incr_ppb{0}, true_total_ppb{0};  // parts per billion
  };
  std::unique_ptr<LiftCell[]> lift_;
  // Shading learner state, touched only by tick().
  static constexpr int kShadeArms = 7;
  std::vector<std::array<double, kShadeArms>> shade_q_;
  std::vector<std::array<uint32_t, kShadeArms>> shade_pulls_;
  std::vector<int> shade_arm_;
  std::vector<int64_t> shade_last_surplus_;
  uint32_t shade_epoch_start_ = 0;
  uint64_t shade_rng_ = 0x9E3779B97F4A7C15ull;
  void learn_shades(uint32_t now);
  std::unique_ptr<std::atomic<uint64_t>[]> impressions_;  // this flight
  std::unique_ptr<std::atomic<uint64_t>[]> responses_;    // this flight
  std::atomic<uint32_t> flight_start_{0};
  // Pacing controller state, touched only by tick().
  std::vector<int64_t> last_spent_;
  std::vector<double> spend_rate_;  // smoothed micro-USD per second
  uint32_t last_tick_ = 0;
  std::atomic<uint32_t> flights_{0};
  HouseFiller house_;
  Ftrl model_;
  mutable EngineStats stats_;
};

}  // namespace bs
