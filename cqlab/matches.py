"""Matches: schedulers on the same scenarios, the same seeds, the same start.

A match is one scheduler on one draw of one scenario. Every scheduler gets the
same draws, so they are compared pair by pair, and the spread over seeds says
how much of a difference is luck.
"""

from __future__ import annotations

import csv
import functools
import itertools
import json
import math
import random
import re
import time
from concurrent.futures import as_completed
from dataclasses import asdict, dataclass, field, replace
from pathlib import Path

from . import scenarios, synthetic
from .version import __version__
from .env import LabEnv, check_react
from . import upgrade, why
from cqbridge import AgentError

from .agents import AgentScheduler
from .schedulers import FormulaScheduler, RandomScheduler, Scheduler, reads_rows, resolve
from .stats import holm, paired, seeds_needed
from .workers import Pool, cores

# key: (label, unit, how it is compared, floor added before taking a ratio)
METRICS = {
    "slowdown": ("Bounded slowdown", "", "ratio", 0.0),
    "wait_h": ("Waiting time", "h", "ratio", 1 / 60),
    "energy_mwh": ("Energy", "MWh", "ratio", 0.0),
    "lost_node_h": ("Node-hours lost to congestion, slow nodes and heat", "node-h", "difference", 0.0),
    "redone_node_h": ("Node-hours of runs that had to be done again", "node-h", "difference", 0.0),
    "timeouts": ("Runs killed at their time limit because they were slowed", "", "difference", 0.0),
    "cost": ("Cost of energy", "", "ratio", 0.0),
    "co2_t": ("CO2", "t", "ratio", 0.0),
    "makespan_h": ("Time to finish", "h", "ratio", 0.0),
    "wait95_h": ("Longest waits: 95% of jobs wait less", "h", "ratio", 1 / 60),
    "turnaround_h": ("Time to result: from sending a job to its end", "h", "ratio", 0.0),
    "delay": ("Delay: time to result, against the undisturbed run time", "", "ratio", 0.0),
    "unfair": ("Unequal treatment of users: Gini index of their slowdowns, 0 to 100", "", "difference", 0.0),
}


@dataclass(frozen=True)
class Rules:
    """How a match is played. The same for everyone in a comparison.

    Both lengths are a number of jobs, or text such as "50%": that many jobs for every
    100 nodes of the machine. None: what suits the machine (see sizes)."""
    jobs: int | str | None = None     # jobs that count, after the warm-up
    warmup: int | str | None = None   # jobs before them, first come, first served: they fill the machine and do not count
    start: float = 0.2         # where in the trace the match begins (a share of it)
    window: int = 0            # waiting jobs a scheduler sees, the oldest first; 0: all of them
    backfill: str = "easy"
    react: bool | str = False            # "40%" of submissions wait for their user's last job to end, the others come at fixed times;
                                         # True: those that wait in the trace
    predictions: str | float = "exact"   # what it knows of a job's power and traffic: also "hidden", or 0.5 for 50% off
    as_before: bool = False              # play as versions up to 0.13 did, to repeat one of their results exactly. They planned after each of
                                         # several events at one instant, placed backfilled jobs on the first free nodes whatever the scheduler's
                                         # placement, gave only 20 waiting jobs a place in conservative backfilling, stopped a plan short when a user
                                         # reached a limit, and let a crowded link or file system carry more than its bandwidth
    go_on: bool | None = None            # jobs keep coming behind those that count, up to twice as many, until the last of these has ended.
                                         # False: nothing more comes, the machine runs empty, and whoever puts large jobs off looks better
                                         # than he is. So it was up to version 0.15, and is with as_before
    settle: int | str = 0                # jobs sent after the scheduler took over that do not count yet, a number or "50%" of the nodes:
                                         # at first it still works off the queue that first come, first served left
    resend: bool | None = None           # a job that its time limit ends only because the machine slowed it is sent again with twice the time,
                                         # as its user would have to. False: it counts as ended, with whatever it got done, so that killing more
                                         # jobs can look better. So it was up to version 0.16, and is with as_before
                                         # and, if not said otherwise, without go_on
    short_sight: bool = False            # a scheduler that is asked step by step (one in Python, "random", and with predictions that are off
                                         # every rule) sees no more waiting jobs than there are up to the last that counts, the oldest. The built-in rules
                                         # saw all. Where the queue got that long, it looked better than it is. So it was in versions 0.16 and 0.17
    midnight: bool | None = None         # every match begins on Monday at midnight by the machine's clock, whatever the hour of its first job.
                                         # Slow hours, prices and the "hour" of a formula then fall anywhere in the users' day. So it was up to
                                         # version 0.18, and is, if not said otherwise, with as_before and without go_on or resend
    same_jobs: bool = False              # take over when the job after the warm-up comes, and count those from there on:
                                         # the same moment and jobs on every machine (compare() sees to it)

    def __post_init__(self):
        object.__setattr__(self, "react", check_react(self.react))      # one way to write each
        object.__setattr__(self, "go_on", not self.as_before and (self.go_on is None or bool(self.go_on)))
        object.__setattr__(self, "resend", not self.as_before and (self.go_on if self.resend is None else bool(self.resend)))
        object.__setattr__(self, "midnight", self.as_before or (not self.resend if self.midnight is None else bool(self.midnight)))


