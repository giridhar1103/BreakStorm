#include "service.h"

#include <dirent.h>

#include <cctype>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <map>
#include <sstream>

#include "http/client.h"
#include "json/json.h"
#include "model/features.h"

#include <random>

namespace bs {

namespace {

// One live-call pool per worker, and a separate one on worker 0 for prefetch
// so buying ahead never takes connections from viewers waiting right now.
thread_local std::unique_ptr<http::Upstream> tl_live;
thread_local std::unique_ptr<http::Upstream> tl_prefetch;

uint32_t unix_now() { return static_cast<uint32_t>(std::time(nullptr)); }

void error_body(http::Response& resp, int status, std::string_view msg) {
  resp.status = status;
  resp.content_type = "application/json";
  resp.body = "{\"error\":";
  json::append_quoted(resp.body, msg);
  resp.body += "}";
}

std::vector<int> bid_durations(const PodRequest& r) {
  if (!r.rqddurs.empty()) return r.rqddurs;
  return {15, 30};
}

}  // namespace

Service::Service(std::shared_ptr<const Catalog> catalog, EngineOptions eopts, ServiceOptions sopts)
    : catalog_(catalog),
      engine_(catalog, eopts),
      opts_(std::move(sopts)),
      prefetch_on_(opts_.prefetch),
      safety_(opts_.prefetch_safety),
      timeout_ms_(opts_.demand_timeout_ms),
      max_queue_(opts_.demand_max_queue >= 0 ? opts_.demand_max_queue : opts_.demand_conns) {
  if (!opts_.web_dir.empty()) load_web_dir(opts_.web_dir);
  pool_on_.store(opts_.prefetch_pool);
  replan_s_.store(opts_.prefetch_replan_s);
  if (opts_.simulate_outcomes) world_ = std::make_unique<World>(*catalog_, opts_.world_seed);
  if (!opts_.state_dir.empty()) {
    const std::string path = opts_.state_dir + "/model.bin";
    if (engine_.model().load(path)) {
      std::fprintf(stderr, "model: warm start from %s (%llu updates)\n", path.c_str(),
                   static_cast<unsigned long long>(engine_.model().health().updates));
    }
  }
}

void Service::simulate(const PodRequest& req, const Decision& d, uint32_t now) {
  if (!world_) return;
  thread_local std::mt19937_64 rng(std::random_device{}());
  const int daypart = daypart_of(now);
  for (const PodSlot& slot : d.slots) {
    if (slot.source != SlotSource::Direct) continue;
    // A viewer who saw the ad converts organically or because of it.
    const double organic = world_->organic_rate(req.segments, req.metro, daypart, req.live, slot.campaign, slot.creative);
    const double incremental = world_->incremental_rate(req.segments, req.metro, daypart, req.live, slot.campaign,
                                                        slot.creative, slot.exposures, slot.sequence);
    const double rate = std::min(0.5, organic + incremental);
    const bool converted = world_->respond(rate, rng);
    engine_.learn(req, slot, converted, now);
    engine_.record_outcome(slot.campaign, true, converted, incremental, rate);
  }
  // Held-out viewers who would have seen an ad can still convert on their own.
  for (const Ghost& g : d.ghosts) {
    const double organic = world_->organic_rate(req.segments, req.metro, daypart, req.live, g.campaign, g.creative);
    engine_.record_outcome(g.campaign, false, world_->respond(organic, rng));
  }
}

namespace {
uint64_t unix_ns() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}
thread_local std::vector<std::unique_ptr<http::Upstream>> tl_peers;
}  // namespace

void Service::start_replication() {
  if (!server_ || opts_.peers.empty()) return;
  server_->loop(0).post([this] {
    struct Repeat {
      static void arm(Service* svc) {
        http::Loop::current()->add_timer(static_cast<uint64_t>(svc->opts_.replicate_ms) * 1'000'000ull, [svc] {
          svc->flush_exposures();
          arm(svc);
        });
      }
    };
    Repeat::arm(this);
  });
}

void Service::flush_exposures() {
  std::vector<ExposureRec> batch;
  {
    std::lock_guard<std::mutex> lock(outbox_mu_);
    batch.swap(outbox_);
  }
  if (batch.empty()) return;
  if (tl_peers.empty()) {
    for (const auto& [host, port] : opts_.peers) {
      tl_peers.push_back(std::make_unique<http::Upstream>(
          *http::Loop::current(), http::UpstreamOptions{host, static_cast<uint16_t>(port), 4}));
    }
  }
  // Plain text, one exposure per line, after a header line with the token,
  // the sending node and when the batch left.
  std::string body = opts_.cluster_token + " " + opts_.node + " " + std::to_string(unix_ns()) + "\n";
  body.reserve(body.size() + batch.size() * 40);
  for (const ExposureRec& e : batch) {
    body += std::to_string(e.household) + " " + std::to_string(e.campaign) + " " + std::to_string(e.creative) + " " +
            std::to_string(e.ts) + "\n";
  }
  const uint64_t n = batch.size();
  for (auto& up : tl_peers) {
    up->post("/v1/internal/exposures", body, 500'000'000ull, [this, n](http::UpstreamResult r) {
      if (r.status == 200) replicated_out_.add(n);
      else replication_failures_.add(n);
    });
  }
}

void Service::handle_exposures(const http::Request& req, http::Response& resp) {
  if (req.method != "POST") return error_body(resp, 405, "use POST");
  std::string_view b = req.body;
  const size_t nl = b.find('\n');
  if (nl == std::string_view::npos) return error_body(resp, 400, "empty batch");
  std::string_view head = b.substr(0, nl);
  const size_t sp1 = head.find(' ');
  const size_t sp2 = sp1 == std::string_view::npos ? sp1 : head.find(' ', sp1 + 1);
  if (sp2 == std::string_view::npos || opts_.cluster_token.empty() || head.substr(0, sp1) != opts_.cluster_token) {
    return error_body(resp, 403, "not a cluster peer");
  }
  const uint64_t sent = std::strtoull(std::string(head.substr(sp2 + 1)).c_str(), nullptr, 10);
  const uint64_t now = unix_ns();
  if (sent && now > sent) replication_lag_ns_.record(now - sent);
  uint64_t applied = 0;
  size_t pos = nl + 1;
  while (pos < b.size()) {
    size_t end = b.find('\n', pos);
    if (end == std::string_view::npos) end = b.size();
    const std::string line(b.substr(pos, end - pos));
    pos = end + 1;
    unsigned long long hh = 0;
    unsigned campaign = 0, creative = 0, ts = 0;
    if (std::sscanf(line.c_str(), "%llu %u %u %u", &hh, &campaign, &creative, &ts) != 4) continue;
    engine_.apply_remote_exposure(hh, campaign, creative, ts);
    ++applied;
  }
  replicated_in_.add(applied);
  resp.body = "{\"applied\":" + std::to_string(applied) + "}";
}

void Service::start_ticker() {
  if (!server_) return;
  server_->loop(0).post([this] {
    struct Repeat {
      static void arm(Service* svc) {
        http::Loop::current()->add_timer(1'000'000'000ull, [svc] {
          svc->tick();
          arm(svc);
        });
      }
    };
    Repeat::arm(this);
  });
}

