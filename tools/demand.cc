// bsdemand: a mock programmatic demand partner (think SSP plus DSPs behind it).
//
// It behaves like a service with finite capacity: `workers` bids can be
// computed at once, each taking a lognormal service time. Requests beyond
// that wait in a FIFO queue, and past `max-queue` they are shed with 503.
// Push arrivals above workers / mean service time and the queue grows until
// callers start timing out, the same way real bidders fall over when every
// stream hits a live break in the same second.
//
// POST /bid  {"cohort":{"segments":[...],"metro":"501"},"slots":4,
//             "durations":[15,30],"exclude":["auto"],"pods":1}
// -> {"bids":[{"crid":..,"adomain":..,"category":..,"duration":..,"price":..,"url":..}, ...]}
//
// "pods" asks for bids covering several breaks at once (used by prefetch);
// service time grows sublinearly with it.
#include <algorithm>
#include <csignal>
#include <pthread.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <string>

#include "common/hash.h"
#include "http/server.h"
#include "json/json.h"
#include "metrics/metrics.h"

namespace {

using namespace bs;

struct Options {
  int port = 8050;
  int workers = 48;
  double median_ms = 35;
  double sigma = 0.45;
  int max_queue = 4000;
  double pod_cost = 0.08;  // extra service time per additional pod in a bulk request
};

const char* kCategories[] = {"auto", "qsr", "soft_drinks", "beer", "telecom", "wireless", "streaming", "insurance_auto",
                             "banking", "credit_cards", "pharma_rx", "retail_big_box", "travel_air", "sports_betting",
                             "consumer_tech", "personal_care", "household", "movies", "delivery_apps", "fitness"};
constexpr int kNumCategories = sizeof(kCategories) / sizeof(kCategories[0]);

struct Job {
  http::Responder responder;
  std::string request;  // copied: the request bytes are gone once the handler returns
  uint64_t enqueued_ns = 0;
};

struct State {
  Options opt;
  std::deque<Job> queue;
  int busy = 0;
  std::mt19937_64 rng{2024};
  metrics::Counter served, shed, bids;
  metrics::Histogram queue_wait_ns, service_ns;
};

std::string make_bids(const json::Value& req, std::mt19937_64& rng) {
  int slots = static_cast<int>(req["slots"].as_int(4));
  int pods = static_cast<int>(req["pods"].as_int(1));
  slots = std::clamp(slots, 1, 8);
  pods = std::clamp(pods, 1, 200);
  std::vector<int> durs;
  for (const auto& d : req["durations"].items()) durs.push_back(static_cast<int>(d.as_int()));
  if (durs.empty()) durs = {15, 30};
  std::vector<std::string_view> exclude;
  for (const auto& e : req["exclude"].items()) exclude.push_back(e.as_string());
  // Richer audiences clear higher.
  double uplift = 1.0 + 0.08 * static_cast<double>(req["cohort"]["segments"].size());
  std::lognormal_distribution<double> price(std::log(20.0 * uplift), 0.35);

  std::string out = "{\"bids\":[";
  bool first = true;
  int total = slots * pods;
  for (int i = 0; i < total; ++i) {
    // Several bids per pod from different categories so the caller can separate.
    const char* cat = nullptr;
    for (int tries = 0; tries < 8 && !cat; ++tries) {
      const char* c = kCategories[rng() % kNumCategories];
      bool bad = false;
      for (auto e : exclude) bad = bad || e == c;
      if (!bad) cat = c;
    }
    if (!cat) continue;
    int dur = durs[rng() % durs.size()];
    uint64_t brand = rng() % 400;
    std::string crid = "dsp-" + std::string(cat) + "-" + std::to_string(brand) + "-" + std::to_string(dur);
    if (!first) out += ",";
    first = false;
    out += "{\"crid\":";
    json::append_quoted(out, crid);
    out += ",\"adomain\":";
    json::append_quoted(out, "brand" + std::to_string(brand) + "." + cat + ".example");
    out += ",\"category\":";
    json::append_quoted(out, cat);
    out += ",\"duration\":" + std::to_string(dur) + ",\"price\":";
    json::append_number(out, std::round(price(rng) * 100) / 100);
    out += ",\"url\":";
    json::append_quoted(out, "https://cdn.demand.local/" + crid + ".mp4");
    out += "}";
  }
  out += "]}";
  return out;
}

void start_next(State& st);

void finish(State& st, Job job, uint64_t started_ns) {
  json::Value req;
  http::Response resp;
  if (!json::parse(job.request, req)) {
    resp.status = 400;
    resp.body = "{\"error\":\"bad json\"}";
  } else {
    resp.body = make_bids(req, st.rng);
    st.bids.add();
  }
  st.service_ns.record(http::Loop::now_ns() - started_ns);
  st.served.add();
  job.responder.send(std::move(resp));
  --st.busy;
  start_next(st);
}

void start_next(State& st) {
  while (st.busy < st.opt.workers && !st.queue.empty()) {
    Job job = std::move(st.queue.front());
    st.queue.pop_front();
    uint64_t now = http::Loop::now_ns();
    st.queue_wait_ns.record(now - job.enqueued_ns);
    ++st.busy;
    json::Value req;
    int pods = 1;
    if (json::parse(job.request, req)) pods = std::clamp(static_cast<int>(req["pods"].as_int(1)), 1, 200);
    std::lognormal_distribution<double> svc(std::log(st.opt.median_ms), st.opt.sigma);
    double ms = svc(st.rng) * (1.0 + st.opt.pod_cost * (pods - 1));
    http::Loop::current()->add_timer(static_cast<uint64_t>(ms * 1e6),
                                     [&st, j = std::move(job), now]() mutable { finish(st, std::move(j), now); });
  }
}

}  // namespace

