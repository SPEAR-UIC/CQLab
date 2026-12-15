"""What CQLab and an agent say to each other.

CQLab sends the state of the machine, the agent answers with a selection, and CQLab goes on with
that selection until it asks again: at fixed times, when something happens, or both (Timing).

  state      a dictionary of plain numbers and lists: JSON, whatever way it travels (agents.py)
  selection  {"rule": "sjf"}                  from now on, this order. Any scheduler by name or formula, "@ placement" too
             {"jobs": [12, 7]}                these waiting jobs first, in this order; then the rule in force
             {"jobs": [12], "rule": "none"}   these, and nobody else until the next question
             {}                               go on as before
             with "reason": "..." it says why, for whoever reads the dialogue
"""

from __future__ import annotations

import functools
import math
import re
import secrets
from dataclasses import dataclass, replace

from . import kept, schedulers
from .env import ALLOCATORS, OBJECTIVES
from .formula import JOB_NAMES, MACHINE_NAMES, FormulaError, as_tree, machine_values

EVENTS = {
    "sent": "a job was sent",
    "ended": "a job ended",
    "cut": "a job was cut short and waits again: a node failed, or its time was over before its work was done",
    "nodes": "nodes went down or came back, or it became known that they will",
}
WHY = {"start": "the match begins for you", "timer": "a fixed time", **EVENTS, "stuck": "nothing runs and nothing comes, and you let nobody start", "again": "your last answer could not be used: see problem"}
NOBODY = "none"                                       # the rule that lets nobody start but the jobs named
UNITS = {"s": 1, "sec": 1, "min": 60, "m": 60, "h": 3600, "d": 86400}


def seconds(text, what: str = "a time") -> float:
    """"30min" -> 1800.0. A bare number is seconds in Python, and not allowed in text: nobody could tell what is meant."""
    if isinstance(text, (int, float)) and not isinstance(text, bool):
        out = float(text)
    else:
        m = re.fullmatch(r"\s*(\d+(?:\.\d*)?|\.\d+)\s*([a-z]+)\s*", str(text))
        if not m or m.group(2) not in UNITS:
            raise ValueError(f"cannot read {what} '{text}': write a number with its unit, such as 90s, 30min, 2h or 1d")
        out = float(m.group(1)) * UNITS[m.group(2)]
    if not 0 <= out <= 366 * 86400:
        raise ValueError(f"{what} must be between 0 and a year")
    return out


def say_seconds(x: float) -> str:
    for unit, size in (("d", 86400), ("h", 3600), ("min", 60)):
        if x and x % size == 0:
            return f"{x / size:g}{unit}"
    return f"{x:g}s"


@functools.lru_cache(maxsize=256)
def _condition(text: str):
    tree = as_tree(text, of_machine=True)
    if tree is None:
        raise FormulaError("a number in it is too large")
    return tree


