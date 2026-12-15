"""Agents on the web page: the desk where they join, and one match with everything that is said in it."""

from __future__ import annotations

import itertools
import json
import threading
import time
import zlib

from .. import agents, dialogue, scenarios, synthetic
from cqbridge import AgentError, NoAnswer

from ..agents import AgentScheduler, Held
from ..engine import EngineError
from ..matches import needed, record


class Status(Exception):
    """An answer to a request that is neither fine nor the asker's mistake."""

    def __init__(self, code: int, text: str):
        super().__init__(text)
        self.code = code


class Desk:
    """Matches bring their questions here; agents that join take them, in any order, and bring the answers.

    ask() waits until somebody has answered. next() hands out the question that has waited longest, and one that was
    taken but not answered again after `again` seconds: whoever took it may be gone. The end of a match is told once."""

    def __init__(self, again: float = 60.0):
        self.again, self.lock = again, threading.Condition()
        self.questions: dict[str, dict] = {}
        self.ended: list[tuple[float, dict]] = []
        self.closed: set = set()                       # whose matches were stopped: no more questions from them
        self.numbers, self.seen, self.answered = itertools.count(1), 0.0, 0

    def ask(self, state: dict, patience: float, whose: str = "work"):
        if state.get("type") == "end":
            with self.lock:
                self.ended = [e for e in self.ended if time.monotonic() - e[0] < 60][-50:] + [(time.monotonic(), state)]
                self.lock.notify_all()
            return {}
        until = time.monotonic() + patience
        with self.lock:
            ticket = str(next(self.numbers))
            mine = self.questions[ticket] = {"state": {**state, "ticket": ticket}, "given": None, "said": None, "whose": whose}
            self.lock.notify_all()
            try:
                while mine["said"] is None:
                    if whose in self.closed:
                        raise Status(410, "the match was stopped")
                    if (left := until - time.monotonic()) <= 0:
                        raise Status(504, f"no agent answered in {patience:g} s" + ("" if self.seen else ": none has joined"))
                    self.lock.wait(min(left, 5.0))
                return mine["said"]
            finally:
                self.questions.pop(ticket, None)

    def next(self, wait: float, there=lambda: True, who: str = "") -> dict:
        """The question that has waited longest without an answer, after at most `wait` seconds. Whoever took one and asks
        again gets the same; others, under another name, get it only after `again` seconds. there() says whether
        whoever asks still listens: a question is not handed to somebody who has gone."""
        until = time.monotonic() + max(0.0, min(wait, 55.0))
        with self.lock:
            while True:
                now = time.monotonic()
                if not there():
                    return {"type": "idle"}
                self.seen = now
                if self.ended:
                    return self.ended.pop(0)[1]
                for q in self.questions.values():      # the oldest first
                    if q["said"] is None and (q["given"] is None or q["given"][1] == who or now - q["given"][0] > self.again):
                        q["given"] = now, who
                        return q["state"]
                if now >= until:
                    return {"type": "idle", "say": "No match asks anything now. One has to be started first, on CQLab's page Agent with an agent that \"connects here\", or by you (see start at /api/agent). Then call again."}
                self.lock.wait(min(until - now, 1.0))

    def answer(self, said: dict) -> dict:
        ticket = str(said.get("ticket", ""))
        with self.lock:
            self.seen = time.monotonic()
            q = self.questions.get(ticket)
            if q is None or q["said"] is not None:
                raise ValueError(f"no question waits under ticket '{ticket[:20]}': it was answered, its match is over, or its time was up. The ticket stands in every state")
            q["said"] = {k: v for k, v in said.items() if k != "ticket"}
            self.answered += 1
            self.lock.notify_all()
        return {"ok": True}

    def stop(self, whose: str) -> None:
        with self.lock:
            self.closed.add(whose)
            self.lock.notify_all()

    def open(self, whose: str) -> None:
        with self.lock:
            self.closed.discard(whose)

    def awaited(self, whose: str) -> bool:
        """Whether its matches wait for an agent that has not been seen for a while."""
        return not self.here() and any(q["whose"] == whose for q in list(self.questions.values()))

    def here(self) -> bool:
        """Whether an agent asked lately."""
        return time.monotonic() - self.seen < 60 if self.seen else False


