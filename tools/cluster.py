#!/usr/bin/env python3
"""Two engines behind a load balancer: do frequency caps still hold?

Starts one or two breakstorm nodes (direct-sold only; add --demand for
programmatic calls too) and a local nginx
round-robin load balancer in front of them, then drives the same steady
traffic through it with bsload, which logs every direct-sold spot each
household received. Every campaign in the catalog caps at one exposure per
household per hour, so within a run any household that saw a campaign twice
is a cap violation.

Arms:
  single      one node, two threads
  two_nosync  two nodes, one thread each, half the budgets each, no sharing
  two_sync    the same, plus exposure replication between the nodes

    python3 tools/cluster.py --out results/cluster
"""
import argparse
import collections
import json
import os
import subprocess
import sys
import tempfile
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
TOKEN = "local-test-token"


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


NGINX_CONF = """
worker_processes 1;
error_log {dir}/error.log warn;
pid {dir}/nginx.pid;
events {{ worker_connections 4096; }}
http {{
  access_log off;
  upstream engines {{
{servers}
    keepalive 64;
  }}
  server {{
    listen 127.0.0.1:{port};
    location / {{
      proxy_pass http://engines;
      proxy_http_version 1.1;
      proxy_set_header Connection "";
    }}
  }}
}}
"""


def run_arm(args, arm, out_dir):
    tmp = tempfile.mkdtemp(prefix="bs-cluster-")
    procs = []
    nodes = [args.port + 1] if arm == "single" else [args.port + 1, args.port + 2]
    try:
        if args.demand:
            procs.append(subprocess.Popen([f"{BUILD}/bsdemand", "--port", str(args.demand_port)], stderr=subprocess.DEVNULL))
        for i, port in enumerate(nodes):
            cmd = [f"{BUILD}/breakstorm", "--catalog", args.catalog, "--port", str(port), "--threads",
                   "2" if arm == "single" else "1", "--node", "ab"[i]]
            if args.demand:
                cmd += ["--demand", f"127.0.0.1:{args.demand_port}"]
            if arm != "single":
                cmd += ["--budget-share", "0.5"]
            if arm == "two_sync":
                peer = nodes[1 - i]
                cmd += ["--peer", f"127.0.0.1:{peer}", "--cluster-token", TOKEN, "--replicate-ms", str(args.replicate_ms)]
            procs.append(subprocess.Popen(cmd, stderr=subprocess.DEVNULL))
        for port in nodes:
            wait_ready(f"http://127.0.0.1:{port}/healthz")
        servers = "\n".join(f"    server 127.0.0.1:{p};" for p in nodes)
        conf = os.path.join(tmp, "nginx.conf")
        open(conf, "w").write(NGINX_CONF.format(dir=tmp, servers=servers, port=args.port))
        procs.append(subprocess.Popen(["nginx", "-p", tmp, "-c", conf, "-g", "daemon off;"], stderr=subprocess.DEVNULL))
        wait_ready(f"http://127.0.0.1:{args.port}/healthz")

        dump = os.path.join(out_dir, f"{arm}_spots.txt")
        load_json = os.path.join(out_dir, f"{arm}_load.json")
        subprocess.run([f"{BUILD}/bsload", "--port", str(args.port), "--rate", str(args.rate), "--duration",
                        str(args.duration), "--conns", str(args.conns), "--threads", "1", "--households",
                        str(args.households), "--dump", dump, "--json", load_json],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
        time.sleep(0.2)
        states = [get(f"http://127.0.0.1:{p}/v1/state") for p in nodes]
    finally:
        for p in reversed(procs):
            p.terminate()
        for p in procs:
            p.wait()
        time.sleep(0.3)

    seen = collections.Counter()
    spots = 0
    for line in open(dump):
        _, hh, campaign, _ = line.split()
        seen[(hh, campaign)] += 1
        spots += 1
    violations = sum(n - 1 for n in seen.values() if n > 1)
    load = json.load(open(load_json))
    return {
        "arm": arm,
        "nodes": len(nodes),
        "requests": load.get("ok", 0),
        "direct_spots": spots,
        "cap_violations": violations,
        "violation_pct": 100.0 * violations / max(1, spots),
        "households_over_cap": sum(1 for n in seen.values() if n > 1),
        "p99_ms": load.get("latency_ms", {}).get("p99"),
        "sent": load.get("sent", 0),
        "replicated_out": sum(s.get("replicated_out", 0) for s in states),
        "replication_failures": sum(s.get("replication_failures", 0) for s in states),
        "replication_lag_p50_ms": max(s.get("replication_lag_p50_ms", 0) for s in states),
        "replication_lag_p99_ms": max(s.get("replication_lag_p99_ms", 0) for s in states),
        "per_node_pods": [s["pods"] for s in states],
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--catalog", default=os.path.join(ROOT, "data/catalog_live.json"))
    ap.add_argument("--out", default=os.path.join(ROOT, "results/cluster"))
    ap.add_argument("--port", type=int, default=8340)
    ap.add_argument("--demand-port", type=int, default=8350)
    ap.add_argument("--rate", type=float, default=1500)
    ap.add_argument("--duration", type=float, default=40)
    ap.add_argument("--conns", type=int, default=64)
    ap.add_argument("--households", type=int, default=5000)
    ap.add_argument("--replicate-ms", type=int, default=10)
    ap.add_argument("--arms", default="single,two_nosync,two_sync")
    ap.add_argument("--demand", action="store_true", help="also call the demand simulator (caps do not depend on it)")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    rows = []
    for arm in args.arms.split(","):
        print(f"running {arm} ...", file=sys.stderr)
        rows.append(run_arm(args, arm, args.out))
        r = rows[-1]
        print(f"{arm:11s} requests {r['requests']:6d}  spots {r['direct_spots']:6d}  violations {r['cap_violations']:5d} "
              f"({r['violation_pct']:.3f}%)  p99 {r['p99_ms']} ms  per node {r['per_node_pods']}  "
              f"lag p50/p99 {r['replication_lag_p50_ms']:.2f}/{r['replication_lag_p99_ms']:.2f} ms", file=sys.stderr)
    json.dump({"settings": vars(args), "arms": rows}, open(os.path.join(args.out, "summary.json"), "w"), indent=1)


if __name__ == "__main__":
    main()
