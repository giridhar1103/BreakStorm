# How much should prefetch buy?

The server buys programmatic demand before a live break, sized as

    forecast audience x share of pods that come up short x safety margin

This note checks three things: how much bidder capacity prefetch saves, where
the safety margin should sit, and how much the audience forecast matters.

## Setup

`python/breakstorm/sim.py` plays every break of a simulated live game through
the C++ engine in-process (through the pybind11 module), so frequency caps,
sponsor deals and separation behave exactly as they do in the server. Each
game runs about 200 minutes with 14 breaks and peaks near 2 million streams,
scaled 1:800 so a game takes a few seconds. Before each break the buy is
sized the way the server does it: dry-run replay of sampled viewers at the
break's start time, scaled by the audience forecast. During the break, pods
with paid time open are filled from the prefetched bundles first, then from
live bid calls. Live calls succeed in proportion to bidder capacity over the
8 second rush.

Every number is the median of two games. All data is synthetic.

## Prefetch needs a fraction of the bidder capacity

![capacity](figures/capacity.png)

| Bidder capacity (calls per second) | Live calls only | Prefetch |
|-----------------------------------:|----------------:|---------:|
| 25,000                             | 55.7%           | 97.8%    |
| 50,000                             | 63.1%           | 97.9%    |
| 100,000                            | 76.9%           | 97.9%    |
| 200,000                            | 95.3%           | 97.9%    |
| 400,000                            | 97.8%           | 97.9%    |

Paid share of break time. Bidding live only catches up at around 400,000
calls per second; prefetch gets the same fill at 25,000, the smallest value
tried. Prefetch made about 2,100 live calls per game against about 18,400
for live only, since most short pods were already covered.

## The safety margin

![safety margin](figures/safety_margin.png)

With short bidder capacity (25,000 calls per second), missed prefetch cannot
be made up live, so the margin matters:

| Margin | 0.6 | 0.8 | 1.0 | 1.1 | 1.2 | 1.4 | 1.6 |
|-------:|----:|----:|----:|----:|----:|----:|----:|
| Paid fill | 85.4% | 92.0% | 96.4% | 97.5% | 97.8% | 97.9% | 97.9% |
| Bundles unused | 4% | 12% | 19% | 24% | 28% | 37% | 43% |

Fill stops improving between 1.1 and 1.2; past that every extra 0.1 only adds
about four points of unused bundles. With plenty of bidder capacity the curve
is flat (97.8% everywhere) because live calls cover what prefetch misses, and
the margin only decides how much is wasted.

The server ships with 1.25, a little past the knee. In the HTTP break storm
replay (`tools/storm.py`) the share of short pods rose between planning and
the break, because viewers kept using up sponsor caps in the meantime, and a
margin of 1.15 let the cache run dry with about two seconds of the break left.
Unused bundles expire and cost little; running dry mid-break costs slates. A
better fix than a bigger margin is to plan again a few seconds before the
break with fresh replay data, which the server now does (see below).

## The audience forecast

![forecast](figures/forecast.png)

Holt's linear method on the concurrent-streams reports, backtested over 8
games:

| Forecast lead | Mean absolute error | 90% band holds the actual |
|--------------:|--------------------:|--------------------------:|
| 10 s          | 0.6%                | 94%                       |
| 1 min         | 0.8%                | 100%                      |
| 5 min         | 2.7%                | 95%                       |
| 15 min        | 9.0%                | 82%                       |

The band is honest out to five minutes and too narrow at fifteen.

For sizing the buy, the forecast barely mattered. At a 1 minute or 5 minute
lead, a perfect forecast, Holt and simply reusing the latest report all gave
97.8% to 97.9% fill and 29% to 31% unused bundles. Over a few minutes a live
audience moves by a few percent; which pods come up short, and in which
cohorts, is the larger uncertainty. Even with a perfect audience forecast,
about 30% of bundles went unused at a margin of 1.25, almost all of it from
the per-cohort split: small cohorts get rounded up, and the replay sample
does not match each break's audience exactly. Pooling bundles across cohorts
cuts that more than a better forecast would (see below).

