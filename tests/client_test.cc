#include <atomic>
#include <cstdio>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

#include "check.h"
#include "http/client.h"
#include "http/server.h"

using namespace bs::http;

namespace {

// Upstream used by the tests: /slow answers after 40ms, /echo right away.
std::unique_ptr<Server> start_upstream() {
  ServerOptions o;
  o.port = 0;
  o.threads = 1;
  auto s = std::make_unique<Server>(o, [](const Request& req, Response& resp) {
    if (req.path == "/slow") {
      Responder r = defer();
      Loop::current()->add_timer(40'000'000, [r] {
        Response out;
        out.body = "late";
        r.send(out);
      });
      return;
    }
    resp.body = std::string(req.body);
  });
  s->start(nullptr);
  return s;
}

// A second server whose worker loop hosts the client under test.
struct Host {
  std::unique_ptr<Server> s;
  Host() {
    ServerOptions o;
    o.port = 0;
    o.threads = 1;
    s = std::make_unique<Server>(o, [](const Request&, Response&) {});
    s->start(nullptr);
  }
  ~Host() {
    s->stop();
    s->wait();
  }
  // Runs fn on the host loop and waits for it to report a value. Gives up
  // after 10 s and returns T{} so a broken test fails instead of hanging.
  template <typename T, typename F>
  T run(F fn) {
    auto p = std::make_shared<std::promise<T>>();
    auto fut = p->get_future();
    s->loop(0).post([p, fn]() mutable { fn(*p); });
    if (fut.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
      std::fprintf(stderr, "  host.run timed out\n");
      ++::bst::failures();
      return T{};
    }
    return fut.get();
  }
};

}  // namespace

TEST(client_round_trip_and_reuse) {
  auto up = start_upstream();
  Host host;
  std::shared_ptr<Upstream> client;
  int ok = host.run<int>([&](std::promise<int>& p) {
    client = std::make_shared<Upstream>(*Loop::current(), UpstreamOptions{"127.0.0.1", up->port(), 4});
    auto good = std::make_shared<int>(0);
    auto done = std::make_shared<int>(0);
    for (int i = 0; i < 10; ++i) {
      client->post("/echo", "hi" + std::to_string(i), 1'000'000'000, [&p, good, done, i](UpstreamResult r) {
        if (r.status == 200 && r.body == "hi" + std::to_string(i)) ++*good;
        if (++*done == 10) p.set_value(*good);  // resolve on the last reply, good or bad
      });
    }
  });
  CHECK_EQ(ok, 10);
  int conns = host.run<int>([&](std::promise<int>& p) { p.set_value(client->open_conns()); });
  CHECK(conns <= 4);
  host.run<int>([&](std::promise<int>& p) {
    client.reset();
    p.set_value(0);
  });
  up->stop();
  up->wait();
}

TEST(client_times_out_slow_upstream) {
  auto up = start_upstream();
  Host host;
  std::shared_ptr<Upstream> client;
  int res = host.run<int>([&](std::promise<int>& p) {
    client = std::make_shared<Upstream>(*Loop::current(), UpstreamOptions{"127.0.0.1", up->port(), 2});
    client->post("/slow", "{}", 10'000'000, [&p](UpstreamResult r) { p.set_value(r.timed_out ? 1 : 0); });
  });
  CHECK_EQ(res, 1);
  // The late reply must not be handed to the next request on a reused socket.
  int next = host.run<int>([&](std::promise<int>& p) {
    client->post("/echo", "fresh", 1'000'000'000, [&p](UpstreamResult r) { p.set_value(r.body == "fresh" ? 1 : 0); });
  });
  CHECK_EQ(next, 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  host.run<int>([&](std::promise<int>& p) {
    client.reset();
    p.set_value(0);
  });
  up->stop();
  up->wait();
}

TEST(client_queue_wait_counts_toward_deadline) {
  auto up = start_upstream();
  Host host;
  std::shared_ptr<Upstream> client;
  // One connection: the second /slow request waits ~40ms in the queue and
  // has only a 60ms budget, so it times out before its own 40ms service.
  // Resolve once both callbacks have run, whatever they saw, then assert.
  int both = host.run<int>([&](std::promise<int>& p) {
    client = std::make_shared<Upstream>(*Loop::current(), UpstreamOptions{"127.0.0.1", up->port(), 1});
    auto state = std::make_shared<int>(0);
    auto done = std::make_shared<int>(0);
    client->post("/slow", "{}", 500'000'000, [&p, state, done](UpstreamResult r) {
      if (r.status == 200) *state |= 1;
      if (++*done == 2) p.set_value(*state);
    });
    client->post("/slow", "{}", 60'000'000, [&p, state, done](UpstreamResult r) {
      if (r.timed_out) *state |= 2;
      if (++*done == 2) p.set_value(*state);
    });
  });
  CHECK_EQ(both, 3);
  host.run<int>([&](std::promise<int>& p) {
    client.reset();
    p.set_value(0);
  });
  up->stop();
  up->wait();
}

TEST(client_fails_fast_when_nothing_listens) {
  Host host;
  std::shared_ptr<Upstream> client;
  auto t0 = std::chrono::steady_clock::now();
  int res = host.run<int>([&](std::promise<int>& p) {
    client = std::make_shared<Upstream>(*Loop::current(), UpstreamOptions{"127.0.0.1", 1, 2});
    client->post("/x", "{}", 2'000'000'000, [&p](UpstreamResult r) { p.set_value(r.failed ? 1 : 0); });
  });
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  CHECK_EQ(res, 1);
  CHECK(ms < 500);
  host.run<int>([&](std::promise<int>& p) {
    client.reset();
    p.set_value(0);
  });
}
