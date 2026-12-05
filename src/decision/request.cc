#include "decision/request.h"

#include <algorithm>
#include <charconv>

#include "common/hash.h"
#include "json/json.h"

namespace bs {

namespace {

constexpr int kMaxSlotsLimit = 16;

void add_segments(const json::Value& data, const Catalog& catalog, SegMask& mask) {
  for (const auto& d : data.items()) {
    for (const auto& seg : d["segment"].items()) {
      std::string_view id = seg["id"].as_string();
      if (id.empty()) id = seg["name"].as_string();
      int bit = catalog.segment_bit(id);
      if (bit >= 0) mask.set(bit);
    }
  }
}

}  // namespace

bool parse_pod_request(const json::Value& root, const Catalog& catalog, PodRequest& out, std::string* err) {
  auto fail = [&](const char* why) {
    if (err) *err = why;
    return false;
  };
  if (!root.is_object()) return fail("request must be a JSON object");

  out = PodRequest{};
  out.request_id = std::string(root["id"].as_string());
  if (out.request_id.empty()) return fail("missing id");

  const auto& imp = root["imp"][0];
  if (!imp.is_object()) return fail("missing imp[0]");
  out.imp_id = std::string(imp["id"].as_string("1"));
  const auto& video = imp["video"];
  if (!video.is_object()) return fail("imp[0].video is required");

  out.pod_id = std::string(video["podid"].as_string());
  out.pod_dur_s = static_cast<int>(video["poddur"].as_int(0));
  if (out.pod_dur_s <= 0) {
    // A single-slot request: fall back to maxduration.
    out.pod_dur_s = static_cast<int>(video["maxduration"].as_int(0));
    out.max_slots = 1;
  } else {
    out.max_slots = static_cast<int>(video["maxseq"].as_int(8));
  }
  if (out.pod_dur_s <= 0) return fail("imp[0].video.poddur is required");
  if (out.pod_dur_s > catalog.policy.max_pod_s) return fail("poddur exceeds the configured maximum");
  out.max_slots = std::clamp(out.max_slots, 1, kMaxSlotsLimit);

  for (const auto& d : video["rqddurs"].items()) {
    int v = static_cast<int>(d.as_int(0));
    if (v > 0) out.rqddurs.push_back(v);
  }
  std::sort(out.rqddurs.begin(), out.rqddurs.end());
  out.rqddurs.erase(std::unique(out.rqddurs.begin(), out.rqddurs.end()), out.rqddurs.end());

  out.min_cpm_per_sec = video["mincpmpersec"].as_number(0.0);
  if (out.min_cpm_per_sec < 0) return fail("mincpmpersec must not be negative");

  const auto& user = root["user"];
  const auto& device = root["device"];
  out.household_id = std::string(user["id"].as_string());
  if (out.household_id.empty()) out.household_id = std::string(device["ifa"].as_string());
  if (!out.household_id.empty()) out.household = hash_id(out.household_id);

  add_segments(user["data"], catalog, out.segments);

  const auto& metro = device["geo"]["metro"];
  if (metro.is_number()) {
    out.metro = static_cast<uint32_t>(metro.as_int(0));
  } else {
    std::string_view m = metro.as_string();
    std::from_chars(m.data(), m.data() + m.size(), out.metro);
  }

  const json::Value* content = &root["app"]["content"];
  if (!content->is_object()) content = &root["site"]["content"];
  out.live = (*content)["livestream"].as_int(0) == 1;
  out.event_id = std::string((*content)["id"].as_string());
  return true;
}

}  // namespace bs
