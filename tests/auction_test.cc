#include <algorithm>
#include <cstdio>
#include <cmath>
#include <map>
#include <random>
#include <set>

#include "check.h"
#include "common/hash.h"
#include "decision/engine.h"
#include "model/features.h"
#include "sim/world.h"

namespace {

// Random auction catalog: CPM bidders, CPC bidders and a couple of fixed deals.
std::string auction_catalog(uint32_t seed, int campaigns, bool cpc) {
  std::mt19937 rng(seed);
  const char* cats[] = {"auto", "qsr", "beer", "telecom", "travel", "retail"};
  std::string j = R"({"version":"auction","policy":{"creative_cooldown_s":0,"response_cap":0.1},"advertisers":[)";
  for (int a = 0; a < 12; ++a) {
    if (a) j += ",";
    j += R"({"id":"a)" + std::to_string(a) + R"(","category":")" + cats[a % 6] + "\"}";
  }
  j += R"(],"campaigns":[)";
  for (int c = 0; c < campaigns; ++c) {
    if (c) j += ",";
    std::string bid;
    int kind = static_cast<int>(rng() % 10);
    if (kind == 0) bid = R"("bid_type":"fixed","cpm":)" + std::to_string(30 + rng() % 40);
    else if (cpc && kind < 5) bid = R"("bid_type":"cpc","cpc":)" + std::to_string(0.5 + static_cast<double>(rng() % 300) / 100.0);
    else bid = R"("bid_type":"cpm","cpm":)" + std::to_string(5 + rng() % 60);
    j += R"({"id":"c)" + std::to_string(c) + R"(","advertiser":"a)" + std::to_string(rng() % 12) + R"(",)" + bid;
    if (rng() % 3 == 0) j += R"(,"segments":["s)" + std::to_string(rng() % 3) + "\"]";
    j += R"(,"creatives":[{"id":"k)" + std::to_string(c) + R"(","duration":)" + std::to_string(rng() % 2 ? 15 : 30) + "}]}";
  }
  j += R"(],"house":[{"id":"h","duration":5}]})";
  return j;
}

bs::PodRequest make_req(const bs::Catalog& cat, std::mt19937& rng) {
  bs::PodRequest r;
  r.request_id = "t";
  r.pod_dur_s = 30 * (1 + static_cast<int>(rng() % 4));
  r.max_slots = 2 + static_cast<int>(rng() % 4);
  r.min_cpm_per_sec = static_cast<double>(rng() % 3) * 0.2;
  for (int s = 0; s < 3; ++s) {
    int bit = cat.segment_bit("s" + std::to_string(s));
    if (bit >= 0 && rng() % 2) r.segments.set(bit);
  }
  r.household = 0;  // no history: keeps runs independent
  return r;
}

}  // namespace

TEST(vcg_prices_match_brute_force_vcg) {
  std::mt19937 rng(5);
  int mismatches = 0, checked = 0;
  for (int round = 0; round < 40; ++round) {
    std::string err;
    auto cat = bs::Catalog::load_json(auction_catalog(static_cast<uint32_t>(round), 14, false), &err);
    CHECK(cat != nullptr);
    if (!cat) return;
    bs::Engine eng(cat);
    for (int q = 0; q < 10; ++q) {
      bs::PodRequest r = make_req(*cat, rng);
      bs::Explanation ex = eng.explain(r, 1000);
      // Every eligible spot, not just each bucket's best: this is textbook VCG.
      std::vector<bs::Candidate> cands;
      for (const auto& row : ex.rows) {
        if (row.verdict == bs::Verdict::Won || row.verdict == bs::Verdict::NotChosen ||
            row.verdict == bs::Verdict::Outranked) {
          cands.push_back(bs::Candidate{row.creative, row.campaign, cat->campaigns[row.campaign].category,
                                        cat->creatives[row.creative].duration_s, row.value_micros});
        }
      }
      bs::PodBuilder::Scratch sc;
      const int64_t welfare = bs::PodBuilder::solve(cands.data(), static_cast<int>(cands.size()), r.pod_dur_s,
                                                    r.max_slots, sc).revenue_micros;
      for (const auto& row : ex.rows) {
        if (row.verdict != bs::Verdict::Won) continue;
        const auto& c = cat->campaigns[row.campaign];
        CHECK(row.price_micros <= row.value_micros);
        const int64_t floor = static_cast<int64_t>(std::ceil(r.min_cpm_per_sec * 1000 * cat->creatives[row.creative].duration_s));
        CHECK(row.price_micros >= std::min(floor, row.value_micros));
        if (c.bid_type == bs::BidType::Fixed) {
          CHECK_EQ(row.price_micros, c.price_micros());
          continue;
        }
        std::vector<bs::Candidate> without;
        for (const auto& x : cands) if (x.campaign != row.campaign) without.push_back(x);
        const int64_t w_minus = bs::PodBuilder::solve(without.data(), static_cast<int>(without.size()), r.pod_dur_s,
                                                      r.max_slots, sc).revenue_micros;
        const int64_t expect = std::clamp(w_minus - (welfare - row.value_micros), std::min(floor, row.value_micros),
                                          row.value_micros);
        ++checked;
        if (expect != row.price_micros) ++mismatches;
      }
    }
  }
  CHECK(checked > 50);
  CHECK_EQ(mismatches, 0);
}

