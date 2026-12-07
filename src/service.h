// HTTP routes and the request path around the engine.
//
//   POST /v1/pod                          OpenRTB pod request -> VAST (or JSON)
//   POST /v1/leap/concurrent-streams      live viewer counts per event (LEAP shaped)
//   POST /v1/breaks                       a break is coming: plan and run prefetch
//   GET  /v1/state                        JSON snapshot for dashboards
//   GET/POST /v1/admin/config             runtime knobs (localhost only in deployment)
//   GET  /metrics                         Prometheus text
//   GET  /healthz, GET /v1/catalog
//
// Pod path: direct-sold first. If paid time is left over, try bids that
// were prefetched for this viewer's cohort; on a miss, call the demand
// partner asynchronously with a deadline, then fill the rest with house
// spots and count whatever remains as slate.
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "catalog/catalog.h"
#include "decision/demand.h"
#include "decision/engine.h"
#include "decision/vast.h"
#include "http/server.h"
#include "metrics/metrics.h"
#include "sim/world.h"

namespace bs {

struct ServiceOptions {
  std::string demand_host = "127.0.0.1";
  int demand_port = 0;          // 0 disables programmatic demand
  int demand_conns = 64;        // per worker
  int demand_timeout_ms = 120;  // budget for a live bid call
  int demand_max_queue = -1;    // skip the live call when this many are already waiting (-1: one pool's worth)
  bool prefetch = true;
  int prefetch_pods_per_call = 20;
  int prefetch_slots = 6;        // bids per bundle, a few spare for separation
  int prefetch_max_inflight = 16;
  double prefetch_safety = 1.25;  // leftovers just expire; running dry mid-break is what hurts
  int prefetch_margin_s = 2;      // finish this long before the break
  // Pooling: buy the base forecast per cohort only for cohorts common enough
  // in the replay to trust their share; the rest, and the whole safety margin,
  // go into one untargeted pool any viewer can draw from.
  bool prefetch_pool = true;
  double prefetch_pool_min_share = 0.025;  // of replayed requests
  // Plan again this many seconds before the break and top up (0: off). With it
  // on, the first plan buys prefetch_first_share of what it wants.
  int prefetch_replan_s = 5;
  double prefetch_first_share = 0.85;
  RenderOptions render;
  std::string web_dir;  // static demo files, loaded once at startup; empty disables
  // Draw viewer responses from the simulated world after each pod and let the
  // model learn from them. For demos and experiments; production would get
  // these from impression and click beacons instead.
  bool simulate_outcomes = false;
  uint64_t world_seed = 7;
  // Where the model checkpoint lives. Loaded at start, saved every minute.
  std::string state_dir;
  // Cluster: other engines serving the same viewers. Each node sends the
  // exposures it records (and holdout ghosts) to every peer every
  // replicate_ms, so frequency caps hold whichever node a viewer lands on.
  std::string node = "a";
  std::vector<std::pair<std::string, int>> peers;
  std::string cluster_token;  // shared secret on the internal exposure route
  int replicate_ms = 10;
};

class Service {
 public:
  Service(std::shared_ptr<const Catalog> catalog, EngineOptions eopts, ServiceOptions sopts);

  // Must be called once the server is created and before it starts.
  void attach(http::Server* server) { server_ = server; }
  // Once the server runs: a one-second tick on worker 0 for pacing and the time series.
  void start_ticker();
  // Starts sending exposures to peers (no-op without peers).
  void start_replication();
  void handle(const http::Request& req, http::Response& resp);

  Engine& engine() { return engine_; }

 private:
  struct LiveEvent {
    int64_t sstreams = 0;
    int64_t cstreams = 0;
    uint32_t updated = 0;
  };

  void handle_pod(const http::Request& req, http::Response& resp);
  void handle_leap(const http::Request& req, http::Response& resp);
  void handle_break(const http::Request& req, http::Response& resp);
  void handle_state(http::Response& resp);
  void handle_metrics(http::Response& resp);
  void handle_admin_config(const http::Request& req, http::Response& resp);
  void write_config(std::string& out) const;
  bool serve_static(std::string_view path, std::string_view range, http::Response& resp) const;
  void handle_explain(const http::Request& req, http::Response& resp);
  void handle_model(http::Response& resp);
  void handle_pacing(http::Response& resp);
  void handle_campaigns(http::Response& resp);
  void handle_timeseries(http::Response& resp);
  void simulate(const PodRequest& req, const Decision& d, uint32_t now);
  void tick();
  void load_web_dir(const std::string& dir);

