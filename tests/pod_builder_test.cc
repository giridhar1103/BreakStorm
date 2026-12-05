#include <random>

#include "check.h"
#include "decision/pod_builder.h"

using bs::Candidate;
using bs::PodBuilder;

namespace {
int count_categories_ok(const std::vector<Candidate>& c, const bs::PodPlan& p) {
  for (size_t i = 0; i < p.chosen.size(); ++i)
    for (size_t j = 0; j < i; ++j)
      if (c[p.chosen[i]].category == c[p.chosen[j]].category) return 0;
  return 1;
}
}  // namespace

TEST(pod_picks_best_combo_with_separation) {
  // Two car ads cannot share the break, so the solver must take the 30s car
  // spot plus the 30s soda and skip the second car.
  std::vector<Candidate> c = {
      {0, 0, 1, 30, 50000}, {1, 1, 1, 30, 45000}, {2, 2, 2, 30, 20000}, {3, 3, 3, 60, 60000}};
  PodBuilder::Scratch sc;
  auto p = PodBuilder::solve(c.data(), 4, 60, 4, sc);
  CHECK_EQ(p.revenue_micros, int64_t{70000});
  CHECK_EQ(p.filled_s, 60);
  CHECK(count_categories_ok(c, p));
}

TEST(pod_respects_slot_limit) {
  std::vector<Candidate> c = {{0, 0, 1, 15, 10000}, {1, 1, 2, 15, 10000}, {2, 2, 3, 15, 10000}, {3, 3, 4, 15, 10000}};
  PodBuilder::Scratch sc;
  auto p = PodBuilder::solve(c.data(), 4, 60, 2, sc);
  CHECK_EQ(p.chosen.size(), size_t{2});
  CHECK_EQ(p.filled_s, 30);
}

TEST(pod_handles_empty_and_oversized) {
  PodBuilder::Scratch sc;
  CHECK(PodBuilder::solve(nullptr, 0, 60, 4, sc).chosen.empty());
  std::vector<Candidate> c = {{0, 0, 1, 90, 99999}};
  CHECK(PodBuilder::solve(c.data(), 1, 60, 4, sc).chosen.empty());
}

TEST(pod_matches_brute_force_on_random_inputs) {
  std::mt19937 rng(12345);
  const int durs[] = {5, 10, 15, 20, 30, 45, 60};
  PodBuilder::Scratch sc;
  int mismatches = 0;
  for (int iter = 0; iter < 3000; ++iter) {
    int n = 1 + static_cast<int>(rng() % 14);
    int cats = 1 + static_cast<int>(rng() % 6);
    std::vector<Candidate> c(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
      c[i].creative = static_cast<uint32_t>(i);
      c[i].campaign = static_cast<uint32_t>(i);
      c[i].category = static_cast<uint16_t>(rng() % cats);
      c[i].duration_s = durs[rng() % 7];
      c[i].price_micros = 1000 + static_cast<int64_t>(rng() % 60000);
    }
    int pod = 15 * (1 + static_cast<int>(rng() % 8));
    int slots = 1 + static_cast<int>(rng() % 6);
    auto fast = PodBuilder::solve(c.data(), n, pod, slots, sc);
    auto ref = PodBuilder::solve_brute_force(c.data(), n, pod, slots);
    int dur = 0;
    for (int i : fast.chosen) dur += c[i].duration_s;
    bool ok = fast.revenue_micros == ref.revenue_micros && fast.filled_s == ref.filled_s &&
              fast.chosen.size() == ref.chosen.size() && dur == fast.filled_s && dur <= pod &&
              static_cast<int>(fast.chosen.size()) <= slots && count_categories_ok(c, fast);
    if (!ok) ++mismatches;
  }
  CHECK_EQ(mismatches, 0);
}

TEST(house_filler_fills_gaps) {
  bs::HouseFiller hf({15, 10, 5}, 300);
  CHECK_EQ(hf.filled(0), 0);
  CHECK_EQ(hf.filled(25), 25);
  CHECK_EQ(hf.fill(25).size(), size_t{2});  // 15 + 10
  CHECK_EQ(hf.filled(7), 5);
  bs::HouseFiller only30({30}, 300);
  CHECK_EQ(only30.filled(45), 30);
  CHECK_EQ(only30.filled(20), 0);
}
