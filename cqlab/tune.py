"""A workbench for rules: change the numbers in a formula and see what they do.

  bench = Bench(["baseline", "burst"], seeds=24)
  bench.judge("walltime ** 0.5 * procs")["slowdown"]       # change from fcfs, with its interval
  board = bench.test("walltime ** 0.5 * procs")            # on seeds nobody has looked at

Every setting plays the same practice matches, so settings can be told apart with few of
them. But the best of many settings is partly the luckiest on those matches. What it is
worth is for a test on fresh seeds to say, and each test uses up its seeds.
"""

from __future__ import annotations

import ast
import math
import threading

from . import kept, scenarios
from .formula import JOB_NAMES, MACHINE_NAMES, compile_formula
from .matches import METRICS, Board, Rules, _alone, compare, opening, play_all, stretches
from .schedulers import RULES, FormulaScheduler, resolve

# Rules with something to turn, beside the built-in ones.
STARTS = {
    "Short and small first, but not forever": "walltime ** 1 * procs ** 1 / (waited + 3600) ** 0.5",
    "Fair share, short jobs first": "(used + 0.05) ** 1 * walltime ** 0.5",
    "As Slurm's priority": RULES["multifactor"][0],
    "A fast lane for small jobs": RULES["express"][0],
}
MEASURES = ("slowdown", "wait_h", "wait95_h", "unfair", "lost_node_h", "energy_mwh")
TIMES, SHARES = {"walltime", "waited"}, {"used", "share"}


# ── The numbers in a formula ────────────────────────────────────────────────

def knobs(text: str) -> dict:
    """The formula on one line, and each number in it: where it stands (start, end), its
    value, the range worth trying (low, high, in "even" or "log" steps), what it counts
    ("time", "share", "power" or "") and the words around it. "weighted" is the formula
    with a number to turn at each name, if it has none and that makes sense."""
    text = " ".join(str(text).split())
    if text in RULES:
        text = RULES[text][0]
    compile_formula(text)
    tree = ast.parse(text, mode="eval")
    above = {child: node for node in ast.walk(tree) for child in ast.iter_child_nodes(node)}
    at = lambda offset: len(text.encode()[:offset].decode(errors="ignore"))         # ast counts bytes
    names = lambda node: {n.id for n in ast.walk(node) if isinstance(n, ast.Name) and n.id in {**JOB_NAMES, **MACHINE_NAMES}}

    plain = lambda x: isinstance(x, ast.Name) or isinstance(x, ast.BinOp) and isinstance(x.op, (ast.Add, ast.Sub)) and plain(x.left) and plain(x.right)

    found = []
    for n in ast.walk(tree):
        if not isinstance(n, ast.Constant) or not math.isfinite(float(n.value)):
            continue
        me, up = n, above[n]
        while isinstance(up, ast.UnaryOp) and up in above:
            me, up = up, above[up]
        if isinstance(up, ast.IfExp) and isinstance(up.body, ast.Constant) and isinstance(up.orelse, ast.Constant):
            continue                                                      # 0 if ... else 1: only which is lower matters
        beside = [x for x in ast.iter_child_nodes(up) if x is not me and isinstance(x, ast.expr)]
        near = set().union(*map(names, beside)) if beside and all(map(plain, beside)) else set()
        v, kind, scale = float(n.value), "", "even"
        if isinstance(up, ast.BinOp) and isinstance(up.op, ast.Pow) and up.right is me:
            kind, low, high = "power", min(-2.0, v), max(4.0, v)
        elif near and near <= TIMES and not (isinstance(up, ast.BinOp) and isinstance(up.op, (ast.Mult, ast.Pow))) and not isinstance(up, ast.IfExp) and v > 0:
            kind, scale, low, high = "time", "log", min(60.0, v), max(604800.0, v)
        elif v > 0 and v <= 1 and (near == {"total"} and isinstance(up, ast.BinOp) and isinstance(up.op, ast.Mult) or near and near <= SHARES and not isinstance(up, ast.IfExp)
                                   and not (isinstance(up, ast.BinOp) and isinstance(up.op, (ast.Mult, ast.Div)))):
            kind, scale, low, high = "share", "log", min(0.001, v), 1.0
        elif isinstance(up, ast.Compare) and v > 0:
            scale, low, high = "log", v / 20, v * 20
        else:
            low, high = 0.0, 4 * v if v > 0 else 4.0
        start, end = at(n.col_offset), at(n.end_col_offset)
        left, right = (0, len(text)) if isinstance(up, ast.Expression) else (at(up.col_offset), at(up.end_col_offset))
        before, after = text[left:start], text[end:right]
        found.append({"start": start, "end": end, "value": v, "low": low, "high": high, "scale": scale, "kind": kind,
                      "before": before if len(before) <= 30 else "…" + before[-29:], "after": after if len(after) <= 30 else after[:29] + "…"})
    found.sort(key=lambda k: k["start"])
    return {"text": text, "knobs": found, "weighted": None if found else _weighted(text, tree, at)}