void Service::tick() {
  const uint32_t now = static_cast<uint32_t>(std::time(nullptr));
  engine_.tick(now);
  if (!opts_.state_dir.empty() && now % 60 == 0) {
    // Runs on worker 0; writing 8 MB takes a few milliseconds.
    if (!engine_.model().save(opts_.state_dir + "/model.bin")) std::fprintf(stderr, "model: checkpoint failed\n");
  }
  const auto& st = engine_.stats();
  Point pt;
  pt.ts = now;
  pt.pods = st.requests.value();
  pt.pod_s = st.pod_seconds.value();
  pt.paid_s = st.paid_seconds.value();
  pt.prog_s = st.prog_seconds.value();
  pt.revenue = st.revenue_micros.value();
  pt.welfare = st.welfare_micros.value();
  pt.responses = st.responses.value();
  pt.learned = st.learned.value();
  pt.live_calls = live_calls_.value();
  pt.cache_hits = cache_hits_.value();
  pt.p99_ms = static_cast<double>(window_ns_.snapshot().quantile(0.99)) / 1e6;
  window_ns_.reset();
  if (pt.ts % 5 == 0) {
    pt.auc = engine_.model().health().auc;  // sorting the window costs a few ms: every five seconds is plenty
  } else {
    std::lock_guard<std::mutex> lock(series_mu_);
    if (!series_.empty()) pt.auc = series_.back().auc;
  }
  std::lock_guard<std::mutex> lock(series_mu_);
  series_.push_back(pt);
  if (series_.size() > 301) series_.erase(series_.begin());
}

