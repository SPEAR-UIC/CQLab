"""The options that come with the library: a function, a program, an address. CQLab adds some of its own."""

from __future__ import annotations

import http.client
import json
import queue
import shlex
import subprocess
import tempfile
import threading
import time
from urllib.parse import urlsplit

from .core import AgentError, Bridge, NoAnswer, blame, option

LONGEST = 1_000_000                                    # characters in an answer
HERE = ("127.0.0.1", "localhost", "::1")


def read_answer(text: str, state: dict):
    """An answer in JSON, or just the name of a rule."""
    text = text.strip()
    try:
        return json.loads(text)
    except ValueError:
        if text.partition("@")[0].strip() in {"none", *state.get("choices", {}).get("rules", ())}:
            return {"rule": text}
        raise NoAnswer(f"the answer is neither JSON nor the name of a rule: {text[:200]!r}") from None


class FunctionBridge(Bridge):
    """A function decide(state) in this process, or a class with a method decide: then every match gets an object of its own.
    One that takes too long cannot be stopped: its answer is thrown away when it comes."""

    def __init__(self, decide, name: str = ""):
        self.name = name or getattr(decide, "__name__", "my agent")
        mine = decide
        if isinstance(decide, type):
            try:
                mine = decide()
            except Exception as exc:
                raise blame(self.name, exc.with_traceback(exc.__traceback__.tb_next or exc.__traceback__)) from exc
        self._ends = getattr(mine, "end", None) if hasattr(mine, "decide") else None
        self.decide = getattr(mine, "decide", mine)
        if not callable(self.decide):
            raise AgentError(f"the agent {self.name} has no decide(state)")
        self._in, self._out, self._owed = queue.SimpleQueue(), queue.SimpleQueue(), 0
        threading.Thread(target=self._work, daemon=True).start()

    def _work(self) -> None:
        while (state := self._in.get()) is not None:
            try:
                self._out.put((self.decide(state), None))
            except BaseException as exc:
                self._out.put((None, exc))

    def ask(self, state, patience):
        self._in.put(state)
        self._owed += 1
        until = time.monotonic() + patience
        while True:
            try:
                said, exc = self._out.get(timeout=max(0.0, min(until - time.monotonic(), threading.TIMEOUT_MAX)))
            except queue.Empty:
                raise NoAnswer(f"no answer in {patience:g} s") from None
            self._owed -= 1
            if self._owed:                             # an answer to an earlier question, too late
                continue
            if isinstance(exc, (NoAnswer, AgentError)):
                raise exc
            if exc is not None:
                raise blame(self.name, exc.with_traceback(exc.__traceback__.tb_next or exc.__traceback__)) from exc
            return said

    def end(self, message):
        if callable(self._ends):
            try:
                self._ends(message)
            except Exception as exc:
                raise blame(self.name, exc.with_traceback(exc.__traceback__.tb_next or exc.__traceback__)) from exc

    def close(self):
        self._in.put(None)


