"""Agents that CQLab asks now and then.

An agent looks at a state and answers with a selection (dialogue.py says what both are). How it is reached is the
business of a library of its own, cqbridge, with one option for each way:

  a function            cqlab.agent(decide, every="30min", on=["ended"])     decide(state) -> selection
  a Python file         "my_agent.py <every=30min>"                          with such a function named decide
  a program             "run ./my_agent --fast <every=30min>"                a state a line on its input, an answer a line on its output
  an address            "http://127.0.0.1:9000 <every=30min>"                a state in every POST, the answer in the reply
  whoever joins         "joined <every=30min>"                               it asks CQLab for the next state itself (web/server.py)
  one of our examples   "example/switch <every=30min>"                       examples.py
  an option of yours    whatever its text begins with                        a file in the folder bridges/, or @cqbridge.option

Behind it, in < and >, stands when it is asked (dialogue.Timing). It works wherever a scheduler does.
"""

from __future__ import annotations

import importlib
import importlib.util
import os
import pickle
import queue
import re
import sys
import threading
import time

import cqbridge
from cqbridge import AddressBridge, AgentError, Bridge, FunctionBridge, NoAnswer

from . import dialogue, examples, places, schedulers
from .dialogue import BadAnswer, Dialogue, Timing

RESULT = ("slowdown", "wait_h", "turnaround_h", "unfair", "jobs")      # what an agent hears at the end, of the jobs that count
MOST_FAULTS = 3                                       # in a row, then the match is given up
MOST_KEPT = 100_000                                   # numbers of jobs in the answers of a match that are kept with its result
DESK = "CQLAB_DESK"                                   # where agents that join are served: the address of the web server


# ── Options that only CQLab has ─────────────────────────────────────────────

@cqbridge.option("joined", starts="joined", about="Whoever asks CQLab's web page for the next state", page=True)
class JoinedBridge(AddressBridge):
    patience = 3600.0

    def __init__(self, _text: str = "joined"):
        desk = os.environ.get(DESK)
        if not desk:
            raise AgentError("agents join at CQLab's web page: start it with `lab web`, and use this agent there")
        super().__init__(f"{desk}/api/agent/ask", "Is CQLab still running?")

    def ask(self, state, patience):
        at = self._to
        self._to = (*at[:3], f"/api/agent/ask?patience={patience:g}")      # the server gives up first
        try:
            return super().ask(state, patience + 10)
        finally:
            self._to = at


@cqbridge.option("example", starts=examples.PREFIX, about="One of CQLab's own, to try: " + ", ".join(examples.names()), page=True)
def _example(text: str) -> Bridge:
    return FunctionBridge(examples.get(text), text)


YOURS: dict[str, str] = {}                            # what is wrong with files in bridges/


def load_yours() -> None:
    """Options in files of the user's own: <home>/bridges/*.py, once in every process."""
    folder = places.home() / "bridges"
    for path in sorted(folder.glob("*.py")) if folder.is_dir() else ():
        name = f"cqbridge_yours_{re.sub(r'[^0-9A-Za-z_]', '_', path.stem)}"
        if name in sys.modules or path.name in YOURS:
            continue
        spec = importlib.util.spec_from_file_location(name, path)
        module = sys.modules[name] = importlib.util.module_from_spec(spec)
        try:
            spec.loader.exec_module(module)
        except Exception as exc:
            del sys.modules[name]
            YOURS[path.name] = str(cqbridge.core.blame(f"bridges/{path.name}", exc, str(path))).replace("the agent ", "", 1)


def find(text: str) -> cqbridge.Option | None:
    load_yours()
    return cqbridge.find(text)


def options() -> list[dict]:
    """Every way to reach an agent, for a list."""
    load_yours()
    own = {"program", "address", "joined", "example"}
    out = [{"name": "file", "starts": ["<file>.py"], "about": "A Python file with decide(state)", "page": False, "mine": False}]
    return out + [{"name": o.name, "starts": list(o.starts), "about": o.about, "page": o.page is not None, "mine": o.name not in own} for o in cqbridge.OPTIONS.values()]


class RepeatBridge(Bridge):
    """What an agent answered in a match that was played, in the same order."""

    def __init__(self, answers: list):
        self._answers = iter(answers)

    def ask(self, state, patience):
        try:
            at, said, self.late = next(self._answers)
        except StopIteration:
            raise AgentError("this match is not the one these answers were given in: they are used up") from None
        if abs(at - state["time_s"]) > 0.02:
            raise AgentError(f"this match is not the one these answers were given in: question {state['call']} came at another time")
        return said


# ── The scheduler ───────────────────────────────────────────────────────────