class AtDesk(agents.Bridge):
    """The desk, for a match in the server's own process."""

    patience = agents.JoinedBridge.patience

    def __init__(self, desk: Desk, whose: str, beside=dict):
        """beside() gives what the rules came to that played the same jobs, for the end."""
        self.desk, self.whose, self.beside = desk, whose, beside

    def ask(self, state, patience):
        try:
            return self.desk.ask(state, patience, self.whose)
        except Status as exc:
            raise (AgentError if exc.code == 410 else NoAnswer)(str(exc)) from None

    def end(self, message):
        self.desk.ask({**message, "beside": self.beside()}, 0, self.whose)


def moment(r: dict, named=lambda job: job) -> dict:
    """The machine right now, as the last moment of a recording: only what is on its nodes, and of those jobs nothing
    that only the future can tell."""
    runs = [{k: run[k] for k in ("job", "start", "end", "nodes", "intensity", "uplinks")} for run in r["runs"] if run["end"] is None]
    here = {run["job"] for run in runs}
    last = {"power": {k: v[-1:] for k, v in r["power"].items()}, "conditions": {k: v[-1:] for k, v in r["conditions"].items()}}
    return {"machine": r["machine"], "jobs": [named(j) for j in r["jobs"] if j["id"] in here], "runs": runs, **last,
            "windows": [{**w, "end": None} for w in r["windows"] if w["start"] <= r["now"] < w["end"]],
            "requeues": [], "now": r["now"], "clock": r.get("clock"), "took_over": r["took_over"], "warm_runs": 0}


class Talk:
    """One match with an agent, to look at while it goes on: every question with its answer, and the machine now."""

    def __init__(self, number: int, who: AgentScheduler, where: str, seed: int, rules, beside: list, keep, desk: Desk, by_hand: bool):
        self.number, self.who, self.where, self.seed, self.rules, self.beside, self.keep, self.desk = number, who, where, seed, rules, beside, keep, desk
        self.lock, self.stopping, self.status, self.error = threading.Lock(), False, "running", ""
        self.calls: list[dict] = []
        self.states: list[bytes] = []
        self.scene, self.scenes, self.pieces = None, 0, (0.0, 0.0)
        self.rows: list = [None] * (1 + len(beside))
        self.recordings: list = [None] * (1 + len(beside))
        self.question = None                           # of a person who is the agent
        self.hand = Held() if by_hand else None
        self.began = time.time()
        who.on_question, who.on_call = self.asking, self.heard
        self.kinds = scenarios.applications(where, seed, needed(where, rules))
        if self.hand:
            who.bridge = lambda: self.hand
        elif who.kind == "joined":
            who.bridge = lambda: AtDesk(desk, f"talk {number}", self.others)
        for k in range(len(beside)):
            threading.Thread(target=self._beside, args=(k,), daemon=True).start()
        threading.Thread(target=self._run, daemon=True).start()
        if self.hand:
            threading.Thread(target=self._listen, daemon=True).start()

    def heard(self, call: dict, state: dict) -> None:
        with self.lock:
            self.states.append(zlib.compress(json.dumps(state, separators=(",", ":")).encode(), 1))
            self.calls.append({**call, "queue": state["machine"]["queue"], "free": state["machine"]["free"], "total": state["machine"]["total"]})

    def _listen(self) -> None:
        while (state := self.hand.states.get()) is not None:
            self.question = state

    def asking(self, env) -> None:
        """The machine as it is at a question: always for a person, and now and then for a program."""
        last, cost = self.pieces
        if self.hand or time.perf_counter() - last > max(0.5, 5 * cost):
            began = time.perf_counter()
            self.scene, self.scenes = moment(env.recording(), lambda job: {**job, "app": self.kinds[job["id"]]} if job["id"] in self.kinds else job), self.scenes + 1
            self.pieces = time.perf_counter(), time.perf_counter() - began

    def _run(self) -> None:
        try:
            made = record(self.who, self.where, self.seed, self.rules, on_piece=lambda piece, started: not self.stopping)
            self.recordings[0] = self.keep(made)
            if made["match"].get("partial"):
                self.status = "stopped"
            else:
                self.rows[0] = {k: v for k, v in made["match"].items() if k != "agent"} | {"asked": made["match"].get("agent", {}).get("asked", 0), "faults": made["match"].get("agent", {}).get("faults", 0), "ms": made["match"].get("agent", {}).get("ms", 0)}
                self.status = "done"
        except (AgentError, ValueError, EngineError) as exc:
            self.status, self.error = ("stopped", "") if self.stopping else ("failed", str(exc))
        except Exception as exc:                       # a bug: say so, do not hang
            self.status, self.error = "failed", f"{type(exc).__name__}: {exc}"
        self.question = None
        if self.hand:
            self.hand.states.put(None)
        self.took = time.time() - self.began

    def _beside(self, k: int) -> None:
        try:
            made = record(self.beside[k], self.where, self.seed, self.rules)
            self.recordings[k + 1] = self.keep(made)
            self.rows[k + 1] = made["match"]
        except Exception as exc:
            self.rows[k + 1] = {"scheduler": self.beside[k].name, "error": str(exc)}

    def others(self, wait: float = 20.0) -> dict:
        until = time.monotonic() + wait
        while not all(self.rows[1:]) and time.monotonic() < until and not self.stopping:
            time.sleep(0.05)
        return {r["scheduler"]: {k: round(r[k], 3) for k in agents.RESULT} for r in self.rows[1:] if r and "slowdown" in r}

    def stop(self) -> None:
        self.stopping = True
        self.desk.stop(f"talk {self.number}")
        if self.hand:
            self.hand.answers.put(("left", None))

    def say(self, number: int, said: dict) -> None:
        q = self.question
        if not self.hand or q is None or q["call"] != number:
            raise ValueError("this question is answered already")
        self.question = None
        self.hand.answers.put(("said", said))

    def view(self, since: int, scene: int) -> dict:
        with self.lock:
            calls = self.calls[max(0, since):][:2000]
        return {"talk": self.number, "status": self.status, "error": self.error, "agent": self.who.name, "scenario": self.where, "seed": self.seed, "calls": calls, "asked": len(self.calls),
                "question": self.question, "scene": self.scene if self.scenes > scene else None, "scenes": self.scenes, "rows": self.rows, "recordings": self.recordings,
                "joins": self.who.kind == "joined" and not self.hand, "here": self.desk.here(), "elapsed": time.time() - self.began if self.status == "running" else getattr(self, "took", 0)}

    def state(self, number: int) -> bytes:
        if not 1 <= number <= len(self.states):
            raise ValueError("there is no such question")
        return zlib.decompress(self.states[number - 1])


