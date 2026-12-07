// breakstorm: live-break ad decisioning server.
#include <pthread.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include "catalog/catalog.h"
#include "http/server.h"
#include "service.h"

namespace {

void usage() {
  std::fprintf(stderr,
               "usage: breakstorm [--catalog PATH] [--host ADDR] [--port N] [--threads N]\n"
               "                  [--freq-capacity N] [--tracking-base URL]\n"
               "                  [--demand HOST:PORT] [--demand-timeout-ms N] [--demand-conns N]\n"
               "                  [--demand-max-queue N] [--web DIR]\n"
               "                  [--simulate-outcomes] [--world-seed N] [--first-price] [--holdout FRAC] [--state-dir DIR]\n"
               "                  [--node NAME --peer HOST:PORT ... --cluster-token T] [--budget-share F]\n"
               "                  [--no-prefetch]\n");
}

}  // namespace

int main(int argc, char** argv) {
  std::string catalog_path = "data/catalog.json";
  bs::http::ServerOptions sopts;
  sopts.port = 8040;
  bs::EngineOptions eopts;
  bs::ServiceOptions vopts;
  double budget_share = 1.0;  // this node's share of every budget, when several nodes serve

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--no-prefetch") {
      vopts.prefetch = false;
      continue;
    }
    if (a == "--simulate-outcomes") {
      vopts.simulate_outcomes = true;
      continue;
    }
    if (a == "--first-price") {
      eopts.vcg = false;
      continue;
    }
    if (i + 1 >= argc) {
      usage();
      return 2;
    }
    std::string v = argv[++i];
    if (a == "--catalog") catalog_path = v;
    else if (a == "--host") sopts.host = v;
    else if (a == "--port") sopts.port = static_cast<uint16_t>(std::atoi(v.c_str()));
    else if (a == "--threads") sopts.threads = std::atoi(v.c_str());
    else if (a == "--freq-capacity") eopts.freq_capacity = static_cast<size_t>(std::atoll(v.c_str()));
    else if (a == "--tracking-base") vopts.render.tracking_base = v;
    else if (a == "--demand-timeout-ms") vopts.demand_timeout_ms = std::atoi(v.c_str());
    else if (a == "--demand-conns") vopts.demand_conns = std::atoi(v.c_str());
    else if (a == "--demand-max-queue") vopts.demand_max_queue = std::atoi(v.c_str());
    else if (a == "--web") vopts.web_dir = v;
    else if (a == "--holdout") eopts.holdout = std::atof(v.c_str());
    else if (a == "--node") vopts.node = v;
    else if (a == "--cluster-token") vopts.cluster_token = v;
    else if (a == "--replicate-ms") vopts.replicate_ms = std::max(1, std::atoi(v.c_str()));
    else if (a == "--budget-share") budget_share = std::atof(v.c_str());
    else if (a == "--peer") {
      size_t colon = v.rfind(':');
      if (colon == std::string::npos) {
        usage();
        return 2;
      }
      vopts.peers.emplace_back(v.substr(0, colon), std::atoi(v.c_str() + colon + 1));
    }
    else if (a == "--world-seed") vopts.world_seed = static_cast<uint64_t>(std::atoll(v.c_str()));
    else if (a == "--state-dir") vopts.state_dir = v;
    else if (a == "--demand") {
      size_t colon = v.rfind(':');
      if (colon == std::string::npos) {
        usage();
        return 2;
      }
      vopts.demand_host = v.substr(0, colon);
      vopts.demand_port = std::atoi(v.c_str() + colon + 1);
    } else {
      usage();
      return 2;
    }
  }

  std::string err;
  auto catalog = bs::Catalog::load_file(catalog_path, &err);
  if (!catalog) {
    std::fprintf(stderr, "catalog: %s\n", err.c_str());
    return 1;
  }
  if (budget_share > 0 && budget_share < 1) {
    // Budgets are split between nodes up front, so no node can overspend
    // while waiting to hear from the others.
    auto own = std::make_shared<bs::Catalog>(*catalog);
    for (auto& c : own->campaigns) c.budget_micros = static_cast<int64_t>(static_cast<double>(c.budget_micros) * budget_share);
    catalog = own;
  }
  if (!vopts.peers.empty() && vopts.cluster_token.empty()) {
    std::fprintf(stderr, "--peer needs --cluster-token\n");
    return 2;
  }

  // Block the signals before threads start so only sigwait sees them.
  sigset_t sigs;
  sigemptyset(&sigs);
  sigaddset(&sigs, SIGINT);
  sigaddset(&sigs, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &sigs, nullptr);
  std::signal(SIGPIPE, SIG_IGN);

  // The service outlives the server: declared first, destroyed last.
  bs::Service service(catalog, eopts, vopts);
  bs::http::Server server(sopts, [&service](const bs::http::Request& req, bs::http::Response& resp) {
    service.handle(req, resp);
  });
  service.attach(&server);
  if (!server.start(&err)) {
    std::fprintf(stderr, "server: %s\n", err.c_str());
    return 1;
  }
  service.start_ticker();
  service.start_replication();
  std::fprintf(stderr, "breakstorm on %s:%u, %d threads, catalog %s (%zu campaigns), demand %s\n", sopts.host.c_str(),
               server.port(), sopts.threads, catalog->version.c_str(), catalog->campaigns.size(),
               vopts.demand_port > 0 ? (vopts.demand_host + ":" + std::to_string(vopts.demand_port) +
                                        (vopts.prefetch ? " with prefetch" : " live only"))
                                           .c_str()
                                     : "off");

  int sig = 0;
  sigwait(&sigs, &sig);
  std::fprintf(stderr, "signal %d, shutting down\n", sig);
  server.stop();
  server.wait();
  return 0;
}
