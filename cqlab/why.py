"""Why one scheduler did better than another: which jobs gained, and which paid.

Every match keeps, for each kind of job, how many there were and the sums of their
slowdowns, waits and lost node-hours. Two matches on the same jobs can then be taken
apart exactly: the parts add up to the change the comparison shows.

  board = compare(["fcfs", "sjf"], "baseline", 20)
  print(explain(board, "sjf")["words"])

The change in mean slowdown is a ratio. It is shared out with logarithmic mean
weights (the LMDI method, Ang 2004), which leave no remainder: for totals A and B with
parts a and b, log(A/B) = sum of L(a,b)/L(A,B) * log(a/b), L(x,y) = (x-y)/log(x/y).
"""

from __future__ import annotations

import bisect
import math

from .stats import holm, paired

# How jobs are sorted: what it is called, the classes' names, and how the summary
# words them ("jobs ..."). Bounds are upper limits, the last class takes the rest.
GROUPS: dict[str, dict] = {
    "length": {"title": "How long the job runs", "bounds": [60, 600, 3600, 21600],
               "names": ["up to 1 min", "1 to 10 min", "10 to 60 min", "1 to 6 h", "over 6 h"],
               "words": ["that run up to a minute", "that run 1 to 10 minutes", "that run 10 to 60 minutes", "that run 1 to 6 hours", "that run over 6 hours"]},
    "asked": {"title": "Time asked for", "bounds": [1800, 7200, 21600, 43200],
              "names": ["up to 30 min", "to 2 h", "to 6 h", "to 12 h", "more"],
              "words": ["that ask for 30 minutes or less", "that ask for up to 2 hours", "that ask for 2 to 6 hours", "that ask for 6 to 12 hours", "that ask for over 12 hours"]},
    "size": {"title": "Size, as a share of the machine", "bounds": [0.0, 0.01, 0.05, 0.2],
             "names": ["1 node", "up to 1%", "1 to 5%", "5 to 20%", "over 20%"],
             "words": ["of one node", "of up to 1% of the machine", "of 1 to 5% of the machine", "of 5 to 20% of the machine", "of over 20% of the machine"]},
    "app": {"title": "Application", "names": ["halo_cfd", "spectral", "ai_training", "molecular", "ensemble", "analytics", "debug", "all_to_all", "other"],
            "words": [f"of the kind {w}" for w in ("grid codes", "materials (DFT)", "AI model", "molecular", "ensemble", "analytics", "debug", "all-to-all", "other")]},
    "user": {"title": "Who sent it", "bounds": [1, 10],
             "names": ["the busiest user", "the next nine", "everyone else"],
             "words": ["of the busiest user", "of the next nine users", "of the less busy users"]},
}
CAUSES = {"network": "Busy network", "nodes": "Slow or hot nodes", "files": "Busy file system", "machine": "Whole machine slow"}


# ── What a match keeps ──────────────────────────────────────────────────────

