#include "decision/demand.h"

#include <algorithm>
#include <bit>

#include "json/json.h"

namespace bs {

namespace {
constexpr uint64_t kDecayEvery = 3000;  // halve history every N pods: recent traffic matters most
}

Cohort cohort_of(const PodRequest& req) {
  Cohort c;
  c.metro = req.metro;
  for (int w = 0; w < 4; ++w) {
    if (req.segments.w[w]) {
      c.segment = w * 64 + std::countr_zero(req.segments.w[w]);
      break;
    }
  }
  return c;
}

std::string bid_request_body(const Catalog& cat, const Cohort& c, int slots, const std::vector<int>& durations,
                             const std::vector<std::string_view>& exclude, int pods) {
  std::string b = "{\"cohort\":{\"segments\":[";
  if (c.segment >= 0 && static_cast<size_t>(c.segment) < cat.segment_names.size()) {
    json::append_quoted(b, cat.segment_names[static_cast<size_t>(c.segment)]);
  }
  b += "],\"metro\":\"" + std::to_string(c.metro) + "\"},\"slots\":" + std::to_string(slots) + ",\"durations\":[";
  for (size_t i = 0; i < durations.size(); ++i) {
    if (i) b += ",";
    b += std::to_string(durations[i]);
  }
  b += "],\"exclude\":[";
  for (size_t i = 0; i < exclude.size(); ++i) {
    if (i) b += ",";
    json::append_quoted(b, exclude[i]);
  }
  b += "],\"pods\":" + std::to_string(pods) + "}";
  return b;
}

bool parse_bids(std::string_view body, std::vector<Bid>& out) {
  json::Value v;
  if (!json::parse(body, v) || !v["bids"].is_array()) return false;
  out.clear();
  out.reserve(v["bids"].size());
  for (const auto& b : v["bids"].items()) {
    Bid bid;
    bid.crid = std::string(b["crid"].as_string());
    bid.url = std::string(b["url"].as_string());
    bid.adomain = std::string(b["adomain"].as_string());
    bid.category = std::string(b["category"].as_string());
    bid.duration_s = static_cast<int>(b["duration"].as_int(0));
    bid.price = b["price"].as_number(0);
    if (bid.crid.empty() || bid.duration_s <= 0 || bid.price <= 0) continue;
    out.push_back(std::move(bid));
  }
  return true;
}

void BidCache::put(uint64_t cohort, std::vector<std::vector<Bid>> bundles, uint32_t not_before_unix,
                   uint32_t expires_unix) {
  Shard& s = shard(cohort);
  std::lock_guard<std::mutex> lock(s.mu);
  auto& q = s.map[cohort];
  for (auto& b : bundles) {
    if (b.empty()) continue;
    q.push_back(Bundle{not_before_unix, expires_unix, std::move(b)});
    count_.fetch_add(1, std::memory_order_relaxed);
  }
}

bool BidCache::take(uint64_t cohort, uint32_t now_unix, std::vector<Bid>& out) {
  Shard& s = shard(cohort);
  std::lock_guard<std::mutex> lock(s.mu);
  auto it = s.map.find(cohort);
  if (it == s.map.end()) return false;
  auto& q = it->second;
  while (!q.empty()) {
    if (q.front().not_before > now_unix) return false;  // bought for a break that has not started
    Bundle b = std::move(q.front());
    q.pop_front();
    count_.fetch_sub(1, std::memory_order_relaxed);
    if (b.expires >= now_unix) {
      out = std::move(b.bids);
      return true;
    }
  }
  return false;
}

int BidCache::held(uint64_t cohort, uint32_t not_before_unix) {
  Shard& s = shard(cohort);
  std::lock_guard<std::mutex> lock(s.mu);
  auto it = s.map.find(cohort);
  if (it == s.map.end()) return 0;
  int n = 0;
  for (const Bundle& b : it->second) n += b.not_before == not_before_unix;
  return n;
}

void BidCache::clear() {
  for (auto& s : shards_) {
    std::lock_guard<std::mutex> lock(s.mu);
    for (auto& [k, q] : s.map) count_.fetch_sub(static_cast<int64_t>(q.size()), std::memory_order_relaxed);
    s.map.clear();
  }
}

void CohortMix::observe(const Cohort& c, bool needed) {
  std::lock_guard<std::mutex> lock(mu_);
  pods_ += 1;
  if (needed) {
    needed_ += 1;
    auto& e = map_[c.key()];
    e.cohort = c;
    e.weight += 1;
  }
  if (++since_decay_ >= kDecayEvery) decay_locked();
}

void CohortMix::decay_locked() {
  since_decay_ = 0;
  pods_ *= 0.5;
  needed_ *= 0.5;
  for (auto it = map_.begin(); it != map_.end();) {
    it->second.weight *= 0.5;
    if (it->second.weight < 0.25) {
      it = map_.erase(it);
    } else {
      ++it;
    }
  }
}

std::vector<CohortMix::Share> CohortMix::top(size_t n) const {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<Share> out;
  double total = 0;
  for (const auto& [k, e] : map_) total += e.weight;
  if (total <= 0) return out;
  for (const auto& [k, e] : map_) out.push_back(Share{e.cohort, e.weight / total});
  std::sort(out.begin(), out.end(), [](const Share& a, const Share& b) {
    if (a.share != b.share) return a.share > b.share;
    return a.cohort.key() < b.cohort.key();
  });
  if (out.size() > n) out.resize(n);
  return out;
}

double CohortMix::need_rate() const {
  std::lock_guard<std::mutex> lock(mu_);
  return pods_ > 0 ? needed_ / pods_ : 0.0;
}

}  // namespace bs