## Pooling the buy, and a second look

![pooling](figures/prefetch_pooling.png)

The 30% of unused bundles above came almost entirely from splitting the buy
between about a hundred cohorts on a 400-viewer replay sample. Pooling splits
the buy differently: cohorts common enough in the replay (at least 2.5% of
it) get the base forecast, rounded down; everything else, and the whole
safety margin, goes into one pool of untargeted bundles that any viewer can
draw from when their own cohort runs out. Untargeted demand pays less (the
demand simulator adds 8% per audience segment), so this trades price for
coverage. Re-planning repeats the replay 5 seconds before the break with the
latest audience report, after buying 85% of the first plan early, and tops
up whatever is short; bundles still queued or in flight count as bought.

Whole-game simulation, bidders capped at 25,000 calls per second, two games:

| Policy | Paid fill | Bundles unused | Revenue | Live calls |
|--------|----------:|---------------:|--------:|-----------:|
| Per cohort, 1.25x (before) | 97.9% | 30.6% | baseline | 2,110 |
| Per cohort, 85% early + re-plan | 97.9% | 28.2% | 0.0% | 1,020 |
| Pool the margin, 1.25x | 97.9% | 20.0% | -0.5% | 22 |
| Pool small cohorts too, 1.1x | 97.9% | 9.7% | -1.8% | 19 |
| Pool small cohorts, 1.1x, 85% early + re-plan | 97.9% | 8.9% | -1.8% | 6 |
| Pool most cohorts, 1.05x | 97.9% | 5.7% | -2.2% | 10 |

In the simulation nothing happens between planning and the break, so a
re-plan can only add a second sample; the cheaper pool bundles cost up to
2% of revenue. The HTTP break storm replay (`tools/storm.py`, real server,
real demand simulator, 12 second lead) is where the second look pays,
because viewers keep using up sponsor caps between the plan and the break:

| During the break | Live calls only | Per cohort (before) | Pooled | Pooled + re-plan |
|------------------|----------------:|--------------------:|-------:|-----------------:|
| Paid fill | 19.9% | 85.0% | 90.9% | 92.5% |
| Revenue per 1,000 pods | $35.33 | $119.32 | $123.54 | $125.48 |
| Live bid calls | 9,674 | 2,624 | 782 | 0 |
| Bundles bought / unused | | 20,181 / 1,849 | 19,583 / 47 | 22,377 / 503 |
| Worst p99 | 352 ms | 386 ms | 285 ms | 268 ms |

Pooling with a re-plan filled 7.5 points more of the break than the
per-cohort buy, made no live calls at all, wasted 2.2% of what it bought
instead of 9.2%, and raised revenue by 5.2% even though pool bundles are
cheaper. Both are now the server's defaults (`prefetch_pool`,
`prefetch_replan_s` in `/v1/admin/config`).

The first version of the re-plan counted only bundles already in the cache.
Bundles still queued or in flight looked missing, so it bought them twice
(28,000 bundles, 6,300 unused) and the extra calls competed with viewers for
CPU during the break; counting pending bundles fixed it.

## Two engines behind a load balancer

One engine keeps every household's recent exposures in memory, which is what
makes a frequency cap a lookup instead of a network call. Put two engines
behind a load balancer and each only sees half of a household's breaks.
`tools/cluster.py` runs one or two nodes behind a local nginx round-robin
balancer and drives 1,500 breaks a second for 40 seconds from 20,000
households; bsload logs every direct-sold spot each household received.
Every campaign caps at one exposure per household per hour, so any repeat
inside a run is a violation.

