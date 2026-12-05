# BreakStorm

[![ci](https://github.com/giridhar1103/BreakStorm/actions/workflows/ci.yml/badge.svg)](https://github.com/giridhar1103/BreakStorm/actions/workflows/ci.yml)

Live demo: [api.giriworks.com/breakstorm](https://api.giriworks.com/breakstorm/)

An ad decisioning server for live streaming, written in C++20, built around
one moment: a live game cuts to commercial and every viewer asks for an ad
break in the same few seconds.

Direct-sold decisions are cheap. The hard part is the programmatic half of
the break. Bidders have finite capacity, so when tens of thousands of streams
hit a break at once the bid calls queue up, miss their deadline, and the
viewer gets a promo or a slate instead of a paid ad. BreakStorm uses the
concurrent viewer count (shaped after the IAB Tech Lab LEAP Concurrent
Streams API) to buy that demand before the break starts, then serves the
break from cache.

## Result

Same traffic, same bidder, prefetch off and on. 400 pod requests per second
of steady live traffic, then 2,500 per second for 8 seconds when the break
hits. The bidder can handle roughly 620 calls per second. Live bid calls get
120 ms; a pod answered after 500 ms counts as a slate for the whole break.

| During the break (median of 3 runs) | Live calls only | Prefetch from LEAP signal |
|-------------------------------------|----------------:|--------------------------:|
| Paid fill                           | 20.2%           | 86.4%                     |
| Revenue per 1,000 pods              | $35.74          | $120.68                   |
| Pods answered too late (slate)      | 26              | 0                         |
| Worst one-second p99                | 503 ms          | 285 ms                    |
| Live bid calls / timed out          | 9,650 / 9,123   | 3,004 / 1,557             |
| Live bid calls shed                 | 10,596          | 80                        |
| Pods served from prefetch           | 0               | 17,060                    |

Paid fill per run was 19.8 / 20.2 / 20.7% without prefetch and
86.4 / 86.5 / 77.9% with it. The 77.9% run had a 0.8 second stall of the
whole VM in the middle of the break (the state sampler, which ticks every
500 ms, shows a 1.2 second gap, and the prefetch cache still held 12,000
bundles), which pushed 1,633 pods past the deadline. Tail latency on this
box is noisy (see Caveats). Reproduce with `python3 tools/storm.py`.

Decision speed, single core, 2,000 campaigns and 2,584 creatives: median
13.8 µs, p99 49 µs, about 57,000 decisions per second.

## How a pod gets built

1. **Parse** an OpenRTB 2.6 request (`imp.video.poddur`, `maxseq`, `rqddurs`,
   `mincpmpersec`, `podid`, plus household, segments, metro and live content).
2. **Direct-sold candidates.** Creatives are bucketed by (separation category,
   duration) and sorted by price when the catalog loads. Only the best eligible
   spot in a bucket can be in an optimal pod, so the scan stops at the first
   one that passes targeting, budget, household frequency cap and creative
   cooldown. Prices fall further down a bucket, so the price floor ends the
   bucket too.
3. **Solve the pod exactly.** At most one spot per category, total duration
   within the pod, at most `maxseq` spots, maximum revenue. That is a
   multiple-choice knapsack; a DP over (spots used, time used) in units of the
   gcd of durations solves it in a few microseconds. A test checks it against
   brute force on 3,000 random cases, and another checks that the early-exit
   scan finds the same optimum as scanning every spot.
4. **Programmatic.** If paid time is left, take a prefetched bundle for the
   viewer's cohort (metro plus primary segment). On a miss, call the bidder
   asynchronously with a deadline. The worker thread does not wait: the
   response is deferred and sent from the callback. If a full pool of calls is
   already waiting, skip the call, because it would only spend its budget in
   the queue.
5. **Finish.** Best-paying spot first, house promos fill what they can,
   anything left is slate. Spend is committed with a CAS loop, so a campaign
   can never overspend under concurrency; a spot that loses that race is
   dropped. Exposures go to the household store.
6. **Render** VAST 4.2 (or JSON with `?format=json`).

## Prefetch

`POST /v1/leap/concurrent-streams` stores the viewer count per event.
`POST /v1/breaks` says a break starts in N seconds. To size the buy, the
server replays a sample of recent requests through direct-sold decisioning
as of the break's start time, without recording anything. That shows how
many pods will come up short and for which cohorts, including viewers who
have already used up a sponsor's frequency cap. A trailing average missed
this badly: it forecast 28% when the break needed about 80%.

Bids are bought in bulk calls (20 pods per call), which costs the bidder far
less than 20 single calls, and spread evenly over the lead time. Bundles
cannot be used before the break starts, so earlier traffic cannot eat them.

## Python layer

The engine is also a Python module (pybind11), about 9 µs per decision from
Python, which makes it cheap to simulate whole games on the real decision
code. `python/breakstorm/forecast.py` forecasts the audience for each break
from the concurrent-streams reports (Holt's linear method, 0.8% error one
minute out, 2.7% five minutes out). `python/breakstorm/sim.py` plays every
break of a game through the engine with a capacity-limited bidder.

What that showed, in [docs/analysis.md](docs/analysis.md):

- Prefetch reached 97.8% paid fill with 25,000 bidder calls per second.
  Bidding live only needed about 400,000 to get there.
- With short bidder capacity, fill stops improving at a margin of about 1.1
  to 1.2, while unused bundles keep growing by about four points per 0.1.
- The audience forecast barely matters at a one to five minute lead. Most of
  the unused bundles come from splitting the buy by cohort.

```sh
python3 -m venv venv && venv/bin/pip install -r requirements.txt
cmake -S . -B build-py -G Ninja -DCMAKE_BUILD_TYPE=Release -DBS_PYTHON=ON \
  -Dpybind11_DIR=$(venv/bin/python -m pybind11 --cmakedir)
ninja -C build-py _breakstorm          # puts the module in python/breakstorm/
cd python && ../venv/bin/python -m pytest -q tests
```

```python
from breakstorm import Catalog, Engine
eng = Engine(Catalog.from_file("data/catalog_live.json"))
eng.decide(household="hh-1", segments=["gamer"], metro=501, pod_s=120, event_id="evt-nfl-sun-late")
```

## Ops agent over MCP

`agent/` is an MCP server for running BreakStorm with an AI agent in the
loop, built so the agent can never change production on its own:

- Read tools: live state, config, dry-run break plans, change list, audit log.
- The agent can only *propose* a change (a config knob or a prefetch buy).
  Proposals are checked against bounds and a maximum step per change, and a
  change to the safety margin comes with the predicted fill and waste from
  the simulation above.
- Nothing is applied until a person approves it with the separate `bsops`
  command, which the MCP server does not expose. Approvals expire after 15
  minutes, and a change is refused if the live config moved after it was
  proposed.
- Every tool call, proposal, approval and apply is appended to an audit log.

```sh
cd agent
BREAKSTORM_URL=http://127.0.0.1:8040 ../venv/bin/python -m bsops.server   # stdio MCP server
../venv/bin/python -m bsops list                                          # human side
../venv/bin/python -m bsops approve chg-1a2b3c4d --by giridhar
```

For an MCP client that launches servers from a config file:

```json
{
  "mcpServers": {
    "breakstorm-ops": {
      "command": "/path/to/breakstorm/venv/bin/python",
      "args": ["-m", "bsops.server"],
      "cwd": "/path/to/breakstorm/agent",
      "env": {"BREAKSTORM_URL": "http://127.0.0.1:8040"}
    }
  }
}
```

Changes and the audit log live in `~/.local/state/bsops` (set `BSOPS_HOME` to move
them). The approval step only means something if the agent cannot run the
`bsops` command itself; in a real setup that step would sit behind a sign-in
the agent does not have, such as a web page or a chat approval.

The tests in `agent/tests` drive a real MCP session against a running server.

## Pieces

| Path | What it is |
|------|------------|
| `src/http/server.*` | HTTP/1.1 on epoll. One loop, listening socket (SO_REUSEPORT) and connection set per thread, so the request path takes no locks. Pipelining, keep-alive, size limits, deferred responses that keep pipelined order. |
| `src/http/loop.*` | Per-worker timers, extra fds and cross-thread task posting. |
| `src/http/client.*` | Async upstream client: pooled keep-alive connections, queueing, deadlines that include queue time. A timed-out request leaves its connection draining instead of closed; closing them turned 10,000 timeouts into 10,000 reconnects and connect failures. |
| `src/json/*` | Strict JSON parser and writer, no dependencies. |
| `src/catalog/*` | Immutable catalog. Segment targeting is a 256-bit mask test. |
| `src/freq/*` | Household exposure history: fixed memory, 256 mutex shards, open addressing with a 16-entry ring per household. Expired slots are reused and the stalest household is evicted when a probe window fills. |
| `src/decision/pod_builder.*` | Exact pod solver and house filler. |
| `src/decision/engine.*` | Eligibility, budget commit, metrics. |
| `src/decision/demand.*` | Cohorts, bid cache, cohort mix. |
| `src/service.*` | Routes and the request path. |
| `src/metrics/*` | Sharded counters and log-linear latency histograms, Prometheus text output. |
| `tools/demand.cc` | `bsdemand`, a mock bidder with finite workers, lognormal service time and a queue. |
| `tools/loadgen.cc` | `bsload`, open-loop load generator. Latency is measured from when a request was due, so a slow server cannot hide behind lower load. |
| `tools/gen_catalog.py` | Deterministic synthetic catalogs (invented brands). |
| `tools/storm.py` | The experiment above. |
| `python/` | pybind11 module, forecasting, game simulation, analysis. |
| `agent/` | MCP ops server, approval CLI, audit log. |

## Build and run

Needs a C++20 compiler, CMake and Ninja. No other dependencies.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
ninja -C build
./build/bstests

python3 tools/gen_catalog.py > data/catalog.json        # network catalog, 2,000 campaigns
./build/bsbench data/catalog.json                         # decision benchmark

./build/bsdemand --port 8050 &
./build/breakstorm --catalog data/catalog_live.json --demand 127.0.0.1:8050 &
curl -s 'localhost:8040/v1/pod?format=json' -d @examples/pod_request.json
python3 tools/storm.py                                    # prefetch off vs on
```

Sanitizer build: `cmake -S . -B build-asan -G Ninja -DBS_SANITIZE=ON`. The
tests and live traffic run clean under ASan and UBSan.

## Endpoints

| Route | |
|-------|--|
| `POST /v1/pod` | OpenRTB pod request. VAST 4.2 by default, JSON with `?format=json` or `Accept: application/json`. |
| `POST /v1/leap/concurrent-streams` | `{"event_id","sstreams","cstreams"}` or `{"reports":[...]}` |
| `POST /v1/breaks` | `{"event_id","starts_in_s","duration_s"}`, returns the prefetch plan |
| `GET /v1/state` | JSON counters for dashboards |
| `GET /metrics` | Prometheus |
| `GET /healthz`, `GET /v1/catalog` | |

## Caveats

- All data is synthetic. Campaigns, brands, prices and the bidder are
  generated or simulated; the shapes follow common CTV practice, not anyone's
  real numbers.
- The numbers come from a shared 4-core VM that runs other jobs. Engine
  timings are stable; end-to-end tail latency moves around between runs
  because of CPU contention from other processes.
- Exposures are recorded when a pod is decided, not on an impression beacon.
  For server-side ad insertion that is close; for client-side it overcounts.
- Two concurrent requests for the same household can both pass a frequency
  cap. One household rarely makes two pod requests at once, so this was left
  as is.
- The LEAP endpoints use the `sstreams` and `cstreams` fields named in the
  public spec drafts; the rest of the payload is my own.