void Service::load_web_dir(const std::string& dir) {
  DIR* d = ::opendir(dir.c_str());
  if (!d) return;
  while (dirent* e = ::readdir(d)) {
    std::string name = e->d_name;
    bool safe = !name.empty() && name[0] != '.';
    for (char c : name) safe = safe && (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_');
    if (!safe) continue;
    std::ifstream f(dir + "/" + name, std::ios::binary);
    if (!f) continue;
    std::stringstream ss;
    ss << f.rdbuf();
    std::string type = "application/octet-stream";
    auto ends = [&name](std::string_view ext) {
      return name.size() >= ext.size() && name.compare(name.size() - ext.size(), ext.size(), ext) == 0;
    };
    if (ends(".html")) type = "text/html; charset=utf-8";
    else if (ends(".js")) type = "text/javascript; charset=utf-8";
    else if (ends(".css")) type = "text/css; charset=utf-8";
    else if (ends(".json")) type = "application/json";
    else if (ends(".svg")) type = "image/svg+xml";
    else if (ends(".png")) type = "image/png";
    else if (ends(".webp")) type = "image/webp";
    else if (ends(".woff2")) type = "font/woff2";
    else if (ends(".mp4")) type = "video/mp4";
    else continue;  // nothing else belongs in the demo directory
    web_[name] = {type, ss.str()};
  }
  ::closedir(d);
}

bool Service::serve_static(std::string_view path, std::string_view range, http::Response& resp) const {
  std::string_view name = path == "/" ? std::string_view("index.html") : path.substr(1);
  if (name.substr(0, 4) == "web/") name.remove_prefix(4);
  auto it = web_.find(name);
  if (it == web_.end()) return false;
  resp.content_type = it->second.first;
  const std::string& data = it->second.second;
  resp.headers.emplace_back("Accept-Ranges", "bytes");
  // One byte range ("bytes=a-b", "bytes=a-" or "bytes=-n"): video players,
  // Safari in particular, will not play a file without it.
  if (range.substr(0, 6) == "bytes=" && range.find(',') == std::string_view::npos && !data.empty()) {
    const std::string spec(range.substr(6));
    const size_t dash = spec.find('-');
    const size_t size = data.size();
    size_t first = 0, last = size - 1;
    bool ok = dash != std::string::npos;
    if (ok && dash == 0) {
      const size_t n = std::strtoull(spec.c_str() + 1, nullptr, 10);
      ok = n > 0;
      first = n >= size ? 0 : size - n;
    } else if (ok) {
      first = std::strtoull(spec.substr(0, dash).c_str(), nullptr, 10);
      if (dash + 1 < spec.size()) last = std::min<size_t>(size - 1, std::strtoull(spec.c_str() + dash + 1, nullptr, 10));
      ok = first <= last && first < size;
    }
    if (!ok) {
      resp.status = 416;
      resp.headers.emplace_back("Content-Range", "bytes */" + std::to_string(size));
      return true;
    }
    resp.status = 206;
    resp.headers.emplace_back("Content-Range",
                              "bytes " + std::to_string(first) + "-" + std::to_string(last) + "/" + std::to_string(size));
    resp.body = data.substr(first, last - first + 1);
  } else {
    resp.body = data;
  }
  // Build output carries a content hash in its name, so it can be cached for good.
  // The page itself must be revalidated so a new deploy shows up right away.
  if (name.substr(0, 8) == "console-") {
    resp.headers.emplace_back("Cache-Control", "public, max-age=31536000, immutable");
  } else if (name == "index.html") {
    resp.headers.emplace_back("Cache-Control", "no-cache");
  } else {
    resp.headers.emplace_back("Cache-Control", "public, max-age=300");
  }
  return true;
}

void Service::handle(const http::Request& req, http::Response& resp) {
  const std::string_view p = req.path;
  if (p == "/v1/pod") return handle_pod(req, resp);
  if (p == "/v1/leap/concurrent-streams") return handle_leap(req, resp);
  if (p == "/v1/internal/exposures") return handle_exposures(req, resp);
  if (p == "/v1/breaks") return handle_break(req, resp);
  if (p == "/v1/state") return handle_state(resp);
  if (p == "/v1/admin/config") return handle_admin_config(req, resp);
  if (p == "/v1/explain") return handle_explain(req, resp);
  if (p == "/v1/model") return handle_model(resp);
  if (p == "/v1/pacing") return handle_pacing(resp);
  if (p == "/v1/campaigns") return handle_campaigns(resp);
  if (p == "/v1/timeseries") return handle_timeseries(resp);
  if (p == "/metrics") return handle_metrics(resp);
  if (p == "/healthz") {
    resp.body = "{\"ok\":true,\"catalog\":";
    json::append_quoted(resp.body, catalog_->version);
    resp.body += ",\"campaigns\":" + std::to_string(catalog_->campaigns.size()) + "}";
    return;
  }
  if (p == "/v1/catalog") {
    const Catalog& cat = *catalog_;
    std::string& b = resp.body;
    b = "{\"version\":";
    json::append_quoted(b, cat.version);
    b += ",\"advertisers\":" + std::to_string(cat.advertisers.size()) +
         ",\"campaigns\":" + std::to_string(cat.campaigns.size()) +
         ",\"creatives\":" + std::to_string(cat.creatives.size()) + ",\"categories\":[";
    for (size_t i = 0; i < cat.categories.size(); ++i) {
      if (i) b += ",";
      json::append_quoted(b, cat.categories[i]);
    }
    b += "],\"segments\":[";
    for (size_t i = 0; i < cat.segment_names.size(); ++i) {
      if (i) b += ",";
      json::append_quoted(b, cat.segment_names[i]);
    }
    b += "]}";
    return;
  }
  if ((req.method == "GET" || req.method == "HEAD") && serve_static(p, req.header("range"), resp)) return;
  error_body(resp, 404, "not found");
}

void Service::handle_pod(const http::Request& req, http::Response& resp) {
  if (req.method != "POST") return error_body(resp, 405, "use POST");
  const uint64_t t0 = http::Loop::now_ns();
  json::Value root;
  std::string err;
  if (!json::parse(req.body, root, &err)) {
    bad_requests_.add();
    return error_body(resp, 400, err);
  }
  auto pr = std::make_shared<PodRequest>();
  if (!parse_pod_request(root, *catalog_, *pr, &err)) {
    bad_requests_.add();
    return error_body(resp, 422, err);
  }
  remember(pr);
  const bool want_json = req.query_param("format") == "json" ||
                         req.header("accept").find("application/json") != std::string_view::npos;
  const uint32_t now = unix_now();
  auto d = std::make_shared<Decision>(engine_.decide_direct(*pr, now));
  if (!opts_.peers.empty() && pr->household && (!d->slots.empty() || !d->ghosts.empty())) {
    std::lock_guard<std::mutex> lock(outbox_mu_);
    for (const PodSlot& sl : d->slots) {
      if (sl.source == SlotSource::Direct) outbox_.push_back(ExposureRec{pr->household, sl.campaign, sl.creative, now});
    }
    for (const Ghost& g : d->ghosts) outbox_.push_back(ExposureRec{pr->household, g.campaign, g.creative, now});
  }

  const int gap = pr->pod_dur_s - d->paid_s;
  const int slots_left = pr->max_slots - static_cast<int>(d->slots.size());
  const std::vector<int> durs = bid_durations(*pr);
  const bool needed = slots_left > 0 && gap >= *std::min_element(durs.begin(), durs.end());
  const Cohort cohort = cohort_of(*pr);
  mix_.observe(cohort, needed);

  const bool with_vast = want_json && req.query_param("vast") == "1";
  auto render = [this, want_json, with_vast](const PodRequest& r, const Decision& dec, http::Response& out) {
    if (want_json) {
      out.content_type = "application/json";
      render_json(*catalog_, r, dec, out.body);
      if (with_vast) {
        // Same decision as XML, for tools that show both side by side.
        std::string xml;
        render_vast(*catalog_, r, dec, opts_.render, xml);
        out.body.pop_back();  // closing brace
        out.body += ",\"vast\":";
        json::append_quoted(out.body, xml);
        out.body += "}";
      }
    } else {
      out.content_type = "application/xml";
      render_vast(*catalog_, r, dec, opts_.render, out.body);
    }
  };

  if (needed && opts_.demand_port > 0) {
    needed_programmatic_.add();
    std::vector<Bid> bundle;
    bool hit = prefetch_on_.load(std::memory_order_relaxed) && cache_.take(cohort.key(), now, bundle);
    if (!hit && prefetch_on_.load(std::memory_order_relaxed) && cache_.take(kPoolCohort, now, bundle)) {
      hit = true;
      pool_hits_.add();
    }
    if (hit) {
      cache_hits_.add();
      engine_.fill_programmatic(*d, *pr, bundle);
    } else {
      if (!tl_live) {
        tl_live = std::make_unique<http::Upstream>(
            *http::Loop::current(), http::UpstreamOptions{opts_.demand_host, static_cast<uint16_t>(opts_.demand_port),
                                                         opts_.demand_conns});
      }
      const size_t max_queue = static_cast<size_t>(max_queue_.load(std::memory_order_relaxed));
      if (tl_live->queued() >= max_queue) {
        // A full pool is already waiting: this call would spend its budget in
        // the queue and still miss. Answer now with what we have.
        live_shed_.add();
        engine_.finish(*d, *pr);
        simulate(*pr, *d, now);
        render(*pr, *d, resp);
        const uint64_t spent = http::Loop::now_ns() - t0;
        handler_ns_.record(spent);
        pod_total_ns_.record(spent);
  window_ns_.record(spent);
        return;
      }
      // Live call. The worker moves on; the reply is sent from the callback.
      live_calls_.add();
      std::vector<std::string_view> exclude;
      for (uint16_t c : d->used_categories) {
        if (c < catalog_->categories.size()) exclude.push_back(catalog_->categories[c]);
      }
      std::string body = bid_request_body(*catalog_, cohort, slots_left, durs, exclude, 1);
      http::Responder responder = http::defer();
      handler_ns_.record(http::Loop::now_ns() - t0);
      const uint64_t budget_ns = static_cast<uint64_t>(timeout_ms_.load(std::memory_order_relaxed)) * 1'000'000ull;
      tl_live->post("/bid", std::move(body), budget_ns,
                    [this, pr, d, responder, render, t0](http::UpstreamResult r) {
                      live_call_ns_.record(r.latency_ns);
                      std::vector<Bid> bids;
                      if (r.timed_out) {
                        live_timeouts_.add();
                      } else if (r.failed || r.status != 200 || !parse_bids(r.body, bids)) {
                        live_failures_.add();
                      } else {
                        live_ok_.add();
                        engine_.fill_programmatic(*d, *pr, bids);
                      }
                      engine_.finish(*d, *pr);
                      simulate(*pr, *d, unix_now());
                      http::Response out;
                      render(*pr, *d, out);
                      {
                        const uint64_t total = http::Loop::now_ns() - t0;
                        pod_total_ns_.record(total);
                        window_ns_.record(total);
                      }
                      responder.send(std::move(out));
                    });
      return;
    }
  }

  engine_.finish(*d, *pr);
  simulate(*pr, *d, now);
  render(*pr, *d, resp);
  const uint64_t spent = http::Loop::now_ns() - t0;
  handler_ns_.record(spent);
  pod_total_ns_.record(spent);
  window_ns_.record(spent);
}

void Service::remember(const std::shared_ptr<PodRequest>& req) {
  // Keep every 4th request; plenty for a forecast and cheap on the hot path.
  if ((recent_seen_.fetch_add(1, std::memory_order_relaxed) & 3) != 0) return;
  std::lock_guard<std::mutex> lock(recent_mu_);
  if (recent_.size() < kRecent) {
    recent_.push_back(req);
  } else {
    recent_[recent_next_] = req;
    recent_next_ = (recent_next_ + 1) % kRecent;
  }
}

void Service::handle_leap(const http::Request& req, http::Response& resp) {
  if (req.method != "POST") return error_body(resp, 405, "use POST");
  json::Value v;
  std::string err;
  if (!json::parse(req.body, v, &err)) return error_body(resp, 400, err);
  // Accept one report or {"reports":[...]}.
  std::vector<const json::Value*> reports;
  if (v["reports"].is_array()) {
    for (const auto& r : v["reports"].items()) reports.push_back(&r);
  } else {
    reports.push_back(&v);
  }
  int stored = 0;
  std::lock_guard<std::mutex> lock(events_mu_);
  for (const json::Value* r : reports) {
    std::string id(((*r)["event_id"]).as_string());
    if (id.empty()) continue;
    LiveEvent& e = events_[id];
    e.sstreams = (*r)["sstreams"].as_int(0);
    e.cstreams = (*r)["cstreams"].as_int(0);
    e.updated = unix_now();
    ++stored;
  }
  resp.body = "{\"stored\":" + std::to_string(stored) + "}";
}

void Service::handle_break(const http::Request& req, http::Response& resp) {
  if (req.method != "POST") return error_body(resp, 405, "use POST");
  if (opts_.demand_port <= 0 || !prefetch_on_.load()) return error_body(resp, 409, "prefetch is off");
  json::Value v;
  std::string err;
  if (!json::parse(req.body, v, &err)) return error_body(resp, 400, err);
  std::string event(v["event_id"].as_string());
  double lead = v["starts_in_s"].as_number(0);
  int duration = static_cast<int>(v["duration_s"].as_int(120));
  if (event.empty() || lead <= 0) return error_body(resp, 422, "event_id and starts_in_s are required");

  int64_t streams = 0;
  {
    std::lock_guard<std::mutex> lock(events_mu_);
    auto it = events_.find(event);
    if (it != events_.end()) streams = it->second.sstreams + it->second.cstreams;
  }
  if (streams <= 0) return error_body(resp, 409, "no concurrent-streams report for this event yet");

  const uint32_t now = unix_now();
  const uint32_t break_at = now + static_cast<uint32_t>(lead);
  const uint32_t not_before = break_at > 0 ? break_at - 1 : 0;
  const uint32_t expires = break_at + static_cast<uint32_t>(duration) + 30;
  BuyPlan plan = plan_buy(break_at, streams);

  // With a re-plan coming, buy most of it now and the rest with fresher data.
  const int rs = replan_s_.load();
  const bool will_replan = rs > 0 && lead > rs + 2;
  const double early = will_replan ? opts_.prefetch_first_share : 1.0;
  std::vector<PrefetchJob> jobs;
  int64_t planned = 0;
  auto add_jobs = [&](const Cohort& c, int bundles) {
    for (int left = bundles; left > 0; left -= opts_.prefetch_pods_per_call) {
      jobs.push_back(PrefetchJob{c, std::min(left, opts_.prefetch_pods_per_call), not_before, expires});
    }
    planned += bundles;
  };
  for (const auto& [c, n] : plan.per_cohort) add_jobs(c, static_cast<int>(std::floor(n * early)));
  const int pool_bundles = static_cast<int>(std::floor(plan.pool * early));
  add_jobs(Cohort{0, -1}, pool_bundles);
  const size_t n_cohorts = plan.per_cohort.size();
  // The first buy has to land before the re-plan looks at what is held.
  const double window = std::max(0.5, lead - std::max<double>(opts_.prefetch_margin_s, will_replan ? rs + 1 : 0));
  const double need_rate = plan.need_rate;

  const bool dry_run = v["dry_run"].as_bool(false);
  const size_t calls = jobs.size();
  if (!dry_run) {
    dispatch(std::move(jobs), window);
    if (will_replan && server_) {
      const uint64_t at_ns = static_cast<uint64_t>((lead - rs) * 1e9);
      server_->loop(0).post([this, event, break_at, not_before, expires, at_ns] {
        http::Loop::current()->add_timer(at_ns, [this, event, break_at, not_before, expires] {
          replan(event, break_at, not_before, expires);
        });
      });
    }
  }
  resp.body = "{\"event_id\":";
  json::append_quoted(resp.body, event);
  resp.body += ",\"streams\":" + std::to_string(streams) + ",\"need_rate\":";
  json::append_number(resp.body, std::round(need_rate * 1000) / 1000);
  resp.body += ",\"dry_run\":";
  resp.body += dry_run ? "true" : "false";
  resp.body += ",\"calls\":" + std::to_string(calls) + ",\"safety\":";
  json::append_number(resp.body, safety_.load());
  resp.body += ",\"sampled\":" + std::to_string(plan.sampled) + ",\"bundles_planned\":" + std::to_string(planned) +
               ",\"cohorts\":" + std::to_string(n_cohorts) + ",\"pool_bundles\":" + std::to_string(pool_bundles) +
               ",\"replan_in_s\":" + std::to_string(will_replan ? static_cast<int>(lead) - rs : 0) +
               ",\"window_s\":";
  json::append_number(resp.body, window);
  resp.body += "}";
}

Service::BuyPlan Service::plan_buy(uint32_t break_at, int64_t streams) {
  // Forecast by replaying recent requests through direct-sold decisioning as
  // of the break's start: the share that comes up short, and their cohorts,
  // scale up to the expected audience.
  BuyPlan plan;
  std::vector<std::shared_ptr<const PodRequest>> sample;
  {
    std::lock_guard<std::mutex> lock(recent_mu_);
    sample = recent_;
  }
  if (sample.size() > 2000) sample.resize(2000);
  plan.sampled = sample.size();
  std::map<uint64_t, std::pair<Cohort, int>> short_by_cohort;
  int short_pods = 0;
  for (const auto& r : sample) {
    Decision dry = engine_.decide_direct(*r, break_at, false);
    const std::vector<int> durs = bid_durations(*r);
    const int gap = r->pod_dur_s - dry.paid_s;
    if (static_cast<int>(dry.slots.size()) < r->max_slots && gap >= *std::min_element(durs.begin(), durs.end())) {
      ++short_pods;
      Cohort c = cohort_of(*r);
      auto& e = short_by_cohort[c.key()];
      e.first = c;
      ++e.second;
    }
  }
  plan.need_rate = sample.empty() ? mix_.need_rate() : static_cast<double>(short_pods) / static_cast<double>(sample.size());
  const double base = static_cast<double>(streams) * plan.need_rate;
  const double safety = safety_.load();
  if (short_pods == 0) return plan;
  if (!pool_on_.load()) {
    for (const auto& [key, e] : short_by_cohort) {
      plan.per_cohort.emplace_back(e.first, static_cast<int>(std::ceil(base * safety * e.second / short_pods)));
    }
    return plan;
  }
  int per_total = 0;
  for (const auto& [key, e] : short_by_cohort) {
    if (static_cast<double>(e.second) < opts_.prefetch_pool_min_share * static_cast<double>(sample.size())) continue;
    const int n = static_cast<int>(std::floor(base * e.second / short_pods));
    if (n <= 0) continue;
    plan.per_cohort.emplace_back(e.first, n);
    per_total += n;
  }
  plan.pool = std::max(0, static_cast<int>(std::ceil(base * safety)) - per_total);
  return plan;
}

void Service::dispatch(std::vector<PrefetchJob> jobs, double window_s) {
  // Spread the calls evenly across the window on worker 0.
  if (!server_ || jobs.empty()) return;
  const uint64_t step_ns = static_cast<uint64_t>(window_s * 1e9 / static_cast<double>(jobs.size()));
  server_->loop(0).post([this, jobs = std::move(jobs), step_ns]() mutable {
    http::Loop* loop = http::Loop::current();
    for (size_t i = 0; i < jobs.size(); ++i) {
      loop->add_timer(step_ns * i, [this, job = jobs[i]] {
        pending_[{job.cohort.key(), job.not_before}] += job.pods;
        prefetch_queue_.push_back(job);
        pump_prefetch();
      });
    }
  });
}

void Service::replan(const std::string& event, uint32_t break_at, uint32_t not_before, uint32_t expires) {
  // A few seconds out: the latest audience report and a fresh replay, which
  // now sees the caps viewers used up since the first plan. Top up whatever
  // is short; nothing is sold back.
  int64_t streams = 0;
  {
    std::lock_guard<std::mutex> lock(events_mu_);
    auto it = events_.find(event);
    if (it != events_.end()) streams = it->second.sstreams + it->second.cstreams;
  }
  if (streams <= 0 || unix_now() + 1 >= break_at) return;
  replans_.add();
  BuyPlan plan = plan_buy(break_at, streams);
  std::vector<PrefetchJob> jobs;
  int want_total = plan.pool, covered = 0, added = 0;
  auto add = [&](const Cohort& c, int bundles) {
    for (int left = bundles; left > 0; left -= opts_.prefetch_pods_per_call) {
      jobs.push_back(PrefetchJob{c, std::min(left, opts_.prefetch_pods_per_call), not_before, expires});
    }
    added += std::max(0, bundles);
  };
  auto pending = [&](uint64_t key) {
    auto it = pending_.find({key, not_before});
    return it == pending_.end() ? 0 : it->second;
  };
  for (const auto& [c, n] : plan.per_cohort) {
    const int held = cache_.held(c.key(), not_before) + pending(c.key());
    want_total += n;
    covered += std::max(held, n);
    if (n > held) add(c, n - held);
  }
  if (pool_on_.load()) {
    add(Cohort{0, -1}, want_total - covered - cache_.held(kPoolCohort, not_before) - pending(kPoolCohort));
  }
  replan_bundles_.add(static_cast<uint64_t>(added));
  // Land the top-up a second before the break.
  const double window = std::max(0.3, static_cast<double>(break_at) - static_cast<double>(unix_now()) - 1.5);
  dispatch(std::move(jobs), window);
}

void Service::pump_prefetch() {
  while (prefetch_inflight_ < opts_.prefetch_max_inflight && !prefetch_queue_.empty()) {
    PrefetchJob job = prefetch_queue_.back();
    prefetch_queue_.pop_back();
    prefetch_call(job.cohort, job.pods, job.not_before, job.expires);
  }
}

void Service::prefetch_call(Cohort cohort, int pods, uint32_t not_before, uint32_t expires) {
  if (!tl_prefetch) {
    tl_prefetch = std::make_unique<http::Upstream>(
        *http::Loop::current(), http::UpstreamOptions{opts_.demand_host, static_cast<uint16_t>(opts_.demand_port),
                                                     opts_.prefetch_max_inflight});
  }
  ++prefetch_inflight_;
  prefetch_calls_.add();
  const int slots = opts_.prefetch_slots;
  std::string body = bid_request_body(*catalog_, cohort, slots, {15, 30}, {}, pods);
  // Prefetch can wait longer than a viewer: it has the whole lead window.
  tl_prefetch->post("/bid", std::move(body), 2'000'000'000ull, [this, cohort, slots, pods, not_before, expires](http::UpstreamResult r) {
    --prefetch_inflight_;
    auto pit = pending_.find({cohort.key(), not_before});
    if (pit != pending_.end() && (pit->second -= pods) <= 0) pending_.erase(pit);
    std::vector<Bid> bids;
    if (r.status == 200 && parse_bids(r.body, bids)) {
      std::vector<std::vector<Bid>> bundles;
      for (size_t i = 0; i < bids.size(); i += static_cast<size_t>(slots)) {
        size_t end = std::min(bids.size(), i + static_cast<size_t>(slots));
        bundles.emplace_back(std::make_move_iterator(bids.begin() + static_cast<long>(i)),
                             std::make_move_iterator(bids.begin() + static_cast<long>(end)));
      }
      prefetch_bundles_.add(bundles.size());
      cache_.put(cohort.key(), std::move(bundles), not_before, expires);
    } else {
      prefetch_failures_.add();
    }
    pump_prefetch();
  });
}