Each node sends the exposures it records (and holdout ghosts) to its peers
every 10 ms as one plain-text batch over a pooled HTTP connection; the peer
writes them into its own frequency store. Budgets are split between nodes
up front (`--budget-share 0.5`), so neither can overspend while waiting to
hear from the other.

| Setup | Direct spots | Cap violations | Replication lag p50 / p99 |
|-------|-------------:|---------------:|--------------------------:|
| One node | 57,096 | 115 (0.20%) | |
| Two nodes, nothing shared | 105,452 | 49,037 (46.5%) | |
| Two nodes, exposures replicated every 10 ms | 57,168 | 184 (0.32%) | 0.23 / 40 ms |

Without sharing, the two nodes sold 85% more capped sponsor spots than the
caps allow, nearly every household seeing each sponsor twice. Replication
brings it back to within 0.12 points of a single node. The single-node
floor is the memory bound: each household keeps its last 16 exposures, and
the households that repeat were the heaviest (median 26 spots against 9 in
a 20 second test run), whose oldest entries were evicted inside the cap
window.

The leftover gap is the replication window, a household landing on the
other node before the batch arrives:

| Batch interval | 1 ms | 10 ms | 50 ms | 200 ms |
|----------------|-----:|------:|------:|-------:|
| Cap violations | 0.28% | 0.32% | 0.64% | 1.60% |

Latency here mostly reflects a shared 4-core VM that also runs production
(median 4 ms through nginx, p99 300 to 500 ms in every arm, the single node
included), so this comparison is about caps, not speed. Routing by household
at the balancer would avoid replication altogether, but OpenRTB carries the
household in the request body, so an L7 balancer would have to parse every
request; replication keeps the balancer dumb.

## Second price or first price?

![auction format](figures/auction_format.png)

`python/analysis/auction_format.py` runs 30,000 auctions per regime on the
real engine (demo catalog, same viewers in every regime), three seeds:

| Regime | Revenue vs VCG | Advertiser surplus | Value lost | Average shade |
|--------|---------------:|-------------------:|-----------:|--------------:|
| VCG, truthful bidders | baseline | 115.3 | 0% | 100% |
| First price, bidders bid full value | +81.0% | 0 | 0% | 100% |
| First price, bidders learn to shade | +2.6% | 107.4 | 1.7% | 50% |

Per seed, naive first price took 80.1 to 81.5% more than VCG, and learned
shading landed between -2.1% and +3.3% of VCG revenue, with 1.6 to 2.0% of
total value lost. Each auction campaign runs an epsilon-greedy bandit over
seven shading levels (40% to 100% of value), choosing a level every 150
auctions and scoring it by its own surplus. The engine never sees true
values, only shaded bids, which is why a winner's true value is recovered
as its bid divided by its shade.

The pattern is the one auction theory predicts: once bidders adapt, first
price and second price raise similar revenue, so the switch to first price
mostly moves the work of pricing from the exchange to the bidders. The cost
here was a little allocative efficiency, because bidders who shade by
different amounts sometimes reorder who wins.

## Linear or deep?

![calibration](figures/ranking_calibration.png)

`python/analysis/ranking_models.py` draws 400,000 training and 100,000 test
impressions from the simulated world and compares the production model with
a deep one:

- **FTRL**: the production FTRL-Proximal model over hashed feature crosses,
  one online pass, exactly as it learns while serving.
- **DCN-v2**: a deep and cross network in PyTorch (field embeddings, a bag of
  segment embeddings, two full-rank cross layers, a 64-32 MLP), trained with
  Adam and early stopping on a 10% validation split.

| Model | AUC | Normalized entropy | Calibration error | Corr. with true rate | Offline A/B, % of oracle value |
|-------|----:|-------------------:|------------------:|---------------------:|-------------------------------:|
| Oracle (true rates) | 0.768 | 0.898 | 0.0006 | 1.000 | 100% |
| FTRL | 0.746 | 0.917 | 0.0016 | 0.879 | 94.4% |
| FTRL + DCN, averaged in logit space | 0.738 | 0.923 | 0.0012 | 0.821 | 90.6% |
| DCN-v2 | 0.718 | 0.938 | 0.0013 | 0.700 | 82.1% |
| Random choice | | | | | 26.3% |

