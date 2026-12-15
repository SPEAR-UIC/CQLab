"""Schedulers: anything that says which waiting job goes next.

Wherever a scheduler is expected you can give

  a name             "fcfs", "sjf", "wfp3" ...                 (RULES below)
  a formula          "walltime * procs"                         lowest value goes first
  a Python file      "my_scheduler.py" with a function score(job, machine)
  a function         score(job, machine) -> number              lowest goes first
  an agent           asked now and then instead of for every job: "my_agent.py <every=30min on=ended>" with a
                     function decide(state), a program, an address ... (agents.py)
  an object          with act(obs, info, env) -> action, asked for every single job

and add "@ allocator" to a text to say how its jobs are placed:
"sjf @ group_aware". Without it jobs go to the first free nodes. A limit on
what one user may have running goes last, in brackets: "fcfs [jobs=10]",
"sjf @ fastest [jobs=10 nodes=25%]". What is different about its machine goes
in braces: "fcfs {nodes=+20%}" (upgrade.py).

None of them is told a job's run time: only what it asked for. The same goes for
backfilling around a job that has to wait.
"""

from __future__ import annotations

import inspect
import io
import random
import re
import runpy
import sys
import traceback
from dataclasses import dataclass
from pathlib import Path
from types import SimpleNamespace

from . import edition, kept, upgrade
from .env import ALLOCATORS
from .formula import JOB_NAMES, MACHINE_NAMES, FormulaError, as_tree, compile_formula, job_values, machine_values

# The built-in rules are formulas too, so they read as definitions.
RULES = {
    "fcfs": ("-waited", "First come, first served"),
    "sjf": ("walltime", "Shortest requested time first"),
    "ljf": ("-walltime", "Longest requested time first"),
    "smallest": ("procs", "Fewest processors first"),
    "largest": ("-procs", "Most processors first"),
    "least_area": ("walltime * procs", "Least requested processor time first"),
    "wfp3": ("-(waited / walltime) ** 3 * procs", "Favours old and large jobs"),
    "unicep": ("-waited / (log(procs + 1) * walltime)", "Favours small, short jobs that have waited"),
    "fit_first_sjf": ("walltime if fits else 1e9 - waited", "Shortest job that fits now; else the oldest"),
    "fair_short": ("(used + 0.05) * walltime", "Short jobs of users who have used little lately first"),
    "low_power": ("power / procs", "Least power per processor first"),
    # As sites run them. Who has used how much lately fades with a half-life of a day.
    "fair_share": ("used", "Whose user has used least of the machine lately"),
    "multifactor": ("-(2 * exp(-0.693 * used / share) + min(waited / 86400, 1) + 0.5 * procs / total)",
                    "As Slurm's priority: fair share, then age, then size (weights 4, 2, 1)"),
    "aging": ("-(waited + walltime) / walltime", "Short jobs first, but waiting makes up for it (expansion factor)"),
    "turns": ("user_jobs + turn", "Users take turns: whoever has the fewest jobs running goes next"),
    "express": ("0 if walltime <= 3600 and procs <= 0.02 * total else 1", "A fast lane for small jobs of an hour or less; else first come, first served"),
    "calm_network": ("net * network_load * 60 - waited / 60", "Heavy senders step back while links are busy"),
}


SITE = ("fair_share", "multifactor", "aging", "turns", "express")      # the part of RULES that sites run
LIMITS = re.compile(r"^([^\[\]]*?)\s*\[([^\[\]]*)\]\s*(@[^\[\]]*)?$", re.S)


def read_limits(text: str) -> tuple[str, dict]:
    """"sjf [jobs=10 nodes=25%]" -> ("sjf", {"jobs": 10, "nodes": 0.25}). Nodes are a share of the machine."""
    m = LIMITS.match(text) if "[" in text and len(text) <= 1000 else None
    if not m:
        return text, {}
    out = {}
    for part in re.split(r"[\s,]+", m.group(2).strip()) if m.group(2).strip() else []:
        key, _, value = part.partition("=")
        try:
            if key in out:
                raise ValueError
            if key == "jobs" and 1 <= int(value) <= 10 ** 6:
                out["jobs"] = int(value)
                continue
            if key == "nodes" and value.endswith("%") and 0.001 <= float(value[:-1]) <= 100:
                out["nodes"] = float(value[:-1]) / 100
                continue
        except ValueError:
            pass
        raise ValueError(f"cannot read the limit '{part}': write [jobs=10], [nodes=25%] or both, for what one user may have running")
    if not out:
        raise ValueError("the brackets are empty: write [jobs=10], [nodes=25%] or both, for what one user may have running")
    return f"{m.group(1)} {m.group(3) or ''}".strip(), out


