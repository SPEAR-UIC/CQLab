"""The environment: pick which waiting job goes next, and where."""

from __future__ import annotations

import json
import math
import random
import re
from pathlib import Path
from typing import Any, Callable, Union

from . import scenarios, upgrade
from .engine import Engine
from .formula import job_values

try:
    import numpy as np
except ImportError:
    np = None
try:
    import gymnasium
    _Base: Any = gymnasium.Env
except ImportError:
    gymnasium = None
    _Base = object

# One row per waiting job, scaled to roughly 0..1.
JOB_FEATURES = [
    "present",          # 1 for a job, 0 for an empty row
    "size",             # procs / machine procs
    "walltime",         # requested time / 24 h
    "waited",           # time in queue / 24 h
    "fits",             # 1 if enough procs are free right now (placement may still refuse)
    "memory",           # memory per node / largest node memory
    "power",            # its draw / machine peak draw
    "network",          # GB/s per node / node bandwidth
    "comm_share",       # share of its run time spent communicating
    "neighbor",         # 1 if it only talks to neighbours
    "files",            # GB/s to the file system / its bandwidth, capped at 4
    "io_share",         # share of its run time spent on files
]
# The machine as a whole.
MACHINE_FEATURES = [
    "free",             # free procs / machine procs
    "largest_group",    # free procs in the emptiest network group (or rack) / group size
    "queue_length",     # waiting jobs / window, capped at 4
    "running",          # running jobs / 100, capped at 4
    "power",            # draw / machine peak
    "power_headroom",   # (cap - draw) / machine peak; 1 without a cap
    "price",            # price of electricity / its highest value so far
    "carbon",           # grid carbon intensity / its highest value so far
    "uplink_max",       # load / capacity of the busiest uplink, capped at 4
    "uplink_mean",
    "files",            # load / bandwidth of the file system, capped at 4
    "stretch",          # mean run-time stretch of running jobs - 1
    "system_speed",
    "heat",             # (hottest node - 40 C) / 60
    "hour_sin", "hour_cos",
]
# What one step cost or achieved. A reward is any weighted sum of these.
OBJECTIVES = {
    "wait_s": "seconds waited by the jobs that started",
    "bsld10": "bounded slowdown of the jobs that finished",
    "energy_j": "joules drawn by the nodes",
    "cost": "price of that energy",
    "co2_g": "grams of CO2 of that energy",
    "extra_node_s": "node seconds lost to slow nodes, congestion and heat",
    "started": "jobs started",
    "finished": "jobs finished",
    "timeouts": "jobs killed at their walltime only because they were slowed",
    "redone_node_s": "node seconds of runs that a failure, or with resend the walltime, cut short",
    "restarts": "how often a failure did",
}
ALLOCATORS = ["first_fit", "best_fit", "contiguous", "rack_aware", "group_aware", "fastest", "compact"]
Reward = Union[dict, Callable[[dict, dict], float]]


def check_predictions(x) -> str | float:
    if x in ("exact", "hidden"):
        return x
    try:
        x = float(x)
    except (TypeError, ValueError):
        x = -1.0
    if not 0 <= x <= 5:
        raise ValueError('predictions must be "exact", "hidden" or an error between 0 and 5, such as 0.5 for about 50%')
    return x or "exact"


def check_react(x) -> bool | str:
    """Who waits for an earlier job: False nobody, True those that do in the trace, "40%" that share of submissions."""
    if x is None or isinstance(x, bool):
        return bool(x)
    m = re.fullmatch(r"\s*(\d+(?:\.\d*)?)\s*%\s*", x) if isinstance(x, str) and len(x) < 40 else None
    if not m or float(m.group(1)) > 100:
        raise ValueError('who waits (react) must be True, False or a share of submissions from "0%" to "100%"')
    return f"{float(m.group(1)):g}%" if float(m.group(1)) else False


