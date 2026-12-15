"""CQLib's functions. Each runs one feature of CQLab and gives a result that can be printed, drawn and opened in the browser."""

from __future__ import annotations

import gzip
from pathlib import Path

from cqlab import doubts, kept, matches, own, realism as _realism, scenarios as _scenarios, schedulers as _schedulers, show, tune, upgrade as _upgrade, why as _why
from cqlab.matches import METRICS, Board, Rules

from .results import Holds, Listing, Realism, Recording, Sweep, Upgrade, Why


def _rules(given: dict) -> Rules:
    """The rules of a match, from what stands behind a call: jobs=, warmup=, backfill=, react= ... or rules=Rules(...)."""
    rules = given.pop("rules", None)
    unknown = [k for k in given if k not in Rules.__dataclass_fields__]
    if unknown:
        raise TypeError(f"unknown '{unknown[0]}'. A match can be set by: {', '.join(Rules.__dataclass_fields__)}")
    if rules is not None and given:
        raise TypeError("give rules=, or its parts, not both")
    return rules if rules is not None else Rules(**given)


def _many(x) -> list:
    return list(x) if isinstance(x, (list, tuple)) else [x]


def compare(schedulers, scenario="baseline", trials: int = 12, seed: int = 1, reference=None, workers: int | None = None, **how) -> Board:
    """Several schedulers on the same jobs, with 95% intervals. The first is the reference, unless you name one.

    schedulers  names, formulas, functions score(job, machine), agents, with placements, limits and machines:
                ["fcfs", "walltime * procs", "sjf @ fastest [jobs=10]", "fcfs {nodes=+20%}", my_function]
    scenario    one or several: "burst", ["baseline", "giant/network_heavy"]. Trials are draws of the jobs; the same
                seed gives the same ones
    how         jobs=500, warmup="50%", backfill="conservative", react="40%", predictions=0.5 ... (Rules)"""
    rules = _rules(how)
    return matches.compare(_many(schedulers), scenario, matches.draws(seed, trials, scenario, rules), reference, rules, workers)


def record(schedulers, scenario="baseline", draw: int = 1, **how) -> Recording:
    """One match with everything that happened in it, for up to four schedulers on the same jobs."""
    who, rules = _many(schedulers), _rules(how)
    if not 1 <= len(who) <= 4:
        raise ValueError("record one to four schedulers")
    rules = matches.fair(rules, [_schedulers.resolve(w) for w in who])
    return Recording([matches.record(w, scenario, draw, rules) for w in who])


def sweep(formula: str, number: int = 1, values=None, scenario="baseline", trials: int = 24, **how) -> Sweep:
    """One number of a formula from low to high, the others as they are: sweep("walltime ** 1 * procs"). `number`
    counts them from the left, from 1. The best of many settings is partly the luckiest: test() it."""
    return Sweep(formula, number, tune.Bench(scenario, trials, rules=_rules(how)).sweep(formula, number - 1, values), trials)


def test(rule, start=None, scenario="baseline", trials: int = 40, practised: int = 24, **how) -> Board:
    """A rule that you tuned, on draws that were neither practised on nor shown by an earlier test. `start` is the rule
    you began with, to see what the tuning brought."""
    return tune.Bench(scenario, practised, rules=_rules(how)).test(rule, start, trials)


def upgrade(options, scenario="baseline", today: str = "fcfs", trials: int = 24, together: bool = True, **how) -> Upgrade:
    """What a better machine is worth, beside another scheduler: upgrade(["{nodes=+20%}", "{network=+100%}", "least_area"]).
    Every option is also measured in nodes: "as much as a machine 20% larger"."""
    rules = _rules(how)
    return Upgrade(*_upgrade.what_is_it_worth(scenario, _many(options), today, trials, together, rules=rules))


def holds(board: Board, schedulers=None, trials: int | None = None) -> Holds:
    """Would a result stand if what we assumed were wrong? Plays it again with each assumption half and twice as large.
    What comes out is kept in the board."""
    if not isinstance(board, Board):
        raise TypeError("holds() takes what compare() gave")
    return Holds(board, doubts.check(board, schedulers and _many(schedulers), **({"trials": trials} if trials else {})))


def why(board: Board, scheduler: str | None = None, scenario: str | None = None) -> Why:
    """Where a scheduler's difference from the reference comes from: which jobs gained, which paid. Without a name, the best one."""
    if not isinstance(board, Board):
        raise TypeError("why() takes what compare() gave")
    best = next((r["scheduler"] for r in board.ranking() if r["scheduler"] != board.reference), None)
    if scheduler is None and best is None:
        raise ValueError("there is nobody beside the reference")
    return Why(board, _why.explain(board, scheduler or best, scenario))


def realism(scenario: str = "baseline", draw: int = 1) -> Realism:
    """How a scenario's jobs compare with those of five real machines."""
    return Realism(scenario, _realism.beside(_realism.of_scenario(scenario, draw)))


def design(name: str, base: str = "baseline", machine: str = "mini", nodes: int | None = None, mix: dict | None = None, replace: bool = False, **changes) -> str:
    """A scenario of your own: one of ours with changes, such as design("busier", "network_heavy", load=0.95, taper=0.1).
    Returns its name, "mine/busier", which works wherever a scenario does. `lab design --help` lists the changes."""
    return f"{own.PREFIX}/{own.design(name, base, machine, nodes, changes, mix, replace=replace)['name']}"


def trace(file: str | Path, name: str | None = None, machine: str = "mini", nodes: int | None = None, procs_per_node: int = 1, invent: bool = True, faster: float = 1.0, replace: bool = False) -> str:
    """A real trace in SWF, also as .gz, as a scenario. Returns its name, "mine/...". What the trace does not tell is
    invented and labelled so, unless invent=False."""
    data = Path(file).read_bytes()
    text = (gzip.decompress(data) if data[:2] == b"\x1f\x8b" else data).decode("utf-8", "replace")
    name = name or "".join(c if c.isalnum() or c in "-_" else "_" for c in Path(file).name.split(".")[0])[:40]
    return f"{own.PREFIX}/{own.bring(name, text, machine, nodes, procs_per_node, invent, faster, replace=replace)['name']}"


def scenarios(machine: str | None = None) -> Listing:
    """What can be played. `machine` is one of mini, medium, large, giant."""
    rows = [(s.name, f"{s.nodes:,}", s.about) for s in _scenarios.listing() if s.machine == (machine or "mini") or not machine and s.machine == own.PREFIX]
    if not rows:
        raise ValueError(f"no scenarios on '{machine}'")
    return Listing("Scenarios", ("name", "nodes", "what happens"), rows, "" if machine else "The same names on medium, large and giant: \"giant/burst\"")


def schedulers() -> Listing:
    """The rules built in and those you kept. Beside them every formula, function and agent is a scheduler."""
    return Listing("Schedulers", ("name", "formula, lowest first", "what it does"), [(s["name"], s["formula"], s["about"]) for s in _schedulers.listing()], "A formula, a function score(job, machine) or an agent will do as well")


def metrics() -> Listing:
    """What is measured: the names for plot(), why() and the like."""
    return Listing("Metrics", ("name", "unit", "what it is"), [(k, v[1], v[0]) for k, v in METRICS.items()])


def load(path: str | Path) -> Board:
    """A result that was saved as .json, here or on another computer."""
    return Board.load(path)


def dashboard(result=None, **how) -> str:
    """The interactive page in the browser, with a result open if you give one. In a script it waits until Ctrl-C, as
    the page ends with the script; wait=False goes on, browser=False only returns the address."""
    return show.open_page(**how) if result is None else result.dashboard(**how)
