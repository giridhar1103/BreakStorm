#!/usr/bin/env python3
"""Second price against first price, with bidders that learn to shade.

Exchanges have mostly moved from second-price to first-price auctions. Under
VCG, bidding your true value is the best strategy. Under first price you pay
what you bid, so bidders shade their bids below value, and how much to shade
has become an ML problem of its own.

Three regimes on the real engine, same viewers, same campaigns:
  vcg            VCG prices, every bidder truthful
  first_naive    first price, bidders still bid their full value
  first_learned  first price, every auction campaign runs an epsilon-greedy
                 bandit over shading levels, rewarded by its own surplus

    cd python && ../venv/bin/python analysis/auction_format.py
"""
import json
import os
import statistics
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.dirname(HERE))

from breakstorm import Catalog, Engine  # noqa: E402

SEGMENTS = ["sports_fan", "nfl_fan", "auto_intender", "age_25_54", "hhi_100k_plus", "gamer", "streaming_heavy",
            "parents_young_kids", "frequent_traveler", "spanish_language", "foodie", "pet_owner", "deal_seeker"]
METROS = [501, 803, 602, 504, 623, 807, 511, 618, 506, 524]
SHADES = np.array([0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1.0])
EPOCH = 150      # auctions between shading decisions
EPOCHS = 200     # 30,000 auctions per regime
INK, MUTED, ACCENT, GREEN, WARN, LINE = "#0c111d", "#5f6675", "#4762d6", "#2e8b6a", "#c98a1b", "#d8d2c4"


def viewers(n, seed):
    rng = np.random.default_rng(seed)
    out = []
    for _ in range(n):
        k = int(rng.integers(0, 4))
        segs = [str(s) for s in rng.choice(SEGMENTS, size=k, replace=False)] if k else []
        out.append((segs, int(rng.choice(METROS))))
    return out


def run(regime, cat, auction_idx, seed=0):
    rng = np.random.default_rng(seed + 17)
    eng = Engine(cat, vcg=(regime == "vcg"))
    n = len(cat.campaigns)
    pos = {c: i for i, c in enumerate(auction_idx)}
    q = np.zeros((len(auction_idx), len(SHADES)))   # mean surplus per epoch, per arm
    pulls = np.zeros_like(q)
    arm = np.full(len(auction_idx), len(SHADES) - 1)  # start truthful
    shade_now = np.ones(n)
    reqs = viewers(EPOCH * EPOCHS, seed)
    timeline = []
    for e in range(EPOCHS):
        if regime == "first_learned":
            eps = max(0.05, 0.3 * (1 - e / (EPOCHS * 0.6)))
            explore = rng.random(len(auction_idx)) < eps
            greedy = np.argmax(np.where(pulls > 0, q, np.inf), axis=1)  # untried arms first
            arm = np.where(explore, rng.integers(0, len(SHADES), len(auction_idx)), greedy)
            for c, a in zip(auction_idx, arm):
                eng.set_shade(c, float(SHADES[a]))
                shade_now[c] = SHADES[a]
        surplus = np.zeros(len(auction_idx))
        revenue = welfare = 0.0
        filled = 0
        for segs, metro in reqs[e * EPOCH:(e + 1) * EPOCH]:
            d = eng.decide(segments=segs, metro=metro, pod_s=120, min_cpm_per_sec=0.3, commit=False)
            for s in d["slots"]:
                if s["source"] != "direct":
                    continue
                c = s["campaign_index"]
                price = s["cpm"]
                value = s["value_cpm"] / shade_now[c]  # what the impression is really worth to the advertiser
                revenue += price
                welfare += value
                filled += s["duration"]
                if c in pos:
                    surplus[pos[c]] += value - price
        if regime == "first_learned":
            k = np.arange(len(auction_idx))
            pulls[k, arm] += 1
            q[k, arm] += (surplus - q[k, arm]) / pulls[k, arm]
        timeline.append({
            "epoch": e,
            "revenue": revenue / EPOCH,
            "surplus": float(surplus.sum()) / EPOCH,
            "welfare": welfare / EPOCH,
            "fill_s": filled / EPOCH,
            "mean_shade": float(np.mean([shade_now[c] for c in auction_idx])),
        })
    tail = timeline[-40:]
    summary = {k: statistics.mean(t[k] for t in tail) for k in ("revenue", "surplus", "welfare", "fill_s", "mean_shade")}
    return {"regime": regime, "timeline": timeline, "summary": summary}