void Service::write_config(std::string& b) const {
  b += "{\"version\":" + std::to_string(config_version_.load()) + ",\"prefetch\":";
  b += prefetch_on_.load() ? "true" : "false";
  b += ",\"prefetch_safety\":";
  json::append_number(b, safety_.load());
  b += ",\"demand_timeout_ms\":" + std::to_string(timeout_ms_.load()) +
       ",\"demand_max_queue\":" + std::to_string(max_queue_.load()) + ",\"auction\":";
  b += engine_.vcg() ? "\"vcg\"" : "\"first_price\"";
  b += ",\"bid_shading\":";
  b += engine_.learn_shading() ? "true" : "false";
  b += ",\"holdout\":";
  json::append_number(b, engine_.holdout());
  b += ",\"prefetch_pool\":";
  b += pool_on_.load() ? "true" : "false";
  b += ",\"prefetch_replan_s\":" + std::to_string(replan_s_.load());
  b += "}";
}

void Service::handle_admin_config(const http::Request& req, http::Response& resp) {
  if (req.method == "GET") {
    write_config(resp.body);
    return;
  }
  if (req.method != "POST") return error_body(resp, 405, "use GET or POST");
  json::Value v;
  std::string err;
  if (!json::parse(req.body, v, &err)) return error_body(resp, 400, err);
  // Validate everything before changing anything.
  const auto& sf = v["prefetch_safety"];
  const auto& to = v["demand_timeout_ms"];
  const auto& mq = v["demand_max_queue"];
  const auto& pf = v["prefetch"];
  if (!sf.is_null() && (!sf.is_number() || sf.as_number() < 0.5 || sf.as_number() > 3.0)) {
    return error_body(resp, 422, "prefetch_safety must be between 0.5 and 3.0");
  }
  if (!to.is_null() && (!to.is_number() || to.as_int() < 10 || to.as_int() > 2000)) {
    return error_body(resp, 422, "demand_timeout_ms must be between 10 and 2000");
  }
  if (!mq.is_null() && (!mq.is_number() || mq.as_int() < 0 || mq.as_int() > 100000)) {
    return error_body(resp, 422, "demand_max_queue must be between 0 and 100000");
  }
  if (!pf.is_null() && !pf.is_bool()) return error_body(resp, 422, "prefetch must be true or false");
  const auto& au = v["auction"];
  const auto& bs = v["bid_shading"];
  if (!au.is_null() && au.as_string() != "vcg" && au.as_string() != "first_price") {
    return error_body(resp, 422, "auction must be vcg or first_price");
  }
  if (!bs.is_null() && !bs.is_bool()) return error_body(resp, 422, "bid_shading must be true or false");
  const auto& ho = v["holdout"];
  if (!ho.is_null() && (!ho.is_number() || ho.as_number() < 0 || ho.as_number() > 0.5)) {
    return error_body(resp, 422, "holdout must be between 0 and 0.5");
  }
  const auto& pp = v["prefetch_pool"];
  const auto& rp = v["prefetch_replan_s"];
  if (!pp.is_null() && !pp.is_bool()) return error_body(resp, 422, "prefetch_pool must be true or false");
  if (!rp.is_null() && (!rp.is_number() || rp.as_int() < 0 || rp.as_int() > 30)) {
    return error_body(resp, 422, "prefetch_replan_s must be between 0 and 30");
  }
  if (!ho.is_null()) engine_.set_holdout(ho.as_number());
  if (!pp.is_null()) pool_on_.store(pp.as_bool());
  if (!rp.is_null()) replan_s_.store(static_cast<int>(rp.as_int()));
  if (!au.is_null()) engine_.set_vcg(au.as_string() == "vcg");
  if (!bs.is_null()) engine_.set_learn_shading(bs.as_bool());
  if (!sf.is_null()) safety_.store(sf.as_number());
  if (!to.is_null()) timeout_ms_.store(static_cast<int>(to.as_int()));
  if (!mq.is_null()) max_queue_.store(static_cast<int>(mq.as_int()));
  if (!pf.is_null()) prefetch_on_.store(pf.as_bool());
  config_version_.fetch_add(1);
  write_config(resp.body);
}

