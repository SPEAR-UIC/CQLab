"""Rules you keep by name: "mine/<name>" wherever a scheduler is expected.

  keep("patient", "walltime * procs / (waited + 3600) ** 0.5")
  compare(["fcfs", "mine/patient"], "baseline")

Each is one small file in home()/mine/rules. A kept rule never changes under its name:
results that mention it would say something else than what was played. Remove it first.

Beside them is the list of seeds that tests have used up (see tune.py).
"""

from __future__ import annotations

import json
import re
import threading
import time
from pathlib import Path

from . import places

PREFIX = "mine/"
NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,39}$")
LOCK = threading.Lock()


def _file(name: str) -> Path:
    short = name[len(PREFIX):] if name.startswith(PREFIX) else name
    if not NAME.match(short):
        raise ValueError("give it a name of letters, digits, _ or -, at most 40")
    return places.home() / "mine" / "rules" / f"{short}.json"


def names() -> list[str]:
    return sorted(PREFIX + p.stem for p in (places.home() / "mine" / "rules").glob("*.json") if NAME.match(p.stem))


def load(name: str) -> dict:
    """{"name", "rule", "about", "when"}"""
    path = _file(name)
    if not path.is_file():
        raise ValueError(f"you have no rule '{PREFIX}{path.stem}'" + (f"; there are: {', '.join(names())}" if names() else ""))
    try:
        d = json.loads(path.read_text(encoding="utf-8"))
        return {"name": PREFIX + path.stem, "rule": str(d["rule"]), "about": str(d.get("about", "")), "when": float(d.get("when", 0))}
    except (ValueError, KeyError, TypeError):
        raise ValueError(f"{path} is damaged: remove it, or make it again") from None


def keep(name: str, rule: str, about: str = "") -> dict:
    from .schedulers import FormulaScheduler, resolve
    path, agent = _file(name), resolve(" ".join(str(rule).split()), files=False)
    if not isinstance(agent, FormulaScheduler):
        raise ValueError("only a formula can be kept")
    if agent.machine:
        raise ValueError("a rule is kept without a machine: add the braces where you use it")
    with LOCK:
        if path.exists():
            raise ValueError(f"you already have a rule '{PREFIX}{path.stem}': remove it first, or take another name")
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps({"rule": agent.spec, "about": str(about)[:200], "when": time.time()}, indent=1), encoding="utf-8")
    return load(name)


def remove(name: str) -> None:
    with LOCK:
        if not _file(name).is_file():
            load(name)                                     # says what is wrong
        _file(name).unlink()


# ── Seeds that were used for a test ─────────────────────────────────────────

def _used_file() -> Path:
    return places.home() / "mine" / "rules" / "seeds_tested"


def used_seeds() -> dict[str, int]:
    """Scenario -> the highest seed a test has shown."""
    try:
        d = json.loads(_used_file().read_text(encoding="utf-8"))
        return {str(k): int(v) for k, v in d.items()}
    except (OSError, ValueError, TypeError, AttributeError):
        return {}


def use_seeds(scenarios: list[str], highest: int) -> None:
    with LOCK:
        d = used_seeds()
        for s in scenarios:
            d[s] = max(d.get(s, 0), highest)
        path = _used_file()
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(d, indent=1), encoding="utf-8")
