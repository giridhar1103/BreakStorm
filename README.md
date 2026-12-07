# BreakStorm

[![ci](https://github.com/giridhar1103/BreakStorm/actions/workflows/ci.yml/badge.svg)](https://github.com/giridhar1103/BreakStorm/actions/workflows/ci.yml)

**Live console: [api.giriworks.com/breakstorm](https://api.giriworks.com/breakstorm/)** ·
**[2 minute walkthrough video](https://api.giriworks.com/breakstorm/walkthrough.mp4)**

An ads decisioning platform for live streaming, written in C++20. For every
ad break it scores candidates with an online response model, builds the most
valuable break exactly, prices auction winners by VCG, paces budgets, and
buys programmatic demand ahead of the moment a live game cuts to commercial.
A React console shows all of it running, and an MCP server lets an AI agent
operate it without ever changing production on its own.

| Piece | What it does | Measured |
|-------|--------------|----------|
| Decision engine | Exact pod solver, bucketed scan with exact pruning | 10.8 µs median per break, 76k breaks/s on one core (mixed auction catalog) |
| Response model | Online FTRL-Proximal over hashed feature crosses, learns in the serving loop | AUC 0.76 after 3.1M live updates; mean prediction 3.02% vs observed 2.95% |
| Auction | CPM, CPC and target CPA bids, VCG prices | matches textbook VCG on every case in a randomized test |
| Prefetch | Buys demand ahead of a break from live viewer counts | paid fill during a break storm 20% to 86% |
| Pacing | Spend-rate throttle per campaign | no campaign stuck at the floor; overspenders throttled within seconds |
| Two nodes, shared caps | Exposure replication between engines behind nginx, budgets split per node | cap violations 46.5% without sharing, 0.32% with 10 ms batches (one node: 0.20%) |
| Prefetch pooling and re-plan | Untargeted pool for small cohorts and the safety margin, second replay 5 s before the break | storm fill 85.0% to 92.5% with zero live calls; unused bundles 9.2% to 2.2%; revenue +5.2% |
| Incrementality | Ghost-ad holdouts per campaign in the live engine, lift with 95% intervals checked against hidden truth | last-touch over-credits ads 2.6x; intervals hold the truth 92 to 98% of the time; a 10% holdout costs 1.4% revenue |
| Ranking models | Production FTRL against a DCN-v2 network, offline A/B with ground truth | FTRL kept 94.4% of oracle value against 82.1% for the tuned DCN, and trains 27x faster |
| Auction formats | VCG or first price, switchable while serving, with per-campaign bid shading learned online | naive first price overcharges by 81%; learned shading lands within 3% of VCG revenue |
| Agent ops | MCP server with human approval, guardrails, audit log | end to end tests over a real MCP session |

In its first nine hours the public deployment decided 1.6 million breaks at
93.9% paid fill, served 429,000 of them from prefetched demand, and its model
learned from 3.1 million outcomes. All data is synthetic and outcomes come
from a simulated world; details are in the Caveats section.

## The console

A landing page explains the project in plain language and runs a real
auction on the engine every few seconds for a different sample viewer. Behind
it are seven pages, all served by the engine itself:

- **Overview**: live breaks per second, paid fill, revenue per 1,000 breaks,
  latency, model AUC and prefetch hits, plus the event's concurrent streams.
- **Auction inspector**: run one break for any viewer and see every creative's
  fate: filtered by audience or market (with the targeting spelled out), cap
  or budget; outranked in its category by whom, and what bid would have won;
  or in the break, with its predicted response, value and VCG price.
- **Break storm**: the replayed experiment below.
- **Campaigns**: what each advertiser gets today: impressions, response rate,
  price actually paid per click or action against the bid, budget pacing, and
  a detail view with targeting and frequency caps.
- **Response model**: AUC, normalized entropy, calibration against predicted
  rates.
- **Experiments**: whole simulated games run through the engine from Python.
- **Agent ops**: a real recorded session of an agent proposing changes and a
  person approving them.

A showrunner process keeps a simulated live game going against the public
server: steady viewers, and every two minutes a concurrent-streams report, a
break announced 15 seconds ahead, and a few seconds of everyone at once.

## How a break is decided

1. **Parse** an OpenRTB 2.6 pod request (`poddur`, `maxseq`, `rqddurs`,
   `mincpmpersec`, `podid`, household, segments, market, live content).
2. **Household history** from a fixed-memory sharded store: frequency caps,
   creative cooldowns, and how often this household saw each campaign.
3. **Scan and score.** Creatives sit in (separation category, duration)
   buckets sorted by the most each campaign could ever be worth. Fixed deals
   are worth their CPM, auction CPM bids are scaled by the pacing multiplier,
   and CPC or CPA bids are worth bid x predicted response rate. Predictions
   are capped when valuing bids, so every campaign has a known ceiling and the
   scan stops as soon as nothing further down can win. A test checks that the
   pruned scan and a full scan always pick the same break.
4. **Exact pod.** At most one ad per competing category, total length within
   the break, at most `maxseq` ads, maximum value: a multiple-choice knapsack,
   solved by DP over (ads used, time used) in units of the gcd of durations.
   Checked against brute force on 3,000 random cases.
5. **VCG prices.** Each auction winner pays the value its presence takes from
   everyone else: the best break without it (its buckets handed to their
   runners-up) minus what the others get with it. Never above its value or
   below the floor. Fixed deals pay their CPM. A test compares every price
   with textbook VCG computed over all eligible ads, and another checks that a
   winner who raises its bid keeps paying the same.
6. **Commit.** Spend is reserved with a CAS loop, so budgets cannot overspend
   under concurrency.
7. **Programmatic.** Leftover time comes from bids prefetched for this
   viewer's cohort, or a live bid call with a deadline. The worker never
   waits: the response is deferred and sent from the callback.
8. **Finish** with house promos and render VAST 4.2 (or JSON).

## Break storm

When a live game cuts to commercial, every viewer asks for a break within a
few seconds, and bidders have finite capacity. Same traffic, same bidder, run
both ways over real HTTP: 400 breaks per second, then 2,500 per second for 8
seconds, against a bidder that answers about 620 calls per second. Live bid
calls get 120 ms; a break answered after 500 ms counts as a slate.

| During the break (median of 3 runs) | Live calls only | Prefetch from LEAP signal |
|-------------------------------------|----------------:|--------------------------:|
| Paid fill                           | 20.2%           | 86.4%                     |
| Revenue per 1,000 breaks            | $35.74          | $120.68                   |
| Breaks answered too late (slate)    | 26              | 0                         |
| Worst one-second p99                | 503 ms          | 285 ms                    |
| Live bid calls / timed out          | 9,650 / 9,123   | 3,004 / 1,557             |
| Live bid calls shed                 | 10,596          | 80                        |
| Breaks served from prefetch         | 0               | 17,060                    |

Paid fill per run was 19.8 / 20.2 / 20.7% without prefetch and
86.4 / 86.5 / 77.9% with it. The 77.9% run had a 0.8 second stall of the whole
VM mid-break (the state sampler, which ticks every 500 ms, shows a 1.2 second
gap, and the prefetch cache still held 12,000 bundles), which pushed 1,633
breaks past the deadline. Reproduce with `python3 tools/storm.py`.

How prefetch works: `POST /v1/leap/concurrent-streams` stores the viewer
count per event (fields shaped after the IAB Tech Lab LEAP Concurrent Streams
API). `POST /v1/breaks` says a break starts in N seconds. To size the buy, the
server replays a sample of recent requests through direct-sold decisioning as
of the break's start, without recording anything, which shows how many
breaks will come up short and for which audiences, including viewers who
already used up a sponsor's frequency cap. A trailing average forecast 28%
when the break needed about 80%. Bids are bought in bulk calls of 20 breaks,
spread over the warning, and cannot be used before the break starts. When the
bid queue is already full, new live calls are skipped instead of piling on.

Common cohorts get the base forecast; small cohorts and the whole safety
margin go into one untargeted pool any viewer can use. Five seconds before
the break the server replays again with the latest report and tops up what
is short, counting bundles still in flight. Against the per-cohort buy in
the same replay that took paid fill during the break from 85.0% to 92.5%,
live bid calls from 2,624 to 0 and unused bundles from 9.2% to 2.2%
([details](docs/analysis.md#pooling-the-buy-and-a-second-look)).

## Response model

FTRL-Proximal logistic regression (McMahan et al., "Ad Click Prediction: a
View from the Trenches") over 2^20 hashed weights. Features: creative,
campaign, advertiser, category, and the viewer's segments, market, daypart and
live status each crossed with category, plus household fatigue and slot
position. Workers update weights without locks.

- **Position bias.** Training uses the slot an ad actually ran in; ranking
  always asks as if for slot 1, so ads compete on equal terms.
- **Cold start.** The model starts from a 2% prior instead of the 50% an
  untrained logistic model gives, which would make every CPC bid look 25 times
  too valuable.
- **Checkpoints.** The weight table is saved every minute (written to a temp
  file, then renamed) and loaded on start, so a deploy does not throw away
  what the model has learned.
- **Ground truth stays hidden.** Outcomes come from `src/sim/world.cc`:
  creative quality, brand strength, a sparse set of strong audience to
  category affinities, market, daypart and live effects, fatigue and position
  decay. The engine never reads it. In tests the model reaches AUC above 0.68
  and its predictions correlate above 0.7 with the true rates. On the public
  deployment, after 3.1 million outcomes, AUC was 0.763 with mean prediction
  3.02% against 2.95% observed.

## First price and bid shading

The auction format is a runtime setting: VCG by default, or first price, where
winners pay their own bid. Under first price each auction campaign can run an
epsilon-greedy bandit over seven shading levels inside the engine's
one-second tick, scoring each level every 10 seconds by the surplus it
actually earned (value minus price) and moving to the best level, with some
exploration. Switching format or shading goes through `/v1/admin/config`, so
on the public deployment it is one more change the ops agent can propose and
a person has to approve. On a local run, 63 active campaigns spread their
shading between 40% and 100% within 90 seconds and kept $865 of value they
would otherwise have bid away.

## Holdouts and lift

Run with `--holdout 0.1` (or set `holdout` through `/v1/admin/config`) and
each campaign keeps 10% of households unexposed, picked by hashing the
household with the campaign. When a held-out household would have seen the
campaign, the engine gives the slot to the runner-up, solves the pod again
and logs a ghost of the spot that would have run; ghosts count against
frequency caps so both groups stay comparable. `/v1/campaigns` reports, per
campaign, conversions among exposed and ghosted viewers, the lift with a 95%
interval, and in simulation the hidden true value. The second solve only
happens for pods that hit a holdout. Details and the holdout size study are
in [docs/analysis.md](docs/analysis.md#did-the-ads-cause-the-conversions).

## Running more than one node

```sh
build/breakstorm --catalog data/catalog_live.json --port 8041 --node a \
  --peer 127.0.0.1:8042 --cluster-token "$TOKEN" --budget-share 0.5
build/breakstorm --catalog data/catalog_live.json --port 8042 --node b \
  --peer 127.0.0.1:8041 --cluster-token "$TOKEN" --budget-share 0.5
```

Put any round-robin balancer in front. Each node batches the exposures and
holdout ghosts it records and posts them to its peers every 10 ms
(`/v1/internal/exposures`, refused without the token, never exposed through
the public proxy); peers write them into their own frequency store. Budgets
are split up front. `/v1/state` reports replication counts and lag.
`python3 tools/cluster.py` reproduces the comparison in
[docs/analysis.md](docs/analysis.md#two-engines-behind-a-load-balancer).

## Budget pacing

Each second, for every auction campaign with a budget, the pacer compares the
rate that would spend the rest of the budget evenly over the rest of the
flight with the rate the campaign is actually spending at, and moves its bid
multiplier by the square root of their ratio, at most 25% up or 20% down per
step. A first version that adjusted on the gap between spend and an even line
pushed every campaign to the floor in the first minute and never recovered;
controlling the rate fixed it. Flights roll over like daily budgets, with a
day compressed to an hour in the demo.

## Python layer

The engine is also a Python module (pybind11, about 9 µs per decision from
Python), used to simulate whole games on the real decision code.
[docs/analysis.md](docs/analysis.md) has the details:

- Prefetch reached 97.8% paid fill with 25,000 bidder calls per second;
  bidding live only needed about 400,000 to match it.
- With short bidder capacity, fill stops improving at a buying margin of
  about 1.1 to 1.2 while unused bundles keep growing.
- Two engines behind a load balancer keep frequency caps within 0.12 points
  of a single node by replicating exposures every 10 ms (0.23 ms median
  lag); without sharing, 46.5% of capped spots broke the cap.
- Pooling the prefetch buy across cohorts and re-planning 5 seconds before
  the break raised break-storm fill from 85.0% to 92.5% with zero live bid
  calls, cut unused bundles from 9.2% to 2.2%, and raised revenue 5.2%.
- Ghost-ad holdouts measure what the ads really cause: last-touch attribution
  credited them with 2.6 times the conversions they caused, and the
  per-campaign 95% intervals held the hidden true lift 92 to 98% of the time.
  A 10% holdout cost 1.4% of revenue.
- A fair bake-off between the production FTRL model and a DCN-v2 network
  (PyTorch, early stopping) kept the linear model: 94.4% of oracle auction
  value against 82.1%, on the same 20,000 auctions scored with true rates.
- Under first price, bidders who keep bidding full value pay 81% more than
  under VCG. Bidders that learn to shade with a simple bandit settle near half
  their value and bring revenue back within 3% of VCG, at a cost of about 2%
  of total value.
- The audience forecast (Holt's linear method, 0.8% error one minute out)
  barely matters at a one to five minute lead; most unused bundles come from
  splitting the buy by cohort.

```python
from breakstorm import Catalog, Engine
eng = Engine(Catalog.from_file("data/catalog_demo.json"))
eng.decide(household="hh-1", segments=["gamer"], metro=501, pod_s=120)
```

## Ops agent over MCP

`agent/` is an MCP server for operating BreakStorm with an AI agent in the
loop, built so the agent can never change production on its own:

- Read tools: live state, config, dry-run break plans, change list, audit log.
- The agent can only propose a change. Proposals are checked against bounds
  and a maximum step per change; a change to the buying margin comes with the
  fill and waste predicted by the simulations above.
- Nothing applies until a person approves it with the separate `bsops`
  command, which the MCP server does not expose. Approvals expire after 15
  minutes, and a change is refused if the live config moved after it was
  proposed.
- Every tool call, proposal, approval and apply goes to an audit log.

`tools/record_agent_session.py` records a real session for the console.

## Engineering notes

- **HTTP server:** epoll, one event loop, listening socket (SO_REUSEPORT) and
  connection set per thread; no locks on the request path. Pipelining,
  keep-alive, size limits, and deferred responses that keep pipelined order.
- **Upstream client:** pooled keep-alive connections, deadlines that include
  queue time. A timed-out request leaves its connection draining instead of
  closed: closing turned 10,000 timeouts into 10,000 reconnects and connect
  failures.
- **Load generator:** open loop, latency measured from when each request was
  due, so a slow server cannot hide behind lower load.
- **Tests:** 55 C++ tests (including brute-force checks for the solver and
  VCG), 9 Python tests, 5 end to end agent tests. CI builds and tests plain
  and under ASan and UBSan on every push.

| Path | What it is |
|------|------------|
| `src/http/` | epoll server, per-worker loop (timers, fds, posted tasks), async upstream client |
| `src/decision/` | engine, pod solver, VCG, pacing, programmatic demand, VAST |
| `src/model/` | feature hashing and FTRL |
| `src/sim/` | the simulated world |
| `src/catalog/`, `src/freq/` | catalog with bid types, household exposure store |
| `src/service.*` | routes and the request path |
| `console/` | React and TypeScript console, built into `web/` |
| `python/` | pybind11 module, forecasting, game simulation, analysis |
| `agent/` | MCP ops server, approval CLI, audit log |
| `tools/` | mock bidder, load generator, catalog generator, storm experiment, showrunner |

## Build and run

Needs a C++20 compiler, CMake and Ninja; Node 18+ for the console; Python
3.10+ for the Python layer and agent.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
ninja -C build && ./build/bstests

./build/bsdemand --port 8050 &
./build/breakstorm --catalog data/catalog_demo.json --demand 127.0.0.1:8050 \
  --web web --simulate-outcomes &
python3 tools/showrunner.py --server http://127.0.0.1:8040 --bsload build/bsload &
open http://127.0.0.1:8040/            # the console

cd console && npm install && npm run build   # rebuild the console into web/
python3 tools/storm.py                       # break storm, prefetch off vs on
```

Python layer and agent:

```sh
python3 -m venv venv && venv/bin/pip install -r requirements.txt
cmake -S . -B build-py -G Ninja -DCMAKE_BUILD_TYPE=Release -DBS_PYTHON=ON \
  -Dpybind11_DIR=$(venv/bin/python -m pybind11 --cmakedir)
ninja -C build-py _breakstorm
cd python && ../venv/bin/python -m pytest -q tests
cd ../agent && ../venv/bin/python -m pytest -q tests
```

## Endpoints

| Route | |
|-------|--|
| `POST /v1/pod` | OpenRTB pod request. VAST 4.2, or JSON with `?format=json` |
| `POST /v1/explain` | dry run of the same request with every creative's verdict |
| `GET /v1/state`, `/v1/timeseries` | live counters and five minutes of per-second history |
| `GET /v1/model`, `/v1/pacing` | model health and calibration; pacing per campaign |
| `GET /v1/campaigns` | delivery, outcomes, spend, pacing and targeting for every campaign |
| `POST /v1/leap/concurrent-streams` | viewer counts per event |
| `POST /v1/breaks` | a coming break: plan (and with no `dry_run`, buy) prefetch |
| `GET/POST /v1/admin/config` | runtime knobs (localhost only in the deployment) |
| `GET /metrics` | Prometheus |

## Caveats

- Everything is synthetic: campaigns, brands, prices, the bidder and viewer
  behaviour. Shapes follow common CTV practice, not anyone's real numbers.
- Outcomes come from a simulated world with known effects, which is what
  makes the model's quality measurable. Real response data is noisier and
  drifts.
- The numbers come from a shared 4-core VM running other jobs. Engine timings
  are stable; end-to-end tail latency moves around between runs.
- Spend is booked at decision time from expected prices. A real system would
  bill CPC and CPA campaigns on the click or action beacon.
- Two concurrent requests for the same household can both pass a frequency
  cap. One household rarely asks for two breaks at once.
- The LEAP endpoints use the `sstreams` and `cstreams` fields named in the
  public spec drafts; the rest of the payload is my own.