void Service::handle_state(http::Response& resp) {
  const auto& st = engine_.stats();
  auto total = pod_total_ns_.snapshot();
  std::string& b = resp.body;
  auto num = [&b](const char* k, double v, bool comma = true) {
    if (comma) b += ",";
    b += "\"";
    b += k;
    b += "\":";
    json::append_number(b, v);
  };
  b = "{\"ts\":" + std::to_string(unix_now());
  num("pods", static_cast<double>(st.requests.value()));
  num("pod_seconds", static_cast<double>(st.pod_seconds.value()));
  num("paid_seconds", static_cast<double>(st.paid_seconds.value()));
  num("programmatic_seconds", static_cast<double>(st.prog_seconds.value()));
  num("house_seconds", static_cast<double>(st.house_seconds.value()));
  num("slate_seconds", static_cast<double>(st.slate_seconds.value()));
  num("revenue_usd", static_cast<double>(st.revenue_micros.value()) / 1e6);
  num("needed_programmatic", static_cast<double>(needed_programmatic_.value()));
  num("cache_hits", static_cast<double>(cache_hits_.value()));
  num("replicated_out", static_cast<double>(replicated_out_.value()));
  num("replicated_in", static_cast<double>(replicated_in_.value()));
  num("replication_failures", static_cast<double>(replication_failures_.value()));
  {
    auto lag = replication_lag_ns_.snapshot();
    num("replication_lag_p50_ms", lag.count ? static_cast<double>(lag.quantile(0.5)) / 1e6 : 0);
    num("replication_lag_p99_ms", lag.count ? static_cast<double>(lag.quantile(0.99)) / 1e6 : 0);
  }
  num("pool_hits", static_cast<double>(pool_hits_.value()));
  num("replans", static_cast<double>(replans_.value()));
  num("replan_bundles", static_cast<double>(replan_bundles_.value()));
  num("live_calls", static_cast<double>(live_calls_.value()));
  num("live_timeouts", static_cast<double>(live_timeouts_.value()));
  num("live_failures", static_cast<double>(live_failures_.value()));
  num("live_shed", static_cast<double>(live_shed_.value()));
  num("prefetch_calls", static_cast<double>(prefetch_calls_.value()));
  num("prefetch_bundles", static_cast<double>(prefetch_bundles_.value()));
  num("cache_bundles", static_cast<double>(cache_.bundles()));
  num("need_rate", mix_.need_rate());
  num("p50_ms", static_cast<double>(total.quantile(0.5)) / 1e6);
  num("p99_ms", static_cast<double>(total.quantile(0.99)) / 1e6);
  b += ",\"events\":{";
  {
    std::lock_guard<std::mutex> lock(events_mu_);
    bool first = true;
    for (const auto& [id, e] : events_) {
      if (!first) b += ",";
      first = false;
      json::append_quoted(b, id);
      b += ":{\"sstreams\":" + std::to_string(e.sstreams) + ",\"cstreams\":" + std::to_string(e.cstreams) + "}";
    }
  }
  b += "}}";
}

