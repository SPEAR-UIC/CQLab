"""Which edition of CQLab this is.

The full one has everything. The beta, published as spear_cqlib, is made from the same code by make_beta.py,
which writes other values here: the four invented machines, five rules by name (any formula still works), the
Experiment and Results pages, and the command line and Python library for them. None means: all there are."""

NAME = 'beta'
MACHINES = ('mini', 'medium', 'large', 'giant')
RULES = ('fcfs', 'sjf', 'least_area', 'fair_share', 'random')
PAGES = ('lab', 'results')
COMMANDS = ('scenarios', 'schedulers', 'compare', 'holds', 'upgrade', 'record', 'web')
FUNCTIONS = ('compare', 'record', 'upgrade', 'holds', 'why', 'scenarios', 'schedulers', 'metrics', 'load', 'dashboard')
AGENTS = False
CLOSED = ('/mcp', '/api/agent', '/api/tune', '/api/play', '/api/mine', '/api/realism')
RELEASE = '0.1.0'


def has(kind: str, name: str) -> bool:
    """Whether this edition has that machine, rule, page, command or function."""
    allowed = {"machine": MACHINES, "rule": RULES, "page": PAGES, "command": COMMANDS, "function": FUNCTIONS}[kind]
    return allowed is None or name in allowed


def closed(path: str) -> bool:
    return any(path == p or path.startswith(p.rstrip("/") + "/") for p in CLOSED)


def view() -> dict:
    """What the web page needs to know of it."""
    return {"name": NAME, "release": RELEASE, "pages": list(PAGES) if PAGES is not None else None, "agents": AGENTS}
