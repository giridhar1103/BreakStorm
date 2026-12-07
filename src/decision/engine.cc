#include "decision/engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "common/hash.h"
#include "model/features.h"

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
  std::vector<float> resp;            // predicted response, parallel to cands
  std::vector<Candidate> without;     // candidate set minus one campaign, for VCG
  std::vector<Candidate> runner;      // best spot from a different campaign, per bucket (parallel to cands)
  std::vector<float> runner_resp;     // its predicted response
  std::vector<uint8_t> cap_count;     // exposures inside the cap window, per campaign
  std::vector<uint8_t> seen;          // recent exposures, per campaign (fatigue feature)
  std::vector<uint8_t> cooled;        // 1 when the creative is still cooling down
  std::vector<uint32_t> touched_cmp;
  std::vector<uint32_t> touched_cr;
  std::vector<size_t> bucket_rows;    // explain: rows of eligible items in the current bucket
  PodBuilder::Scratch pod;
};

thread_local ThreadScratch tl;

}  // namespace

const char* verdict_name(Verdict v) {
  switch (v) {
    case Verdict::Won: return "won";
    case Verdict::Outranked: return "outranked";
    case Verdict::NotChosen: return "not_in_best_pod";
    case Verdict::Event: return "wrong_event";
    case Verdict::Audience: return "audience";
    case Verdict::Market: return "market";
    case Verdict::Budget: return "budget";
    case Verdict::FreqCap: return "frequency_cap";
    case Verdict::Cooldown: return "creative_cooldown";
    case Verdict::Duration: return "duration";
    case Verdict::BelowFloor: return "below_floor";
    case Verdict::Holdout: return "holdout";
  }
  return "unknown";
}

