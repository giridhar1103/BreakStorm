// bsload: open-loop HTTP load generator for breakstorm.
//
// Requests are scheduled from a target rate (constant or a piecewise-linear
// curve), not sent as fast as replies come back. Latency is measured from
// the time a request was *due*, so when the server falls behind the queueing
// delay shows up in the numbers instead of silently lowering the load
// (coordinated omission).
//
//   bsload --rate 2000 --duration 20 --conns 64
//   bsload --curve data/curves/break_storm.json --conns 256 --json results/run.json
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "json/json.h"
#include "metrics/metrics.h"

namespace {

using Clock = std::chrono::steady_clock;

uint64_t now_ns() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

struct Options {
  std::string host = "127.0.0.1";
  int port = 8040;
  int conns = 64;
  int threads = 2;
  double rate = 1000;
  double duration = 10;
  std::string curve;
  std::string json_out;
  int households = 200000;
  int pod = 120;
  std::string event = "evt-nfl-sun-late";
  double deadline_ms = 500;  // a player or stitcher gives up after this and shows a slate
  std::string dump;          // write "t household campaign creative" for every direct spot served
};

// Piecewise-linear rate in requests per second over time in seconds.
struct Curve {
  std::vector<std::pair<double, double>> pts;
  double rate_at(double t) const {
    if (pts.empty()) return 0;
    if (t <= pts.front().first) return pts.front().second;
    for (size_t i = 1; i < pts.size(); ++i) {
      if (t <= pts[i].first) {
        double span = pts[i].first - pts[i - 1].first;
        double f = span > 0 ? (t - pts[i - 1].first) / span : 1.0;
        return pts[i - 1].second + f * (pts[i].second - pts[i - 1].second);
      }
    }
    return pts.back().second;
  }
  double end() const { return pts.empty() ? 0 : pts.back().first; }
};

struct Shared {
  bs::metrics::Histogram all;
  bs::metrics::Histogram window;
  std::atomic<uint64_t> sent{0}, ok{0}, errors{0}, window_ok{0}, backlog{0};
  std::atomic<uint64_t> paid_s{0}, slate_s{0}, pod_s{0}, late{0}, window_late{0}, revenue_micros{0};
  std::atomic<uint64_t> w_paid{0}, w_pod{0}, w_slate{0}, w_revenue{0};  // per-second window
  std::atomic<bool> stop{false};
  std::mutex dump_mu;
  std::string dump;
};

std::string household_of(const std::string& body) {
  size_t p = body.find("\"user\":{\"id\":\"");
  if (p == std::string::npos) return "";
  p += 15;
  return body.substr(p, body.find('"', p) - p);
}

std::vector<std::string> build_bodies(const Options& o, int n) {
  const char* segs[] = {"sports_fan", "nfl_fan", "auto_intender", "age_25_54", "hhi_100k_plus", "gamer",
                        "streaming_heavy", "parents_young_kids", "frequent_traveler", "spanish_language"};
  const char* metros[] = {"501", "803", "602", "504", "623", "807", "511", "618", "506", "524"};
  std::mt19937 rng(7);
  std::vector<std::string> out;
  out.reserve(static_cast<size_t>(n));
  for (int i = 0; i < n; ++i) {
    std::string seglist;
    int k = static_cast<int>(rng() % 4);
    for (int j = 0; j < k; ++j) {
      if (j) seglist += ",";
      seglist += std::string("{\"id\":\"") + segs[rng() % 10] + "\"}";
    }
    std::string hh = "hh-" + std::to_string(rng() % static_cast<uint32_t>(o.households));
    out.push_back("{\"id\":\"lg-" + std::to_string(i) + "\",\"imp\":[{\"id\":\"1\",\"video\":{\"podid\":\"brk\",\"poddur\":" +
                  std::to_string(o.pod) + ",\"maxseq\":6,\"rqddurs\":[15,30,60],\"mincpmpersec\":0.3}}]," +
                  "\"user\":{\"id\":\"" + hh + "\",\"data\":[{\"segment\":[" + seglist + "]}]}," +
                  "\"device\":{\"geo\":{\"metro\":\"" + metros[rng() % 10] + "\"}}," +
                  "\"app\":{\"content\":{\"id\":\"" + o.event + "\",\"livestream\":1}}}");
  }
  return out;
}

struct LConn {
  size_t body = 0;
  int fd = -1;
  bool busy = false;
  uint64_t due_ns = 0;
  std::string out;
  size_t off = 0;
  std::string in;
};

int dial(const Options& o) {
  int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return -1;
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(static_cast<uint16_t>(o.port));
  ::inet_pton(AF_INET, o.host.c_str(), &a.sin_addr);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) < 0) {
    ::close(fd);
    return -1;
  }
  int one = 1;
  ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
  return fd;
}