@option("program", starts="run ", about="A program in any language: a state a line on its input, an answer a line on its output")
class ProgramBridge(Bridge):
    """It is started anew for every match, and its input is closed at the end. What it prints that is no answer is
    passed over, and shown if none comes."""

    def __init__(self, text: str):
        self.command = text[4:].strip() if text.startswith("run ") else text
        self._errors = tempfile.TemporaryFile("w+b")
        try:
            self._proc = subprocess.Popen(shlex.split(self.command), stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self._errors)
        except (OSError, ValueError, IndexError) as exc:
            self._errors.close()
            raise AgentError(f"cannot start the agent '{self.command}': {getattr(exc, 'strerror', None) or exc}") from None
        self._lines, self._owed = queue.SimpleQueue(), 0
        threading.Thread(target=self._listen, daemon=True).start()

    def _listen(self) -> None:
        out = self._proc.stdout
        try:
            while line := out.readline(LONGEST):
                self._lines.put(line.decode("utf-8", "replace"))
        except ValueError:                             # closed meanwhile
            pass
        self._lines.put(None)

    def _gone(self) -> AgentError:
        try:
            code = self._proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            code = None
        self._errors.seek(0)
        said = self._errors.read()[-2000:].decode("utf-8", "replace").strip()
        return AgentError(f"the agent '{self.command}' " + ("closed its output" if code is None else f"ended with code {code}") + " in the middle of the match" + (f":\n{said}" if said else ""))

    def ask(self, state, patience):
        try:
            self._proc.stdin.write((json.dumps(state, separators=(",", ":")) + "\n").encode())
            self._proc.stdin.flush()
        except (OSError, ValueError):
            raise self._gone() from None
        self._owed += 1
        until, chatter = time.monotonic() + patience, ""
        while True:
            try:
                line = self._lines.get(timeout=max(0.0, min(until - time.monotonic(), threading.TIMEOUT_MAX)))
            except queue.Empty:
                raise NoAnswer(f"no answer in {patience:g} s" + (f"; it printed {chatter[:200]!r}" if chatter else ". Does it write its line out at once? In Python: print(..., flush=True)")) from None
            if line is None:
                raise self._gone()
            if not line.strip():
                continue
            try:
                said = read_answer(line, state)
            except NoAnswer:
                chatter = chatter or line.strip()
                continue
            number = said.get("call") if isinstance(said, dict) else None
            if isinstance(number, int) and number != state["call"]:
                continue                               # to an earlier question, and it says so
            self._owed -= 1
            if not self._owed or number is not None:
                self._owed = 0
                return said

    def end(self, message):
        try:
            self._proc.stdin.write((json.dumps(message, separators=(",", ":")) + "\n").encode())
            self._proc.stdin.flush()
        except (OSError, ValueError):
            pass

    def close(self):
        try:
            self._proc.stdin.close()
        except OSError:
            pass
        for how in (lambda: None, self._proc.terminate, self._proc.kill):
            how()
            try:
                self._proc.wait(timeout=2)
                break
            except subprocess.TimeoutExpired:
                continue
        self._proc.stdout.close()
        self._errors.close()


def _elsewhere(text: str) -> str:
    return "" if urlsplit(text).hostname in HERE else f"here an agent has to be on this computer, at http://127.0.0.1:...; the command line takes {text} too"


@option("address", starts=("http://", "https://"), about="A server: a state in every POST, the answer in the reply", page=_elsewhere)
class AddressBridge(Bridge):
    """A connection for each question, so that a simple server that does one thing at a time can still serve several
    matches. 204 means "go on", 410 "I am gone: end the match"."""

    def __init__(self, url: str, about: str = ""):
        at = urlsplit(url)
        try:
            port = at.port
        except ValueError:
            port = -1
        if not at.hostname or at.username or port == -1 or any(c.isspace() for c in url):
            raise ValueError(f"cannot read the address {url}: write such as http://127.0.0.1:9000")
        self.url = url
        self._to = (http.client.HTTPSConnection if at.scheme == "https" else http.client.HTTPConnection, at.hostname, port, (at.path or "/") + (f"?{at.query}" if at.query else ""))
        self.about = about or f"Start the agent that answers at {url} first"

    def post(self, message, patience: float, path: str | None = None, method: str = "POST") -> tuple[int, str]:
        kind, host, port, usual = self._to
        link = kind(host, port, timeout=min(patience, threading.TIMEOUT_MAX))
        try:
            link.request(method, path or usual, None if message is None else json.dumps(message, separators=(",", ":")).encode(), {"Content-Type": "application/json", "Connection": "close"})
            reply = link.getresponse()
            return reply.status, reply.read(50 * LONGEST).decode("utf-8", "replace")
        finally:
            link.close()

    def ask(self, state, patience):
        try:
            code, text = self.post(state, patience)
        except TimeoutError:
            raise NoAnswer(f"no answer in {patience:g} s") from None
        except (ConnectionResetError, BrokenPipeError, http.client.HTTPException) as exc:
            raise NoAnswer(f"the connection broke: {exc or type(exc).__name__}") from None
        except OSError as exc:
            raise AgentError(f"nobody answers at {self.url}: {getattr(exc, 'strerror', None) or exc}. {self.about}") from None
        if code == 204:
            return None
        if code == 410:
            raise AgentError(text.strip()[:500] or f"the agent at {self.url} is gone")
        if code != 200:
            raise NoAnswer(f"it answered with HTTP {code}: {text.strip()[:200]}")
        return read_answer(text, state) if text.strip() else None

    def end(self, message):
        try:
            self.post(message, 5.0)
        except (OSError, http.client.HTTPException):
            pass