class AgentScheduler(schedulers.Scheduler):
    """An agent behind a bridge, asked when its timing says so. matches.play() hands it the whole match."""

    sees_running, sees_rows = True, False

    def __init__(self, kind: str, target, timing: Timing, name: str, allocator: str = "first_fit", about: str = ""):
        """kind: "function" (target is it), "file" (its path), "repeat" (answers), or the name of an option (the text it knows)."""
        self.kind, self.target, self.timing, self.allocator = kind, target, timing, allocator
        self.base = name + (f" @ {allocator}" if allocator != "first_fit" else "")
        self.name = f"{self.base} {timing}"
        self.about = about or "An agent"
        self.on_question = self.on_call = None         # for whoever looks on: told of the environment before every question, and of question and answer after it

    def __getstate__(self):
        if self.kind in cqbridge.OPTIONS and cqbridge.OPTIONS[self.kind].make.__module__ in ("__main__", "__mp_main__"):
            raise pickle.PicklingError(f"the option {self.kind} is defined in the script")      # then it plays in this process
        return {**self.__dict__, "on_question": None, "on_call": None, "_from": cqbridge.OPTIONS[self.kind].make.__module__ if self.kind in cqbridge.OPTIONS else ""}

    def bridge(self) -> Bridge:
        if self.kind == "function":
            return FunctionBridge(self.target, self.base)
        if self.kind == "file":
            return FunctionBridge(cqbridge.load(self.target), self.base)
        if self.kind == "repeat":
            return RepeatBridge(self.target)
        if self.kind not in cqbridge.OPTIONS:
            load_yours()
        if self.kind not in cqbridge.OPTIONS and getattr(self, "_from", "") and not self._from.startswith("cqbridge_yours_"):
            importlib.import_module(self._from)        # in another process: where the option was defined
        if self.kind not in cqbridge.OPTIONS:
            raise AgentError(f"there is no option '{self.kind}' to reach this agent")
        try:
            return cqbridge.OPTIONS[self.kind].make(self.target)
        except (AgentError, NoAnswer):
            raise
        except Exception as exc:                       # a mistake in the option, or in what it was given
            raise cqbridge.core.blame(self.base, exc.with_traceback(exc.__traceback__.tb_next)) from exc

    def play(self, env, info: dict) -> tuple[dict, dict, object]:
        """The match from here to its end. Returns the last info, {"asked", "faults", "ms", "answers"}: each answer
        with the time of its question and the seconds until it held, and what to call once the result is known: the
        agent hears it, and is let go."""
        log, took_all, faults, in_a_row, stuck = [], [], 0, 0, 0
        bridge = self.bridge()
        patience = self.timing.patience or bridge.patience
        try:
            talk = Dialogue(env, info, self.timing, self.base, start="fcfs" if self.allocator == "first_fit" else f"fcfs @ {self.allocator}")
            while talk.state is not None:
                if self.on_question:
                    self.on_question(env)
                state, problem, began = talk.state, "", time.perf_counter()
                stuck = stuck + 1 if state["why"] == ["stuck"] else 0
                if stuck > MOST_FAULTS:
                    raise AgentError(f"the agent '{self.base}' lets nobody start: {state['machine']['queue']} jobs wait on an empty machine, and no more come")
                for _ in range(bridge.tries):
                    asked, chosen, reason, problem = {**state, "problem": problem, "why": ["again"]} if problem else state, talk.force, "", ""
                    try:
                        said = bridge.ask(asked, patience)
                        if isinstance(said, dict) and said.get("no_answer"):
                            raise NoAnswer(str(said["no_answer"])[:500])
                        chosen, reason = talk.read(said)
                        break
                    except NoAnswer as exc:
                        problem = str(exc)
                        break
                    except BadAnswer as exc:
                        problem = str(exc)
                    except AgentError:
                        raise
                    except Exception as exc:
                        raise cqbridge.core.blame(self.base, exc.with_traceback(exc.__traceback__.tb_next)) from exc
                took = time.perf_counter() - began
                if problem:
                    faults, in_a_row = faults + 1, in_a_row + 1
                    if in_a_row >= MOST_FAULTS:
                        raise AgentError(f"the agent '{self.base}' gave no answer that can be used {MOST_FAULTS} times in a row. The last time, {state['clock']}: {problem}")
                else:
                    in_a_row = 0
                took_all.append(took)
                before = talk.force
                if self.kind == "repeat":
                    took = bridge.late if self.timing.thinks == "real" else took
                short = _as_said(chosen, before, reason)
                call = {"call": state["call"], "time": talk.info["time"], "clock": state["clock"], "why": state["why"], "said": short, "in_force": chosen.say(), "ms": round(1000 * took, 2), "problem": problem}
                env.calls.append(call)
                if self.on_call:
                    self.on_call(call, state)
                talk.put(chosen, took)
                log.append([state["time_s"], short, talk.late if self.timing.thinks == "real" else 0])
            took_all.sort()
            if sum(len((said or {}).get("jobs", ())) for _, said, _ in log) > MOST_KEPT:
                log_kept = []                          # too much to carry along with every result: this match cannot be repeated without the agent
            else:
                log_kept = log
            over = not env.cut and talk.state is None

            def goodbye(result: dict | None = None) -> None:
                try:
                    if over:
                        bridge.end({"type": "end", "match": talk.match, "calls": len(log), "result": {k: dialogue._short(float(result[k])) for k in RESULT} if result else {},
                                    "score": {"so_far": {k: dialogue._short(float(v)) for k, v in so_far.items()}}})
                finally:
                    bridge.close()
            so_far = env.result()
            return talk.info, {"asked": len(log), "faults": faults, "ms": round(1000 * took_all[len(took_all) // 2], 3) if took_all else 0.0, "answers": log_kept}, goodbye
        except BaseException:
            bridge.close()
            raise

    def act(self, obs, info, env) -> int:
        raise AgentError(f"{self.name} is asked now and then, not for every job: let it play a whole match")


def _as_said(chosen, before, reason: str) -> dict | None:
    """An answer in few words, None for "go on": enough to give it again."""
    same = chosen is before or chosen == before and not chosen.jobs
    if same and not reason:
        return None
    out: dict = {}
    if not same:
        if chosen.only or chosen.rule != before.rule or before.only or not chosen.jobs:
            out["rule"] = dialogue.NOBODY if chosen.only else chosen.rule
        if chosen.jobs:
            out["jobs"] = [{"id": i, "place": p} if p else i for i, p in chosen.jobs]
    if reason:
        out["reason"] = reason
    return out


# ── Agents by text ──────────────────────────────────────────────────────────

KEYED = rf"(?:{'|'.join(Timing.KEYS)})\s*="
BEHIND = re.compile(rf"^(.*?)\s*<\s*({KEYED}.*)>\s*$", re.S)
MISTYPED = re.compile(r"^(\S.*?)\s*<\s*(\w+\s*=(?!=).*)>\s*$", re.S)      # with an option there is not; an agent all the same if it looks like one


def split(text: str) -> tuple[str, Timing | None]:
    """"my_agent.py <every=30min>" -> ("my_agent.py", Timing)"""
    if len(text) > 4000:
        return text.strip(), None
    m = BEHIND.match(text)
    if not m and (wrong := MISTYPED.match(text)) and (find(wrong.group(1)) or re.search(r"\.py(\s*@\s*\w+)?$", wrong.group(1))):
        m = wrong
    return (m.group(1).strip(), Timing.read(m.group(2))) if m else (text.strip(), None)


def take_apart(text: str) -> tuple[str, str] | None:
    """(the agent, its limits and machine) of "my_agent.py <every=30min> [jobs=10] {nodes=+20%}", or None if this names no agent."""
    tail = r"\s*((?:\[[^\[\]]*\]\s*)?(?:\{[^{}]*\}\s*)?)$"
    m = re.match(rf"^(.*<\s*{KEYED}.*>)" + tail, text, re.S)
    if m or text.startswith("run "):
        return (m.group(1), m.group(2)) if m else (text, "")
    m = re.match(r"^(.*?)" + tail, text, re.S)
    return (m.group(1), m.group(2)) if m and is_agent(m.group(1)) else None


def is_agent(text: str) -> bool:
    """Whether it names an agent and not a rule. A Python file may be either: that shows when it is read."""
    base, timing = split(text)
    return timing is not None or find(base) is not None or find(base.partition("@")[0].strip()) is not None


def read(text: str, files: bool = True) -> AgentScheduler:
    """The agent that a text stands for. With files=False, as from the web page, only what its option allows there:
    nothing is started here, and nobody outside this computer is called."""
    base, timing = split(text)
    timing, option = timing or Timing(), find(base)
    if option is None or option.name in ("joined", "example"):      # for these a placement may stand behind
        base, _, place = base.partition("@")
        base, place = base.strip(), place.strip() or "first_fit"
        if place not in schedulers.ALLOCATORS:
            raise ValueError(f"unknown allocator '{place}'; there are: {', '.join(schedulers.ALLOCATORS)}")
        option = find(base)
    else:
        place = "first_fit"
    if option:
        if not files:
            no = option.page(base) if option.page else f"here '{option.name}' cannot be used; use the command line: lab join \"{base}\""
            if no:
                raise ValueError(no)
        if option.name == "address":
            AddressBridge(base)                        # a wrong one is told now, not in the middle of a match
        about = examples.get(base).__doc__.split("\n")[0] if option.name == "example" else option.about
        return AgentScheduler(option.name, base, timing, base, place, about)
    if base.endswith(".py"):
        if not files:
            raise ValueError(f"here no file can be run; use the command line: lab join {base}")
        decide = cqbridge.load(base)
        return AgentScheduler("file", schedulers.full_path(base), timing, os.path.basename(base)[:-3], place, (decide.__doc__ or "").strip().split("\n")[0])
    raise ValueError(f"'{base}' is no agent: give a .py file with decide(state), \"run <program>\", an address such as http://127.0.0.1:9000, joined, or one of {', '.join(examples.names())}. "
                     "A rule is always in force and is not asked" + "".join(f". {why}" for why in YOURS.values()))


def agent(decide, every=0, on=(), when=(), gap=0, thinks=0, rules=(), show: int = 50, patience=None, place: str = "first_fit", name: str | None = None) -> AgentScheduler:
    """A function decide(state) -> selection as a scheduler, or a class with such a method, for a fresh one in every match. It is asked every so often ("30min"), when something of `on`
    happens (dialogue.EVENTS), and when a condition of `when` turns true ("queue > 50"). Give it to compare(), record() or play()."""
    if isinstance(decide, str):
        return read(decide)
    if not callable(decide):
        raise ValueError(f"not an agent: {decide!r}")
    timing = Timing(every, on, when, gap, thinks, rules, show, patience)
    return AgentScheduler("function", decide, timing, name or getattr(decide, "__name__", "my agent").replace("<lambda>", "my agent"), place, (decide.__doc__ or "").strip().split("\n")[0])


def again(match: dict) -> AgentScheduler:
    """An agent that gives the answers of a match that was played (a row of Board.matches): the match repeats exactly,
    and nobody is asked."""
    apart, said = take_apart(match["scheduler"]), match.get("agent")
    base, timing = split(apart[0]) if apart else ("", None)
    if not said or timing is None:
        raise ValueError("no agent played this match")
    if not said["answers"]:
        raise ValueError("this agent named so many jobs that its answers were not kept")
    base, _, place = base.partition(" @ ") if not base.startswith(("run ", "http")) else (base, "", "")
    out = AgentScheduler("repeat", said["answers"], timing, base, place or "first_fit")
    if apart[1]:
        stand_in = schedulers.resolve(f"fcfs {apart[1]}", files=False, agents=False)
        out.limits, out.machine = stand_in.limits, stand_in.machine
    out.name = match["scheduler"]
    return out


# ── The other way round: you hold the loop ──────────────────────────────────

class Held(Bridge):
    patience, tries = float("inf"), 10 ** 9

    def __init__(self):
        self.states, self.answers, self.let_go = queue.SimpleQueue(), queue.SimpleQueue(), False

    def ask(self, state, patience):
        if not self.let_go:
            self.states.put(state)
            kind, said = self.answers.get()
            if kind == "said":
                return said
            self.let_go = True
        raise AgentError("the match was left")


class Match:
    """A match that you lead yourself:

        with cqlab.Match("network_heavy", seed=1, every="30min", on=["ended"]) as match:
            for state in match:
                match.answer({"rule": "sjf" if state["machine"]["queue"] > 50 else "fcfs"})
        match.result["slowdown"]

    An answer that makes no sense raises ValueError, and can be given again. With record=True, match.recording is
    everything that happened.
    """

    def __init__(self, scenario="baseline", seed: int = 1, rules=None, record: bool = False, name: str = "agent", **timing):
        from .matches import Rules, play
        self.recording, self.result, self._error, self._state, self._talk = {} if record else None, None, None, None, None
        self._bridge, self._given = Held(), False
        who = AgentScheduler("held", None, Timing(**timing), name)
        who.bridge = lambda: self._bridge
        self.timing = who.timing

        def run():
            try:
                self.result = play(who, scenario, seed, rules or Rules(), self.recording)
            except BaseException as exc:
                self._error = exc
            self._bridge.states.put(None)
        self._thread = threading.Thread(target=run, daemon=True)
        self._thread.start()
        self._next()

    def _next(self) -> None:
        self._state, self._given = self._bridge.states.get(), False
        if self._state is None:
            self._thread.join()
            if self._error and not self._bridge.let_go:
                raise self._error

    @property
    def state(self) -> dict | None:
        """What is asked now; None when the match is over."""
        return self._state

    def __iter__(self):
        while self._state is not None:
            asked = self._state
            yield asked
            if self._state is asked:
                raise RuntimeError("answer every state with match.answer(...) before the next")

    def answer(self, said=None) -> dict | None:
        """Go on with it. Returns the next state, None at the end."""
        if self._state is None:
            raise RuntimeError("the match is over")
        number = self._state["call"]
        self._bridge.answers.put(("said", said))
        self._next()
        if self._state is not None and self._state.get("problem") and self._state["call"] == number:
            problem = self._state.pop("problem")
            raise BadAnswer(problem)
        return self._state

    def close(self) -> None:
        if self._thread.is_alive():
            self._bridge.answers.put(("left", None))
            self._thread.join()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