def say_limits(limits: dict) -> str:
    said = {"jobs": "jobs={}".format, "nodes": lambda share: f"nodes={100 * share:g}%"}
    return " [" + " ".join(said[k](limits[k]) for k in said if k in limits) + "]" if limits else ""


class RuleError(ValueError):
    """A scheduler in Python that failed, or gave something that is no number, in words for who wrote it."""


def blame(name: str, exc: BaseException, file: str | None = None) -> RuleError:
    """What went wrong in somebody's rule, and where in it."""
    frames = [f for f in traceback.extract_tb(exc.__traceback__) if file is None or f.filename == file]
    at = f", line {frames[-1].lineno}" if frames and frames[-1].lineno else ""
    if isinstance(exc, SyntaxError) and exc.lineno:
        at = f", line {exc.lineno}"
    code = f": {frames[-1].line.strip()}" if frames and frames[-1].line else ""
    said = f"{type(exc).__name__}: {exc.msg if isinstance(exc, SyntaxError) else exc}"
    missing = re.search(r"'types.SimpleNamespace' object has no attribute '(\w+)'", str(exc))
    if missing:
        said = f"neither job nor machine has a '{missing.group(1)}'. job: {', '.join(JOB_NAMES)}. machine: {', '.join(MACHINE_NAMES)}"
    return RuleError(f"the scheduler {name} failed{at}{code}\n  {said}")


def _a_number(x, name: str) -> float:
    if x is None:
        raise RuleError(f"the scheduler {name} gave nothing for a job: score(job, machine) has to return a number. Is a return missing?")
    if not isinstance(x, (str, bytes)):
        try:
            return float(x)
        except (TypeError, ValueError):
            pass
    raise RuleError(f"the scheduler {name} gave {x!r:.60} for a job, which is no number")


class Scheduler:
    """Base: act() picks an action; describe() says what it is."""

    name = "scheduler"
    allocator = "first_fit"
    about = ""
    limits: dict = {}             # what one user may have running: {"jobs": 10, "nodes": 0.25}
    machine: dict = {}            # what is different about its machine: {"nodes": 20.0} (upgrade.PARTS)
    # What act() needs. Leaving out what it does not look at saves time.
    sees_running = False          # info["running"]
    sees_jobs = True              # anything of a waiting job but its number
    sees_obs = False              # the arrays in obs
    sees_rows = True              # the waiting jobs in info["queue"]; env.waiting() has them without it

    def allocators(self) -> list[str]:
        """The allocators its environment must offer."""
        return [self.allocator]

    def act(self, obs, info, env) -> int:
        raise NotImplementedError


def _waiting(info, env):
    """Every waiting job by the names that formulas use."""
    look = getattr(env, "waiting", None)
    return look() if look else map(job_values, info["queue"])


class FormulaScheduler(Scheduler):
    sees_rows = False
    kept = False                                     # known by a name of the user's own (kept.py)

    @property
    def spec(self) -> str:
        """All that decides what it does, whatever it is called."""
        return self.text + (f" @ {self.allocator}" if self.allocator != "first_fit" else "") + say_limits(self.limits) + upgrade.say(self.machine)

    def __init__(self, text: str, allocator: str = "first_fit", name: str | None = None, about: str = ""):
        self.text, self.allocator = text, allocator
        self._f, self.tree = compile_formula(text), as_tree(text)
        self.name = name or text
        self.about = about or f"Lowest {text} first"
        if allocator != "first_fit":
            self.name += f" @ {allocator}"

    def __getstate__(self):                          # functions do not travel between processes
        return {"text": self.text, "allocator": self.allocator, "name": self.name, "about": self.about, "limits": self.limits, "machine": self.machine}

    def __setstate__(self, state):
        self.__dict__.update(state)
        self._f, self.tree = compile_formula(self.text), as_tree(self.text)

    def act(self, obs, info, env) -> int:
        values = machine_values(info)
        free = values["free"]
        best, best_value = 0, None
        for i, v in enumerate(_waiting(info, env)):
            v["fits"] = 1.0 if v["procs"] <= free else 0.0
            v.update(values)
            x = self._f(v)
            if x == x and (best_value is None or x < best_value):     # x == x: not a NaN
                best, best_value = i, x
        return env.encode(best)


