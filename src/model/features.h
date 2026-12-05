// Hashed features for response prediction.
//
// One (request, creative) pair becomes a short list of 64-bit feature ids:
// identity features (creative, campaign, advertiser, category) plus crosses
// of the viewer's context with the ad's category (segment x category,
// market x category, daypart x category, live x category), how many times
// this household already saw the campaign, and the slot position.
//
// Position is known in the logs but not when ranking, so training uses the
// position the ad actually ran in and serving always asks as if for slot 1.
// That keeps position bias out of the ranking, a standard trick in ads.
#pragma once

#include <cstdint>

#include "catalog/catalog.h"

namespace bs {

constexpr int kMaxFeatures = 24;

struct FeatureContext {
  const SegMask* segments = nullptr;
  uint32_t metro = 0;
  int daypart = 0;  // 0..5, four-hour blocks
  bool live = false;
};

inline int daypart_of(uint32_t unix_s) { return static_cast<int>((unix_s / 3600) % 24) / 4; }

// Writes the features into out (room for kMaxFeatures). Returns how many.
int extract_features(const FeatureContext& ctx, const Catalog& cat, uint32_t campaign, uint32_t creative,
                     int exposures, int position, uint64_t* out);

}  // namespace bs
