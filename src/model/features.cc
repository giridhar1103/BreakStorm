#include "model/features.h"

#include "common/hash.h"

namespace bs {

namespace {

enum : uint64_t {
  kBias = 1, kCreative, kCampaign, kAdvertiser, kCategory, kSegCat, kMetroCat, kDaypartCat, kLiveCat,
  kExposure, kPosition,
};

inline uint64_t fid(uint64_t type, uint64_t a, uint64_t b = 0) {
  return mix64((type << 56) ^ (a << 24) ^ b ^ 0x9E3779B97F4A7C15ull);
}

constexpr int kMaxSegmentFeatures = 8;

}  // namespace

int extract_features(const FeatureContext& ctx, const Catalog& cat, uint32_t campaign, uint32_t creative,
                     int exposures, int position, uint64_t* out) {
  const Campaign& c = cat.campaigns[campaign];
  const uint64_t catg = c.category;
  int n = 0;
  out[n++] = fid(kBias, 0);
  out[n++] = fid(kCreative, creative);
  out[n++] = fid(kCampaign, campaign);
  out[n++] = fid(kAdvertiser, c.advertiser);
  out[n++] = fid(kCategory, catg);
  if (ctx.segments) {
    int segs = 0;
    for (int w = 0; w < 4 && segs < kMaxSegmentFeatures; ++w) {
      uint64_t bits = ctx.segments->w[w];
      while (bits && segs < kMaxSegmentFeatures) {
        int b = __builtin_ctzll(bits);
        bits &= bits - 1;
        out[n++] = fid(kSegCat, static_cast<uint64_t>(w * 64 + b), catg);
        ++segs;
      }
    }
  }
  out[n++] = fid(kMetroCat, ctx.metro, catg);
  out[n++] = fid(kDaypartCat, static_cast<uint64_t>(ctx.daypart), catg);
  out[n++] = fid(kLiveCat, ctx.live ? 1 : 0, catg);
  out[n++] = fid(kExposure, static_cast<uint64_t>(exposures > 3 ? 3 : exposures));
  out[n++] = fid(kPosition, static_cast<uint64_t>(position < 1 ? 1 : (position > 6 ? 6 : position)));
  return n;
}

}  // namespace bs
