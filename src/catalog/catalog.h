// Immutable campaign catalog. Built once from JSON, then shared read-only
// by every worker. Mutable delivery state (spend, frequency) lives elsewhere.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bs::json {
class Value;
}

namespace bs {

constexpr int kMaxSegments = 256;

struct SegMask {
  uint64_t w[4] = {0, 0, 0, 0};

  void set(int bit) { w[bit >> 6] |= uint64_t{1} << (bit & 63); }
  bool test(int bit) const { return (w[bit >> 6] >> (bit & 63)) & 1; }
  bool empty() const { return (w[0] | w[1] | w[2] | w[3]) == 0; }
  bool intersects(const SegMask& o) const {
    return ((w[0] & o.w[0]) | (w[1] & o.w[1]) | (w[2] & o.w[2]) | (w[3] & o.w[3])) != 0;
  }
  uint64_t hash() const;
};

struct Advertiser {
  std::string id;
  std::string name;
  uint16_t category = 0;
};

struct Creative {
  std::string id;
  std::string url;
  int duration_s = 0;
  uint32_t campaign = 0;  // owning campaign index, or UINT32_MAX for house spots
};

// How a campaign buys.
//   Fixed: a negotiated deal (sponsorships, upfronts). Pays its CPM, never auctioned down.
//   Cpm:   bids a CPM in the auction, pays the VCG price.
//   Cpc:   bids per click; value is bid x predicted click rate.
//   Cpa:   target cost per action; value is target x predicted action rate.
enum class BidType : uint8_t { Fixed, Cpm, Cpc, Cpa };

const char* bid_type_name(BidType t);

struct Campaign {
  std::string id;
  uint32_t advertiser = 0;
  uint16_t category = 0;
  BidType bid_type = BidType::Fixed;
  double cpm = 0.0;            // Fixed and Cpm: price per thousand impressions, USD
  double bid = 0.0;            // Cpc: USD per click. Cpa: USD per action. Otherwise equals cpm.
  int64_t budget_micros = 0;   // 0 means uncapped
  int cap_max = 0;             // impressions per household per window, 0 = no cap
  int cap_window_s = 0;
  SegMask segments;            // any-of; empty means untargeted
  std::vector<uint32_t> metros;  // sorted; empty means national
  std::string event_id;        // non-empty limits delivery to one live event
  std::vector<uint32_t> creatives;  // indexes into Catalog::creatives

  int64_t price_micros() const { return static_cast<int64_t>(cpm * 1000.0 + 0.5); }
  bool auctioned() const { return bid_type != BidType::Fixed; }
  bool performance() const { return bid_type == BidType::Cpc || bid_type == BidType::Cpa; }
  // Highest value per impression (micro-USD) this campaign can ever reach, given a
  // cap on the predicted response rate. Used to stop scanning a bucket early.
  int64_t max_value_micros(double response_cap) const {
    return performance() ? static_cast<int64_t>(bid * response_cap * 1e6) : price_micros();
  }
};

struct Policy {
  int creative_cooldown_s = 1200;  // same creative not shown to a household again within this
  int max_pod_s = 300;
  int flight_s = 3600;             // pacing horizon: budgets should last this long
  double response_cap = 0.10;      // predicted response rates are clamped here when valuing bids
};

class Catalog {
 public:
  static std::shared_ptr<const Catalog> load_file(const std::string& path, std::string* err);
  static std::shared_ptr<const Catalog> load_json(std::string_view text, std::string* err);

  // Segment bit for a name, or -1 when the catalog never mentions it.
  int segment_bit(std::string_view name) const;
  // Index of a category name, or -1.
  int category_index(std::string_view name) const;
  // Index of a campaign id, or -1.
  int campaign_index(std::string_view id) const;

  std::vector<Advertiser> advertisers;
  std::vector<Campaign> campaigns;
  std::vector<Creative> creatives;      // campaign creatives
  std::vector<Creative> house;          // unpaid filler spots (promos, PSAs)
  std::vector<std::string> categories;  // separation groups
  std::vector<std::string> segment_names;
  Policy policy;
  std::string version;

 private:
  bool build(const json::Value& root, std::string* err);
  int intern_category(std::string_view name);
  int intern_segment(std::string_view name, std::string* err);

  std::unordered_map<std::string, int> segment_index_;
  std::unordered_map<std::string, int> category_index_;
  std::unordered_map<std::string, int> campaign_index_;
};

}  // namespace bs
