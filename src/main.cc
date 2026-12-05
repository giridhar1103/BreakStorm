// breakstorm: live-break ad decisioning server.
#include <chrono>
#include <csignal>
#include <pthread.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>

#include "catalog/catalog.h"
#include "decision/engine.h"
#include "decision/request.h"
#include "decision/vast.h"
#include "http/server.h"
#include "json/json.h"
#include "metrics/metrics.h"

namespace {

struct Flags {
  std::string catalog = "data/catalog.json";
  std::string host = "127.0.0.1";
  int port = 8040;
  int threads = 2;
  size_t freq_capacity = 200000;
  std::string tracking_base = "https://track.breakstorm.local";
};

void usage() {
  std::fprintf(stderr,
               "usage: breakstorm [--catalog PATH] [--host ADDR] [--port N] [--threads N]\n"
               "                  [--freq-capacity N] [--tracking-base URL]\n");
}

bool parse_flags(int argc, char** argv, Flags& f) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&](const char* name) -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s needs a value\n", name);
        return nullptr;
      }
      return argv[++i];
    };
    const char* v = nullptr;
    if (a == "--catalog") {
      if (!(v = next("--catalog"))) return false;
      f.catalog = v;
    } else if (a == "--host") {
      if (!(v = next("--host"))) return false;
      f.host = v;
    } else if (a == "--port") {
      if (!(v = next("--port"))) return false;
      f.port = std::atoi(v);
    } else if (a == "--threads") {
      if (!(v = next("--threads"))) return false;
      f.threads = std::atoi(v);
    } else if (a == "--freq-capacity") {
      if (!(v = next("--freq-capacity"))) return false;
      f.freq_capacity = static_cast<size_t>(std::atoll(v));
    } else if (a == "--tracking-base") {
      if (!(v = next("--tracking-base"))) return false;
      f.tracking_base = v;
    } else {
      usage();
      return false;
    }
  }
  return true;
}

void error_body(bs::http::Response& resp, int status, std::string_view msg) {
  resp.status = status;
  resp.content_type = "application/json";
  resp.body = "{\"error\":";
  bs::json::append_quoted(resp.body, msg);
  resp.body += "}";
}

}  // namespace

int main(int argc, char** argv) {
  Flags flags;
  if (!parse_flags(argc, argv, flags)) return 2;

  std::string err;
  auto catalog = bs::Catalog::load_file(flags.catalog, &err);
  if (!catalog) {
    std::fprintf(stderr, "catalog: %s\n", err.c_str());
    return 1;
  }

  bs::EngineOptions eopts;
  eopts.freq_capacity = flags.freq_capacity;
  bs::Engine engine(catalog, eopts);
  bs::RenderOptions ropts;
  ropts.tracking_base = flags.tracking_base;

  bs::metrics::Histogram http_ns;
  bs::metrics::Counter bad_requests;

  auto handler = [&](const bs::http::Request& req, bs::http::Response& resp) {
    const bs::Catalog& cat = engine.catalog();

    if (req.path == "/v1/pod") {
      if (req.method != "POST") return error_body(resp, 405, "use POST");
      auto t0 = std::chrono::steady_clock::now();
      bs::json::Value root;
      std::string perr;
      if (!bs::json::parse(req.body, root, &perr)) {
        bad_requests.add();
        return error_body(resp, 400, perr);
      }
      bs::PodRequest pr;
      if (!bs::parse_pod_request(root, cat, pr, &perr)) {
        bad_requests.add();
        return error_body(resp, 422, perr);
      }
      bs::Decision d = engine.decide(pr, static_cast<uint32_t>(std::time(nullptr)));
      bool want_json = req.query_param("format") == "json" ||
                       req.header("accept").find("application/json") != std::string_view::npos;
      if (want_json) {
        bs::render_json(cat, pr, d, resp.body);
      } else {
        resp.content_type = "application/xml";
        bs::render_vast(cat, pr, d, ropts, resp.body);
      }
      http_ns.record(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                               std::chrono::steady_clock::now() - t0)
                                               .count()));
      return;
    }

    if (req.path == "/healthz") {
      resp.body = "{\"ok\":true,\"catalog\":";
      bs::json::append_quoted(resp.body, cat.version);
      resp.body += ",\"campaigns\":" + std::to_string(cat.campaigns.size()) + "}";
      return;
    }

    if (req.path == "/metrics") {
      resp.content_type = "text/plain; version=0.0.4";
      engine.write_metrics(resp.body);
      bs::metrics::prom_counter(resp.body, "bs_bad_requests_total", "Rejected pod requests", bad_requests.value());
      bs::metrics::prom_latency_summary(resp.body, "bs_pod_handler_seconds", "Parse, decide and render time",
                                        http_ns.snapshot());
      return;
    }

    if (req.path == "/v1/catalog") {
      std::string& b = resp.body;
      b = "{\"version\":";
      bs::json::append_quoted(b, cat.version);
      b += ",\"advertisers\":" + std::to_string(cat.advertisers.size());
      b += ",\"campaigns\":" + std::to_string(cat.campaigns.size());
      b += ",\"creatives\":" + std::to_string(cat.creatives.size());
      b += ",\"house\":" + std::to_string(cat.house.size());
      b += ",\"categories\":[";
      for (size_t i = 0; i < cat.categories.size(); ++i) {
        if (i) b.push_back(',');
        bs::json::append_quoted(b, cat.categories[i]);
      }
      b += "],\"segments\":[";
      for (size_t i = 0; i < cat.segment_names.size(); ++i) {
        if (i) b.push_back(',');
        bs::json::append_quoted(b, cat.segment_names[i]);
      }
      b += "]}";
      return;
    }

    error_body(resp, 404, "not found");
  };

  // Block the signals before threads start so only sigwait sees them.
  sigset_t sigs;
  sigemptyset(&sigs);
  sigaddset(&sigs, SIGINT);
  sigaddset(&sigs, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &sigs, nullptr);
  std::signal(SIGPIPE, SIG_IGN);

  bs::http::ServerOptions sopts;
  sopts.host = flags.host;
  sopts.port = static_cast<uint16_t>(flags.port);
  sopts.threads = flags.threads;
  bs::http::Server server(sopts, handler);
  if (!server.start(&err)) {
    std::fprintf(stderr, "server: %s\n", err.c_str());
    return 1;
  }
  std::fprintf(stderr, "breakstorm listening on %s:%u, %d threads, catalog %s (%zu campaigns)\n",
               flags.host.c_str(), server.port(), flags.threads, catalog->version.c_str(), catalog->campaigns.size());

  int sig = 0;
  sigwait(&sigs, &sig);
  std::fprintf(stderr, "signal %d, shutting down\n", sig);
  server.stop();
  server.wait();
  return 0;
}
