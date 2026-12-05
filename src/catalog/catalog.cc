#include "catalog/catalog.h"

#include <algorithm>
#include <charconv>
#include <climits>
#include <fstream>
#include <sstream>

#include "json/json.h"

namespace bs {

const char* bid_type_name(BidType t) {
  switch (t) {
    case BidType::Fixed: return "fixed";
    case BidType::Cpm: return "cpm";
    case BidType::Cpc: return "cpc";
    case BidType::Cpa: return "cpa";
  }
  return "fixed";
}

uint64_t SegMask::hash() const {
  uint64_t h = 0x9E3779B97F4A7C15ull;
  for (uint64_t x : w) {
    h ^= x + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  }
  return h;
}

std::shared_ptr<const Catalog> Catalog::load_file(const std::string& path, std::string* err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (err) *err = "cannot open " + path;
    return nullptr;
  }
  std::stringstream ss;
  ss << f.rdbuf();
  return load_json(ss.str(), err);
}

std::shared_ptr<const Catalog> Catalog::load_json(std::string_view text, std::string* err) {
  json::Value root;
  std::string perr;
  if (!json::parse(text, root, &perr)) {
    if (err) *err = "catalog json: " + perr;
    return nullptr;
  }
  auto cat = std::make_shared<Catalog>();
  if (!cat->build(root, err)) return nullptr;
  return cat;
}

int Catalog::segment_bit(std::string_view name) const {
  auto it = segment_index_.find(std::string(name));
  return it == segment_index_.end() ? -1 : it->second;
}

int Catalog::category_index(std::string_view name) const {
  auto it = category_index_.find(std::string(name));
  return it == category_index_.end() ? -1 : it->second;
}

int Catalog::campaign_index(std::string_view id) const {
  auto it = campaign_index_.find(std::string(id));
  return it == campaign_index_.end() ? -1 : it->second;
}

int Catalog::intern_category(std::string_view name) {
  auto [it, inserted] = category_index_.emplace(std::string(name), static_cast<int>(categories.size()));
  if (inserted) categories.emplace_back(name);
  return it->second;
}

int Catalog::intern_segment(std::string_view name, std::string* err) {
  auto it = segment_index_.find(std::string(name));
  if (it != segment_index_.end()) return it->second;
  if (segment_names.size() >= static_cast<size_t>(kMaxSegments)) {
    if (err) *err = "more than 256 distinct segments";
    return -1;
  }
  int bit = static_cast<int>(segment_names.size());
  segment_names.emplace_back(name);
  segment_index_.emplace(std::string(name), bit);
  return bit;
}

