#include "decision/vast.h"

#include <cmath>
#include <cstdio>

#include "json/json.h"

namespace bs {

namespace {

// What a renderer needs to know about one slot, whatever its source.
struct SlotView {
  std::string_view ad_id;
  std::string_view title;
  std::string_view creative_id;
  std::string_view url;
  std::string_view category;
  std::string_view source;
  int duration_s = 0;
  int64_t price_micros = 0;
};

SlotView view_of(const Catalog& cat, const Decision& d, const PodSlot& s) {
  SlotView v;
  v.duration_s = s.duration_s;
  v.price_micros = s.price_micros;
  switch (s.source) {
    case SlotSource::Direct: {
      const Creative& cr = cat.creatives[s.creative];
      const Campaign& c = cat.campaigns[cr.campaign];
      v.ad_id = c.id;
      v.title = cat.advertisers[c.advertiser].name;
      v.creative_id = cr.id;
      v.url = cr.url;
      v.category = cat.categories[c.category];
      v.source = "direct";
      break;
    }
    case SlotSource::Programmatic: {
      const Bid& b = d.prog[s.creative];
      v.ad_id = b.crid;
      v.title = b.adomain;
      v.creative_id = b.crid;
      v.url = b.url;
      v.category = b.category;
      v.source = "programmatic";
      break;
    }
    case SlotSource::House: {
      const Creative& cr = cat.house[s.creative];
      v.ad_id = "house";
      v.title = "House spot";
      v.creative_id = cr.id;
      v.url = cr.url;
      v.category = "house";
      v.source = "house";
      break;
    }
  }
  return v;
}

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

void cpm(std::string& out, int64_t micros) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.2f", static_cast<double>(micros) / 1000.0);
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
    SlotView v = view_of(cat, d, s);
    std::string seq = std::to_string(s.sequence);
    out += " <Ad id=\"";
    xml_escape(out, v.ad_id);
    out += "\" sequence=\"" + seq + "\">\n  <InLine>\n   <AdSystem version=\"0.1\">BreakStorm</AdSystem>\n   <AdServingId>";
    xml_escape(out, req.request_id);
    out += "-" + seq + "</AdServingId>\n   <AdTitle>";
    xml_escape(out, v.title);
    out += "</AdTitle>\n   <Impression id=\"bs\">";
    xml_escape(out, opts.tracking_base);
    out += "/imp?pod=";
    xml_escape(out, req.pod_id);
    out += "&amp;cr=";
    xml_escape(out, v.creative_id);
    out += "&amp;src=";
    out += v.source;
    out += "&amp;seq=" + seq + "</Impression>\n";
    if (s.source != SlotSource::House) {
      out += "   <Pricing model=\"cpm\" currency=\"USD\">";
      cpm(out, v.price_micros);
      out += "</Pricing>\n";
    }
    out += "   <Creatives>\n    <Creative id=\"";
    xml_escape(out, v.creative_id);
    out += "\" sequence=\"1\">\n     <UniversalAdId idRegistry=\"breakstorm\">";
    xml_escape(out, v.creative_id);
    out += "</UniversalAdId>\n     <Linear>\n      <Duration>";
    hhmmss(out, v.duration_s);
    out += "</Duration>\n      <MediaFiles>\n       <MediaFile delivery=\"progressive\" type=\"video/mp4\" "
           "width=\"1920\" height=\"1080\">";
    xml_escape(out, v.url);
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
  out += ",\"programmatic_s\":";
  append_number(out, d.prog_s);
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
  out += ",\"value_total\":";
  append_number(out, static_cast<double>(d.welfare_micros) / 1000.0);
  out += ",\"decide_us\":";
  append_number(out, static_cast<double>(d.decide_ns / 100) / 10.0);
  out += ",\"slots\":[";
  for (size_t i = 0; i < d.slots.size(); ++i) {
    const PodSlot& s = d.slots[i];
    SlotView v = view_of(cat, d, s);
    if (i) out.push_back(',');
    out += "{\"seq\":";
    append_number(out, s.sequence);
    out += ",\"source\":";
    append_quoted(out, v.source);
    out += ",\"creative\":";
    append_quoted(out, v.creative_id);
    out += ",\"duration\":";
    append_number(out, v.duration_s);
    if (s.source != SlotSource::House) {
      out += ",\"advertiser\":";
      append_quoted(out, v.title);
      out += ",\"category\":";
      append_quoted(out, v.category);
      out += ",\"cpm\":";
      append_number(out, static_cast<double>(v.price_micros) / 1000.0);
      out += ",\"value_cpm\":";
      append_number(out, static_cast<double>(s.value_micros) / 1000.0);
      out += ",\"bid_type\":";
      append_quoted(out, bid_type_name(s.bid_type));
      if (s.source == SlotSource::Direct) {
        out += ",\"campaign\":";
        append_quoted(out, cat.campaigns[s.campaign].id);
        out += ",\"response\":";
        append_number(out, std::round(static_cast<double>(s.response) * 1e5) / 1e5);
      }
    }
    out += "}";
  }
  out += "]}";
}

}  // namespace bs