TEST(vcg_price_does_not_move_when_a_winner_raises_its_bid) {
  // Truthfulness in miniature: while you keep winning, your price is set by others.
  std::string base = R"({"version":"t","policy":{"creative_cooldown_s":0},
    "advertisers":[{"id":"a","category":"auto"},{"id":"b","category":"auto"},{"id":"c","category":"beer"}],
    "campaigns":[
      {"id":"x","advertiser":"a","bid_type":"cpm","cpm":BID,"creatives":[{"id":"x1","duration":30}]},
      {"id":"y","advertiser":"b","bid_type":"cpm","cpm":40,"creatives":[{"id":"y1","duration":30}]},
      {"id":"z","advertiser":"c","bid_type":"cpm","cpm":25,"creatives":[{"id":"z1","duration":30}]}],
    "house":[]})";
  std::vector<int64_t> prices;
  for (int bid : {50, 80, 120}) {
    std::string j = base;
    j.replace(j.find("BID"), 3, std::to_string(bid));
    std::string err;
    auto cat = bs::Catalog::load_json(j, &err);
    bs::Engine eng(cat);
    bs::PodRequest r;
    r.request_id = "t";
    r.pod_dur_s = 60;
    r.max_slots = 2;
    auto d = eng.decide_direct(r, 1000, false);
    for (const auto& s : d.slots) {
      if (cat->campaigns[s.campaign].id == "x") prices.push_back(s.price_micros);
    }
  }
  CHECK_EQ(prices.size(), size_t{3});
  // x displaces y (same category, 40 CPM): it pays 40 whatever it bids.
  for (int64_t p : prices) CHECK_EQ(p, int64_t{40000});
}

TEST(pruned_scan_matches_full_scan_with_model_values) {
  std::mt19937 rng(11);
  std::string err;
  auto cat = bs::Catalog::load_json(auction_catalog(99, 60, true), &err);
  CHECK(cat != nullptr);
  bs::Engine eng(cat);
  bs::World world(*cat, 3);
  std::mt19937_64 orng(1);
  int mismatches = 0;
  for (int q = 0; q < 1500; ++q) {
    bs::PodRequest r = make_req(*cat, rng);
    r.household = bs::mix64(static_cast<uint64_t>(q % 50) + 1);
    // Let the model learn as we go so CPC values keep moving.
    auto d = eng.decide(r, 1000 + static_cast<uint32_t>(q));
    for (const auto& s : d.slots) {
      if (s.source != bs::SlotSource::Direct) continue;
      double p = world.response_rate(r.segments, r.metro, 0, false, s.campaign, s.creative, s.exposures, s.sequence);
      eng.learn(r, s, world.respond(p, orng), 1000 + static_cast<uint32_t>(q));
    }
    bs::PodRequest probe = make_req(*cat, rng);
    auto fast = eng.decide_direct(probe, 5000, false);
    auto full = eng.explain(probe, 5000).decision;
    std::multiset<uint32_t> a, b;
    for (const auto& s : fast.slots) a.insert(s.creative);
    for (const auto& s : full.slots) b.insert(s.creative);
    if (a != b || fast.revenue_micros != full.revenue_micros) ++mismatches;
  }
  CHECK_EQ(mismatches, 0);
}

