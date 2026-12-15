"""CQLib: experiments with job schedulers, one function for each thing you may want to do.

    import cqlib

    r = cqlib.compare(["fcfs", "sjf", "walltime * procs"], "burst", trials=12)
    print(r)                       # a table
    r.plot()                       # a picture: shown by itself in a notebook, else .show() or .save("r.svg")
    r.dashboard()                  # the interactive page in the browser, with this result open

    compare    several schedulers on the same jobs         why        where a difference comes from
    record     everything that happened in one match       holds      would it stand if our assumptions were wrong?
    sweep      one number of a formula, low to high        upgrade    what a better machine is worth
    test       a rule on jobs nobody has looked at         realism    how real a scenario's jobs are
    agent      one that is asked now and then              Match      the same with you holding the loop, to train it
    design, trace      scenarios of your own               scenarios, schedulers, metrics      what there is
    load       a result from a file                        dashboard  the page itself

It has two sub-libraries, for all that lies beneath:

    cqlib.lab      CQLab, the laboratory: also `import cqlab`
    cqlib.bridge   CQBridge, between CQLab and your agent: also `import cqbridge`; needs nothing else

Nothing has to be installed beside Python and a C++ compiler, which builds the simulator once.
"""

from __future__ import annotations

import importlib
import importlib.abc
import importlib.util
import sys

_SAME = {__name__ + ".lab": "cqlab", __name__ + ".cqlab": "cqlab", __name__ + ".bridge": "cqbridge", __name__ + ".cqbridge": "cqbridge"}


class _SameModule(importlib.abc.MetaPathFinder, importlib.abc.Loader):
    """cqlib.lab.matches is cqlab.matches: one module under two names, never two."""

    def _real(self, name: str) -> str | None:
        for alias, real in _SAME.items():
            if name == alias or name.startswith(alias + "."):
                return real + name[len(alias):]
        return None

    def find_spec(self, name, path=None, target=None):
        return importlib.util.spec_from_loader(name, self) if self._real(name) else None

    def create_module(self, spec):
        module = importlib.import_module(self._real(spec.name))
        spec.loader_state = module.__spec__
        return module

    def exec_module(self, module):
        own = getattr(module.__spec__, "loader_state", None)
        if own is not None:
            module.__spec__ = own                          # its own again: the import machinery has put the other name there


if not any(type(f).__name__ == "_SameModule" for f in sys.meta_path):
    sys.meta_path.insert(0, _SameModule())

import cqbridge as bridge  # noqa: E402
import cqlab as lab  # noqa: E402
from cqlab import AgentError, EngineError, FormulaError, Match, NoAnswer, Rules, __version__, agent, as_in, draws  # noqa: E402

cqlab, cqbridge = lab, bridge

from .functions import (compare, dashboard, design, holds, load, metrics, realism, record, scenarios, schedulers, sweep, test, trace, upgrade, why)  # noqa: E402

__all__ = ["compare", "record", "sweep", "test", "upgrade", "holds", "why", "realism", "design", "trace", "scenarios", "schedulers", "metrics", "load", "dashboard", "agent", "Match", "draws", "Rules", "as_in",
           "lab", "bridge", "cqlab", "cqbridge", "AgentError", "NoAnswer", "EngineError", "FormulaError"]

from cqlab import edition as _edition  # noqa: E402
if _edition.FUNCTIONS is not None:                    # an edition with fewer, such as the beta
    for _name in [n for n in __all__ if n[0].islower() and n not in ("lab", "bridge", "cqlab", "cqbridge", "draws", "as_in") and not _edition.has("function", n)]:
        globals().pop(_name, None)
        __all__.remove(_name)
    if not _edition.AGENTS:
        for _name in ("agent", "Match", "AgentError", "NoAnswer"):
            globals().pop(_name, None)
            if _name in __all__:
                __all__.remove(_name)
