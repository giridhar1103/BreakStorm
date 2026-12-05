#include "decision/engine.h"

#include <algorithm>
#include <chrono>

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
  for (size_t i = 0; i < catalog_->campaigns.size(); ++i) spent_[i].store(0, std::memory_order_relaxed);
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

Decision Engine::decide(const PodRequest& req, uint32_t now) {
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

  // 2. Eligibility.
  s.cands.clear();
  uint64_t skip_budget = 0, skip_cap = 0, skip_cool = 0;
  for (uint32_t ci = 0; ci < cat.campaigns.size(); ++ci) {
    const Campaign& c = cat.campaigns[ci];
    if (!c.event_id.empty() && c.event_id != req.event_id) continue;
    if (!c.segments.empty() && !c.segments.intersects(req.segments)) continue;
    if (!c.metros.empty() && !std::binary_search(c.metros.begin(), c.metros.end(), req.metro)) continue;
    const int64_t price = c.price_micros();
    if (c.budget_micros > 0 && spent_[ci].load(std::memory_order_relaxed) + price > c.budget_micros) {
      ++skip_budget;
      continue;
    }
    if (c.cap_max > 0 && s.cap_count[ci] >= c.cap_max) {
      ++skip_cap;
      continue;
    }
    for (uint32_t cr : c.creatives) {
      const Creative& creative = cat.creatives[cr];
      if (creative.duration_s > req.pod_dur_s) continue;
      if (!req.rqddurs.empty() &&
          !std::binary_search(req.rqddurs.begin(), req.rqddurs.end(), creative.duration_s)) {
        continue;
      }
      if (c.cpm < req.min_cpm_per_sec * creative.duration_s) continue;
      if (s.cooled[cr]) {
        ++skip_cool;
        continue;
      }
      s.cands.push_back(Candidate{cr, ci, c.category, creative.duration_s, price});
    }
  }
  for (uint32_t ci : s.touched_cmp) s.cap_count[ci] = 0;
  for (uint32_t cr : s.touched_cr) s.cooled[cr] = 0;
  s.touched_cmp.clear();
  s.touched_cr.clear();
  d.eligible = static_cast<int>(s.cands.size());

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
    if (!reserve_budget(c.campaign, c.price_micros)) {
      ++lost;
      continue;
    }
    PodSlot slot;
    slot.creative = c.creative;
    slot.duration_s = c.duration_s;
    slot.price_micros = c.price_micros;
    d.slots.push_back(slot);
    d.paid_s += c.duration_s;
    d.revenue_micros += c.price_micros;
    if (nfresh < 16) fresh[nfresh++] = Exposure{c.campaign, c.creative, now};
  }

  // 5. House fill, then slate.
  int gap = req.pod_dur_s - d.paid_s;
  for (int hi : house_.fill(gap)) {
    PodSlot slot;
    slot.creative = static_cast<uint32_t>(hi);
    slot.house = true;
    slot.duration_s = cat.house[static_cast<size_t>(hi)].duration_s;
    d.slots.push_back(slot);
    d.house_s += slot.duration_s;
  }
  d.slate_s = req.pod_dur_s - d.paid_s - d.house_s;
  for (size_t i = 0; i < d.slots.size(); ++i) d.slots[i].sequence = static_cast<int>(i) + 1;

  // 6. Remember what this household saw and guard the separation rule.
  if (req.household && nfresh > 0) freq_.record(req.household, fresh, nfresh);
  uint64_t violations = 0;
  for (size_t i = 0; i < d.slots.size(); ++i) {
    if (d.slots[i].house) continue;
    for (size_t j = 0; j < i; ++j) {
      if (d.slots[j].house) continue;
      const auto& a = cat.campaigns[cat.creatives[d.slots[i].creative].campaign];
      const auto& b = cat.campaigns[cat.creatives[d.slots[j].creative].campaign];
      if (a.category == b.category) ++violations;
    }
  }

  d.decide_ns = mono_ns() - t0;
  stats_.requests.add();
  stats_.pod_seconds.add(static_cast<uint64_t>(d.pod_s));
  stats_.paid_seconds.add(static_cast<uint64_t>(d.paid_s));
  stats_.house_seconds.add(static_cast<uint64_t>(d.house_s));
  stats_.slate_seconds.add(static_cast<uint64_t>(d.slate_s));
  if (d.slate_s > 0) stats_.pods_with_slate.add();
  stats_.revenue_micros.add(static_cast<uint64_t>(d.revenue_micros));
  if (skip_budget) stats_.skipped_budget.add(skip_budget);
  if (skip_cap) stats_.skipped_freq_cap.add(skip_cap);
  if (skip_cool) stats_.skipped_cooldown.add(skip_cool);
  if (lost) stats_.lost_budget_race.add(lost);
  if (violations) stats_.separation_violations.add(violations);
  stats_.decide_ns.record(d.decide_ns);
  return d;
}

void Engine::write_metrics(std::string& out) const {
  using namespace metrics;
  prom_counter(out, "bs_pod_requests_total", "Pod requests decided", stats_.requests.value());
  prom_counter(out, "bs_pod_seconds_total", "Break seconds requested", stats_.pod_seconds.value());
  prom_counter(out, "bs_paid_seconds_total", "Break seconds filled with paid spots", stats_.paid_seconds.value());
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
