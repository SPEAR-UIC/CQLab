"""The agent's side of a bridge, for an agent in a Python of its own that has no CQLab:

    import cqbridge

    def decide(state):
        return {"rule": "sjf" if state["machine"]["queue"] > 50 else "fcfs"}

    cqbridge.join(decide)                  # play for the web page of a CQLab on this computer
    cqbridge.serve(decide, port=9000)      # or be an address: "http://127.0.0.1:9000 <every=30min>"
    cqbridge.lines(decide)                 # or a program: "run python3 my_agent.py <every=30min>"

Instead of a function each takes a class with decide(self, state) and, if it likes, end(self, message): then every
match has an object of its own, which may remember things. Matches may be played side by side.
"""

from __future__ import annotations

import http.client
import json
import secrets
import socket
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import quote

from .core import AgentError, Bridge, NoAnswer, find, load
from .options import AddressBridge, FunctionBridge


def maker(agent):
    """What makes a bridge to an agent: a function, a class, a .py file with decide, or a text that an option knows."""
    if isinstance(agent, str):
        known = find(agent)
        if known:
            return lambda: known.make(agent)
        if not agent.endswith(".py"):
            raise ValueError(f"no option knows the agent '{agent}'")
        decide = load(agent)
        return lambda: FunctionBridge(decide, agent)
    if not callable(agent):
        raise ValueError(f"not an agent: {agent!r}")
    return lambda: FunctionBridge(agent)


class _Matches:
    """A bridge for every match that is on."""

    def __init__(self, agent):
        self.make, self.on, self.lock = maker(agent), {}, threading.Lock()

    def _of(self, message: dict) -> tuple[str, Bridge]:
        key = json.dumps(message.get("match"), sort_keys=True)
        with self.lock:
            if key not in self.on:
                self.on[key] = self.make()
            return key, self.on[key]

    def take(self, message: dict, patience: float | None = None):
        """The answer to a state, None for the end of a match."""
        key, bridge = self._of(message)
        if message.get("type") != "end":
            return bridge.ask(message, patience or bridge.patience)
        with self.lock:
            self.on.pop(key, None)
        bridge.end(message)
        bridge.close()
        return None

    def close(self) -> None:
        for b in self.on.values():
            b.close()
        self.on = {}


def _as_object(said) -> dict:
    return said if isinstance(said, dict) else {} if said is None or said == "" else {"jobs": list(said)} if isinstance(said, (list, tuple)) else {"rule": said}


PORTS = range(8200, 8220)                              # where CQLab looks for a place


class Page:
    """CQLab's web page, for whoever plays there. Without an address, the one that runs on this computer, looked for
    again whenever it does not answer."""

    def __init__(self, at: str | None = None):
        self.given, self._link = at, AddressBridge(at) if at else None

    def _find(self) -> AddressBridge:
        for port in PORTS:
            with socket.socket() as probe:
                probe.settimeout(0.3)
                if probe.connect_ex(("127.0.0.1", port)):
                    continue
            link = AddressBridge(f"http://127.0.0.1:{port}")
            try:
                code, text = link.post(None, 3.0, "/api/agent", "GET")
                if code == 200 and str(json.loads(text).get("what", "")).startswith("CQLab"):
                    return link
            except (OSError, http.client.HTTPException, ValueError, AttributeError):
                continue
        raise AgentError("CQLab's web page is not running here, or is older than 0.20. Start it in CQLab's folder with: ./lab web")

    @property
    def address(self) -> str:
        if self._link is None:
            self._link = self._find()
        return self._link.url

    def ask(self, path: str, message=None, limit: float = 60.0, late: bool = False) -> dict:
        """Its answer. With `late`, one that comes too late is no error."""
        at = self.address
        try:
            code, text = self._link.post(message, limit, path, "GET" if message is None else "POST")
            said = json.loads(text)
        except (OSError, http.client.HTTPException, ValueError) as exc:
            if not self.given:
                self._link = None
            raise AgentError(f"CQLab at {at} does not answer ({getattr(exc, 'strerror', None) or exc or type(exc).__name__})") from None
        if code != 200 and not (late and code == 400):
            raise AgentError(str(said.get("error", code)))
        return said

    def next(self, wait: float, name: str = "") -> dict:
        """The question that waits, the end of a match, or {"type": "idle"}."""
        return self.ask(f"/api/agent/next?wait={wait:g}&as={quote(str(name)[:60])}", limit=wait + 10)


def join(agent, at: str | None = None, heard=None, wait: float = 25.0, patience: float | None = None) -> None:
    """Play for the web page of the CQLab at that address, or the one on this computer, until it ends: take every question it has for an agent that
    joins, and answer. heard(state, answer, problem) is told of each."""
    page, matches, me = Page(at), _Matches(agent), secrets.token_hex(4)
    page = Page(page.address)                          # and stay with it
    try:
        while True:
            state = page.next(wait, me)
            if state["type"] == "idle":
                continue
            said, problem = None, ""
            try:
                said = matches.take(state, patience)
            except NoAnswer as exc:
                problem = str(exc)
            if state["type"] != "end":
                page.ask("/api/agent/answer", {**_as_object(said), **({"no_answer": problem} if problem else {}), "ticket": state["ticket"]}, late=True)      # somebody else may have been faster, or the match was stopped
            if heard:
                heard(state, said, problem)
    finally:
        matches.close()


def serve(agent, port: int = 9000, heard=None, patience: float | None = None, ready=None) -> None:
    """Be an address, on this computer only: http://127.0.0.1:<port>."""
    matches = _Matches(agent)

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            code, out, problem, said = 200, b"", "", None
            try:
                state = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)))
                said = matches.take(state, patience)
                out = json.dumps(_as_object(said)).encode()
            except NoAnswer as exc:
                code, problem = 503, str(exc)
            except AgentError as exc:
                code, problem = 410, str(exc)
            except (ValueError, TypeError, AttributeError) as exc:
                code, problem, state = 400, f"not a state: {exc}", None
            out = out if code == 200 else problem.encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json" if code == 200 else "text/plain; charset=utf-8")
            self.send_header("Content-Length", str(len(out)))
            self.end_headers()
            self.wfile.write(out)
            if heard and state:
                heard(state, said, problem)

        def log_message(self, *_):
            pass
    server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    server.daemon_threads = True
    if ready:
        ready(server)
    try:
        server.serve_forever()
    finally:
        server.server_close()
        matches.close()


def lines(agent, take=None, give=None) -> None:
    """Be a program: a state a line comes in, an answer a line goes out. What the agent prints goes to the errors, where
    it disturbs nobody."""
    take, give = take or sys.stdin, give or sys.stdout
    before, sys.stdout = sys.stdout, sys.stderr
    matches = _Matches(agent)
    try:
        for line in take:
            if not line.strip():
                continue
            state = json.loads(line)
            try:
                said = _as_object(matches.take(state))
            except NoAnswer as exc:
                said = {"no_answer": str(exc)}
            if state.get("type") == "end":
                break
            give.write(json.dumps({**said, "call": state.get("call")}) + "\n")
            give.flush()
    finally:
        sys.stdout = before
        matches.close()
