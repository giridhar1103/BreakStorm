// Response rendering: VAST 4.2 for players and SSAI stitchers, JSON for
// tools and the demo UI.
#pragma once

#include <string>

#include "catalog/catalog.h"
#include "decision/engine.h"
#include "decision/request.h"

namespace bs {

struct RenderOptions {
  std::string tracking_base = "https://track.breakstorm.local";
};

void render_vast(const Catalog& cat, const PodRequest& req, const Decision& d, const RenderOptions& opts,
                 std::string& out);

void render_json(const Catalog& cat, const PodRequest& req, const Decision& d, std::string& out);

}  // namespace bs