TEST(explain_gives_every_creative_one_verdict) {
  std::mt19937 rng(2);
  std::string err;
  auto cat = bs::Catalog::load_json(auction_catalog(7, 40, true), &err);
  bs::Engine eng(cat);
  bs::PodRequest r = make_req(*cat, rng);
  r.rqddurs = {30};
  auto ex = eng.explain(r, 1000);
  std::map<uint32_t, int> seen;
  for (const auto& row : ex.rows) seen[row.creative]++;
  CHECK_EQ(seen.size(), cat->creatives.size());
  for (const auto& [cr, n] : seen) CHECK_EQ(n, 1);
  int won = 0, duration = 0;
  for (const auto& row : ex.rows) {
    won += row.verdict == bs::Verdict::Won;
    duration += row.verdict == bs::Verdict::Duration;
    if (row.verdict == bs::Verdict::Outranked) CHECK(row.beaten_by != UINT32_MAX);
  }
  CHECK_EQ(won, static_cast<int>(ex.decision.slots.size()));
  CHECK(duration > 0);  // the 15 second creatives
}

TEST(ftrl_learns_the_hidden_world) {
  std::string err;
  auto cat = bs::Catalog::load_json(auction_catalog(21, 40, true), &err);
  bs::World world(*cat, 9);
  bs::Ftrl model;
  std::mt19937_64 rng(4);
  std::vector<std::pair<double, double>> scored;  // (prediction, true rate)
  for (int i = 0; i < 200000; ++i) {
    bs::SegMask segs;
    for (int s = 0; s < 3; ++s) {
      int bit = cat->segment_bit("s" + std::to_string(s));
      if (bit >= 0 && rng() % 2) segs.set(bit);
    }
    uint32_t metro = static_cast<uint32_t>(rng() % 5);
    int daypart = static_cast<int>(rng() % 6);
    uint32_t cmp = static_cast<uint32_t>(rng() % cat->campaigns.size());
    uint32_t cr = cat->campaigns[cmp].creatives[0];
    int exposures = static_cast<int>(rng() % 3);
    int pos = 1 + static_cast<int>(rng() % 4);
    bs::FeatureContext ctx{&segs, metro, daypart, false};
    uint64_t f[bs::kMaxFeatures];
    int n = bs::extract_features(ctx, *cat, cmp, cr, exposures, pos, f);
    double truth = world.response_rate(segs, metro, daypart, false, cmp, cr, exposures, pos);
    double p = model.predict(f, n);
    int y = world.respond(truth, rng) ? 1 : 0;
    model.observe(p, y);
    model.update(f, n, p, y);
    if (i > 190000) scored.emplace_back(p, truth);
  }
  auto h = model.health();
  CHECK(h.auc > 0.68);
  CHECK(std::fabs(h.mean_pred - h.mean_label) < 0.006);  // calibrated on average
  // Predictions should track the true rates, not just the labels.
  double mp = 0, mt = 0;
  for (auto& [p, t] : scored) { mp += p; mt += t; }
  mp /= static_cast<double>(scored.size());
  mt /= static_cast<double>(scored.size());
  double cov = 0, vp = 0, vt = 0;
  for (auto& [p, t] : scored) { cov += (p - mp) * (t - mt); vp += (p - mp) * (p - mp); vt += (t - mt) * (t - mt); }
  CHECK(cov / std::sqrt(vp * vt) > 0.7);
}

TEST(pacing_slows_overspenders_and_speeds_up_laggards) {
  std::string j = R"({"version":"t","policy":{"creative_cooldown_s":0,"flight_s":1000},
    "advertisers":[{"id":"a","category":"auto"},{"id":"b","category":"beer"}],
    "campaigns":[
      {"id":"fast","advertiser":"a","bid_type":"cpm","cpm":50,"budget":1.0,"creatives":[{"id":"f1","duration":30}]},
      {"id":"slow","advertiser":"b","bid_type":"cpm","cpm":20,"budget":1000.0,"creatives":[{"id":"s1","duration":30}]}],
    "house":[]})";
  std::string err;
  auto cat = bs::Catalog::load_json(j, &err);
  bs::Engine eng(cat);
  eng.tick(10000);  // flight starts
  eng.tick(10000);  // controller state
  bs::PodRequest r;
  r.request_id = "t";
  r.pod_dur_s = 60;
  r.max_slots = 2;
  r.min_cpm_per_sec = 1.0;  // reserve: $30 CPM for a 30s spot. Without one, VCG with no rival charges nothing.
  for (int i = 0; i < 15; ++i) eng.decide(r, 10001);  // "fast" burns most of its $1 at once
  for (int t = 1; t <= 10; ++t) eng.tick(10000 + static_cast<uint32_t>(t * 10));  // 10% of the flight
  CHECK(eng.pace(0) < 0.5f);   // far ahead of plan
  CHECK(eng.pace(1) >= 0.99f); // behind plan, stays at full bid
  auto rows = eng.pacing(10100);
  CHECK_EQ(rows.size(), size_t{2});
}