void Service::handle_metrics(http::Response& resp) {
  using namespace metrics;
  resp.content_type = "text/plain; version=0.0.4";
  std::string& b = resp.body;
  engine_.write_metrics(b);
  prom_counter(b, "bs_bad_requests_total", "Rejected pod requests", bad_requests_.value());
  prom_counter(b, "bs_needed_programmatic_total", "Pods with paid time left after direct-sold",
               needed_programmatic_.value());
  prom_counter(b, "bs_prefetch_hits_total", "Pods filled from prefetched bids", cache_hits_.value());
  prom_counter(b, "bs_prefetch_pool_hits_total", "Prefetch hits served from the untargeted pool", pool_hits_.value());
  prom_counter(b, "bs_prefetch_replans_total", "Break plans revisited shortly before the break", replans_.value());
  prom_counter(b, "bs_live_bid_calls_total", "Live calls to the demand partner", live_calls_.value());
  prom_counter(b, "bs_live_bid_ok_total", "Live bid calls answered in time", live_ok_.value());
  prom_counter(b, "bs_live_bid_timeouts_total", "Live bid calls past the deadline", live_timeouts_.value());
  prom_counter(b, "bs_live_bid_failures_total", "Live bid calls that failed", live_failures_.value());
  prom_counter(b, "bs_live_bid_shed_total", "Live bid calls skipped because the queue was already full",
               live_shed_.value());
  prom_counter(b, "bs_prefetch_calls_total", "Prefetch calls made", prefetch_calls_.value());
  prom_counter(b, "bs_prefetch_bundles_total", "Pod bundles prefetched", prefetch_bundles_.value());
  prom_counter(b, "bs_prefetch_failures_total", "Prefetch calls that failed", prefetch_failures_.value());
  prom_gauge(b, "bs_prefetch_cache_bundles", "Bundles waiting in the cache", static_cast<double>(cache_.bundles()));
  prom_latency_summary(b, "bs_pod_handler_seconds", "Handler CPU time, upstream waits excluded",
                       handler_ns_.snapshot());
  prom_latency_summary(b, "bs_pod_total_seconds", "Arrival to response, including bid calls",
                       pod_total_ns_.snapshot());
  prom_latency_summary(b, "bs_live_bid_seconds", "Live bid call latency", live_call_ns_.snapshot());
}

namespace {

void cpm_field(std::string& b, const char* key, int64_t micros) {
  b += ",\"";
  b += key;
  b += "\":";
  json::append_number(b, std::round(static_cast<double>(micros) / 10.0) / 100.0);  // micro-USD per imp -> CPM
}

int verdict_rank(Verdict v) {
  switch (v) {
    case Verdict::Won: return 0;
    case Verdict::NotChosen: return 1;
    case Verdict::Outranked: return 2;
    case Verdict::BelowFloor: return 3;
    default: return 4;
  }
}

}  // namespace

