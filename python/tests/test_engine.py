import itertools
import random

import numpy as np
import pytest

from breakstorm import Catalog, Engine, solve_pod
from conftest import CATALOG


def brute(cat, dur, cpm, pod_s, max_slots):
    best = (0.0, 0, 0)
    n = len(cat)
    for k in range(1, min(n, max_slots) + 1):
        for combo in itertools.combinations(range(n), k):
            if len({cat[i] for i in combo}) < k:
                continue
            d = sum(dur[i] for i in combo)
            if d > pod_s:
                continue
            key = (round(sum(cpm[i] for i in combo), 3), d, -k)
            if key > (best[0], best[1], -best[2] if best[2] else 0):
                best = (key[0], d, k)
    return best


def test_solve_pod_matches_brute_force():
    rng = random.Random(3)
    for _ in range(300):
        n = rng.randint(1, 9)
        cat = [rng.randint(0, 4) for _ in range(n)]
        dur = [rng.choice([15, 30, 45, 60]) for _ in range(n)]
        cpm = [rng.randint(5, 90) * 1.0 for _ in range(n)]
        pod, slots = rng.choice([30, 60, 90, 120]), rng.randint(1, 5)
        got = solve_pod(np.array(cat), np.array(dur), np.array(cpm), pod, slots)
        want_rev, want_dur, _ = brute(cat, dur, cpm, pod, slots)
        assert got["cpm_total"] == pytest.approx(want_rev)
        assert got["filled_s"] == want_dur
        assert len({cat[i] for i in got["chosen"]}) == len(got["chosen"])


def test_solve_pod_rejects_mismatched_arrays():
    with pytest.raises(ValueError):
        solve_pod(np.array([1, 2]), np.array([30]), np.array([10.0, 20.0]), 60, 2)


def test_sponsor_caps_pass_time_to_other_buyers():
    eng = Engine(Catalog.from_file(CATALOG))
    first = eng.decide(household="hh-t", segments=["gamer"], metro=501, event_id="evt-nfl-sun-late", now=1000)
    second = eng.decide(household="hh-t", segments=["gamer"], metro=501, event_id="evt-nfl-sun-late", now=1300)
    sponsors = lambda d: {s["campaign"] for s in d["slots"] if s.get("campaign", "").startswith("sponsor")}
    assert sponsors(first)
    assert not sponsors(first) & sponsors(second)
    cats = [s["category"] for s in second["slots"] if s["source"] != "house"]
    assert len(cats) == len(set(cats))


def test_dry_run_records_nothing():
    eng = Engine(Catalog.from_file(CATALOG))
    kw = dict(household="hh-dry", segments=["gamer"], metro=501, event_id="evt-nfl-sun-late", now=1000)
    a = eng.decide(commit=False, **kw)
    b = eng.decide(commit=False, **kw)
    assert [s["creative"] for s in a["slots"]] == [s["creative"] for s in b["slots"]]
    c = eng.decide(**kw)
    assert [s["creative"] for s in c["slots"]][: len(a["slots"])] == [s["creative"] for s in a["slots"]]


def test_programmatic_bids_fill_the_gap():
    eng = Engine(Catalog.from_file(CATALOG))
    kw = dict(household="hh-p", segments=[], metro=999, event_id="", now=1000)  # nothing direct matches
    bids = [{"category": "qsr", "duration": 30, "price": 25.0}, {"category": "qsr", "duration": 30, "price": 24.0},
            {"category": "telecom", "duration": 30, "price": 21.0}]
    d = eng.decide(bids=bids, **kw)
    assert d["programmatic_s"] == 60  # one qsr only, plus telecom
    assert d["paid_s"] == 60


def test_world_and_ftrl_model_bindings():
    from breakstorm import FtrlModel, World
    cat = Catalog.from_file(CATALOG)
    world = World(cat, 7)
    model = FtrlModel(cat)
    c = cat.campaigns[10]
    args = (["gamer"], 501, 2, False, c["index"], c["creatives"][0])
    truth = world.response_rate(cat, *args)
    assert 0 < truth < 0.5
    before = model.predict(*args)
    assert abs(before - 0.0198) < 0.002  # the 2% prior
    for _ in range(300):
        model.update(*args, 0, 1, 1)  # always responds
    assert model.predict(*args) > before
