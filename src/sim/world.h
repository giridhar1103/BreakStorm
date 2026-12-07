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

  // Incrementality. Some of the viewers who convert after an ad would have
  // converted anyway. Each campaign has a hidden share of its conversions that
  // the ad really causes (between 15% and 75%).
  double lift_share(uint32_t campaign) const { return 0.15 + 0.60 * uniform(10, campaign, 0); }
  // Chance a viewer converts with no ad at all: depends on who they are and the
  // brand, not on ads they have seen.
  double organic_rate(const SegMask& segments, uint32_t metro, int daypart, bool live, uint32_t campaign,
                      uint32_t creative) const {
    return (1.0 - lift_share(campaign)) * response_rate(segments, metro, daypart, live, campaign, creative, 0, 1);
  }
  // Chance a viewer who saw the ad converts: the organic chance plus what the
  // ad adds, which fades with repeat exposures and later positions.
  double incremental_rate(const SegMask& segments, uint32_t metro, int daypart, bool live, uint32_t campaign,
                          uint32_t creative, int exposures, int position) const {
    return lift_share(campaign) * response_rate(segments, metro, daypart, live, campaign, creative, exposures, position);
  }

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