def _weighted(text: str, tree, at) -> str | None:
    """walltime * procs -> walltime ** 1 * procs ** 1"""
    places = []

    def walk(n) -> bool:
        if isinstance(n, ast.Name):
            places.append(at(n.end_col_offset))
            return True
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, ast.USub):
            return walk(n.operand)
        return isinstance(n, ast.BinOp) and isinstance(n.op, (ast.Mult, ast.Div)) and walk(n.left) and walk(n.right)
    if not walk(tree.body):
        return None
    for p in sorted(places, reverse=True):
        text = f"{text[:p]} ** 1{text[p:]}"
    return text


def steps(knob: dict, n: int = 9) -> list[float]:
    """Values over the range worth trying."""
    lo, hi = knob["low"], knob["high"]
    return [float(f"{lo * (hi / lo) ** (i / (n - 1)) if knob['scale'] == 'log' else lo + (hi - lo) * i / (n - 1):.3g}") for i in range(n)]


def turned(text: str, knob: dict, value: float) -> str:
    """The formula with another number at this knob."""
    return f"{text[:knob['start']]}{value:.6g}{text[knob['end']:]}"


# ── Practice ────────────────────────────────────────────────────────────────

class Bench:
    """One set of practice matches. Whatever is judged plays all of them, once."""

    def __init__(self, scenario="baseline", seeds: int = 24, reference: str = "fcfs", rules: Rules = Rules()):
        places = [scenario] if isinstance(scenario, (str, scenarios.Scenario)) else list(scenario)
        self.places = [scenarios.get(p) for p in places]
        if not self.places or isinstance(seeds, bool) or not isinstance(seeds, int) or seeds < 2:
            raise ValueError("practice needs at least one scenario and two seeds")
        self.scenarios, self.seeds, self.rules = [p.name for p in self.places], list(range(1, seeds + 1)), rules
        if len(set(self.scenarios)) != len(self.scenarios):
            raise ValueError("the same scenario twice")
        for p in self.places:
            if p.recorded:
                opening(p, seeds, rules, scenarios.config(p, 1)[2])       # says if the trace is too short
        self._reference, self._lock = reference, threading.Lock()
        self._played: dict = {}                                           # by what a rule does, not by its name
        self._seen: list = []                                             # functions judged, so that none is taken for another
        self.tried: list[str] = []                                        # names of what was judged, in order

    def _key(self, rule, agent):
        if isinstance(agent, FormulaScheduler):
            return agent.spec
        if not any(x is rule for x in self._seen):
            self._seen.append(rule)
        return next(i for i, x in enumerate(self._seen) if x is rule)

    def judge(self, rule, beside=None, stop=None) -> dict | None:
        """{"rule", "slowdown": {"change", "low", "high"}, ...}: changes from the reference.
        With `beside`, another rule, also "beside": the changes from that one. None if
        stop() said so before the matches were played."""
        asked = [self._reference, rule, *([beside] if beside is not None else [])]
        agents = [resolve(r) for r in asked]
        if any(getattr(a, "machine", None) for a in agents):
            raise ValueError("rules are tuned on one machine: compare machines on the Upgrade page")
        keys = [self._key(r, a) for r, a in zip(asked, agents)]
        new = {k: a for k, a in zip(keys, agents) if k not in self._played}
        tasks = [(a, p, s, self.rules) for a in new.values() for p in self.places for s in self.seeds]
        if tasks:
            played = play_all(tasks, stop=stop, one=_alone)
            if None in played:
                return None
            with self._lock:
                each = len(self.places) * len(self.seeds)
                for i, k in enumerate(new):
                    self._played[k] = [{x: m[x] for x in ("scenario", "seed", *MEASURES)} for m in played[i * each:(i + 1) * each]]
        with self._lock:
            if agents[1].name not in self.tried:
                self.tried.append(agents[1].name)
        out = {"rule": agents[1].name, "matches": len(tasks), **self._changes(keys[1], keys[0])}
        if beside is not None:
            out["beside"] = {"rule": agents[2].name, **self._changes(keys[1], keys[2])}
        return out

    def _changes(self, key, reference) -> dict:
        both = [{**m, "scheduler": who} for who, k in (("then", reference), ("now", key)) for m in self._played[k]]
        return changes(Board("then", ["then", "now"], self.scenarios, self.seeds, {}, both), "now")

    def sweep(self, text: str, number: int = 0, values=None) -> list[dict]:
        """One number of the formula at several values, the others as they are. Each row is
        judge()'s, with "value"."""
        k = knobs(text)
        if not 0 <= number < len(k["knobs"]):
            raise ValueError(f"the formula has {len(k['knobs'])} number(s)" + (f"; try {k['weighted']}" if k["weighted"] else ""))
        knob = k["knobs"][number]
        return [{"value": v, **self.judge(turned(k["text"], knob, v))} for v in (steps(knob) if values is None else values)]

    # ── The test ────────────────────────────────────────────────────────────

    def fresh(self, wanted: int = 40) -> list[int]:
        """Seeds that are neither practised on nor shown by an earlier test."""
        return fresh_seeds(self.places, self.rules, len(self.seeds), wanted)

    def test(self, rule, start=None, seeds: int = 40, **more) -> Board:
        """`rule` on fresh seeds, beside the reference and the rule you started from."""
        who = contestants(self._reference, rule, start)
        board = compare(who, self.scenarios, self.fresh(seeds), rules=self.rules, **more)
        if board.matches:
            kept.use_seeds(self.scenarios, max(board.seeds))
        return board


