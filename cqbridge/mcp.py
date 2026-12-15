"""MCP, the Model Context Protocol: an app that can use tools, such as Claude, plays for CQLab's web page.

    the app  ── tools ──▶  this server  ── questions and answers ──▶  CQLab's page

The app sees four tools: start_match, next_question, select and how_to_play. Their names and what they say is all that
it needs; nothing is kept here between two calls, so a question carries its ticket and select brings it back.

Two ways in: by this program's input and output (stdio: serve_stdio, `lab mcp`), and by a web address that CQLab's page
serves itself (http: http(), at http://127.0.0.1:8200/mcp). Both speak the versions of the protocol in VERSIONS: since
2026-07-28 every request stands for itself, before that a client first says initialize.
"""

from __future__ import annotations

import base64
import binascii
import json
import sys
import threading
from concurrent.futures import ThreadPoolExecutor

from .core import VERSION, AgentError
from .sides import Page

NOW, LEGACY = "2026-07-28", ("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05")
VERSIONS = (NOW, *LEGACY)
META = "io.modelcontextprotocol/"
WHO = {"name": "cqlab", "title": "CQLab", "version": VERSION}
PARSE, INVALID, UNKNOWN, PARAMS, HEADERS, UNSUPPORTED = -32700, -32600, -32601, -32602, -32020, -32022

INSTRUCTIONS = """CQLab simulates a supercomputer, and you are its scheduler. A match asks you at certain moments: at fixed times, when something happens, or both. What you select holds until the next question.

1. start_match begins one and returns its first question. If a person has started one on CQLab's page (Agent, "one that connects here"), call next_question instead.
2. Read the state, then call select with the question's ticket and a rule, jobs, or neither to go on as before. Its answer is the next question.
3. At the end you get the result, beside rules that played the same jobs. People can look on at CQLab's page, Agent.

Aim for short waits for everybody. The measure is mostly bounded slowdown: how much longer a job took, with its wait, than it ran. Lower is better. Choosing a rule works well even if you are asked rarely. If you name jobs, leave a rule in force behind them. Decide every question yourself from its state, and give a short reason: people look on.

how_to_play explains every field, rule and condition."""

NAME = {"type": "string", "description": "Only if several of you play at once: a name of your own, the same in every call"}
TOOLS = [
    {"name": "start_match", "title": "Start a match",
     "description": "Begin a match on a simulated supercomputer in which you are the scheduler, and get its first question. Sensible without any argument. If a match waits for you already, you get that one's question instead.",
     "inputSchema": {"type": "object", "additionalProperties": False, "properties": {
         "scenario": {"type": "string", "description": "What happens on which machine, such as mini/network_heavy (default), mini/baseline, mini/burst, mini/failures, mini/power_cap. how_to_play lists them"},
         "every": {"type": "string", "description": "Ask at fixed times of the simulated clock, such as 30min, 4h (default) or 1d"},
         "on": {"type": "array", "items": {"type": "string", "enum": ["sent", "ended", "cut", "nodes"]}, "description": "Ask also when this happens: a job was sent, ended, or was cut short; nodes failed or came back"},
         "when": {"type": "array", "items": {"type": "string"}, "description": "Ask also when a condition on the machine turns true, such as \"queue > 50\" (default)"},
         "gap": {"type": "string", "description": "But never sooner than this after the last question (default 1h)"},
         "jobs": {"type": "integer", "minimum": 20, "description": "How many jobs count (default 300, some days of simulated time)"},
         "draw": {"type": "integer", "minimum": 1, "description": "Which draw of the jobs; the same number gives the same jobs (default 1)"},
         "beside": {"type": "array", "items": {"type": "string"}, "maxItems": 3, "description": "Rules that play the same jobs, to compare with (default fcfs, sjf, least_area)"},
         "show": {"type": "integer", "minimum": 0, "description": "How many waiting and how many running jobs a question lists (default 15)"},
         "name": NAME}},
     "annotations": {"readOnlyHint": False, "destructiveHint": False, "idempotentHint": False, "openWorldHint": False}},
    {"name": "next_question", "title": "Get the question that waits",
     "description": "The question that waits for you now, with the state of the machine and its ticket. The same one again until you have answered it. Waits up to 25 seconds for one.",
     "inputSchema": {"type": "object", "additionalProperties": False, "properties": {"name": NAME}},
     "annotations": {"readOnlyHint": True, "openWorldHint": False}},
    {"name": "select", "title": "Answer a question",
     "description": "Answer the question with this ticket: a rule, jobs that go first, both, or neither to go on as before. It holds until the next question, which comes back as the answer; or the result, if the match is over.",
     "inputSchema": {"type": "object", "additionalProperties": False, "required": ["ticket"], "properties": {
         "ticket": {"type": "string", "description": "As it stands in the question"},
         "rule": {"type": "string", "description": "The order of the waiting jobs from now on: a name such as fcfs, sjf, least_area, fair_share or aging, or a formula where the lowest value goes first, such as \"walltime * procs\". \"none\" lets nobody start but the jobs you name"},
         "jobs": {"type": "array", "items": {"type": "integer"}, "description": "Numbers of waiting jobs that go first, in this order"},
         "reason": {"type": "string", "description": "Why, in a few words, for whoever looks on"},
         "name": NAME}},
     "annotations": {"readOnlyHint": False, "destructiveHint": False, "idempotentHint": False, "openWorldHint": False}},
    {"name": "how_to_play", "title": "How to play",
     "description": "Every field of a question, every rule, what conditions can look at, and the scenarios there are.",
     "inputSchema": {"type": "object", "additionalProperties": False},
     "annotations": {"readOnlyHint": True, "openWorldHint": False}},
]
KINDS = {"string": str, "integer": int, "array": list}


