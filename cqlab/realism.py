"""How a workload behaves, in numbers that can be laid beside another's.

  profile(jobs, nodes)   jobs need submit, run, nodes, walltime, user (seconds, nodes)

Everything here describes what was submitted, never how it was scheduled, so a
generator can be fitted to it without looking at what schedulers make of it.
"""

from __future__ import annotations

import json
import math
from collections import defaultdict

from . import places


def quantile(ordered: list[float], q: float) -> float:
    if not ordered:
        return math.nan
    at = q * (len(ordered) - 1)
    low = int(at)
    high = min(low + 1, len(ordered) - 1)
    return ordered[low] + (ordered[high] - ordered[low]) * (at - low)


def _ranks(values: list[float]) -> list[float]:
    order = sorted(range(len(values)), key=values.__getitem__)
    out = [0.0] * len(values)
    i = 0
    while i < len(order):
        j = i
        while j + 1 < len(order) and values[order[j + 1]] == values[order[i]]:
            j += 1
        for k in range(i, j + 1):
            out[order[k]] = (i + j) / 2
        i = j + 1
    return out


def _correlation(a: list[float], b: list[float]) -> float:
    n = len(a)
    ma, mb = sum(a) / n, sum(b) / n
    va, vb = sum((x - ma) ** 2 for x in a), sum((y - mb) ** 2 for y in b)
    return sum((x - ma) * (y - mb) for x, y in zip(a, b)) / math.sqrt(va * vb) if va and vb else 0.0


def _spread(values: list[float]) -> float:
    """Standard deviation over mean."""
    m = sum(values) / len(values)
    return math.sqrt(sum((v - m) ** 2 for v in values) / len(values)) / m if m else 0.0


