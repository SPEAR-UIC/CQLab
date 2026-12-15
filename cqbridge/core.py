"""What a bridge is, and the list of options to build one.

An option is one way to reach an agent: start a program, post to an address, ask a function ... CQLab finds
the option by how a text begins. To add one of your own, write a Bridge and put it on the list:

    import cqbridge

    @cqbridge.option("mqtt", starts="mqtt://", about="A broker that passes the questions on")
    class Mqtt(cqbridge.Bridge):
        def __init__(self, target):                        # the text: "mqtt://host/topic"
            ...
        def ask(self, state, patience):                    # a dictionary in, whatever the agent answers out
            ...

From then on "mqtt://host/topic <every=30min>" is a scheduler like any other. CQLab loads such files by itself
from its folder bridges/.
"""

from __future__ import annotations

import runpy
import io
import sys
import traceback
from dataclasses import dataclass
from pathlib import Path
from typing import Callable


VERSION = "0.22.3"                                      # in step with CQLab


class AgentError(RuntimeError):
    """The agent cannot go on, in words for whoever wrote it. The match ends."""


class NoAnswer(Exception):
    """None this time, or none that can be read. The next one may be fine: what was in force goes on, and it is
    counted. An agent may raise it too, when a service it needs is not there."""


class Bridge:
    """One agent in one match. CQLab makes a new one for every match, and may have several at once.

    ask(state, patience)   hand over the state, wait at most `patience` seconds, return what was answered: a
                           selection, the name of a rule, or None for "go on". Raises NoAnswer or AgentError
    end(message)           the match is over; the message tells how it went
    close()                whatever happened: let go of everything
    """

    patience = 120.0                                   # seconds, unless the match says otherwise
    tries = 2                                          # an answer that makes no sense may be mended: then the state comes again, with a "problem"

    def ask(self, state: dict, patience: float):
        raise NotImplementedError

    def end(self, message: dict) -> None:
        pass

    def close(self) -> None:
        pass


@dataclass(frozen=True)
class Option:
    name: str
    starts: tuple                                      # how a text begins that means this one
    make: Callable[[str], Bridge]
    about: str
    page: Callable[[str], str] | None = None           # why CQLab's web page may not use this text, or "" if it may; None: never

    def fits(self, text: str) -> bool:
        return any(text == s or text.startswith(s) and not s[-1].isalnum() for s in self.starts)


OPTIONS: dict[str, Option] = {}


def option(name: str, starts, about: str = "", page: Callable[[str], str] | bool | None = None):
    """Put a Bridge on the list: @option("mqtt", starts="mqtt://"). `starts` is how its text begins, or the whole of it
    if it is a word. `page=True` lets the web page use it too: only if it can do no harm there."""
    starts = (starts,) if isinstance(starts, str) else tuple(starts)
    if name in ("function", "file", "repeat", "held"):
        raise ValueError(f"the name '{name}' is taken")
    if not name.isidentifier() or not starts or not all(s and isinstance(s, str) for s in starts):
        raise ValueError("an option has a name, and says how its text begins")

    def put(make):
        for other in OPTIONS.values():
            if other.name != name and set(other.starts) & set(starts):
                raise ValueError(f"'{(set(other.starts) & set(starts)).pop()}' means the option {other.name} already")
        OPTIONS[name] = Option(name, starts, make, about or (make.__doc__ or "").strip().split("\n")[0], (lambda text: "") if page is True else page or None)
        return make
    return put


def find(text: str) -> Option | None:
    """The option that a text means; the one that says most about it, if several do."""
    fitting = [(max(len(s) for s in o.starts if text.startswith(s)), o) for o in OPTIONS.values() if o.fits(text)]
    return max(fitting, key=lambda x: x[0])[1] if fitting else None


def blame(name: str, exc: BaseException, file: str | None = None) -> AgentError:
    """What went wrong in somebody's agent, and where in it."""
    frames = [f for f in traceback.extract_tb(exc.__traceback__) if file is None or f.filename == file]
    line = exc.lineno if isinstance(exc, SyntaxError) else frames[-1].lineno if frames else None
    code = f": {frames[-1].line.strip()}" if frames and frames[-1].line else ""
    return AgentError(f"the agent {name} failed" + (f", line {line}" if line else "") + f"{code}\n  {type(exc).__name__}: {exc.msg if isinstance(exc, SyntaxError) else exc}")


def load(path: str, what: str = "decide"):
    """A function or class of that name out of a Python file. Nothing is there on its input: a script that reads
    states from it is a program, not such a file."""
    at = Path(path).resolve()
    if not at.is_file():
        raise ValueError(f"there is no file {path}")
    before, sys.stdin = sys.stdin, io.StringIO()
    try:
        space = runpy.run_path(str(at))
    except Exception as exc:
        raise blame(at.name, exc, str(at)) from exc
    finally:
        sys.stdin = before
    if not callable(space.get(what)):
        there = sorted(k for k, v in space.items() if callable(v) and getattr(v, "__module__", None) == "<run_path>")
        raise ValueError(f"{path} has no {what}(state), which an agent needs" + (f"; it has {', '.join(there)}" if there else "")
                         + (f'. If it reads states from its input, write "run python3 {path}"' if space.get("sys") is sys else ""))
    return space[what]
