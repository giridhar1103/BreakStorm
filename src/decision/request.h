// The slice of an OpenRTB 2.6 request that pod decisioning needs.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "catalog/catalog.h"

namespace bs::json {
class Value;
}

namespace bs {

struct PodRequest {
  std::string request_id;
  std::string imp_id;
  std::string pod_id;       // imp.video.podid
  std::string event_id;     // app.content.id (or site.content.id)
  std::string household_id; // user.id, falling back to device.ifa
  uint64_t household = 0;   // hash of household_id
  int pod_dur_s = 0;        // imp.video.poddur
  int max_slots = 8;        // imp.video.maxseq
  std::vector<int> rqddurs; // allowed creative durations, empty means any
  double min_cpm_per_sec = 0.0;
  SegMask segments;
  uint32_t metro = 0;       // device.geo.metro (Nielsen DMA)
  bool live = false;        // content.livestream == 1
};

// Fills out from an OpenRTB request. Segments the catalog does not know are
// dropped since no campaign can target them. Returns false with a reason for
// requests that cannot be served.
bool parse_pod_request(const json::Value& root, const Catalog& catalog, PodRequest& out, std::string* err);

}  // namespace bs
