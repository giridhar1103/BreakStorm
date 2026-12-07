#!/usr/bin/env python3
"""Pooling prefetch across cohorts, and planning again just before the break.

The per-cohort buy rounds every small cohort up and trusts a 400-viewer
replay sample to split the buy between about a hundred cohorts, so about 30%
of bundles go unused. Here the buy is split instead into
  * per-cohort bundles for cohorts the replay saw often enough (the base
    forecast, rounded down), and
  * one shared pool of untargeted bundles, holding the rest plus the whole
    safety margin, usable by any viewer whose cohort ran out.
Untargeted demand pays less (the demand simulator adds 8% per audience
segment), so pooling trades a little revenue for much less waste and fewer
live calls. Re-planning 5 seconds before the break with the latest audience
report and a second replay sample is tested on top.

Bidders are capped at 25,000 calls per second, so missed prefetch cannot be
made up live. Two games each, real engine.

    cd python && ../venv/bin/python analysis/prefetch_pooling.py
"""
import json
import os
import statistics
import sys
from concurrent.futures import ProcessPoolExecutor

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.dirname(HERE))

from breakstorm import Catalog  # noqa: E402
from breakstorm.forecast import synthetic_game  # noqa: E402
from breakstorm.sim import Settings, simulate_event  # noqa: E402

CATALOG = os.path.join(ROOT, "data/catalog_live.json")
GAMES = [1, 2]
INK, MUTED, ACCENT, GREEN, WARN, LINE = "#0c111d", "#5f6675", "#4762d6", "#2e8b6a", "#c98a1b", "#d8d2c4"

POLICIES = [
    ("per_cohort", "Per cohort, 1.25x (before)", {}),
    ("per_cohort_replan", "Per cohort, 85% early + re-plan", {"replan_s": 5, "first_share": 0.85}),
    ("pool_all_cohorts", "Pool the margin, 1.25x", {"pool": True}),
    ("pool_sup10", "Pool small cohorts too, 1.1x", {"pool": True, "min_support": 10, "safety": 1.1}),
    ("pool_sup10_replan", "Pool small cohorts, 1.1x, 85% early + re-plan", {"pool": True, "min_support": 10, "safety": 1.1,
                                                                         "replan_s": 5, "first_share": 0.85}),
    ("pool_sup20", "Pool most cohorts, 1.05x", {"pool": True, "min_support": 20, "safety": 1.05}),
]


def run(job):
    key, kw, game = job
    cat = Catalog.from_file(CATALOG)
    r = simulate_event(cat, synthetic_game(seed=game), Settings(scale=800, bidder_calls_per_s=25_000, **kw))
    return key, {k: r[k] for k in ("paid_fill_pct", "waste_pct", "revenue_per_1k_pods", "live_calls", "bought", "pool_hits")}


def main():
    jobs = [(key, kw, g) for key, _, kw in POLICIES for g in GAMES]
    with ProcessPoolExecutor(2) as ex:
        results = list(ex.map(run, jobs))
    rows = []
    base = None
    for key, label, kw in POLICIES:
        rs = [r for k, r in results if k == key]
        row = {"key": key, "label": label, "settings": kw,
               **{m: statistics.median(r[m] for r in rs) for m in rs[0]}}
        if base is None:
            base = row
        row["revenue_vs_before_pct"] = 100 * (row["revenue_per_1k_pods"] / base["revenue_per_1k_pods"] - 1)
        rows.append(row)
        print(f"{label:48s} fill {row['paid_fill_pct']:5.1f}%  unused {row['waste_pct']:5.1f}%  "
              f"revenue {row['revenue_vs_before_pct']:+5.1f}%  live calls {row['live_calls']:6.0f}  pool hits {row['pool_hits']:6.0f}")
    out = {"games": len(GAMES), "bidder_calls_per_s": 25_000, "policies": rows}
    json.dump(out, open(os.path.join(ROOT, "docs/prefetch_pooling.json"), "w"), indent=1)
    json.dump(out, open(os.path.join(ROOT, "console/public/pooling.json"), "w"))

    fig, ax = plt.subplots(figsize=(6.4, 3.6))
    for r in rows:
        color = MUTED if r["key"].startswith("per_cohort") else (GREEN if r["key"] == "pool_sup10" else ACCENT)
        ax.scatter(r["waste_pct"], r["revenue_vs_before_pct"], s=40, color=color, zorder=3)
        ax.annotate(r["label"], (r["waste_pct"], r["revenue_vs_before_pct"]), fontsize=7.5, color=INK,
                    xytext=(6, -3), textcoords="offset points")
    ax.set_title("Unused bundles against revenue, same 97.9% fill", loc="left", fontsize=11, color=INK)
    ax.set_xlabel("bundles bought but unused (%)", color=MUTED)
    ax.set_ylabel("revenue vs per-cohort buy (%)", color=MUTED)
    ax.set_xlim(0, max(r["waste_pct"] for r in rows) * 1.6)
    ax.grid(color=LINE, linewidth=0.6)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    fig.tight_layout()
    fig.savefig(os.path.join(ROOT, "docs/figures/prefetch_pooling.png"), dpi=150)
    plt.close(fig)


if __name__ == "__main__":
    main()