// Parses one complete response at the front of c.in. Returns bytes used, 0 if incomplete.
size_t take_response(LConn& c, int* status, std::string_view* body) {
  size_t he = c.in.find("\r\n\r\n");
  if (he == std::string::npos) return 0;
  *status = std::atoi(c.in.c_str() + 9);
  size_t cl = 0;
  size_t p = c.in.find("Content-Length: ");
  if (p != std::string::npos && p < he) cl = static_cast<size_t>(std::atoll(c.in.c_str() + p + 16));
  if (c.in.size() < he + 4 + cl) return 0;
  *body = std::string_view(c.in).substr(he + 4, cl);
  return he + 4 + cl;
}

void worker(const Options& o, const Curve& curve, double share, const std::vector<std::string>& bodies, int nconns,
            uint64_t start_ns, Shared& sh, int seed) {
  std::vector<LConn> conns(static_cast<size_t>(nconns));
  int ep = ::epoll_create1(EPOLL_CLOEXEC);
  for (size_t i = 0; i < conns.size(); ++i) {
    conns[i].fd = dial(o);
    if (conns[i].fd < 0) {
      std::fprintf(stderr, "connect failed: %s\n", std::strerror(errno));
      sh.stop = true;
      return;
    }
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.u64 = i;
    ::epoll_ctl(ep, EPOLL_CTL_ADD, conns[i].fd, &ev);
  }
  std::deque<uint64_t> queue;  // due times waiting for a free connection
  std::vector<size_t> idle;
  for (size_t i = 0; i < conns.size(); ++i) idle.push_back(i);
  std::mt19937 rng(static_cast<uint32_t>(seed));
  while (now_ns() < start_ns) std::this_thread::sleep_for(std::chrono::microseconds(200));
  double credit = 0;
  uint64_t last_tick = start_ns;
  const uint64_t end_ns = start_ns + static_cast<uint64_t>(curve.end() * 1e9);
  epoll_event events[256];
  char buf[65536];

  auto send_on = [&](size_t ci, uint64_t due) {
    LConn& c = conns[ci];
    c.body = rng() % bodies.size();
    const std::string& b = bodies[c.body];
    c.out = "POST /v1/pod?format=json HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\nContent-Length: " +
            std::to_string(b.size()) + "\r\n\r\n" + b;
    c.off = 0;
    c.busy = true;
    c.due_ns = due;
    ssize_t n = ::send(c.fd, c.out.data(), c.out.size(), MSG_NOSIGNAL);
    if (n > 0) c.off = static_cast<size_t>(n);
    sh.sent.fetch_add(1, std::memory_order_relaxed);
  };

  while (!sh.stop.load(std::memory_order_relaxed)) {
    uint64_t now = now_ns();
    if (now < end_ns) {
      double t = static_cast<double>(now - start_ns) / 1e9;
      credit += curve.rate_at(t) * share * static_cast<double>(now - last_tick) / 1e9;
      // Spread the requests that became due since the last tick evenly over it.
      int due = static_cast<int>(std::min(credit, 1e6));
      for (int k = 0; k < due; ++k) {
        queue.push_back(last_tick + (now - last_tick) * static_cast<uint64_t>(k + 1) / static_cast<uint64_t>(due));
      }
      credit -= due;
    } else if (queue.empty() && idle.size() == conns.size()) {
      break;
    } else if (now > end_ns + 5'000'000'000ull) {
      break;  // stragglers
    }
    last_tick = now;
    while (!queue.empty() && !idle.empty()) {
      size_t ci = idle.back();
      idle.pop_back();
      send_on(ci, queue.front());
      queue.pop_front();
    }
    sh.backlog.store(queue.size(), std::memory_order_relaxed);

    int n = ::epoll_wait(ep, events, 256, 1);
    for (int i = 0; i < n; ++i) {
      LConn& c = conns[events[i].data.u64];
      for (;;) {
        ssize_t r = ::recv(c.fd, buf, sizeof buf, 0);
        if (r > 0) {
          c.in.append(buf, static_cast<size_t>(r));
          continue;
        }
        break;
      }
      int status = 0;
      std::string_view body;
      size_t used = take_response(c, &status, &body);
      if (!used) continue;
      uint64_t lat = now_ns() - c.due_ns;
      if (status == 200) {
        sh.ok.fetch_add(1, std::memory_order_relaxed);
        sh.window_ok.fetch_add(1, std::memory_order_relaxed);
        sh.all.record(lat);
        sh.window.record(lat);
        bs::json::Value v;
        if (bs::json::parse(body, v)) {
          if (!o.dump.empty()) {
            std::string lines;
            const std::string hh = household_of(bodies[c.body]);
            const double t = static_cast<double>(now_ns() - start_ns) / 1e9;
            for (const auto& sl : v["slots"].items()) {
              if (sl["source"].as_string() != "direct") continue;
              lines += std::to_string(t) + " " + hh + " " + std::string(sl["campaign"].as_string()) + " " +
                       std::string(sl["creative"].as_string()) + "\n";
            }
            if (!lines.empty()) {
              std::lock_guard<std::mutex> lock(sh.dump_mu);
              sh.dump += lines;
            }
          }
          auto pod = static_cast<uint64_t>(v["pod_s"].as_int());
          sh.pod_s.fetch_add(pod, std::memory_order_relaxed);
          sh.w_pod.fetch_add(pod, std::memory_order_relaxed);
          if (static_cast<double>(lat) > o.deadline_ms * 1e6) {
            // Too late to stitch: the viewer sat through a slate for the whole pod.
            sh.late.fetch_add(1, std::memory_order_relaxed);
            sh.window_late.fetch_add(1, std::memory_order_relaxed);
            sh.slate_s.fetch_add(pod, std::memory_order_relaxed);
            sh.w_slate.fetch_add(pod, std::memory_order_relaxed);
          } else {
            sh.w_paid.fetch_add(static_cast<uint64_t>(v["paid_s"].as_int()), std::memory_order_relaxed);
            sh.w_slate.fetch_add(static_cast<uint64_t>(v["slate_s"].as_int()), std::memory_order_relaxed);
            sh.w_revenue.fetch_add(static_cast<uint64_t>(v["cpm_total"].as_number() * 1000.0), std::memory_order_relaxed);
            sh.paid_s.fetch_add(static_cast<uint64_t>(v["paid_s"].as_int()), std::memory_order_relaxed);
            sh.slate_s.fetch_add(static_cast<uint64_t>(v["slate_s"].as_int()), std::memory_order_relaxed);
            sh.revenue_micros.fetch_add(static_cast<uint64_t>(v["cpm_total"].as_number() * 1000.0),
                                        std::memory_order_relaxed);
          }
        }
      } else {
        sh.errors.fetch_add(1, std::memory_order_relaxed);
      }
      c.in.erase(0, used);
      c.busy = false;
      idle.push_back(events[i].data.u64);
    }
    // Finish partial writes.
    for (auto& c : conns) {
      if (c.busy && c.off < c.out.size()) {
        ssize_t w = ::send(c.fd, c.out.data() + c.off, c.out.size() - c.off, MSG_NOSIGNAL);
        if (w > 0) c.off += static_cast<size_t>(w);
      }
    }
  }
  for (auto& c : conns) ::close(c.fd);
  ::close(ep);
}

