"""Python access to the BreakStorm decision engine.

    from breakstorm import Catalog, Engine, solve_pod
    cat = Catalog.from_file("data/catalog_live.json")
    eng = Engine(cat)
    eng.decide(household="hh-1", segments=["gamer"], metro=501, pod_s=120, event_id="evt-nfl-sun-late")

Build the extension first:
    cmake -S . -B build-py -G Ninja -DBS_PYTHON=ON -Dpybind11_DIR=$(venv/bin/python -m pybind11 --cmakedir)
    ninja -C build-py _breakstorm
"""
from ._breakstorm import Catalog, Engine, FtrlModel, World, solve_pod

__all__ = ["Catalog", "Engine", "FtrlModel", "World", "solve_pod"]
