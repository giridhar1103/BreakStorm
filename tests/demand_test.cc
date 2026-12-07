#include "check.h"
#include "decision/demand.h"
#include "decision/engine.h"
#include "json/json.h"

namespace {

const char* kCat = R"({
  "version": "t", "policy": {"creative_cooldown_s": 0},
  "advertisers": [{"id": "a1", "name": "Car", "category": "auto"}],
  "campaigns": [{"id": "c1", "advertiser": "a1", "cpm": 50, "segments": ["vip"],
                 "creatives": [{"id": "c1-30", "duration": 30}]}],
  "house": [{"id": "h5", "duration": 5}]
})";

bs::Bid bid(const char* crid, const char* cat, int dur, double price) {
  bs::Bid b;
  b.crid = crid;
  b.category = cat;
  b.duration_s = dur;
  b.price = price;
  return b;
}

}  // namespace

TEST(programmatic_fills_gap_and_keeps_separation) {
  std::string err;
  auto cat = bs::Catalog::load_json(kCat, &err);
  CHECK(cat != nullptr);
  bs::Engine eng(cat);
  bs::PodRequest r;
  r.request_id = "x";
  r.pod_dur_s = 90;
  r.max_slots = 4;
  r.segments.set(cat->segment_bit("vip"));
  bs::Decision d = eng.decide_direct(r, 1000);
  CHECK_EQ(d.paid_s, 30);  // the direct auto spot
  std::vector<bs::Bid> bids = {bid("p-auto", "auto", 30, 99),     // same category as direct: must be skipped
                               bid("p-qsr", "qsr", 30, 25), bid("p-qsr2", "qsr", 15, 24),  // one qsr at most
                               bid("p-tel", "telecom", 30, 20), bid("p-long", "beer", 60, 80)};
  int added = eng.fill_programmatic(d, r, bids);
  eng.finish(d, r);
  // Gap is 60s: beer 60s ($80) beats qsr 30 + telecom 30 ($45).
  CHECK_EQ(added, 1);
  CHECK_EQ(d.prog_s, 60);
  CHECK_EQ(d.paid_s, 90);
  CHECK_EQ(d.slate_s, 0);
  CHECK_EQ(d.revenue_micros, int64_t{130000});
  CHECK(d.slots.front().source == bs::SlotSource::Programmatic);  // $80 opens the break
  CHECK_EQ(eng.stats().separation_violations.value(), uint64_t{0});
}

TEST(programmatic_respects_floor_and_durations) {
  std::string err;
  auto cat = bs::Catalog::load_json(kCat, &err);
  bs::Engine eng(cat);
  bs::PodRequest r;
  r.request_id = "x";
  r.pod_dur_s = 30;
  r.max_slots = 2;
  r.rqddurs = {15, 30};
  r.min_cpm_per_sec = 1.0;  // a 30s spot must clear $30
  bs::Decision d = eng.decide_direct(r, 1000);  // no segment, so no direct spot
  CHECK_EQ(d.paid_s, 0);
  std::vector<bs::Bid> bids = {bid("cheap", "qsr", 30, 29), bid("odd", "beer", 20, 90), bid("ok", "telecom", 15, 16)};
  eng.fill_programmatic(d, r, bids);
  eng.finish(d, r);
  CHECK_EQ(d.prog_s, 15);
  CHECK_EQ(d.house_s, 15);
}

TEST(parse_bids_skips_bad_entries) {
  std::vector<bs::Bid> out;
  CHECK(bs::parse_bids(R"({"bids":[{"crid":"a","category":"qsr","duration":30,"price":12.5},
                                   {"crid":"","duration":30,"price":1},{"crid":"b","duration":0,"price":1}]})",
                       out));
  CHECK_EQ(out.size(), size_t{1});
  CHECK(out[0].crid == "a");
  CHECK(!bs::parse_bids("nope", out));
}

TEST(bid_cache_hands_out_each_bundle_once_and_expires) {
  bs::BidCache cache;
  std::vector<std::vector<bs::Bid>> bundles(3, std::vector<bs::Bid>{bid("a", "qsr", 30, 10)});
  cache.put(7, bundles, 40, 100);
  std::vector<bs::Bid> early;
  CHECK(!cache.take(7, 39, early));  // not active yet
  CHECK_EQ(cache.bundles(), size_t{3});
  std::vector<bs::Bid> out;
  CHECK(cache.take(7, 50, out));
  CHECK(cache.take(7, 50, out));
  CHECK(!cache.take(8, 50, out));
  CHECK(!cache.take(7, 101, out));  // last one expired
  CHECK_EQ(cache.bundles(), size_t{0});
}

TEST(cohort_mix_learns_shares) {
  bs::CohortMix mix;
  bs::Cohort a{501, 0}, b{602, 3};
  for (int i = 0; i < 300; ++i) mix.observe(a, true);
  for (int i = 0; i < 100; ++i) mix.observe(b, true);
  for (int i = 0; i < 400; ++i) mix.observe(a, false);
  auto top = mix.top(5);
  CHECK_EQ(top.size(), size_t{2});
  CHECK_EQ(top[0].cohort.metro, 501u);
  CHECK(top[0].share > 0.74 && top[0].share < 0.76);
  CHECK(mix.need_rate() > 0.49 && mix.need_rate() < 0.51);
}

TEST(cohort_uses_lowest_segment_bit) {
  bs::PodRequest r;
  r.metro = 501;
  r.segments.set(70);
  r.segments.set(5);
  bs::Cohort c = bs::cohort_of(r);
  CHECK_EQ(c.segment, 5);
  CHECK_EQ(c.metro, 501u);
  bs::PodRequest none;
  CHECK_EQ(bs::cohort_of(none).segment, -1);
}

TEST(bid_cache_counts_bundles_held_per_break) {
  bs::BidCache cache;
  std::vector<std::vector<bs::Bid>> two = {{bid("a", "beer", 30, 10)}, {bid("b", "beer", 30, 10)}};
  std::vector<std::vector<bs::Bid>> one = {{bid("c", "auto", 30, 10)}};
  cache.put(7, two, 1000, 2000);
  cache.put(7, one, 1500, 2500);  // a later break
  cache.put(bs::kPoolCohort, one, 1000, 2000);
  CHECK_EQ(cache.held(7, 1000), 2);
  CHECK_EQ(cache.held(7, 1500), 1);
  CHECK_EQ(cache.held(bs::kPoolCohort, 1000), 1);
  CHECK_EQ(cache.held(8, 1000), 0);
  std::vector<bs::Bid> out;
  CHECK(cache.take(7, 1000, out));
  CHECK_EQ(cache.held(7, 1000), 1);
}
