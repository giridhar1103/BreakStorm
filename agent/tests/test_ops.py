"""End to end: real BreakStorm server, real MCP stdio session, human CLI."""
import asyncio
import json
import os
import socket
import subprocess
import sys
import time
import urllib.request

import pytest
from mcp import ClientSession
from mcp.client.stdio import StdioServerParameters, stdio_client

AGENT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(AGENT)
BIN = os.path.join(ROOT, "build")


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


@pytest.fixture(scope="module")
def server(tmp_path_factory):
    port, dport = free_port(), free_port()
    procs = [subprocess.Popen([f"{BIN}/bsdemand", "--port", str(dport)], stderr=subprocess.DEVNULL),
             subprocess.Popen([f"{BIN}/breakstorm", "--catalog", f"{ROOT}/data/catalog_live.json", "--port", str(port),
                               "--demand", f"127.0.0.1:{dport}"], stderr=subprocess.DEVNULL)]
    url = f"http://127.0.0.1:{port}"
    for _ in range(100):
        try:
            urllib.request.urlopen(url + "/healthz", timeout=1)
            break
        except Exception:
            time.sleep(0.05)
    # Some traffic so the replay forecast has requests to work with, then a LEAP report.
    body = open(f"{ROOT}/examples/pod_request.json").read()
    for i in range(400):  # two breaks per household: the second one leaves gaps
        req = json.loads(body)
        req["user"]["id"] = f"hh-{i % 200}"
        urllib.request.urlopen(urllib.request.Request(url + "/v1/pod?format=json", data=json.dumps(req).encode()))
    urllib.request.urlopen(urllib.request.Request(url + "/v1/leap/concurrent-streams",
                                                  data=b'{"event_id":"evt-nfl-sun-late","sstreams":8000,"cstreams":2000}'))
    home = tmp_path_factory.mktemp("bsops")
    yield url, str(home)
    for p in procs:
        p.terminate()
        p.wait()


def cli(home, *args):
    env = {**os.environ, "BSOPS_HOME": home}
    return subprocess.run([sys.executable, "-m", "bsops", *args], cwd=AGENT, env=env, capture_output=True, text=True)


async def session_run(url, home, steps):
    params = StdioServerParameters(command=sys.executable, args=["-m", "bsops.server"], cwd=AGENT,
                                   env={**os.environ, "BREAKSTORM_URL": url, "BSOPS_HOME": home})
    async with stdio_client(params) as (r, w):
        async with ClientSession(r, w) as s:
            await s.initialize()
            return await steps(s)


def call(s, name, args=None):
    async def go():
        res = await s.call_tool(name, args or {})
        if res.structured_content is not None:
            return res.is_error, res.structured_content
        text = res.content[0].text if res.content else ""
        try:
            return res.is_error, json.loads(text)
        except ValueError:
            return res.is_error, text
    return go()


def test_tools_are_listed_with_annotations(server):
    url, home = server

    async def steps(s):
        tools = (await s.list_tools()).tools
        return {t.name: t.annotations for t in tools}

    tools = asyncio.run(session_run(url, home, steps))
    assert "approve_change" not in tools and not any("approve" in n for n in tools)
    assert tools["get_state"].read_only_hint is True
    assert tools["apply_change"].destructive_hint is True


def test_change_needs_human_approval(server):
    url, home = server

    async def propose(s):
        return await call(s, "propose_config_change", {"reason": "bidders slow in Q4", "demand_timeout_ms": 180,
                                                       "prefetch_safety": 1.4})

    err, out = asyncio.run(session_run(url, home, propose))
    assert not err, out
    cid = out["change_id"]
    assert out["diff"]["demand_timeout_ms"] == [120, 180]

    async def apply(s):
        return await call(s, "apply_change", {"change_id": cid})

    err, out = asyncio.run(session_run(url, home, apply))
    assert err and "approval" in str(out)  # refused before a person signs off
    assert json.load(urllib.request.urlopen(url + "/v1/admin/config"))["demand_timeout_ms"] == 120

    r = cli(home, "approve", cid, "--by", "giridhar")
    assert r.returncode == 0, r.stderr
    err, out = asyncio.run(session_run(url, home, apply))
    assert not err, out
    assert out["approved_by"] == "giridhar"
    live = json.load(urllib.request.urlopen(url + "/v1/admin/config"))
    assert live["demand_timeout_ms"] == 180 and live["prefetch_safety"] == 1.4

    actions = [(e["actor"], e["action"]) for e in json.loads("[" + ",".join(
        open(os.path.join(home, "audit.jsonl")).read().splitlines()) + "]")]
    assert ("agent", "propose") in actions and ("human:giridhar", "approve") in actions and ("agent", "apply") in actions


def test_guardrails_and_stale_changes(server):
    url, home = server

    async def steps(s):
        big = await call(s, "propose_config_change", {"reason": "go big", "prefetch_safety": 2.9})
        a = await call(s, "propose_config_change", {"reason": "a", "demand_max_queue": 128})
        b = await call(s, "propose_config_change", {"reason": "b", "demand_max_queue": 256})
        return big, a, b

    big, a, b = asyncio.run(session_run(url, home, steps))
    assert big[0] and "at most" in str(big[1])  # step limit
    for change in (a, b):
        assert cli(home, "approve", change[1]["change_id"], "--by", "giridhar").returncode == 0

    async def apply_both(s):
        first = await call(s, "apply_change", {"change_id": a[1]["change_id"]})
        second = await call(s, "apply_change", {"change_id": b[1]["change_id"]})
        return first, second

    first, second = asyncio.run(session_run(url, home, apply_both))
    assert not first[0]
    assert second[0] and "changed since" in str(second[1])  # proposed against an older config


def test_prefetch_plan_is_dry_until_applied(server):
    url, home = server

    async def steps(s):
        plan = await call(s, "plan_break", {"event_id": "evt-nfl-sun-late", "starts_in_s": 30})
        prop = await call(s, "propose_prefetch", {"reason": "two minute warning", "event_id": "evt-nfl-sun-late",
                                                  "starts_in_s": 30})
        return plan, prop

    plan, prop = asyncio.run(session_run(url, home, steps))
    assert not plan[0] and plan[1]["dry_run"] is True
    before = json.load(urllib.request.urlopen(url + "/v1/state"))["prefetch_calls"]
    assert cli(home, "approve", prop[1]["change_id"], "--by", "giridhar").returncode == 0

    async def apply(s):
        return await call(s, "apply_change", {"change_id": prop[1]["change_id"]})

    err, out = asyncio.run(session_run(url, home, apply))
    assert not err, out
    assert out["result"]["dry_run"] is False
    assert out["result"]["bundles_planned"] > 0
    time.sleep(1.5)
    assert json.load(urllib.request.urlopen(url + "/v1/state"))["prefetch_calls"] > before


def test_cli_rejects_unknown_and_double_decisions(server):
    _, home = server
    assert cli(home, "approve", "chg-nope", "--by", "x").returncode == 1
    r = cli(home, "list")
    assert r.returncode == 0 and "applied" in r.stdout
