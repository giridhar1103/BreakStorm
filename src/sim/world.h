// The simulated world: how viewers actually respond to ads.
//
// This is the ground truth the model is trying to learn, so the decision
// engine never reads it. Effects are deterministic functions of hashed ids:
// creative quality, advertiser and category baselines, a sparse set of
// strong segment-to-category affinities (sports fans and betting apps),
// market, daypart and live-event effects by category, fatigue from repeat
// exposures, and position decay inside a break.
#pragma once

#include <cstdint>
#include <random>

#include "catalog/catalog.h"

namespace bs {

class World {
 public:
  explicit World(const Catalog& cat, uint64_t seed = 7) : cat_(cat), seed_(seed) {}

  double response_rate(const SegMask& segments, uint32_t metro, int daypart, bool live, uint32_t campaign,
                       uint32_t creative, int exposures, int position) const;

  // Draw an outcome.
  bool respond(double rate, std::mt19937_64& rng) const {
    return std::uniform_real_distribution<double>(0, 1)(rng) < rate;
  }

 private:
  double normal(uint64_t a, uint64_t b, uint64_t c) const;   // roughly N(0,1), deterministic
  double uniform(uint64_t a, uint64_t b, uint64_t c) const;  // [0,1), deterministic
  const Catalog& cat_;
  uint64_t seed_;
};

}  // namespace bs