void Service::handle_explain(const http::Request& req, http::Response& resp) {
  if (req.method != "POST") return error_body(resp, 405, "use POST");
  json::Value root;
  std::string err;
  if (!json::parse(req.body, root, &err)) return error_body(resp, 400, err);
  PodRequest pr;
  if (!parse_pod_request(root, *catalog_, pr, &err)) return error_body(resp, 422, err);
  const uint32_t now = unix_now();
  const uint64_t t0 = http::Loop::now_ns();
  Explanation ex = engine_.explain(pr, now);  // dry run: nothing is recorded
  const uint64_t took = http::Loop::now_ns() - t0;
  const Catalog& cat = *catalog_;

  std::stable_sort(ex.rows.begin(), ex.rows.end(), [](const ExplainRow& a, const ExplainRow& b) {
    if (verdict_rank(a.verdict) != verdict_rank(b.verdict)) return verdict_rank(a.verdict) < verdict_rank(b.verdict);
    if (a.verdict == Verdict::Won) return a.slot < b.slot;
    return a.value_micros > b.value_micros;
  });
  std::map<std::string, int> funnel;
  for (const auto& r : ex.rows) funnel[verdict_name(r.verdict)]++;

  std::string& b = resp.body;
  b = "{\"pricing\":";
  b += engine_.vcg() ? "\"vcg\"" : "\"first_price\"";
  b += ",\"explain_us\":";
  json::append_number(b, static_cast<double>(took / 100) / 10.0);
  b += ",\"request\":{\"pod_s\":" + std::to_string(pr.pod_dur_s) + ",\"max_slots\":" + std::to_string(pr.max_slots) +
       ",\"metro\":" + std::to_string(pr.metro) + ",\"live\":" + (pr.live ? "true" : "false") + ",\"event\":";
  json::append_quoted(b, pr.event_id);
  b += ",\"floor_cpm_per_s\":";
  json::append_number(b, pr.min_cpm_per_sec);
  b += ",\"segments\":[";
  bool first = true;
  for (size_t i = 0; i < cat.segment_names.size(); ++i) {
    if (!pr.segments.test(static_cast<int>(i))) continue;
    if (!first) b += ",";
    first = false;
    json::append_quoted(b, cat.segment_names[i]);
  }
  b += "]},\"decision\":{\"paid_s\":" + std::to_string(ex.decision.paid_s);
  cpm_field(b, "revenue_cpm", ex.decision.revenue_micros);
  cpm_field(b, "welfare_cpm", ex.decision.welfare_micros);
  b += "},\"funnel\":{";
  first = true;
  for (const auto& [k, n] : funnel) {
    if (!first) b += ",";
    first = false;
    json::append_quoted(b, k);
    b += ":" + std::to_string(n);
  }
  b += "},\"rows\":[";
  for (size_t i = 0; i < ex.rows.size(); ++i) {
    const ExplainRow& r = ex.rows[i];
    const Campaign& c = cat.campaigns[r.campaign];
    if (i) b += ",";
    b += "{\"campaign\":";
    json::append_quoted(b, c.id);
    b += ",\"advertiser\":";
    json::append_quoted(b, cat.advertisers[c.advertiser].name);
    b += ",\"category\":";
    json::append_quoted(b, cat.categories[c.category]);
    b += ",\"bid_type\":";
    json::append_quoted(b, bid_type_name(c.bid_type));
    b += ",\"bid\":";
    json::append_number(b, c.bid);
    b += ",\"creative\":";
    json::append_quoted(b, cat.creatives[r.creative].id);
    b += ",\"duration\":" + std::to_string(cat.creatives[r.creative].duration_s) + ",\"verdict\":";
    json::append_quoted(b, verdict_name(r.verdict));
    cpm_field(b, "value_cpm", r.value_micros);
    cpm_field(b, "price_cpm", r.price_micros);
    b += ",\"response\":";
    json::append_number(b, std::round(r.response * 1e5) / 1e5);
    b += ",\"pace\":";
    json::append_number(b, std::round(r.pace * 1000) / 1000);
    if (r.beaten_by != UINT32_MAX) {
      b += ",\"beaten_by\":";
      json::append_quoted(b, cat.campaigns[r.beaten_by].id);
      b += ",\"beaten_by_advertiser\":";
      json::append_quoted(b, cat.advertisers[cat.campaigns[r.beaten_by].advertiser].name);
      cpm_field(b, "beat_value_cpm", r.beat_value_micros);
    }
    if (!c.segments.empty()) {
      b += ",\"targets\":[";
      bool f = true;
      for (size_t k = 0; k < cat.segment_names.size(); ++k) {
        if (!c.segments.test(static_cast<int>(k))) continue;
        if (!f) b += ",";
        f = false;
        json::append_quoted(b, cat.segment_names[k]);
      }
      b += "]";
    }
    if (!c.metros.empty()) {
      b += ",\"markets\":[";
      for (size_t k = 0; k < c.metros.size(); ++k) b += (k ? "," : "") + std::to_string(c.metros[k]);
      b += "]";
    }
    if (!c.event_id.empty()) {
      b += ",\"event\":";
      json::append_quoted(b, c.event_id);
    }
    if (r.slot) b += ",\"slot\":" + std::to_string(r.slot);
    b += "}";
  }
  b += "]}";
}

void Service::handle_model(http::Response& resp) {
  const auto h = engine_.model().health();
  std::string& b = resp.body;
  b = "{\"algorithm\":\"ftrl_proximal\",\"updates\":" + std::to_string(h.updates) + ",\"logloss\":";
  json::append_number(b, h.logloss);
  b += ",\"auc\":";
  json::append_number(b, h.auc);
  b += ",\"mean_pred\":";
  json::append_number(b, h.mean_pred);
  b += ",\"mean_label\":";
  json::append_number(b, h.mean_label);
  b += ",\"nonzero_weights\":" + std::to_string(h.nonzero) + ",\"window\":" + std::to_string(h.window) +
       ",\"simulated_outcomes\":";
  b += world_ ? "true" : "false";
  b += ",\"calibration\":[";
  for (size_t i = 0; i < h.calibration.size(); ++i) {
    if (i) b += ",";
    b += "{\"pred\":";
    json::append_number(b, h.calibration[i][0]);
    b += ",\"observed\":";
    json::append_number(b, h.calibration[i][1]);
    b += ",\"count\":";
    json::append_number(b, h.calibration[i][2]);
    b += "}";
  }
  b += "]}";
}

void Service::handle_pacing(http::Response& resp) {
  const uint32_t now = unix_now();
  const Catalog& cat = *catalog_;
  auto rows = engine_.pacing(now);
  std::string& b = resp.body;
  b = "{\"flight_s\":" + std::to_string(cat.policy.flight_s) + ",\"flight_started\":" +
      std::to_string(engine_.flight_start()) + ",\"flights_completed\":" + std::to_string(engine_.flights_completed()) +
      ",\"now\":" + std::to_string(now) + ",\"rows\":[";
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& r = rows[i];
    const Campaign& c = cat.campaigns[r.campaign];
    if (i) b += ",";
    b += "{\"campaign\":";
    json::append_quoted(b, c.id);
    b += ",\"advertiser\":";
    json::append_quoted(b, cat.advertisers[c.advertiser].name);
    b += ",\"bid_type\":";
    json::append_quoted(b, bid_type_name(c.bid_type));
    b += ",\"budget\":";
    json::append_number(b, static_cast<double>(r.budget_micros) / 1e6);
    b += ",\"spent\":";
    json::append_number(b, std::round(static_cast<double>(r.spent_micros) / 1e4) / 100.0);
    b += ",\"target\":";
    json::append_number(b, std::round(static_cast<double>(r.target_micros) / 1e4) / 100.0);
    b += ",\"pace\":";
    json::append_number(b, std::round(r.pace * 1000) / 1000);
    b += "}";
  }
  b += "]}";
}