@dataclass(frozen=True)
class Timing:
    """When an agent is asked, and how. The same text says it everywhere: "<every=30min on=ended,nodes when=queue > 50>"."""
    every: float = 0               # seconds between fixed times, counted from when it takes over; 0: no fixed times
    on: tuple = ()                 # EVENTS
    when: tuple = ()               # conditions on the machine: asked each time one of them turns true
    gap: float = 0                 # never sooner than this after the last question; what happens meanwhile is told then
    thinks: float | str = 0        # its answer holds only so many seconds later, and the machine goes on meanwhile; "real": as long as it took
    rules: tuple = ()              # what it may choose from; empty: every rule, and formulas
    show: int = 50                 # so many waiting and so many running jobs are listed, those that waited longest and those that end first
    patience: float | None = None  # seconds (of ours) that it may take to answer; None: what suits the way it is reached

    def __post_init__(self):
        put = functools.partial(object.__setattr__, self)
        put("every", seconds(self.every, "every"))
        put("gap", seconds(self.gap, "gap"))
        put("thinks", "real" if self.thinks == "real" else seconds(self.thinks, "thinks"))
        put("patience", None if self.patience is None else seconds(self.patience, "patience"))
        for key in ("on", "when", "rules"):
            v = getattr(self, key)
            put(key, tuple(x.strip() for x in ([v] if isinstance(v, str) else v)))
        if 0 < self.every < 1:
            raise ValueError("every: at least a second")
        for e in self.on:
            if e not in EVENTS:
                raise ValueError(f"unknown event '{e}'; there are: " + "; ".join(f"{k} ({v})" for k, v in EVENTS.items()))
        put("on", tuple(e for e in EVENTS if e in self.on))
        for w in self.when:
            try:
                _condition(w)
            except FormulaError as exc:
                raise ValueError(f"cannot use the condition '{w}': {exc}") from None
        if not (self.every or self.on or self.when):
            put("every", 1800.0)                          # nothing said: every half hour
        for r in self.rules:
            as_rule(r)
        if isinstance(self.show, bool) or not isinstance(self.show, int) or not 0 <= self.show <= 100_000:
            raise ValueError("show: how many jobs are listed, a whole number")
        if self.patience is not None and self.patience <= 0:
            raise ValueError("patience: more than 0 s")

    KEYS = ("every", "on", "when", "gap", "thinks", "rules", "show", "patience")

    @classmethod
    def read(cls, text: str) -> "Timing":
        """What stands between < and >."""
        parts = re.split(rf"(?:^|\s)({'|'.join(cls.KEYS)})\s*=(?!=)\s*", text.strip())
        if parts[0].strip() or len(parts) < 3:
            raise ValueError(f"cannot read <{text.strip()}>: write such as <every=30min on=ended,nodes when=queue > 50 gap=5min>. There are: {', '.join(cls.KEYS)}")
        said: dict = {}
        for key, value in zip(parts[1::2], parts[2::2]):
            value = value.strip()
            if key in said or not value:
                raise ValueError(f"{key} is {'there twice' if key in said else 'empty'} in <{text.strip()}>")
            if key in ("on", "rules"):
                said[key] = tuple(x for x in re.split(r"\s*,\s*" if key == "rules" else r"[\s,]+", value) if x)
            elif key == "when":
                said[key] = tuple(x for x in re.split(r"\s*;\s*", value) if x)
            elif key == "show":
                if not value.isdigit():
                    raise ValueError("show: how many jobs are listed, a whole number")
                said[key] = int(value)
            else:
                said[key] = value
        return cls(**said)

    def __str__(self) -> str:
        out = []
        if self.every:
            out.append(f"every={say_seconds(self.every)}")
        if self.on:
            out.append("on=" + ",".join(self.on))
        if self.when:
            out.append("when=" + "; ".join(self.when))
        if self.gap:
            out.append(f"gap={say_seconds(self.gap)}")
        if self.thinks:
            out.append("thinks=" + (self.thinks if isinstance(self.thinks, str) else say_seconds(self.thinks)))
        if self.rules:
            out.append("rules=" + ",".join(self.rules))
        if self.show != 50:
            out.append(f"show={self.show}")
        if self.patience is not None:
            out.append(f"patience={say_seconds(self.patience)}")
        return f"<{' '.join(out)}>"


def guide() -> dict:
    """What an agent has to know, in words: for a language model, say, as its instructions."""
    return {
        "what": "CQLab simulates a supercomputer. You are its scheduler: at certain moments you are asked, and what you select holds until you are asked again.",
        "selections": {"rule": "the order of the waiting jobs from now on: a name from choices.rules, or a formula where the lowest value goes first, such as \"walltime * procs\". Behind either may stand how jobs are placed, such as \"sjf @ group_aware\"; choices.places lists the ways. \"none\" lets nobody start but the jobs you name: nodes then stand empty until you are asked again.",
                       "jobs": "numbers of waiting jobs that go first, in this order. For one that does not fit now nodes are held until it does; meanwhile others start only where they do not delay it.",
                       "reason": "why, in a few words, for whoever looks on",
                       "{}": "nothing of these: go on as before"},
        "rules": {k: about for k, (_, about) in schedulers.RULES.items()},
        "timing": {"every": "you are asked at fixed times of the simulated clock, so far apart", "on": EVENTS, "when": "a list of conditions on the machine, such as \"queue > 50\": you are asked each time one turns true", "gap": "but never sooner than this after the last question",
                   "thinks": "your answer holds only so much later", "show": "how many waiting and how many running jobs a state lists, and how many numbers of each kind of news"},
        "news": "how many jobs were sent, started, ended or were cut short since your last answer; ids has the numbers of the latest",
        "score": SCORE,
        "goal": "Short waits for everybody. The result is measured mostly as bounded slowdown: how much longer a job took, with its wait, than it ran. Lower is better.",
        "why": WHY,
        "a job": JOB_NAMES, "the machine": MACHINE_NAMES,
        "problem": "A state with a problem repeats a question: your last answer could not be used, and it says why.",
    }


