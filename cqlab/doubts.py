"""Would a result stand if our numbers were wrong?

Much of a generated machine and of its jobs is assumed or fitted, and nobody has compared the model with a
real machine. So the same experiment is played again with one assumption at a time half and twice as large,
and once with all of them at random, and each time the question is the same: who is better, and by how much?

  board = compare(["fcfs", "least_area"], "network_heavy", 12)
  said = doubts.check(board)                     # plays, and keeps it with the board
  print(doubts.text(said))

What it can show is that a conclusion does not hang on a number. Not that the model has the right parts.
"""

from __future__ import annotations

import math
import random
from dataclasses import replace

from . import own, scenarios
from .matches import METRICS, Board, _alone, play_all
from .stats import holm, paired
from .version import __version__

MOST = 20                # trials of the experiment that are played again, at most
# key: (what is assumed, how it is said where it is (lower, higher), what it rests on)
ASSUMED: dict[str, tuple[str, tuple, str]] = {
    "load": ("Work offered", ("15% less", "15% more"), "Higher than on most real machines, on purpose: an empty one shows no scheduling"),
    "campaign": ("How bunched jobs come", ("half", "twice"), "Fitted to three real traces; within an hour real ones are a little more bunched"),
    "size_scale": ("Size of jobs", ("half", "twice"), "Fitted to three real traces, with larger jobs on larger machines"),
    "estimate": ("Time asked for beyond need", ("half", "twice"), "Fitted to three real traces"),
    "mix": ("Mix of applications", ("", "all kinds alike"), "Assumed: no public trace says it"),
    "vary_run": ("Run time from job to job", ("", "±30% more"), "Runs of one program differ by 3 to 11%"),
    "react": ("Users waiting for a result", ("", "35% of submissions"), "Nobody waits, unless the rules of the match say so; on real machines about 35% do"),
    "network": ("Network bandwidth", ("half", "twice"), "Published for most real machines, assumed for the invented ones"),
    "files": ("File system bandwidth", ("half", "twice"), "Published for most real machines, assumed for the invented ones"),
    "bursts": ("Bursts of traffic", ("half", "twice"), "Assumed"),
    "nodes": ("Differences between nodes", ("half", "twice"), "Assumed: 2% between nodes, and one in a hundred slower"),
    "power_scale": ("Power of jobs", ("half", "twice"), "Fitted to one real machine"),
    "mtbf_hours": ("Time between failures", ("half", "twice"), "Assumed"),
    "adaptive": ("Detours in a dragonfly", ("", "around busy links"), "Assumed: evenly through all other groups. Real routing lies between that and always finding the least busy links"),
    "everything": ("All of these at random", ("", "half to twice"), "Every trial draws each of them anew"),
}


def _scaled(there: dict, given: dict, key: str, times: float) -> float:
    """What a number of the scenario comes to, kept within what it may be."""
    low, high, _ = scenarios.NUMBERS[key]
    return float(f"{min(high, max(low, given.get(key, there[key]) * times)):.4g}")


def _changed(s: scenarios.Scenario, key: str, up: bool, dice: random.Random | None = None) -> dict:
    """What has to be set on this scenario: {name in its brackets: value}; {} where it has no such thing.
    With `dice` by any factor from half to twice, as they fall."""
    given, there = dict(s.strength), scenarios.numbers(s)["numbers"]
    times = 2 ** dice.uniform(-1, 1) if dice else 2.0 if up else 0.5
    if key == "load":
        factor = 1.15 ** dice.uniform(-1, 1) if dice else 1.15 if up else 0.85
        return {} if s.recorded else {"load": float(f"{min(2, max(0.2, given.get('load', 1.0) * factor)):.4g}")}
    if key in ("network", "files"):                                        # twice the bandwidth is half the traffic
        low, high, _ = scenarios.STRENGTH[key]
        return {key: float(f"{min(high, max(low, given.get(key, 1.0) / times)):.4g}")}
    if key == "vary_run":
        return {key: float(f"{min(1.0, given.get(key, 0.0) + (0.3 * dice.random() if dice else 0.3)):.4g}")}
    if key == "mix":
        if s.recorded:
            return {}
        return {k: float(f"{given.get(k, there[k]) * 2 ** dice.uniform(-1, 1):.4g}") for k in own.MIX if given.get(k, there[k])} if dice else dict.fromkeys(own.MIX, 1.0)
    if key == "adaptive":
        return {} if key not in there else {key: float(f"{dice.random():.4g}") if dice else 1.0}
    names = {"bursts": ("bursts", "file_bursts"), "nodes": ("spread", "slow_fraction")}.get(key, (key,))
    if key == "power_scale" and not (given.get("cap", there["cap"]) or set(scenarios.numbers(s)["sets"]) & {"power_scale", "supply_c", "wave_c"}):
        return {}                                                          # nothing here gets too hot, or draws too much
    return {k: _scaled(there, given, k, times) for k in names if there.get(k) or given.get(k)}


