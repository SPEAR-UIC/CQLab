"""The one door to the simulator: a `cqlab-engine serve` process and its socket.

Nothing else in CQLab knows how the engine is found, built, started or spoken to.
"""

from __future__ import annotations

import fcntl
import functools
import hashlib
import json
import os
import platform
import shutil
import socket
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

from . import places

FLAGS = ["-std=c++17", "-O3", "-DNDEBUG", "-pthread"]


class EngineError(RuntimeError):
    """The engine refused a configuration or an action, in its own words."""


def find_engine(path: str | None = None) -> str:
    """The engine to run: the given path or $CQLAB_ENGINE, or the one CQLab builds from
    the source it carries, now if need be."""
    chosen = path or os.environ.get("CQLAB_ENGINE")
    if chosen:
        if not Path(chosen).is_file():
            raise EngineError(f"there is no engine at {chosen}")
        return str(chosen)
    return _own_engine()


@functools.lru_cache(maxsize=1)
def _own_engine() -> str:
    if not (places.SIMULATOR / "src" / "main.cpp").is_file():
        raise EngineError("the simulator is missing: this copy of CQLab came without its source. Set CQLAB_ENGINE to a cqlab-engine program")
    return str(build_engine(places.SIMULATOR))


def _compiler() -> str:
    for name in (os.environ.get("CXX"), "c++", "g++", "clang++"):
        if name and shutil.which(name.split()[0]):
            return name
    raise EngineError("CQLab builds its simulator once and needs a C++ compiler for that. "
                      "macOS: xcode-select --install. Debian or Ubuntu: sudo apt install g++. Fedora: sudo dnf install gcc-c++")


def build_engine(source: Path, say=None) -> Path:
    """Compile the simulator, once for each version of its source. Takes a minute or less."""
    say = say or (lambda text: print(text, end="", file=sys.stderr, flush=True))
    files = sorted(p for p in (source / "src").rglob("*") if p.suffix in (".cpp", ".h"))
    seal = hashlib.sha256(" ".join(FLAGS + [platform.system(), platform.machine()]).encode())
    for p in files:
        seal.update(str(p.relative_to(source)).encode() + b"\0" + p.read_bytes())
    target = places.folder("cache") / "engine" / seal.hexdigest()[:16] / "cqlab-engine"
    if target.is_file():
        return target
    target.parent.mkdir(parents=True, exist_ok=True)
    with open(target.parent / "lock", "w") as lock:          # many matches may start at once
        fcntl.flock(lock, fcntl.LOCK_EX)
        if target.is_file():
            return target
        compiler = _compiler().split()
        units = [p for p in files if p.suffix == ".cpp"]
        with tempfile.TemporaryDirectory(dir=target.parent) as work:
            def compile_one(n: int) -> str:
                out = f"{work}/{n}.o"
                done = subprocess.run([*compiler, *FLAGS, f"-I{source / 'src'}", f"-I{source / 'third_party'}", "-c", str(units[n]), "-o", out],
                                      capture_output=True, text=True)
                if done.returncode:
                    raise EngineError(f"the simulator did not compile ({units[n].name}):\n{done.stderr[-1500:]}")
                return out
            say("Building the simulator. This happens once.\n")
            with ThreadPoolExecutor(max(1, os.cpu_count() or 1)) as pool:
                jobs = [pool.submit(compile_one, n) for n in range(len(units))]
                for n, _ in enumerate(as_completed(jobs), start=1):
                    say(f"\r  {n} of {len(units)} files ")
                objects = [j.result() for j in jobs]
            done = subprocess.run([*compiler, *objects, "-pthread", "-o", f"{work}/cqlab-engine"], capture_output=True, text=True)
            if done.returncode:
                raise EngineError(f"the simulator did not link:\n{done.stderr[-1500:]}")
            os.replace(f"{work}/cqlab-engine", target)             # whole or not at all
            say("\r  done               \n")
    return target


class Engine:
    """One running simulation."""

    def __init__(self, config: dict, cwd: str | Path, binary: str | None = None):
        self._proc = self._sock = self._reader = self._log = None
        binary = find_engine(binary)
        fd, path = tempfile.mkstemp(suffix=".json")
        try:
            with os.fdopen(fd, "w") as fh:
                json.dump(config, fh)
            # The engine's messages go to a file: a full pipe would block it.
            self._log = tempfile.TemporaryFile("w+")
            self._proc = subprocess.Popen([binary, "serve", path, "--port", "0"], cwd=str(cwd),
                                          stdout=subprocess.PIPE, stderr=self._log, text=True)
            port = None
            for line in self._proc.stdout:
                if line.startswith("LISTENING"):
                    port = int(line.split()[1])
                    break
            if port is None:
                self._proc.wait()
                self._log.seek(0)
                raise EngineError(self._log.read().strip() or "the engine stopped without a message")
            self._sock = socket.create_connection(("127.0.0.1", port), timeout=60)
            self._sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self._sock.settimeout(None)
            self._reader = self._sock.makefile("r", encoding="utf-8")
        except BaseException:
            self.close()
            raise
        finally:
            os.unlink(path)

    def ask(self, message: dict) -> dict:
        try:
            self._sock.sendall((json.dumps(message) + "\n").encode())
            line = self._reader.readline()
        except OSError:
            line = ""
        if not line:
            raise EngineError("the simulator stopped in the middle of a match; the others were given up")
        reply = json.loads(line)
        if "error" in reply:
            raise EngineError(reply["error"])
        return reply

    @property
    def alive(self) -> bool:
        return self._proc is not None and self._proc.poll() is None and self._sock is not None

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._sock.sendall(b'{"cmd":"close"}\n')
            except OSError:
                pass
            if self._reader is not None:
                self._reader.close()
            self._sock.close()
        if self._proc is not None:
            try:
                self._proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self._proc.kill()
                self._proc.wait()
            self._proc.stdout.close()
        if self._log is not None:
            self._log.close()
        self._proc = self._sock = self._reader = self._log = None