bool load_curve(const std::string& path, Curve& c) {
  std::ifstream f(path);
  if (!f) return false;
  std::stringstream ss;
  ss << f.rdbuf();
  bs::json::Value v;
  if (!bs::json::parse(ss.str(), v)) return false;
  for (const auto& p : v["points"].items()) c.pts.emplace_back(p[0].as_number(), p[1].as_number());
  return c.pts.size() >= 2;
}

}  // namespace

int main(int argc, char** argv) {
  Options o;
  for (int i = 1; i + 1 < argc; i += 2) {
    std::string a = argv[i];
    const char* v = argv[i + 1];
    if (a == "--host") o.host = v;
    else if (a == "--port") o.port = std::atoi(v);
    else if (a == "--conns") o.conns = std::atoi(v);
    else if (a == "--threads") o.threads = std::atoi(v);
    else if (a == "--rate") o.rate = std::atof(v);
    else if (a == "--duration") o.duration = std::atof(v);
    else if (a == "--curve") o.curve = v;
    else if (a == "--json") o.json_out = v;
    else if (a == "--dump") o.dump = v;
    else if (a == "--households") o.households = std::atoi(v);
    else if (a == "--pod") o.pod = std::atoi(v);
    else if (a == "--event") o.event = v;
    else if (a == "--deadline-ms") o.deadline_ms = std::atof(v);
    else {
      std::fprintf(stderr, "unknown flag %s\n", a.c_str());
      return 2;
    }
  }
  Curve curve;
  if (!o.curve.empty()) {
    if (!load_curve(o.curve, curve)) {
      std::fprintf(stderr, "bad curve file %s\n", o.curve.c_str());
      return 2;
    }
  } else {
    curve.pts = {{0, o.rate}, {o.duration, o.rate}};
  }

  auto bodies = build_bodies(o, 8192);
  Shared sh;
  int threads = std::max(1, o.threads);
  uint64_t start = now_ns() + 200'000'000;  // let every thread connect first
  std::vector<std::thread> ts;
  for (int t = 0; t < threads; ++t) {
    int share_conns = o.conns / threads + (t < o.conns % threads ? 1 : 0);
    ts.emplace_back(worker, std::cref(o), std::cref(curve), 1.0 / threads, std::cref(bodies), share_conns, start,
                    std::ref(sh), 1000 + t);
  }

  struct Row {
    double t, target, achieved, p50, p99, p999;
    uint64_t backlog, late, paid, pod, slate, revenue;
  };
  std::vector<Row> rows;
  while (now_ns() < start) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  uint64_t last_ok = 0;
  for (int sec = 1;; ++sec) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    auto snap = sh.window.snapshot();
    sh.window.reset();
    uint64_t okn = sh.ok.load();
    double t = static_cast<double>(sec);
    Row r{t, curve.rate_at(t - 0.5), static_cast<double>(okn - last_ok), static_cast<double>(snap.quantile(0.5)) / 1e6,
          static_cast<double>(snap.quantile(0.99)) / 1e6, static_cast<double>(snap.quantile(0.999)) / 1e6,
          sh.backlog.load(), sh.window_late.exchange(0), sh.w_paid.exchange(0), sh.w_pod.exchange(0),
          sh.w_slate.exchange(0), sh.w_revenue.exchange(0)};
    last_ok = okn;
    rows.push_back(r);
    std::fprintf(stderr, "t=%3.0fs target %7.0f/s  done %7.0f/s  p50 %7.2fms  p99 %7.2fms  late %5llu  backlog %llu\n",
                 r.t, r.target, r.achieved, r.p50, r.p99, static_cast<unsigned long long>(r.late),
                 static_cast<unsigned long long>(r.backlog));
    if (t > curve.end() + 6 || (t > curve.end() && sh.sent.load() == sh.ok.load() + sh.errors.load())) break;
  }
  sh.stop = true;
  for (auto& th : ts) th.join();

  auto all = sh.all.snapshot();
  double pod = static_cast<double>(sh.pod_s.load());
  std::printf("sent %llu  ok %llu  errors %llu\n", static_cast<unsigned long long>(sh.sent.load()),
              static_cast<unsigned long long>(sh.ok.load()), static_cast<unsigned long long>(sh.errors.load()));
  std::printf("latency ms  p50 %.2f  p90 %.2f  p99 %.2f  p99.9 %.2f  max %.2f\n", static_cast<double>(all.quantile(0.5)) / 1e6,
              static_cast<double>(all.quantile(0.9)) / 1e6, static_cast<double>(all.quantile(0.99)) / 1e6,
              static_cast<double>(all.quantile(0.999)) / 1e6, static_cast<double>(all.max) / 1e6);
  if (pod > 0) {
    std::printf("paid fill %.1f%%  slate %.2f%%  late %llu  revenue per pod $%.4f\n",
                100.0 * static_cast<double>(sh.paid_s.load()) / pod, 100.0 * static_cast<double>(sh.slate_s.load()) / pod,
                static_cast<unsigned long long>(sh.late.load()),
                static_cast<double>(sh.revenue_micros.load()) / 1e6 / static_cast<double>(std::max<uint64_t>(1, sh.ok.load())));
  }

  if (!o.dump.empty()) {
    if (FILE* f = std::fopen(o.dump.c_str(), "w")) {
      std::fwrite(sh.dump.data(), 1, sh.dump.size(), f);
      std::fclose(f);
    }
  }

  if (!o.json_out.empty()) {
    std::string j = "{\"sent\":" + std::to_string(sh.sent.load()) + ",\"ok\":" + std::to_string(sh.ok.load()) +
                    ",\"errors\":" + std::to_string(sh.errors.load()) + ",\"late\":" + std::to_string(sh.late.load()) +
                    ",\"latency_ms\":{";
    const double qs[] = {0.5, 0.9, 0.99, 0.999};
    const char* names[] = {"p50", "p90", "p99", "p999"};
    for (int i = 0; i < 4; ++i) {
      j += std::string(i ? "," : "") + "\"" + names[i] + "\":";
      bs::json::append_number(j, static_cast<double>(all.quantile(qs[i])) / 1e6);
    }
    j += "},\"timeline\":[";
    for (size_t i = 0; i < rows.size(); ++i) {
      const Row& r = rows[i];
      if (i) j += ",";
      j += "{\"t\":";
      bs::json::append_number(j, r.t);
      j += ",\"target\":";
      bs::json::append_number(j, r.target);
      j += ",\"done\":";
      bs::json::append_number(j, r.achieved);
      j += ",\"p50_ms\":";
      bs::json::append_number(j, r.p50);
      j += ",\"p99_ms\":";
      bs::json::append_number(j, r.p99);
      j += ",\"backlog\":" + std::to_string(r.backlog) + ",\"late\":" + std::to_string(r.late) +
           ",\"paid_s\":" + std::to_string(r.paid) + ",\"pod_s\":" + std::to_string(r.pod) +
           ",\"slate_s\":" + std::to_string(r.slate) + ",\"revenue_micros\":" + std::to_string(r.revenue) + "}";
    }
    j += "]}\n";
    std::ofstream(o.json_out) << j;
  }
  return 0;
}
