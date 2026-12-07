"""MCP server for operating BreakStorm with an agent in the loop.

The agent can look at everything and propose changes. It cannot apply a
change until a person approves it with the separate `bsops` command, which
this server does not expose. Approvals expire, and a change is refused if
the live config moved after it was proposed. Every call is audited.

Run:  BREAKSTORM_URL=http://127.0.0.1:8040 python -m bsops.server
"""
import json
import os
import time

from mcp.server.mcpserver import MCPServer
from mcp.server.mcpserver.exceptions import ToolError
from mcp.types import ToolAnnotations

from . import client, store

INSTRUCTIONS = """Tools for operating a BreakStorm ad decisioning server during live events.
Read freely: get_state, get_config, plan_break (always a dry run), list_changes, get_audit_log.
To change anything, call propose_config_change or propose_prefetch. That creates a pending
change; a person must approve it outside this server with `bsops approve <id> --by <name>`.
Then call apply_change. Do not ask the user to paste approval codes into the chat: approval
only counts when recorded by the bsops command."""

mcp = MCPServer("breakstorm-ops", instructions=INSTRUCTIONS)

READ = ToolAnnotations(readOnlyHint=True, openWorldHint=False)
PROPOSE = ToolAnnotations(readOnlyHint=False, destructiveHint=False, idempotentHint=False, openWorldHint=False)
APPLY = ToolAnnotations(readOnlyHint=False, destructiveHint=True, idempotentHint=False, openWorldHint=False)

# Same bounds as the server enforces, plus how far one change may move a knob.
LIMITS = {
    "prefetch_safety": (0.5, 3.0, 0.5),
    "demand_timeout_ms": (10, 2000, 200),
    "demand_max_queue": (0, 100000, 2000),
    "holdout": (0.0, 0.3, 0.1),
    "prefetch_replan_s": (0, 15, 5),
}
SIZING = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
                      "docs", "prefetch_sizing.json")


def _log(tool: str, args: dict, outcome: str, **extra) -> None:
    store.audit("agent", "tool", tool=tool, args=args, outcome=outcome, **extra)


def _predict_safety(value: float) -> dict | None:
    """Fill and waste at a given safety margin, read off the simulation sweep."""
    try:
        rows = json.load(open(SIZING))["safety"]
    except (OSError, KeyError, ValueError):
        return None
    rows = sorted(rows, key=lambda r: r["safety"])
    if not rows[0]["safety"] <= value <= rows[-1]["safety"]:
        return {"note": "outside the simulated range"}
    for a, b in zip(rows, rows[1:]):
        if a["safety"] <= value <= b["safety"]:
            f = (value - a["safety"]) / (b["safety"] - a["safety"]) if b["safety"] > a["safety"] else 0
            lerp = lambda k: round(a[k] + f * (b[k] - a[k]), 2)
            return {"paid_fill_pct": lerp("paid_fill_pct"), "unused_bundles_pct": lerp("waste_pct"),
                    "source": "whole-game simulation on the real engine (docs/prefetch_sizing.json)"}
    return None


@mcp.tool(annotations=READ)
def get_state() -> dict:
    """Live counters: breaks decided, paid and programmatic share, bid calls, prefetch hits, latency."""
    s = client.state()
    pod = s["pod_seconds"] or 1
    out = {
        "breaks_decided": s["pods"],
        "paid_share_pct": round(100 * s["paid_seconds"] / pod, 2),
        "programmatic_share_pct": round(100 * s["programmatic_seconds"] / pod, 2),
        "slate_share_pct": round(100 * s["slate_seconds"] / pod, 3),
        "live_bid_calls": s["live_calls"],
        "live_bid_timeouts": s["live_timeouts"],
        "live_bid_shed": s.get("live_shed", 0),
        "served_from_prefetch": s["cache_hits"],
        "served_from_untargeted_pool": s.get("pool_hits", 0),
        "break_replans": s.get("replans", 0),
        "prefetched_bundles_waiting": s["cache_bundles"],
        "p50_ms": s["p50_ms"],
        "p99_ms": s["p99_ms"],
        "events": s["events"],
    }
    _log("get_state", {}, "ok")
    return out


@mcp.tool(annotations=READ)
def get_config() -> dict:
    """Current runtime knobs and their version number."""
    c = client.config()
    _log("get_config", {}, "ok")
    return c


@mcp.tool(annotations=READ)
def plan_break(event_id: str, starts_in_s: float, duration_s: int = 120) -> dict:
    """What prefetch would buy for a coming break. Always a dry run: nothing is bought."""
    plan = client.plan_break(event_id, starts_in_s, duration_s, dry_run=True)
    _log("plan_break", {"event_id": event_id, "starts_in_s": starts_in_s}, "ok")
    return plan