def keep(outcomes: dict[str, list], kinds: dict[int, str], nodes: int) -> dict:
    """"parts": for each kind of job [jobs, sum of slowdowns, hours waited, node-hours lost];
    "causes": node-hours lost, by cause; "time": where an average job's time went; and
    measures of their own."""
    n = len(outcomes["id"])
    count: dict = {}
    for u in outcomes["user"]:
        count[u] = count.get(u, 0) + 1
    rank = {u: i for i, u in enumerate(sorted(count, key=lambda u: (-count[u], str(u))), start=1)}
    sums = {g: [[0, 0.0, 0.0, 0.0] for _ in spec["names"]] for g, spec in GROUPS.items()}
    apps = {name: i for i, name in enumerate(GROUPS["app"]["names"])}
    bounds = {g: spec["bounds"] for g, spec in GROUPS.items() if "bounds" in spec}
    per_user: dict = {}
    for k in range(n):
        procs, user, bsld, wait = outcomes["procs"][k], outcomes["user"][k], outcomes["bsld"][k], outcomes["wait"][k] / 3600
        lost = math.fsum(outcomes["lost_" + c][k] for c in CAUSES) / 3600
        into = {"length": bisect.bisect_left(bounds["length"], outcomes["nominal"][k]), "asked": bisect.bisect_left(bounds["asked"], outcomes["walltime"][k]),
                "size": 0 if procs <= 1 else max(1, bisect.bisect_left(bounds["size"], procs / nodes)),
                "app": apps.get(kinds.get(outcomes["id"][k], "other"), apps["other"]), "user": bisect.bisect_left(bounds["user"], rank[user])}
        for g, i in into.items():
            c = sums[g][i]
            c[0] += 1
            c[1] += bsld
            c[2] += wait
            c[3] += lost
        u = per_user.setdefault(user, [0, 0.0])
        u[0] += 1
        u[1] += bsld
    waits = sorted(outcomes["wait"])
    # Where the time of an average job went, in hours; "run" is what it would have taken undisturbed.
    spent = {c: math.fsum(x / held for x, held in zip(outcomes["lost_" + c], outcomes["nodes"]) if held) / 3600 / max(1, n) for c in CAUSES}
    whole, waited = math.fsum(outcomes["turnaround"]) / 3600 / max(1, n), math.fsum(waits) / 3600 / max(1, n)
    return {"wait95_h": waits[min(n - 1, int(0.95 * n))] / 3600 if n else 0.0,
            "turnaround_h": whole,
            # A job shorter than 10 s counts as one of 10 s, as in bounded slowdown; 1 is a job that nothing held up.
            "delay": math.fsum((t + max(0.0, 10.0 - r)) / max(r, 10.0) for t, r in zip(outcomes["turnaround"], outcomes["nominal"])) / max(1, n),
            "time": {k: round(v, 6) for k, v in {"wait": waited, "run": whole - waited - math.fsum(spent.values()), **spent}.items()},
            "unfair": 100 * gini([s / c for c, s in per_user.values()]),
            "parts": {g: [[c[0], *(round(x, 4) for x in c[1:])] for c in rows] for g, rows in sums.items()},
            "causes": {c: round(math.fsum(outcomes["lost_" + c]) / 3600, 4) for c in CAUSES}}


def gini(values: list[float]) -> float:
    """How unequal they are: 0 if all alike, towards 1 if one has everything."""
    # fsum, as sum() rounds differently from Python 3.12 on and a result is kept for good.
    v, total = sorted(values), math.fsum(values)
    n = len(v)
    return math.fsum((2 * i - n - 1) * x for i, x in enumerate(v, start=1)) / (n * total) if n and total else 0.0


def side_by_side(mine: dict[str, list], reference: dict[str, list]) -> dict:
    """The same jobs under both: how many waited less or longer, by more than a minute, and
    how many users were better or worse off on average."""
    other = dict(zip(reference["id"], reference["wait"]))
    less = more = 0
    saved = added = 0.0
    users: dict = {}
    for i, u, w in zip(mine["id"], mine["user"], mine["wait"]):
        if i not in other:
            continue
        d = (w - other[i]) / 3600
        if d < -1 / 60:
            less, saved = less + 1, saved - d
        elif d > 1 / 60:
            more, added = more + 1, added + d
        e = users.setdefault(u, [0, 0.0])
        e[0] += 1
        e[1] += d
    means = [s / c for c, s in users.values()]
    return {"jobs": len(mine["id"]), "less": less, "more": more, "saved_h": round(saved, 4), "added_h": round(added, 4),
            "users": len(means), "users_better": sum(m < -1 / 60 for m in means), "users_worse": sum(m > 1 / 60 for m in means)}


# ── Taking a comparison apart ───────────────────────────────────────────────

def _log_mean(a: float, b: float) -> float:
    return a if a == b else (a - b) / math.log(a / b)


def shares(mine: list[float], reference: list[float]) -> list[float]:
    """The parts of log(sum(mine) / sum(reference)). They add up to it exactly."""
    whole = _log_mean(sum(mine), sum(reference))
    return [_log_mean(a, b) / whole * math.log(a / b) if a > 0 and b > 0 else 0.0 for a, b in zip(mine, reference)]


