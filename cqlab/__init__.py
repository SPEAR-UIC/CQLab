"""CQLab: scheduling experiments on machines that never existed.

    import cqlab as cq

    cq.scenarios.names()                                       # what can be played
    board = cq.compare(["fcfs", "sjf", "walltime * procs"], "network_heavy", seeds=5)
    print(board.text())

    def mine(job, machine):                                    # your own, in one function
        return job.walltime if machine.network_load < 1 else job.net
    cq.compare(["fcfs", mine], ["network_heavy", "baseline"])

    def decide(state):                                         # an agent that is asked every half hour, and when nodes fail
        return {"rule": "sjf" if state["machine"]["queue"] > 50 else "fcfs"}
    cq.compare(["fcfs", cq.agent(decide, every="30min", on=["nodes"])], "failures")

    env = cq.LabEnv("network_heavy")                     # or step by step, Gym style

The simulator behind it is written in C++ and runs as a separate program (cqlab/simulator).
"""

from . import show  # noqa: F401
from . import agents, dialogue, doubts, kept, own, realism, scenarios, schedulers, tune, upgrade
from cqbridge import AgentError, NoAnswer

from .agents import Match, agent
from .version import __version__
from .engine import EngineError
from .env import JOB_FEATURES, MACHINE_FEATURES, OBJECTIVES, LabEnv
from .formula import FormulaError
from .matches import METRICS, Board, Rules, as_in, compare, draws, play, record

from .tune import Bench

make = LabEnv

__all__ = ["LabEnv", "make", "agent", "Match", "AgentError", "NoAnswer", "agents", "dialogue", "show", "compare", "draws", "play", "record", "Board", "Rules", "as_in", "own", "kept", "doubts", "tune", "upgrade", "Bench", "realism", "scenarios", "schedulers",
           "EngineError", "FormulaError", "METRICS", "OBJECTIVES", "JOB_FEATURES", "MACHINE_FEATURES"]
