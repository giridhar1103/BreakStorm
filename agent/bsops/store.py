"""Change requests and the audit trail, kept as files under BSOPS_HOME.

A change moves pending -> approved -> applied (or rejected, expired,
failed). Only the human CLI can approve or reject. Every step is appended to
audit.jsonl with a timestamp and who did it.
"""
import fcntl
import json
import os
import secrets
import time
from contextlib import contextmanager

APPROVAL_TTL_S = int(os.environ.get("BSOPS_APPROVAL_TTL_S", "900"))


def home() -> str:
    h = os.environ.get("BSOPS_HOME") or os.path.join(os.path.expanduser("~"), ".local", "state", "bsops")
    os.makedirs(h, mode=0o700, exist_ok=True)
    return h


@contextmanager
def _locked():
    with open(os.path.join(home(), ".lock"), "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        path = os.path.join(home(), "changes.json")
        try:
            changes = json.load(open(path)) if os.path.exists(path) else {}
        except json.JSONDecodeError:
            changes = {}
        yield changes
        tmp = path + ".tmp"
        with open(tmp, "w") as f:
            json.dump(changes, f, indent=1)
        os.replace(tmp, path)


def audit(actor: str, action: str, **detail) -> None:
    entry = {"ts": round(time.time(), 3), "actor": actor, "action": action, **detail}
    with open(os.path.join(home(), "audit.jsonl"), "a") as f:
        f.write(json.dumps(entry, default=str) + "\n")


def read_audit(limit: int = 50) -> list[dict]:
    path = os.path.join(home(), "audit.jsonl")
    if not os.path.exists(path):
        return []
    lines = open(path).read().splitlines()[-limit:]
    return [json.loads(x) for x in lines]


def create(kind: str, payload: dict, reason: str, **extra) -> dict:
    change = {"id": "chg-" + secrets.token_hex(4), "kind": kind, "status": "pending", "created_at": time.time(),
              "reason": reason, "payload": payload, **extra}
    with _locked() as changes:
        changes[change["id"]] = change
    audit("agent", "propose", change_id=change["id"], kind=kind, payload=payload, reason=reason)
    return change


def get(change_id: str) -> dict | None:
    with _locked() as changes:
        c = changes.get(change_id)
        if c and c["status"] == "approved" and time.time() - c["approved_at"] > APPROVAL_TTL_S:
            c["status"] = "expired"
        return dict(c) if c else None


def all_changes(status: str | None = None) -> list[dict]:
    with _locked() as changes:
        now = time.time()
        for c in changes.values():
            if c["status"] == "approved" and now - c["approved_at"] > APPROVAL_TTL_S:
                c["status"] = "expired"
        out = [dict(c) for c in changes.values() if status is None or c["status"] == status]
    return sorted(out, key=lambda c: c["created_at"], reverse=True)


def decide(change_id: str, approve: bool, by: str, note: str = "") -> dict:
    """Human decision. Called only from the CLI, never from the MCP server."""
    if not by.strip():
        raise ValueError("say who is deciding")
    with _locked() as changes:
        c = changes.get(change_id)
        if not c:
            raise KeyError(change_id)
        if c["status"] != "pending":
            raise ValueError(f"{change_id} is {c['status']}, not pending")
        c["status"] = "approved" if approve else "rejected"
        c["approved_by" if approve else "rejected_by"] = by
        c["approved_at" if approve else "rejected_at"] = time.time()
        if note:
            c["note"] = note
        result = dict(c)
    audit(f"human:{by}", "approve" if approve else "reject", change_id=change_id, note=note)
    return result


def finish(change_id: str, status: str, result: dict) -> dict:
    with _locked() as changes:
        c = changes[change_id]
        c["status"] = status
        c["applied_at" if status == "applied" else "failed_at"] = time.time()
        c["result"] = result
        out = dict(c)
    audit("agent", "apply" if status == "applied" else "apply_failed", change_id=change_id, result=result)
    return out
