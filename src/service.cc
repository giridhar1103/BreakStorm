#include "service.h"

#include <dirent.h>

#include <cctype>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <sstream>

#include "http/client.h"
#include "json/json.h"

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
    else continue;  // nothing else belongs in the demo directory
    web_[name] = {type, ss.str()};
  }
  ::closedir(d);
}

bool Service::serve_static(std::string_view path, http::Response& resp) const {
  std::string_view name = path == "/" ? std::string_view("index.html") : path.substr(1);
  if (name.substr(0, 4) == "web/") name.remove_prefix(4);
  auto it = web_.find(name);
  if (it == web_.end()) return false;
  resp.content_type = it->second.first;
  resp.body = it->second.second;
  resp.headers.emplace_back("Cache-Control", "public, max-age=300");
  return true;
}

void Service::handle(const http::Request& req, http::Response& resp) {
  const std::string_view p = req.path;
  if (p == "/v1/pod") return handle_pod(req, resp);
  if (p == "/v1/leap/concurrent-streams") return handle_leap(req, resp);
  if (p == "/v1/breaks") return handle_break(req, resp);
  if (p == "/v1/state") return handle_state(resp);
  if (p == "/v1/admin/config") return handle_admin_config(req, resp);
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
  if (req.method == "GET" && serve_static(p, resp)) return;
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
    if (prefetch_on_.load(std::memory_order_relaxed) && cache_.take(cohort.key(), now, bundle)) {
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
        render(*pr, *d, resp);
        const uint64_t spent = http::Loop::now_ns() - t0;
        handler_ns_.record(spent);
        pod_total_ns_.record(spent);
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
                      http::Response out;
                      render(*pr, *d, out);
                      pod_total_ns_.record(http::Loop::now_ns() - t0);
                      responder.send(std::move(out));
                    });
      return;
    }
  }

  engine_.finish(*d, *pr);
  render(*pr, *d, resp);
  const uint64_t spent = http::Loop::now_ns() - t0;
  handler_ns_.record(spent);
  pod_total_ns_.record(spent);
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

  // Forecast by replaying recent requests through direct-sold decisioning
  // as of the break's start: the share that comes up short, and their
  // cohorts, scale up to the expected audience.
  const uint32_t now = unix_now();
  const uint32_t break_at = now + static_cast<uint32_t>(lead);
  std::vector<std::shared_ptr<const PodRequest>> sample;
  {
    std::lock_guard<std::mutex> lock(recent_mu_);
    sample = recent_;
  }
  if (sample.size() > 2000) sample.resize(2000);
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
  const double need_rate = sample.empty() ? mix_.need_rate() : static_cast<double>(short_pods) / static_cast<double>(sample.size());
  const double total = static_cast<double>(streams) * need_rate * safety_.load();
  const uint32_t not_before = break_at > 0 ? break_at - 1 : 0;
  const uint32_t expires = break_at + static_cast<uint32_t>(duration) + 30;
  std::vector<PrefetchJob> jobs;
  int64_t planned = 0;
  for (const auto& [key, e] : short_by_cohort) {
    const double share = static_cast<double>(e.second) / static_cast<double>(short_pods);
    int bundles = static_cast<int>(std::ceil(total * share));
    for (int left = bundles; left > 0; left -= opts_.prefetch_pods_per_call) {
      jobs.push_back(PrefetchJob{e.first, std::min(left, opts_.prefetch_pods_per_call), not_before, expires});
    }
    planned += bundles;
  }
  const size_t n_cohorts = short_by_cohort.size();
  const double window = std::max(0.5, lead - opts_.prefetch_margin_s);

  const bool dry_run = v["dry_run"].as_bool(false);
  const size_t calls = jobs.size();
  // Spread the calls evenly across the lead window on worker 0.
  if (!dry_run && server_ && !jobs.empty()) {
    const uint64_t step_ns = static_cast<uint64_t>(window * 1e9 / static_cast<double>(jobs.size()));
    server_->loop(0).post([this, jobs = std::move(jobs), step_ns]() mutable {
      http::Loop* loop = http::Loop::current();
      for (size_t i = 0; i < jobs.size(); ++i) {
        loop->add_timer(step_ns * i, [this, job = jobs[i]] {
          prefetch_queue_.push_back(job);
          pump_prefetch();
        });
      }
    });
  }

  resp.body = "{\"event_id\":";
  json::append_quoted(resp.body, event);
  resp.body += ",\"streams\":" + std::to_string(streams) + ",\"need_rate\":";
  json::append_number(resp.body, std::round(need_rate * 1000) / 1000);
  resp.body += ",\"dry_run\":";
  resp.body += dry_run ? "true" : "false";
  resp.body += ",\"calls\":" + std::to_string(calls) + ",\"safety\":";
  json::append_number(resp.body, safety_.load());
  resp.body += ",\"sampled\":" + std::to_string(sample.size()) + ",\"bundles_planned\":" + std::to_string(planned) +
               ",\"cohorts\":" + std::to_string(n_cohorts) +
               ",\"window_s\":";
  json::append_number(resp.body, window);
  resp.body += "}";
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
  tl_prefetch->post("/bid", std::move(body), 2'000'000'000ull, [this, cohort, slots, not_before, expires](http::UpstreamResult r) {
    --prefetch_inflight_;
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
       ",\"demand_max_queue\":" + std::to_string(max_queue_.load()) + "}";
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

}  // namespace bs
