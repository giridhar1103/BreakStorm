#!/usr/bin/env python3
"""Record a real agent session for the console's Agent ops page.

Starts a throwaway BreakStorm server and bidder, sends some traffic, then
drives the bsops MCP server over stdio the way an agent would, with a person
approving through the bsops command in between. Writes the transcript and
the audit log to console/public/agent.json.

    venv/bin/python tools/record_agent_session.py
"""
import asyncio
import json
import os
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

from mcp import ClientSession
from mcp.client.stdio import StdioServerParameters, stdio_client

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
AGENT = os.path.join(ROOT, "agent")
OUT = os.path.join(ROOT, "console", "public", "agent.json")


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def main():
    port, dport = free_port(), free_port()
    home = tempfile.mkdtemp(prefix="bsops-")
    procs = [
        subprocess.Popen([f"{ROOT}/build/bsdemand", "--port", str(dport)], stderr=subprocess.DEVNULL),
        subprocess.Popen([f"{ROOT}/build/breakstorm", "--catalog", f"{ROOT}/data/catalog_demo.json", "--port", str(port),
                          "--demand", f"127.0.0.1:{dport}", "--simulate-outcomes"], stderr=subprocess.DEVNULL),
    ]
    url = f"http://127.0.0.1:{port}"
    try:
        for _ in range(100):
            try:
                urllib.request.urlopen(url + "/healthz", timeout=1)
                break
            except Exception:
                time.sleep(0.05)
        body = json.load(open(f"{ROOT}/examples/pod_request.json"))
        segs = ["gamer", "pet_owner", "foodie", "renter", "sports_fan", "deal_seeker", "news_junkie", "age_55_plus"]
        metros = ["501", "803", "602", "504", "623", "807"]
        for i in range(900):
            body["user"]["id"] = f"hh-{i % 300}"  # three breaks per household, so caps start to bite
            body["user"]["data"] = [{"segment": [{"id": segs[(i * 7 + k) % len(segs)]} for k in range(i % 3)]}]
            body["device"]["geo"]["metro"] = metros[i % len(metros)]
            urllib.request.urlopen(urllib.request.Request(url + "/v1/pod?format=json", data=json.dumps(body).encode()))
        urllib.request.urlopen(urllib.request.Request(
            url + "/v1/leap/concurrent-streams",
            data=b'{"event_id":"evt-nfl-sun-late","sstreams":180000,"cstreams":42000}'))
        transcript = asyncio.run(session(url, home))
    finally:
        for p in procs:
            p.terminate()
            p.wait()
    audit = [json.loads(x) for x in open(os.path.join(home, "audit.jsonl")).read().splitlines()]
    t0 = audit[0]["ts"] if audit else time.time()
    for a in audit:
        a["t"] = round(a.pop("ts") - t0, 2)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    json.dump({"recorded": time.strftime("%Y-%m-%d"), "transcript": transcript, "audit": audit}, open(OUT, "w"), indent=1)
    print(f"wrote {OUT}: {len(transcript)} steps, {len(audit)} audit entries")


def cli(home, *args):
    env = {**os.environ, "BSOPS_HOME": home}
    r = subprocess.run([sys.executable, "-m", "bsops", *args], cwd=AGENT, env=env, capture_output=True, text=True)
    return (r.stdout or r.stderr).strip()


async def session(url, home):
    steps = []
    params = StdioServerParameters(command=sys.executable, args=["-m", "bsops.server"], cwd=AGENT,
                                   env={**os.environ, "BREAKSTORM_URL": url, "BSOPS_HOME": home})
    async with stdio_client(params) as (r, w):
        async with ClientSession(r, w) as s:
            await s.initialize()
            tools = (await s.list_tools()).tools
            steps.append({"actor": "agent", "kind": "list_tools", "tools": [
                {"name": t.name, "read_only": bool(t.annotations and t.annotations.read_only_hint),
                 "destructive": bool(t.annotations and t.annotations.destructive_hint),
                 "description": (t.description or "").split("\n")[0]} for t in tools]})

            async def call(name, args, note):
                res = await s.call_tool(name, args)
                text = res.content[0].text if res.content else ""
                try:
                    out = res.structured_content if res.structured_content is not None else json.loads(text)
                except ValueError:
                    out = text
                steps.append({"actor": "agent", "kind": "call", "tool": name, "args": args, "error": bool(res.is_error),
                              "result": out, "note": note})
                return out

            await call("get_state", {}, "Check how the engine is doing before touching anything.")
            await call("get_config", {}, "Read the live knobs and their version.")
            await call("plan_break", {"event_id": "evt-nfl-sun-late", "starts_in_s": 45},
                       "Dry run: what would prefetch buy for a break in 45 seconds?")
            await call("propose_config_change", {"reason": "bidders look slow, try a much bigger buffer", "prefetch_safety": 2.9},
                       "Too big a jump: the guardrail limits one change to 0.5.")
            prop = await call("propose_config_change", {"reason": "simulations show fill flat above 1.15x; cut unused bundles",
                                                        "prefetch_safety": 1.15},
                              "A change inside the limits. It comes back pending, with the simulated effect attached.")
            cid = prop["change_id"]
            await call("apply_change", {"change_id": cid}, "Trying to apply before anyone approved it.")
            steps.append({"actor": "human", "kind": "cli", "command": f"bsops approve {cid} --by giridhar",
                          "output": cli(home, "approve", cid, "--by", "giridhar"),
                          "note": "A person approves outside the agent's reach."})
            await call("apply_change", {"change_id": cid}, "Now it goes through.")
            stale = await call("propose_config_change", {"reason": "shorter bid deadline", "demand_timeout_ms": 100},
                               "Another proposal...")
            steps.append({"actor": "human", "kind": "cli", "command": f"bsops approve {stale['change_id']} --by giridhar",
                          "output": cli(home, "approve", stale["change_id"], "--by", "giridhar"), "note": ""})
            side = await call("propose_config_change", {"reason": "allow a deeper bid queue", "demand_max_queue": 96},
                              "A second change, approved and applied first, so the live config version moves on.")
            steps.append({"actor": "human", "kind": "cli", "command": f"bsops approve {side['change_id']} --by giridhar",
                          "output": cli(home, "approve", side["change_id"], "--by", "giridhar"), "note": ""})
            await call("apply_change", {"change_id": side["change_id"]}, "")
            await call("apply_change", {"change_id": stale["change_id"]},
                       "Refused: the config moved after this was proposed, so it must be proposed again.")
            await call("get_audit_log", {"limit": 5}, "Everything above is on the record.")
    return steps


if __name__ == "__main__":
    main()
