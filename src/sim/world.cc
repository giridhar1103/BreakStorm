#include "sim/world.h"

#include <algorithm>
#include <cmath>

#include "common/hash.h"

namespace bs {

double World::uniform(uint64_t a, uint64_t b, uint64_t c) const {
  uint64_t h = mix64(seed_ ^ mix64(a * 0x9E3779B97F4A7C15ull ^ mix64(b + 0x632BE59BD9B4E019ull) ^ (c << 17)));
  return static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0);
}

double World::normal(uint64_t a, uint64_t b, uint64_t c) const {
  // Sum of four uniforms, centred and scaled: close enough to normal here.
  double s = 0;
  for (uint64_t k = 0; k < 4; ++k) s += uniform(a, b, c * 4 + k);
  return (s - 2.0) * std::sqrt(3.0);
}

double World::response_rate(const SegMask& segments, uint32_t metro, int daypart, bool live, uint32_t campaign,
                            uint32_t creative, int exposures, int position) const {
  const Campaign& c = cat_.campaigns[campaign];
  const uint64_t catg = c.category;
  double logit = -4.0;                               // about 1.8% before anything else
  logit += 0.35 * normal(1, creative, 0);            // creative quality
  logit += 0.25 * normal(2, c.advertiser, 0);        // brand strength
  logit += 0.30 * normal(3, catg, 0);                // category baseline
  for (int w = 0; w < 4; ++w) {
    uint64_t bits = segments.w[w];
    while (bits) {
      int b = __builtin_ctzll(bits);
      bits &= bits - 1;
      const uint64_t seg = static_cast<uint64_t>(w * 64 + b);
      // Most audience and category pairs barely matter; a few matter a lot.
      if (uniform(4, seg, catg) < 0.15) {
        logit += 0.6 + 0.8 * uniform(5, seg, catg);
      } else {
        logit += 0.10 * normal(6, seg, catg);
      }
    }
  }
  logit += 0.20 * normal(7, metro, catg);
  logit += 0.25 * normal(8, static_cast<uint64_t>(daypart), catg);
  if (live) logit += 0.40 * normal(9, catg, 1);
  logit -= 0.45 * std::min(exposures, 6);           // fatigue
  logit -= 0.15 * (std::max(position, 1) - 1);       // later in the break, less attention
  return std::min(0.5, 1.0 / (1.0 + std::exp(-logit)));
}

}  // namespace bs