TEST(pacing_flights_roll_over_and_reset_budgets) {
  std::string j = R"({"version":"t","policy":{"creative_cooldown_s":0,"flight_s":100},
    "advertisers":[{"id":"a","category":"auto"}],
    "campaigns":[{"id":"x","advertiser":"a","bid_type":"cpm","cpm":50,"budget":0.2,"creatives":[{"id":"x1","duration":30}]}],
    "house":[]})";
  std::string err;
  auto cat = bs::Catalog::load_json(j, &err);
  bs::Engine eng(cat);
  eng.tick(1000);
  eng.tick(1000);
  bs::PodRequest r;
  r.request_id = "t";
  r.pod_dur_s = 30;
  r.max_slots = 1;
  r.min_cpm_per_sec = 1.0;
  for (int i = 0; i < 10; ++i) eng.decide(r, 1001);
  CHECK(eng.spent_micros(0) >= 150000);  // most of the $0.20
  eng.tick(1100);                        // flight over: next one starts fresh
  CHECK_EQ(eng.spent_micros(0), int64_t{0});
  CHECK_EQ(eng.flights_completed(), 1u);
  CHECK(eng.pace(0) >= 0.99f);
}

TEST(ftrl_checkpoint_round_trips) {
  bs::Ftrl a;
  uint64_t f[3] = {11, 22, 33};
  for (int i = 0; i < 500; ++i) {
    double p = a.predict(f, 3);
    a.update(f, 3, p, i % 7 == 0);
  }
  const std::string path = "/tmp/bstest-model.bin";
  CHECK(a.save(path));
  bs::Ftrl b;
  CHECK(b.load(path));
  CHECK(std::fabs(a.predict(f, 3) - b.predict(f, 3)) < 1e-9);
  CHECK_EQ(b.health().updates, a.health().updates);
  bs::FtrlOptions other;
  other.bits = 18;
  bs::Ftrl c(other);
  CHECK(!c.load(path));  // a table of a different size is refused
  std::remove(path.c_str());
}

TEST(first_price_bidders_learn_to_shade_online) {
  std::string j = R"({"version":"t","policy":{"creative_cooldown_s":0},
    "advertisers":[{"id":"a","category":"auto"},{"id":"b","category":"auto"},{"id":"c","category":"auto"},{"id":"d","category":"auto"}],
    "campaigns":[
      {"id":"w","advertiser":"a","bid_type":"cpm","cpm":60,"creatives":[{"id":"w1","duration":30}]},
      {"id":"x","advertiser":"b","bid_type":"cpm","cpm":50,"creatives":[{"id":"x1","duration":30}]},
      {"id":"y","advertiser":"c","bid_type":"cpm","cpm":40,"creatives":[{"id":"y1","duration":30}]},
      {"id":"z","advertiser":"d","bid_type":"cpm","cpm":30,"creatives":[{"id":"z1","duration":30}]}],
    "house":[]})";
  std::string err;
  auto cat = bs::Catalog::load_json(j, &err);
  bs::EngineOptions o;
  o.vcg = false;
  bs::Engine eng(cat, o);
  eng.set_learn_shading(true);
  bs::PodRequest r;
  r.request_id = "t";
  r.pod_dur_s = 30;
  r.max_slots = 1;
  uint32_t now = 100000;
  int64_t revenue_late = 0;
  for (int sec = 0; sec < 900; ++sec, ++now) {
    for (int k = 0; k < 20; ++k) {
      auto d = eng.decide(r, now);
      if (sec >= 840) revenue_late += d.revenue_micros;
    }
    eng.tick(now);
  }
  // Naive first price: the 60 CPM bidder wins every break at its full bid.
  const int64_t revenue_naive = 60LL * 20 * 60000;
  float mean = 0;
  for (uint32_t c = 0; c < 4; ++c) mean += eng.shade(c);
  mean /= 4;
  CHECK(mean < 0.95f);                    // they learned to bid below value
  CHECK(eng.surplus_micros(0) > 0);       // and the strongest bidder keeps some of its value
  CHECK(revenue_late < revenue_naive);    // which is revenue the exchange no longer captures
  eng.set_vcg(true);                      // under VCG truthful bidding is optimal again
  eng.tick(now + 1);
  for (uint32_t c = 0; c < 4; ++c) CHECK_EQ(eng.shade(c), 1.0f);
}

