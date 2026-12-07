"""Whole-event simulation on the real engine.

Plays every commercial break of a live game through the C++ engine
in-process. Frequency caps and budgets carry across breaks exactly as they
do in the server. Before each break the prefetch buy is sized the same way
the server does it (forecast audience x share of pods that come up short in
a dry-run replay x safety margin), and during the break pods that still have
paid time open are filled from the prefetched bids, or from live bid calls
whose success rate is set by the bidder's capacity.

Audience sizes are scaled down (default 1:200) so a full game runs in
seconds; ratios are what matter.
"""
from __future__ import annotations

import math
from collections import Counter
from dataclasses import dataclass, asdict

import numpy as np

from . import Catalog, Engine
from .forecast import EventCurve, Holt

SEGMENTS = ["sports_fan", "nfl_fan", "auto_intender", "age_25_54", "hhi_100k_plus", "gamer",
            "streaming_heavy", "parents_young_kids", "frequent_traveler", "spanish_language"]
METROS = [501, 803, 602, 504, 623, 807, 511, 618, 506, 524]
BID_CATEGORIES = ["auto", "qsr", "soft_drinks", "beer", "telecom", "wireless", "streaming", "insurance_auto",
                  "banking", "credit_cards", "pharma_rx", "retail_big_box", "travel_air", "sports_betting",
                  "consumer_tech", "personal_care", "household", "movies", "delivery_apps", "fitness"]


@dataclass
class Viewer:
    household: str
    segments: list[str]
    metro: int


@dataclass
class Settings:
    scale: int = 200                 # real streams per simulated viewer
    prefetch: bool = True
    safety: float = 1.25
    lead_s: float = 60.0             # how far ahead of the break the buy is planned
    forecast: str = "holt"           # holt, last (latest report as is) or oracle (true audience)
    bidder_calls_per_s: float = 100_000  # live calls per second the bidders answer in time, real units
    burst_s: float = 8.0             # how long the rush into a break lasts
    pod_s: int = 120
    event_id: str = "evt-nfl-sun-late"
    replay_sample: int = 400
    pool: bool = False               # keep the safety margin as one untargeted pool any viewer can use
    replan_s: float = 0.0            # plan again this many seconds before the break and top up (0: off)
    first_share: float = 1.0         # with replan: share of the first plan bought early
    min_support: int = 0             # with pool: cohorts seen fewer times than this in the replay buy only from the pool
    seed: int = 0


def make_viewers(n: int, rng: np.random.Generator) -> list[Viewer]:
    weights = np.array([10, 8, 4, 9, 4, 3, 6, 3, 2, 2], dtype=float)
    weights /= weights.sum()
    out = []
    for i in range(n):
        k = int(rng.choice([0, 1, 1, 2, 2, 3]))
        segs = list(rng.choice(SEGMENTS, size=k, replace=False, p=weights)) if k else []
        out.append(Viewer(f"hh-{i}", [str(s) for s in segs], int(rng.choice(METROS))))
    return out


def make_bundle(rng: np.random.Generator, n: int = 6, uplift: float = 1.0) -> list[dict]:
    # uplift: targeted demand pays more (the demand simulator adds 8% per audience segment).
    cats = rng.choice(BID_CATEGORIES, size=n, replace=False)
    return [{"category": str(c), "duration": int(rng.choice([15, 30])),
             "price": float(np.round(rng.lognormal(math.log(20.0 * uplift), 0.35), 2))} for c in cats]


def _needs_programmatic(d: dict, max_slots: int = 6) -> bool:
    gap = d["pod_s"] - d["paid_s"]
    return gap >= 15 and len(d["slots"]) < max_slots


