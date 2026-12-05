#include "decision/engine.h"

#include <algorithm>
#include <chrono>

#include "common/hash.h"

namespace bs {

namespace {

uint64_t mono_ns() {
  using namespace std::chrono;
  return static_cast<uint64_t>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

uint32_t longest_window(const Catalog& cat) {
  uint32_t w = static_cast<uint32_t>(std::max(0, cat.policy.creative_cooldown_s));
  for (const auto& c : cat.campaigns) w = std::max(w, static_cast<uint32_t>(std::max(0, c.cap_window_s)));
  return w;
}

std::vector<int> house_durations(const Catalog& cat) {
  std::vector<int> d;
  for (const auto& h : cat.house) d.push_back(h.duration_s);
  return d;
}

// Per-thread scratch so the hot path does not allocate after warm-up.
struct ThreadScratch {
  std::vector<Candidate> cands;
  std::vector<uint8_t> cap_count;     // exposures in window, per campaign
  std::vector<uint8_t> cooled;        // 1 when the creative is still cooling down
  std::vector<uint32_t> touched_cmp;
  std::vector<uint32_t> touched_cr;
  PodBuilder::Scratch pod;
};

thread_local ThreadScratch tl;

}  // namespace

Engine::Engine(std::shared_ptr<const Catalog> catalog, EngineOptions opts)
    : catalog_(std::move(catalog)),
      freq_(opts.freq_capacity, longest_window(*catalog_)),
      spent_(new std::atomic<int64_t>[catalog_->campaigns.size()]),
      house_(house_durations(*catalog_), catalog_->policy.max_pod_s) {
  const Catalog& cat = *catalog_;
  for (size_t i = 0; i < cat.campaigns.size(); ++i) spent_[i].store(0, std::memory_order_relaxed);

  std::vector<int> slot_of(static_cast<size_t>(std::max(1, cat.policy.max_pod_s)) + 1, -1);
  hot_creatives_.resize(cat.creatives.size());
  for (size_t i = 0; i < cat.creatives.size(); ++i) {
    int d = std::min(cat.creatives[i].duration_s, cat.policy.max_pod_s);
    if (slot_of[static_cast<size_t>(d)] < 0) slot_of[static_cast<size_t>(d)] = n_dur_slots_++;
    hot_creatives_[i].duration_s = static_cast<uint16_t>(cat.creatives[i].duration_s);
    hot_creatives_[i].dur_slot = static_cast<uint16_t>(slot_of[static_cast<size_t>(d)]);
  }

  hot_.resize(cat.campaigns.size());
  for (size_t i = 0; i < cat.campaigns.size(); ++i) {
    const Campaign& c = cat.campaigns[i];
    HotCampaign& h = hot_[i];
    h.segments = c.segments;
    h.price_micros = c.price_micros();
    h.budget_micros = c.budget_micros;
    h.first_creative = c.creatives.front();  // a campaign's creatives are contiguous
    h.n_creatives = static_cast<uint8_t>(std::min<size_t>(c.creatives.size(), 255));
    h.category = c.category;
    h.cap_max = static_cast<uint8_t>(std::clamp(c.cap_max, 0, 255));
    h.flags = static_cast<uint8_t>((c.segments.empty() ? 0 : kHasSegments) | (c.metros.empty() ? 0 : kHasMetros) |
                                   (c.event_id.empty() ? 0 : kHasEvent));
  }

  slot_duration_.assign(static_cast<size_t>(n_dur_slots_), 0);
  for (size_t d = 0; d < slot_of.size(); ++d) {
    if (slot_of[d] >= 0) slot_duration_[static_cast<size_t>(slot_of[d])] = static_cast<int>(d);
  }
  const size_t n_buckets = cat.categories.size() * static_cast<size_t>(n_dur_slots_);
  std::vector<std::vector<BucketItem>> buckets(n_buckets);
  for (size_t cr = 0; cr < cat.creatives.size(); ++cr) {
    uint32_t ci = cat.creatives[cr].campaign;
    size_t key = static_cast<size_t>(hot_[ci].category) * static_cast<size_t>(n_dur_slots_) + hot_creatives_[cr].dur_slot;
    buckets[key].push_back(BucketItem{static_cast<uint32_t>(cr), ci});
  }
  bucket_start_.assign(n_buckets + 1, 0);
  for (size_t b = 0; b < n_buckets; ++b) {
    std::sort(buckets[b].begin(), buckets[b].end(), [&](const BucketItem& x, const BucketItem& y) {
      if (hot_[x.campaign].price_micros != hot_[y.campaign].price_micros) {
        return hot_[x.campaign].price_micros > hot_[y.campaign].price_micros;
      }
      return x.creative < y.creative;
    });
    bucket_start_[b] = static_cast<uint32_t>(bucket_items_.size());
    bucket_items_.insert(bucket_items_.end(), buckets[b].begin(), buckets[b].end());
  }
  bucket_start_[n_buckets] = static_cast<uint32_t>(bucket_items_.size());
}

bool Engine::reserve_budget(uint32_t campaign, int64_t price) {
  int64_t budget = catalog_->campaigns[campaign].budget_micros;
  if (budget == 0) {
    spent_[campaign].fetch_add(price, std::memory_order_relaxed);
    return true;
  }
  int64_t cur = spent_[campaign].load(std::memory_order_relaxed);
  while (cur + price <= budget) {
    if (spent_[campaign].compare_exchange_weak(cur, cur + price, std::memory_order_relaxed)) return true;
  }
  return false;
}

Decision Engine::decide_direct(const PodRequest& req, uint32_t now, bool commit) {
  const uint64_t t0 = mono_ns();
  const Catalog& cat = *catalog_;
  Decision d;
  d.pod_s = req.pod_dur_s;

  ThreadScratch& s = tl;
  if (s.cap_count.size() != cat.campaigns.size()) s.cap_count.assign(cat.campaigns.size(), 0);
  if (s.cooled.size() != cat.creatives.size()) s.cooled.assign(cat.creatives.size(), 0);

  // 1. Household history -> per-campaign counts and cooling creatives.
  Exposure hist[FreqStore::kRing];
  int nh = req.household ? freq_.snapshot(req.household, now, hist) : 0;
  const uint32_t cooldown = static_cast<uint32_t>(std::max(0, cat.policy.creative_cooldown_s));
  for (int i = 0; i < nh; ++i) {
    const Exposure& e = hist[i];
    if (e.campaign >= cat.campaigns.size() || e.creative >= cat.creatives.size()) continue;
    const Campaign& c = cat.campaigns[e.campaign];
    if (c.cap_max > 0 && now - e.ts < static_cast<uint32_t>(c.cap_window_s)) {
      if (s.cap_count[e.campaign] == 0) s.touched_cmp.push_back(e.campaign);
      if (s.cap_count[e.campaign] < 255) ++s.cap_count[e.campaign];
    }
    if (now - e.ts < cooldown && !s.cooled[e.creative]) {
      s.cooled[e.creative] = 1;
      s.touched_cr.push_back(e.creative);
    }
  }

  // 2. Eligibility. Buckets are (category, duration) sorted by price, so the
  // first eligible spot in a bucket is that bucket's best and we stop there.
  // Prices only fall further down a bucket, so the floor check can stop the
  // bucket too. The answer is identical to scanning every spot.
  s.cands.clear();
  uint64_t skip_budget = 0, skip_cap = 0, skip_cool = 0;
  int scanned = 0;
  const double floor_micros_per_s = req.min_cpm_per_sec * 1000.0;
  const size_t n_cats = cat.categories.size();
  for (int slot = 0; slot < n_dur_slots_; ++slot) {
    const int dur = slot_duration_[static_cast<size_t>(slot)];
    if (dur > req.pod_dur_s) continue;
    if (!req.rqddurs.empty() && !std::binary_search(req.rqddurs.begin(), req.rqddurs.end(), dur)) continue;
    const double floor_micros = floor_micros_per_s * dur;
    for (size_t catg = 0; catg < n_cats; ++catg) {
      const size_t key = catg * static_cast<size_t>(n_dur_slots_) + static_cast<size_t>(slot);
      const uint32_t end = bucket_start_[key + 1];
      for (uint32_t i = bucket_start_[key]; i < end; ++i) {
        const BucketItem& it = bucket_items_[i];
        const HotCampaign& h = hot_[it.campaign];
        ++scanned;
        if (static_cast<double>(h.price_micros) < floor_micros) break;
        if (h.flags) {
          if ((h.flags & kHasSegments) && !h.segments.intersects(req.segments)) continue;
          const Campaign& c = cat.campaigns[it.campaign];
          if ((h.flags & kHasEvent) && c.event_id != req.event_id) continue;
          if ((h.flags & kHasMetros) && !std::binary_search(c.metros.begin(), c.metros.end(), req.metro)) continue;
        }
        if (h.budget_micros > 0 &&
            spent_[it.campaign].load(std::memory_order_relaxed) + h.price_micros > h.budget_micros) {
          ++skip_budget;
          continue;
        }
        if (h.cap_max > 0 && s.cap_count[it.campaign] >= h.cap_max) {
          ++skip_cap;
          continue;
        }
        if (s.cooled[it.creative]) {
          ++skip_cool;
          continue;
        }
        s.cands.push_back(Candidate{it.creative, it.campaign, h.category, dur, h.price_micros});
        break;
      }
    }
  }
  for (uint32_t ci : s.touched_cmp) s.cap_count[ci] = 0;
  for (uint32_t cr : s.touched_cr) s.cooled[cr] = 0;
  s.touched_cmp.clear();
  s.touched_cr.clear();
  d.eligible = static_cast<int>(s.cands.size());
  d.scanned = scanned;

  // 3. Solve.
  PodPlan plan = PodBuilder::solve(s.cands.data(), static_cast<int>(s.cands.size()), req.pod_dur_s, req.max_slots, s.pod);

  // 4. Commit spend; drop any spot whose budget ran out in the meantime.
  std::sort(plan.chosen.begin(), plan.chosen.end(), [&](int a, int b) {
    if (s.cands[a].price_micros != s.cands[b].price_micros) return s.cands[a].price_micros > s.cands[b].price_micros;
    return s.cands[a].creative < s.cands[b].creative;
  });
  Exposure fresh[16];
  int nfresh = 0;
  uint64_t lost = 0;
  for (int idx : plan.chosen) {
    const Candidate& c = s.cands[idx];
    if (commit && !reserve_budget(c.campaign, c.price_micros)) {
      ++lost;
      continue;
    }
    PodSlot slot;
    slot.creative = c.creative;
    slot.duration_s = c.duration_s;
    slot.price_micros = c.price_micros;
    slot.category = c.category;
    d.slots.push_back(slot);
    d.paid_s += c.duration_s;
    d.revenue_micros += c.price_micros;
    if (nfresh < 16) fresh[nfresh++] = Exposure{c.campaign, c.creative, now};
  }

  for (const PodSlot& sl : d.slots) d.used_categories.push_back(sl.category);
  if (!commit) return d;
  if (req.household && nfresh > 0) freq_.record(req.household, fresh, nfresh);
  if (skip_budget) stats_.skipped_budget.add(skip_budget);
  if (skip_cap) stats_.skipped_freq_cap.add(skip_cap);
  if (skip_cool) stats_.skipped_cooldown.add(skip_cool);
  if (lost) stats_.lost_budget_race.add(lost);
  d.decide_ns += mono_ns() - t0;
  return d;
}

uint16_t Engine::bid_category(std::string_view name) const {
  int idx = catalog_->category_index(name);
  if (idx >= 0) return static_cast<uint16_t>(idx);
  // Unknown to the catalog: still keep two such bids apart from each other.
  return static_cast<uint16_t>(0x8000u | (hash_id(name) & 0x7fffu));
}

int Engine::fill_programmatic(Decision& d, const PodRequest& req, const std::vector<Bid>& bids) {
  const uint64_t t0 = mono_ns();
  const int gap = req.pod_dur_s - d.paid_s;
  const int slots_left = req.max_slots - static_cast<int>(d.slots.size());
  if (gap <= 0 || slots_left <= 0 || bids.empty()) return 0;

  ThreadScratch& s = tl;
  s.cands.clear();
  for (size_t i = 0; i < bids.size(); ++i) {
    const Bid& b = bids[i];
    if (b.duration_s <= 0 || b.duration_s > gap || b.price <= 0) continue;
    if (!req.rqddurs.empty() && !std::binary_search(req.rqddurs.begin(), req.rqddurs.end(), b.duration_s)) continue;
    if (b.price < req.min_cpm_per_sec * b.duration_s) continue;
    uint16_t catg = bid_category(b.category);
    if (std::find(d.used_categories.begin(), d.used_categories.end(), catg) != d.used_categories.end()) continue;
    s.cands.push_back(Candidate{static_cast<uint32_t>(i), 0, catg, b.duration_s,
                                static_cast<int64_t>(b.price * 1000.0 + 0.5)});
  }
  PodPlan plan = PodBuilder::solve(s.cands.data(), static_cast<int>(s.cands.size()), gap, slots_left, s.pod);
  for (int idx : plan.chosen) {
    const Candidate& c = s.cands[static_cast<size_t>(idx)];
    const Bid& b = bids[c.creative];
    PodSlot slot;
    slot.creative = static_cast<uint32_t>(d.prog.size());
    slot.source = SlotSource::Programmatic;
    slot.duration_s = c.duration_s;
    slot.price_micros = c.price_micros;
    slot.category = c.category;
    d.prog.push_back(b);
    d.slots.push_back(slot);
    d.used_categories.push_back(c.category);
    d.paid_s += c.duration_s;
    d.prog_s += c.duration_s;
    d.revenue_micros += c.price_micros;
  }
  d.decide_ns += mono_ns() - t0;
  return static_cast<int>(plan.chosen.size());
}

void Engine::finish(Decision& d, const PodRequest& req) {
  const uint64_t t0 = mono_ns();
  const Catalog& cat = *catalog_;
  // Paid spots ordered by price so the best one opens the break.
  std::stable_sort(d.slots.begin(), d.slots.end(),
                   [](const PodSlot& a, const PodSlot& b) { return a.price_micros > b.price_micros; });
  int gap = req.pod_dur_s - d.paid_s;
  for (int hi : house_.fill(gap)) {
    PodSlot slot;
    slot.creative = static_cast<uint32_t>(hi);
    slot.source = SlotSource::House;
    slot.duration_s = cat.house[static_cast<size_t>(hi)].duration_s;
    d.slots.push_back(slot);
    d.house_s += slot.duration_s;
  }
  d.slate_s = req.pod_dur_s - d.paid_s - d.house_s;
  for (size_t i = 0; i < d.slots.size(); ++i) d.slots[i].sequence = static_cast<int>(i) + 1;

  uint64_t violations = 0;
  for (size_t i = 0; i < d.slots.size(); ++i) {
    if (d.slots[i].source == SlotSource::House) continue;
    for (size_t j = 0; j < i; ++j) {
      if (d.slots[j].source != SlotSource::House && d.slots[i].category == d.slots[j].category) ++violations;
    }
  }

  d.decide_ns += mono_ns() - t0;
  stats_.requests.add();
  stats_.pod_seconds.add(static_cast<uint64_t>(d.pod_s));
  stats_.paid_seconds.add(static_cast<uint64_t>(d.paid_s));
  stats_.prog_seconds.add(static_cast<uint64_t>(d.prog_s));
  stats_.house_seconds.add(static_cast<uint64_t>(d.house_s));
  stats_.slate_seconds.add(static_cast<uint64_t>(d.slate_s));
  if (d.slate_s > 0) stats_.pods_with_slate.add();
  stats_.revenue_micros.add(static_cast<uint64_t>(d.revenue_micros));
  if (violations) stats_.separation_violations.add(violations);
  stats_.decide_ns.record(d.decide_ns);
}

Decision Engine::decide(const PodRequest& req, uint32_t now) {
  Decision d = decide_direct(req, now);
  finish(d, req);
  return d;
}

void Engine::write_metrics(std::string& out) const {
  using namespace metrics;
  prom_counter(out, "bs_pod_requests_total", "Pod requests decided", stats_.requests.value());
  prom_counter(out, "bs_pod_seconds_total", "Break seconds requested", stats_.pod_seconds.value());
  prom_counter(out, "bs_paid_seconds_total", "Break seconds filled with paid spots", stats_.paid_seconds.value());
  prom_counter(out, "bs_programmatic_seconds_total", "Break seconds filled with programmatic bids",
               stats_.prog_seconds.value());
  prom_counter(out, "bs_house_seconds_total", "Break seconds filled with house spots", stats_.house_seconds.value());
  prom_counter(out, "bs_slate_seconds_total", "Break seconds left as slate", stats_.slate_seconds.value());
  prom_counter(out, "bs_pods_with_slate_total", "Pods that ended with any slate", stats_.pods_with_slate.value());
  prom_counter(out, "bs_revenue_micros_total", "Revenue booked, micro-USD", stats_.revenue_micros.value());
  prom_counter(out, "bs_skipped_budget_total", "Campaigns skipped for exhausted budget", stats_.skipped_budget.value());
  prom_counter(out, "bs_skipped_freq_cap_total", "Campaigns skipped by household frequency cap",
               stats_.skipped_freq_cap.value());
  prom_counter(out, "bs_skipped_cooldown_total", "Creatives skipped by cooldown", stats_.skipped_cooldown.value());
  prom_counter(out, "bs_lost_budget_race_total", "Chosen spots dropped at budget commit",
               stats_.lost_budget_race.value());
  prom_counter(out, "bs_separation_violations_total", "Same-category pairs in a pod (should stay 0)",
               stats_.separation_violations.value());
  prom_gauge(out, "bs_freq_households", "Households held in the frequency store", static_cast<double>(freq_.occupied()));
  prom_counter(out, "bs_freq_evictions_total", "Households evicted from the frequency store", freq_.evictions());
  prom_latency_summary(out, "bs_decide_seconds", "Decision time inside the engine", stats_.decide_ns.snapshot());
}

}  // namespace bs
