#!/usr/bin/env python3
"""Pack storm results into web/storm.json for the demo page.

    python3 tools/export_storm.py --timeline results/storm4 --summaries results/storm3 results/storm4 results/storm5
"""
import argparse
import json
import os
import statistics

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def series(arm_result):
    out = []
    for r in arm_result["load"]["timeline"]:
        pod = r["pod_s"] or 1
        done = r["done"] or 1
        out.append({
            "t": r["t"],
            "target": r["target"],
            "done": r["done"],
            "paid_pct": round(100.0 * r["paid_s"] / pod, 2),
            "p99_ms": round(r["p99_ms"], 1),
            "p50_ms": round(r["p50_ms"], 1),
            "late": r["late"],
            "rev_per_1k": round(1000.0 * r["revenue_micros"] / 1e6 / done, 2),
        })
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--timeline", default=os.path.join(ROOT, "results/storm4"))
    ap.add_argument("--summaries", nargs="+", default=[os.path.join(ROOT, f"results/storm{k}") for k in (3, 4, 5)])
    ap.add_argument("--out", default=os.path.join(ROOT, "console/public/storm.json"))
    args = ap.parse_args()

    live = json.load(open(os.path.join(args.timeline, "live_only.json")))
    pre = json.load(open(os.path.join(args.timeline, "prefetch.json")))
    sums = [json.load(open(os.path.join(d, "summary.json"))) for d in args.summaries]
    keys = ["paid_fill_pct", "revenue_per_1k_pods", "late_pods", "worst_p99_ms", "live_calls", "live_timeouts",
            "live_shed", "cache_hits"]
    median = {arm: {k: statistics.median(s[arm][k] for s in sums) for k in keys} for arm in ("live_only", "prefetch")}
    runs = {arm: {k: [s[arm][k] for s in sums] for k in ("paid_fill_pct", "late_pods")} for arm in ("live_only", "prefetch")}
    doc = {
        "storm_window": live["storm_window"],
        "announce_at": live["storm_window"][0] - 12,
        "plan": pre["plan"],
        "live_only": series(live),
        "prefetch": series(pre),
        "median": median,
        "runs": runs,
        "n_runs": len(sums),
    }
    json.dump(doc, open(args.out, "w"), separators=(",", ":"))
    print(f"wrote {args.out}")


if __name__ == "__main__":
    main()