def contestants(reference, rule, start=None) -> list:
    """Who plays a test: nobody twice under another name."""
    what = lambda r: getattr(resolve(r), "spec", None) or r
    if what(rule) == what(reference):
        raise ValueError(f"this rule is {resolve(reference).name}, the one it would be measured against")
    return [reference, rule] if start is None or what(start) in (what(rule), what(reference)) else [reference, rule, start]


def changes(board: Board, name: str) -> dict:
    """All scenarios together: each measure's change from the board's reference."""
    out = {}
    for m in MEASURES:
        row = next((r for r in board.ranking(m) if r["scheduler"] == name), None)
        if row:
            out[m] = {"change": row["change"], "low": row["change_low"], "high": row["change_high"], "kind": METRICS[m][2]}
    return out


def fresh_seeds(places, rules: Rules, practised: int, wanted: int) -> list[int]:
    used = kept.used_seeds()
    first = 1 + max([practised, *(used.get(p.name, 0) for p in places)])
    last = first + wanted - 1
    for p in places:
        if p.recorded:                                     # its seeds are stretches, and there are only so many
            total = scenarios.config(p, 1)[2]
            last = min(last, stretches(p, rules, total))
    if last - first + 1 < min(wanted, 5):
        short = ", ".join(p.name for p in places if p.recorded)
        raise ValueError(f"no fresh stretches are left in {short}: practise on fewer, or on shorter matches. "
                         "A test on jobs you have already looked at would prove nothing")
    return list(range(first, last + 1))


def verdict(board: Board, rule: str, start: str | None) -> dict:
    """What a test says: the change from the reference and, on the same seeds, from the start."""
    out = {"rule": rule, "seeds": len(board.seeds), "reference": board.reference, "change": changes(board, rule)}
    if start and start != rule and start in board.schedulers:
        both = [m for m in board.matches if m["scheduler"] in (rule, start)]
        out["start"] = {"rule": start, "change": changes(Board(start, [start, rule], board.scenarios, board.seeds, board.rules, both), rule)}
    return out
