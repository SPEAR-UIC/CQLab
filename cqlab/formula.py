"""Schedulers written as one line of arithmetic: "walltime * procs", "waited / walltime".

The text is parsed, not executed: only numbers, the names below, arithmetic,
comparisons, `a if c else b` and a few functions are allowed, so a formula typed
into the web page can do nothing but compute a number.
"""

from __future__ import annotations

import ast
import math
import operator
import random

# Name -> what it is. Every name is a number.
JOB_NAMES = {
    "procs": "processors asked for", "walltime": "requested time, s", "waited": "time in the queue, s",
    "fits": "1 if enough processors are free now", "power": "its draw, W", "memory": "memory per node, MB",
    "net": "GB/s each node sends", "comm": "share of its time communicating", "neighbor": "1 if it only talks to neighbours",
    "files": "GB/s to and from files, all nodes", "io": "share of its time on files", "gpus": "GPUs asked for",
    "user": "user number",
    "used": "its user's part of all machine time used lately, 0 to 1", "share": "a fair part: 1 / users seen so far",
    "user_jobs": "jobs its user has running", "user_procs": "processors they hold", "user_waiting": "jobs its user has waiting",
    "turn": "how many of them waited longer",
}
MACHINE_NAMES = {
    "free": "free processors", "total": "all processors", "queue": "jobs waiting", "running": "jobs running",
    "hour": "hour of the day", "network_load": "busiest uplink, load / capacity",
    "file_load": "file system, load / bandwidth", "draw": "power drawn, W", "headroom": "watts left under the cap (inf without one)",
    "price": "price per kWh", "carbon": "g CO2 per kWh", "heat": "hottest node, C", "stretch": "run time of running jobs / nominal",
    "longest": "longest time anybody has waited, s", "demand": "processors that all waiting jobs ask for",
}
FUNCTIONS = {"min": min, "max": max, "abs": abs, "sqrt": lambda x: math.sqrt(max(0.0, x)),
             "log": lambda x: math.log(max(1e-9, x)), "exp": lambda x: math.exp(min(700.0, x))}
_BIN = {ast.Add: operator.add, ast.Sub: operator.sub, ast.Mult: operator.mul, ast.Mod: operator.mod}
_CMP = {ast.Lt: operator.lt, ast.LtE: operator.le, ast.Gt: operator.gt, ast.GtE: operator.ge, ast.Eq: operator.eq,
        ast.NotEq: operator.ne}


class FormulaError(ValueError):
    pass


def _power(a, b):
    if abs(b) > 10:
        raise FormulaError("exponents above 10 are not allowed")
    try:
        r = a ** b
    except (OverflowError, ZeroDivisionError):
        return math.inf
    return r if not isinstance(r, complex) else math.nan


def _divide(a, b):
    return a / b if b else (math.inf if a > 0 else -math.inf if a < 0 else 0.0)


def _build(node):
    """A function of the names' values, for one node of the syntax tree."""
    if isinstance(node, ast.Expression):
        return _build(node.body)
    if isinstance(node, ast.Constant) and isinstance(node.value, (int, float)) and not isinstance(node.value, bool):
        try:
            value = float(node.value)
        except OverflowError:
            raise FormulaError("a number in it is too large") from None
        return lambda v: value
    if isinstance(node, ast.Name):
        if node.id not in JOB_NAMES and node.id not in MACHINE_NAMES:
            raise FormulaError(f"unknown name '{node.id}'; a job has: {', '.join(JOB_NAMES)}; "
                               f"the machine has: {', '.join(MACHINE_NAMES)}")
        name = node.id
        return lambda v: v[name]
    if isinstance(node, ast.BinOp):
        a, b = _build(node.left), _build(node.right)
        if isinstance(node.op, ast.Div):
            return lambda v: _divide(a(v), b(v))
        if isinstance(node.op, ast.Pow):
            return lambda v: _power(a(v), b(v))
        if type(node.op) in _BIN:
            op = _BIN[type(node.op)]
            if op is operator.mod:
                return lambda v: a(v) % (b(v) or 1.0)
            return lambda v: op(a(v), b(v))
    if isinstance(node, ast.UnaryOp):
        a = _build(node.operand)
        if isinstance(node.op, ast.USub):
            return lambda v: -a(v)
        if isinstance(node.op, ast.UAdd):
            return a
        if isinstance(node.op, ast.Not):
            return lambda v: float(not a(v))
    if isinstance(node, ast.Compare) and len(node.ops) == 1 and type(node.ops[0]) in _CMP:
        a, b, op = _build(node.left), _build(node.comparators[0]), _CMP[type(node.ops[0])]
        return lambda v: float(op(a(v), b(v)))
    if isinstance(node, ast.BoolOp):
        parts = [_build(x) for x in node.values]
        if isinstance(node.op, ast.And):
            return lambda v: float(all(p(v) for p in parts))
        return lambda v: float(any(p(v) for p in parts))
    if isinstance(node, ast.IfExp):
        c, a, b = _build(node.test), _build(node.body), _build(node.orelse)
        return lambda v: a(v) if c(v) else b(v)
    if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in FUNCTIONS and not node.keywords:
        f, args = FUNCTIONS[node.func.id], [_build(x) for x in node.args]
        if not args or (node.func.id not in ("min", "max") and len(args) != 1) or (node.func.id in ("min", "max") and len(args) < 2):
            raise FormulaError(f"{node.func.id}() has the wrong number of values")
        return lambda v: f(*[a(v) for a in args])
    raise FormulaError(f"not allowed in a formula: {ast.unparse(node) if hasattr(ast, 'unparse') else type(node).__name__}")