def _renamed(s: scenarios.Scenario, changes: dict) -> scenarios.Scenario | None:
    """The scenario with these set as well; None if that changes nothing, or cannot be."""
    plain = scenarios.read_strength(s.name)[0]
    merged = {**dict(s.strength), **changes}
    usual = {**dict.fromkeys(scenarios.STRENGTH, 1), **dict.fromkeys(scenarios.VARY, 0), **dict.fromkeys(scenarios.NUMBERS)}
    try:
        new = scenarios.get(plain + scenarios.say_strength(tuple((k, merged[k]) for k in usual if k in merged)))
    except ValueError:
        return None
    return None if new.name == s.name else new


def plan(places: list[str], seeds: list[int], react=False) -> list[dict]:
    """What will be played: [{"key", "up", "where": {scenario: {seed: name}}}]. Scenarios that an
    assumption does not touch are left out of "where"; their matches stay what they were."""
    out = []
    for key, (_, (lower, _higher), _) in ASSUMED.items():
        for up in ([False, True] if lower else [True]):
            where: dict[str, dict] = {}
            for p in places:
                s = scenarios.get(p)
                if not s.generated:
                    raise ValueError(f"{s.name} comes from a config file: CQLab does not know what is assumed in it")
                if key == "react":
                    if not react and not (s.recorded and not own.load(scenarios.read_strength(s.name)[0].split("/")[1]).get("follow")):
                        where[p] = dict.fromkeys(seeds, s.name)
                    continue
                for seed in seeds:
                    dice = random.Random(f"doubts/{s.name}/{seed}") if key == "everything" else None
                    new = _renamed(s, _changed(s, key, up)) if dice is None else _at_random(s, dice)
                    if new is None:
                        break
                    where.setdefault(p, {})[seed] = new.name
            if where:
                out.append({"key": key, "up": up, "where": where})
    return out


def _at_random(s: scenarios.Scenario, dice: random.Random) -> scenarios.Scenario | None:
    changes: dict = {}
    for key in ASSUMED:
        if key not in ("react", "everything"):
            changes.update(_changed(s, key, True, dice))
    for _ in range(20):                                    # a cap that leaves no room, say: without what cannot be
        new = _renamed(s, changes)
        if new or not changes:
            return new
        changes.popitem()
    return None


def check(board: Board, who: list | None = None, trials: int = MOST, workers: int | None = None, on_result=None, stop=None, on_made=None, on_row=None) -> dict:
    """Play it, and keep what came out as board.doubts; returns weigh(board).

    who       schedulers to play beside the reference: names from the board, or where those are functions or
              files, the things themselves. Default: everybody but the machines an upgrade is measured by
    trials    how many of the experiment's trials, the first, are played again
    on_row(doubts)   is called whenever one more change has been played"""
    from .schedulers import resolve
    asked = board.made_with.get("upgrade")
    names = [w for w in board.schedulers if w != board.reference and (not asked or w in asked)]
    agents = {}
    for w in [board.reference, *(who if who is not None else names)]:
        try:
            agent = resolve(w)
        except ValueError:
            raise ValueError(f"'{w}' is a function or a file: give the schedulers themselves, check(board, who=[...])") from None
        if agent.name not in board.schedulers:
            raise ValueError(f"{agent.name} did not take part")
        agents[agent.name] = agent
    if len(agents) < 2:
        raise ValueError("there is nothing to doubt with one scheduler alone")
    if not board.repeatable:
        raise ValueError("this result was made by a CQLab whose matches cannot be repeated any more: run the experiment again first")
    seeds, rules = board.seeds[:max(2, trials)], board.as_played()
    steps = plan(board.scenarios, seeds, rules.react)
    again = board.made_with.get("cqlab") != __version__           # then also as it was: never beside another version's numbers
    tasks, of = [], []
    for k, step in enumerate([{"where": {p: dict.fromkeys(seeds, p) for p in board.scenarios}}] * again + steps, start=0 if again else 1):
        how = replace(rules, react="35%") if step.get("key") == "react" else rules
        for p, names_by_seed in step["where"].items():
            for seed, name in names_by_seed.items():
                for agent in agents.values():
                    tasks.append((agent, name, seed, how))
                    of.append((k, p))
    kept: list[dict[tuple, dict]] = [{} for _ in range(len(steps) + 1)]
    left = [0] * (len(steps) + 1)
    for k, _ in of:
        left[k] += 1
    if not again:
        kept[0] = {(m["scheduler"], m["scenario"], m["seed"]): _short(m) for m in board.matches if m["scheduler"] in agents and m["seed"] in seeds}
    done: list[int] = []

    def made_so_far() -> dict:
        first = list(kept[0].values())
        out = []
        for k in sorted(done):
            step = steps[k - 1]
            rest = [m for m in first if m["scenario"] not in step["where"]]
            out.append({"key": step["key"], "up": step["up"], "where": {p: sorted(set(n.values())) if step["key"] != "everything" else [] for p, n in step["where"].items()},
                        "matches": list(kept[k].values()) + rest})
        return {"cqlab": __version__, "reference": board.reference, "schedulers": list(agents), "seeds": seeds, "as_it_is": first, "rows": out, "planned": len(steps)}

    def each(i, m):
        k, p = of[i]
        kept[k][m["scheduler"], p, m["seed"]] = {**_short(m), "scenario": p}
        left[k] -= 1
        if not left[k] and k:
            done.append(k)
        if not left[k] and not left[0] and done and on_row:
            on_row(made_so_far())
    play_all(tasks, workers, on_result, stop, on_made, _alone, each)
    if not done or left[0]:
        raise ValueError("stopped before the first change was complete")
    board.doubts = made_so_far()
    return weigh(board)