def explain(board, scheduler: str, scenario: str | None = None) -> dict:
    """Why `scheduler` did better or worse than the board's reference, on one scenario or
    (None) on all of them together. The entry "words" says it in a few sentences."""
    reference = board.reference
    if scheduler not in board.schedulers or scheduler == reference:
        raise ValueError(f"choose a scheduler other than the reference {reference}: {', '.join(s for s in board.schedulers if s != reference)}")
    if scenario is not None and scenario not in board.scenarios:
        raise ValueError(f"'{scenario}' is not in this comparison")
    where = [scenario] if scenario else board.scenarios
    index = {(m["scheduler"], m["scenario"], m["seed"]): m for m in board.matches}
    pairs = {s: [(index[scheduler, w, s], index[reference, w, s]) for w in where] for s in board.seeds
             if all((x, w, s) in index and "parts" in index[x, w, s] for x in (scheduler, reference) for w in where)}
    if not pairs:
        raise ValueError("this comparison was made before CQLab kept what an explanation needs: run it again")
    name = scenario or ("all" if len(board.scenarios) > 1 else board.scenarios[0])
    row = {k: next(r for r in board.table(k) if r["scheduler"] == scheduler and r["scenario"] == name) for k in ("slowdown", "lost_node_h", "wait_h", "unfair")}

    total = [sum(math.log(a["slowdown"] / b["slowdown"]) for a, b in ms) / len(ms) for ms in pairs.values()]
    mean = sum(total) / len(total)
    scale = 100 * (math.expm1(mean) / mean if mean else 1.0)             # from logarithms to points of the change shown
    groups: dict = {}
    for g, spec in GROUPS.items():
        rows = []
        for i, label in enumerate(spec["names"]):
            points, waits, n_all, n_class, w_mine, w_ref = [], [], 0, 0, 0.0, 0.0
            for ms in pairs.values():
                points.append(sum(shares([c[1] for c in a["parts"][g]], [c[1] for c in b["parts"][g]])[i] for a, b in ms) / len(ms))
                na, nb = sum(a["parts"][g][i][0] for a, _ in ms), sum(b["parts"][g][i][0] for _, b in ms)
                wa, wb = sum(a["parts"][g][i][2] for a, _ in ms), sum(b["parts"][g][i][2] for _, b in ms)
                n_all += sum(c[0] for a, _ in ms for c in a["parts"][g])
                n_class, w_mine, w_ref = n_class + na, w_mine + wa, w_ref + wb
                if na and nb:
                    waits.append(wa / na - wb / nb)
            if not n_class:
                continue
            p, w = paired(points), paired(waits)
            rows.append({"class": i, "name": label, "jobs": n_class / n_all,
                         "points": scale * p["mean"], "low": None if p["low"] is None else scale * p["low"], "high": None if p["high"] is None else scale * p["high"],
                         "wait_ref": w_ref / n_class, "wait": w_mine / n_class, "wait_change": w["mean"], "wait_low": w["low"], "wait_high": w["high"], "p": w["p"]})
        groups[g] = {"title": spec["title"], "rows": rows}
    tested = [r for g in groups.values() for r in g["rows"]]
    for r, p in zip(tested, holm([r["p"] for r in tested])):
        r["clear"] = p is not None and p < 0.05

    every = [m for ms in pairs.values() for m in ms]
    both = [a["against"] for a, _ in every if a.get("against")]
    jobs = {k: sum(b[k] for b in both) for k in both[0]} if both else None
    causes = {c: {"name": label, "reference": sum(b["causes"][c] for _, b in every) / len(every), "mine": sum(a["causes"][c] for a, _ in every) / len(every)}
              for c, label in CAUSES.items()}
    out = {"scheduler": scheduler, "reference": reference, "scenario": name, "seeds": len(pairs), "change": row["slowdown"], "lost": row["lost_node_h"], "wait": row["wait_h"], "unfair": row["unfair"],
           "groups": groups, "jobs": jobs, "causes": causes}
    out["words"] = _words(out)
    return out


def _time(hours: float) -> str:
    h = abs(hours)
    return f"{h * 3600:.0f} s" if h < 1 / 60 else f"{h * 60:.0f} min" if h < 1 else f"{h:.1f} h"


