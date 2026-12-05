#!/usr/bin/env python3
"""Keep a live game running against a BreakStorm server, forever.

Steady viewers ask for breaks all the time. Every couple of minutes the game
cuts to commercial: the showrunner posts a LEAP concurrent-streams report,
announces the break 15 seconds ahead (so prefetch can buy), then everyone
asks at once for a few seconds. This is what keeps the public console moving.

    python3 tools/showrunner.py --server http://127.0.0.1:8045 --bsload build/bsload
"""
import argparse
import json
import math
import random
import subprocess
import sys
import time
import urllib.request

EVENT = "evt-nfl-sun-late"


def post(base, path, body):
    req = urllib.request.Request(base + path, data=json.dumps(body).encode(), headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return json.loads(r.read())
    except Exception as e:  # keep the show going whatever happens
        return {"error": str(e)}


def load(bsload, port, rate, seconds, households):
    cmd = [bsload, "--port", str(port), "--rate", str(rate), "--duration", str(seconds), "--conns", "48",
           "--threads", "1", "--households", str(households), "--event", EVENT]
    subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=seconds + 30)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", default="http://127.0.0.1:8045")
    ap.add_argument("--bsload", default="build/bsload")
    ap.add_argument("--base-rate", type=float, default=40)
    ap.add_argument("--surge-rate", type=float, default=350)
    ap.add_argument("--surge-s", type=float, default=6)
    ap.add_argument("--cycle-s", type=float, default=120)
    ap.add_argument("--households", type=int, default=6000)
    args = ap.parse_args()
    port = int(args.server.rsplit(":", 1)[1])
    t0 = time.time()
    cycle = 0
    while True:
        cycle += 1
        # The report has to match the simulated audience: prefetch sizes its buy
        # from it. The surge is the audience hitting the break, so report about
        # that many streams, drifting like a game with a little noise.
        minutes = (time.time() - t0) / 60
        audience = args.surge_rate * args.surge_s * (0.9 + 0.1 * math.sin(minutes / 9) + random.uniform(-0.03, 0.03))
        quiet = max(10.0, args.cycle_s - args.surge_s - 15)
        load(args.bsload, port, args.base_rate, quiet, args.households)
        post(args.server, "/v1/leap/concurrent-streams",
             {"event_id": EVENT, "sstreams": int(audience * 0.8), "cstreams": int(audience * 0.2)})
        plan = post(args.server, "/v1/breaks", {"event_id": EVENT, "starts_in_s": 15, "duration_s": 120})
        print(f"cycle {cycle}: audience {audience:,.0f}, plan {plan}", file=sys.stderr, flush=True)
        load(args.bsload, port, args.base_rate, 15, args.households)
        load(args.bsload, port, args.surge_rate, args.surge_s, args.households)


if __name__ == "__main__":
    main()
