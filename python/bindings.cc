// Python bindings for the decision engine and the pod solver.
#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <memory>
#include <string>

#include "catalog/catalog.h"
#include "common/hash.h"
#include "decision/demand.h"
#include "decision/engine.h"
#include "decision/pod_builder.h"
#include "decision/request.h"
#include "decision/vast.h"
#include "json/json.h"
#include "model/features.h"
#include "model/ftrl.h"
#include "sim/world.h"

namespace py = pybind11;
using namespace bs;

namespace {

SegMask mask_of(const Catalog& cat, const std::vector<std::string>& segments) {
  SegMask m;
  for (const auto& s : segments) {
    int bit = cat.segment_bit(s);
    if (bit >= 0) m.set(bit);
  }
  return m;
}

// The production model and feature hashing, trainable from Python.
struct FtrlModel {
  std::shared_ptr<Catalog> cat;
  Ftrl model;
  FtrlModel(std::shared_ptr<Catalog> c, int bits) : cat(std::move(c)), model([bits] { FtrlOptions o; o.bits = bits; return o; }()) {}
  int features(const std::vector<std::string>& segments, uint32_t metro, int daypart, bool live, uint32_t campaign,
               uint32_t creative, int exposures, int position, uint64_t* f) const {
    SegMask m = mask_of(*cat, segments);
    FeatureContext ctx{&m, metro, daypart, live};
    return extract_features(ctx, *cat, campaign, creative, exposures, position, f);
  }
};

PodRequest make_request(const Catalog& cat, const std::string& household, const std::vector<std::string>& segments,
                        uint32_t metro, int pod_s, int max_slots, const std::vector<int>& rqddurs,
                        double min_cpm_per_sec, const std::string& event_id) {
  PodRequest r;
  r.request_id = "py";
  r.household_id = household;
  r.household = household.empty() ? 0 : hash_id(household);
  for (const auto& s : segments) {
    int bit = cat.segment_bit(s);
    if (bit >= 0) r.segments.set(bit);
  }
  r.metro = metro;
  r.pod_dur_s = pod_s;
  r.max_slots = max_slots;
  r.rqddurs = rqddurs;
  std::sort(r.rqddurs.begin(), r.rqddurs.end());
  r.min_cpm_per_sec = min_cpm_per_sec;
  r.event_id = event_id;
  r.live = !event_id.empty();
  if (pod_s <= 0 || pod_s > cat.policy.max_pod_s) throw py::value_error("pod_s out of range");
  return r;
}

py::dict decision_dict(const Catalog& cat, const Decision& d) {
  py::list slots;
  for (const PodSlot& s : d.slots) {
    py::dict x;
    x["seq"] = s.sequence;
    x["duration"] = s.duration_s;
    x["cpm"] = static_cast<double>(s.price_micros) / 1000.0;
    x["value_cpm"] = static_cast<double>(s.value_micros) / 1000.0;
    switch (s.source) {
      case SlotSource::Direct: {
        const Creative& cr = cat.creatives[s.creative];
        const Campaign& c = cat.campaigns[cr.campaign];
        x["source"] = "direct";
        x["creative"] = cr.id;
        x["campaign"] = c.id;
        x["campaign_index"] = cr.campaign;
        x["creative_index"] = s.creative;
        x["exposures"] = s.exposures;
        x["category"] = cat.categories[c.category];
        break;
      }
      case SlotSource::Programmatic: {
        const Bid& b = d.prog[s.creative];
        x["source"] = "programmatic";
        x["creative"] = b.crid;
        x["category"] = b.category;
        break;
      }
      case SlotSource::House:
        x["source"] = "house";
        x["creative"] = cat.house[s.creative].id;
        break;
    }
    slots.append(x);
  }
  py::dict out;
  out["pod_s"] = d.pod_s;
  out["paid_s"] = d.paid_s;
  out["programmatic_s"] = d.prog_s;
  out["house_s"] = d.house_s;
  out["slate_s"] = d.slate_s;
  out["cpm_total"] = static_cast<double>(d.revenue_micros) / 1000.0;
  out["decide_ns"] = d.decide_ns;
  out["scanned"] = d.scanned;
  out["slots"] = slots;
  py::list ghosts;
  for (const Ghost& g : d.ghosts) {
    py::dict x;
    x["campaign_index"] = g.campaign;
    x["creative_index"] = g.creative;
    x["campaign"] = cat.campaigns[g.campaign].id;
    ghosts.append(x);
  }
  out["ghosts"] = ghosts;
  return out;
}

std::vector<Bid> bids_from(const py::list& bids) {
  std::vector<Bid> out;
  for (const auto& item : bids) {
    py::dict b = item.cast<py::dict>();
    Bid bid;
    bid.crid = b.contains("crid") ? b["crid"].cast<std::string>() : "py-bid";
    bid.category = b["category"].cast<std::string>();
    bid.duration_s = b["duration"].cast<int>();
    bid.price = b["price"].cast<double>();
    out.push_back(std::move(bid));
  }
  return out;
}

}  // namespace

