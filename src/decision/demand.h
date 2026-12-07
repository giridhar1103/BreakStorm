// Programmatic demand plumbing shared by the live path and prefetch.
//
// Cohort: the coarse audience a bid is priced for (metro plus the primary
// segment). Coarse on purpose: bids fetched before a break are only useful
// if many viewers fall into the same few cohorts.
//
// BidCache: bundles of bids fetched ahead of a break, one bundle per pod,
// handed out once each and dropped after they expire.
//
// CohortMix: which cohorts actually end up needing programmatic fill and how
// often, learned from live traffic so prefetch knows what to buy.
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "catalog/catalog.h"
#include "decision/engine.h"
#include "decision/request.h"

namespace bs {

struct Cohort {
  uint32_t metro = 0;
  int segment = -1;  // catalog segment bit, -1 when the viewer has none
  uint64_t key() const { return (static_cast<uint64_t>(metro) << 16) | static_cast<uint16_t>(segment + 1); }
};

// No market, no audience: untargeted bundles any viewer can use.
constexpr uint64_t kPoolCohort = 0;

Cohort cohort_of(const PodRequest& req);

// Body for POST /bid on the demand partner.
std::string bid_request_body(const Catalog& cat, const Cohort& c, int slots, const std::vector<int>& durations,
                             const std::vector<std::string_view>& exclude, int pods);

// Parses {"bids":[...]}; returns false on malformed input.
bool parse_bids(std::string_view body, std::vector<Bid>& out);

class BidCache {
 public:
  // Bundles become usable at not_before (so pre-break traffic cannot eat
  // what was bought for the break) and are dropped after expires.
  void put(uint64_t cohort, std::vector<std::vector<Bid>> bundles, uint32_t not_before_unix, uint32_t expires_unix);
  // Pops one active, unexpired bundle for the cohort.
  bool take(uint64_t cohort, uint32_t now_unix, std::vector<Bid>& out);
  size_t bundles() const { return count_.load(std::memory_order_relaxed); }
  // Bundles held for the cohort that were bought for a break starting at not_before.
  int held(uint64_t cohort, uint32_t not_before_unix);
  void clear();

 private:
  struct Bundle {
    uint32_t not_before = 0;
    uint32_t expires = 0;
    std::vector<Bid> bids;
  };
  struct alignas(64) Shard {
    std::mutex mu;
    std::unordered_map<uint64_t, std::deque<Bundle>> map;
  };
  static constexpr int kShards = 16;
  Shard& shard(uint64_t k) { return shards_[k % kShards]; }
  Shard shards_[kShards];
  std::atomic<int64_t> count_{0};
};

class CohortMix {
 public:
  // Call once per decided pod; `needed` says whether it had a paid gap.
  void observe(const Cohort& c, bool needed);

  struct Share {
    Cohort cohort;
    double share = 0;  // of pods that needed programmatic
  };
  // Heaviest cohorts first, shares summing to at most 1.
  std::vector<Share> top(size_t n) const;
  // Fraction of recent pods that needed programmatic fill.
  double need_rate() const;

 private:
  struct Entry {
    Cohort cohort;
    double weight = 0;
  };
  void decay_locked();

  mutable std::mutex mu_;
  std::unordered_map<uint64_t, Entry> map_;
  double pods_ = 0;
  double needed_ = 0;
  uint64_t since_decay_ = 0;
};

}  // namespace bs
