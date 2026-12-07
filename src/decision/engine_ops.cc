// Engine pieces around the core decision: programmatic fill, finishing a
// pod, learning from outcomes, budget pacing and metrics.
#include <algorithm>
#include <chrono>
#include <cmath>

#include "common/hash.h"
#include "decision/engine.h"
#include "model/features.h"

namespace bs {

namespace {

uint64_t mono_ns() {
  using namespace std::chrono;
  return static_cast<uint64_t>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

thread_local std::vector<Candidate> tl_prog;
thread_local PodBuilder::Scratch tl_prog_scratch;

}  // namespace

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

  auto& cands = tl_prog;
  cands.clear();
  for (size_t i = 0; i < bids.size(); ++i) {
    const Bid& b = bids[i];
    if (b.duration_s <= 0 || b.duration_s > gap || b.price <= 0) continue;
    if (!req.rqddurs.empty() && !std::binary_search(req.rqddurs.begin(), req.rqddurs.end(), b.duration_s)) continue;
    if (b.price < req.min_cpm_per_sec * b.duration_s) continue;
    uint16_t catg = bid_category(b.category);
    if (std::find(d.used_categories.begin(), d.used_categories.end(), catg) != d.used_categories.end()) continue;
    cands.push_back(Candidate{static_cast<uint32_t>(i), 0, catg, b.duration_s, static_cast<int64_t>(b.price * 1000.0 + 0.5)});
  }
  PodPlan plan = PodBuilder::solve(cands.data(), static_cast<int>(cands.size()), gap, slots_left, tl_prog_scratch);
  for (int idx : plan.chosen) {
    const Candidate& c = cands[static_cast<size_t>(idx)];
    const Bid& b = bids[c.creative];
    PodSlot slot;
    slot.creative = static_cast<uint32_t>(d.prog.size());
    slot.source = SlotSource::Programmatic;
    slot.bid_type = BidType::Cpm;
    slot.duration_s = c.duration_s;
    slot.value_micros = c.price_micros;
    slot.price_micros = c.price_micros;  // the exchange already ran its own auction
    slot.category = c.category;
    d.prog.push_back(b);
    d.slots.push_back(slot);
    d.used_categories.push_back(c.category);
    d.paid_s += c.duration_s;
    d.prog_s += c.duration_s;
    d.revenue_micros += c.price_micros;
    d.welfare_micros += c.price_micros;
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
  stats_.welfare_micros.add(static_cast<uint64_t>(d.welfare_micros));
  if (violations) stats_.separation_violations.add(violations);
  stats_.decide_ns.record(d.decide_ns);
}

Decision Engine::decide(const PodRequest& req, uint32_t now) {
  Decision d = decide_direct(req, now);
  finish(d, req);
  return d;
}

double Engine::predict(const PodRequest& req, uint32_t campaign, uint32_t creative, int exposures, uint32_t now) const {
  FeatureContext ctx{&req.segments, req.metro, daypart_of(now), req.live};
  uint64_t f[kMaxFeatures];
  int n = extract_features(ctx, *catalog_, campaign, creative, exposures, 1, f);
  return model_.predict(f, n);
}

void Engine::learn(const PodRequest& req, const PodSlot& slot, bool responded, uint32_t now) {
  if (slot.source != SlotSource::Direct || slot.campaign == UINT32_MAX) return;
  // Train on the position the spot actually ran in; ranking always asks for slot 1.
  FeatureContext ctx{&req.segments, req.metro, daypart_of(now), req.live};
  uint64_t f[kMaxFeatures];
  int n = extract_features(ctx, *catalog_, slot.campaign, slot.creative, slot.exposures, slot.sequence, f);
  const double p = model_.predict(f, n);
  model_.observe(p, responded ? 1 : 0);
  model_.update(f, n, p, responded ? 1 : 0);
  stats_.learned.add();
  if (responded) {
    stats_.responses.add();
    responses_[slot.campaign].fetch_add(1, std::memory_order_relaxed);
  }
}

void Engine::set_holdout(double frac) {
  frac = frac < 0 ? 0 : (frac > 0.5 ? 0.5 : frac);
  holdout_bp_.store(static_cast<uint32_t>(frac * 10000 + 0.5), std::memory_order_relaxed);
}

bool Engine::held_out(uint64_t household, uint32_t campaign) const {
  const uint32_t bp = holdout_bp_.load(std::memory_order_relaxed);
  if (!bp || !household) return false;
  // Stable per (household, campaign), independent across campaigns, and
  // unrelated to anything the ranking sees.
  return mix64(household ^ mix64(0xB5AD4ECEDA1CE2A9ull + campaign)) % 10000 < bp;
}

void Engine::record_outcome(uint32_t campaign, bool exposed, bool converted, double true_incremental,
                            double true_total) {
  if (campaign >= catalog_->campaigns.size()) return;
  LiftCell& c = lift_[campaign];
  if (exposed) {
    c.exposed.fetch_add(1, std::memory_order_relaxed);
    if (converted) c.exposed_conv.fetch_add(1, std::memory_order_relaxed);
    c.true_incr_ppb.fetch_add(static_cast<uint64_t>(true_incremental * 1e9), std::memory_order_relaxed);
    c.true_total_ppb.fetch_add(static_cast<uint64_t>(true_total * 1e9), std::memory_order_relaxed);
  } else {
    c.ghosts.fetch_add(1, std::memory_order_relaxed);
    if (converted) c.ghost_conv.fetch_add(1, std::memory_order_relaxed);
  }
}

void Engine::apply_remote_exposure(uint64_t household, uint32_t campaign, uint32_t creative, uint32_t ts) {
  if (!household || campaign >= catalog_->campaigns.size() || creative >= catalog_->creatives.size()) return;
  const Exposure e{campaign, creative, ts};
  freq_.record(household, &e, 1);
}

LiftStats Engine::lift(uint32_t campaign) const {
  const LiftCell& c = lift_[campaign];
  LiftStats s;
  s.exposed = c.exposed.load(std::memory_order_relaxed);
  s.exposed_conv = c.exposed_conv.load(std::memory_order_relaxed);
  s.ghosts = c.ghosts.load(std::memory_order_relaxed);
  s.ghost_conv = c.ghost_conv.load(std::memory_order_relaxed);
  s.true_incremental = c.true_incr_ppb.load(std::memory_order_relaxed) / 1e9;
  s.true_total = c.true_total_ppb.load(std::memory_order_relaxed) / 1e9;
  return s;
}

CampaignStats Engine::campaign_stats(uint32_t campaign) const {
  CampaignStats s;
  s.impressions = impressions_[campaign].load(std::memory_order_relaxed);
  s.responses = responses_[campaign].load(std::memory_order_relaxed);
  s.spent_micros = spent_[campaign].load(std::memory_order_relaxed);
  s.pace = pace_[campaign].load(std::memory_order_relaxed);
  return s;
}

void Engine::tick(uint32_t now) {
  // Throttle by spend rate. Each second, compare the rate that would spend the
  // rest of the budget evenly over the rest of the flight with the rate the
  // campaign is actually spending at (smoothed), and move its bid multiplier
  // by the square root of their ratio, at most 25% up or 20% down per step.
  // Simple controllers like this still hold their own against learned pacers
  // in recent autobidding benchmarks, and they are easy to reason about.
  uint32_t start = flight_start_.load(std::memory_order_relaxed);
  if (start == 0) {
    flight_start_.compare_exchange_strong(start, now);
    start = flight_start_.load(std::memory_order_relaxed);
  }
  const Catalog& cat = *catalog_;
  if (last_spent_.size() != cat.campaigns.size()) {
    last_spent_.assign(cat.campaigns.size(), 0);
    spend_rate_.assign(cat.campaigns.size(), 0.0);
    last_tick_ = now;
    return;
  }
  // Budgets are per flight, like daily budgets; when a flight ends the next one
  // starts fresh. The demo compresses a day into policy.flight_s.
  if (now >= start + static_cast<uint32_t>(cat.policy.flight_s)) {
    flight_start_.store(now, std::memory_order_relaxed);
    start = now;
    for (size_t i = 0; i < cat.campaigns.size(); ++i) {
      impressions_[i].store(0, std::memory_order_relaxed);
      responses_[i].store(0, std::memory_order_relaxed);
      spent_[i].store(0, std::memory_order_relaxed);
      surplus_[i].store(0, std::memory_order_relaxed);
      if (i < shade_last_surplus_.size()) shade_last_surplus_[i] = 0;
      last_spent_[i] = 0;
      if (!cat.campaigns[i].auctioned()) continue;
      pace_[i].store(1.0f, std::memory_order_relaxed);
      spend_rate_[i] = 0;
    }
    flights_.fetch_add(1, std::memory_order_relaxed);
  }
  learn_shades(now);
  const double dt = std::max<double>(1.0, static_cast<double>(now - last_tick_));
  last_tick_ = now;
  const double end = static_cast<double>(start) + cat.policy.flight_s;
  const double remaining_s = std::max(1.0, end - static_cast<double>(now));
  for (size_t i = 0; i < cat.campaigns.size(); ++i) {
    const Campaign& c = cat.campaigns[i];
    const int64_t spent = spent_[i].load(std::memory_order_relaxed);
    const double observed = static_cast<double>(spent - last_spent_[i]) / dt;
    last_spent_[i] = spent;
    spend_rate_[i] = 0.7 * spend_rate_[i] + 0.3 * observed;
    if (!c.auctioned() || c.budget_micros <= 0) continue;
    const double left = static_cast<double>(c.budget_micros - spent);
    if (left <= 0) continue;  // budget gone; eligibility already stops it
    const double wanted = left / remaining_s;
    double step = spend_rate_[i] > 1e-9 ? std::sqrt(wanted / spend_rate_[i]) : 1.25;
    step = std::clamp(step, 0.8, 1.25);
    const double next = std::clamp(pace_[i].load(std::memory_order_relaxed) * step, 0.02, 1.0);
    pace_[i].store(static_cast<float>(next), std::memory_order_relaxed);
  }
}

void Engine::learn_shades(uint32_t now) {
  // Every epoch, score each auction campaign's current shading level by the
  // surplus it earned, then pick the next level: mostly the best so far,
  // sometimes a random one. Untried levels go first.
  static constexpr float kLevels[kShadeArms] = {0.4f, 0.5f, 0.6f, 0.7f, 0.8f, 0.9f, 1.0f};
  constexpr uint32_t kEpochS = 10;
  constexpr double kExplore = 0.1;
  const Catalog& cat = *catalog_;
  const size_t n = cat.campaigns.size();
  const bool on = learn_shading() && !vcg();
  if (shade_q_.size() != n) {
    shade_q_.assign(n, {});
    shade_pulls_.assign(n, {});
    shade_arm_.assign(n, kShadeArms - 1);
    shade_last_surplus_.assign(n, 0);
    shade_epoch_start_ = now;
  }
  if (!on) {
    for (size_t i = 0; i < n; ++i) {
      if (shade_[i].load(std::memory_order_relaxed) != 1.0f) shade_[i].store(1.0f, std::memory_order_relaxed);
    }
    shade_epoch_start_ = now;
    return;
  }
  if (now - shade_epoch_start_ < kEpochS) return;
  shade_epoch_start_ = now;
  auto next_rand = [this]() {
    shade_rng_ ^= shade_rng_ << 13;
    shade_rng_ ^= shade_rng_ >> 7;
    shade_rng_ ^= shade_rng_ << 17;
    return static_cast<double>(shade_rng_ >> 11) / 9007199254740992.0;
  };
  for (size_t i = 0; i < n; ++i) {
    if (!cat.campaigns[i].auctioned()) continue;
    const int64_t total = surplus_[i].load(std::memory_order_relaxed);
    const double reward = static_cast<double>(total - shade_last_surplus_[i]);
    shade_last_surplus_[i] = total;
    const int a = shade_arm_[i];
    shade_pulls_[i][a] += 1;
    shade_q_[i][a] += (reward - shade_q_[i][a]) / shade_pulls_[i][a];
    int next = -1;
    for (int k = 0; k < kShadeArms && next < 0; ++k) {
      if (shade_pulls_[i][k] == 0) next = k;
    }
    if (next < 0) {
      if (next_rand() < kExplore) {
        next = static_cast<int>(next_rand() * kShadeArms) % kShadeArms;
      } else {
        next = 0;
        for (int k = 1; k < kShadeArms; ++k) {
          if (shade_q_[i][k] > shade_q_[i][next]) next = k;
        }
      }
    }
    shade_arm_[i] = next;
    shade_[i].store(kLevels[next], std::memory_order_relaxed);
  }
}

std::vector<PacingRow> Engine::pacing(uint32_t now) const {
  const Catalog& cat = *catalog_;
  const uint32_t start = flight_start_.load(std::memory_order_relaxed);
  const double frac = start ? std::clamp(static_cast<double>(now - start) / cat.policy.flight_s, 0.0, 1.0) : 0.0;
  std::vector<PacingRow> rows;
  for (size_t i = 0; i < cat.campaigns.size(); ++i) {
    const Campaign& c = cat.campaigns[i];
    if (!c.auctioned() || c.budget_micros <= 0) continue;
    PacingRow r;
    r.campaign = static_cast<uint32_t>(i);
    r.budget_micros = c.budget_micros;
    r.spent_micros = spent_[i].load(std::memory_order_relaxed);
    r.target_micros = static_cast<int64_t>(frac * static_cast<double>(c.budget_micros));
    r.pace = pace_[i].load(std::memory_order_relaxed);
    rows.push_back(r);
  }
  return rows;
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
  prom_counter(out, "bs_welfare_micros_total", "Value of paid spots to advertisers, micro-USD",
               stats_.welfare_micros.value());
  prom_counter(out, "bs_skipped_budget_total", "Campaigns skipped for exhausted budget", stats_.skipped_budget.value());
  prom_counter(out, "bs_skipped_freq_cap_total", "Campaigns skipped by household frequency cap",
               stats_.skipped_freq_cap.value());
  prom_counter(out, "bs_skipped_cooldown_total", "Creatives skipped by cooldown", stats_.skipped_cooldown.value());
  prom_counter(out, "bs_lost_budget_race_total", "Chosen spots dropped at budget commit",
               stats_.lost_budget_race.value());
  prom_counter(out, "bs_separation_violations_total", "Same-category pairs in a pod (should stay 0)",
               stats_.separation_violations.value());
  prom_counter(out, "bs_model_updates_total", "Outcomes the response model learned from", stats_.learned.value());
  prom_counter(out, "bs_responses_total", "Spots that got a response", stats_.responses.value());
  prom_counter(out, "bs_ghosts_total", "Spots held back for a holdout group", stats_.ghosts.value());
  prom_gauge(out, "bs_freq_households", "Households held in the frequency store", static_cast<double>(freq_.occupied()));
  prom_counter(out, "bs_freq_evictions_total", "Households evicted from the frequency store", freq_.evictions());
  prom_latency_summary(out, "bs_decide_seconds", "Decision time inside the engine", stats_.decide_ns.snapshot());
}

}  // namespace bs