def main():
    cat = Catalog.from_file(os.path.join(ROOT, "data/catalog_demo.json"))
    auction_idx = [c["index"] for c in cat.campaigns if c["bid_type"] != "fixed"]
    regimes = ("vcg", "first_naive", "first_learned")
    seeds = (0, 1, 2)
    runs = {seed: {r: run(r, cat, auction_idx, seed) for r in regimes} for seed in seeds}
    for seed in seeds:  # compare to VCG within the same seed, then take medians
        v = runs[seed]["vcg"]["summary"]
        for r in regimes:
            s = runs[seed][r]["summary"]
            s["revenue_vs_vcg_pct"] = 100 * (s["revenue"] / v["revenue"] - 1)
            s["welfare_vs_vcg_pct"] = 100 * (s["welfare"] / v["welfare"] - 1)
    results = {}
    for r in regimes:
        keys = runs[0][r]["summary"].keys()
        med = {k: statistics.median(runs[seed][r]["summary"][k] for seed in seeds) for k in keys}
        per_seed = {k: [round(runs[seed][r]["summary"][k], 2) for seed in seeds] for k in ("revenue_vs_vcg_pct", "welfare_vs_vcg_pct")}
        results[r] = {"summary": {**med, "per_seed": per_seed}, "timeline": runs[0][r]["timeline"]}

    os.makedirs(os.path.join(ROOT, "docs/figures"), exist_ok=True)
    fig, ax = plt.subplots(figsize=(6.6, 3.5))
    styles = {"vcg": (ACCENT, "-", "VCG, truthful bidders"), "first_naive": (MUTED, "--", "first price, bidders bid full value"),
              "first_learned": (GREEN, "-", "first price, bidders learn to shade")}
    for r, (color, ls, label) in styles.items():
        tl = results[r]["timeline"]
        y = np.convolve([t["revenue"] for t in tl], np.ones(8) / 8, mode="valid")
        ax.plot(np.arange(len(y)) * EPOCH / 1000, y, color=color, linestyle=ls, label=label)
    ax.set_title("Revenue per break as bidders adapt", loc="left", fontsize=11, color=INK)
    ax.set_xlabel("thousand auctions", color=MUTED)
    ax.set_ylabel("revenue per break, CPM", color=MUTED)
    ax.grid(color=LINE, linewidth=0.6)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    ax.legend(frameon=False, fontsize=8.5)
    fig.tight_layout()
    fig.savefig(os.path.join(ROOT, "docs/figures/auction_format.png"), dpi=150)
    plt.close(fig)

    out = {"auctions_per_regime": EPOCH * EPOCHS, "seeds": len(seeds), "shades": SHADES.tolist(), "auction_campaigns": len(auction_idx),
           "regimes": {r: {"summary": x["summary"], "timeline": x["timeline"][::4]} for r, x in results.items()}}
    json.dump(out, open(os.path.join(ROOT, "docs/auction_format.json"), "w"), indent=1)
    json.dump(out, open(os.path.join(ROOT, "console/public/auction.json"), "w"))
    for r, x in results.items():
        s = x["summary"]
        print(f"{r:14s} revenue {s['revenue']:8.2f} ({s['revenue_vs_vcg_pct']:+6.1f}% vs vcg)  advertiser surplus {s['surplus']:7.2f}"
              f"  welfare {s['welfare']:8.2f} ({s['welfare_vs_vcg_pct']:+5.1f}%)  mean shade {s['mean_shade']:.2f}  per seed {s['per_seed']}")


if __name__ == "__main__":
    main()
