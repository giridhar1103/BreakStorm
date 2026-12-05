#include "decision/pod_builder.h"

#include <algorithm>
#include <numeric>

namespace bs {

namespace {

constexpr int64_t kUnreachable = -1;

// Better plan: more revenue, then more filled time, then fewer spots.
bool better(int64_t rev, int t, int s, int64_t best_rev, int best_t, int best_s) {
  if (rev != best_rev) return rev > best_rev;
  if (t != best_t) return t > best_t;
  return s < best_s;
}

}  // namespace

PodPlan PodBuilder::solve(const Candidate* cands, int n, int pod_s, int max_slots, Scratch& sc) {
  PodPlan plan;
  if (n <= 0 || pod_s <= 0 || max_slots <= 0) return plan;

  // Group by category; inside a group keep the best price per duration.
  sc.order.resize(static_cast<size_t>(n));
  std::iota(sc.order.begin(), sc.order.end(), 0);
  std::sort(sc.order.begin(), sc.order.end(), [&](int a, int b) {
    const Candidate& x = cands[a];
    const Candidate& y = cands[b];
    if (x.category != y.category) return x.category < y.category;
    if (x.duration_s != y.duration_s) return x.duration_s < y.duration_s;
    if (x.price_micros != y.price_micros) return x.price_micros > y.price_micros;
    return x.creative < y.creative;  // deterministic tie-break
  });

  sc.items.clear();
  sc.group_start.clear();
  int unit = 0;
  int prev_cat = -1;
  int prev_dur = -1;
  for (int idx : sc.order) {
    const Candidate& c = cands[idx];
    if (c.duration_s <= 0 || c.duration_s > pod_s || c.price_micros <= 0) continue;
    if (c.category != prev_cat) {
      sc.group_start.push_back(static_cast<int>(sc.items.size()));
      prev_cat = c.category;
      prev_dur = -1;
    }
    if (c.duration_s == prev_dur) continue;  // a cheaper spot of the same length never wins
    prev_dur = c.duration_s;
    sc.items.push_back(idx);
    unit = std::gcd(unit, c.duration_s);
  }
  if (sc.items.empty()) return plan;
  sc.group_start.push_back(static_cast<int>(sc.items.size()));

  unit = std::gcd(unit, pod_s);
  const int T = pod_s / unit;
  const int groups = static_cast<int>(sc.group_start.size()) - 1;
  const int S = std::min(max_slots, groups);
  const size_t layer = static_cast<size_t>(S + 1) * static_cast<size_t>(T + 1);

  sc.cur.assign(layer, kUnreachable);
  sc.nxt.resize(layer);
  sc.choice.assign(layer * static_cast<size_t>(groups), -1);
  sc.cur[0] = 0;

  auto at = [T](int s, int t) { return static_cast<size_t>(s) * static_cast<size_t>(T + 1) + static_cast<size_t>(t); };

  for (int g = 0; g < groups; ++g) {
    std::copy(sc.cur.begin(), sc.cur.end(), sc.nxt.begin());
    int16_t* ch = sc.choice.data() + layer * static_cast<size_t>(g);
    for (int k = sc.group_start[g]; k < sc.group_start[g + 1]; ++k) {
      const Candidate& c = cands[sc.items[k]];
      const int d = c.duration_s / unit;
      const int16_t local = static_cast<int16_t>(k - sc.group_start[g]);
      for (int s = 1; s <= S; ++s) {
        for (int t = d; t <= T; ++t) {
          int64_t from = sc.cur[at(s - 1, t - d)];
          if (from == kUnreachable) continue;
          int64_t v = from + c.price_micros;
          size_t i = at(s, t);
          if (v > sc.nxt[i]) {
            sc.nxt[i] = v;
            ch[i] = local;
          }
        }
      }
    }
    sc.cur.swap(sc.nxt);
  }

  int best_s = 0, best_t = 0;
  int64_t best_rev = 0;
  for (int s = 0; s <= S; ++s) {
    for (int t = 0; t <= T; ++t) {
      int64_t v = sc.cur[at(s, t)];
      if (v == kUnreachable) continue;
      if (better(v, t, s, best_rev, best_t, best_s)) {
        best_rev = v;
        best_t = t;
        best_s = s;
      }
    }
  }

  // Walk the choice table backwards to recover the picks.
  int s = best_s, t = best_t;
  for (int g = groups - 1; g >= 0 && s > 0; --g) {
    int16_t local = sc.choice[layer * static_cast<size_t>(g) + at(s, t)];
    if (local < 0) continue;
    int idx = sc.items[sc.group_start[g] + local];
    plan.chosen.push_back(idx);
    s -= 1;
    t -= cands[idx].duration_s / unit;
  }
  plan.filled_s = best_t * unit;
  plan.revenue_micros = best_rev;
  return plan;
}

PodPlan PodBuilder::solve_brute_force(const Candidate* cands, int n, int pod_s, int max_slots) {
  PodPlan best;
  int best_count = 0;
  if (n > 20) return best;
  for (uint32_t mask = 1; mask < (1u << n); ++mask) {
    int count = 0, dur = 0;
    int64_t rev = 0;
    bool ok = true;
    for (int i = 0; i < n && ok; ++i) {
      if (!(mask & (1u << i))) continue;
      for (int j = 0; j < i; ++j) {
        if ((mask & (1u << j)) && cands[j].category == cands[i].category) ok = false;
      }
      ++count;
      dur += cands[i].duration_s;
      rev += cands[i].price_micros;
    }
    if (!ok || count > max_slots || dur > pod_s) continue;
    if (better(rev, dur, count, best.revenue_micros, best.filled_s, best_count)) {
      best.revenue_micros = rev;
      best.filled_s = dur;
      best_count = count;
      best.chosen.clear();
      for (int i = 0; i < n; ++i) {
        if (mask & (1u << i)) best.chosen.push_back(i);
      }
    }
  }
  return best;
}

HouseFiller::HouseFiller(const std::vector<int>& durations, int max_gap_s) {
  const int G = std::max(0, max_gap_s);
  // fewest[t]: fewest spots summing to exactly t seconds; last[t]: spot used last.
  std::vector<int> fewest(static_cast<size_t>(G) + 1, -1), last(static_cast<size_t>(G) + 1, -1);
  fewest[0] = 0;
  for (int t = 1; t <= G; ++t) {
    for (size_t i = 0; i < durations.size(); ++i) {
      int d = durations[i];
      if (d <= 0 || d > t || fewest[static_cast<size_t>(t - d)] < 0) continue;
      int cand = fewest[static_cast<size_t>(t - d)] + 1;
      if (fewest[static_cast<size_t>(t)] < 0 || cand < fewest[static_cast<size_t>(t)]) {
        fewest[static_cast<size_t>(t)] = cand;
        last[static_cast<size_t>(t)] = static_cast<int>(i);
      }
    }
  }
  plans_.resize(static_cast<size_t>(G) + 1);
  filled_.assign(static_cast<size_t>(G) + 1, 0);
  int best_reachable = 0;
  for (int gap = 0; gap <= G; ++gap) {
    if (fewest[static_cast<size_t>(gap)] >= 0) best_reachable = gap;
    filled_[static_cast<size_t>(gap)] = best_reachable;
    for (int t = best_reachable; t > 0;) {
      int i = last[static_cast<size_t>(t)];
      plans_[static_cast<size_t>(gap)].push_back(i);
      t -= durations[static_cast<size_t>(i)];
    }
  }
}

const std::vector<int>& HouseFiller::fill(int gap_s) const {
  static const std::vector<int> kNone;
  if (gap_s <= 0 || plans_.empty()) return kNone;
  size_t g = std::min(static_cast<size_t>(gap_s), plans_.size() - 1);
  return plans_[g];
}

int HouseFiller::filled(int gap_s) const {
  if (gap_s <= 0 || filled_.empty()) return 0;
  size_t g = std::min(static_cast<size_t>(gap_s), filled_.size() - 1);
  return filled_[g];
}

}  // namespace bs