def _short(m: dict) -> dict:
    return {k: m[k] for k in ("scheduler", "scenario", "seed", *METRICS) if k in m}


def weigh(board: Board, reference: str | None = None, metrics=None) -> dict:
    """What check() found, in numbers: for every measure, scenario ("all" for all together) and scheduler

      was       the change from the reference as it is: change, low, high, sure (zero is outside the interval), and
                clear as the result itself has it, with all its trials and all its comparisons counted
      rows      the same for each assumption that was changed, with
                holds    1: still better (or still worse) and sure, 0: still, but not sure, -1: the other way round
                moved    2: the change differs clearly from what it was, counting all that were looked at (Holm); 1: it
                         seems to (5% level, so one in twenty does by chance); 0: these trials do not show it
                p        of that difference, not corrected
      best      who does best in each of them
      shows     how far a change has to move the result before these trials show it: [better than, worse than],
                halfway sure. What does not show may still be there: a gain that halves goes unseen almost always
                with 12 trials (docs/STATISTICS.md)"""
    d = board.doubts
    if not d or not d.get("rows"):
        raise ValueError("nobody has checked yet whether this holds")
    who = reference or d["reference"]
    if who not in d["schedulers"]:
        raise ValueError(f"{who} was not played again")
    part = lambda matches: Board(who, d["schedulers"], board.scenarios, d["seeds"], board.rules, matches)
    said = replace(board, reference=who)                       # with all its trials and schedulers: what its own table calls clear
    whole, parts, out = part(d["as_it_is"]), [part(r["matches"]) for r in d["rows"]], {}
    for metric in metrics or METRICS:
        base = whole.table(metric)
        tables = [p.table(metric) for p in parts]
        if not base or not all(tables):
            continue
        clear = {(r["scheduler"], r["scenario"]): r["clear"] for r in said.table(metric)}
        ratio = METRICS[metric][2] == "ratio"
        plain = (lambda x: math.log1p(x)) if ratio else (lambda x: x)
        at = [{(r["scheduler"], r["scenario"]): r for r in t} for t in tables]
        found: dict = {}
        for r in base:
            if r["scheduler"] == who:
                continue
            key = (r["scheduler"], r["scenario"])
            rows = [t.get(key) for t in at]
            moves = [paired([plain(a) - plain(b) for a, b in zip(x["each"], r["each"])]) if x and len(x["each"]) == len(r["each"]) else None for x in rows]
            ps = [m and m["p"] for m in moves]
            wide = sorted((m["high"] - m["low"]) / 2 for m in moves if m and m["low"] is not None and m["high"] > m["low"])
            back = math.expm1 if ratio else (lambda x: x)
            middle = plain(r["change"])
            found.setdefault(r["scenario"], {})[r["scheduler"]] = {
                "was": {**_brief(r), "clear": bool(clear.get(key))}, "rows": [None if x is None else {**_brief(x), "holds": _holds(r, x), "p": p, "moved": 0 if p is None else 2 if strict < 0.05 else int(p < 0.05)}
                                                                                                                                  for x, p, strict in zip(rows, ps, holm(ps))],
                "shows": [back(middle - wide[3 * len(wide) // 4]), back(middle + wide[3 * len(wide) // 4])] if wide else None}
        best = {}
        for where in found:
            rank = lambda t: min([(r["change"], s) for (s, w), r in t.items() if w == where and s != who], default=(0, None))
            first = {(r["scheduler"], r["scenario"]): r for r in base}
            best[where] = [s if c < 0 else who for c, s in (rank(first), *(rank(t) for t in at))]
        out[metric] = {"places": found, "best": best}
    return {"reference": who, "schedulers": d["schedulers"], "scenarios": board.scenarios, "trials": len(d["seeds"]), "planned": d.get("planned", len(d["rows"])), "measures": out,
            "rows": [{"key": r["key"], "up": r["up"], "where": r["where"], "name": ASSUMED[r["key"]][0], "to": ASSUMED[r["key"]][1][1 if r["up"] else 0], "rests_on": ASSUMED[r["key"]][2]} for r in d["rows"] if r["key"] in ASSUMED]}


def _brief(r: dict) -> dict:
    return {"change": r["change"], "low": r["change_low"], "high": r["change_high"], "sure": r["change_low"] is not None and (r["change_low"] > 0 or r["change_high"] < 0)}


def _holds(was: dict, now: dict) -> int:
    if was["change"] * now["change"] <= 0:
        return -1 if was["change"] else 0
    return 1 if _brief(now)["sure"] else 0


def verdict(said: dict, scheduler: str, metric: str = "slowdown", where: str | None = None) -> dict:
    """Counts for one scheduler: {"of", "holds", "open", "turns": [row numbers], "least", "most"}."""
    place = where or ("all" if len(said["scenarios"]) > 1 else said["scenarios"][0])
    it = said["measures"][metric]["places"][place][scheduler]
    rows = [(k, r) for k, r in enumerate(it["rows"]) if r]
    order = sorted(rows, key=lambda x: x[1]["change"])
    return {"of": len(rows), "holds": sum(r["holds"] == 1 for _, r in rows), "open": [k for k, r in rows if r["holds"] == 0], "turns": [k for k, r in rows if r["holds"] == -1],
            "least": order[-1][0], "most": order[0][0], "was": it["was"], "moved": [k for k, r in rows if r["moved"] == 2], "perhaps": [k for k, r in rows if r["moved"] == 1], "shows": it["shows"]}


def text(said: dict, metric: str = "slowdown", where: str | None = None) -> str:
    place = where or ("all" if len(said["scenarios"]) > 1 else said["scenarios"][0])
    ratio = METRICS[metric][2] == "ratio"
    f = (lambda x: f"{100 * x:+.0f}%") if ratio else (lambda x: f"{x:+.1f}")
    others = [s for s in said["schedulers"] if s != said["reference"]]
    if metric not in said["measures"] or place not in said["measures"][metric]["places"]:
        return f"{METRICS[metric][0]}: not measured here"
    it = said["measures"][metric]["places"][place]
    width = max(len(f"{r['name']}: {r['to']}") for r in said["rows"]) + 2
    out = [f"Does it hold? {METRICS[metric][0].split(':')[0]}, change from {said['reference']}, over {said['trials']} trials" + (", all scenarios together." if place == "all" else f", {place}."),
           "One assumption changed at a time. ~ zero lies in the interval, ! the other way round.", "", " " * (width + 2) + "".join(f"{s:>{max(26, len(s) + 2)}}" for s in others)]

    def cells(pick):
        line = ""
        for s in others:
            r = pick(it[s]) if s in it else None
            cell = "-"
            if r is not None:
                span = "" if r["low"] is None else f" [{f(r['low'])}, {f(r['high'])}]"
                cell = f(r["change"]) + span + {1: "", 0: " ~", -1: " !"}[r.get("holds", 1)]
            line += f"{cell:>{max(26, len(s) + 2)}}"
        return line
    out.append(f"  {'as it is':<{width}}" + cells(lambda x: x["was"]))
    for k, r in enumerate(said["rows"]):
        out.append(f"  {r['name'] + ': ' + r['to']:<{width}}" + cells(lambda x: x["rows"][k]))
    for s in others:
        if s in it:
            v = verdict(said, s, metric, place)
            side = "lower" if v["was"]["change"] < 0 else "higher"
            out.append(f"\n{s}: {'' if v['was']['clear'] else 'not clear as it is; '}stays {side} under {v['of'] - len(v['turns'])} of {v['of']} changes, with zero outside the interval under {v['holds']}."
                       + (f" With {said['trials']} trials a shift shows from about {f(v['shows'][0])} or {f(v['shows'][1])} on; smaller ones may be there unseen." if v["shows"] else ""))
            for label, which in (("differs clearly", v["moved"]), ("seems to differ", v["perhaps"])):
                if which:
                    out.append(f"  {label}: " + "; ".join(f"{said['rows'][k]['name']}: {said['rows'][k]['to']}" for k in which))
    return "\n".join(out)