class FunctionScheduler(Scheduler):
    """score(job, machine) from Python. Both have the formula names as attributes."""

    sees_rows = False

    def __init__(self, score, allocator: str = "first_fit", name: str | None = None):
        self.score, self.allocator = score, allocator
        self.name = name or getattr(score, "__name__", "my scheduler").replace("<lambda>", "my scheduler")
        self.about = (score.__doc__ or "").strip().split("\n")[0]
        if allocator != "first_fit":
            self.name += f" @ {allocator}"

    def act(self, obs, info, env) -> int:
        machine = SimpleNamespace(**machine_values(info))
        best, best_value, free, score = 0, None, machine.free, self.score
        for i, v in enumerate(_waiting(info, env)):
            v["fits"] = 1.0 if v["procs"] <= free else 0.0
            try:
                x = score(SimpleNamespace(**v), machine)
            except Exception as exc:
                raise blame(self.name, exc.with_traceback(exc.__traceback__.tb_next or exc.__traceback__)) from exc
            if type(x) is not float and type(x) is not int:
                x = _a_number(x, self.name)
            if x == x and (best_value is None or x < best_value):
                best, best_value = i, x
        return env.encode(best)


def _takes_two(score, name: str) -> None:
    try:
        inspect.signature(score).bind(None, None)
    except TypeError:
        raise RuleError(f"{name}: a scheduler is a function of two things, score(job, machine); this one takes {inspect.signature(score)}") from None
    except ValueError:
        pass                                         # written in C: it does not say


def full_path(path: str) -> str:
    return str(Path(path).resolve())


def contents(path: str) -> dict:
    """What a Python file of the user's own defines."""
    at = full_path(path)
    if not Path(at).is_file():
        raise ValueError(f"there is no file {path}")
    before, sys.stdin = sys.stdin, io.StringIO()      # one that reads its input is a program: nothing is there for it
    try:
        return runpy.run_path(at)
    except Exception as exc:
        raise blame(Path(path).name, exc, at) from exc
    finally:
        sys.stdin = before


def load(path: str, what: str = "score"):
    """One function of it."""
    space = contents(path)
    if not callable(space.get(what)):
        there = sorted(k for k, v in space.items() if inspect.isfunction(v))
        raise ValueError(f"{path} has no function score(job, machine), for a rule, nor decide(state), for an agent" + (f"; it has {', '.join(there)}" if there else "")
                         + (f'. If it reads states from its input, write "run python3 {path}"' if space.get("sys") is sys else ""))
    return space[what]


class FileScheduler(FunctionScheduler):
    """A Python file of the user's own, with score(job, machine)."""

    def __init__(self, path: str, allocator: str = "first_fit"):
        self.path, score = full_path(path), load(path, "score")
        _takes_two(score, Path(path).name)
        super().__init__(score, allocator, Path(path).stem)
        self._alloc = allocator

    def __reduce__(self):
        return _from_file, (self.path, self._alloc, self.limits, self.machine)


def _from_file(path: str, allocator: str, limits: dict, machine: dict) -> FileScheduler:
    return _on(_limited(FileScheduler(path, allocator), limits), machine)


def _on(s: Scheduler, machine: dict) -> Scheduler:
    s.machine = dict(machine)
    s.name += upgrade.say(machine)
    return s


def _limited(s: Scheduler, limits: dict) -> Scheduler:
    s.limits = {**s.limits, **limits}                # a kept rule may have brought one
    s.name += say_limits(limits)
    return s


def reads_rows(agent) -> bool:
    """Whether it may look into info["queue"]: one derived from ours with an act() of its own may."""
    return getattr(agent, "sees_rows", True) or getattr(type(agent), "act", None) not in (FormulaScheduler.act, FunctionScheduler.act)