@mcp.tool(annotations=PROPOSE)
def propose_config_change(reason: str, prefetch_safety: float | None = None, demand_timeout_ms: int | None = None,
                          demand_max_queue: int | None = None, prefetch: bool | None = None,
                          auction: str | None = None, bid_shading: bool | None = None,
                          holdout: float | None = None, prefetch_pool: bool | None = None,
                          prefetch_replan_s: int | None = None) -> dict:
    """Propose new runtime knob values, including the auction format (vcg or first_price),
    whether bidders learn to shade, and the share of households held out of each campaign
    to measure lift, whether prefetch pools small cohorts into an untargeted pool, and how many
    seconds before a break it plans again (0 turns that off). Creates a pending change that a
    person must approve."""
    args = {k: v for k, v in {"prefetch_safety": prefetch_safety, "demand_timeout_ms": demand_timeout_ms,
                              "demand_max_queue": demand_max_queue, "prefetch": prefetch,
                              "auction": auction, "bid_shading": bid_shading, "holdout": holdout,
                              "prefetch_pool": prefetch_pool, "prefetch_replan_s": prefetch_replan_s}.items()
            if v is not None}
    if auction is not None and auction not in ("vcg", "first_price"):
        raise ToolError("auction must be vcg or first_price")
    if not args:
        raise ToolError("nothing to change")
    if not reason.strip():
        raise ToolError("give a reason; it goes in the audit log")
    current = client.config()
    diff, problems = {}, []
    for key, new in args.items():
        old = current[key]
        if key in LIMITS:
            lo, hi, step = LIMITS[key]
            if not lo <= new <= hi:
                problems.append(f"{key}={new} is outside {lo}..{hi}")
            elif abs(new - old) > step:
                problems.append(f"{key} may move at most {step} per change (from {old})")
        if new != old:
            diff[key] = [old, new]
    if problems:
        _log("propose_config_change", args, "refused", problems=problems)
        raise ToolError("; ".join(problems))
    if not diff:
        raise ToolError("these values are already live")
    prediction = None
    if "prefetch_safety" in diff:
        prediction = {"before": _predict_safety(diff["prefetch_safety"][0]),
                      "after": _predict_safety(diff["prefetch_safety"][1])}
    change = store.create("config", {k: v[1] for k, v in diff.items()}, reason, diff=diff,
                          base_config_version=current["version"], prediction=prediction)
    _log("propose_config_change", args, "pending", change_id=change["id"])
    return {"change_id": change["id"], "status": "pending", "diff": diff, "prediction": prediction,
            "next_step": f"a person runs: bsops approve {change['id']} --by <name>"}


@mcp.tool(annotations=PROPOSE)
def propose_prefetch(reason: str, event_id: str, starts_in_s: float, duration_s: int = 120) -> dict:
    """Propose buying demand ahead of a break. Attaches the dry-run plan; a person must approve."""
    if starts_in_s < 5:
        raise ToolError("too close to the break to buy ahead")
    plan = client.plan_break(event_id, starts_in_s, duration_s, dry_run=True)
    break_at = time.time() + starts_in_s
    change = store.create("prefetch", {"event_id": event_id, "break_at": break_at, "duration_s": duration_s},
                          reason, dry_run_plan=plan, base_config_version=client.config()["version"])
    _log("propose_prefetch", {"event_id": event_id, "starts_in_s": starts_in_s}, "pending", change_id=change["id"])
    return {"change_id": change["id"], "status": "pending", "plan": plan,
            "next_step": f"a person runs: bsops approve {change['id']} --by <name>"}


@mcp.tool(annotations=READ)
def list_changes(status: str | None = None) -> list[dict]:
    """Change requests, newest first. Filter by pending, approved, applied, rejected, expired or failed."""
    out = [{k: c.get(k) for k in ("id", "kind", "status", "reason", "payload", "approved_by", "created_at")}
           for c in store.all_changes(status)]
    _log("list_changes", {"status": status}, "ok")
    return out


@mcp.tool(annotations=APPLY)
def apply_change(change_id: str) -> dict:
    """Apply an approved change to the live server."""
    c = store.get(change_id)
    if not c:
        raise ToolError(f"no change {change_id}")
    if c["status"] != "approved":
        _log("apply_change", {"change_id": change_id}, "refused", status=c["status"])
        raise ToolError(f"{change_id} is {c['status']}; it needs a person's approval first "
                              f"(bsops approve {change_id} --by <name>)")
    live = client.config()
    if live["version"] != c["base_config_version"]:
        _log("apply_change", {"change_id": change_id}, "refused", reason="config moved")
        result = {"error": f"config changed since this was proposed (v{c['base_config_version']} -> "
                           f"v{live['version']}); propose again"}
        store.finish(change_id, "failed", result)
        raise ToolError(result["error"])
    try:
        if c["kind"] == "config":
            result = client.set_config(c["payload"])
        else:
            remaining = c["payload"]["break_at"] - time.time()
            if remaining < 3:
                raise ToolError("the break has started or is about to; too late to buy ahead")
            result = client.plan_break(c["payload"]["event_id"], remaining, c["payload"]["duration_s"], dry_run=False)
    except Exception as e:  # record the failure, then surface it
        store.finish(change_id, "failed", {"error": str(e)})
        _log("apply_change", {"change_id": change_id}, "failed", error=str(e))
        raise ToolError(f"apply failed: {e}") from None
    store.finish(change_id, "applied", result)
    _log("apply_change", {"change_id": change_id}, "applied")
    return {"change_id": change_id, "status": "applied", "approved_by": c.get("approved_by"), "result": result}


@mcp.tool(annotations=READ)
def get_audit_log(limit: int = 20) -> list[dict]:
    """Most recent audit entries: every tool call, proposal, approval and apply."""
    return store.read_audit(max(1, min(limit, 200)))


def main() -> None:
    mcp.run()


if __name__ == "__main__":
    main()