TEST(holdout_households_never_see_the_campaign_and_leave_a_ghost) {
  std::string j = R"({"version":"t","policy":{"creative_cooldown_s":0},
    "advertisers":[{"id":"a","category":"auto"},{"id":"b","category":"beer"}],
    "campaigns":[
      {"id":"big","advertiser":"a","bid_type":"cpm","cpm":60,"creatives":[{"id":"b1","duration":30}]},
      {"id":"small","advertiser":"b","bid_type":"cpm","cpm":20,"creatives":[{"id":"s1","duration":30}]}],
    "house":[]})";
  std::string err;
  auto cat = bs::Catalog::load_json(j, &err);
  bs::EngineOptions o;
  o.holdout = 0.2;
  bs::Engine eng(cat, o);
  bs::PodRequest r;
  r.request_id = "t";
  r.pod_dur_s = 30;
  r.max_slots = 1;
  int held = 0, ghosts = 0, total = 2000;
  for (int h = 1; h <= total; ++h) {
    r.household = 0x1234567ull * static_cast<uint64_t>(h);
    auto d = eng.decide(r, 100000 + static_cast<uint32_t>(h));
    const bool out = eng.held_out(r.household, 0);
    held += out;
    if (out && eng.held_out(r.household, 1)) {  // held out of both: nothing paid can run
      CHECK(d.slots.empty() || d.slots[0].source != bs::SlotSource::Direct);
      ++ghosts;
      continue;
    }
    CHECK_EQ(d.slots.size(), 1u);
    if (out) {
      CHECK_EQ(d.slots[0].campaign, 1u);    // the runner-up took the slot
      CHECK_EQ(d.ghosts.size(), 1u);         // and the would-be spot was logged
      CHECK_EQ(d.ghosts[0].campaign, 0u);
      ++ghosts;
    } else {
      CHECK_EQ(d.slots[0].campaign, 0u);
      CHECK(d.ghosts.empty());
    }
  }
  CHECK(held > total * 0.17 && held < total * 0.23);  // about 20%
  CHECK_EQ(ghosts, held);
  eng.set_holdout(0);
  r.household = 0x1234567ull;
  for (int h = 1; h <= 50; ++h) {
    r.household = 0x1234567ull * static_cast<uint64_t>(h);
    CHECK(eng.decide(r, 200000 + static_cast<uint32_t>(h)).ghosts.empty());
  }
}

TEST(an_exposure_from_another_node_counts_toward_the_cap) {
  std::string j = R"({"version":"t","policy":{"creative_cooldown_s":0},
    "advertisers":[{"id":"a","category":"auto"},{"id":"b","category":"beer"}],
    "campaigns":[
      {"id":"capped","advertiser":"a","bid_type":"cpm","cpm":60,"freq_cap":{"max":1,"window_s":3600},"creatives":[{"id":"c1","duration":30}]},
      {"id":"other","advertiser":"b","bid_type":"cpm","cpm":20,"creatives":[{"id":"o1","duration":30}]}],
    "house":[]})";
  std::string err;
  auto cat = bs::Catalog::load_json(j, &err);
  bs::Engine a(cat), b(cat);
  bs::PodRequest r;
  r.request_id = "t";
  r.pod_dur_s = 30;
  r.max_slots = 1;
  r.household = 42;
  auto first = a.decide(r, 100000);
  CHECK_EQ(first.slots[0].campaign, 0u);
  // Node b has not heard about it yet: the cap would be broken there.
  CHECK_EQ(b.decide_direct(r, 100001, false).slots[0].campaign, 0u);
  b.apply_remote_exposure(42, first.slots[0].campaign, first.slots[0].creative, 100000);
  auto second = b.decide(r, 100002);
  CHECK_EQ(second.slots[0].campaign, 1u);  // capped there too now
}