class Refused(Exception):
    """A protocol error: (code, message, status on the web, data)."""

    def __init__(self, code: int, text: str, status: int = 400, data=None):
        super().__init__(text)
        self.code, self.status, self.data = code, status, data


class Mcp:
    def __init__(self, page: Page, wait: float = 25.0):
        self.page, self.wait = page, wait

    # ── The tools ────────────────────────────────────────────────────────────

    def start_match(self, scenario="mini/network_heavy", every=None, on=None, when=None, gap="1h", jobs=300, draw=1, beside=None, show=15, name="") -> str:
        waiting = self.page.next(0, name)
        if waiting["type"] != "idle":
            return "A match waits for you already: this is its question.\n" + self._say(waiting)
        usual = every is None and on is None and when is None
        timing = {"every": "4h" if usual else every, "on": on or [], "when": ["queue > 50"] if usual else when or [], "gap": gap, "show": show}
        self.page.ask("/api/agent/start", {"agent": "joined", "scenario": scenario, "seed": draw, "jobs": jobs, "beside": ["fcfs", "sjf", "least_area"] if beside is None else beside, "timing": {k: v for k, v in timing.items() if v not in (None, [], "")}})
        return self.next_question(name)

    def next_question(self, name="") -> str:
        return self._say(self.page.next(self.wait, name))

    def select(self, ticket, rule=None, jobs=None, reason="", name="") -> str:
        said = {"ticket": ticket, "rule": rule, "jobs": jobs, "reason": reason}
        self.page.ask("/api/agent/answer", {k: v for k, v in said.items() if v not in (None, "")})
        return self.next_question(name)

    def how_to_play(self) -> str:
        said = self.page.ask("/api/agent")
        return _compact({k: v for k, v in said.items() if k not in ("how", "start", "with tools")})

    def _say(self, q: dict) -> str:
        if q["type"] == "idle":
            return "No question waits now. Call next_question again if a match is on, or start_match to begin one."
        if q["type"] == "end":
            said = f"The match is over after {q['calls']} questions."
            if "result" in q:
                rows = [("you", q["result"]), *q.get("beside", {}).items()]
                said += " Bounded slowdown and average wait, lower is better: " + "; ".join(f"{who} {r['slowdown']:.1f} and {r['wait_h']:.2f} h" for who, r in sorted(rows, key=lambda x: x[1]["slowdown"])) + ". One match says little about who is better."
            return said
        m = q["machine"]
        return (f"Your last answer could not be used: {q['problem']}. The same question again.\n" if q.get("problem") else "") \
            + f"Question {q['call']}, {q['clock']}, ticket {q['ticket']}: {m['queue']} jobs wait, {m['free']} of {m['total']} nodes are free, {q['in_force']['rule']} is in force. Answer with select.\n" + _compact({k: v for k, v in q.items() if k not in ("type", "choices")})

    # ── The protocol ─────────────────────────────────────────────────────────

    def _call(self, params: dict) -> dict:
        name, given = params.get("name"), params.get("arguments")
        tool = next((t for t in TOOLS if t["name"] == name), None)
        if tool is None:
            raise Refused(PARAMS, f"Unknown tool: {str(name)[:80]}", 200)
        given = {} if given is None else given
        if not isinstance(given, dict):
            raise Refused(PARAMS, "arguments must be an object", 200)
        takes, wrong = tool["inputSchema"].get("properties", {}), ""
        given = {k: v for k, v in given.items() if v is not None}
        for k, v in given.items():
            if k not in takes:
                wrong = f"{name} takes no '{k[:40]}'; it takes: {', '.join(takes) or 'nothing'}"
            elif not isinstance(v, KINDS[takes[k]["type"]]) or isinstance(v, bool):
                if k == "ticket" and isinstance(v, int) and not isinstance(v, bool):
                    given = {**given, k: str(v)}                     # a number means the same here
                else:
                    wrong = f"{k} must be {'an' if takes[k]['type'][0] in 'ai' else 'a'} {takes[k]['type']}"
        missing = [k for k in tool["inputSchema"].get("required", []) if k not in given]
        wrong = wrong or (f"{name} needs {', '.join(missing)}" if missing else "")
        try:
            if wrong:
                raise AgentError(wrong)
            text, failed = getattr(self, name)(**given), False
        except AgentError as exc:                                    # for the model to read, and to do better
            text, failed = str(exc), True
        return {"content": [{"type": "text", "text": text}], "isError": failed}

    def _modern(self, method: str, params: dict) -> dict:
        meta = params["_meta"]
        asked = meta[META + "protocolVersion"]
        if asked != NOW:
            raise Refused(UNSUPPORTED, "Unsupported protocol version", 400, {"supported": list(VERSIONS), "requested": asked})
        if not isinstance(meta.get(META + "clientCapabilities"), dict):
            raise Refused(PARAMS, f"_meta needs {META}clientCapabilities")
        fresh = {"ttlMs": 3_600_000, "cacheScope": "public"}
        if method == "server/discover":
            out = {"supportedVersions": list(VERSIONS), "capabilities": {"tools": {}}, "instructions": INSTRUCTIONS, **fresh}
        elif method == "tools/list":
            out = {"tools": TOOLS, **fresh}
        elif method == "tools/call":
            out = self._call(params)
        else:
            raise Refused(UNKNOWN, f"Method not found: {method[:80]}", 404)
        return {"resultType": "complete", **out, "_meta": {META + "serverInfo": WHO}}

    def _legacy(self, method: str, params: dict) -> dict:
        if method == "initialize":
            asked = params.get("protocolVersion")
            return {"protocolVersion": asked if asked in LEGACY else LEGACY[0], "capabilities": {"tools": {}}, "serverInfo": WHO, "instructions": INSTRUCTIONS}
        if method == "ping":
            return {}
        if method == "tools/list":
            return {"tools": TOOLS}
        if method == "tools/call":
            return self._call(params)
        if method == "server/discover":
            raise Refused(PARAMS, f"_meta needs {META}protocolVersion", 400, {"supported": list(VERSIONS)})
        raise Refused(UNKNOWN, f"Method not found: {method[:80]}", 200)

    def handle(self, message, headers=None) -> tuple[dict | None, int]:
        """(the reply, or None if there is none to give; the status it has on the web). `headers` of a web request
        have to say the same as the message."""
        number = message.get("id") if isinstance(message, dict) else None
        try:
            if not isinstance(message, dict) or message.get("jsonrpc") != "2.0":
                raise Refused(INVALID, "not a JSON-RPC 2.0 message")
            if "method" not in message and ("result" in message or "error" in message) or isinstance(message.get("method"), str) and "id" not in message:
                return None, 202                                     # an answer or a notice: nothing to say to it
            method, params = message.get("method"), message.get("params")
            params = {} if params is None else params
            if not isinstance(method, str) or not isinstance(params, dict) or isinstance(number, bool) or not isinstance(number, (str, int)):
                raise Refused(INVALID, "a request has a method, an id, and an object as params")
            meta = params.get("_meta")
            modern = isinstance(meta, dict) and META + "protocolVersion" in meta
            if headers is not None:
                _agree(headers, method, params, meta[META + "protocolVersion"] if modern else None)
            return {"jsonrpc": "2.0", "id": number, "result": (self._modern if modern else self._legacy)(method, params)}, 200
        except Refused as exc:
            code, text, data, status = exc.code, str(exc), exc.data, exc.status
        except Exception as exc:                                     # a bug: say so, and stay
            code, text, data, status = -32603, f"{type(exc).__name__}: {exc}", None, 500
        return {"jsonrpc": "2.0", "id": number if isinstance(number, (str, int)) and not isinstance(number, bool) else None, "error": {"code": code, "message": text, **({"data": data} if data else {})}}, status

    def http(self, body: bytes, headers) -> tuple[int, bytes]:
        """One web request: (status, body). `headers` has get(name), whatever the case."""
        try:
            message = json.loads(body)
        except (ValueError, RecursionError):
            return 400, _bytes({"jsonrpc": "2.0", "id": None, "error": {"code": PARSE, "message": "Parse error"}})
        if isinstance(message, list):                                # several at once, as 2025-03-26 allowed
            said = [r for r, _ in (self.handle(m, headers) for m in message[:50]) if r is not None]
            return (200, _bytes(said)) if said else (202, b"")
        reply, status = self.handle(message, headers)
        return status, b"" if reply is None else _bytes(reply)