class LabEnv(_Base):
    """A scheduling match, step by step.

    scenario    "network_heavy", "giant/heat_wave", or an experiment config (.json)
    seed        which draw of the scenario
    jobs        jobs per episode, after the warm-up (None = the whole trace)
    warmup      this many jobs before them are scheduled first-come first-served, so that
                the agent takes over a busy machine; what they cost before that is not
                counted. A number, or a share of the nodes such as "50%"
    after       so many jobs more come behind them, to keep the machine busy, and do not count: the
                episode ends when the `jobs` have ended. counted() is then the result
    settle      so many of the `jobs`, the first, do not count either
    resend      a job killed at its walltime only because the machine slowed it is sent again, asking for
                twice the time, and has ended when it got through. False: it counts as ended
    start       index of the first job, or a share of the trace if below 1
    window      how many waiting jobs the agent sees and may pick from
    reward      weights over OBJECTIVES, e.g. {"wait_s": -1/3600, "cost": -0.1},
                or a function (delta, info) -> float
    backfill    around a picked job that has to wait: "easy", "conservative", "none". The plan
                takes the time each job asked for; how long it will run nobody knows
    allocators  if given, the action also chooses the placement (see encode)
    allow_wait  adds an action that starts nothing until the next event
    random_start  start each episode at a random job, by the seed given to reset()
    max_steps   truncate episodes after this many steps
    predictions  what is known beforehand of a job's power, network, file and memory
                use: "exact", "hidden", or how far off, e.g. 0.5 for about 50%. Run times
                are never known. What the jobs really do is the same in every case
    react       users react: "40%" of submissions are sent when their user's last job has ended
                here, not when they were sent in the trace; the others at their fixed times.
                True: those that the trace says follow another job
    as_before   play as versions up to 0.13 did, to repeat their results exactly: see Rules
    midnight    every episode begins on Monday at midnight by the machine's clock, as up to version 0.18.
                Otherwise the clock is that of the trace: info["clock"] seconds after Monday, midnight, at
                time 0. Hourly prices, slow hours and "hour" follow it
    user_limits  what one user may have running at once, e.g. {"jobs": 10, "nodes": 0.25}
                (nodes as a share of the machine). Holds from when you take over. Jobs held
                back are not shown
    machine     what is different about the machine, e.g. {"nodes": 20} for 20% more (upgrade.PARTS)
    warm_by     when you take over: once `warmup` jobs have "started", or when the job after
                them has "arrived", which is the same moment on every machine
    running, brief, rows, observe   to save time: False leaves out info["running"], brief=True all of a
                waiting job but its number, rows=False the same from info["queue"], while waiting()
                still has it, and observe=False obs
    record      keep everything that happens, for recording(); record_links=False leaves out every link's
                load at every change, which follows from the runs' own "uplinks" and fills most of it
    pause       a function called with the environment after about every `every` jobs that started, also while the machine
                fills or a formula plays to the end: to look at recording() on the way. If it returns False
                the match ends there, and `cut` is True
    invalid     an action on an empty row: "error", or "oldest" to take the oldest
                job and set info["invalid_action"], for learners without a mask
    """

    metadata = {"render_modes": []}

    def __init__(self, scenario="baseline", seed: int = 1, *, jobs: int | None = None, warmup: int | str = 0,
                 start: float = 0, window: int = 32, reward: Reward | None = None, backfill: str = "easy",
                 allocators: list[str] | None = None, allow_wait: bool = False, random_start: bool = False,
                 max_steps: int | None = None, invalid: str = "error", record: bool = False, predictions: str | float = "exact", react: bool | str = False, as_before: bool = False, midnight: bool = False,
                 running: bool = True, brief: bool = False, rows: bool = True, observe: bool = True, record_links: bool = True,
                 after: int = 0, settle: int = 0, resend: bool = False,
                 user_limits: dict | None = None, machine: dict | None = None, warm_by: str = "started",
                 pause: Callable | None = None, every: int = 250,
                 engine: str | None = None):
        if backfill not in ("none", "easy", "conservative"):
            raise ValueError("backfill must be 'none', 'easy' or 'conservative'")
        if invalid not in ("error", "oldest"):
            raise ValueError("invalid must be 'error' or 'oldest'")
        if warm_by not in ("started", "arrived"):
            raise ValueError("warm_by must be 'started' or 'arrived'")
        if window < 1:
            raise ValueError("window must be at least 1")
        self.predictions = check_predictions(predictions)
        unknown = set(allocators or []) - set(ALLOCATORS)
        if unknown:
            raise ValueError(f"unknown allocator(s) {sorted(unknown)}; choose from {ALLOCATORS}")
        self.reward = {"wait_s": -1.0 / 3600.0} if reward is None else reward
        if isinstance(self.reward, dict) and set(self.reward) - set(OBJECTIVES):
            raise ValueError(f"unknown objective(s) {sorted(set(self.reward) - set(OBJECTIVES))}; "
                             f"choose from {sorted(OBJECTIVES)}")
        self.scenario, self.seed = scenarios.get(scenario), seed
        warmup = scenarios.length("warmup", warmup, self.scenario.nodes)
        jobs = jobs + warmup if jobs else None
        after = max(0, int(after)) if jobs else 0
        self._cfg, self._cwd, self.trace_jobs = scenarios.config(self.scenario, seed, (jobs or 0) + after, jobs or 0)
        self.react = check_react(react)
        if isinstance(self.react, str):
            self._cfg = {**self._cfg, "swf_path": str(scenarios.waiting(self.scenario, seed, Path(self._cwd) / self._cfg["swf_path"], float(self.react[:-1]) / 100))}
        self._cfg, self.added_procs = upgrade.apply(self._cfg, self._cwd, dict(machine or {}))
        self.warm_by = warm_by
        if midnight:
            self._cfg = {k: v for k, v in self._cfg.items() if k != "clock"}
        self._cfg = {k: v for k, v in self._cfg.items() if k not in ("drivers", "output_dir", "objectives", "about")}
        self._cfg.update(action_space="job", job_backfill=["none", "easy", "conservative"].index(backfill),
                         backfill_times=self._cfg.get("backfill_times", "requested"),
                         obs={"queue_window": window, "machine": True, "running": running, "queue_brief": brief, "queue_changes": not brief, "users": not brief}, record=record, record_links=record_links, feedback=bool(self.react), exact_planning=not as_before, send_again=bool(resend))
        self.window, self.warmup, self.observe, self.rows = window, warmup, observe, rows or observe
        self._known: dict[int, list] = {}                # waiting jobs, of which the engine says only once what stays the same
        self._waits: tuple = ([], [], {}, 0.0)
        self.user_limits = dict(user_limits or {})
        self.jobs = min(jobs or self.trace_jobs, self.trace_jobs)        # up to the last that counts
        self.after = min(after, self.trace_jobs - self.jobs)
        self.settle, self.counting, self.resend = int(settle), after > 0 or settle > 0, bool(resend)
        if not 0 <= self.settle < self.jobs - warmup:
            raise ValueError(f"{self.settle:,} jobs to settle in leave none that count")
        if self.counting:
            self._cfg["go_on"] = self.jobs
        if not 0 <= warmup < self.jobs:
            raise ValueError(f"a warm-up of {warmup:,} jobs leaves none: the trace has {self.trace_jobs:,}")
        self.allocators, self.allow_wait = list(allocators or []), allow_wait
        # Log-normal factors whose spread, relative to their middle, is the error asked for.
        self._sigma = 0.0 if isinstance(self.predictions, str) else math.sqrt(math.log(1.0 + self.predictions ** 2))
        self.random_start, self.max_steps, self.invalid = random_start, max_steps, invalid
        self.pause, self.every, self.cut, self._began, self._fresh, self.begun = pause, max(1, every), False, None, 0, 0
        self._start = int(start * self.trace_jobs) if 0 < start < 1 else int(start)
        self._binary, self._engine, self._launched = engine, None, None
        self._rng = random.Random(0)
        self._raw: dict = {}
        self._steps = 0
        self.n_rows = window + (1 if allow_wait else 0)
        self.n_actions = self.n_rows * max(1, len(self.allocators))
        if gymnasium is not None and np is not None:
            box = gymnasium.spaces.Box
            self.action_space = gymnasium.spaces.Discrete(self.n_actions)
            self.observation_space = gymnasium.spaces.Dict({
                "jobs": box(0.0, np.inf, (window, len(JOB_FEATURES)), np.float32),
                "machine": box(-np.inf, np.inf, (len(MACHINE_FEATURES),), np.float32),
                "action_mask": box(0, 1, (self.n_actions,), np.int8),
            })

    # ── Actions ──────────────────────────────────────────────────────────────

    def encode(self, row: int, allocator: int | str = 0) -> int:
        """The action that picks the job in `row` (== window: wait), placed by an allocator."""
        if isinstance(allocator, str):
            allocator = self.allocators.index(allocator)
        return row + self.n_rows * allocator

    def decode(self, action: int) -> tuple[int, int]:
        return action % self.n_rows, action // self.n_rows

    def action_mask(self) -> list[int]:
        visible = min(len(self._raw.get("queue", [])), self.window)
        one = [1] * visible + [0] * (self.window - visible) + ([1] if self.allow_wait else [])
        return one * max(1, len(self.allocators))

    # ── Gym API ──────────────────────────────────────────────────────────────

    def reset(self, *, seed: int | None = None, options: dict | None = None):
        """options: {"start": index of the first job}"""
        if gymnasium is not None:
            super().reset(seed=seed)
        if seed is not None:
            self._rng = random.Random(seed)
        span = max(0, self.trace_jobs - self.jobs - self.after)
        start = (options or {}).get("start")
        if start is None:
            start = self._rng.randint(0, span) if self.random_start else min(self._start, span)
        if not 0 <= start < self.trace_jobs:
            raise ValueError(f"start must be between 0 and {self.trace_jobs - 1}")
        if self._engine is None or not self._engine.alive or start != self._launched:
            self.close()
            self._engine = Engine(dict(self._cfg, start_job_index=start, max_submits=self.jobs + self.after), self._cwd, self._binary)
            self._launched = start
        self._known, self.calls = {}, []                 # calls: what an agent was asked and said (agents.py), for recording()
        reply = self._engine.ask({"cmd": "reset"})
        self._raw, self._steps = self._written_out(reply["obs"]), 0
        self._price = self._carbon = 1e-12
        self.totals = dict.fromkeys(OBJECTIVES, 0.0)
        self._warm, self._began, self.cut, self._fresh, self.begun = 0, None, False, 0, 0      # begun: jobs that have started, warm-up included
        if self.warmup > 0 and not reply["done"] and self._raw["queue"]:     # the oldest first, until that many have started
            reply = self._play_on({"cmd": "run"}, **{self.warm_by: self.warmup})
        self._began = self._raw["time"]
        self.filled = 1 - self._raw["system"]["free_procs"] / max(1, self._raw["system"]["total_procs"])      # share of nodes busy when you take over
        self._ended_before = self._raw["metrics"]["completed"]
        if self.counting:
            self._engine.ask({"cmd": "mark", "first": self.warmup if self.warm_by == "arrived" else 0, "last": self.jobs - 1, "skip": self.settle, "count": self.jobs - self.warmup - self.settle if self.resend else 0})
        if self.user_limits and not reply["done"] and not self.cut:  # none while the machine filled
            reply = self._limit_users()
        return self._observe(), self._info(reply)

    def step(self, action):
        action = int(action)
        if not 0 <= action < self.n_actions:
            raise ValueError(f"action {action} is outside 0..{self.n_actions - 1}")
        row, place = self.decode(action)
        queue = self._raw.get("queue", [])
        waiting = self.allow_wait and row == self.window
        invalid = row >= min(len(queue), self.window) and not waiting
        if invalid and self.invalid == "oldest" and queue:
            row = 0
        elif invalid:
            raise ValueError(f"no job in row {row}: {min(len(queue), self.window)} are visible (see action_mask)")
        message: dict = {"cmd": "step", "job": -1 if waiting else queue[row]["id"]}
        if self.allocators and not waiting:
            message["allocator"] = self.allocators[place]
        return self._advance(message, invalid)

    def _limit_users(self) -> dict:
        """From here on. If that holds back every waiting job, time passes until one is free."""
        share = self.user_limits.get("nodes")
        reply = self._engine.ask({"cmd": "limit_users", "jobs": self.user_limits.get("jobs", 0), "procs": max(1, int(share * self.total_procs)) if share else 0})
        self._raw = self._written_out(reply["obs"])
        for k in self.totals:
            self.totals[k] += reply["info"]["since"][k]
        return reply

    def _play_on(self, message: dict, started: int = 0, arrived: int | None = None) -> dict:
        """The engine's own loop, until so many have started, or that one has arrived, or the end. With
        pause() it goes there in steps."""
        if arrived is not None:
            message = {**message, "arrived": arrived}
        if self.pause is None:
            reply = self._engine.ask({**message, "started": started} if started else message)
            self._raw = self._written_out(reply["obs"])
            self._warm += reply["info"]["since"]["started"] if self._began is None else 0
            self.begun += reply["info"]["since"]["started"]
            return reply
        since, steps, left = None, 0, started
        while True:
            go = min(self.every, left) if started else self.every
            reply = self._engine.ask({**message, "started": go})
            self._raw = self._written_out(reply["obs"])
            part = reply["info"]["since"]
            since = part if since is None else {k: since[k] + part[k] for k in since}
            steps, left = steps + reply["info"]["steps"], left - part["started"]
            self.begun += part["started"]
            if self._began is None:
                self._warm += part["started"]
            if reply["done"] or part["started"] < go or started and left <= 0:
                break
            if self.pause(self) is False:
                self.cut = True
                break
        reply["info"].update(since=since, steps=steps)
        return reply

    def run(self, tree=None, allocator: str | None = None, lots: int | None = None) -> dict:
        """Play to the end by a formula, inside the engine: always the waiting job with the
        lowest value, of all that wait. `tree` is formula.as_tree(text). Returns the info
        of the last step. Many times faster than stepping, with the same choices. With `lots`, a
        seed, every job is drawn by lot, as random.Random(lots).randrange() would."""
        message = {"cmd": "run", "rule": tree} if lots is None else {"cmd": "run", "lots": lots}
        if allocator:
            message["allocator"] = allocator
        reply = self._play_on(message)
        self._steps += reply["info"]["steps"]
        for k in self.totals:
            self.totals[k] += reply["info"]["since"][k]
        info = self._info(reply)
        info["result"] = self.result()
        return info

    def ask_when(self, every: float = 0, gap: float = 0, on=(), when=()) -> None:
        """For an agent that is asked now and then: at which moments go() stops. Seconds, kinds of event, and trees
        of conditions (formula.as_tree). See dialogue.py."""
        self._engine.ask({"cmd": "ask_when", "every": every, "gap": gap, "on": list(on), "when": list(when)})

    def go(self, select: dict | None = None, until: float | None = None) -> dict:
        """On with what was selected last, or with `select` from now on, until the agent is to be asked again, until that
        time, or to the end. Returns the info; info["call"] says why it stopped and what happened meanwhile, None at `until`."""
        since, steps = None, 0
        while True:
            message: dict = {"cmd": "go"}
            if select is not None:
                message["select"], select = select, None
            if until is not None:
                message["until"] = until
            if self.pause is not None:
                message["started"] = max(1, self.every - self._fresh)
            reply = self._engine.ask(message)
            self._raw = self._written_out(reply["obs"])
            part = reply["info"]["since"]
            since = part if since is None else {k: since[k] + part[k] for k in since}
            steps += reply["info"]["steps"]
            self.begun += part["started"]
            self._fresh += part["started"]
            stopped = reply["done"] or reply["status"] == "call"
            if self.pause is not None and not reply["done"] and (stopped or self._fresh >= self.every):      # also at every question: an agent may be slow
                self._fresh = 0
                if self.pause(self) is False:
                    self.cut = stopped = True
            if stopped:
                break
        reply["info"].update(since=since, steps=steps)
        self._steps += steps
        for k in self.totals:
            self.totals[k] += since[k]
        info = self._info(reply)
        info["done"] = bool(reply["done"])
        if info["done"]:
            info["result"] = self.result()
        return info

    def step_on_nodes(self, row: int, nodes: list[int]):
        """Start the job in `row` on exactly these nodes (taken in order until it fits)."""
        return self._advance({"cmd": "step", "job": self._raw["queue"][row]["id"], "nodes": list(nodes)}, False)

    def _advance(self, message: dict, invalid: bool):
        if self._engine is None:
            raise RuntimeError("call reset() first")
        reply = self._engine.ask(message)
        self._raw = self._written_out(reply["obs"])
        self._steps += 1
        info = self._info(reply)
        info["invalid_action"] = invalid
        delta = info["delta"]
        for k in self.totals:
            self.totals[k] += delta[k]
        value = (self.reward(delta, info) if callable(self.reward)
                 else sum(w * delta[k] for k, w in self.reward.items()))
        done = bool(reply["done"])
        cut = not done and self.max_steps is not None and self._steps >= self.max_steps
        self._fresh += delta["started"]
        self.begun += delta["started"]
        if self.pause is not None and self._fresh >= self.every and not done:
            self._fresh = 0
            if self.pause(self) is False:
                self.cut = cut = True
        if done or cut:
            info["result"] = self.result()
        return self._observe(), float(value), done, cut, info

    def result(self) -> dict:
        """What the agent achieved since it took over."""
        t, s = self.totals, self._raw["system"]
        return {
            "wait_h": t["wait_s"] / 3600.0 / max(1, t["started"]), "slowdown": t["bsld10"] / max(1, t["finished"]),
            "energy_mwh": t["energy_j"] / 3.6e9, "cost": t["cost"], "co2_t": t["co2_g"] / 1e6,
            "lost_node_h": t["extra_node_s"] / 3600.0, "redone_node_h": t["redone_node_s"] / 3600.0, "restarts": t["restarts"], "timeouts": t["timeouts"],
            "makespan_h": (self._raw["time"] - self._began) / 3600.0, "jobs": t["finished"],
            "unfinished": s["queue_len"] + s["running_count"], "turned_away": s["rejected"], "steps": self._steps,
        }

    def counted(self) -> dict:
        """result(), of the jobs that count. The machine draws power for the others as well, so energy, cost
        and CO2 are what it drew while the counted ones were being sent, for every node-hour of work it got
        done then, times the work of the counted ones."""
        every, marks = self.outcomes(all_jobs=True), self._engine.ask({"cmd": "marks"})
        o = {k: [x for x, yes in zip(v, every["counted"]) if yes] for k, v in every.items()}
        n = max(1, len(o["id"]))
        work = math.fsum(t * (nodes or procs) for t, nodes, procs in zip(o["nominal"], o["nodes"], o["procs"]))
        drawn = {k: x - marks["from"][k] for k, x in marks["to"].items()}
        share = work / drawn["work_node_s"] if drawn["work_node_s"] > 0 else 0.0
        return {
            "wait_h": math.fsum(o["wait"]) / 3600.0 / n, "slowdown": math.fsum(o["bsld"]) / n,
            "energy_mwh": drawn["energy_j"] * share / 3.6e9, "cost": drawn["cost"] * share, "co2_t": drawn["co2_g"] * share / 1e6,
            "lost_node_h": math.fsum(x for k in ("network", "nodes", "files", "machine") for x in o["lost_" + k]) / 3600.0,
            "redone_node_h": math.fsum(o["redone"]) / 3600.0, "restarts": sum(o["restarts"]), "timeouts": sum(o["timeouts"]),
            "makespan_h": (self._raw["time"] - self._began) / 3600.0, "jobs": len(o["id"]), "unfinished": 0,
            "turned_away": marks["turned_away"], "steps": self._steps,
        }

    @property
    def total_procs(self) -> int:
        return self._raw["system"]["total_procs"]

    def outcomes(self, all_jobs: bool = False) -> dict[str, list]:
        """How each job fared that ended since you took over, one list per fact: id, order (its
        place among the jobs sent, from 0), procs, nodes, walltime, user, nominal (s at full
        speed), wait (s), turnaround (s from submission to end), bsld, and the node-seconds
        it lost_network, lost_nodes, lost_files, lost_machine (the whole machine slow) and redone after
        a failure, timeouts, restarts, and counted: 1 if it counts (see after and settle)."""
        first = 0 if all_jobs else self._ended_before
        return {k: v[first:] for k, v in self._engine.ask({"cmd": "outcomes"}).items()}

    def recording(self) -> dict:
        """Everything so far, to play back: who sat on which node, the load on each
        network link, power and heat. Needs record=True. See cqlab.record for a whole match."""
        rounded = lambda t: math.floor(t * 1e4 + 0.5) / 1e4          # as the engine rounds the rest
        return dict(self._engine.ask({"cmd": "recording"}), now=rounded(self._raw["time"]), took_over=rounded(self._raw["time"] if self._began is None else self._began),
                    warm_runs=self._warm, **({"calls": list(self.calls)} if self.calls else {}))

    def close(self) -> None:
        if self._engine is not None:
            self._engine.close()
            self._engine = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass

    # ── Observation ──────────────────────────────────────────────────────────

    def _written_out(self, obs: dict) -> dict:
        """The queue in full, from what the engine says is new in it."""
        q = obs.get("queue")
        if not isinstance(q, dict):
            return obs
        for job in q["new"]:
            sent = job.pop("sent")
            self._known[job["id"]] = [self._foreseen(job), sent, None]
        self._waits = q["ids"], q.get("turns", []), {u[0]: u[1:] for u in q.get("users", [])}, q.get("share", 0.0)
        if not self.rows:
            obs["queue"] = [{"id": i} for i in q["ids"]]
            return obs
        now, (ids, turns, users, share), rows = obs["time"], self._waits, []
        for i, turn in zip(ids, turns):
            job, sent, _ = self._known[i]
            used, jobs, procs, waiting = users[job["user"]]
            rows.append({**job, "waited": now - sent, "used": used, "share": share, "user_jobs": jobs, "user_procs": procs, "user_waiting": waiting, "turn": turn})
        obs["queue"] = rows
        return obs

    def waiting(self):
        """Every waiting job by the names that formulas use, the same as job_values(row) of info["queue"], but much faster
        where many wait. Each is a dict of its own."""
        now, (ids, turns, users, share) = self._raw["time"], self._waits
        for i, turn in zip(ids, turns):
            known = self._known[i]
            if known[2] is None:
                known[2] = job_values({**known[0], "waited": 0.0})
            used, jobs, procs, waiting = users[known[0]["user"]]
            yield {**known[2], "waited": now - known[1], "used": used, "share": share, "user_jobs": jobs, "user_procs": procs, "user_waiting": waiting, "turn": turn}

    def waiting_by_number(self) -> list[tuple[int, dict]]:
        """The same with every job's number, those that have waited longest first."""
        return sorted(zip(self._waits[0], self.waiting()), key=lambda x: -x[1]["waited"])

    def _foreseen(self, j: dict) -> dict:
        """A job as a scheduler may know it. Its error is drawn once, from the seed and its
        number, so every scheduler is misled in the same way."""
        if self.predictions == "exact":
            return j
        if self.predictions == "hidden":
            j.update(power_w=-1.0, net_gbs=0.0, comm_frac=0.0, io_gbs=0.0, io_frac=0.0, mem_per_node_mb=0, neighbor=False)
            return j
        rng = random.Random(f"{self.seed}/{j['id']}")
        for key in ("power_w", "net_gbs", "comm_frac", "io_gbs", "io_frac", "mem_per_node_mb"):
            wrong = math.exp(self._sigma * rng.gauss(0.0, 1.0))
            if j.get(key, 0) > 0:
                j[key] = min(1.0, j[key] * wrong) if key.endswith("_frac") else j[key] * wrong
        return j

    def _info(self, reply: dict) -> dict:
        info = dict(reply.get("info", {}))
        for key in ("time", "queue", "running", "system"):
            info[key] = self._raw.get(key, [])
        info["machine"] = self._raw.get("machine", {})
        info["clock"] = self._raw.get("clock", 0.0)
        info["limits"] = dict(self.limits)           # theirs to keep and to change
        return info

    @property
    def limits(self) -> dict:
        """The machine's own maxima, to scale by: node memory and bandwidth, file system, procs, watts."""
        if not hasattr(self, "_limits"):
            spec = self._cfg.get("system") or {}
            if not spec and "system_path" in self._cfg:
                spec = json.loads((self._cwd / self._cfg["system_path"]).read_text(encoding="utf-8"))
            groups = spec.get("node_groups", []) + spec.get("nodes", [])
            perf = spec.get("performance") or {}
            changed = (self._cfg.get("system_overrides") or {}).get("performance") or {}
            files = {**(perf.get("file_system") or {}), **(changed.get("file_system") or {})}
            self._limits = {
                "memory_mb": max([g.get("memory_mb", 0) for g in groups] + [spec.get("memory_mb_per_node", 0), 1]),
                "node_gbs": max([g.get("node_gbs", 0) for g in groups]
                                + [(perf.get("network") or {}).get("node_gbs", 0)]) or 1.0,
                "file_system_gbs": files.get("gbs", 0.0),
            }
        return self._limits

    def _observe(self):
        if not self.observe:
            return None
        o, limits = self._raw, self.limits
        sys, m = o["system"], o.get("machine", {})
        total = max(1, sys["total_procs"])
        peak = m.get("power_max_w") or 0.0
        disk = limits["file_system_gbs"]
        rows = []
        for j in o.get("queue", [])[:self.window]:
            watts = j.get("power_w", -1.0)
            if watts < 0:                             # unknown: the engine assumes full draw
                watts = peak * j["procs"] / total
            rows.append([1.0, j["procs"] / total, j["walltime"] / 86400.0, j["waited"] / 86400.0,
                         1.0 if j["procs"] <= sys["free_procs"] else 0.0,
                         j.get("mem_per_node_mb", 0) / limits["memory_mb"], watts / peak if peak else 0.0,
                         j.get("net_gbs", 0.0) / limits["node_gbs"], j.get("comm_frac", 0.0),
                         1.0 if j.get("neighbor") else 0.0,
                         min(4.0, j.get("io_gbs", 0.0) * j["procs"] / disk) if disk else 0.0, j.get("io_frac", 0.0)])
        rows += [[0.0] * len(JOB_FEATURES)] * (self.window - len(rows))

        groups = m.get("free_procs_by_group") or [sys["free_procs"]]
        uplinks = m.get("uplink_load") or [0.0]
        cap, draw = m.get("power_cap_w") or 0.0, m.get("power_w", 0.0)
        self._price = max(self._price, m.get("price_per_kwh", 0.0))
        self._carbon = max(self._carbon, m.get("carbon_g_per_kwh", 0.0))
        angle = 2 * math.pi * ((o["time"] + o.get("clock", 0.0)) % 86400.0) / 86400.0
        machine = [
            sys["free_procs"] / total, max(groups) * len(groups) / total,
            min(4.0, sys["queue_len"] / self.window), min(4.0, sys["running_count"] / 100.0),
            draw / peak if peak else 0.0, (cap - draw) / peak if cap and peak else 1.0,
            m.get("price_per_kwh", 0.0) / self._price, m.get("carbon_g_per_kwh", 0.0) / self._carbon,
            min(4.0, max(uplinks)), sum(uplinks) / len(uplinks), min(4.0, m.get("file_system_load", 0.0)),
            m.get("stretch_mean", 1.0) - 1.0, m.get("system_speed", 1.0),
            (m["hottest_c"] - 40.0) / 60.0 if m.get("hottest_c") else 0.0, math.sin(angle), math.cos(angle),
        ]
        mask = self.action_mask()
        if np is None:
            return {"jobs": rows, "machine": machine, "action_mask": mask}
        return {"jobs": np.asarray(rows, dtype=np.float32), "machine": np.asarray(machine, dtype=np.float32),
                "action_mask": np.asarray(mask, dtype=np.int8)}