Engine::Engine(std::shared_ptr<const Catalog> catalog, EngineOptions opts)
    : catalog_(std::move(catalog)),
      opts_(opts),
      freq_(opts.freq_capacity, longest_window(*catalog_)),
      spent_(new std::atomic<int64_t>[catalog_->campaigns.size()]),
      pace_(new std::atomic<float>[catalog_->campaigns.size()]),
      shade_(new std::atomic<float>[catalog_->campaigns.size()]),
      surplus_(new std::atomic<int64_t>[catalog_->campaigns.size()]),
      impressions_(new std::atomic<uint64_t>[catalog_->campaigns.size()]),
      responses_(new std::atomic<uint64_t>[catalog_->campaigns.size()]),
      lift_(new LiftCell[catalog_->campaigns.size()]),
      house_(house_durations(*catalog_), catalog_->policy.max_pod_s),
      model_(opts.model) {
  vcg_.store(opts.vcg, std::memory_order_relaxed);
  set_holdout(opts.holdout);
  const Catalog& cat = *catalog_;
  for (size_t i = 0; i < cat.campaigns.size(); ++i) {
    spent_[i].store(0, std::memory_order_relaxed);
    pace_[i].store(1.0f, std::memory_order_relaxed);
    shade_[i].store(1.0f, std::memory_order_relaxed);
    surplus_[i].store(0, std::memory_order_relaxed);
    impressions_[i].store(0, std::memory_order_relaxed);
    responses_[i].store(0, std::memory_order_relaxed);
  }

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
    h.upper_micros = c.max_value_micros(cat.policy.response_cap);
    h.budget_micros = c.budget_micros;
    h.bid = c.bid;
    h.bid_type = c.bid_type;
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
      if (hot_[x.campaign].upper_micros != hot_[y.campaign].upper_micros) {
        return hot_[x.campaign].upper_micros > hot_[y.campaign].upper_micros;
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
  return decide_impl(req, now, commit, nullptr);
}

Explanation Engine::explain(const PodRequest& req, uint32_t now) {
  Explanation ex;
  ex.decision = decide_impl(req, now, false, &ex);
  return ex;
}

Decision Engine::decide_impl(const PodRequest& req, uint32_t now, bool commit, Explanation* ex) {
  const uint64_t t0 = mono_ns();
  const Catalog& cat = *catalog_;
  Decision d;
  d.pod_s = req.pod_dur_s;
  if (flight_start_.load(std::memory_order_relaxed) == 0) {
    uint32_t zero = 0;
    flight_start_.compare_exchange_strong(zero, now);
  }

  ThreadScratch& s = tl;
  if (s.cap_count.size() != cat.campaigns.size()) {
    s.cap_count.assign(cat.campaigns.size(), 0);
    s.seen.assign(cat.campaigns.size(), 0);
  }
  if (s.cooled.size() != cat.creatives.size()) s.cooled.assign(cat.creatives.size(), 0);

  // 1. Household history: cap counts, fatigue counts, cooling creatives.
  Exposure hist[FreqStore::kRing];
  int nh = req.household ? freq_.snapshot(req.household, now, hist) : 0;
  const uint32_t cooldown = static_cast<uint32_t>(std::max(0, cat.policy.creative_cooldown_s));
  for (int i = 0; i < nh; ++i) {
    const Exposure& e = hist[i];
    if (e.campaign >= cat.campaigns.size() || e.creative >= cat.creatives.size()) continue;
    const Campaign& c = cat.campaigns[e.campaign];
    if (s.seen[e.campaign] == 0 && s.cap_count[e.campaign] == 0) s.touched_cmp.push_back(e.campaign);
    if (s.seen[e.campaign] < 255) ++s.seen[e.campaign];
    if (c.cap_max > 0 && now - e.ts < static_cast<uint32_t>(c.cap_window_s) && s.cap_count[e.campaign] < 255) {
      ++s.cap_count[e.campaign];
    }
    if (now - e.ts < cooldown && !s.cooled[e.creative]) {
      s.cooled[e.creative] = 1;
      s.touched_cr.push_back(e.creative);
    }
  }

  FeatureContext ctx{&req.segments, req.metro, daypart_of(now), req.live};
  const double cap = cat.policy.response_cap;
  auto predict_at_top = [&](uint32_t campaign, uint32_t creative) {
    uint64_t f[kMaxFeatures];
    int n = extract_features(ctx, cat, campaign, creative, s.seen[campaign], 1, f);
    return model_.predict(f, n);
  };
  auto record = [&](uint32_t campaign, uint32_t creative, Verdict v) {
    ExplainRow r;
    r.campaign = campaign;
    r.creative = creative;
    r.verdict = v;
    r.pace = pace_[campaign].load(std::memory_order_relaxed);
    ex->rows.push_back(r);
  };

  // 2. Scan. Buckets are sorted by the most each campaign could be worth, so
  // once that bound cannot beat the bucket's best, nothing further down can.
  // In explain mode the scan never stops early, so every creative gets a verdict;
  // the bound is exact, so the answer does not change.
  s.cands.clear();
  s.resp.clear();
  s.runner.clear();
  s.runner_resp.clear();
  uint64_t skip_budget = 0, skip_cap = 0, skip_cool = 0;
  int scanned = 0;
  const double floor_micros_per_s = req.min_cpm_per_sec * 1000.0;
  const size_t n_cats = cat.categories.size();
  for (int slot = 0; slot < n_dur_slots_; ++slot) {
    const int dur = slot_duration_[static_cast<size_t>(slot)];
    const bool allowed = dur <= req.pod_dur_s &&
                         (req.rqddurs.empty() || std::binary_search(req.rqddurs.begin(), req.rqddurs.end(), dur));
    const double floor_micros = floor_micros_per_s * dur;
    for (size_t catg = 0; catg < n_cats; ++catg) {
      const size_t key = catg * static_cast<size_t>(n_dur_slots_) + static_cast<size_t>(slot);
      const uint32_t begin = bucket_start_[key], end = bucket_start_[key + 1];
      if (!allowed) {
        if (ex) {
          for (uint32_t i = begin; i < end; ++i) record(bucket_items_[i].campaign, bucket_items_[i].creative, Verdict::Duration);
        }
        continue;
      }
      // VCG needs to know who would take the bucket if its winner were gone,
      // so the scan also pins down the runner-up from a different campaign.
      int64_t best_value = -1, second_value = -1;
      Candidate best{}, second{};
      float best_resp = 0, second_resp = 0;
      if (ex) s.bucket_rows.clear();
      for (uint32_t i = begin; i < end; ++i) {
        const BucketItem& it = bucket_items_[i];
        const HotCampaign& h = hot_[it.campaign];
        if (!ex) {
          if (h.upper_micros <= (vcg_.load(std::memory_order_relaxed) ? second_value : best_value)) break;
          if (static_cast<double>(h.upper_micros) < floor_micros) break;
        }
        ++scanned;
        Verdict reject = Verdict::Won;  // Won here means "not rejected"
        if (h.flags) {
          const Campaign& c = cat.campaigns[it.campaign];
          if ((h.flags & kHasEvent) && c.event_id != req.event_id) reject = Verdict::Event;
          else if ((h.flags & kHasSegments) && !h.segments.intersects(req.segments)) reject = Verdict::Audience;
          else if ((h.flags & kHasMetros) && !std::binary_search(c.metros.begin(), c.metros.end(), req.metro)) reject = Verdict::Market;
        }
        if (reject == Verdict::Won && h.budget_micros > 0) {
          const int64_t spent = spent_[it.campaign].load(std::memory_order_relaxed);
          const int64_t need = h.bid_type == BidType::Fixed ? h.price_micros : 1;
          if (spent + need > h.budget_micros) {
            reject = Verdict::Budget;
            ++skip_budget;
          }
        }
        if (reject == Verdict::Won && h.cap_max > 0 && s.cap_count[it.campaign] >= h.cap_max) {
          reject = Verdict::FreqCap;
          ++skip_cap;
        }
        if (reject == Verdict::Won && s.cooled[it.creative]) {
          reject = Verdict::Cooldown;
          ++skip_cool;
        }
        if (reject != Verdict::Won) {
          if (ex) record(it.campaign, it.creative, reject);
          continue;
        }

        // Value per impression, in micro-USD.
        // Pacing and bid shading both scale what an auction campaign bids.
        const float pace = pace_[it.campaign].load(std::memory_order_relaxed) *
                           (h.bid_type == BidType::Fixed ? 1.0f : shade_[it.campaign].load(std::memory_order_relaxed));
        double resp = 0;
        int64_t value = 0;
        switch (h.bid_type) {
          case BidType::Fixed:
            value = h.price_micros;
            if (ex) resp = predict_at_top(it.campaign, it.creative);
            break;
          case BidType::Cpm:
            value = static_cast<int64_t>(static_cast<double>(h.price_micros) * pace);
            if (ex) resp = predict_at_top(it.campaign, it.creative);
            break;
          case BidType::Cpc:
          case BidType::Cpa:
            resp = predict_at_top(it.campaign, it.creative);
            value = static_cast<int64_t>(h.bid * std::min(resp, cap) * 1e6 * pace);
            break;
        }
        if (static_cast<double>(value) < floor_micros) {
          if (ex) {
            record(it.campaign, it.creative, Verdict::BelowFloor);
            ex->rows.back().value_micros = value;
            ex->rows.back().response = static_cast<float>(resp);
          }
          continue;
        }
        if (ex) {
          record(it.campaign, it.creative, Verdict::Outranked);
          ex->rows.back().value_micros = value;
          ex->rows.back().response = static_cast<float>(resp);
          s.bucket_rows.push_back(ex->rows.size() - 1);
        }
        const Candidate cand{it.creative, it.campaign, h.category, dur, value};
        if (value > best_value) {
          if (best_value >= 0 && best.campaign != it.campaign) {
            second_value = best_value;
            second = best;
            second_resp = best_resp;
          }
          best_value = value;
          best = cand;
          best_resp = static_cast<float>(resp);
        } else if (it.campaign != best.campaign && value > second_value) {
          second_value = value;
          second = cand;
          second_resp = static_cast<float>(resp);
        }
      }
      if (best_value > 0) {
        s.cands.push_back(best);
        s.resp.push_back(best_resp);
        s.runner.push_back(second_value > 0 ? second : Candidate{0, UINT32_MAX, 0, 0, 0});
        s.runner_resp.push_back(second_value > 0 ? second_resp : 0.0f);
        if (ex) {
          for (size_t r : s.bucket_rows) {
            if (ex->rows[r].creative == best.creative) {
              ex->rows[r].verdict = Verdict::NotChosen;
            } else {
              ex->rows[r].beaten_by = best.campaign;
              ex->rows[r].beat_value_micros = best_value;
            }
          }
        }
      }
    }
  }
  d.eligible = static_cast<int>(s.cands.size());
  d.scanned = scanned;

  // 3. Solve.
  PodPlan plan = PodBuilder::solve(s.cands.data(), static_cast<int>(s.cands.size()), req.pod_dur_s, req.max_slots, s.pod);

  // 3b. Holdouts. If a winner's campaign holds this household out, log the
  // spot it would have taken (a ghost), hand every held-out bucket to its
  // runner-up and solve again. Only pods that actually hit a holdout pay for
  // the second solve.
  if (holdout_bp_.load(std::memory_order_relaxed) && req.household) {
    bool hit = false;
    for (int k : plan.chosen) hit = hit || held_out(req.household, s.cands[static_cast<size_t>(k)].campaign);
    if (hit) {
      for (int k : plan.chosen) {
        const Candidate& c = s.cands[static_cast<size_t>(k)];
        if (held_out(req.household, c.campaign)) d.ghosts.push_back(Ghost{c.campaign, c.creative});
      }
      const Candidate none{0, UINT32_MAX, 0, 0, 0};
      size_t w = 0;
      for (size_t i = 0; i < s.cands.size(); ++i) {
        Candidate c = s.cands[i], r = s.runner[i];
        float cr = s.resp[i], rr = s.runner_resp[i];
        if (r.campaign != UINT32_MAX && held_out(req.household, r.campaign)) r = none;
        if (held_out(req.household, c.campaign)) {
          if (r.campaign == UINT32_MAX) continue;
          c = r;
          cr = rr;
          r = none;
        }
        s.cands[w] = c;
        s.runner[w] = r;
        s.resp[w] = cr;
        s.runner_resp[w] = rr;
        ++w;
      }
      s.cands.resize(w);
      s.runner.resize(w);
      s.resp.resize(w);
      s.runner_resp.resize(w);
      plan = PodBuilder::solve(s.cands.data(), static_cast<int>(s.cands.size()), req.pod_dur_s, req.max_slots, s.pod);
    }
  }
  const int64_t welfare = plan.revenue_micros;

  // 4. Prices. Fixed deals pay their CPM. Auction winners pay VCG: the drop in
  // everyone else's value caused by their presence, never below the floor
  // and never above their own value.
  std::vector<int64_t> price(plan.chosen.size());
  for (size_t k = 0; k < plan.chosen.size(); ++k) {
    const Candidate& w = s.cands[static_cast<size_t>(plan.chosen[k])];
    const HotCampaign& h = hot_[w.campaign];
    if (h.bid_type == BidType::Fixed || !vcg_.load(std::memory_order_relaxed)) {
      price[k] = w.price_micros;
      continue;
    }
    // Everyone else's best pod without this campaign: its buckets go to their runners-up.
    s.without.clear();
    for (size_t i = 0; i < s.cands.size(); ++i) {
      if (s.cands[i].campaign != w.campaign) {
        s.without.push_back(s.cands[i]);
      } else if (s.runner[i].campaign != UINT32_MAX && s.runner[i].campaign != w.campaign) {
        s.without.push_back(s.runner[i]);
      }
    }
    PodBuilder::Scratch other;
    const int64_t without_w = PodBuilder::solve(s.without.data(), static_cast<int>(s.without.size()), req.pod_dur_s,
                                                req.max_slots, other)
                                  .revenue_micros;
    const int64_t others_with_w = welfare - w.price_micros;
    const int64_t floor_w = static_cast<int64_t>(std::ceil(floor_micros_per_s * w.duration_s));
    price[k] = std::clamp(without_w - others_with_w, std::min(floor_w, w.price_micros), w.price_micros);
  }

  // 5. Commit spend; drop any spot whose budget ran out in the meantime.
  std::vector<size_t> order(plan.chosen.size());
  for (size_t k = 0; k < order.size(); ++k) order[k] = k;
  std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
    const Candidate& x = s.cands[static_cast<size_t>(plan.chosen[a])];
    const Candidate& y = s.cands[static_cast<size_t>(plan.chosen[b])];
    if (x.price_micros != y.price_micros) return x.price_micros > y.price_micros;
    return x.creative < y.creative;
  });
  Exposure fresh[16];
  int nfresh = 0;
  uint64_t lost = 0;
  for (size_t k : order) {
    const size_t idx = static_cast<size_t>(plan.chosen[k]);
    const Candidate& c = s.cands[idx];
    if (commit && !reserve_budget(c.campaign, price[k])) {
      ++lost;
      continue;
    }
    PodSlot slot;
    slot.creative = c.creative;
    slot.campaign = c.campaign;
    slot.bid_type = hot_[c.campaign].bid_type;
    slot.duration_s = c.duration_s;
    slot.value_micros = c.price_micros;
    slot.price_micros = price[k];
    slot.response = s.resp[idx];
    if (commit && slot.bid_type != BidType::Fixed) {
      // What the impression was really worth to the advertiser: the bid before
      // pacing and shading scaled it down.
      const double scale = static_cast<double>(pace_[c.campaign].load(std::memory_order_relaxed)) *
                           shade_[c.campaign].load(std::memory_order_relaxed);
      const int64_t worth = scale > 0 ? static_cast<int64_t>(static_cast<double>(c.price_micros) / scale) : c.price_micros;
      surplus_[c.campaign].fetch_add(worth - price[k], std::memory_order_relaxed);
    }
    slot.exposures = s.seen[c.campaign];
    slot.category = c.category;
    d.slots.push_back(slot);
    d.paid_s += c.duration_s;
    d.revenue_micros += price[k];
    d.welfare_micros += c.price_micros;
    if (nfresh < 16) fresh[nfresh++] = Exposure{c.campaign, c.creative, now};
    if (ex) {
      for (auto& r : ex->rows) {
        if (r.creative == c.creative && r.verdict == Verdict::NotChosen) {
          r.verdict = Verdict::Won;
          r.price_micros = price[k];
          r.slot = static_cast<int>(d.slots.size());
        }
      }
    }
  }

  for (uint32_t ci : s.touched_cmp) {
    s.cap_count[ci] = 0;
    s.seen[ci] = 0;
  }
  for (uint32_t cr : s.touched_cr) s.cooled[cr] = 0;
  s.touched_cmp.clear();
  s.touched_cr.clear();

  if (ex) {
    for (const Ghost& g : d.ghosts) {
      for (auto& r : ex->rows) {
        if (r.creative == g.creative && r.verdict != Verdict::Won) r.verdict = Verdict::Holdout;
      }
    }
  }

  for (const PodSlot& sl : d.slots) d.used_categories.push_back(sl.category);
  if (!commit) return d;
  if (!d.ghosts.empty()) stats_.ghosts.add(d.ghosts.size());
  // Ghosts count against frequency caps as if they had run, so the holdout
  // group stays comparable with viewers who really saw the campaign.
  for (const Ghost& g : d.ghosts) {
    if (nfresh < 16) fresh[nfresh++] = Exposure{g.campaign, g.creative, now};
  }
  if (req.household && nfresh > 0) freq_.record(req.household, fresh, nfresh);
  for (const PodSlot& sl : d.slots) impressions_[sl.campaign].fetch_add(1, std::memory_order_relaxed);
  if (skip_budget) stats_.skipped_budget.add(skip_budget);
  if (skip_cap) stats_.skipped_freq_cap.add(skip_cap);
  if (skip_cool) stats_.skipped_cooldown.add(skip_cool);
  if (lost) stats_.lost_budget_race.add(lost);
  d.decide_ns += mono_ns() - t0;
  return d;
}

}  // namespace bs