def simulate_event(catalog: Catalog, curve: EventCurve, s: Settings) -> dict:
    rng = np.random.default_rng(s.seed)
    eng = Engine(catalog, freq_capacity=400_000)
    pool_v = make_viewers(int(curve.streams.max() / s.scale * 1.25) + 1, rng)
    step = float(curve.t[1] - curve.t[0])
    horizon = max(1, int(round(s.lead_s / step)))

    totals = Counter()
    per_break = []
    for b in curve.breaks:
        now = int(b)
        actual_streams = float(np.interp(b, curve.t, curve.streams))
        audience_idx = rng.choice(len(pool_v), size=int(actual_streams / s.scale), replace=False)
        audience = [pool_v[i] for i in audience_idx]

        # Plan the buy.
        cache = Counter()
        pool = 0
        bought = 0
        if s.prefetch:
            cut = int(np.searchsorted(curve.t, b - s.lead_s))
            if s.forecast == "oracle":
                expected = actual_streams
            elif s.forecast == "last":
                expected = float(curve.streams[max(0, cut - 1)])
            else:
                model = Holt()
                for y in curve.streams[:cut]:
                    model.update(float(y))
                expected = model.forecast(horizon)

            def replay():
                idx = rng.choice(len(pool_v), size=min(s.replay_sample, len(pool_v)), replace=False)
                short = Counter()
                for i in idx:
                    v = pool_v[i]
                    d = eng.decide(household=v.household, segments=v.segments, metro=v.metro, pod_s=s.pod_s,
                                   event_id=s.event_id, min_cpm_per_sec=0.3, now=now, commit=False)
                    if _needs_programmatic(d):
                        short[eng.cohort_key(v.segments, v.metro)] += 1
                return short, len(idx)

            def targets(short, n, audience_est):
                """Bundles wanted per cohort, and in the shared pool."""
                n_short = max(1, sum(short.values()))
                base = audience_est / s.scale * sum(short.values()) / n
                if not s.pool:
                    return {k: math.ceil(base * s.safety * c / n_short) for k, c in short.items()}, 0
                per = {k: math.floor(base * c / n_short) for k, c in short.items() if c * s.replay_sample >= s.min_support * n}
                return per, max(0, math.ceil(base * s.safety) - sum(per.values()))

            short, n = replay()
            want, want_pool = targets(short, n, expected)
            early = s.first_share if s.replan_s > 0 else 1.0
            cache.update({k: math.floor(c * early) for k, c in want.items()})
            pool = math.floor(want_pool * early)
            if s.replan_s > 0:
                # A few seconds out: the latest audience report and a second replay
                # sample, pooled with the first. Top up shortfalls; nothing is sold back.
                latest = float(np.interp(b - s.replan_s, curve.t, curve.streams))
                short2, n2 = replay()
                want, want_pool = targets(short + short2, n + n2, latest)
                for k, c in want.items():
                    cache[k] = max(cache[k], c)
                pool += max(0, sum(want.values()) + want_pool - sum(cache.values()) - pool)
            bought = sum(cache.values()) + pool

        # Dry pass: who needs programmatic, and is there a bundle for them?
        plans = []
        live_needed = 0
        for v in audience:
            d = eng.decide(household=v.household, segments=v.segments, metro=v.metro, pod_s=s.pod_s,
                           event_id=s.event_id, min_cpm_per_sec=0.3, now=now, commit=False)
            if not _needs_programmatic(d):
                plans.append((v, "none"))
                continue
            key = eng.cohort_key(v.segments, v.metro)
            if cache[key] > 0:
                cache[key] -= 1
                plans.append((v, "cache"))
            elif pool > 0:
                pool -= 1
                plans.append((v, "pool"))
            else:
                plans.append((v, "live"))
                live_needed += 1
        capacity = s.bidder_calls_per_s / s.scale * s.burst_s  # calls answerable during the rush, scaled
        p_live = min(1.0, capacity / live_needed) if live_needed else 1.0

        # Commit pass.
        b_tot = Counter()
        for v, how in plans:
            bids = None
            targeted = 1.08 if v.segments else 1.0
            if how == "cache":
                bids = make_bundle(rng, uplift=targeted)
                b_tot["cache_hits"] += 1
            elif how == "pool":
                bids = make_bundle(rng)  # untargeted
                b_tot["cache_hits"] += 1
                b_tot["pool_hits"] += 1
            elif how == "live":
                b_tot["live_calls"] += 1
                if rng.random() < p_live:
                    bids = make_bundle(rng, uplift=targeted)
                    b_tot["live_ok"] += 1
            d = eng.decide(household=v.household, segments=v.segments, metro=v.metro, pod_s=s.pod_s,
                           event_id=s.event_id, min_cpm_per_sec=0.3, now=now, bids=bids)
            b_tot["pods"] += 1
            b_tot["pod_s"] += d["pod_s"]
            b_tot["paid_s"] += d["paid_s"]
            b_tot["programmatic_s"] += d["programmatic_s"]
            b_tot["cpm_total"] += d["cpm_total"]
        b_tot["bought"] = bought
        b_tot["wasted"] = sum(cache.values()) + pool
        totals.update(b_tot)
        per_break.append({"t": b, "streams": actual_streams, **b_tot,
                          "paid_pct": 100.0 * b_tot["paid_s"] / max(1, b_tot["pod_s"])})

    pods = max(1, totals["pods"])
    return {
        "settings": asdict(s),
        "paid_fill_pct": 100.0 * totals["paid_s"] / max(1, totals["pod_s"]),
        "programmatic_pct": 100.0 * totals["programmatic_s"] / max(1, totals["pod_s"]),
        "revenue_per_1k_pods": totals["cpm_total"] / pods,  # sum of CPM / 1000 per pod, times 1000 pods
        "live_calls": totals["live_calls"],
        "cache_hits": totals["cache_hits"],
        "bought": totals["bought"],
        "waste_pct": 100.0 * totals["wasted"] / max(1, totals["bought"]),
        "pool_hits": totals["pool_hits"],
        "pods": totals["pods"],
        "breaks": per_break,
    }