class RandomScheduler(Scheduler):
    name, about = "random", "Any waiting job, with equal chance: the floor every scheduler should clear"
    sees_jobs = False

    def __init__(self, allocator: str = "first_fit", seed: int = 0):
        self.allocator, self.seed, self.rng = allocator, seed, random.Random(seed)
        if allocator != "first_fit":
            self.name = f"random @ {allocator}"

    def act(self, obs, info, env) -> int:
        return env.encode(self.rng.randrange(len(info["queue"])))


def resolve(spec, files: bool = True, agents: bool = True) -> Scheduler:
    """The scheduler a name, formula, file, function or agent stands for. With files=False
    a file is refused: the web page must not be able to run one. With agents=False so is an agent."""
    if isinstance(spec, Scheduler) or (hasattr(spec, "act") and not isinstance(spec, type)):
        return spec
    if callable(spec):
        _takes_two(spec, getattr(spec, "__name__", "your function"))
        return FunctionScheduler(spec)
    if not isinstance(spec, str):
        raise ValueError(f"not a scheduler: {spec!r}")
    if not edition.AGENTS:
        from . import agents as bridges
        if bridges.take_apart(spec):
            raise ValueError("agents are not in this edition: a scheduler is a name or a formula")
    if agents and edition.AGENTS:
        from . import agents as bridges
        if apart := bridges.take_apart(spec):
            who, tail = bridges.read(apart[0], files), f"fcfs {apart[1]}".strip()
            bare, machine = upgrade.read(tail)
            _, limits = read_limits(bare)
            who = _limited(who, limits) if limits else who
            return _on(who, machine) if machine else who
    bare, machine = upgrade.read(spec)
    if bare != spec:
        return _on(resolve(bare, files, agents), machine)
    bare, limits = read_limits(spec)
    if limits:
        return _limited(resolve(bare, files, agents), limits)
    text, _, allocator = spec.partition("@")
    text, allocator = text.strip(), allocator.strip() or "first_fit"
    if allocator not in ALLOCATORS:
        raise ValueError(f"unknown allocator '{allocator}'; there are: {', '.join(ALLOCATORS)}")
    if text.startswith(kept.PREFIX):
        rule = kept.load(text)
        s = resolve(rule["rule"], files=False)
        s.name, s.about, s.kept = text, rule["about"] or s.about, True
        if "@" in spec:                                                   # what is said here goes before what was kept
            s.allocator, s.name = allocator, f"{text} @ {allocator}"
        return s
    if (text in RULES or text == "random") and not edition.has("rule", text):
        raise ValueError(f"'{text}' is not in this edition, which has {', '.join(edition.RULES)} by name; write its formula instead")
    if text in RULES:
        return FormulaScheduler(RULES[text][0], allocator, text, RULES[text][1])
    if text == "random":
        return RandomScheduler(allocator)
    if text.endswith(".py") and not files:
        raise ValueError("here a scheduler is a name or a formula; use the command line for files")
    if text.endswith(".py"):
        there = contents(text)
        if agents and callable(there.get("decide")) and not callable(there.get("score")):
            return bridges.read(spec, files)
        return FileScheduler(text, allocator)
    try:
        return FormulaScheduler(text, allocator)
    except FormulaError as exc:
        if text.replace("_", "").isalnum() and not text[:1].isdigit():
            raise ValueError(f"unknown scheduler '{text}'. Rules: {', '.join(RULES)}, random; "
                             f"or write a formula. ({exc})") from None
        raise


def listing() -> list[dict]:
    out = [{"name": k, "formula": f, "about": a, "site": k in SITE} for k, (f, a) in RULES.items() if edition.has("rule", k)]
    if edition.has("rule", "random"):
        out.append({"name": "random", "formula": "", "about": RandomScheduler.about, "site": False})
    for name in kept.names():
        try:
            rule = kept.load(name)
            out.append({"name": name, "formula": rule["rule"], "about": rule["about"] or rule["rule"], "site": False, "mine": True})
        except ValueError:
            continue                                                      # a damaged file: the others still work
    return out