# ── Selections ──────────────────────────────────────────────────────────────

class BadAnswer(ValueError):
    """An answer that cannot be used, with the reason in words for whoever gave it."""


def as_rule(text: str):
    """The scheduler that an agent may put in force: a name or a formula, with a placement if it likes."""
    return _as_rule.__wrapped__(text) if text.startswith(kept.PREFIX) else _as_rule(text)      # a kept one may be another tomorrow


@functools.lru_cache(maxsize=512)
def _as_rule(text: str):
    try:
        s = schedulers.resolve(text, files=False, agents=False)
    except ValueError as exc:
        raise BadAnswer(str(exc)) from None
    if s.limits or s.machine:
        raise BadAnswer(f"'{text}': limits and other machines hold for a whole match, and cannot be chosen on the way")
    if getattr(s, "tree", 0) is None:
        raise BadAnswer(f"'{text}': a number in it is too large")
    return s


# What a scheduler is told with an error, or not at all, when predictions are off.
FORESEEN = {"power", "memory", "net", "comm", "neighbor", "files", "io"}


def _names(tree) -> set[str]:
    return {tree} if isinstance(tree, str) else set().union(*map(_names, tree[1:])) if isinstance(tree, list) else set()


@dataclass(frozen=True)
class Selection:
    rule: str                      # the order in force
    jobs: tuple = ()               # (number, placement or "") of those that go first
    only: bool = False             # nobody else starts

    def to_engine(self) -> dict:
        s = as_rule(self.rule)
        out: dict = {"first": [{"job": i, **({"allocator": p} if p else {})} for i, p in self.jobs], "only": self.only, "allocator": s.allocator}
        if isinstance(s, schedulers.RandomScheduler):
            return {**out, "lots": s.seed}
        return {**out, "rule": s.tree}

    def say(self, waiting: set | None = None) -> dict:
        return {"rule": NOBODY if self.only else self.rule, "jobs": [i for i, _ in self.jobs if waiting is None or i in waiting]}


KNOWN = ("rule", "jobs", "reason")
ASIDE = ("ticket", "match", "call", "type", "no_answer")           # may stand in an answer that travelled, and mean nothing here


