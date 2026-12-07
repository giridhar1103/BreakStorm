#!/usr/bin/env python3
"""Break storm experiment: same traffic, prefetch off vs on.

Starts bsdemand and breakstorm fresh for each arm, replays a break-storm
rate curve with bsload, and at the right moment posts the LEAP concurrent
streams report plus the break announcement. Samples /v1/state while it runs
and writes one JSON file per arm plus a side-by-side summary.

    python3 tools/storm.py --out results/storm
"""
import argparse
import json
import os
import subprocess
import sys
import threading
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")


def post(url, body):
    req = urllib.request.Request(url, data=json.dumps(body).encode(), headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=5) as r:
        return json.loads(r.read())


def get(url):
    with urllib.request.urlopen(url, timeout=5) as r:
        return json.loads(r.read())


def wait_ready(url, seconds=5):
    deadline = time.time() + seconds
    while time.time() < deadline:
        try:
            get(url)
            return
        except Exception:
            time.sleep(0.05)
    raise SystemExit(f"{url} did not come up")


ARMS = {
    "live_only": None,
    # The original plan: per-cohort buy at a 1.25 margin, no second look.
    "prefetch": {"prefetch_pool": False, "prefetch_replan_s": 0},
    # Pooled buy with a re-plan 5 seconds out.
    "pooled_replan": {"prefetch_pool": True, "prefetch_replan_s": 5},
    "pooled": {"prefetch_pool": True, "prefetch_replan_s": 0},
}