def profile(jobs: list[dict], nodes: int) -> dict[str, float]:
    jobs = sorted(jobs, key=lambda j: j["submit"])
    n, first = len(jobs), jobs[0]["submit"]
    days = max(1.0, (jobs[-1]["submit"] - first) / 86400)
    runs, sizes = sorted(j["run"] for j in jobs), sorted(j["nodes"] for j in jobs)
    work = sorted((j["run"] * j["nodes"] for j in jobs), reverse=True)
    total = sum(work)
    used = sorted(min(1.0, j["run"] / j["walltime"]) for j in jobs)
    hour, day, hourly_work = defaultdict(int), defaultdict(float), defaultdict(float)
    for j in jobs:
        h = int((j["submit"] - first) // 3600)
        hour[h] += 1
        hourly_work[h] += j["run"] * j["nodes"]
        day[h // 24] += j["run"] * j["nodes"]
    hours = [hour[h] for h in range(int(days * 24))] or [n]
    daily = [day[d] for d in range(int(days))] or [total]
    # A user's next job: is it the same request again, and does it run as long?
    before: dict = {}
    same = again = alike = 0
    gaps, chains, chain = [], [], defaultdict(int)
    for j in jobs:
        u, p = j["user"], before.get(j["user"])
        if p is not None:
            again += 1
            if (p["nodes"], p["walltime"]) == (j["nodes"], j["walltime"]) and j["submit"] - p["submit"] < 86400:
                same += 1
                alike += abs(math.log(max(1.0, j["run"]) / max(1.0, p["run"]))) < 0.2
                gaps.append(j["submit"] - p["submit"])
                chain[u] += 1
            else:
                chains.append(chain[u] + 1)
                chain[u] = 0
        before[u] = j
    chains += [c + 1 for c in chain.values()]
    by_user = sorted((lambda c: [c[u] for u in c])(_count(j["user"] for j in jobs)), reverse=True)
    work_user = defaultdict(float)
    for j in jobs:
        work_user[j["user"]] += j["run"] * j["nodes"]
    heavy = sorted(work_user.values(), reverse=True)
    step = max(1, n // 20000)
    some = jobs[::step]
    ranks = lambda key: _ranks([j[key] for j in some])
    gaps.sort()
    return {
        "jobs a day": n / days, "load": total / (nodes * days * 86400),
        "load, spread over days": _spread(daily) if len(daily) > 2 else math.nan,
        "nodes, median share": quantile(sizes, 0.5) / nodes, "nodes, 90% share": quantile(sizes, 0.9) / nodes, "nodes, 99% share": quantile(sizes, 0.99) / nodes,
        "one node": sum(s == 1 for s in sizes) / n, "powers of two": sum(s & (s - 1) == 0 for s in map(int, sizes)) / n,
        "run, 10%": quantile(runs, 0.1), "run, median": quantile(runs, 0.5), "run, 90%": quantile(runs, 0.9), "run, 99%": quantile(runs, 0.99),
        "walltime, median": quantile(sorted(j["walltime"] for j in jobs), 0.5), "walltime, 90%": quantile(sorted(j["walltime"] for j in jobs), 0.9),
        "time used of asked, 25%": quantile(used, 0.25), "time used of asked, median": quantile(used, 0.5), "time used of asked, 75%": quantile(used, 0.75),
        "ran into the walltime": sum(u > 0.97 for u in used) / n,
        "work in the top 1% of jobs": sum(work[:max(1, n // 100)]) / total, "work in the top 10% of jobs": sum(work[:max(1, n // 10)]) / total,
        "jobs by the top 10% of users": sum(by_user[:max(1, len(by_user) // 10)]) / n, "work by the top 10% of users": sum(heavy[:max(1, len(heavy) // 10)]) / total,
        "users": len(by_user), "hourly arrivals, spread": _spread(hours), "hourly work, spread": _spread([hourly_work[h] for h in range(len(hours))]),
        "same request again": same / max(1, again), "repeat runs as long": alike / max(1, same), "gap of a repeat, median": quantile(gaps, 0.5) if gaps else math.nan,
        "jobs in a row, mean": sum(chains) / max(1, len(chains)),
        "size with run": _correlation(ranks("nodes"), ranks("run")), "size with walltime": _correlation(ranks("nodes"), ranks("walltime")),
        "run with walltime": _correlation(ranks("run"), ranks("walltime")),
    }


def _count(items) -> dict:
    out: dict = {}
    for x in items:
        out[x] = out.get(x, 0) + 1
    return out


# ── Beside real machines ────────────────────────────────────────────────────

# Statistics worth comparing between machines of any size, with how to read them:
# "s" seconds, "%" a share, "x" a plain number.
SHOWN = {
    "run, 10%": "s", "run, median": "s", "run, 90%": "s", "run, 99%": "s", "walltime, median": "s", "walltime, 90%": "s",
    "time used of asked, 25%": "%", "time used of asked, median": "%", "time used of asked, 75%": "%", "ran into the walltime": "%",
    "run with walltime": "x", "size with run": "x", "size with walltime": "x", "one node": "%", "powers of two": "%", "nodes, 90% share": "%", "nodes, 99% share": "%",
    "work in the top 1% of jobs": "%", "work in the top 10% of jobs": "%", "jobs by the top 10% of users": "%", "work by the top 10% of users": "%",
    "hourly arrivals, spread": "x", "hourly work, spread": "x", "load, spread over days": "x",
    "same request again": "%", "repeat runs as long": "%", "gap of a repeat, median": "s", "jobs in a row, mean": "x",
}
WORDS = {
    "run, 10%": "One job in ten ends within", "run, median": "Half end within", "run, 90%": "Nine in ten end within", "run, 99%": "All but one in a hundred end within",
    "walltime, median": "Time asked for, median", "walltime, 90%": "Time asked for, 90%",
    "time used of asked, 25%": "Time used of the time asked for, lowest quarter", "time used of asked, median": "Time used of the time asked for, median",
    "time used of asked, 75%": "Time used of the time asked for, highest quarter", "ran into the walltime": "Jobs stopped at their time limit",
    "run with walltime": "How well the time asked for tells the run time (rank correlation)", "size with run": "Larger jobs run longer (rank correlation)",
    "size with walltime": "Larger jobs ask for longer (rank correlation)", "one node": "Jobs of one node", "powers of two": "Sizes that are powers of two",
    "nodes, 90% share": "Share of the machine a large job takes (90%)", "nodes, 99% share": "Share of the machine a very large job takes (99%)",
    "work in the top 1% of jobs": "Work done by the largest 1% of jobs", "work in the top 10% of jobs": "Work done by the largest 10% of jobs",
    "jobs by the top 10% of users": "Jobs sent by the busiest 10% of users", "work by the top 10% of users": "Work of the heaviest 10% of users",
    "hourly arrivals, spread": "Jobs per hour, spread over mean", "hourly work, spread": "Work per hour, spread over mean", "load, spread over days": "Work per day, spread over mean",
    "same request again": "Next job of a user asks for the same", "repeat runs as long": "... and runs about as long (within 20%)",
    "gap of a repeat, median": "Time between such repeats, median", "jobs in a row, mean": "Same requests in a row, mean",
}


def reference() -> dict:
    return json.loads((places.PACKAGE / "reference.json").read_text(encoding="utf-8"))


def beside(values: dict[str, float], machines: dict | None = None) -> list[dict]:
    """Each statistic with the range real machines show: from the lowest machine's 10%
    quantile over its two-week windows to the highest one's 90%."""
    machines = machines or reference()["machines"]
    out = []
    for key, unit in SHOWN.items():
        low = min(m["stats"][key][0] for m in machines.values())
        high = max(m["stats"][key][2] for m in machines.values())
        v = values.get(key, math.nan)
        out.append({"key": key, "words": WORDS[key], "unit": unit, "value": v if v == v else None, "low": low, "high": high,
                    "middles": {name: m["stats"][key][1] for name, m in machines.items()}, "inside": v != v or low <= v <= high})
    return out


def of_scenario(name, seed: int = 1) -> dict[str, float]:
    """The profile of what a scenario submits: two weeks of it, from where a trace gets going."""
    jobs, nodes = submitted(name, seed)
    first = jobs[0]["submit"]
    window = [j for j in jobs if j["submit"] - first < 14 * 86400]
    return profile(window if len(window) >= 300 else jobs, nodes)


def submitted(name, seed: int = 1) -> tuple[list[dict], int]:
    """The jobs of a scenario, read back from the trace its matches use, and the machine's nodes."""
    from . import scenarios
    cfg, folder, _ = scenarios.config(name, seed)
    kinds = scenarios.applications(name, seed)
    jobs = []
    with open(folder / cfg["swf_path"], encoding="utf-8", errors="ignore") as fh:
        for line in fh:
            if line.strip() and not line.startswith(";"):
                c = line.split()
                run, asked = float(c[3]), float(c[8])
                jobs.append({"submit": float(c[1]), "run": run, "nodes": int(c[7]), "walltime": max(run, asked), "user": c[11], "kind": kinds.get(int(c[0]), "unknown")})
    return jobs, scenarios.get(name).nodes