def guide(address: str) -> dict:
    """What an agent that joins has to know, for whoever asks at the door, a language model among them."""
    said = dialogue.guide()
    return {"what": said.pop("what"),
            "start": f"Matches are started on CQLab's page Agent, by somebody who chose an agent that \"connects here\". If nobody did, start one: POST {address}/api/agent/start with {{\"scenario\": \"mini/network_heavy\", \"timing\": {{\"every\": \"4h\", \"when\": [\"queue > 50\"], \"gap\": \"1h\"}}, \"jobs\": 300, \"beside\": [\"fcfs\", \"sjf\"]}}. It asks every 4 hours of simulated time, and when more than 50 jobs wait (see timing); the rules beside you play the same jobs, for the page.",
            "how": [f"GET {address}/api/agent/next?wait=30 gives the next question, or {{\"type\": \"idle\"}} if there is none: then call again. It is the same one until you have answered. Several of you take different ones if each adds a name: &as=anna.",
                    f"POST {address}/api/agent/answer with your selection and the question's ticket, as JSON, such as {{\"ticket\": \"7\", \"rule\": \"sjf\", \"reason\": \"many short jobs wait\"}}.",
                    "{\"type\": \"end\"} tells the result of a match, with the rules beside you, and needs no answer."], **said,
            "scenarios": {"on mini, a small machine": {k: s["shows"] for k, s in synthetic.SCENARIOS.items()}, "elsewhere": "the same names on medium, large and giant, such as giant/baseline", "several at once": "mini/network_heavy+slow_nodes"},
            "with tools": f"An app that speaks MCP connects to {address}/mcp, or starts `lab mcp`."}