def compile_formula(text: str, of_machine: bool = False):
    """A function (values by name) -> number. Raises FormulaError with a readable reason. `of_machine`: a
    condition on the machine, such as "queue > 50", which may not name anything of a job."""
    if not text.strip():
        raise FormulaError("the formula is empty")
    if len(text) > 500:
        raise FormulaError("the formula is longer than 500 characters")
    try:
        tree = ast.parse(text.strip(), mode="eval")
    except SyntaxError as exc:
        raise FormulaError(f"cannot read the formula near character {exc.offset or 0}: {exc.msg}") from None
    f = _build(tree)
    named = {n.id for n in ast.walk(tree) if isinstance(n, ast.Name)}
    if of_machine:
        if named & set(JOB_NAMES):
            raise FormulaError(f"'{min(named & set(JOB_NAMES))}' belongs to one job; a condition looks at the machine: {', '.join(MACHINE_NAMES)}")
        if not named & set(MACHINE_NAMES):
            raise FormulaError(f"this never changes; a condition looks at the machine: {', '.join(MACHINE_NAMES)}")
        return f
    if not named & set(JOB_NAMES):
        raise FormulaError("this gives every job the same value; use something about the job, such as walltime or procs")
    rng, tried = random.Random(0), []
    for _ in range(40):
        values = {name: rng.choice((0.0, 1.0, rng.random(), rng.uniform(1, 1e5))) for name in (*JOB_NAMES, *MACHINE_NAMES)}
        try:
            tried.append(f(values))
        except (ArithmeticError, ValueError) as exc:
            raise FormulaError(f"this cannot always be computed: {exc}") from None
    if not any(math.isfinite(x) for x in tried):
        raise FormulaError("this never comes to a number: is something divided by zero?")
    return f


_OPS = {ast.Add: "+", ast.Sub: "-", ast.Mult: "*", ast.Div: "/", ast.Mod: "%", ast.Pow: "**", ast.USub: "neg", ast.Not: "not", ast.Lt: "<", ast.LtE: "<=",
        ast.Gt: ">", ast.GtE: ">=", ast.Eq: "==", ast.NotEq: "!=", ast.And: "and", ast.Or: "or"}


def as_tree(text: str, of_machine: bool = False):
    """The formula for the engine's own evaluator (src/adapters/env/job_rule.h): a number,
    a name or [operation, arguments...]. None if it holds a number that JSON cannot."""
    compile_formula(text, of_machine)                     # what is not allowed has been refused here

    def walk(n):
        if isinstance(n, ast.Constant):
            if not math.isfinite(float(n.value)):
                raise OverflowError
            return float(n.value)
        if isinstance(n, ast.Name):
            return n.id
        if isinstance(n, ast.BinOp):
            return [_OPS[type(n.op)], walk(n.left), walk(n.right)]
        if isinstance(n, ast.UnaryOp):
            return walk(n.operand) if isinstance(n.op, ast.UAdd) else [_OPS[type(n.op)], walk(n.operand)]
        if isinstance(n, ast.Compare):
            return [_OPS[type(n.ops[0])], walk(n.left), walk(n.comparators[0])]
        if isinstance(n, ast.BoolOp):
            return [_OPS[type(n.op)], *map(walk, n.values)]
        if isinstance(n, ast.IfExp):
            return ["if", walk(n.test), walk(n.body), walk(n.orelse)]
        return [n.func.id, *map(walk, n.args)]
    try:
        return walk(ast.parse(text.strip(), mode="eval").body)
    except OverflowError:
        return None


def job_values(j: dict) -> dict:
    return {"procs": j["procs"], "walltime": j["walltime"], "waited": j["waited"], "power": max(0.0, j.get("power_w", 0.0)),
            "memory": j.get("mem_per_node_mb", 0), "net": j.get("net_gbs", 0.0), "comm": j.get("comm_frac", 0.0),
            "neighbor": 1.0 if j.get("neighbor") else 0.0, "files": j.get("io_gbs", 0.0) * j["procs"],
            "io": j.get("io_frac", 0.0), "gpus": j.get("gpus", 0), "user": j.get("user", -1),
            **{k: j.get(k, 0) for k in ("used", "share", "user_jobs", "user_procs", "user_waiting", "turn")}}


def machine_values(info: dict) -> dict:
    s, m = info["system"], info["machine"]
    cap = m.get("power_cap_w") or 0.0
    return {"free": s["free_procs"], "total": s["total_procs"], "queue": s["queue_len"], "running": s["running_count"],
            "hour": ((info["time"] + info.get("clock", 0.0)) % 86400.0) / 3600.0, "network_load": max(m.get("uplink_load") or [0.0]),
            "file_load": m.get("file_system_load", 0.0), "draw": m.get("power_w", 0.0),
            "headroom": cap - m.get("power_w", 0.0) if cap else math.inf, "price": m.get("price_per_kwh", 0.0),
            "carbon": m.get("carbon_g_per_kwh", 0.0), "heat": m.get("hottest_c", 0.0), "stretch": m.get("stretch_mean", 1.0),
            "longest": s.get("longest_wait", 0.0), "demand": s.get("demand_procs", 0)}