def read_answer(said, before: Selection, waiting: set, timing: Timing, exact: bool = True) -> tuple[Selection, str]:
    """(what is in force from now on, the reason given). Accepts a little more than it asks for: a bare name is a
    rule, a bare list are jobs."""
    if said is None or said == "":
        return before, ""
    if isinstance(said, str):
        said = {"rule": said}
    elif isinstance(said, (list, tuple)):
        said = {"jobs": list(said)}
    if not isinstance(said, dict):
        raise BadAnswer(f"an answer is an object such as {{\"rule\": \"sjf\"}}, not {str(said)[:40]}")
    unknown = [k for k in said if k not in KNOWN + ASIDE]
    if unknown:
        raise BadAnswer(f"unknown '{str(unknown[0])[:40]}' in the answer; it may have: {', '.join(KNOWN)}")
    reason = str(said.get("reason") or "")[:500]
    rule, jobs = said.get("rule"), said.get("jobs")
    if rule is None and jobs is None:
        return before, reason
    out = replace(before, jobs=())
    if rule is not None:
        if isinstance(rule, int) and not isinstance(rule, bool):      # by its place in the list
            menu = timing.rules or tuple(schedulers.RULES)
            if not 0 <= rule < len(menu):
                raise BadAnswer(f"rule {rule} is not in the list: it has {len(menu)}, counted from 0")
            rule = menu[rule]
        if not isinstance(rule, str):
            raise BadAnswer(f"a rule is a name or a formula, not {str(rule)[:40]}")
        rule = rule.strip()
        if rule == NOBODY:
            out = replace(out, only=True)
        else:
            if timing.rules and rule not in timing.rules:
                raise BadAnswer(f"'{rule[:60]}' is not among the rules to choose from: {', '.join(timing.rules)}")
            s = as_rule(rule)
            if not exact and not isinstance(s, schedulers.RandomScheduler) and (secret := sorted(_names(s.tree) & FORESEEN)):
                raise BadAnswer(f"'{rule[:60]}' orders by {', '.join(secret)}, which nobody knows exactly in this match")
            out = replace(out, rule=rule, only=False)
    if jobs is not None:
        if not isinstance(jobs, (list, tuple)) or len(jobs) > 10_000:
            raise BadAnswer("jobs is a list of numbers of waiting jobs, such as [12, 7]")
        first, there = [], set()
        for j in jobs:
            place = ""
            if isinstance(j, dict):
                place, j = j.get("place") or "", j.get("id")
                if place and place not in ALLOCATORS:
                    raise BadAnswer(f"unknown placement '{str(place)[:40]}'; there are: {', '.join(ALLOCATORS)}")
            if isinstance(j, float) and j.is_integer():
                j = int(j)
            if isinstance(j, bool) or not isinstance(j, int):
                raise BadAnswer(f"jobs is a list of numbers of waiting jobs, such as [12, 7]; '{str(j)[:40]}' is none")
            if j not in waiting:
                raise BadAnswer(f"job {j} is not waiting")
            if j in there:
                raise BadAnswer(f"job {j} is there twice")
            there.add(j)
            first.append((j, place))
        out = replace(out, jobs=tuple(first))
    return out, reason


JOBS = ("sent", "started", "ended", "cut")
SCORE = {
    "so_far": {"wait_h": "average wait of the jobs that started, h", "slowdown": "average bounded slowdown of the jobs that ended", "energy_mwh": "what the machine drew", "lost_node_h": "node-hours lost to crowded links and files, slow and hot nodes",
               "redone_node_h": "node-hours of runs that were cut short", "jobs_ended": "jobs that ended. All since you took over: the result of a match counts only the jobs that count, so it may be another number"},
    "since": {"each": "summed up since your last answer, for a reward", **OBJECTIVES},
}


# ── States ──────────────────────────────────────────────────────────────────

def _short(x):
    """Six digits are enough for anybody, and no number JSON does not know."""
    if isinstance(x, float):
        x = float(f"{x:.6g}") if math.isfinite(x) else None
        return int(x) if x is not None and x.is_integer() and abs(x) < 1e15 else x
    return x


WEEK = ("Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun")


def clock(info: dict) -> str:
    t = info["time"] + info.get("clock", 0.0)
    return f"{WEEK[int(t // 86400) % 7]} {int(t % 86400 // 3600):02d}:{int(t % 3600 // 60):02d}"


PASSING = ("waited", "fits", "used", "share", "user_jobs", "user_procs", "user_waiting", "turn")      # what changes while a job waits


