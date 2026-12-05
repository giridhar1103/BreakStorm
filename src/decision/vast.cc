#include "decision/vast.h"

#include <cstdio>

#include "json/json.h"

namespace bs {

namespace {

void xml_escape(std::string& out, std::string_view s) {
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&apos;"; break;
      default: out.push_back(c);
    }
  }
}

void hhmmss(std::string& out, int s) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%02d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
  out += buf;
}

void money(std::string& out, int64_t micros) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.2f", static_cast<double>(micros) / 1000.0);  // back to CPM
  out += buf;
}

}  // namespace

void render_vast(const Catalog& cat, const PodRequest& req, const Decision& d, const RenderOptions& opts,
                 std::string& out) {
  out += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
  if (d.slots.empty()) {
    out += "<VAST version=\"4.2\"/>\n";
    return;
  }
  out += "<VAST version=\"4.2\">\n";
  for (const PodSlot& s : d.slots) {
    const Creative& cr = s.house ? cat.house[s.creative] : cat.creatives[s.creative];
    std::string ad_id = s.house ? "house" : cat.campaigns[cr.campaign].id;
    out += " <Ad id=\"";
    xml_escape(out, ad_id);
    out += "\" sequence=\"" + std::to_string(s.sequence) + "\">\n  <InLine>\n";
    out += "   <AdSystem version=\"0.1\">BreakStorm</AdSystem>\n   <AdServingId>";
    xml_escape(out, req.request_id);
    out += "-" + std::to_string(s.sequence) + "</AdServingId>\n   <AdTitle>";
    xml_escape(out, s.house ? std::string_view("House spot") : std::string_view(cat.advertisers[cat.campaigns[cr.campaign].advertiser].name));
    out += "</AdTitle>\n   <Impression id=\"bs\">";
    xml_escape(out, opts.tracking_base);
    out += "/imp?pod=";
    xml_escape(out, req.pod_id);
    out += "&amp;cr=";
    xml_escape(out, cr.id);
    out += "&amp;seq=" + std::to_string(s.sequence) + "</Impression>\n";
    if (!s.house) {
      out += "   <Pricing model=\"cpm\" currency=\"USD\">";
      money(out, s.price_micros);
      out += "</Pricing>\n";
    }
    out += "   <Creatives>\n    <Creative id=\"";
    xml_escape(out, cr.id);
    out += "\" sequence=\"1\">\n     <UniversalAdId idRegistry=\"breakstorm\">";
    xml_escape(out, cr.id);
    out += "</UniversalAdId>\n     <Linear>\n      <Duration>";
    hhmmss(out, cr.duration_s);
    out += "</Duration>\n      <MediaFiles>\n       <MediaFile delivery=\"progressive\" type=\"video/mp4\" "
           "width=\"1920\" height=\"1080\">";
    xml_escape(out, cr.url);
    out += "</MediaFile>\n      </MediaFiles>\n     </Linear>\n    </Creative>\n   </Creatives>\n  </InLine>\n </Ad>\n";
  }
  out += "</VAST>\n";
}

void render_json(const Catalog& cat, const PodRequest& req, const Decision& d, std::string& out) {
  using json::append_number;
  using json::append_quoted;
  out += "{\"id\":";
  append_quoted(out, req.request_id);
  out += ",\"pod_id\":";
  append_quoted(out, req.pod_id);
  out += ",\"pod_s\":";
  append_number(out, d.pod_s);
  out += ",\"paid_s\":";
  append_number(out, d.paid_s);
  out += ",\"house_s\":";
  append_number(out, d.house_s);
  out += ",\"slate_s\":";
  append_number(out, d.slate_s);
  out += ",\"candidates\":";
  append_number(out, d.eligible);
  out += ",\"scanned\":";
  append_number(out, d.scanned);
  out += ",\"cpm_total\":";
  append_number(out, static_cast<double>(d.revenue_micros) / 1000.0);
  out += ",\"decide_us\":";
  append_number(out, static_cast<double>(d.decide_ns / 100) / 10.0);
  out += ",\"slots\":[";
  for (size_t i = 0; i < d.slots.size(); ++i) {
    const PodSlot& s = d.slots[i];
    const Creative& cr = s.house ? cat.house[s.creative] : cat.creatives[s.creative];
    if (i) out.push_back(',');
    out += "{\"seq\":";
    append_number(out, s.sequence);
    out += ",\"creative\":";
    append_quoted(out, cr.id);
    out += ",\"duration\":";
    append_number(out, cr.duration_s);
    if (s.house) {
      out += ",\"house\":true}";
      continue;
    }
    const Campaign& c = cat.campaigns[cr.campaign];
    out += ",\"campaign\":";
    append_quoted(out, c.id);
    out += ",\"advertiser\":";
    append_quoted(out, cat.advertisers[c.advertiser].name);
    out += ",\"category\":";
    append_quoted(out, cat.categories[c.category]);
    out += ",\"cpm\":";
    append_number(out, static_cast<double>(s.price_micros) / 1000.0);
    out += ",\"house\":false}";
  }
  out += "]}";
}

}  // namespace bs