def as_in(version) -> dict:
    """How a version of CQLab played, in what is a choice today: {"as_before": ..., "go_on": ...}."""
    if isinstance(version, str):
        if not re.fullmatch(r"\d+\.\d+(\.\d+)?", version.strip()):
            raise ValueError(f"'{version}' is no version of CQLab: write one such as 0.15")
        version = tuple(map(int, version.strip().split(".")[:2]))
        if not (0, 10) <= version <= tuple(map(int, __version__.split(".")[:2])):
            raise ValueError("versions from 0.10 to this one can be played again")
    return {"as_before": version < (0, 14), "go_on": version >= (0, 16), "resend": version >= (0, 17), "short_sight": (0, 16) <= version < (0, 18), "midnight": version < (0, 19)}


def fair(rules: Rules, agents: list) -> Rules:
    """With different machines among them, everyone counts the same jobs."""
    return replace(rules, same_jobs=True) if any(getattr(a, "machine", None) for a in agents) else rules


def sizes(scenario, rules: Rules = Rules()) -> tuple[int, int]:
    """(jobs that count, warm-up jobs) on this scenario's machine.

    A large machine takes more jobs to fill: until it is full, every scheduler looks good.
    Where nothing is said, the warm-up is the share of its nodes after which a machine of
    this kind is about as full as if it had always been running."""
    s = scenarios.get(scenario)
    usual_jobs, usual_warmup = scenarios.usual(s)
    return (scenarios.length("jobs", usual_jobs if rules.jobs is None else rules.jobs, s.nodes),
            scenarios.length("warmup", usual_warmup if rules.warmup is None else rules.warmup, s.nodes))


BEHIND, MOST_BEHIND = 2, 20_000      # so many times as many jobs as count may come behind them, and so many at most (docs/STATISTICS.md)


def settling(scenario, rules: Rules) -> int:
    """Jobs sent after the warm-up that do not count yet."""
    return scenarios.length("settle", rules.settle, scenarios.get(scenario).nodes)


def needed(scenario, rules: Rules = Rules()) -> int:
    """The most jobs a match can come to: warm-up, settling in, those that count, and those that keep coming behind."""
    count, warmup = sizes(scenario, rules)
    return warmup + settling(scenario, rules) + count + (min(BEHIND * count, MOST_BEHIND) if rules.go_on else 0)


def behind(scenario, rules: Rules, total: int, jobs: int, start: float = 0) -> int:
    """How many more may come behind the `jobs` of a match, in a trace of `total`. A generated one is long
    enough; the last stretches of a recorded one have fewer behind them, the very last none."""
    left = total - jobs - (int(start) if scenarios.get(scenario).recorded else 0)
    return min(BEHIND * sizes(scenario, rules)[0], MOST_BEHIND, max(0, left)) if rules.go_on else 0


