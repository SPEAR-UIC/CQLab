"""Functions that live in the user's own script or notebook, taken to another process by what they are.

pickle only writes down where a function can be found. A worker cannot look into the script that started it,
and would find a module of the user's as its file has it, not as it is by now. Here a function travels as its
code, with the values it uses from around it. Whatever cannot
travel (an open file, a class defined in the script) makes dumps() fail, and the caller plays such a
scheduler in its own process instead.
"""

from __future__ import annotations

import builtins
import importlib
import io
import marshal
import os
import pickle
import sys
import sysconfig
import types
from pathlib import Path

from .places import PACKAGE


INSTALLED = tuple({str(Path(p).resolve()) + os.sep for p in (*(v for k, v in sysconfig.get_paths().items() if k in ("stdlib", "platstdlib", "purelib", "platlib")), PACKAGE, PACKAGE.parent / "cqbridge")})


def _found_by_name(f) -> bool:
    """Whether a worker would find the same under its name: defined in an installed package. A module of the user's
    own can be found too, but fresh from its file: without what an agent has learned meanwhile, say."""
    module = getattr(f, "__module__", None)
    if module in (None, "__main__", "__mp_main__") or "<" in f.__qualname__:
        return False
    file = getattr(sys.modules.get(module), "__file__", None)
    if file and not str(Path(file).resolve()).startswith(INSTALLED):
        return False
    at = sys.modules.get(module)
    for part in f.__qualname__.split("."):
        at = getattr(at, part, None)
    return at is f


def _names(code) -> set[str]:
    """Every global name that a function, or one inside it, may look up."""
    out = set(code.co_names)
    for c in code.co_consts:
        if isinstance(c, types.CodeType):
            out |= _names(c)
    return out


def _shell(code: bytes, name: str, cells: int):
    """The function without anything it refers to, so that one that calls itself can be written down."""
    space = {"__builtins__": builtins, "__name__": "a_rule_of_yours"}
    return types.FunctionType(marshal.loads(code), space, name, None, tuple(types.CellType() for _ in range(cells)))


def _fill(f, state) -> None:
    space, cells, f.__defaults__, f.__kwdefaults__, f.__doc__, f.__dict__ = state
    f.__globals__.update(space)
    for cell, (there, value) in zip(f.__closure__ or (), cells):
        if there:
            cell.cell_contents = value


def _cell(c):
    try:
        return True, c.cell_contents
    except ValueError:                                     # a name that has no value yet
        return False, None


class _Pickler(pickle.Pickler):
    def reducer_override(self, obj):
        if isinstance(obj, types.FunctionType) and not _found_by_name(obj):
            space = {k: obj.__globals__[k] for k in _names(obj.__code__) if k in obj.__globals__}
            state = (space, [_cell(c) for c in obj.__closure__ or ()], obj.__defaults__, obj.__kwdefaults__, obj.__doc__, obj.__dict__)
            return _shell, (marshal.dumps(obj.__code__), obj.__name__, len(obj.__closure__ or ())), state, None, None, _fill
        if isinstance(obj, types.ModuleType):
            if obj.__name__ in ("__main__", "__mp_main__"):
                raise pickle.PicklingError("the script itself cannot travel")
            return importlib.import_module, (obj.__name__,)
        if isinstance(obj, type) and obj.__module__ in ("__main__", "__mp_main__"):
            raise pickle.PicklingError(f"{obj.__name__} is defined in the script")
        return NotImplemented


def dumps(obj) -> bytes:
    out = io.BytesIO()
    _Pickler(out, protocol=pickle.HIGHEST_PROTOCOL).dump(obj)
    return out.getvalue()
