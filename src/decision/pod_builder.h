// Exact pod construction.
//
// Given eligible spots, pick the set that maximises revenue subject to:
//   - total duration <= pod duration
//   - number of spots <= max slots
//   - at most one spot per separation category (no two car brands in a break)
//
// "At most one item per group" with a capacity is the multiple-choice
// knapsack problem. We solve it exactly with a DP over (slots, time units).
// Within a category only the best-paying spot of each duration can be part
// of an optimal answer, so each group shrinks to a handful of items first.
// Time is measured in units of the gcd of all durations, which for normal
// 15/30/60 second spots makes the table tiny.
#pragma once

#include <cstdint>
#include <vector>

namespace bs {

struct Candidate {
  uint32_t creative = 0;
  uint32_t campaign = 0;
  uint16_t category = 0;
  int duration_s = 0;
  int64_t price_micros = 0;
};

struct PodPlan {
  std::vector<int> chosen;  // indexes into the candidate array
  int filled_s = 0;
  int64_t revenue_micros = 0;
};

class PodBuilder {
 public:
  // Reusable scratch space; one per thread keeps the hot path allocation-free.
  struct Scratch {
    std::vector<int> order;
    std::vector<int> group_start;
    std::vector<int> items;  // reduced candidate indexes, grouped
    std::vector<int64_t> cur, nxt;
    std::vector<int16_t> choice;
  };

  // Returns the optimal plan. Ties prefer more filled time, then fewer spots.
  static PodPlan solve(const Candidate* cands, int n, int pod_s, int max_slots, Scratch& scratch);

  // Reference answer by brute force over all subsets. Only for tests.
  static PodPlan solve_brute_force(const Candidate* cands, int n, int pod_s, int max_slots);
};

// Fills a gap with unpaid house spots: the most seconds that fit, using as
// few spots as possible. Precomputed per catalog, O(1) per lookup.
class HouseFiller {
 public:
  HouseFiller() = default;
  HouseFiller(const std::vector<int>& durations, int max_gap_s);

  // Indexes into the duration list handed to the constructor.
  const std::vector<int>& fill(int gap_s) const;
  int filled(int gap_s) const;

 private:
  std::vector<std::vector<int>> plans_;
  std::vector<int> filled_;
};

}  // namespace bs
