#!/usr/bin/env python3
"""How big should a holdout be, and how wrong is last-touch attribution?

Every campaign holds out a share of households (hashed on household and
campaign). When a held-out household's pod would have included the campaign,
the engine re-solves without it and logs a ghost: the spot that would have
run. Comparing conversion rates of exposed viewers with ghosted viewers
measures lift on exactly the people the campaign would have reached.

In the simulated world part of every conversion is organic: the viewer would
have converted anyway. Each campaign has a hidden incremental share, so every
estimate can be checked against the truth.

For each holdout size this script plays the same viewers through the real
engine (three seeds) and reports what the holdout costs in revenue, how
precise the per-campaign lift estimates are, how often the 95% interval holds
the true value, and how far last-touch attribution over-credits the ads.

    cd python && ../venv/bin/python analysis/incrementality.py
"""
import json
import math
import os
import sys
import time

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.dirname(HERE))

from breakstorm import Catalog, Engine, World  # noqa: E402
from breakstorm.sim import make_viewers  # noqa: E402

HOLDOUTS = [0.0, 0.02, 0.05, 0.1, 0.2]
SEEDS = [0, 1, 2]
VIEWERS, BREAKS = 20_000, int(os.environ.get("BREAKS", "80000"))
MIN_CONV = 30  # campaigns need this many exposed conversions to be scored
INK, MUTED, ACCENT, GREEN, WARN, LINE = "#0c111d", "#5f6675", "#4762d6", "#2e8b6a", "#c98a1b", "#d8d2c4"