class Dialogue:
    """One match with an agent that is asked now and then.

        state = dialogue.state            what it is asked, None at the end
        dialogue.answer(selection)        on to the next question; BadAnswer if it makes no sense
    """

    def __init__(self, env, info: dict, timing: Timing, who: str = "agent", start: str = "fcfs"):
        self.env, self.info, self.timing = env, info, timing
        self.force = Selection(start)                 # what held while the machine filled
        self.match = {"scenario": env.scenario.name, "draw": env.seed, "agent": who, "id": secrets.token_hex(4)}      # the id tells matches apart that are played side by side
        self.asked = 0
        env.ask_when(timing.every, timing.gap, timing.on, [_condition(w) for w in timing.when])
        self._new, self._began, self._last = True, info["time"], info["time"]
        self._since: dict = {}
        self._fixed: dict[int, dict] = {}
        self.state = self._state(["start"], None)

    def _why(self, why: list) -> list[str]:
        return [self.timing.when[w] if isinstance(w, int) else w for w in why]

    def _state(self, why: list, news: dict | None) -> dict:
        info, env, show = self.info, self.env, self.timing.show
        queue, here = env.waiting_by_number(), machine_values(info)
        self.waiting = {i for i, _ in queue}
        free = here["free"]
        self.asked += 1
        running = sorted(info["running"], key=lambda r: r["remaining"])
        news = news or {}
        result = env.result()
        return {
            "type": "state", "match": self.match, "call": self.asked, "why": self._why(why),
            "time_s": round(info["time"] - self._began, 2), "clock": clock(info), "passed_s": round(info["time"] - self._last, 2),
            "machine": {**{k: _short(v) for k, v in here.items()}, "free_by_group": info["machine"].get("free_procs_by_group", [])},
            "queue": [self._job(i, v, free) for i, v in queue[:show]],
            "queue_more": max(0, len(queue) - show),
            "running": [{"id": r["id"], "procs": r["procs"], "ends_in": _short(float(r["remaining"]))} for r in running[:show]],
            "running_more": max(0, len(running) - show),
            "news": {**{k: len(news.get(k, ())) for k in JOBS}, "nodes_down": news.get("nodes_down", 0), "nodes_up": news.get("nodes_up", 0),
                     "ids": {k: news.get(k, [])[max(0, len(news.get(k, ())) - show):] for k in JOBS}},
            "score": {"so_far": {k: _short(float(result[k])) for k in ("wait_h", "slowdown", "energy_mwh", "lost_node_h", "redone_node_h")} | {"jobs_ended": int(result["jobs"])},
                      "since": {k: _short(float(v)) for k, v in self._since.items()}},
            "in_force": self.force.say(self.waiting),
            "choices": {"rules": list(self.timing.rules) or [*schedulers.RULES, "random"], "formulas": not self.timing.rules, "places": ALLOCATORS},
        }

    def _job(self, i: int, v: dict, free: int) -> dict:
        fixed = self._fixed.get(i)
        if fixed is None or fixed["walltime"] != _short(v["walltime"]):      # new, or sent again asking for more time
            fixed = self._fixed[i] = {"id": i, **{k: _short(v[k]) for k in JOB_NAMES if k not in PASSING}}
        return {**fixed, "fits": int(v["procs"] <= free), **{k: _short(v[k]) for k in PASSING if k != "fits"}}

    def answer(self, said, took: float = 0.0) -> Selection:
        """Put it in force, `took` seconds later if thinking costs time here, and go on until the next question."""
        if self.state is None:
            raise RuntimeError("the match is over")
        return self.put(self.read(said)[0], took)

    def read(self, said) -> tuple[Selection, str]:
        """(what would be in force after this answer, the reason it gives); BadAnswer if it makes no sense."""
        return read_answer(said, self.force, self.waiting, self.timing, self.env.predictions == "exact")

    def put(self, chosen: Selection, took: float = 0.0) -> Selection:
        """The same with an answer that was read."""
        changed = self._new or chosen is not self.force and (chosen != self.force or bool(chosen.jobs))
        late = round(took, 3) if self.timing.thinks == "real" else self.timing.thinks      # as it is written down, so that it repeats
        self._last, self._since, self.late = self.info["time"], {}, late
        info, news = None, {}
        if late and changed:
            info = self.env.go(self.force.to_engine() if self._new else None, until=self.info["time"] + late)
            self._count(info)
        if info is None or not (info["done"] or self.env.cut):
            # A job that has meanwhile started is passed over by the engine.
            info = self.env.go(chosen.to_engine() if changed else None)
            self._count(info)
        self._new, self.force, self.info = False, chosen, info
        self.state = None if info["done"] or self.env.cut else self._state(info["call"]["why"], info["call"]["news"])
        return chosen

    def _count(self, info: dict) -> None:
        for k, v in info["since"].items():
            self._since[k] = self._since.get(k, 0.0) + v