def run_arm(args, name, out_dir):
    prefetch = ARMS[name] is not None
    procs = []
    try:
        procs.append(subprocess.Popen(
            [f"{BUILD}/bsdemand", "--port", str(args.demand_port), "--workers", str(args.demand_workers),
             "--median-ms", str(args.demand_median_ms)],
            stderr=subprocess.DEVNULL))
        cmd = [f"{BUILD}/breakstorm", "--catalog", args.catalog, "--port", str(args.port), "--threads",
               str(args.threads), "--demand", f"127.0.0.1:{args.demand_port}", "--demand-timeout-ms",
               str(args.timeout_ms)]
        if not prefetch:
            cmd.append("--no-prefetch")
        procs.append(subprocess.Popen(cmd, stderr=subprocess.DEVNULL))
        base = f"http://127.0.0.1:{args.port}"
        wait_ready(base + "/healthz")
        if prefetch:
            post(base + "/v1/admin/config", {**ARMS[name], "prefetch_safety": args.safety})

        curve = json.load(open(args.curve))
        pts = curve["points"]
        storm_start = next(t for (t, r), (_, r2) in zip(pts, pts[1:]) if r2 > r * 2)
        storm_end = next(t for (t, r), (_, r2) in zip(pts[1:], pts[2:]) if r2 < r / 2)
        peak = max(r for _, r in pts)
        storm_pods = int(peak * (storm_end - storm_start))

        load_json = os.path.join(out_dir, f"{name}_load.json")
        load = subprocess.Popen(
            [f"{BUILD}/bsload", "--port", str(args.port), "--curve", args.curve, "--conns", str(args.conns),
             "--threads", "2", "--households", str(args.households), "--deadline-ms", str(args.deadline_ms),
             "--json", load_json],
            stderr=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        t0 = time.time() + 0.2  # bsload starts its clock after connecting

        samples = []
        stop = threading.Event()

        def sampler():
            while not stop.is_set():
                try:
                    s = get(base + "/v1/state")
                    s["t"] = round(time.time() - t0, 2)
                    samples.append(s)
                except Exception:
                    pass
                time.sleep(0.5)

        th = threading.Thread(target=sampler, daemon=True)
        th.start()

        # LEAP report and break notice, `lead` seconds before the storm.
        announce_at = storm_start - args.lead
        while time.time() - t0 < announce_at:
            time.sleep(0.05)
        post(base + "/v1/leap/concurrent-streams",
             {"event_id": args.event, "sstreams": int(storm_pods * 0.8), "cstreams": int(storm_pods * 0.2)})
        plan = None
        if prefetch:
            plan = post(base + "/v1/breaks", {"event_id": args.event, "starts_in_s": args.lead, "duration_s": 120})

        out, err = load.communicate()
        stop.set()
        th.join()
        final = get(base + "/v1/state")
        result = {
            "arm": name,
            "plan": plan,
            "load": json.load(open(load_json)),
            "final_state": final,
            "samples": samples,
            "storm_window": [storm_start, storm_end],
            "loadgen_stdout": out,
        }
        json.dump(result, open(os.path.join(out_dir, f"{name}.json"), "w"), indent=1)
        return result
    finally:
        for p in procs:
            p.terminate()
        for p in procs:
            p.wait()
        time.sleep(0.3)


def storm_slice(result):
    """What viewers got during the break, from bsload's per-second timeline
    (late answers count as a slate for the whole pod), plus the server's
    demand counters over the same window."""
    a, b = result["storm_window"]
    tl = [r for r in result["load"]["timeline"] if a < r["t"] <= b + 2]
    pod = sum(r["pod_s"] for r in tl) or 1
    pods = sum(r["done"] for r in tl) or 1
    s = result["samples"]
    before = max((x for x in s if x["t"] <= a), key=lambda x: x["t"], default=s[0])
    after = min((x for x in s if x["t"] >= b + 2), key=lambda x: x["t"], default=s[-1])
    return {
        "pods": int(pods),
        "paid_fill_pct": 100.0 * sum(r["paid_s"] for r in tl) / pod,
        "slate_pct": 100.0 * sum(r["slate_s"] for r in tl) / pod,
        "late_pods": sum(r["late"] for r in tl),
        "revenue_per_1k_pods": 1000.0 * sum(r["revenue_micros"] for r in tl) / 1e6 / pods,
        "worst_p99_ms": max((r["p99_ms"] for r in tl), default=0),
        "live_calls": after["live_calls"] - before["live_calls"],
        "live_timeouts": after["live_timeouts"] - before["live_timeouts"],
        "live_failures": after["live_failures"] - before["live_failures"],
        "live_shed": after.get("live_shed", 0) - before.get("live_shed", 0),
        "cache_hits": after["cache_hits"] - before["cache_hits"],
        "pool_hits": after.get("pool_hits", 0) - before.get("pool_hits", 0),
        "bundles_bought": result["final_state"].get("prefetch_bundles", 0),
        "bundles_unused": result["final_state"].get("cache_bundles", 0),
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--catalog", default=os.path.join(ROOT, "data/catalog_live.json"))
    ap.add_argument("--curve", default=os.path.join(ROOT, "data/curves/break_storm.json"))
    ap.add_argument("--out", default=os.path.join(ROOT, "results/storm"))
    ap.add_argument("--port", type=int, default=8140)
    ap.add_argument("--demand-port", type=int, default=8150)
    ap.add_argument("--threads", type=int, default=2)
    ap.add_argument("--conns", type=int, default=600)
    ap.add_argument("--households", type=int, default=6000)
    ap.add_argument("--demand-workers", type=int, default=24)
    ap.add_argument("--demand-median-ms", type=float, default=35)
    ap.add_argument("--timeout-ms", type=int, default=120)
    ap.add_argument("--lead", type=float, default=12)
    ap.add_argument("--deadline-ms", type=float, default=500)
    ap.add_argument("--event", default="evt-nfl-sun-late")
    ap.add_argument("--safety", type=float, default=1.25)
    ap.add_argument("--arms", default="live_only,prefetch,pooled_replan")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    rows = {}
    arms = args.arms.split(",")
    for name in arms:
        print(f"running {name} ...", file=sys.stderr)
        rows[name] = storm_slice(run_arm(args, name, args.out))

    keys = ["pods", "paid_fill_pct", "slate_pct", "late_pods", "revenue_per_1k_pods", "worst_p99_ms", "live_calls",
            "live_timeouts", "live_failures", "live_shed", "cache_hits", "pool_hits", "bundles_bought", "bundles_unused"]
    print(f"\n{'during the break':<22}" + "".join(f"{a:>15}" for a in arms))
    for k in keys:
        vals = [rows[a].get(k, 0) for a in arms]
        fmt = (lambda v: f"{v:.2f}") if isinstance(vals[0], float) else str
        print(f"{k:<22}" + "".join(f"{fmt(v):>15}" for v in vals))
    json.dump(rows, open(os.path.join(args.out, "summary.json"), "w"), indent=1)


if __name__ == "__main__":
    main()