def opening(scenario, seed: int, rules: Rules, total: int) -> tuple[int, int, float]:
    """(jobs up to the last that counts, warm-up, start) of one match.

    A generated scenario draws new jobs for every seed. A recorded trace has only its
    own, so there a seed is a stretch of it: seed 3 is the third. Playing the same
    stretch again would look like more evidence and be none."""
    count, warmup = sizes(scenario, rules)
    count += settling(scenario, rules)
    jobs, asked = min(count + warmup, total), warmup
    if jobs < count + warmup:                              # only a trace too short for the rules bends them
        warmup = min(warmup, jobs // 2)
    if not scenarios.get(scenario).recorded:
        return jobs, warmup, rules.start
    room = stretches(scenario, rules, total)
    if not 1 <= seed <= room:
        if jobs < count + asked:
            raise ValueError(f"{scenarios.get(scenario).name} has {total:,} jobs, and one match would take {count + asked:,}, {asked:,} of them to fill the machine: "
                             "use one seed, or say how many with --warmup and --jobs")
        raise ValueError(f"{scenarios.get(scenario).name} has {total:,} jobs, enough for {room} separate match{'es' if room > 1 else ''} of {jobs:,}: "
                         f"use {f'seeds 1 to {room}' if room > 1 else 'one seed'}, or shorter matches")
    return jobs, warmup, (seed - 1) * jobs


def stretches(scenario, rules: Rules, total: int) -> int:
    """How many separate matches a recorded trace of `total` jobs is enough for."""
    jobs = min(sum(sizes(scenario, rules)) + settling(scenario, rules), total)
    return max(1, total // jobs)


TRIALS = 200               # most trials of one seed value


def draws(seed: int = 1, trials: int = 5, scenario=(), rules: Rules = Rules()) -> list[int]:
    """The draws that a seed value stands for, one a trial: the same for the same value, others for
    every other. Seed 1 is draws 1, 2, 3 and on, seed 2 is draws 201, 202 and on. compare() and
    record() take these numbers.

    A recorded trace has only so many stretches. With one among the scenarios a seed value says which
    of them are played: 1 the first ones, any other a choice of its own."""
    if isinstance(seed, bool) or not isinstance(seed, int) or not 1 <= seed < 10 ** 6:
        raise ValueError("a seed value is a whole number from 1 to 999,999")
    if not 1 <= trials <= TRIALS:
        raise ValueError(f"between 1 and {TRIALS} trials")
    places = [scenario] if isinstance(scenario, (str, Path, scenarios.Scenario)) else list(scenario)
    recorded = [scenarios.get(p) for p in places if scenarios.get(p).recorded]
    if not recorded:
        return [(seed - 1) * TRIALS + k for k in range(1, trials + 1)]
    room = {p.name: stretches(p, rules, scenarios.config(p, 1)[2]) for p in recorded}
    name = min(room, key=room.get)
    if trials > room[name]:
        raise ValueError(f"{name} is long enough for {room[name]} separate match{'es' if room[name] > 1 else ''} of this length: "
                         "choose fewer trials or shorter matches")
    return list(range(1, trials + 1)) if seed == 1 else sorted(random.Random(seed).sample(range(1, room[name] + 1), trials))


def seed_value(board: "Board") -> int | None:
    """The seed value a comparison was made with; None if its draws were chosen otherwise."""
    if isinstance(board.made_with.get("seed"), int):
        return board.made_with["seed"]
    first = board.seeds[0] if board.seeds else 0
    whole = first and (first - 1) % TRIALS == 0 and len(board.seeds) <= TRIALS and board.seeds == list(range(first, first + len(board.seeds)))
    return (first - 1) // TRIALS + 1 if whole else None


@functools.lru_cache(maxsize=8)
def _kinds(scenario: scenarios.Scenario, seed: int, jobs: int) -> dict[int, str]:
    return scenarios.applications(scenario, seed, jobs)


def play(scheduler, scenario, seed: int, rules: Rules = Rules(), recording: dict | None = None, _jobs: bool = False, _links: bool = False, _pause=None) -> dict:
    """One match. Returns the result with the names of who played what. A dict
    given as `recording` is filled with everything that happened (see record)."""
    agent = resolve(scheduler)
    rules = fair(rules, [agent])
    began = time.perf_counter()
    total = scenarios.config(scenario, seed, needed(scenario, rules))[2]
    jobs, warmup, start = opening(scenario, seed, rules, total)
    after, settle = behind(scenario, rules, total, jobs, start), min(settling(scenario, rules), jobs - warmup - 1)
    # An agent of your own gets arrays of a fixed size, so its view has to end somewhere.
    window = rules.window or (jobs + (0 if rules.short_sight else after) if isinstance(agent, Scheduler) else getattr(agent, "window", 32))
    with LabEnv(scenario, seed, jobs=jobs - warmup, warmup=warmup, start=start, after=after, settle=settle, resend=rules.resend,
                window=window, backfill=rules.backfill, record=recording is not None, record_links=_links,
                predictions=rules.predictions, react=rules.react, as_before=rules.as_before, midnight=rules.midnight, running=getattr(agent, "sees_running", True),
                brief=not getattr(agent, "sees_jobs", True), rows=reads_rows(agent), observe=getattr(agent, "sees_obs", True), user_limits=getattr(agent, "limits", None), machine=getattr(agent, "machine", None), warm_by="arrived" if rules.same_jobs else "started",
                allocators=agent.allocators() if hasattr(agent, "allocators") else ["first_fit"], pause=_pause) as env:
        obs, info = env.reset()
        filled, talked, goodbye = env.filled, None, None
        if env.cut:
            pass
        elif isinstance(agent, AgentScheduler):
            if info["queue"]:
                info, talked, goodbye = agent.play(env, info)
        elif isinstance(agent, FormulaScheduler) and agent.tree is not None and env.predictions == "exact" and not rules.window and info["queue"]:
            info = env.run(agent.tree, agent.allocator)
        elif type(agent) is RandomScheduler and 0 <= agent.seed < 2 ** 32 and not rules.window and info["queue"] and (env.counting or not agent.limits):
            # (Elsewhere sums over the match would be added up in another order than step by step: another last digit.)
            info = env.run(None, agent.allocator, lots=agent.seed)
        else:
            done = False
            while not done and info["queue"]:
                obs, _, ended, cut, info = env.step(agent.act(obs, info, env))
                done = ended or cut
        if env.cut:
            if goodbye:
                goodbye()
            recording.update(env.recording())
            return {"scheduler": agent.name, "scenario": scenarios.get(scenario).name, "seed": seed, "partial": True, "warmup": warmup, "filled": filled}
        result = info.get("result") or env.result()
        jobs_ended = env.outcomes(all_jobs=rules.same_jobs or env.counting)     # with users who react, a fast machine ends some of them early
        if env.counting:
            result = env.counted()
            jobs_ended = {key: [x for x, yes in zip(v, jobs_ended["counted"]) if yes] for key, v in jobs_ended.items()}
        elif rules.same_jobs:
            counted = [k for k, place in enumerate(jobs_ended["order"]) if place >= warmup]
            jobs_ended = {key: [v[k] for k in counted] for key, v in jobs_ended.items()}
            n = max(1, len(counted))
            result.update(jobs=len(counted), wait_h=math.fsum(jobs_ended["wait"]) / 3600 / n, slowdown=math.fsum(jobs_ended["bsld"]) / n,
                          lost_node_h=math.fsum(x for c in why.CAUSES for x in jobs_ended["lost_" + c]) / 3600)
        result.update(warmup=warmup, filled=filled, **({"agent": talked} if talked else {}))
        result.update(why.keep(jobs_ended, _kinds(scenarios.get(scenario), seed, jobs), env.total_procs - env.added_procs))
        if goodbye:
            goodbye(result)
        if _jobs:                                      # for compare(), which sets them beside the reference's
            result["_jobs"] = {k: jobs_ended[k] for k in ("id", "user", "wait")}
        if recording is not None:
            recording.update(env.recording())
            if rules.same_jobs and not env.counting:
                ended = env.outcomes(all_jobs=True)
                recording["not_counted"] = [i for i, place in zip(ended["id"], ended["order"]) if place < warmup]
    return {"scheduler": getattr(agent, "name", str(scheduler)), "scenario": scenarios.get(scenario).name, "seed": seed,
            **result, "seconds": time.perf_counter() - began}


def record(scheduler, scenario="baseline", seed: int = 1, rules: Rules = Rules(), links: bool = False, on_piece=None) -> dict:
    """One match with everything that happened in it, to look at or to analyse:

      match       the result, as play() gives it
      machine     nodes (rack, network group, speed, watts), links, file system
      jobs        what each job asked for; "app" is its kind of application
      runs        where and when it ran, and what slowed it
      power       the machine's draw at every change
      conditions  file system, heat and stretch at every change ; with links=True also
                  "uplinks", every network link's load. Without: the sum over the runs then on
                  its group, of their "uplinks" in GB/s, over the machine's uplink_gbs
                  (and, where the machine has "detours", of what passes through it)
      windows     nodes down; requeues: jobs sent back to the queue
      took_over   when the scheduler took over from the warm-up; the first warm_runs
                  runs were started before that and do not count

    Times are seconds from the first job's submission. json.dumps() can save it.

    on_piece(piece, started) is called on the way with piece(), which gives the same for the part played so
    far, and the number of jobs started. If it returns False the match ends there, and match["partial"] says so.
    """
    out: dict = {}
    place, count = scenarios.get(scenario), needed(scenario, rules)
    name, begun = resolve(scheduler).name if on_piece else "", [0]

    def finish(match: dict, rec: dict) -> dict:
        kinds = scenarios.applications(scenario, seed, count)
        for job in rec["jobs"]:
            if job["id"] in kinds:
                job["app"] = kinds[job["id"]]
        if place.generated:                            # how its cabinets stand, for the picture
            m = synthetic.machine_spec(scenarios.model(place))
            rec["machine"]["floor"] = {**m["floor"], "cabinets": synthetic.cabinets_of(m)}      # without what an upgrade adds
            if "wires" in m:
                rec["machine"]["wires"] = m["wires"]
        if match.get("partial") and "not_counted" not in rec and fair(rules, [resolve(scheduler)]).same_jobs:
            rec["not_counted"] = [j["id"] for j in sorted(rec["jobs"], key=lambda j: j["submit"])[:sizes(scenario, rules)[1]]]
        return {"match": match, "rules": asdict(rules), **rec}

    def pause(env):
        begun[0] = env.begun
        piece = lambda: finish({"scheduler": name, "scenario": place.name, "seed": seed, "partial": True, "warmup": env.warmup}, env.recording())
        return on_piece(piece, begun[0])

    return finish(play(scheduler, scenario, seed, rules, out, _links=links, _pause=pause if on_piece else None), out)


def _play(task):
    return play(*task, _jobs=True)


def _alone(task):
    return play(*task)


def _beside(played: list[dict | None], reference: str) -> None:
    """Every match beside the reference's on the same jobs, and then forget the single jobs."""
    base = {(m["scenario"], m["seed"]): m["_jobs"] for m in played if m and m["scheduler"] == reference}
    for m in played:
        if m and m["scheduler"] != reference and (m["scenario"], m["seed"]) in base:
            m["against"] = why.side_by_side(m["_jobs"], base[m["scenario"], m["seed"]])
    for m in played:
        if m:
            m.pop("_jobs", None)


def _make(task):
    scenarios.config(*task)


def play_all(tasks: list[tuple], workers: int | None = None, on_result=None, stop=None, on_made=None, one=_play, on_each=None) -> list[dict | None]:
    """Many matches at once. tasks: (scheduler, scenario, seed, rules). `stop()` may end
    it early; matches not played by then are None. Their traces are made first, once
    each, and on_made(n, total) counts them. on_each(number of the task, its match) is told of every one."""
    workers = max(1, min(len(tasks), workers or cores()))
    results: list = [None] * len(tasks)
    with Pool(workers) as pool:
        traces = dict.fromkeys((scenarios.get(t[1]), t[2], needed(t[1], t[3])) for t in tasks)
        for n, future in enumerate(as_completed([pool.submit(_make, t) for t in traces]), start=1):
            future.result()
            if on_made:
                on_made(n, len(traces))
            if stop and stop():
                return results
        waiting = {pool.submit(one, t): i for i, t in enumerate(tasks)}
        for n, future in enumerate(as_completed(waiting), start=1):
            try:
                results[waiting[future]] = future.result()
            except AgentError:
                if stop and stop():                    # it was sent away in the middle of its match
                    break
                raise
            if on_each:
                on_each(waiting[future], results[waiting[future]])
            if on_result:
                on_result(n, len(tasks), results[waiting[future]])
            if stop and stop():
                break                                  # leaving the pool cancels the rest
    return results


@dataclass
class Board:
    """The outcome of a comparison."""
    reference: str
    schedulers: list[str]
    scenarios: list[str]
    seeds: list[int]
    rules: dict
    matches: list[dict] = field(repr=False)
    made_with: dict = field(default_factory=dict)      # versions of CQLab and of the generated dataset
    doubts: dict = field(default_factory=dict, repr=False)      # the same with our assumptions changed: doubts.py

    @property
    def foresaw(self) -> bool:
        """Made before CQLab 0.10, when backfilling knew how long jobs would really run."""
        return self.version < (0, 10) and self.rules.get("backfill", "easy") != "none"

    @property
    def version(self) -> tuple:
        return tuple(int(x) for x in re.findall(r"\d+", str(self.made_with.get("cqlab", "0")))[:2])

    @property
    def repeatable(self) -> bool:
        """Whether today's CQLab can play its matches again: the same jobs, on the networks of since 0.13."""
        return self.version >= (0, 13) and self.made_with.get("dataset") == synthetic.VERSION

    def as_played(self) -> Rules:
        """Its rules, with what was not yet a choice in the version that made it."""
        known = {k: v for k, v in self.rules.items() if k in Rules.__dataclass_fields__}
        return Rules(**{**as_in(self.version), **known})

    def _value(self, scheduler: str, scenario: str, seed: int, metric: str) -> float | None:
        for m in self.matches:
            if m["scheduler"] == scheduler and m["scenario"] == scenario and m["seed"] == seed:
                return m[metric]
        return None

    def table(self, metric: str = "slowdown") -> list[dict]:
        """One row per scheduler and scenario, and one for "all": the mean, and the
        change from the reference with its 95% interval. `clear` is True where the
        change survives Holm's correction over every row of this table."""
        label, unit, kind, floor = METRICS[metric]
        if any(metric not in m for m in self.matches):
            return []                                  # made before this was measured
        if metric == "redone_node_h" and not any(m[metric] for m in self.matches):
            return []                                  # nothing was cut short here
        index = {(m["scheduler"], m["scenario"], m["seed"]): m[metric] for m in self.matches}
        rows = []
        for who in self.schedulers:
            per_seed: dict[int, list[float]] = {}
            for where in self.scenarios:
                seeds = [s for s in self.seeds if (who, where, s) in index and (self.reference, where, s) in index]
                if not seeds:
                    continue
                mine = [index[who, where, s] for s in seeds]
                base = [index[self.reference, where, s] for s in seeds]
                if kind == "ratio":
                    if min(base) + floor <= 0 or min(mine) + floor <= 0:
                        continue                       # nothing to compare: no prices in this scenario, say
                    diff = [math.log((a + floor) / (b + floor)) for a, b in zip(mine, base)]
                else:
                    diff = [a - b for a, b in zip(mine, base)]
                for s, d in zip(seeds, diff):
                    per_seed.setdefault(s, []).append(d)
                rows.append(self._row(who, where, sum(mine) / len(mine), diff, kind))
            whole = [d for d in per_seed.values() if len(d) == len([r for r in rows if r["scheduler"] == who])]
            if len(self.scenarios) > 1 and whole:
                rows.append(self._row(who, "all", None, [sum(d) / len(d) for d in whole], kind))
        tested = [r for r in rows if r["scheduler"] != self.reference]
        for r, p in zip(tested, holm([r["p"] for r in tested])):
            r["p_adjusted"] = p
            r["clear"] = p is not None and p < 0.05
            # How many seeds would show a difference like this one, four times in five,
            # if it is real. For planning fresh matches, not for judging these.
            r["seeds_needed"] = None if r["clear"] else seeds_needed(r["each"], 0.05 / len(tested))
        for r in rows:
            if kind == "ratio":
                r["each"] = [math.exp(d) - 1 for d in r["each"]]
        return rows

    def _row(self, who, where, mean, diff, kind) -> dict:
        stat = paired(diff)
        out = {"scheduler": who, "scenario": where, "mean": mean, "seeds": len(diff), "p": stat["p"],
               "p_adjusted": None, "clear": False, "seeds_needed": None, "each": diff}
        for key in ("mean", "low", "high"):
            x = stat[key]
            out["change" if key == "mean" else f"change_{key}"] = \
                None if x is None else math.exp(x) - 1 if kind == "ratio" else x
        return out

    def why(self, scheduler: str, scenario: str | None = None) -> dict:
        """Why it did better or worse than the reference: see why.explain. "words" says it."""
        return why.explain(self, scheduler, scenario)

    def ranking(self, metric: str = "slowdown") -> list[dict]:
        where = "all" if len(self.scenarios) > 1 else self.scenarios[0]
        return sorted((r for r in self.table(metric) if r["scenario"] == where), key=lambda r: r["change"])

    def __str__(self) -> str:
        return self.text()

    def plot(self, metric: str = "slowdown", scenario: str | None = None):
        """A picture of the changes from the reference with their 95% intervals: blue clearly lower, orange clearly
        higher, grey not clear. Small dots are the trials, or with several scenarios the scenarios. show.Picture"""
        from . import show
        if metric not in METRICS:
            raise ValueError(f"unknown metric '{metric}'; there are: {', '.join(METRICS)}")
        where = scenario and scenarios.get(scenario).name or ("all" if len(self.scenarios) > 1 else self.scenarios[0])
        table, (label, unit, kind, _) = self.table(metric), METRICS[metric]
        rows = []
        for r in sorted((r for r in table if r["scenario"] == where and r["scheduler"] != self.reference), key=lambda r: r["change"]):
            parts = [x["change"] for x in table if x["scheduler"] == r["scheduler"] and x["scenario"] != "all"] if where == "all" else r["each"]
            rows.append({"name": r["scheduler"], "value": r["change"], "low": r["change_low"], "high": r["change_high"], "each": parts, "tone": show.OPEN if not r["clear"] else show.GOOD if r["change"] < 0 else show.BAD,
                         "hint": "clear, counting every comparison" if r["clear"] else "not clear, counting every comparison"})
        if not rows:
            raise ValueError("there is nothing to draw: nobody beside the reference, or not measured here")
        return show.intervals(rows, f"{label.split(':')[0]}: change from {self.reference}", (f"{len(self.scenarios)} scenarios together" if where == "all" else where) + f", {len(self.seeds)} trials, 95% intervals. Blue and orange are clear, hollow dots are not.", ratio=kind == "ratio")

    def dashboard(self, browser: bool = True, wait: bool | None = None) -> str:
        """Open this result on CQLab's page in the browser: every chart, table, reason and match. Returns the address.
        In a script it waits until Ctrl-C, as the page ends with the script (show.open_page)."""
        from . import show
        return show.open_page(send=(f"{' '.join(self.schedulers)[:30]} {time.strftime('%H.%M.%S')}", self.to_dict()), browser=browser, wait=wait)

    def _repr_html_(self) -> str:
        """In a notebook: the picture, and the table under it."""
        from . import show
        rows = [[r["scenario"], r["scheduler"], "" if r["mean"] is None else f"{r['mean']:.2f}", "(reference)" if r["scheduler"] == self.reference else f"{100 * r['change']:+.1f}%", "" if r["change_low"] is None or r["scheduler"] == self.reference else f"{100 * r['change_low']:+.1f} to {100 * r['change_high']:+.1f}%", "clear" if r["clear"] else ""] for r in self.table()]
        picture = self.plot().svg if len(self.schedulers) > 1 else ""
        return picture + show.table_html(["scenario", "scheduler", "slowdown", "change", "95% interval", ""], rows)

    def text(self, metric: str = "slowdown") -> str:
        label, unit, kind, _ = METRICS[metric]
        fmt = (lambda x: f"{x * 100:+.1f}%") if kind == "ratio" else (lambda x: f"{x:+.1f}")
        rows = self.table(metric)
        width = max(len(s) for s in self.schedulers) + 2
        out = [f"{label}: change from {self.reference}, over {len(self.seeds)} seed(s). Lower is better.",
               "[ ] 95% interval; * clear after correcting for the number of comparisons.",
               *(["Made before CQLab 0.10, when backfilling knew run times in advance: do not set it beside newer results."] if self.foresaw else [])]
        for where in self.scenarios + (["all"] if len(self.scenarios) > 1 else []):
            out.append(f"\n{where if where != 'all' else 'all scenarios together'}")
            for r in sorted((r for r in rows if r["scenario"] == where), key=lambda r: r["change"]):
                mean = "" if r["mean"] is None else f"{r['mean']:>10.2f} {unit:<7}"
                if r["scheduler"] == self.reference:
                    out.append(f"  {r['scheduler']:<{width}}{mean}  (reference)")
                    continue
                span = "" if r["change_low"] is None else f"  [{fmt(r['change_low'])}, {fmt(r['change_high'])}]"
                out.append(f"  {r['scheduler']:<{width}}{mean}{fmt(r['change']):>9}{span}{' *' if r['clear'] else ''}")
        return "\n".join(out)

    def to_dict(self) -> dict:
        return asdict(self)

    def save(self, path: str | Path) -> Path:
        """.json keeps everything and can be loaded again; .csv is one row per match."""
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        if path.suffix.lower() == ".csv":
            with open(path, "w", newline="", encoding="utf-8") as fh:
                w = csv.DictWriter(fh, fieldnames=[k for k, v in self.matches[0].items() if not isinstance(v, dict)], extrasaction="ignore")
                w.writeheader()
                w.writerows(self.matches)
        else:
            path.write_text(json.dumps(self.to_dict(), separators=(",", ":")), encoding="utf-8")
        return path

    @classmethod
    def load(cls, path: str | Path) -> "Board":
        return cls.read(Path(path).read_text(encoding="utf-8"), Path(path).name)

    @classmethod
    def read(cls, text: str, name: str = "this") -> "Board":
        """The same from the text of a file."""
        try:
            said = json.loads(text)
            assert all(isinstance(said[k], list) and said[k] and all(isinstance(x, kind) for x in said[k]) for k, kind in (("schedulers", str), ("scenarios", str), ("seeds", int), ("matches", dict)))
            assert said["reference"] in said["schedulers"] and isinstance(said["rules"], dict) and isinstance(said.get("made_with", {}), dict) and isinstance(said.get("doubts", {}), dict)
            for m in said["matches"]:
                assert isinstance(m["scheduler"], str) and isinstance(m["scenario"], str) and isinstance(m["seed"], int)
                assert all(type(m[k]) in (int, float) and math.isfinite(m[k]) for k in METRICS if k in m)
            board = cls(**said)
        except (ValueError, KeyError, TypeError, AssertionError, RecursionError):
            raise ValueError(f"{name} is damaged, or no result of CQLab") from None
        if board.version < (0, 11) and isinstance(board.rules.get("jobs"), int):
            board.rules = {**board.rules, "jobs": board.rules["jobs"] - board.rules.get("warmup", 0)}      # it used to include the warm-up
        return board


def compare(schedulers, scenario="baseline", seeds=5, reference=None, rules: Rules = Rules(),
            workers: int | None = None, on_result=None, stop=None, on_made=None) -> Board:
    """Every scheduler on every scenario and seed. Once stop() says so, the seeds that
    are complete by then are what it returns, perhaps none.

    seeds      a number (seeds 1 to n) or a list
    reference  who the others are measured against (default: the first scheduler)
    """
    chosen = [schedulers] if isinstance(schedulers, str) or callable(schedulers) else list(schedulers)
    agents = [resolve(s) for s in chosen]
    names = [a.name for a in agents]
    if len(set(names)) != len(names):
        raise ValueError("two schedulers have the same name: " + ", ".join(sorted({n for n in names if names.count(n) > 1})))
    places = [scenario] if isinstance(scenario, (str, Path, scenarios.Scenario)) else list(scenario)
    places = [scenarios.get(p) for p in places]
    draws = list(range(1, seeds + 1)) if isinstance(seeds, int) else list(seeds)
    if not draws or not places or not agents:
        raise ValueError("nothing to compare: give at least one scheduler, scenario and seed")
    who = names[0] if reference is None else resolve(reference).name
    if who not in names:
        agents.insert(0, resolve(reference))
        names.insert(0, who)
    rules = fair(rules, agents)
    lengths = {sizes(p, rules) for p in places}
    if len(lengths) == 1:                              # in numbers where they are the same everywhere
        rules = replace(rules, jobs=min(lengths)[0], warmup=min(lengths)[1])
    for p in places:
        if p.recorded:                                 # say so before the first match, not at the last
            total = scenarios.config(p, 1)[2]
            for s in draws:
                opening(p, s, rules, total)
        for a in agents:                               # and what no machine can do
            if getattr(a, "machine", None):
                upgrade.apply(*scenarios.config(p, draws[0])[:2], a.machine)
    tasks = [(a, p, s, rules) for s in draws for p in places for a in agents]       # seed by seed: see stop
    played = play_all(tasks, workers, on_result, stop, on_made)
    _beside(played, who)
    if None in played:
        # Stopped: keep the first seeds, up to the one that somebody has not finished. Later ones that are complete would be
        # the quick ones of those under way, and quick means quiet: that would make everything look better.
        missing = {t[2] for t, m in zip(tasks, played) if m is None}
        whole = set(itertools.takewhile(lambda s: s not in missing, draws))
        draws, played = [s for s in draws if s in whole], [m for t, m in zip(tasks, played) if t[2] in whole]
    made = {"cqlab": __version__, "dataset": synthetic.VERSION}
    if any(getattr(a, "kept", False) for a in agents):
        made["rules"] = {a.name: a.spec for a in agents if getattr(a, "kept", False)}    # what a name of one's own stood for
    return Board(who, names, [p.name for p in places], draws, asdict(rules), played, made)
