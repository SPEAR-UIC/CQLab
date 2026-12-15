"""cqbridge: the bridge between CQLab and an agent.

CQLab asks at fixed times, when something happens, or both. It sends the state of the machine, a dictionary; the
agent answers with a selection, such as {"rule": "sjf"} or {"jobs": [12, 7]}; CQLab goes on with that.

This package is both ends of it, and needs nothing but Python 3.9 or later, not even CQLab. Copy this folder to
where your agent lives, or install CQLab there.

  the agent's end     join(decide), serve(decide), lines(decide)           sides.py
  an app with tools   python3 -m cqbridge --mcp, or CQLab's page at /mcp   mcp.py
  CQLab's end         Bridge, and the options to build one                 core.py, options.py
  a new option        @option("name", starts="name://") on a Bridge        core.py
"""

from .core import OPTIONS, VERSION as __version__, AgentError, Bridge, NoAnswer, Option, find, load, option
from .options import AddressBridge, FunctionBridge, ProgramBridge
from .sides import Page, join, lines, maker, serve

__all__ = ["Bridge", "option", "Option", "OPTIONS", "find", "load", "maker", "AgentError", "NoAnswer", "FunctionBridge", "ProgramBridge", "AddressBridge", "Page", "join", "serve", "lines"]
