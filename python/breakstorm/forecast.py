"""Live-event audience curves and short-horizon forecasting.

The server learns the size of the coming break from the concurrent-streams
report. For planning further ahead (how much to buy, how hard the bidders
will be hit) we forecast concurrency a few minutes out from the reports
received so far. Holt's linear method is enough here: live audiences move as
a level plus a trend, and it updates in O(1) per report.
"""
from __future__ import annotations

from dataclasses import dataclass, field

import numpy as np


@dataclass
class EventCurve:
    t: np.ndarray          # seconds since the stream opened
    streams: np.ndarray    # concurrent streams (server side plus client side)
    breaks: list[float]    # commercial break start times, seconds


def synthetic_game(peak: float = 2_000_000, minutes: int = 200, step_s: int = 10, seed: int = 0) -> EventCurve:
    """A live game's audience: pre-game ramp, steady growth through the first
    half, a halftime dip, a late surge if the game is close, then a fast drop
    after the final whistle. Breaks come every 8 to 13 minutes during play."""
    rng = np.random.default_rng(seed)
    t = np.arange(0, minutes * 60, step_s, dtype=float)
    m = t / 60.0
    kickoff, half_start, half_end, final = 20.0, 95.0, 115.0, minutes - 12.0
    close_game = rng.random() < 0.6
    level = np.empty_like(m)
    for i, x in enumerate(m):
        if x < kickoff:
            v = 0.35 + 0.45 * (x / kickoff) ** 1.5
        elif x < half_start:
            v = 0.80 + 0.10 * (x - kickoff) / (half_start - kickoff)
        elif x < half_end:
            v = 0.90 - 0.22 * np.sin(np.pi * (x - half_start) / (half_end - half_start))
        elif x < final:
            frac = (x - half_end) / (final - half_end)
            v = 0.90 + (0.12 * frac**2 if close_game else -0.06 * frac)
        else:
            v = (1.02 if close_game else 0.84) * np.exp(-(x - final) / 4.0)
        level[i] = v
    # Slow wandering plus measurement noise.
    drift = np.cumsum(rng.normal(0, 0.002, size=len(t)))
    drift -= np.linspace(0, drift[-1], len(t))
    streams = peak * np.clip(level + drift + rng.normal(0, 0.006, size=len(t)), 0.02, None)

    breaks, x = [], kickoff + rng.uniform(6, 10)
    while x < final:
        if not (half_start - 2 < x < half_end + 2):
            breaks.append(x * 60.0)
        x += rng.uniform(8, 13)
    return EventCurve(t=t, streams=streams, breaks=breaks)


@dataclass
class Holt:
    """Holt's linear trend method with a residual-based prediction interval."""
    alpha: float = 0.35
    beta: float = 0.08
    level: float | None = None
    trend: float = 0.0
    _errors: list[float] = field(default_factory=list)

    def update(self, y: float) -> None:
        if self.level is None:
            self.level = y
            return
        pred = self.level + self.trend
        self._errors.append(y - pred)
        prev = self.level
        self.level = self.alpha * y + (1 - self.alpha) * (self.level + self.trend)
        self.trend = self.beta * (self.level - prev) + (1 - self.beta) * self.trend

    def forecast(self, steps: int) -> float:
        if self.level is None:
            raise ValueError("no observations yet")
        return self.level + steps * self.trend

    def interval(self, steps: int, z: float = 1.64) -> tuple[float, float]:
        """Roughly a 90% band. One-step error spread grows with the horizon."""
        f = self.forecast(steps)
        recent = np.array(self._errors[-120:]) if self._errors else np.array([0.0])
        width = z * float(np.std(recent)) * np.sqrt(max(1, steps))
        return f - width, f + width


def backtest(curve: EventCurve, lead_s: float, alpha: float = 0.35, beta: float = 0.08) -> dict:
    """Forecast each break's audience from the reports available `lead_s`
    before it. Returns per-break forecasts and the error summary."""
    step = float(curve.t[1] - curve.t[0])
    h = max(1, int(round(lead_s / step)))
    rows = []
    for b in curve.breaks:
        cut = int(np.searchsorted(curve.t, b - lead_s))
        if cut < 10:
            continue
        model = Holt(alpha, beta)
        for y in curve.streams[:cut]:
            model.update(float(y))
        actual = float(np.interp(b, curve.t, curve.streams))
        lo, hi = model.interval(h)
        rows.append({"break_s": b, "forecast": model.forecast(h), "lo": lo, "hi": hi, "actual": actual})
    if not rows:
        return {"rows": [], "mape": float("nan"), "coverage": float("nan")}
    err = np.array([abs(r["forecast"] - r["actual"]) / r["actual"] for r in rows])
    cov = np.mean([r["lo"] <= r["actual"] <= r["hi"] for r in rows])
    return {"rows": rows, "mape": float(err.mean()), "coverage": float(cov)}