static bool parse_metro(std::string_view s, uint32_t* out) {
  auto r = std::from_chars(s.data(), s.data() + s.size(), *out);
  return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

bool Catalog::build(const json::Value& root, std::string* err) {
  auto fail = [&](std::string msg) {
    if (err) *err = std::move(msg);
    return false;
  };
  if (!root.is_object()) return fail("catalog root must be an object");

  version = std::string(root["version"].as_string("dev"));
  const auto& pol = root["policy"];
  policy.creative_cooldown_s = static_cast<int>(pol["creative_cooldown_s"].as_int(policy.creative_cooldown_s));
  policy.max_pod_s = static_cast<int>(pol["max_pod_s"].as_int(policy.max_pod_s));
  policy.flight_s = static_cast<int>(pol["flight_s"].as_int(policy.flight_s));
  policy.response_cap = pol["response_cap"].as_number(policy.response_cap);
  if (policy.flight_s <= 0 || policy.response_cap <= 0 || policy.response_cap > 1) return fail("bad policy values");

  std::unordered_map<std::string, uint32_t> adv_index;
  for (const auto& a : root["advertisers"].items()) {
    Advertiser adv;
    adv.id = std::string(a["id"].as_string());
    adv.name = std::string(a["name"].as_string(adv.id));
    std::string_view cat = a["category"].as_string();
    if (adv.id.empty() || cat.empty()) return fail("advertiser needs id and category");
    adv.category = static_cast<uint16_t>(intern_category(cat));
    if (!adv_index.emplace(adv.id, static_cast<uint32_t>(advertisers.size())).second) {
      return fail("duplicate advertiser " + adv.id);
    }
    advertisers.push_back(std::move(adv));
  }

  std::unordered_map<std::string, bool> creative_ids;
  for (const auto& c : root["campaigns"].items()) {
    Campaign cmp;
    cmp.id = std::string(c["id"].as_string());
    if (cmp.id.empty()) return fail("campaign without id");
    auto adv = adv_index.find(std::string(c["advertiser"].as_string()));
    if (adv == adv_index.end()) return fail("campaign " + cmp.id + " has unknown advertiser");
    cmp.advertiser = adv->second;
    cmp.category = advertisers[adv->second].category;
    std::string_view bt = c["bid_type"].as_string("fixed");
    if (bt == "fixed") cmp.bid_type = BidType::Fixed;
    else if (bt == "cpm") cmp.bid_type = BidType::Cpm;
    else if (bt == "cpc") cmp.bid_type = BidType::Cpc;
    else if (bt == "cpa") cmp.bid_type = BidType::Cpa;
    else return fail("campaign " + cmp.id + " has unknown bid_type");
    if (cmp.performance()) {
      cmp.bid = c[cmp.bid_type == BidType::Cpc ? "cpc" : "cpa"].as_number(0);
      if (cmp.bid <= 0) return fail("campaign " + cmp.id + " needs a positive bid");
    } else {
      cmp.cpm = c["cpm"].as_number(0);
      if (cmp.cpm <= 0) return fail("campaign " + cmp.id + " needs a positive cpm");
      cmp.bid = cmp.cpm;
    }
    double budget = c["budget"].as_number(0);
    cmp.budget_micros = budget > 0 ? static_cast<int64_t>(budget * 1e6) : 0;
    cmp.cap_max = static_cast<int>(c["freq_cap"]["max"].as_int(0));
    cmp.cap_window_s = static_cast<int>(c["freq_cap"]["window_s"].as_int(0));
    if (cmp.cap_max > 0 && cmp.cap_window_s <= 0) return fail("campaign " + cmp.id + " cap without window");
    for (const auto& s : c["segments"].items()) {
      int bit = intern_segment(s.as_string(), err);
      if (bit < 0) return false;
      cmp.segments.set(bit);
    }
    for (const auto& m : c["metros"].items()) {
      uint32_t metro = 0;
      if (m.is_number()) {
        metro = static_cast<uint32_t>(m.as_int());
      } else if (!parse_metro(m.as_string(), &metro)) {
        return fail("campaign " + cmp.id + " has a bad metro code");
      }
      cmp.metros.push_back(metro);
    }
    std::sort(cmp.metros.begin(), cmp.metros.end());
    cmp.event_id = std::string(c["event"].as_string());

    uint32_t cidx = static_cast<uint32_t>(campaigns.size());
    for (const auto& cr : c["creatives"].items()) {
      Creative creative;
      creative.id = std::string(cr["id"].as_string());
      creative.url = std::string(cr["url"].as_string());
      creative.duration_s = static_cast<int>(cr["duration"].as_int(0));
      creative.campaign = cidx;
      if (creative.id.empty() || creative.duration_s <= 0) {
        return fail("campaign " + cmp.id + " has a creative without id or duration");
      }
      if (!creative_ids.emplace(creative.id, true).second) return fail("duplicate creative " + creative.id);
      cmp.creatives.push_back(static_cast<uint32_t>(creatives.size()));
      creatives.push_back(std::move(creative));
    }
    if (cmp.creatives.empty()) return fail("campaign " + cmp.id + " has no creatives");
    if (!campaign_index_.emplace(cmp.id, static_cast<int>(cidx)).second) return fail("duplicate campaign " + cmp.id);
    campaigns.push_back(std::move(cmp));
  }

  for (const auto& h : root["house"].items()) {
    Creative creative;
    creative.id = std::string(h["id"].as_string());
    creative.url = std::string(h["url"].as_string());
    creative.duration_s = static_cast<int>(h["duration"].as_int(0));
    creative.campaign = UINT32_MAX;
    if (creative.id.empty() || creative.duration_s <= 0) return fail("house spot without id or duration");
    house.push_back(std::move(creative));
  }

  if (categories.size() > 4096) return fail("too many categories");
  return true;
}

}  // namespace bs
