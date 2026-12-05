"""Human side of the approval flow. The MCP server never calls this.

    python -m bsops list [--status pending]
    python -m bsops show chg-1a2b3c4d
    python -m bsops approve chg-1a2b3c4d --by giridhar [--note "ok for the 4th quarter"]
    python -m bsops reject chg-1a2b3c4d --by giridhar --note "too aggressive"
    python -m bsops audit [--limit 30]
"""
import argparse
import json
import sys
import time

from . import store


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="bsops")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("list")
    p.add_argument("--status")
    p = sub.add_parser("show")
    p.add_argument("change_id")
    for name in ("approve", "reject"):
        p = sub.add_parser(name)
        p.add_argument("change_id")
        p.add_argument("--by", required=True)
        p.add_argument("--note", default="")
    p = sub.add_parser("audit")
    p.add_argument("--limit", type=int, default=30)
    a = ap.parse_args(argv)

    if a.cmd == "list":
        for c in store.all_changes(a.status):
            age = int(time.time() - c["created_at"])
            print(f"{c['id']}  {c['status']:<9} {c['kind']:<9} {age:>5}s ago  {c['reason']}")
        return 0
    if a.cmd == "show":
        c = store.get(a.change_id)
        if not c:
            print(f"no change {a.change_id}", file=sys.stderr)
            return 1
        print(json.dumps(c, indent=2, default=str))
        return 0
    if a.cmd in ("approve", "reject"):
        try:
            c = store.decide(a.change_id, a.cmd == "approve", a.by, a.note)
        except (KeyError, ValueError) as e:
            print(f"error: {e}", file=sys.stderr)
            return 1
        print(f"{c['id']} {c['status']} by {a.by}")
        return 0
    if a.cmd == "audit":
        for e in store.read_audit(a.limit):
            ts = time.strftime("%H:%M:%S", time.localtime(e["ts"]))
            rest = {k: v for k, v in e.items() if k not in ("ts", "actor", "action")}
            print(f"{ts}  {e['actor']:<16} {e['action']:<14} {json.dumps(rest, default=str)[:140]}")
        return 0
    return 2


if __name__ == "__main__":
    sys.exit(main())