def _words(e: dict) -> list[str]:
    who, ref, c = e["scheduler"], e["reference"], e["change"]
    better = c["change"] < 0
    out = [f"{who} {'cut' if better else 'raised'} slowdown by {abs(100 * c['change']):.0f}% against {ref}"
           + ("." if c["clear"] else ", but that is not clear. What follows describes these matches, not a rule.")]
    rows = e["groups"]["length"]["rows"]
    whole, so_far, jobs = sum(r["points"] for r in rows), 0.0, 0.0
    if abs(whole) >= 3:
        for k, r in enumerate(rows):                                     # the shortest jobs that make up most of it
            so_far, jobs = so_far + r["points"], jobs + r["jobs"]
            if so_far / whole >= 0.75 and k < len(rows) - 1:
                top = ("a minute", "10 minutes", "an hour", "6 hours")[r["class"]]
                out.append(f"{'All' if so_far / whole > 0.995 else f'{100 * so_far / whole:.0f}%'} of that came from jobs that run up to {top}, which are {100 * jobs:.0f}% of all jobs.")
                break
    w = e["wait"]
    out.append(f"The average wait changed by {100 * w['change']:+.0f}%".replace("-", "−") + ("." if w["clear"] else ", which is not clear."))
    sure = [(r, GROUPS[g]["words"][r["class"]]) for g, group in e["groups"].items() for r in group["rows"] if r["clear"] and abs(r["wait_change"]) > 1 / 60]
    gain = min((x for x in sure if x[0]["wait_change"] < 0), key=lambda x: x[0]["wait_change"], default=None)
    paid = max((x for x in sure if x[0]["wait_change"] > 0), key=lambda x: x[0]["wait_change"], default=None)
    said = lambda x: f"{_time(x[0]['wait'])} instead of {_time(x[0]['wait_ref'])}"
    if gain:
        out.append(f"Jobs {gain[1]} gained the most time: they waited {said(gain)}.")
    out.append(f"Jobs {paid[1]} paid for it: they waited {said(paid)}." if paid else "No kind of job clearly waited longer.")
    j = e["jobs"]
    if j and j["jobs"]:
        pct = lambda a, b: f"{100 * a / b:.0f}%"
        out.append(f"{pct(j['less'], j['jobs'])} of the jobs waited less" + (f" ({_time(j['saved_h'] / j['less'])} on average)" if j["less"] else "")
                   + f", {pct(j['more'], j['jobs'])} longer" + (f" ({_time(j['added_h'] / j['more'])})" if j["more"] else "")
                   + f". {pct(j['users_better'], j['users'])} of the users were better off, {pct(j['users_worse'], j['users'])} worse.")
    u = e["unfair"]
    if u["clear"]:
        less = u["change"] < 0
        out.append(f"Users were served {'more' if less else 'less'} evenly: the Gini index of their slowdowns went {'down' if less else 'up'} by {abs(u['change']):.1f}"
                   + (f", to {u['mean']:.0f}." if u["mean"] is not None else "."))
    if e["lost"]["clear"]:
        most = max(e["causes"].values(), key=lambda x: abs(x["mine"] - x["reference"]))
        less = e["lost"]["change"] < 0
        out.append(f"It also lost {abs(e['lost']['change']):,.0f} {'fewer' if less else 'more'} node-hours a match, mostly through: {most['name'].lower()}.")
    return out


def text(e: dict, group: str = "length") -> str:
    """The explanation for a terminal."""
    g = e["groups"][group]
    out = [*e["words"], "", f"{g['title']:<34}{'of jobs':>8}{'part of change':>16}{'waited':>10}{'under ' + e['reference']:>{max(10, len(e['reference']) + 9)}}"]
    for r in g["rows"]:
        out.append(f"  {r['name']:<32}{100 * r['jobs']:>7.0f}%{r['points']:>+14.1f} %{_time(r['wait']):>10}{_time(r['wait_ref']):>{max(10, len(e['reference']) + 9)}}{'  *' if r['clear'] else ''}")
    out.append("* the wait clearly changed, counting every kind of job looked at")
    return "\n".join(out)
