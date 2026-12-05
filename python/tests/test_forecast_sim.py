import numpy as np
import pytest

from breakstorm import Catalog
from breakstorm.forecast import Holt, backtest, synthetic_game
from breakstorm.sim import Settings, simulate_event
from conftest import CATALOG


def test_holt_is_exact_on_a_line():
    m = Holt(alpha=0.5, beta=0.5)
    for i in range(200):
        m.update(100.0 + 3.0 * i)
    assert m.forecast(10) == pytest.approx(100.0 + 3.0 * 209, rel=1e-6)


def test_forecast_error_grows_with_lead():
    short = np.mean([backtest(synthetic_game(seed=s), 30)["mape"] for s in range(4)])
    long = np.mean([backtest(synthetic_game(seed=s), 900)["mape"] for s in range(4)])
    assert short < long
    assert short < 0.02


def test_game_has_breaks_outside_halftime():
    g = synthetic_game(seed=5)
    assert len(g.breaks) >= 8
    assert all(not (93 * 60 < b < 117 * 60) for b in g.breaks)


def test_prefetch_beats_live_calls_when_bidders_are_short():
    cat = Catalog.from_file(CATALOG)
    game = synthetic_game(seed=2, minutes=120)
    live = simulate_event(cat, game, Settings(scale=2000, prefetch=False, bidder_calls_per_s=25_000))
    pre = simulate_event(cat, game, Settings(scale=2000, prefetch=True, bidder_calls_per_s=25_000))
    assert pre["paid_fill_pct"] > live["paid_fill_pct"] + 5
    assert pre["live_calls"] < live["live_calls"]