The offline A/B runs the same 20,000 single-slot auctions (15 random CPC and
CPA bidders each) with each model ranking by bid x predicted response, and
scores every choice with the true response rate, which the simulation knows.

The linear model won, and trained 27 times faster (0.6 s against 16 s). The
reason is the data: the world is built from additive effects over the same
crosses FTRL is given, so a linear model with the right crosses is close to
the true model, and there are only about 10,000 positive outcomes for a
network to learn embeddings from. A larger network (16 dimensions, six
epochs) overfit badly, with normalized entropy above 1, worse than always
predicting the average; early stopping at epoch 4 was the fix. The deep
model's calibration was slightly better, but ranking is what moves auction
value. With unknown or higher-order interactions and far more data, the
result would likely flip; this is the case for keeping a strong crossed
linear baseline and making a deep model earn its place.

## Did the ads cause the conversions?

![incrementality](figures/incrementality.png)

Every campaign holds out a share of households, picked by hashing the
household with the campaign. When a held-out household's best pod includes
the campaign, the engine hands that bucket to its runner-up, solves again and
logs a ghost: the spot that would have run. Ghosts count against frequency
caps as if they had run, so both groups face the same caps. Lift is then
`1 - (ghost conversion rate / exposed conversion rate)`, on exactly the
viewers the campaign would have reached, with a 95% interval from the delta
method on the log of the ratio.

In the simulated world part of every conversion is organic, and each campaign
has a hidden share (15% to 75%) that its ads really cause, so every estimate
can be checked. `python/analysis/incrementality.py` plays 80,000 breaks per
run through the real engine at each holdout size, three seeds:

| Holdout | Revenue vs none | Campaigns scored | Lift detected (interval above 0) | Median 95% half-width | Interval holds the truth |
|--------:|----------------:|-----------------:|---------------------------------:|----------------------:|-------------------------:|
| 2%  | +0.2% | 26 | 1  | 154 pts | 96% |
| 5%  | +0.1% | 33 | 3  | 78 pts  | 97% |
| 10% | -1.4% | 37 | 8  | 53 pts  | 92% |
| 20% | -6.6% | 40 | 19 | 38 pts  | 98% |

The intervals are honest (92% to 98% coverage for a 95% interval) but wide:
lift is a ratio of two small conversion rates, and the holdout side has few
conversions. Precision improves with the square root of the holdout size,
while the revenue cost grows faster than linearly once the runner-ups run
thin, so beyond about 10% a longer measurement window is the cheaper way to
precision. Small holdouts cost nothing measurable here because the runner-up
is usually close in value.

Last-touch attribution, which credits every conversion after an ad to that
ad, gave the ads 2.6 times the conversions they caused: only 39% would not
have happened anyway. A model trained on attributed conversions, which is
what the ranking model learns from, values ads by that inflated number; a
holdout is the only way to see the gap.

## Limits

- The prefetch bidder is a capacity model, not a market: no price response
  to load. The shading experiment uses independent bandits, not bidders
  that model each other.
- Bundles are treated as free if unused. Real deals can carry commitments.
- Viewers are drawn from a fixed pool with random segments; real audiences
  are more clustered, which would make cohorts larger and waste lower.

## Reproduce

```sh
cmake -S . -B build-py -G Ninja -DCMAKE_BUILD_TYPE=Release -DBS_PYTHON=ON \
  -Dpybind11_DIR=$(venv/bin/python -m pybind11 --cmakedir)
ninja -C build-py _breakstorm
cd python && ../venv/bin/python analysis/prefetch_sizing.py   # about 5 minutes on 2 cores
```