def daypart_of(t):
    return (t // 3600) % 24 // 4


def run(cat, world, viewers, holdout, seed):
    rng = np.random.default_rng(1000 + seed)
    eng = Engine(cat, freq_capacity=100_000, holdout=holdout)
    n = len(cat.campaigns)
    exp_n, exp_c, gh_n, gh_c = (np.zeros(n) for _ in range(4))
    true_incr, true_tot = np.zeros(n), np.zeros(n)
    revenue = 0.0
    t = 1_765_000_000
    for b in range(BREAKS):
        v = viewers[int(rng.integers(0, len(viewers)))]
        t += 2
        dp = daypart_of(t)
        d = eng.decide(household=v.household, segments=v.segments, metro=v.metro, pod_s=120, now=t)
        revenue += d["cpm_total"] / 1000
        for s in d["slots"]:
            if s["source"] != "direct":
                continue
            c, cr = s["campaign_index"], s["creative_index"]
            org = world.organic_rate(cat, v.segments, v.metro, dp, False, c, cr)
            inc = world.incremental_rate(cat, v.segments, v.metro, dp, False, c, cr, s["exposures"], s["seq"])
            p = min(0.5, org + inc)
            exp_n[c] += 1
            exp_c[c] += rng.random() < p
            true_incr[c] += inc
            true_tot[c] += p
        for g in d["ghosts"]:
            c, cr = g["campaign_index"], g["creative_index"]
            gh_n[c] += 1
            gh_c[c] += rng.random() < world.organic_rate(cat, v.segments, v.metro, dp, False, c, cr)
    return dict(exp_n=exp_n, exp_c=exp_c, gh_n=gh_n, gh_c=gh_c, true_incr=true_incr, true_tot=true_tot, revenue=revenue)


def estimates(r):
    """Per-campaign lift with a 95% interval (delta method on the log ratio)."""
    out = []
    for c in range(len(r["exp_n"])):
        xt, nt, xc, nc = r["exp_c"][c], r["exp_n"][c], r["gh_c"][c], r["gh_n"][c]
        if xt < MIN_CONV or xc < 1 or nc < 1:
            continue
        pt, pc = xt / nt, xc / nc
        ratio = pc / pt
        se = math.sqrt((1 - pt) / xt + (1 - pc) / xc)
        out.append(dict(campaign=c, share=1 - ratio, lo=1 - ratio * math.exp(1.96 * se),
                        hi=1 - ratio * math.exp(-1.96 * se), truth=r["true_incr"][c] / r["true_tot"][c],
                        exposed=int(nt), ghosts=int(nc)))
    return out


def main():
    cat = Catalog.from_file(os.path.join(ROOT, "data/catalog_demo.json"))
    world = World(cat, 7)
    t0 = time.time()
    rows, example = [], None
    base_revenue = {}
    for h in HOLDOUTS:
        per_seed = []
        for seed in SEEDS:
            viewers = make_viewers(VIEWERS, np.random.default_rng(seed))
            r = run(cat, world, viewers, h, seed)
            if h == 0:
                base_revenue[seed] = r["revenue"]
            est = estimates(r) if h > 0 else []
            attributed = r["exp_c"].sum()
            true_incr = r["true_incr"].sum()
            covered = [e for e in est if e["lo"] <= e["truth"] <= e["hi"]]
            detect = [e for e in est if e["lo"] > 0]
            per_seed.append(dict(
                revenue_vs_none_pct=100 * (r["revenue"] / base_revenue[seed] - 1),
                ghost_share_pct=100 * r["gh_n"].sum() / max(1, r["gh_n"].sum() + r["exp_n"].sum()),
                campaigns_scored=len(est),
                coverage_pct=100 * len(covered) / len(est) if est else None,
                detected=len(detect),
                median_half_width=float(np.median([(e["hi"] - e["lo"]) / 2 for e in est])) if est else None,
                pooled_truth=float(true_incr / r["true_tot"].sum()),
                attribution_overcredit=float(attributed / true_incr) if true_incr else None,
            ))
            if h == 0.1 and seed == 0:
                example = est
        def med(k):
            vals = [p[k] for p in per_seed if p[k] is not None]
            return float(np.median(vals)) if vals else None
        row = {"holdout": h, **{k: med(k) for k in per_seed[0]}}
        rows.append(row)
        print(f"holdout {h:4.2f}  revenue {row['revenue_vs_none_pct']:+6.2f}%  ghosts {row['ghost_share_pct']:5.1f}%  "
              f"scored {row['campaigns_scored']:.0f}  detected {row['detected']:.0f}  "
              f"half-width {row['median_half_width'] or 0:.3f}  coverage {row['coverage_pct'] or 0:.0f}%  "
              f"[{time.time() - t0:.0f}s]")
    over = rows[0]["attribution_overcredit"]
    print(f"last-touch attribution credits the ads with {over:.2f}x the conversions they cause "
          f"(true incremental share {rows[0]['pooled_truth']:.1%})")

    out = {"viewers": VIEWERS, "breaks_per_run": BREAKS, "seeds": len(SEEDS), "min_conversions": MIN_CONV,
           "holdouts": rows, "example_holdout": 0.1, "example": example}
    json.dump(out, open(os.path.join(ROOT, "docs/incrementality.json"), "w"), indent=1)
    json.dump(out, open(os.path.join(ROOT, "console/public/lift.json"), "w"))

    fig, axes = plt.subplots(1, 2, figsize=(10, 3.8))
    ax = axes[0]
    ex = sorted(example, key=lambda e: e["truth"])
    xs = np.arange(len(ex))
    ax.errorbar(xs, [e["share"] for e in ex], yerr=[[e["share"] - e["lo"] for e in ex], [e["hi"] - e["share"] for e in ex]],
                fmt="o", ms=3.5, color=ACCENT, ecolor=LINE, elinewidth=1.5, capsize=0, label="holdout estimate, 95% interval")
    ax.scatter(xs, [e["truth"] for e in ex], marker="_", s=120, color=INK, label="true incremental share", zorder=3)
    ax.set_title("Measured lift against the truth, 10% holdout", loc="left", fontsize=11, color=INK)
    ax.set_xlabel("campaigns, by true lift", color=MUTED)
    ax.set_ylabel("share of conversions caused by the ad", color=MUTED)
    ax.set_xticks([])
    ax.legend(frameon=False, fontsize=8, loc="upper left")
    ax = axes[1]
    hs = [r["holdout"] * 100 for r in rows[1:]]
    ax.plot(hs, [r["median_half_width"] * 100 for r in rows[1:]], marker="o", color=ACCENT, label="median interval half-width (pts)")
    ax.plot(hs, [-r["revenue_vs_none_pct"] for r in rows[1:]], marker="o", color=WARN, linestyle="--", label="revenue given up (%)")
    ax.set_title("What a bigger holdout buys and costs", loc="left", fontsize=11, color=INK)
    ax.set_xlabel("households held out of each campaign (%)", color=MUTED)
    ax.legend(frameon=False, fontsize=8)
    for a in axes:
        a.grid(color=LINE, linewidth=0.6)
        for side in ("top", "right"):
            a.spines[side].set_visible(False)
    fig.tight_layout()
    fig.savefig(os.path.join(ROOT, "docs/figures/incrementality.png"), dpi=150)
    plt.close(fig)


if __name__ == "__main__":
    main()
