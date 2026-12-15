"""The web interface: a small server on this computer, and nowhere else.

It listens on 127.0.0.1 only and answers only requests addressed to it by that
name, so no other machine and no other web page can drive it. Schedulers come in
as names and formulas (cqlab/formula.py computes, it never executes); Python files
are for the command line.
"""

from __future__ import annotations

import functools
import inspect
import itertools
import json
import os
import random
import re
import select
import signal
import socket
import subprocess
import threading
import time
import urllib.request
import webbrowser
import zlib
from concurrent.futures import ThreadPoolExecutor
from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

from cqbridge import AgentError, Page
from cqbridge.mcp import Mcp

from .. import __version__, agents, dialogue, doubts, edition, examples, kept, own, page, places, realism, scenarios, schedulers, synthetic, tune, upgrade
from ..engine import EngineError
from ..env import ALLOCATORS, LabEnv, check_predictions
from ..formula import FUNCTIONS, JOB_NAMES, MACHINE_NAMES, compile_formula
from ..matches import METRICS, TRIALS, Board, Rules, compare, draws, fair, needed, opening, record, seed_value, settling, sizes
from ..workers import cores
from .talks import Desk, Status, Talk, guide, moment

STATIC = Path(__file__).resolve().parent / "static"
RESULTS = places.home() / "results"
TYPES = {".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".svg": "image/svg+xml"}


def _files() -> dict[str, bytes]:
    return {p.name: p.read_bytes() for p in STATIC.iterdir() if p.suffix in TYPES}


# The page as it was when this server started: it must fit the program behind it,
# also after CQLab was updated under a running server. CQLAB_DEV reads it anew each time.
PAGE = _files()


def _age() -> float:
    return max(p.stat().st_mtime for p in places.PACKAGE.rglob("*.py"))


BORN = _age()


def _still_current() -> None:
    """Matches run in fresh processes, which would read the updated files."""
    if not os.environ.get("CQLAB_DEV") and _age() > BORN:
        raise Refused("CQLab was updated since this server started. Stop it (Ctrl-C in its terminal), start it again, and reload this page")


class Refused(ValueError):
    """A request that cannot be done, with the reason to show."""


# --------------------------------------------------------------------------- #
# Work: one comparison at a time
# --------------------------------------------------------------------------- #

class Work:
    def __init__(self):
        self.lock = threading.Lock()
        self.state: dict = {"id": 0, "kind": "", "status": "idle"}

    def start(self, kind: str, job, **fields) -> dict:
        with self.lock:
            if self.state["status"] == "running":
                raise Refused("something is already running: wait for it, or stop it")
            DESK.open("work")
            self.state = {"id": self.state["id"] + 1, "kind": kind, "status": "running", "began": time.time(),
                          "stop": False, **fields}
            mine = self.state

        def run():
            try:
                mine.update(job(mine))
                mine["status"] = "stopped" if mine["stop"] and not mine.get("finished") else "done"
            except (ValueError, EngineError, AgentError) as exc:
                mine.update(status="failed", error=str(exc))
            except Exception as exc:                                  # a bug: say so, do not hang
                mine.update(status="failed", error=f"{type(exc).__name__}: {exc}")
            mine["seconds"] = time.time() - mine["began"]
        threading.Thread(target=run, daemon=True).start()
        return self.view()

    def stop(self) -> dict:
        self.state["stop"] = True
        DESK.stop("work")                              # matches that wait for an agent end here
        return self.view()

    def wind_down(self, most: float = 20) -> None:
        """Before the server ends: stop, and wait until the trials that everybody has finished are kept."""
        self.stop()
        until = time.monotonic() + most
        while self.state["status"] == "running" and time.monotonic() < until:
            time.sleep(0.05)

    def view(self) -> dict:
        s = self.state
        return {k: v for k, v in s.items() if k != "stop"} | {"elapsed": time.time() - s["began"] if "began" in s else 0, "agent_awaited": DESK.awaited("work")}


DESK = Desk()
WORK = Work()


def _scenarios(names) -> list[str]:
    if not isinstance(names, list) or not names or len(names) > 40:
        raise Refused("choose at least one scenario")
    for n in names:
        if not isinstance(n, str) or n.endswith(".json"):
            raise Refused("scenarios are chosen by name here")
        scenarios.get(n)
    return names


HEARD_ONLY: set[str] = set()                          # agents of results from the command line: they can be shown, not asked


def _schedulers(specs) -> list[str]:
    if not isinstance(specs, list) or not specs or len(specs) > 12:
        raise Refused("choose between 1 and 12 schedulers")
    for s in specs:
        if not isinstance(s, str) or s.strip().endswith(".json") or "/" in s and s.strip().startswith(("/", ".", "~")):
            raise Refused("here a scheduler is a name or a formula; use the command line for files")
        schedulers.resolve(s, files=False)
    return specs


def _number(body: dict, key: str, default, low, high):
    try:
        v = type(default)(body.get(key, default))
    except (TypeError, ValueError, OverflowError):
        raise Refused(f"{key} must be a number") from None
    if not low <= v <= high:
        raise Refused(f"{key} must be between {low} and {high}")
    return v


def _turned_away(board: Board) -> float:
    """Jobs a match that could never run, on average: the same ones for everybody on one machine."""
    n = [m.get("turned_away", 0) for m in board.matches if m["scheduler"] == board.reference]
    return sum(n) / max(1, len(n))


def board_view(board: Board) -> dict:
    """A board with every table worked out, for the page."""
    return {"reference": board.reference, "schedulers": board.schedulers, "scenarios": board.scenarios, "seeds": board.seeds, "seed": seed_value(board), "by_chance": bool(board.made_with.get("by_chance")), "turned_away": _turned_away(board),
            "rules": board.rules, "made_with": board.made_with, "foresaw": board.foresaw, "doubted": bool(board.doubts), "tables": {m: board.table(m) for m in METRICS}}


MOST = {"compare": 200_000, "watch": 60_000}          # jobs in a match, with the warm-up: beyond, a page is the wrong place


def _rules(body: dict, where: list[str], most: int, **more) -> Rules:
    """Lengths are numbers of jobs, or shares of the nodes such as "50%"; nothing for what suits the machine."""
    size = {}
    for key in ("jobs", "warmup", "settle"):
        v = body.get(key)
        if v is not None and v != "":
            if isinstance(v, bool) or not isinstance(v, (int, float, str)):
                raise Refused(f"{key} must be a number of jobs, or a share of the nodes such as 50%")
            size[key] = v if isinstance(v, str) else int(v) if v == v and abs(v) < 1e12 else -1
    rules = Rules(**size, go_on=body.get("go_on") is not False, resend=body.get("resend") is not False, react=body.get("react", False), as_before=body.get("as_before") is True, short_sight=body.get("short_sight") is True, midnight=body.get("midnight") is True, backfill=_backfill(body), predictions=check_predictions(body.get("predictions", "exact")), **more)
    for w in where:
        jobs, warmup = sizes(w, rules)
        if jobs < 20:
            raise Refused("at least 20 jobs have to count")
        warmup += settling(w, rules)
        if jobs + warmup > most:
            raise Refused(f"{jobs + warmup:,} jobs a match, warm-up included; here at most {most:,}. The command line takes more")
    return rules


def _backfill(body: dict) -> str:
    kind = body.get("backfill", "easy")
    if kind not in ("easy", "conservative", "none"):
        raise Refused("backfilling is easy, conservative or none")
    return kind


def start_compare(body: dict) -> dict:
    _still_current()
    who, where = _schedulers(body.get("schedulers")), _scenarios(body.get("scenarios"))
    trials, by_chance = _number(body, "trials", 12, 1, TRIALS), body.get("seed") in (None, "")
    seed = random.SystemRandom().randrange(1000, 10 ** 6) if by_chance else _number(body, "seed", 1, 1, 10 ** 6 - 1)
    upgrades = body.get("upgrades") or []
    if not isinstance(upgrades, list) or len(upgrades) > 12 or not all(isinstance(x, str) and x.strip().startswith("{") for x in upgrades):
        raise Refused("upgrades are up to 12 changes of the machine, in braces")
    asked = None
    if upgrades:                                       # the same jobs on other machines, beside the other schedulers
        if trials < 4:
            raise Refused("what an upgrade is worth takes at least 4 trials")
        who, asked = upgrade.contestants(who[0], upgrades + who[1:], where, body.get("together") is not False)
    rules = _rules(body, where, MOST["compare"], same_jobs=bool(upgrades))
    seeds = draws(seed, trials, where, rules)
    total = len(who) * len(where) * trials
    if total > 10000:
        raise Refused(f"that is {total:,} matches; keep it under 10,000")
    for w in where:
        for name in who if upgrades else []:
            upgrade.apply(*scenarios.config(w, 1)[:2], schedulers.resolve(name, files=False).machine)
    chosen = {"seed": seed, "by_chance": by_chance}
    if asked:
        return _compare(who, where, seeds, rules, lambda board: {"study": upgrade.study(board, asked)}, {"upgrade": asked, **chosen}, **chosen)
    return _compare(who, where, seeds, rules, note=chosen, **chosen)


def _compare(who, where, seeds, rules, also=lambda board: {}, note=None, **fields) -> dict:
    """Start it; also(board) adds to what is said once it is done."""
    def job(state):
        def seen(n, _total, row):
            state["done"] = n
            remember([row], rules)
        def made(n, of):
            state["made"] = [n, of]
        scenarios.tidy()
        board = compare(who, where, seeds, rules=rules, on_result=seen, on_made=made,
                        stop=lambda: state["stop"])
        if not board.matches:
            return {"finished": False}
        board.made_with.update(note or {})
        stamp = time.strftime("%Y-%m-%d %H.%M.%S")
        board.save(RESULTS / f"{stamp}.json")
        return {"finished": True, "cut": len(board.seeds) < len(seeds), "board": board_view(board), "saved": stamp, **also(board)}
    return WORK.start("compare", job, done=0, total=len(who) * len(where) * len(seeds), seeds=seeds, **fields)


# --------------------------------------------------------------------------- #
# Does it hold? The same with our assumptions changed
# --------------------------------------------------------------------------- #

def start_doubts(body: dict) -> dict:
    """Play a finished experiment again, one assumption at a time half and twice as large."""
    _still_current()
    path = _result_file(body.get("name"))
    board, who = replace(_board(path)), body.get("schedulers")               # a copy: the one that is open stays as it is until this is done
    if who is not None and (not isinstance(who, list) or not who or not all(w in board.schedulers for w in who)):
        raise Refused("choose schedulers that took part")
    for w in who or board.schedulers:
        schedulers.resolve(w, files=False)
    if not board.repeatable:
        raise Refused(CANNOT)
    trials = _number(body, "trials", min(doubts.MOST, len(board.seeds)), 2, doubts.MOST)
    total = len({board.reference, *(who or _asked(board))}) * sum(len(r["where"]) for r in doubts.plan(board.scenarios, board.seeds[:1], board.as_played().react)) * min(trials, len(board.seeds))
    if total > 40000:
        raise Refused(f"that is {total:,} matches; keep it under 40,000: choose one scheduler")
    named = path.stem

    def job(state):
        def seen(n, total, _row):
            state.update(done=n, total=total)

        def made(n, of):
            state["made"] = [n, of]

        def row(so_far):
            state["said"] = doubts.weigh(replace(board, doubts=so_far), metrics=[m for m in SHOWN_FIRST if m in METRICS])
        scenarios.tidy()
        doubts.check(board, who, trials, on_result=seen, on_made=made, on_row=row, stop=lambda: state["stop"])
        if not path.is_file():
            raise Refused(f"the result '{named}' was renamed or removed meanwhile")
        when = path.stat()
        board.save(path)
        os.utime(path, (when.st_atime, when.st_mtime))                         # it is as old as it was
        _opened.cache_clear()
        return {"finished": True, "said": None}
    return WORK.start("doubts", job, done=0, total=0, name=named, said=None)


SHOWN_FIRST = ("slowdown", "wait_h", "turnaround_h", "unfair", "energy_mwh", "lost_node_h")
CANNOT = "this result was made by a version of CQLab whose matches cannot be repeated any more: run the experiment again first"


def _asked(board: Board) -> list[str]:
    """Who took part, without the larger machines that an upgrade is only measured by."""
    asked = board.made_with.get("upgrade")
    return [w for w in board.schedulers if not asked or w in asked or w == board.reference]


def see_doubts(query: dict) -> dict:
    """What came out, or what it would take."""
    def look(board: Board) -> dict:
        said = {"said": doubts.weigh(board, query.get("reference") if query.get("reference") in board.doubts["schedulers"] else None)} if board.doubts else {}
        if not board.repeatable:
            return {**said, "cannot": CANNOT}
        try:
            steps = doubts.plan(board.scenarios, board.seeds[:1], board.as_played().react)
        except ValueError as exc:
            return {**said, "cannot": str(exc)}
        spent = [m["seconds"] for m in board.matches if isinstance(m.get("seconds"), (int, float))]
        return {**said, "changes": len(steps), "matches": sum(len(r["where"]) for r in steps), "trials": min(doubts.MOST, len(board.seeds)), "again": board.made_with.get("cqlab") != __version__, "pace": sum(spent) / max(1, len(spent)) / cores()}
    return _sound(look, _result_file(query.get("name")))


# --------------------------------------------------------------------------- #
# Tune: the numbers in a rule
# --------------------------------------------------------------------------- #

BENCHES: dict[tuple, tune.Bench] = {}                  # the latest few
LATEST: dict[str, int] = {}                            # of each open page, the question it asked last
TUNE_LOCK = threading.Lock()


def _bench(body: dict) -> tune.Bench:
    where, seeds = _scenarios(body.get("scenarios")), _number(body, "seeds", 24, 4, 50)
    if len(where) * seeds > 600:
        raise Refused(f"that is {len(where) * seeds} matches for every setting; keep it under 600")
    key = (tuple(scenarios.get(w) for w in where), seeds)
    with TUNE_LOCK:
        bench = BENCHES.pop(key, None) or tune.Bench(where, seeds)
        BENCHES[key] = bench                           # the last one used is kept longest
        while len(BENCHES) > 4:
            BENCHES.pop(next(iter(BENCHES)))
    return bench


def judge(body: dict) -> dict:
    """One setting on the practice matches. A later question from the same page, as when a
    slider moves on, ends an earlier one."""
    _still_current()
    rule = _schedulers([body.get("rule")])[0]
    start = _schedulers([body["start"]])[0] if body.get("start") else None
    page_id, turn = str(body.get("page", ""))[:40], _number(body, "turn", 0, 0, 10 ** 9)
    with TUNE_LOCK:
        LATEST[page_id] = max(turn, LATEST.pop(page_id, 0))
        while len(LATEST) > 100:
            LATEST.pop(next(iter(LATEST)))
    said = _bench(body).judge(rule, beside=start, stop=lambda: LATEST.get(page_id, 0) > turn)
    return said or {"overtaken": True}


def start_test(body: dict) -> dict:
    _still_current()
    rule, bench = _schedulers([body.get("rule")])[0], _bench(body)
    start = _schedulers([body["start"]])[0] if body.get("start") else None
    who, seeds = tune.contestants("fcfs", rule, start), bench.fresh(_number(body, "fresh", 40, 5, 200))
    name, first = schedulers.resolve(rule).name, schedulers.resolve(start).name if len(who) > 2 else None

    def also(board):
        kept.use_seeds(board.scenarios, max(board.seeds))
        return {"verdict": tune.verdict(board, name, first)}
    return _compare(who, bench.scenarios, seeds, bench.rules, also, testing=name, span=[seeds[0], seeds[-1]])


# --------------------------------------------------------------------------- #
# Upgrade: other machines for the same jobs
# --------------------------------------------------------------------------- #

def machine_parts(body: dict) -> dict:
    """Which of these scenarios each part of a machine matters in."""
    where = _scenarios(body.get("scenarios"))
    configs = {w: scenarios.config(w, 1)[:2] for w in where}
    return {p: [w for w in where if upgrade.touches(*configs[w], p)] for p in upgrade.PARTS}


def old_study(query: dict) -> dict:
    board = _board(_result_file(query.get("name")))
    if not board.made_with.get("upgrade"):
        raise Refused("this comparison was not about upgrades")
    return upgrade.study(board, board.made_with["upgrade"])


def keep_rule(body: dict) -> dict:
    d = kept.keep(str(body.get("name", "")), _schedulers([body.get("rule")])[0], str(body.get("about", "")))
    return {"kept": d["name"], "schedulers": schedulers.listing()}


def forget_rule(body: dict) -> dict:
    kept.remove(str(body.get("name", "")))
    return {"schedulers": schedulers.listing()}


# --------------------------------------------------------------------------- #
# Watch: a match with everything that happened in it
# --------------------------------------------------------------------------- #

class Recordings:
    """The latest, as the text the page will ask for: a dozen, or fewer large ones. Kept compressed, to about a tenth."""

    def __init__(self, keep: int = 12, size: int = 100_000_000):
        self.keep, self.size, self.lock, self.texts, self.last = keep, size, threading.Lock(), {}, 0

    def add(self, recording: dict) -> int:
        return self.keep_text(json.dumps(recording, allow_nan=False, separators=(",", ":")).encode())

    def keep_text(self, text: bytes) -> int:
        small = zlib.compress(text, 1)
        with self.lock:
            self.last += 1
            self.texts[self.last] = small
            while len(self.texts) > self.keep or len(self.texts) > 4 and sum(map(len, self.texts.values())) > self.size:
                self.texts.pop(min(self.texts))
            return self.last

    def get(self, key: str) -> bytes:
        text = self.texts.get(int(key)) if key.isdigit() else None
        if text is None:
            raise Refused("this recording is gone: watch the match again")
        return zlib.decompress(text)


RECORDINGS = Recordings()


SIDE_BY_SIDE = 4


# What agents answered in matches that were played, so that watching one does not ask them again.
ANSWERS: dict[tuple, dict] = {}


def _match_key(who: str, where: str, seed: int, rules: Rules) -> tuple:
    jobs, warmup = sizes(where, rules)
    return who, where, seed, replace(rules, jobs=jobs, warmup=warmup, settle=settling(where, rules), same_jobs=False)


def remember(matches: list[dict], rules: Rules) -> None:
    for m in matches:
        if (m.get("agent") or {}).get("answers"):
            ANSWERS[_match_key(m["scheduler"], m["scenario"], m["seed"], rules)] = {"scheduler": m["scheduler"], "agent": m["agent"]}
    while len(ANSWERS) > 4000:
        ANSWERS.pop(next(iter(ANSWERS)))


class Live:
    """Up to four schedulers on the same match, to look at while they play. Each lane has the latest
    piece of its recording: the match from its beginning to now. Pieces come about every second, and
    each is a good deal longer than the one before, so that long matches do not spend their time on them."""

    GROWS = 1.7

    def __init__(self, who: list[str], where: str, seed: int, rules: Rules, most: int):
        self.who, self.where, self.seed, self.rules, self.most = who, where, seed, rules, most
        self.lock, self.stop, self.error, self.page = threading.Lock(), False, "", ""
        self.lanes = [{"text": b"", "piece": 0, "done": False, "recording": None, "started": 0} for _ in who]
        self.threads = [threading.Thread(target=self._play, args=(k,), daemon=True) for k in range(len(who))]

    def start(self) -> None:
        for t in self.threads:
            t.start()

    def _put(self, lane: dict, recording: dict, started: int, done: bool) -> None:
        text = json.dumps(recording, allow_nan=False, separators=(",", ":")).encode()
        saved = RECORDINGS.keep_text(text) if done else None
        with self.lock:
            lane["recording"] = saved
            lane.update(text=text, piece=lane["piece"] + 1, done=done, started=started)

    def _player(self, k: int):
        """Who plays. An agent is not asked twice: a match of an experiment is shown with what it said there."""
        who = schedulers.resolve(self.who[k], files=False) if self.who[k] not in HEARD_ONLY else None
        name = who.name if who else self.who[k]
        if who is not None and (not isinstance(who, agents.AgentScheduler) or who.kind == "example"):
            return who
        key, running = _match_key(name, self.where, self.seed, self.rules), WORK.state
        while not self.stop and key not in ANSWERS and WORK.state is running and running["status"] == "running" and running["kind"] == "compare" and self.seed in running["seeds"]:
            time.sleep(0.2)                            # its match is still to come
        if key in ANSWERS:
            return agents.again(ANSWERS[key])
        if who is None:
            raise Refused(f"what {name} answered in this match was not kept")
        return who

    def _play(self, k: int) -> None:
        lane, last, shown = self.lanes[k], time.perf_counter(), 0
        cost, cut, whole = 0.0, False, min(self.most, needed(self.where, self.rules))

        def look(piece, started):
            nonlocal last, shown, cost, cut
            if self.stop or self.error:
                return False
            if started >= self.most:                   # the page cannot show more, and need not wait for the rest
                cut = True
                return False
            now = time.perf_counter()
            if now - last > max(0.5, 2 * cost) and self.GROWS * shown <= started < 0.85 * whole:      # the whole is near: wait for it
                self._put(lane, piece(), started, False)
                last, shown = time.perf_counter(), started
                cost = last - now
            return True
        try:
            made = record(self._player(k), self.where, self.seed, self.rules, on_piece=look)
            if cut:
                made["match"]["cut"] = [self.most, sum(sizes(self.where, self.rules)) + settling(self.where, self.rules)]
            if not self.stop:
                self._put(lane, made, 0, True)
        except (ValueError, EngineError, AgentError) as exc:
            self.error = str(exc)
        except Exception as exc:
            self.error = f"{type(exc).__name__}: {exc}"

    def view(self) -> dict:
        with self.lock:
            return {"lanes": [{k: v for k, v in lane.items() if k != "text"} for lane in self.lanes], "error": self.error,
                    "done": all(lane["done"] for lane in self.lanes)}


LIVES: dict[int, Live] = {}
LIVES_LOCK, LIVES_COUNT = threading.Lock(), itertools.count(1)


def _live(body: dict) -> Live:
    _still_current()
    who = body.get("schedulers")
    if not isinstance(who, list) or any(not isinstance(w, str) for w in who):
        raise Refused("choose between 1 and 12 schedulers")
    asked = [w for w in who if w not in HEARD_ONLY]
    if asked or not who:
        _schedulers(asked)
    if len(who) > SIDE_BY_SIDE:
        raise Refused(f"watch up to {SIDE_BY_SIDE} side by side")
    if len({schedulers.resolve(w, files=False).name if w in asked else w for w in who}) < len(who):
        raise Refused("the same scheduler twice")
    where, seed = _scenarios([body.get("scenario")])[0], _number(body, "seed", 1, 1, 10 ** 6 * TRIALS)
    # A match of a finished comparison counts its jobs as that one did.
    rules = fair(_rules(body, [where], MOST["compare"], same_jobs=body.get("same_jobs") is True), [schedulers.resolve(w, files=False) for w in asked])
    total = scenarios.config(where, seed, needed(where, rules))[2]          # the trace first, once
    opening(where, seed, rules, total)
    return Live(who, where, seed, rules, MOST["watch"])


def watch(body: dict) -> dict:
    """The recordings of a match, when it is over."""
    live = _live(body)
    live.start()
    for t in live.threads:
        t.join()
    if live.error:
        raise Refused(live.error)
    return {"recordings": [lane["recording"] for lane in live.lanes]}


def watch_live(body: dict) -> dict:
    """The same, to be asked about while it plays. A page watches one match: its next question ends this one."""
    live, page_id = _live(body), str(body.get("page", ""))[:40]
    live.page = page_id
    with LIVES_LOCK:
        for key, other in list(LIVES.items()):
            if other.page == page_id:
                other.stop = True
                del LIVES[key]
        while len(LIVES) >= 4:
            LIVES.pop(min(LIVES)).stop = True
        key = next(LIVES_COUNT)
        LIVES[key] = live
    live.start()
    return {"live": key, **live.view()}


def _ask_live(query: dict) -> Live:
    live = LIVES.get(int(query["id"])) if str(query.get("id", "")).isdigit() else None
    if live is None:
        raise Refused("this match is not on any more: watch it again")
    return live


def live_part(query: dict) -> bytes:
    """The latest piece of one lane."""
    live, lane = _ask_live(query), str(query.get("lane", ""))
    if not lane.isdigit() or int(lane) >= len(live.lanes) or not live.lanes[int(lane)]["text"]:
        raise Refused("no such lane, or nothing in it yet")
    return live.lanes[int(lane)]["text"]


def facts(query: dict) -> dict:
    """What a scenario comes to on its machine, with the same machine's baseline beside it."""
    return scenarios.facts(_scenarios([query.get("scenario")])[0])


# --------------------------------------------------------------------------- #
# Play: a person schedules
# --------------------------------------------------------------------------- #

class Session:
    def __init__(self, scenario: str, seed: int, jobs: int):
        self.scenario, self.seed = scenario, seed
        # An empty queue leaves nothing to decide: start at a busy moment.
        best = None
        about = scenarios.get(scenario)
        total = scenarios.config(about, seed)[2]
        jobs = min(jobs + 250, total)
        room = max(1, total // jobs)
        tries = [(seed - 1 + 7 * k) % room * jobs for k in range(5)] if about.recorded else [0.2, 0.35, 0.5, 0.65, 0.1]
        for start in tries:
            warm = min(250, jobs // 2)
            rules = Rules(jobs=jobs - warm, warmup=warm, start=start, go_on=False, resend=False, midnight=False)           # a person plays to the end
            env = LabEnv(scenario, seed, jobs=rules.jobs, warmup=rules.warmup, start=start, allocators=ALLOCATORS, record=True)
            obs, info = env.reset()
            if best is None or len(info["queue"]) > len(best[3]["queue"]):
                if best:
                    best[1].close()
                best = (rules, env, obs, info)
            else:
                env.close()
            if len(info["queue"]) >= 8:
                break
        self.rules, self.env, self.obs, self.info = best
        self.over, self.moves, self.rivals, self.mine = False, 0, None, None
        self.kinds = scenarios.applications(scenario, seed)
        self.so_far = self.env.recording()
        self.lock = threading.Lock()

    def move(self, row: int, allocator: str, nodes: list | None = None) -> None:
        if self.over:
            raise Refused("this game is over")
        if allocator not in ALLOCATORS:
            raise Refused(f"unknown placement '{allocator}'")
        if not 0 <= row < min(len(self.info["queue"]), self.env.window):
            raise Refused("that job is not in the queue any more")
        if nodes:
            total, need = self.info["system"]["total_procs"], self.info["queue"][row]["procs"]
            if not all(isinstance(n, int) and 0 <= n < total for n in nodes) or len(set(nodes)) != len(nodes):
                raise Refused("those are not nodes of this machine")
            if len(nodes) != need:
                raise Refused(f"this job needs {need} nodes; you chose {len(nodes)}")
            self._after(self.env.step_on_nodes(row, nodes))
        else:
            self._step(self.env.encode(row, allocator))
        self.moves += 1

    def let(self, who: str, steps: int) -> None:
        agent = schedulers.resolve(who, files=False)
        if isinstance(agent, agents.AgentScheduler):
            raise Refused("an agent plays a whole match: use the page Agent")
        if agent.limits or agent.machine:
            raise Refused("limits and other machines hold for a whole match: use them in an experiment")
        names = agent.allocators()
        for _ in range(steps):
            if self.over:
                return
            # Its placements, in this environment's numbering.
            row, place = agent.act(self.obs, self.info, _Numbering(self.env, names)), None
            row, place = row % 1000, row // 1000
            self._step(self.env.encode(row, names[place]))

    def _step(self, action: int) -> None:
        self._after(self.env.step(action))

    def _after(self, outcome) -> None:
        self.obs, _, ended, _, self.info = outcome
        self.over = ended or not self.info["queue"]
        if self.over:
            self.so_far = self.env.recording()
            self.env.close()

    def scene(self) -> dict:
        """The machine right now, as the last moment of a recording: only what is on
        its nodes, and of those jobs nothing that only the future can tell."""
        if not self.over:
            self.so_far = self.env.recording()
        return moment(self.so_far, self._named)

    def _named(self, job: dict) -> dict:
        return {**job, "app": self.kinds[job["id"]]} if job["id"] in self.kinds else job

    def view(self) -> dict:
        i, limits = self.info, self.env.limits
        for j in i["queue"]:
            j["app"] = self.kinds.get(j["id"])
        return {"scenario": self.scenario, "seed": self.seed, "over": self.over, "moves": self.moves, "time_h": i["time"] / 3600.0,
                "queue": i["queue"], "running": sorted(i["running"], key=lambda r: r["remaining"])[:40],
                "system": i["system"], "machine": i["machine"], "limits": limits, "started": i.get("job_started"),
                "result": self.env.result(), "rivals": self.rivals, "mine": self.mine, "scene": self.scene()}

    def meet_rivals(self) -> None:
        """The rules on this same match, to compare with."""
        if self.rivals is None:
            made = [record(w, self.scenario, self.seed, self.rules) for w in ("fcfs", "sjf", "least_area")]
            self.rivals = [{**r["match"], "recording": RECORDINGS.add(r)} for r in made]
            jobs = [self._named(j) for j in self.so_far["jobs"]]
            self.mine = RECORDINGS.add({**self.so_far, "jobs": jobs, "rules": made[0]["rules"],
                                        "match": {"scheduler": "you", "scenario": self.scenario, "seed": self.seed, **self.env.result()}})


class _Numbering:
    """Lets an agent name a placement from its own short list."""

    def __init__(self, env, names):
        self._env, self._names = env, names

    def encode(self, row: int, allocator: int | str = 0) -> int:
        return row + 1000 * (self._names.index(allocator) if isinstance(allocator, str) else allocator)

    def __getattr__(self, key):
        return getattr(self._env, key)


SESSIONS: dict[int, Session] = {}
SESSION_LOCK = threading.Lock()


def new_session(body: dict) -> dict:
    where = _scenarios([body.get("scenario")])[0]
    session = Session(where, _number(body, "seed", 1, 1, 10 ** 6 * TRIALS), _number(body, "jobs", 120, 20, 1000))
    with SESSION_LOCK:
        key = max(SESSIONS, default=0) + 1
        while len(SESSIONS) >= 4:                    # forget the oldest games
            SESSIONS.pop(min(SESSIONS)).env.close()
        SESSIONS[key] = session
    return {"session": key, **session.view()}


# --------------------------------------------------------------------------- #
# Agent: one that is asked now and then
# --------------------------------------------------------------------------- #

TALKS: dict[int, Talk] = {}
TALK_LOCK, TALK_COUNT = threading.Lock(), itertools.count(1)


def _timing(body: dict) -> dialogue.Timing:
    said = body.get("timing", {})
    if not isinstance(said, dict) or set(said) - set(dialogue.Timing.KEYS):
        raise Refused("say when the agent is asked")
    try:
        return dialogue.Timing(**{k: tuple(v) if isinstance(v, list) else v for k, v in said.items() if v not in (None, "", [])})
    except TypeError:
        raise Refused("say when the agent is asked") from None


def agent_spec(body: dict) -> dict:
    """The agent as a text that works wherever a scheduler does, with how often it would be asked at fixed times."""
    base, timing = str(body.get("agent", "")).strip(), _timing(body)
    if base == "you":
        return {"spec": "", "timing": str(timing)}
    return {"spec": agents.read(f"{base} {timing}", files=False).name, "timing": str(timing)}


def start_talk(body: dict) -> dict:
    _still_current()
    where, seed, timing = _scenarios([body.get("scenario")])[0], _number(body, "seed", 1, 1, 10 ** 6 * TRIALS), _timing(body)
    body = {"agent": "joined", **body}
    by_hand = body["agent"] == "you"
    who = agents.AgentScheduler("joined", None, timing, "you") if by_hand else agents.read(f"{str(body.get('agent', '')).strip()} {timing}", files=False)
    beside = [schedulers.resolve(s, files=False) for s in (_schedulers(body["beside"]) if body.get("beside") else [])][:SIDE_BY_SIDE - 1]
    if any(isinstance(b, agents.AgentScheduler) for b in beside):
        raise Refused("beside an agent here stand rules; compare several agents in an experiment")
    rules = fair(_rules(body, [where], MOST["watch"]), [who, *beside])
    opening(where, seed, rules, scenarios.config(where, seed, needed(where, rules))[2])                # say what does not fit before it starts
    with TALK_LOCK:
        for k in [k for k, t in TALKS.items() if t.status != "running"][:-2]:
            TALKS.pop(k)
        if sum(t.status == "running" for t in TALKS.values()) >= 4:
            raise Refused("four matches with agents are on already: stop one")
        key = next(TALK_COUNT)
        TALKS[key] = Talk(key, who, where, seed, rules, beside, RECORDINGS.add, DESK, by_hand)
    return TALKS[key].view(0, 0)


def _talk(query: dict) -> Talk:
    talk = TALKS.get(int(query["id"])) if str(query.get("id", "")).isdigit() else None
    if talk is None:
        raise Refused("this match is gone: start a new one")
    return talk


def talks(_query: dict) -> list[dict]:
    """The matches with agents that are on or were, the latest first: one may have been started by an app, or on another page."""
    return [{"talk": k, "status": t.status, "agent": t.who.name, "scenario": t.where, "seed": t.seed, "asked": len(t.calls), "jobs": t.rules.jobs} for k, t in sorted(TALKS.items(), reverse=True)]


def _whole(query: dict, key: str) -> int:
    return int(query[key]) if str(query.get(key, "")).isdigit() else 0


def say_to_talk(body: dict) -> dict:
    said = body.get("said")
    if not isinstance(said, dict):
        raise Refused("an answer is an object")
    _talk(body).say(_number(body, "call", 0, 0, 10 ** 9), said)
    return {"ok": True}


def stop_talk(body: dict) -> dict:
    _talk(body).stop()
    return {"ok": True}


def ask_at_desk(query: dict, body: dict):
    try:
        patience = float(query.get("patience", 3600))
    except ValueError:
        raise Refused("patience is a number of seconds") from None
    return DESK.ask(body, patience if 0 <= patience <= 86400 else 3600.0)


def next_question(query: dict, there) -> dict:
    try:
        return DESK.next(float(query.get("wait", 25)), there, query.get("as", "")[:60])
    except ValueError:
        raise Refused("wait is a number of seconds") from None


# --------------------------------------------------------------------------- #
# Your own scenarios
# --------------------------------------------------------------------------- #

def mine() -> dict:
    out = []
    for name in own.names():
        try:
            d = own.load(name)
            out.append({**{k: d.get(k) for k in ("name", "kind", "base", "machine", "changes", "mix", "about", "left_out", "invented", "jobs", "follow", "follow_guessed", "began")},
                        "nodes": scenarios.get(name).nodes, "scenario": name})
        except ValueError as exc:
            out.append({"name": name.split("/")[1], "kind": "damaged", "about": str(exc), "scenario": name})
    return {"mine": out, "machines": about()["machines"]}


def _look(name: str, seed: int = 1) -> dict:
    """What it holds, read back from the trace the matches will use."""
    return own.summary(*realism.submitted(name, seed))


def how_real(query: dict) -> dict:
    name = _scenarios([query.get("scenario")])[0]
    return {"scenario": name, "rows": realism.beside(realism.of_scenario(name)),
            "machines": {k: m["source"] for k, m in realism.reference()["machines"].items()}}


def design(body: dict) -> dict:
    nodes = body.get("nodes")
    keep = {"base": str(body.get("base", "baseline")), "machine": str(body.get("machine", "mini")), "nodes": nodes if nodes else None,
            "changes": body.get("changes") or {}, "mix": body.get("mix") or None}
    if not isinstance(keep["changes"], dict):
        raise Refused("changes must be an object")
    with MINE_LOCK:
        d = own.design(str(body.get("name", "")), **keep, about=str(body.get("about", "")), replace=bool(body.get("replace")))
        try:
            return {"scenario": f"{own.PREFIX}/{d['name']}", "look": _look(f"{own.PREFIX}/{d['name']}"), **mine()}
        except (ValueError, ArithmeticError) as exc:
            own.remove(d["name"])
            raise Refused(f"this cannot be generated: {exc}") from None


def bring(body: dict) -> dict:
    text = body.get("text")
    if not isinstance(text, str) or not text.strip():
        raise Refused("choose a trace file first")
    nodes = body.get("nodes")
    with MINE_LOCK:
        d = own.bring(str(body.get("name", "")), text, machine=str(body.get("machine", "mini")), nodes=nodes if nodes else None,
                      procs_per_node=body.get("procs_per_node", 1), invent=bool(body.get("invent", True)),
                      faster=_number(body, "faster", 1.0, 0.05, 20), replace=bool(body.get("replace")))
        return {"scenario": f"{own.PREFIX}/{d['name']}", "look": _look(f"{own.PREFIX}/{d['name']}"), **mine()}


def forget(body: dict) -> dict:
    with MINE_LOCK:
        own.remove(str(body.get("name", "")))
        return mine()


MINE_LOCK = threading.Lock()


def in_session(body: dict, action: str) -> dict:
    session = SESSIONS.get(_number(body, "session", 0, 0, 10 ** 9))
    if session is None:
        raise Refused("this game is gone: start a new one")
    with session.lock:
        if action == "move":
            nodes = body.get("nodes")
            if nodes is not None and not isinstance(nodes, list):
                raise Refused("nodes must be a list")
            session.move(_number(body, "row", 0, 0, 1000), str(body.get("allocator", "first_fit")), nodes)
        elif action == "let":
            session.let(_schedulers([body.get("scheduler", "fcfs")])[0], _number(body, "steps", 1, 1, 5000))
        if session.over:
            session.meet_rivals()
        return {"session": body["session"], **session.view()}


# --------------------------------------------------------------------------- #
# Reading
# --------------------------------------------------------------------------- #

def _as_changes(scenario: str) -> dict:
    """What a built-in scenario sets, in the words of own.CHANGES: where a design starts from."""
    s = synthetic.SCENARIOS[scenario]
    perf, usual = s.get("system", {}).get("performance", {}), synthetic.COMMON_PERFORMANCE
    speed = {**usual["node_speed"], **perf.get("node_speed", {})}
    supply = perf.get("thermal", {}).get("supply_c", usual["thermal"]["supply_c"])
    return {"load": s.get("load", 0.75), "days": s.get("days"), "campaign": s.get("campaign", 1.0), "size_scale": s.get("size_scale", 1.0),
            "run_scale": s.get("run_scale", 1.0), "capability": s.get("capability", 0.0), "estimate": s.get("estimate", 1.0),
            "reacts": s.get("reacts", synthetic.HABITS["reacts"]), "adaptive": 0.0, **{k: own.numbers(s, synthetic.machine_spec("mini"))[k] for k in ("giants", "big_memory", "penalty", "bursts", "file_bursts", "busy_speed", "bad_speed", "wave_c", "mttr_hours")},
            "comm_scale": s.get("comm_scale", 1.0), "io_scale": s.get("io_scale", 1.0), "power_scale": s.get("power_scale", 1.0),
            "taper": perf.get("network", {}).get("taper"), "file_system": perf.get("file_system", {}).get("gbs", 1.0),
            "spread": speed["spread"], "slow_fraction": speed["slow_fraction"], "slow_factor": speed["slow_factor"],
            "supply_c": supply if isinstance(supply, (int, float)) else None, "cap": s.get("cap", 0),
            "mtbf_hours": s.get("node_events", {}).get("failures", {}).get("mtbf_hours", 0), "mix": s.get("mix", synthetic.DEFAULT_MIX)}


# Seconds of one processor for 1,000 jobs, measured on an M-series Mac: for a first guess of how long something takes.
PACE = {"mini": 0.04, "medium": 0.09, "large": 0.17, "giant": 0.25, "frontier": 0.17, "aurora": 0.15, "elcapitan": 0.18, "perlmutter": 0.15, "polaris": 0.05, "summit": 0.07}


def _kind(name: str) -> dict:
    """Of a scenario of one's own: its machine, and what suits it."""
    s = scenarios.get(name)
    kind, (jobs, warmup) = own.load(name)["machine"], scenarios.usual(s)
    return {"kind": kind, "nodes": s.nodes, "jobs": jobs, "warmup": float(warmup[:-1]), "pace": PACE[synthetic.base_of(kind)]}


def _layouts(machine: str) -> list[dict]:
    """The networks one can choose for a machine that is nobody's; the first is what it has if nothing is chosen."""
    if machine not in synthetic.INVENTED:
        return []
    usual = synthetic.AS_BUILT[machine].get("layout", "")
    plain = [] if usual else [{"name": "", "label": "One way out", "say": "Invented: 8 groups with 32 nodes each, and a single way out of every group, with 57% of what its nodes can send. The simplest network, and what mini always had."}]
    return plain + [{"name": "" if k == usual else k, "label": label, "say": synthetic.VARIANTS[f"{machine}-{k}"]["wires"]["say"]}
                    for k, label in sorted(synthetic.LAYOUTS.items(), key=lambda x: x[0] != usual)]


def about() -> dict:
    usual = {m: scenarios.usual(scenarios.get(f"{m}/baseline")) for m in synthetic.MACHINES}
    return {
        "app": "CQLab", "version": __version__, "dataset": synthetic.VERSION, "home": str(places.home()), "pid": os.getpid(), "stops_well": True, "updated": _age() > BORN,
        "machines": [{"name": m, "title": spec["title"], "nodes": synthetic.nodes_of(spec), "cabinets": synthetic.cabinets_of(spec),
                      "title_short": f"{m}, {synthetic.nodes_of(spec):,} nodes", "recorded": False, "jobs": usual[m][0], "warmup": float(usual[m][1][:-1]), "pace": PACE[m],
                      "invented": m in synthetic.INVENTED, "layouts": _layouts(m), "topology": spec["topology"], "floor": spec["floor"], "wires": spec.get("wires"), "published": spec["published"], "assumed": spec["assumed"],
                      "scenarios": [{"name": f"{m}/{s}", "short": s, "about": synthetic.SCENARIOS[s]["shows"], "recorded": False}
                                    for s in scenarios.names(m)]} for m, spec in synthetic.AS_BUILT.items()]
        + ([{"name": own.PREFIX, "title": "Your own", "title_short": "Your own", "nodes": 0,
            "scenarios": [{"name": s.name, "short": s.name.split("/")[1], "about": s.about, "recorded": s.recorded, **_kind(s.name)}
                          for s in scenarios.listing() if s.machine == own.PREFIX]}] if edition.has("page", "design") else []),
        "edition": edition.view(),
        "contrary": synthetic.CONTRARY, "alone": synthetic.ALONE, "trials": TRIALS,
        "strength": {k: {"low": lo, "high": hi, "about": what} for k, (lo, hi, what) in {**scenarios.STRENGTH, **scenarios.VARY}.items()}, "most": MOST,
        "numbers": {k: {"low": lo, "high": hi, "about": what} for k, (lo, hi, what) in scenarios.NUMBERS.items()},
        "changes": {k: {"low": lo, "high": hi, "about": what} for k, (lo, hi, what) in own.CHANGES.items()},
        "designs": {s: _as_changes(s) for s in synthetic.SCENARIOS}, "mix": synthetic.DEFAULT_MIX,
        "schedulers": schedulers.listing(), "allocators": ALLOCATORS,
        "agents": {"events": dialogue.EVENTS, "options": agents.options(), "examples": [{"name": n, "about": examples.get(n).__doc__, "code": inspect.getsource(examples.get(n))} for n in examples.names()]},
        "metrics": {k: {"label": v[0], "unit": v[1], "kind": v[2]} for k, v in METRICS.items()},
        "names": {"job": JOB_NAMES, "machine": MACHINE_NAMES, "functions": list(FUNCTIONS)},
        "starts": tune.STARTS,
        "parts": {k: {"low": lo, "high": hi, "unit": unit, "about": what} for k, (lo, hi, unit, what) in upgrade.PARTS.items()},
    }


RESULT = re.compile(r"^[A-Za-z0-9][A-Za-z0-9 ._()-]{0,60}$")


def _result_file(name) -> Path:
    path = RESULTS / f"{name}.json"
    if not isinstance(name, str) or not RESULT.match(name) or not path.is_file():
        raise Refused("no such result")
    return path


@functools.lru_cache(maxsize=4)
def _opened(path: str, changed: float, size: int) -> Board:
    board = Board.load(path)
    if any(m.get("agent") for m in board.matches):
        remember(board.matches, board.as_played())
        for m in board.matches:
            if m.get("agent"):
                try:
                    schedulers.resolve(m["scheduler"], files=False)
                except ValueError:                     # from the command line: a file or a program, which nobody may start from here
                    HEARD_ONLY.add(m["scheduler"])
    return board


def _board(path: Path) -> Board:
    about = path.stat()
    return _opened(str(path), about.st_mtime, about.st_size)


SEEN: dict[tuple, dict] = {}                          # what the list says of a file, until it changes


def results() -> list[dict]:
    out = []
    for path in sorted(RESULTS.glob("*.json"), key=lambda p: p.stat().st_mtime, reverse=True)[:200]:
        key = (path.name, path.stat().st_mtime, path.stat().st_size)
        if key in SEEN:
            out.append(SEEN[key])
            continue
        try:
            b = Board.load(path)
            measure = "turnaround_h" if b.rules.get("same_jobs") else "slowdown"
            asked = b.made_with.get("upgrade")             # the larger machines beside them are only the yardstick
            top = [r for r in b.ranking(measure) if not asked or r["scheduler"] in asked or r["scheduler"] == b.reference]
        except (OSError, ValueError, TypeError, KeyError, AttributeError):
            out.append({"name": path.stem, "damaged": True})
            continue
        best = top[0] if top else None
        out.append({"name": path.stem, "schedulers": [s for s in b.schedulers if not asked or s in asked or s == b.reference], "scenarios": b.scenarios, "seeds": len(b.seeds), "seed": seed_value(b), "by_chance": bool(b.made_with.get("by_chance")), "when": path.stat().st_mtime,
                    "best": best and best["scheduler"], "clear": bool(best and best["clear"]), "change": best and best["change"], "reference": b.reference,
                    "dataset": b.made_with.get("dataset"), "foresaw": b.foresaw, "upgrade": bool(asked), "doubted": bool(b.doubts), "measure": "time to result" if measure == "turnaround_h" else "slowdown"})
        SEEN[key] = out[-1]
    return out


def _sound(look, path: Path) -> dict:
    """What look(board) says. A file that reads well may still hold nonsense deeper down."""
    board = _board(path)
    try:
        return look(board)
    except (TypeError, KeyError, AttributeError, IndexError, ZeroDivisionError, OverflowError):
        raise Refused(f"{path.name} is damaged") from None


def _against(board: Board, reference) -> Board:
    """The same matches, everybody measured against another one."""
    if not reference or reference == board.reference:
        return board
    if reference not in board.schedulers:
        raise Refused(f"{reference} did not take part")
    return replace(board, reference=reference)


def result(name: str, reference: str | None = None) -> dict:
    return _sound(lambda board: board_view(_against(board, reference)), _result_file(name))


def why(query: dict) -> dict:
    return _sound(lambda board: _against(board, query.get("reference")).why(str(query.get("scheduler", "")), query.get("scenario") or None), _result_file(query.get("name")))


def rename_result(body: dict) -> list[dict]:
    path, new = _result_file(body.get("name")), str(body.get("to", "")).strip()
    if not RESULT.match(new):
        raise Refused("a name has letters, digits, spaces and . _ - ( ), at most 60")
    if new != path.stem and (RESULTS / f"{new}.json").exists():
        raise Refused(f"there is already a result named '{new}'")
    path.rename(RESULTS / f"{new}.json")
    return results()


def bring_result(body: dict) -> dict:
    """A result from elsewhere, such as one that the command line saved on another computer."""
    stem = re.sub(r"[^A-Za-z0-9 ._()-]+", "_", re.sub(r"\.json$", "", str(body.get("name", "")), flags=re.I)).strip(" ._-")[:50] or "result"
    stem = stem if RESULT.match(stem) else f"result {stem}"[:50]
    board = Board.read(str(body.get("text", "")), f"{stem}.json")
    try:
        if not board_view(board)["tables"]["slowdown"]:      # it has to be one that can be shown
            raise KeyError
    except (TypeError, KeyError, AttributeError, IndexError, ZeroDivisionError, OverflowError):
        raise Refused(f"{stem}.json is damaged, or no result of CQLab") from None
    name, k = stem, 2
    while (RESULTS / f"{name}.json").exists():
        name, k = f"{stem} ({k})", k + 1
    board.save(RESULTS / f"{name}.json")
    return {"name": name, "results": results()}


def remove_result(body: dict) -> list[dict]:
    _result_file(body.get("name")).unlink()
    return results()


def as_page(query: dict) -> bytes:
    ids = query.get("ids", "").split(",")
    if len(ids) > SIDE_BY_SIDE:
        raise Refused(f"up to {SIDE_BY_SIDE} matches side by side")
    return page.build([json.loads(RECORDINGS.get(i)) for i in ids]).encode()


def check_formula(text: str) -> dict:
    if agents.take_apart(text):
        return {"ok": True, "name": schedulers.resolve(text, files=False).name}
    compile_formula(text)
    return {"ok": True}


class Handler(BaseHTTPRequestHandler):
    server_version = "CQLab"
    GET = {"/api/about": lambda q: about(), "/api/work": lambda q: WORK.view(), "/api/results": lambda q: results(),
           "/api/result": lambda q: result(q.get("name", ""), q.get("reference")), "/api/recording": lambda q: RECORDINGS.get(q.get("id", "")), "/api/facts": facts, "/api/numbers": lambda q: scenarios.numbers(_scenarios([q.get("scenario")])[0]), "/api/live": lambda q: _ask_live(q).view(), "/api/live/part": live_part,
           "/api/agent/talks": talks, "/api/agent/talk": lambda q: _talk(q).view(_whole(q, "from"), _whole(q, "scene")), "/api/agent/state": lambda q: _talk(q).state(_whole(q, "call")),
           "/api/mine": lambda q: mine(), "/api/realism": how_real, "/api/why": why, "/api/doubts": see_doubts, "/api/upgrade/study": old_study}
    POST = {"/api/compare": start_compare, "/api/stop": lambda b: WORK.stop(), "/api/doubts": start_doubts, "/api/watch": watch, "/api/watch/live": watch_live,
            "/api/agent/start": start_talk, "/api/agent/stop": stop_talk, "/api/agent/say": say_to_talk, "/api/agent/spec": agent_spec, "/api/agent/answer": DESK.answer,
            "/api/mine/design": design, "/api/mine/trace": bring, "/api/mine/remove": forget,
            "/api/result/rename": rename_result, "/api/result/remove": remove_result, "/api/result/bring": bring_result,
            "/api/tune/read": lambda b: tune.knobs(str(b.get("text", ""))[:2000]), "/api/tune/judge": judge, "/api/tune/test": start_test,
            "/api/upgrade/parts": machine_parts,
            "/api/tune/keep": keep_rule, "/api/tune/remove": forget_rule, "/api/formula": lambda b: check_formula(str(b.get("text", ""))), "/api/play": new_session,
            "/api/play/move": lambda b: in_session(b, "move"), "/api/play/let": lambda b: in_session(b, "let")}

    def _ours(self) -> bool:
        """Addressed to this server by its own name, and not sent by another site's page."""
        port = self.server.server_address[1]
        hosts = {f"127.0.0.1:{port}", f"localhost:{port}"}
        origin = self.headers.get("Origin")
        elsewhere = self.headers.get("Sec-Fetch-Site") in ("cross-site", "same-site") and self.path.startswith("/api/")      # a picture or a link in another page has no Origin
        return self.headers.get("Host") in hosts and (origin is None or urlparse(origin).netloc in hosts) and not elsewhere

    def _listens(self) -> bool:
        """Whether whoever asked is still there: one that has gone closed the connection."""
        try:
            return not select.select([self.connection], [], [], 0)[0] or bool(self.connection.recv(1, socket.MSG_PEEK))
        except OSError:
            return False

    timeout = 60                                     # a connection that says nothing is let go

    def _answer(self, code: int, body: bytes, kind: str, save_as: str = "") -> None:
        self.send_response(code)
        self.send_header("X-CQLab", __version__)
        if save_as:
            self.send_header("Content-Disposition", f'attachment; filename="{save_as}"')
        self.send_header("Content-Type", f"{kind}; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Security-Policy", "default-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:")
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def _json(self, code: int, data) -> None:
        text = data if isinstance(data, bytes) else json.dumps(data, allow_nan=False, default=str).encode()
        self._answer(code, text, "application/json")

    def _call(self, handler, argument) -> None:
        try:
            self._json(200, handler(argument))
        except (ValueError, EngineError, AgentError) as exc:
            self._json(400, {"error": str(exc)})
        except Status as exc:
            self._json(exc.code, {"error": str(exc)})
        except Exception as exc:
            self._json(500, {"error": f"{type(exc).__name__}: {exc}"})

    def do_GET(self):
        if not self._ours():
            return self._json(403, {"error": "open this page as http://127.0.0.1 on the computer it runs on"})
        url = urlparse(self.path)
        if edition.closed(url.path):
            return self._json(404, {"error": "not in this edition"})
        if url.path in self.GET:
            return self._call(self.GET[url.path], {k: v[0] for k, v in parse_qs(url.query).items()})
        if url.path == "/mcp":                       # nothing is sent there unasked
            return self._nothing_here()
        if url.path == "/api/agent/next":
            return self._call(functools.partial(next_question, there=self._listens), {k: v[0] for k, v in parse_qs(url.query).items()})
        if url.path in ("/api/agent", "/api/agent/"):
            return self._json(200, guide(f"http://127.0.0.1:{self.server.server_address[1]}"))
        if url.path == "/api/page":
            try:
                return self._answer(200, as_page({k: v[0] for k, v in parse_qs(url.query).items()}), "text/html", "cqlab_match.html")
            except ValueError as exc:
                return self._json(400, {"error": str(exc)})
        if url.path == "/api/result/file":                   # to take along, or to show somebody
            try:
                path = _result_file(parse_qs(url.query).get("name", [""])[0])
                return self._answer(200, path.read_bytes(), "application/json", f"{path.stem}.json")
            except (ValueError, OSError) as exc:
                return self._json(400, {"error": str(exc)})
        name = "index.html" if url.path == "/" else url.path.lstrip("/")
        body = (_files() if os.environ.get("CQLAB_DEV") else PAGE).get(name)
        if body is None:
            return self._json(404, {"error": "not found"})
        self._answer(200, body, TYPES[Path(name).suffix])

    def _nothing_here(self) -> None:
        self.send_response(405)
        self.send_header("Allow", "POST")
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_DELETE(self):
        self._nothing_here()

    def _mcp(self) -> None:
        """An app with tools: cqbridge/mcp.py. It plays here as any agent that joins."""
        size = self.headers.get("Content-Length") or ""
        if not size.isdigit() or int(size) > 1_000_000:
            self.close_connection = True
            return self._json(400, {"jsonrpc": "2.0", "id": None, "error": {"code": -32600, "message": "a message has a length of at most 1 MB"}})
        status, body = Mcp(Page(f"http://127.0.0.1:{self.server.server_address[1]}")).http(self.rfile.read(int(size)), self.headers)
        self._answer(status, body, "application/json")

    def do_POST(self):
        if not self._ours():
            return self._json(403, {"error": "not from this page"})
        url = urlparse(self.path)
        if edition.closed(url.path):
            return self._json(404, {"error": "not in this edition"})
        if url.path == "/mcp":
            return self._mcp()
        where, handler = url.path, self.POST.get(url.path)
        if where == "/api/agent/ask":                # of a match that plays in another process: matches.py
            handler = functools.partial(ask_at_desk, {k: v[0] for k, v in parse_qs(url.query).items()})
        if handler is None:
            return self._json(404, {"error": "not found"})
        try:
            size, most = int(self.headers.get("Content-Length") or 0), 200_000_000 if where in ("/api/mine/trace", "/api/result/bring", "/api/agent/ask") else 100_000
            if not 0 <= size <= most:
                self.close_connection = True         # what follows is not read
                raise ValueError("the trace is larger than 200 MB: cut it into parts" if where == "/api/mine/trace" else "the file is larger than 200 MB" if most > 1e6 else "the request is too long")
            body = json.loads(self.rfile.read(size) or b"{}")
            if not isinstance(body, dict):
                raise ValueError("expected an object")
        except ValueError as exc:
            return self._json(400, {"error": f"bad request: {exc}"})
        self._call(handler, body)

    def log_message(self, *args):
        pass


class Server(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 128                         # the default of 5 drops requests on a busy machine


def _who_is_at(port: int) -> dict | None:
    """The CQLab that answers there, if one does."""
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/about", timeout=3) as r:
            said = json.loads(r.read())
        return said if isinstance(said, dict) and "schedulers" in said and "machines" in said else None
    except (OSError, ValueError):
        return None


PORTS = range(8200, 8220)                            # where CQLab looks for a place


def _runs_cqlab(pid: int) -> bool:
    """Whether this process is a CQLab server, as far as the system can tell: nothing else is ever stopped."""
    try:
        line = subprocess.run(["ps", "-o", "command=", "-p", str(pid)], capture_output=True, text=True, timeout=5).stdout
    except (OSError, subprocess.SubprocessError):
        return False
    return bool(re.search(r"\bweb\b", line) and re.search(r"cqlab|[/ ]lab\b", line, re.I))


def _replace_older(ports) -> list[int]:
    """Stop the CQLabs of this folder that still run at these ports: a new one takes their place. One of another
    folder, or another program, is left alone. Returns the ports that are free now."""
    free = []
    for at in ports:
        with socket.socket() as probe:
            probe.settimeout(0.5)
            if probe.connect_ex(("127.0.0.1", at)):
                continue                             # nobody there
        other = _who_is_at(at)
        pid = (other or {}).get("pid")
        if not isinstance(pid, int) or pid == os.getpid() or other.get("home") != str(places.home()) or not _runs_cqlab(pid):
            continue
        for how in (signal.SIGTERM, getattr(signal, "SIGKILL", signal.SIGTERM)):      # it may first have trials to keep
            try:
                os.kill(pid, how)
            except OSError:
                break
            until = time.monotonic() + (30 if how == signal.SIGTERM and other.get("stops_well") else 5)
            while time.monotonic() < until and _alive(pid):
                time.sleep(0.05)
            if not _alive(pid):
                break
        if not _alive(pid):
            print(f"Stopped the CQLab that was running ({other.get('version', 'an older one')}, port {at}).", flush=True)
            free.append(at)
    return free


def _alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except OSError:
        return True
    # A process that has ended stays in the list until its parent looks.
    try:
        return not subprocess.run(["ps", "-o", "state=", "-p", str(pid)], capture_output=True, text=True, timeout=5).stdout.strip().startswith("Z")
    except (OSError, subprocess.SubprocessError):
        return True


def start_here() -> str:
    """The page, served by this process beside whatever it does, until it ends: for show.py. Returns its address."""
    from ..engine import find_engine
    find_engine()
    for at in PORTS:
        try:
            server = Server(("127.0.0.1", at), Handler)
            break
        except OSError:
            continue
    else:
        raise ValueError(f"no free port from {PORTS[0]} to {PORTS[-1]}")
    url = f"http://127.0.0.1:{server.server_address[1]}"
    os.environ[agents.DESK] = url
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return url


def serve(port: int | None = None, open_browser: bool = True, beside: bool = False) -> None:
    """`beside`: leave a CQLab that is running alone, and take the next free port."""
    from ..engine import find_engine
    find_engine()                                    # say what is missing before a page does
    if not beside:
        _replace_older(dict.fromkeys([*([port] if port else []), *PORTS]))
    server, first = None, port or PORTS[0]
    for at in [first] if port else PORTS:
        try:
            server = Server(("127.0.0.1", at), Handler)
            break
        except OSError:
            other = _who_is_at(at)
            print(f"Port {at} is taken by " + (f"another CQLab ({other.get('version', 'an older one')}"
                  + (f", process {other['pid']}" if "pid" in other else "") + ")." if other else "another program."), flush=True)
    if server is None:
        raise ValueError("choose a free port with --port")
    url = f"http://127.0.0.1:{server.server_address[1]}"
    os.environ[agents.DESK] = url                    # where matches in other processes bring the questions for agents that join
    print(f"CQLab is at {url}  (Ctrl-C to stop)", flush=True)
    if open_browser:
        threading.Timer(0.5, webbrowser.open, [url]).start()
    def told_to_stop(*_):
        signal.signal(signal.SIGTERM, signal.SIG_IGN)        # once is enough
        print("\nStopped from outside, most likely because a new CQLab was started.", flush=True)
        raise KeyboardInterrupt
    if threading.current_thread() is threading.main_thread():
        signal.signal(signal.SIGTERM, told_to_stop)          # a new CQLab takes over, or the system shuts down
    try:
        server.serve_forever()
    finally:
        for t in TALKS.values():
            t.stop()
        WORK.wind_down()
        for s in SESSIONS.values():
            s.env.close()
        server.server_close()
