#!/usr/bin/env python3
"""How much should prefetch buy, and how much does the forecast matter?

Runs whole simulated games through the real engine and writes figures to
docs/figures plus the raw numbers to docs/prefetch_sizing.json.

    cd python && ../venv/bin/python analysis/prefetch_sizing.py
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
from breakstorm.forecast import backtest, synthetic_game  # noqa: E402
from breakstorm.sim import Settings, simulate_event  # noqa: E402

CATALOG = os.path.join(ROOT, "data/catalog_live.json")
FIG = os.path.join(ROOT, "docs/figures")
SEEDS = [1, 2]
SCALE = 800
TIGHT = 25_000  # bidder calls per second: short enough that missed prefetch cannot be made up live

INK, MUTED, ACCENT, GREEN, LINE = "#0c111d", "#5f6675", "#4762d6", "#2e8b6a", "#d8d2c4"


def run(kw):
    cat = Catalog.from_file(CATALOG)
    game = synthetic_game(seed=kw.pop("game"))
    r = simulate_event(cat, game, Settings(scale=SCALE, **kw))
    r.pop("breaks")
    return r


def med(rows, key):
    return statistics.median(r[key] for r in rows)


def style(ax, title, xlabel, ylabel):
    ax.set_title(title, loc="left", fontsize=11, color=INK)
    ax.set_xlabel(xlabel, color=MUTED)
    ax.set_ylabel(ylabel, color=MUTED)
    ax.grid(color=LINE, linewidth=0.6)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    ax.tick_params(colors=MUTED)


def plot_capacity(crows):
    fig, ax = plt.subplots(figsize=(6.4, 3.4))
    for pf, color, label in ((False, MUTED, "live calls only"), (True, GREEN, "prefetch")):
        pts = [r for r in crows if r["prefetch"] == pf]
        ax.plot([r["capacity"] / 1000 for r in pts], [r["paid_fill_pct"] for r in pts], marker="o", color=color,
                label=label)
    ax.set_xscale("log")
    ticks = sorted({r["capacity"] / 1000 for r in crows})
    ax.set_xticks(ticks)
    ax.set_xticklabels([f"{t:g}" for t in ticks])
    ax.minorticks_off()
    style(ax, "How much bidder capacity each approach needs", "bidder capacity, thousand calls per second",
          "paid share of break time, %")
    ax.legend(frameon=False, fontsize=9)
    fig.tight_layout()
    fig.savefig(os.path.join(FIG, "capacity.png"), dpi=150)
    plt.close(fig)


def main():
    os.makedirs(FIG, exist_ok=True)
    if "--plot-only" in sys.argv:
        plot_capacity(json.load(open(os.path.join(ROOT, "docs/prefetch_sizing.json")))["capacity"])
        return
    jobs = {}
    safeties = [0.6, 0.7, 0.8, 0.9, 1.0, 1.1, 1.2, 1.3, 1.4, 1.6]
    for sf in safeties:
        for g in SEEDS:
            jobs[("safety", sf, g)] = dict(game=g, safety=sf, seed=g, bidder_calls_per_s=TIGHT)
    for method in ("oracle", "holt", "last"):
        for lead in (60.0, 300.0):
            for g in SEEDS:
                jobs[("forecast", method, lead, g)] = dict(game=g, forecast=method, lead_s=lead, seed=g,
                                                           bidder_calls_per_s=TIGHT)
    caps = [25_000, 50_000, 100_000, 200_000, 400_000]
    for cap in caps:
        for pf in (False, True):
            for g in SEEDS:
                jobs[("capacity", cap, pf, g)] = dict(game=g, prefetch=pf, bidder_calls_per_s=cap, seed=g)

    keys = list(jobs)
    with ProcessPoolExecutor(max_workers=2) as ex:
        results = dict(zip(keys, ex.map(run, [dict(jobs[k]) for k in keys])))

    out = {"scale": SCALE, "seeds": SEEDS, "tight_capacity": TIGHT}

    # 1. Safety margin.
    rows = [{"safety": sf, "paid_fill_pct": med([results[("safety", sf, g)] for g in SEEDS], "paid_fill_pct"),
             "waste_pct": med([results[("safety", sf, g)] for g in SEEDS], "waste_pct"),
             "revenue_per_1k_pods": med([results[("safety", sf, g)] for g in SEEDS], "revenue_per_1k_pods")}
            for sf in safeties]
    out["safety"] = rows
    fig, ax = plt.subplots(figsize=(6.4, 3.6))
    ax.plot([r["safety"] for r in rows], [r["paid_fill_pct"] for r in rows], color=GREEN, marker="o", label="paid fill")
    ax2 = ax.twinx()
    ax2.plot([r["safety"] for r in rows], [r["waste_pct"] for r in rows], color=MUTED, marker="s",
             linestyle="--", label="bundles unused")
    style(ax, "Buying margin with short bidder capacity", "safety margin on the forecast",
          "paid share of break time, %")
    ax2.set_ylabel("prefetched bundles unused, %", color=MUTED)
    ax2.tick_params(colors=MUTED)
    ax2.spines["top"].set_visible(False)
    fig.legend(loc="lower right", bbox_to_anchor=(0.88, 0.2), frameon=False, fontsize=9)
    fig.tight_layout()
    fig.savefig(os.path.join(FIG, "safety_margin.png"), dpi=150)
    plt.close(fig)

    # 2. Forecast method.
    frows = []
    for method in ("oracle", "holt", "last"):
        for lead in (60.0, 300.0):
            rs = [results[("forecast", method, lead, g)] for g in SEEDS]
            frows.append({"method": method, "lead_s": lead, "paid_fill_pct": med(rs, "paid_fill_pct"),
                          "waste_pct": med(rs, "waste_pct"), "live_calls": med(rs, "live_calls")})
    out["forecast"] = frows
    bt = {lead: [backtest(synthetic_game(seed=s), lead) for s in range(8)] for lead in (10, 60, 300, 900)}
    out["backtest"] = [{"lead_s": lead, "mape_pct": 100 * statistics.mean(b["mape"] for b in v),
                        "coverage_pct": 100 * statistics.mean(b["coverage"] for b in v)} for lead, v in bt.items()]

    # Forecast figure: one game's audience with forecasts at 5 minutes out.
    game = synthetic_game(seed=1)
    b5 = backtest(game, 300)
    fig, ax = plt.subplots(figsize=(6.4, 3.4))
    ax.plot(game.t / 60, game.streams / 1e6, color=MUTED, linewidth=1, label="concurrent streams")
    xs = [r["break_s"] / 60 for r in b5["rows"]]
    ax.errorbar(xs, [r["forecast"] / 1e6 for r in b5["rows"]],
                yerr=[[(r["forecast"] - r["lo"]) / 1e6 for r in b5["rows"]],
                      [(r["hi"] - r["forecast"]) / 1e6 for r in b5["rows"]]],
                fmt="o", color=ACCENT, ms=4, capsize=2, label="forecast 5 min before each break")
    style(ax, "Audience forecast for each break", "minutes since stream opened", "millions of streams")
    ax.legend(frameon=False, fontsize=9, loc="lower center")
    fig.tight_layout()
    fig.savefig(os.path.join(FIG, "forecast.png"), dpi=150)
    plt.close(fig)

    # 3. Bidder capacity.
    crows = []
    for cap in caps:
        for pf in (False, True):
            rs = [results[("capacity", cap, pf, g)] for g in SEEDS]
            crows.append({"capacity": cap, "prefetch": pf, "paid_fill_pct": med(rs, "paid_fill_pct"),
                          "revenue_per_1k_pods": med(rs, "revenue_per_1k_pods"), "live_calls": med(rs, "live_calls")})
    out["capacity"] = crows
    plot_capacity(crows)

    json.dump(out, open(os.path.join(ROOT, "docs/prefetch_sizing.json"), "w"), indent=1)
    print(json.dumps({k: v for k, v in out.items() if k != "seeds"}, indent=1))


if __name__ == "__main__":
    main()