void Service::handle_timeseries(http::Response& resp) {
  std::vector<Point> pts;
  {
    std::lock_guard<std::mutex> lock(series_mu_);
    pts = series_;
  }
  std::string& b = resp.body;
  b = "{\"points\":[";
  for (size_t i = 1; i < pts.size(); ++i) {
    const Point& a = pts[i - 1];
    const Point& c = pts[i];
    const double dt = std::max<double>(1, c.ts - a.ts);
    const double pods = static_cast<double>(c.pods - a.pods);
    const double pod_s = static_cast<double>(c.pod_s - a.pod_s);
    if (i > 1) b += ",";
    b += "{\"t\":" + std::to_string(c.ts) + ",\"qps\":";
    json::append_number(b, std::round(pods / dt * 10) / 10);
    b += ",\"fill\":";
    json::append_number(b, pod_s > 0 ? std::round(1000.0 * static_cast<double>(c.paid_s - a.paid_s) / pod_s) / 10.0 : 0.0);
    b += ",\"programmatic\":";
    json::append_number(b, pod_s > 0 ? std::round(1000.0 * static_cast<double>(c.prog_s - a.prog_s) / pod_s) / 10.0 : 0.0);
    b += ",\"rpm\":";  // revenue per thousand breaks, USD: micro-USD per break x 1000 / 1e6
    json::append_number(b, pods > 0 ? std::round(static_cast<double>(c.revenue - a.revenue) / pods / 10.0) / 100.0 : 0.0);
    b += ",\"responses_per_s\":";
    json::append_number(b, std::round(static_cast<double>(c.responses - a.responses) / dt * 10) / 10);
    b += ",\"live_calls_per_s\":";
    json::append_number(b, std::round(static_cast<double>(c.live_calls - a.live_calls) / dt * 10) / 10);
    b += ",\"prefetch_hits_per_s\":";
    json::append_number(b, std::round(static_cast<double>(c.cache_hits - a.cache_hits) / dt * 10) / 10);
    b += ",\"p99_ms\":";
    json::append_number(b, std::round(c.p99_ms * 100) / 100);
    b += ",\"auc\":";
    json::append_number(b, std::round(c.auc * 1000) / 1000);
    b += "}";
  }
  b += "]}";
}

void Service::handle_campaigns(http::Response& resp) {
  // Every campaign with its delivery this flight: what an advertiser would look at.
  const uint32_t now = unix_now();
  const Catalog& cat = *catalog_;
  const uint32_t start = engine_.flight_start();
  const double frac = start ? std::clamp(static_cast<double>(now - start) / cat.policy.flight_s, 0.0, 1.0) : 0.0;
  std::string& b = resp.body;
  b = "{\"auction\":";
  b += engine_.vcg() ? "\"vcg\"" : "\"first_price\"";
  b += ",\"bid_shading\":";
  b += engine_.learn_shading() ? "true" : "false";
  b += ",\"holdout\":";
  json::append_number(b, engine_.holdout());
  b += ",\"flight_s\":" + std::to_string(cat.policy.flight_s) + ",\"flight_frac\":";
  json::append_number(b, std::round(frac * 1000) / 1000);
  // Pooled lift: each campaign's exposed conversions minus what its own holdout
  // says would have happened anyway, over all exposed conversions.
  double pool_incr = 0, pool_conv = 0, pool_true_incr = 0, pool_true_total = 0;
  for (size_t i = 0; i < cat.campaigns.size(); ++i) {
    const LiftStats l = engine_.lift(static_cast<uint32_t>(i));
    pool_true_incr += l.true_incremental;
    pool_true_total += l.true_total;
    if (l.ghosts < 50 || l.exposed == 0) continue;
    const double pc = static_cast<double>(l.ghost_conv) / static_cast<double>(l.ghosts);
    pool_incr += static_cast<double>(l.exposed_conv) - pc * static_cast<double>(l.exposed);
    pool_conv += static_cast<double>(l.exposed_conv);
  }
  b += ",\"lift\":{\"incremental_conversions\":";
  json::append_number(b, std::round(pool_incr));
  b += ",\"attributed_conversions\":";
  json::append_number(b, pool_conv);
  b += ",\"share\":";
  if (pool_conv > 0) json::append_number(b, std::round(pool_incr / pool_conv * 1000) / 1000);
  else b += "null";
  b += ",\"true_share\":";
  if (world_ && pool_true_total > 0) json::append_number(b, std::round(pool_true_incr / pool_true_total * 1000) / 1000);
  else b += "null";
  b += "}";
  b += ",\"campaigns\":[";
  for (size_t i = 0; i < cat.campaigns.size(); ++i) {
    const Campaign& c = cat.campaigns[i];
    const CampaignStats st = engine_.campaign_stats(static_cast<uint32_t>(i));
    if (i) b += ",";
    b += "{\"id\":";
    json::append_quoted(b, c.id);
    b += ",\"advertiser\":";
    json::append_quoted(b, cat.advertisers[c.advertiser].name);
    b += ",\"category\":";
    json::append_quoted(b, cat.categories[c.category]);
    b += ",\"bid_type\":";
    json::append_quoted(b, bid_type_name(c.bid_type));
    b += ",\"bid\":";
    json::append_number(b, c.bid);
    b += ",\"budget\":";
    json::append_number(b, static_cast<double>(c.budget_micros) / 1e6);
    b += ",\"spent\":";
    json::append_number(b, std::round(static_cast<double>(st.spent_micros) / 1e4) / 100.0);
    b += ",\"impressions\":" + std::to_string(st.impressions) + ",\"responses\":" + std::to_string(st.responses) + ",\"pace\":";
    json::append_number(b, std::round(st.pace * 1000) / 1000);
    b += ",\"shade\":";
    json::append_number(b, std::round(engine_.shade(static_cast<uint32_t>(i)) * 100) / 100);
    b += ",\"surplus\":";
    json::append_number(b, std::round(static_cast<double>(engine_.surplus_micros(static_cast<uint32_t>(i))) / 1e4) / 100.0);
    b += ",\"cap\":" + std::to_string(c.cap_max) + ",\"cap_window_s\":" + std::to_string(c.cap_window_s);
    {
      // Lift = 1 - (holdout conversion rate / exposed conversion rate), with a
      // 95% interval from the delta method on the log of the ratio.
      const LiftStats l = engine_.lift(static_cast<uint32_t>(i));
      b += ",\"lift\":{\"exposed\":" + std::to_string(l.exposed) + ",\"exposed_conv\":" + std::to_string(l.exposed_conv) +
           ",\"ghosts\":" + std::to_string(l.ghosts) + ",\"ghost_conv\":" + std::to_string(l.ghost_conv);
      if (l.exposed_conv > 0 && l.ghost_conv > 0) {
        const double pt = static_cast<double>(l.exposed_conv) / static_cast<double>(l.exposed);
        const double pc = static_cast<double>(l.ghost_conv) / static_cast<double>(l.ghosts);
        const double r = pc / pt;
        const double se = std::sqrt((1 - pt) / static_cast<double>(l.exposed_conv) + (1 - pc) / static_cast<double>(l.ghost_conv));
        auto r3 = [](double x) { return std::round(x * 1000) / 1000; };
        b += ",\"share\":";
        json::append_number(b, r3(1 - r));
        b += ",\"lo\":";
        json::append_number(b, r3(1 - r * std::exp(1.96 * se)));
        b += ",\"hi\":";
        json::append_number(b, r3(1 - r * std::exp(-1.96 * se)));
      }
      if (world_ && l.true_total > 0) {
        b += ",\"true_share\":";
        json::append_number(b, std::round(l.true_incremental / l.true_total * 1000) / 1000);
      }
      b += "}";
    }
    b += ",\"targets\":[";
    bool f = true;
    for (size_t k = 0; k < cat.segment_names.size(); ++k) {
      if (!c.segments.test(static_cast<int>(k))) continue;
      if (!f) b += ",";
      f = false;
      json::append_quoted(b, cat.segment_names[k]);
    }
    b += "],\"markets\":[";
    for (size_t k = 0; k < c.metros.size(); ++k) b += (k ? "," : "") + std::to_string(c.metros[k]);
    b += "],\"event\":";
    json::append_quoted(b, c.event_id);
    b += "}";
  }
  b += "]}";
}

}  // namespace bs