def _agree(headers, method: str, params: dict, version: str | None) -> None:
    said = headers.get("MCP-Protocol-Version")
    if version is None:
        if said is not None and said not in VERSIONS:
            raise Refused(UNSUPPORTED, "Unsupported protocol version", 400, {"supported": list(VERSIONS), "requested": said})
        return
    wanted = {"MCP-Protocol-Version": version, "Mcp-Method": method, **({"Mcp-Name": params.get("name")} if method == "tools/call" else {})}
    for header, value in wanted.items():
        if _plain(headers.get(header)) != value:
            raise Refused(HEADERS, f"Header mismatch: {header} must be {value!r}, as in the message")


def _plain(value: str | None) -> str | None:
    if value and value.startswith("=?base64?") and value.endswith("?="):
        try:
            return base64.b64decode(value[9:-2], validate=True).decode()
        except (binascii.Error, ValueError):
            return None
    return value


def _compact(x) -> str:
    return json.dumps(x, separators=(",", ":"), ensure_ascii=False)


def _bytes(x) -> bytes:
    return json.dumps(x, separators=(",", ":")).encode()


def serve_stdio(page: Page | None = None, take=None, give=None) -> None:
    """The server on this program's input and output, a message a line, until the input ends. Requests are answered side
    by side: while one waits for a question, the app may ask something else."""
    take, give = take or sys.stdin, give or sys.stdout
    mcp, lock, before = Mcp(page or Page()), threading.Lock(), sys.stdout
    sys.stdout = sys.stderr                                          # nothing but messages may get out

    def one(line: str) -> None:
        try:
            message = json.loads(line)
        except (ValueError, RecursionError):
            reply = {"jsonrpc": "2.0", "id": None, "error": {"code": PARSE, "message": "Parse error"}}
        else:
            reply = [r for r, _ in map(mcp.handle, message) if r is not None] or None if isinstance(message, list) else mcp.handle(message)[0]
        if reply is not None:
            with lock:
                try:
                    give.write(json.dumps(reply, separators=(",", ":")) + "\n")
                    give.flush()
                except (OSError, ValueError):                        # the app is gone
                    pass
    try:
        with ThreadPoolExecutor(8) as pool:
            for line in take:
                if line.strip():
                    pool.submit(one, line)
    finally:
        sys.stdout = before