PYBIND11_MODULE(_breakstorm, m) {
  m.doc() = "BreakStorm decision engine";

  py::class_<Catalog, std::shared_ptr<Catalog>>(m, "Catalog")
      .def_static(
          "from_file",
          [](const std::string& path) {
            std::string err;
            auto c = Catalog::load_file(path, &err);
            if (!c) throw py::value_error(err);
            return std::const_pointer_cast<Catalog>(c);
          },
          py::arg("path"))
      .def_static(
          "from_json",
          [](const std::string& text) {
            std::string err;
            auto c = Catalog::load_json(text, &err);
            if (!c) throw py::value_error(err);
            return std::const_pointer_cast<Catalog>(c);
          },
          py::arg("text"))
      .def_property_readonly("version", [](const Catalog& c) { return c.version; })
      .def_property_readonly("categories", [](const Catalog& c) { return c.categories; })
      .def_property_readonly("segments", [](const Catalog& c) { return c.segment_names; })
      .def_property_readonly("n_campaigns", [](const Catalog& c) { return c.campaigns.size(); })
      .def_property_readonly("n_creatives", [](const Catalog& c) { return c.creatives.size(); })
      .def_property_readonly("campaigns", [](const Catalog& c) {
        py::list out;
        for (size_t i = 0; i < c.campaigns.size(); ++i) {
          const Campaign& k = c.campaigns[i];
          py::dict d;
          d["index"] = i;
          d["id"] = k.id;
          d["bid_type"] = bid_type_name(k.bid_type);
          d["bid"] = k.bid;
          d["category"] = c.categories[k.category];
          d["category_index"] = k.category;
          d["advertiser"] = k.advertiser;
          d["creatives"] = k.creatives;
          out.append(d);
        }
        return out;
      });

  py::class_<Engine>(m, "Engine")
      .def(py::init([](std::shared_ptr<Catalog> cat, size_t freq_capacity, bool vcg, double holdout) {
             EngineOptions o;
             o.freq_capacity = freq_capacity;
             o.vcg = vcg;
             o.holdout = holdout;
             return std::make_unique<Engine>(cat, o);
           }),
           py::arg("catalog"), py::arg("freq_capacity") = 200000, py::arg("vcg") = true, py::arg("holdout") = 0.0,
           py::keep_alive<1, 2>(),
           "vcg=False runs a first-price auction: auction winners pay what they bid. holdout is the share of "
           "households kept out of each campaign; decisions then list the spots they would have seen as ghosts.")
      .def("held_out", [](const Engine& e, const std::string& household, uint32_t campaign) {
             return e.held_out(hash_id(household), campaign);
           }, py::arg("household"), py::arg("campaign"))
      .def("set_shade", [](Engine& e, uint32_t campaign, float s) { e.set_shade(campaign, s); }, py::arg("campaign"),
           py::arg("shade"), "Share of its value campaign (by index) bids. 1.0 is truthful.")
      .def("shade", [](const Engine& e, uint32_t campaign) { return e.shade(campaign); })
      .def(
          "decide",
          [](Engine& e, const std::string& household, const std::vector<std::string>& segments, uint32_t metro,
             int pod_s, int max_slots, const std::vector<int>& rqddurs, double min_cpm_per_sec,
             const std::string& event_id, uint32_t now, bool commit, const py::object& bids) {
            const Catalog& cat = e.catalog();
            PodRequest r = make_request(cat, household, segments, metro, pod_s, max_slots, rqddurs, min_cpm_per_sec,
                                        event_id);
            Decision d;
            {
              py::gil_scoped_release release;
              d = e.decide_direct(r, now, commit);
            }
            if (!bids.is_none()) e.fill_programmatic(d, r, bids_from(bids.cast<py::list>()));
            if (commit) e.finish(d, r);
            return decision_dict(cat, d);
          },
          py::arg("household") = "", py::arg("segments") = std::vector<std::string>{}, py::arg("metro") = 0,
          py::arg("pod_s") = 120, py::arg("max_slots") = 6, py::arg("rqddurs") = std::vector<int>{15, 30},
          py::arg("min_cpm_per_sec") = 0.0, py::arg("event_id") = "", py::arg("now") = 0, py::arg("commit") = true,
          py::arg("bids") = py::none(),
          "Decide one break. commit=False is a dry run: nothing is recorded and no house fill is added.")
      .def("cohort_key",
           [](Engine& e, const std::vector<std::string>& segments, uint32_t metro) {
             PodRequest r = make_request(e.catalog(), "", segments, metro, 30, 1, {}, 0, "");
             return cohort_of(r).key();
           })
      .def("spent_usd", [](const Engine& e, const std::string& campaign) {
        int idx = e.catalog().campaign_index(campaign);
        if (idx < 0) throw py::key_error(campaign);
        return static_cast<double>(e.spent_micros(static_cast<uint32_t>(idx))) / 1e6;
      });

  py::class_<World>(m, "World")
      .def(py::init([](std::shared_ptr<Catalog> cat, uint64_t seed) { return std::make_unique<World>(*cat, seed); }),
           py::arg("catalog"), py::arg("seed") = 7, py::keep_alive<1, 2>())
      .def(
          "response_rate",
          [](const World& w, std::shared_ptr<Catalog> cat, const std::vector<std::string>& segments, uint32_t metro,
             int daypart, bool live, uint32_t campaign, uint32_t creative, int exposures, int position) {
            return w.response_rate(mask_of(*cat, segments), metro, daypart, live, campaign, creative, exposures, position);
          },
          py::arg("catalog"), py::arg("segments"), py::arg("metro"), py::arg("daypart"), py::arg("live"), py::arg("campaign"),
          py::arg("creative"), py::arg("exposures") = 0, py::arg("position") = 1,
          "The hidden true response rate the models are trying to learn.")
      .def("lift_share", &World::lift_share, py::arg("campaign"), "Hidden share of conversions the ad really causes.")
      .def(
          "organic_rate",
          [](const World& w, std::shared_ptr<Catalog> cat, const std::vector<std::string>& segments, uint32_t metro,
             int daypart, bool live, uint32_t campaign, uint32_t creative) {
            return w.organic_rate(mask_of(*cat, segments), metro, daypart, live, campaign, creative);
          },
          py::arg("catalog"), py::arg("segments"), py::arg("metro"), py::arg("daypart"), py::arg("live"), py::arg("campaign"),
          py::arg("creative"))
      .def(
          "incremental_rate",
          [](const World& w, std::shared_ptr<Catalog> cat, const std::vector<std::string>& segments, uint32_t metro,
             int daypart, bool live, uint32_t campaign, uint32_t creative, int exposures, int position) {
            return w.incremental_rate(mask_of(*cat, segments), metro, daypart, live, campaign, creative, exposures, position);
          },
          py::arg("catalog"), py::arg("segments"), py::arg("metro"), py::arg("daypart"), py::arg("live"), py::arg("campaign"),
          py::arg("creative"), py::arg("exposures") = 0, py::arg("position") = 1);

  py::class_<FtrlModel>(m, "FtrlModel")
      .def(py::init<std::shared_ptr<Catalog>, int>(), py::arg("catalog"), py::arg("bits") = 20)
      .def(
          "predict",
          [](const FtrlModel& fm, const std::vector<std::string>& segments, uint32_t metro, int daypart, bool live,
             uint32_t campaign, uint32_t creative, int exposures, int position) {
            uint64_t f[kMaxFeatures];
            int n = fm.features(segments, metro, daypart, live, campaign, creative, exposures, position, f);
            return fm.model.predict(f, n);
          },
          py::arg("segments"), py::arg("metro"), py::arg("daypart"), py::arg("live"), py::arg("campaign"),
          py::arg("creative"), py::arg("exposures") = 0, py::arg("position") = 1)
      .def(
          "update",
          [](FtrlModel& fm, const std::vector<std::string>& segments, uint32_t metro, int daypart, bool live,
             uint32_t campaign, uint32_t creative, int exposures, int position, int label) {
            uint64_t f[kMaxFeatures];
            int n = fm.features(segments, metro, daypart, live, campaign, creative, exposures, position, f);
            double p = fm.model.predict(f, n);
            fm.model.update(f, n, p, label);
            return p;
          },
          py::arg("segments"), py::arg("metro"), py::arg("daypart"), py::arg("live"), py::arg("campaign"),
          py::arg("creative"), py::arg("exposures"), py::arg("position"), py::arg("label"),
          "One online step; returns the prediction made before the update.");

  m.def(
      "solve_pod",
      [](py::array_t<int, py::array::c_style | py::array::forcecast> category,
         py::array_t<int, py::array::c_style | py::array::forcecast> duration,
         py::array_t<double, py::array::c_style | py::array::forcecast> cpm, int pod_s, int max_slots) {
        auto c = category.unchecked<1>();
        auto d = duration.unchecked<1>();
        auto p = cpm.unchecked<1>();
        if (c.shape(0) != d.shape(0) || c.shape(0) != p.shape(0)) throw py::value_error("arrays differ in length");
        std::vector<Candidate> cands(static_cast<size_t>(c.shape(0)));
        for (py::ssize_t i = 0; i < c.shape(0); ++i) {
          cands[static_cast<size_t>(i)] = Candidate{static_cast<uint32_t>(i), static_cast<uint32_t>(i),
                                                    static_cast<uint16_t>(c(i)), d(i),
                                                    static_cast<int64_t>(p(i) * 1000.0 + 0.5)};
        }
        PodBuilder::Scratch sc;
        PodPlan plan;
        {
          py::gil_scoped_release release;
          plan = PodBuilder::solve(cands.data(), static_cast<int>(cands.size()), pod_s, max_slots, sc);
        }
        std::sort(plan.chosen.begin(), plan.chosen.end());
        py::dict out;
        out["chosen"] = plan.chosen;
        out["filled_s"] = plan.filled_s;
        out["cpm_total"] = static_cast<double>(plan.revenue_micros) / 1000.0;
        return out;
      },
      py::arg("category"), py::arg("duration"), py::arg("cpm"), py::arg("pod_s"), py::arg("max_slots"),
      "Exact pod: at most one spot per category, within pod_s and max_slots, maximum total CPM.");
}
