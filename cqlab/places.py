"""Where things are: the package, the folder it runs from, and what it makes.

CQLab runs in two ways, and this is the only file that cares which:

  from its own folder        ./lab web           keeps cache/ and results/ there
  installed with pip         cqlab web           keeps them in ~/.cqlab

CQLAB_HOME overrides where cache and results go.
"""

from __future__ import annotations

import os
from pathlib import Path

PACKAGE = Path(__file__).resolve().parent
PROJECT = PACKAGE.parent
SIMULATOR = PACKAGE / "simulator"           # its C++ source: CQLab's own, built on first use
# CQTwin's repository, if this folder sits in it: where its tools/make_synthetic.py puts the files it writes.
REPO = PROJECT.parent if (PROJECT.parent / "src" / "main.cpp").is_file() else None


def home() -> Path:
    chosen = os.environ.get("CQLAB_HOME")
    if chosen:
        return Path(chosen).expanduser().resolve()
    if (PROJECT / "pyproject.toml").is_file() and os.access(PROJECT, os.W_OK):
        return PROJECT
    return Path.home() / ".cqlab"


def folder(name: str) -> Path:
    """home()/name, made if it is not there."""
    path = home() / name
    path.mkdir(parents=True, exist_ok=True)
    return path