int main(int argc, char** argv) {
  State st;
  for (int i = 1; i + 1 < argc; i += 2) {
    std::string a = argv[i];
    double v = std::atof(argv[i + 1]);
    if (a == "--port") st.opt.port = static_cast<int>(v);
    else if (a == "--workers") st.opt.workers = static_cast<int>(v);
    else if (a == "--median-ms") st.opt.median_ms = v;
    else if (a == "--sigma") st.opt.sigma = v;
    else if (a == "--max-queue") st.opt.max_queue = static_cast<int>(v);
    else if (a == "--pod-cost") st.opt.pod_cost = v;
    else {
      std::fprintf(stderr, "unknown flag %s\n", a.c_str());
      return 2;
    }
  }

  auto handler = [&st](const http::Request& req, http::Response& resp) {
    if (req.path == "/bid" && req.method == "POST") {
      if (static_cast<int>(st.queue.size()) >= st.opt.max_queue) {
        st.shed.add();
        resp.status = 503;
        resp.body = "{\"error\":\"overloaded\"}";
        return;
      }
      st.queue.push_back(Job{http::defer(), std::string(req.body), http::Loop::now_ns()});
      start_next(st);
      return;
    }
    if (req.path == "/metrics") {
      resp.content_type = "text/plain; version=0.0.4";
      metrics::prom_counter(resp.body, "demand_served_total", "Bid requests answered", st.served.value());
      metrics::prom_counter(resp.body, "demand_shed_total", "Bid requests rejected with 503", st.shed.value());
      metrics::prom_gauge(resp.body, "demand_queue_depth", "Requests waiting for a worker",
                          static_cast<double>(st.queue.size()));
      metrics::prom_gauge(resp.body, "demand_busy_workers", "Workers computing bids", st.busy);
      metrics::prom_latency_summary(resp.body, "demand_queue_wait_seconds", "Time spent queued",
                                    st.queue_wait_ns.snapshot());
      metrics::prom_latency_summary(resp.body, "demand_service_seconds", "Time computing bids",
                                    st.service_ns.snapshot());
      return;
    }
    resp.status = 404;
    resp.body = "{\"error\":\"not found\"}";
  };

  sigset_t sigs;
  sigemptyset(&sigs);
  sigaddset(&sigs, SIGINT);
  sigaddset(&sigs, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &sigs, nullptr);
  std::signal(SIGPIPE, SIG_IGN);

  http::ServerOptions o;
  o.port = static_cast<uint16_t>(st.opt.port);
  o.threads = 1;  // one queue, one loop: capacity is modelled, not parallelism
  http::Server server(o, handler);
  std::string err;
  if (!server.start(&err)) {
    std::fprintf(stderr, "bsdemand: %s\n", err.c_str());
    return 1;
  }
  double cap = st.opt.workers / (st.opt.median_ms * std::exp(st.opt.sigma * st.opt.sigma / 2) / 1000.0);
  std::fprintf(stderr, "bsdemand on :%d, %d workers, median %.0fms, capacity about %.0f req/s\n", server.port(),
               st.opt.workers, st.opt.median_ms, cap);
  int sig = 0;
  sigwait(&sigs, &sig);
  server.stop();
  server.wait();
  return 0;
}
