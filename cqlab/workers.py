"""Many matches at once, in processes of our own.

Python's process pools import the user's script again in every worker, so a script
without an `if __name__ == "__main__"` guard, or code typed into a pipe, breaks.
These workers import only cqlab. A scheduler that lives in the user's script or
notebook travels to them as a copy (carry.py), a fresh one for every match. One
that cannot is played in this process.
"""

from __future__ import annotations

import os
import pickle
import signal
import struct
import subprocess
import sys
import threading
from concurrent.futures import Future, ThreadPoolExecutor
from pathlib import Path

from . import carry


def cores() -> int:
    return max(1, (os.cpu_count() or 2) - 1)


def _send(pipe, data: bytes) -> None:
    pipe.write(struct.pack(">Q", len(data)) + data)
    pipe.flush()


def _receive(pipe) -> bytes | None:
    head = pipe.read(8)
    if len(head) < 8:
        return None
    size = struct.unpack(">Q", head)[0]
    data = pipe.read(size)
    return data if len(data) == size else None


class Pool:
    """with Pool(n) as pool: pool.submit(function, argument) -> Future

    `function` must be a module-level function of cqlab.
    """

    def __init__(self, workers: int | None = None):
        self._threads = ThreadPoolExecutor(workers or cores())
        self._mine = threading.local()
        self._all: list[subprocess.Popen] = []
        self._lock = threading.Lock()

    def submit(self, function, argument) -> Future:
        return self._threads.submit(self._run, function, argument)

    def _run(self, function, argument):
        try:
            data = carry.dumps((function.__module__, function.__name__, argument))
        except Exception:                            # something of the user's script that only we can see
            return function(argument)
        worker = getattr(self._mine, "worker", None)
        if worker is None or worker.poll() is not None:
            # It finds modules where this process does: also those beside the user's script.
            env = dict(os.environ, CQLAB_USUAL_PATH=os.environ.get("PYTHONPATH", ""), PYTHONPATH=os.pathsep.join(dict.fromkeys(
                [str(Path(__file__).resolve().parents[1]), *(p for p in [*os.environ.get("PYTHONPATH", "").split(os.pathsep), *sys.path] if p and os.path.isdir(p))])))
            worker = subprocess.Popen([sys.executable, "-c", "import sys; sys.path.append(sys.path.pop(0)); from cqlab.workers import _serve; _serve()"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
            self._mine.worker = worker
            with self._lock:
                self._all.append(worker)
        try:
            _send(worker.stdin, data)
            reply = _receive(worker.stdout)
        except (BrokenPipeError, OSError):
            reply = None
        if reply is None:
            raise RuntimeError("a worker process stopped unexpectedly")
        fine, value = pickle.loads(reply)
        if fine is None:                             # it could not read what it was sent
            return function(argument)
        if not fine:
            raise value
        return value

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self._threads.shutdown(wait=True, cancel_futures=True)
        for w in self._all:
            try:
                w.stdin.close()                      # the end of its work: it leaves by itself
            except OSError:
                pass
        for w in self._all:
            try:
                w.wait(timeout=10)
            except subprocess.TimeoutExpired:
                w.kill()
                w.wait()
            w.stdout.close()


def _serve() -> None:
    import importlib
    signal.signal(signal.SIGINT, signal.SIG_IGN)     # Ctrl-C is for whoever started us
    usual = os.environ.pop("CQLAB_USUAL_PATH", "")   # what a program started from here is to find: perhaps it has another Python
    os.environ.pop("PYTHONPATH", None)
    if usual:
        os.environ["PYTHONPATH"] = usual
    inbox, outbox = sys.stdin.buffer, sys.stdout.buffer
    sys.stdout = sys.stderr                          # a stray print must not land among the replies
    sys.stdin = open(os.devnull, encoding="utf-8")   # nor may anybody read what is meant for us
    while (data := _receive(inbox)) is not None:
        try:
            module, name, argument = pickle.loads(data)
        except Exception:
            _send(outbox, pickle.dumps((None, None)))
            continue
        try:
            reply = pickle.dumps((True, getattr(importlib.import_module(module), name)(argument)))
        except Exception as exc:
            try:
                reply = pickle.dumps((False, exc))
                pickle.loads(reply)
            except Exception:
                reply = pickle.dumps((False, RuntimeError(f"{type(exc).__name__}: {exc}")))
        _send(outbox, reply)
