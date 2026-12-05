"""Small HTTP client for the BreakStorm admin and read endpoints."""
import json
import os
import urllib.error
import urllib.request

BASE = os.environ.get("BREAKSTORM_URL", "http://127.0.0.1:8040")


from mcp.server.mcpserver.exceptions import ToolError


class ServerError(ToolError):
    """Raised for HTTP or connection failures; agents see the message."""


def _call(method: str, path: str, body: dict | None = None, base: str | None = None) -> dict:
    url = (base or BASE).rstrip("/") + path
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(url, data=data, method=method, headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return json.loads(r.read())
    except urllib.error.HTTPError as e:
        try:
            msg = json.loads(e.read()).get("error", str(e))
        except Exception:
            msg = str(e)
        raise ServerError(f"{path}: {e.code} {msg}") from None
    except urllib.error.URLError as e:
        raise ServerError(f"cannot reach BreakStorm at {url}: {e.reason}") from None


def state(base=None) -> dict:
    return _call("GET", "/v1/state", base=base)


def config(base=None) -> dict:
    return _call("GET", "/v1/admin/config", base=base)


def set_config(changes: dict, base=None) -> dict:
    return _call("POST", "/v1/admin/config", changes, base=base)


def plan_break(event_id: str, starts_in_s: float, duration_s: int, dry_run: bool, base=None) -> dict:
    return _call("POST", "/v1/breaks", {"event_id": event_id, "starts_in_s": starts_in_s, "duration_s": duration_s,
                                        "dry_run": dry_run}, base=base)