  void prefetch_call(Cohort cohort, int pods, uint32_t not_before, uint32_t expires);  // runs on worker 0
  void remember(const std::shared_ptr<PodRequest>& req);
  void pump_prefetch();                                            // runs on worker 0

  std::shared_ptr<const Catalog> catalog_;
  std::unique_ptr<World> world_;
  // Per-second snapshots of the counters for live charts (last five minutes).
  struct Point {
    uint32_t ts = 0;
    uint64_t pods = 0, pod_s = 0, paid_s = 0, prog_s = 0, revenue = 0, welfare = 0, responses = 0, learned = 0,
             live_calls = 0, cache_hits = 0;
    double p99_ms = 0;
    double auc = 0.5;
  };
  std::mutex series_mu_;
  std::vector<Point> series_;
  // Files read once at startup. Only names found then can ever be served,
  // so there is no path handling at request time to get wrong.
  std::map<std::string, std::pair<std::string, std::string>, std::less<>> web_;  // name -> (type, body)
  Engine engine_;
  ServiceOptions opts_;
  http::Server* server_ = nullptr;

  // Knobs that can change while serving. Workers read them per request.
  std::atomic<bool> prefetch_on_;
  std::atomic<double> safety_;
  std::atomic<int> timeout_ms_;
  std::atomic<int> max_queue_;
  std::atomic<uint64_t> config_version_{1};
  BidCache cache_;
  CohortMix mix_;

  std::mutex events_mu_;
  std::map<std::string, LiveEvent> events_;

  // Prefetch work queue, touched only on worker 0.
  struct PrefetchJob {
    Cohort cohort;
    int pods = 0;
    uint32_t not_before = 0;
    uint32_t expires = 0;
  };

  // Exposure replication between nodes.
  struct ExposureRec {
    uint64_t household = 0;
    uint32_t campaign = 0, creative = 0, ts = 0;
  };
  void flush_exposures();
  void handle_exposures(const http::Request& req, http::Response& resp);
  std::mutex outbox_mu_;
  std::vector<ExposureRec> outbox_;
  metrics::Counter replicated_out_;
  metrics::Counter replicated_in_;
  metrics::Counter replication_failures_;
  metrics::Histogram replication_lag_ns_;

  struct BuyPlan {
    std::vector<std::pair<Cohort, int>> per_cohort;
    int pool = 0;
    size_t sampled = 0;
    double need_rate = 0;
  };
  BuyPlan plan_buy(uint32_t break_at, int64_t streams);
  void replan(const std::string& event, uint32_t break_at, uint32_t not_before, uint32_t expires);
  void dispatch(std::vector<PrefetchJob> jobs, double window_s);
  std::atomic<bool> pool_on_;
  std::atomic<int> replan_s_;

  // A sample of recent pod requests. Break planning replays them through the
  // direct-sold engine (dry run, at the break's start time) to forecast how
  // many pods will need programmatic fill and for which cohorts. Unlike a
  // trailing average this sees caps that viewers have already used up.
  static constexpr size_t kRecent = 4096;
  std::mutex recent_mu_;
  std::vector<std::shared_ptr<const PodRequest>> recent_;
  size_t recent_next_ = 0;
  std::atomic<uint64_t> recent_seen_{0};
  std::vector<PrefetchJob> prefetch_queue_;
  int prefetch_inflight_ = 0;
  // Bundles queued or in flight, by (cohort, break): what a re-plan must
  // count as already bought. Worker 0 only.
  std::map<std::pair<uint64_t, uint32_t>, int> pending_;

  metrics::Counter bad_requests_;
  metrics::Counter needed_programmatic_;
  metrics::Counter cache_hits_;
  metrics::Counter pool_hits_;
  metrics::Counter replans_;
  metrics::Counter replan_bundles_;
  metrics::Counter live_calls_;
  metrics::Counter live_ok_;
  metrics::Counter live_timeouts_;
  metrics::Counter live_failures_;
  metrics::Counter live_shed_;
  metrics::Counter prefetch_calls_;
  metrics::Counter prefetch_bundles_;
  metrics::Counter prefetch_failures_;
  metrics::Histogram handler_ns_;   // parse + decide + render, no upstream wait
  metrics::Histogram pod_total_ns_; // arrival to response, including any bid call
  metrics::Histogram window_ns_;    // same, reset every second for the time series
  metrics::Histogram live_call_ns_;
};

}  // namespace bs
