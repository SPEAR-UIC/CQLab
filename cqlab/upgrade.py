"""Another machine for the same jobs: what is an upgrade worth?

Behind a scheduler, in braces, stands what is different about its machine:

  compare(["fcfs", "fcfs {nodes=+20%}", "fcfs {network=+100%}", "least_area"], "network_heavy", 24)

Everything is a change from the scenario's own machine, which keeps its jobs: they are
those of the machine as it was. Only the part named is different. Prices are not known
here, and neither is what users would do with a faster machine: send more.

What is compared has to mean the same on every machine:
- The jobs counted are those the trace sends after the warm-up, whoever started them.
- Time to result (turnaround_h) and delay are measured in hours and against the
  undisturbed run time. Bounded slowdown is not: it divides by how long a job ran here,
  so a machine that runs jobs slower can look better.
"""

from __future__ import annotations

import json
import math
import random
import re

from . import synthetic

# What can be different: (lowest, highest change, unit, what it is). In percent of what is there.
PARTS: dict[str, tuple[float, float, str, str]] = {
    "nodes": (0, 400, "%", "nodes of the same kinds, in racks and network groups of their own"),
    "speed": (-80, 400, "%", "how fast the nodes compute; network and file system stay as they are"),
    "network": (-95, 1900, "%", "bandwidth between network groups"),
    "files": (-95, 1900, "%", "bandwidth of the file system"),
    "slow_nodes": (-100, 0, "%", "share of nodes that are much slower than the rest"),
    "coolant": (-40, 40, "C", "temperature of the coolant"),
    "power_cap": (-50, 400, "%", "power the site allows, where a scenario has a cap"),
    "failures": (-100, 900, "%", "how often nodes fail, where they do"),
}
BRACES = re.compile(r"^([^{}]*?)\s*\{([^{}]*)\}\s*([^{}]*)$", re.S)
NUMBER = re.compile(r"^[+-]?(\d+(\.\d*)?|\.\d+)$")


def read(text: str) -> tuple[str, dict]:
    """"sjf {nodes=+20% network=+100%}" -> ("sjf", {"nodes": 20.0, "network": 100.0})"""
    m = BRACES.match(text) if "{" in text and len(text) <= 1000 else None
    if not m:
        return text, {}
    out: dict[str, float] = {}
    for part in re.split(r"[\s,]+", m.group(2).strip()) if m.group(2).strip() else []:
        key, _, value = part.partition("=")
        if key not in PARTS:
            raise ValueError(f"unknown part of a machine '{key}'; there are: {', '.join(PARTS)}")
        low, high, unit, what = PARTS[key]
        number = value[:-1] if value.endswith(unit) else ""
        if key in out or not NUMBER.match(number) or not low <= float(number) <= high:
            raise ValueError(f"cannot read '{part}': write {key}={'+20%' if unit == '%' and high > 0 else '-50%' if unit == '%' else '-5C'}, once, "
                             f"from {low:+g}{unit} to {high:+g}{unit} ({what})")
        out[key] = float(number)
    out = {k: out[k] for k in PARTS if out.get(k)}                     # in one order; no change is nothing
    return f"{m.group(1)} {m.group(3)}".strip(), out


def say(machine: dict) -> str:
    return " {" + " ".join(f"{k}={v:+g}{PARTS[k][2]}" for k, v in machine.items()) + "}" if machine else ""


# ── The machine ─────────────────────────────────────────────────────────────

def _merged(base, patch):
    """A JSON merge patch, as the engine applies system_overrides."""
    if not isinstance(patch, dict):
        return patch
    out = dict(base) if isinstance(base, dict) else {}
    for k, v in patch.items():
        if v is None:
            out.pop(k, None)
        else:
            out[k] = _merged(out.get(k), v)
    return out


def _signal(value, change, what: str):
    """A number, or hourly values: with `change` applied to each."""
    if isinstance(value, dict) and isinstance(value.get("values"), list):
        return {**value, "values": [change(x) for x in value["values"]]}
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        return change(value)
    raise ValueError(f"this scenario gives its {what} in a file; it cannot be changed here")


def _whole(config: dict, folder) -> dict:
    """The config with the machine written out in it, a copy to change."""
    base = config.get("system")
    if base is None and "system_path" in config:
        base = json.loads((folder / config["system_path"]).read_text(encoding="utf-8"))
    if not isinstance(base, dict):
        raise ValueError("this scenario does not describe a machine, so there is nothing to change")
    rest = {k: v for k, v in config.items() if k not in ("system_path", "system_overrides")}
    return json.loads(json.dumps({**rest, "system": _merged(base, config.get("system_overrides") or {})}))


def apply(config: dict, folder, machine: dict) -> tuple[dict, int]:
    """The engine's config with another machine, and how many processors it has more."""
    if not machine:
        return config, 0
    cfg = _whole(config, folder)
    system = cfg["system"]
    perf = system.get("performance")
    perf = system["performance"] = dict(perf) if isinstance(perf, dict) else {}
    times = {k: 1 + v / 100 for k, v in machine.items() if PARTS[k][2] == "%"}

    added = 0
    if "nodes" in machine:
        if not system.get("node_groups") or system.get("nodes"):
            raise ValueError("this machine is described node by node; more of them cannot be added here")
        more = []
        for g in system["node_groups"]:                               # behind the others, so that those stay what they were
            n = round(g.get("count", 0) * machine["nodes"] / 100)
            if n:
                more.append({**g, "name": f"{g.get('name', 'n')}_new", "count": n})
                added += n * g.get("procs", 1)
        if not more:
            raise ValueError(f"{machine['nodes']:g}% of this machine is less than one node")
        system["node_groups"] = system["node_groups"] + more
        net = perf.get("network") or {}
        if net.get("grid"):                                           # the new groups need a place in it
            groups = sum(math.ceil(g["count"] / (g.get("nodes_per_network_group") or g["count"])) for g in system["node_groups"])
            if groups > math.prod(net["grid"]):
                grid, before = synthetic.grown(net.get("topology", ""), groups), len(net["grid"])
                perf["network"] = {**net, "grid": grid, "taper": net.get("taper", 1.0) * (len(grid) / before if len(grid) != before else 1)}
                if len(grid) != before:                               # a hypercube of one more dimension, with links like those it had
                    perf["network"]["faces"] = [1] * len(grid)
    if "speed" in machine:
        speeds = perf["node_speed"] = dict(perf.get("node_speed") or {})
        speeds["mean"] = speeds.get("mean", 1.0) * times["speed"]
    if "slow_nodes" in machine and (perf.get("node_speed") or {}).get("slow_fraction"):
        perf["node_speed"] = {**perf["node_speed"], "slow_fraction": perf["node_speed"]["slow_fraction"] * times["slow_nodes"]}
    if "network" in machine and perf.get("network"):
        perf["network"] = {**perf["network"], "taper": perf["network"].get("taper", 1.0) * times["network"]}
        for g in system.get("node_groups", []):
            if "taper" in g:
                g["taper"] *= times["network"]
    if "files" in machine and perf.get("file_system"):
        perf["file_system"] = {**perf["file_system"], "gbs": perf["file_system"]["gbs"] * times["files"]}
    if "coolant" in machine and perf.get("thermal"):
        perf["thermal"] = {**perf["thermal"], "supply_c": _signal(perf["thermal"].get("supply_c", 25.0), lambda x: x + machine["coolant"], "coolant temperature")}
    if "power_cap" in machine and (system.get("power") or {}).get("cap_watts"):
        system["power"] = {**system["power"], "cap_watts": _signal(system["power"]["cap_watts"], lambda x: x * times["power_cap"], "power cap")}
    if "failures" in machine and isinstance((cfg.get("node_events") or {}).get("failures"), dict):
        failures = dict(cfg["node_events"]["failures"])
        if times["failures"] <= 0:
            cfg["node_events"] = {k: v for k, v in cfg["node_events"].items() if k != "failures"}
            if not cfg["node_events"]:
                del cfg["node_events"]
        else:
            failures["mtbf_hours"] /= times["failures"]
            cfg["node_events"] = {**cfg["node_events"], "failures": failures}
    if not perf:
        del system["performance"]
    cap, idle = _lowest((system.get("power") or {}).get("cap_watts")), _idle(system)
    if ("nodes" in machine or "power_cap" in machine) and cap and idle >= 0.98 * cap:
        raise ValueError(f"{say(machine).strip()}: this machine would draw {idle / 1000:,.0f} kW with nothing running, and the site allows {cap / 1000:,.0f} kW. "
                         f"{'Raise the cap with it, as in {nodes=+50% power_cap=+50%}' if 'nodes' in machine else 'Lower the cap less'}")
    return cfg, added


def _lowest(cap) -> float:
    values = cap.get("values") if isinstance(cap, dict) else [cap]
    return min(values) if values and all(isinstance(x, (int, float)) for x in values) else 0.0


def _idle(system: dict) -> float:
    """What the machine draws with no jobs, W."""
    power = system.get("power") or {}
    return power.get("pue", 1.0) * sum(g.get("count", 0) * g.get("idle_watts", power.get("idle_watts", 0.0)) for g in system.get("node_groups", []))


def touches(config: dict, folder, part: str) -> bool:
    """Whether a scenario has what this part changes: not all have a power cap, or failures."""
    low, high = PARTS[part][:2]
    try:
        whole = _whole(config, folder)
        if part == "nodes":                                            # too many of them may be refused, a few are not
            return bool(whole["system"].get("node_groups")) and not whole["system"].get("nodes")
        return apply(config, folder, {part: float(high if high > 0 else low)})[0] != whole
    except ValueError:
        return False


# ── What it is worth, in nodes ──────────────────────────────────────────────

LADDER = (5, 10, 20, 40, 75, 150)      # finer steps than these gain little
FIT = 0.15                              # jobs come in powers of two and fit some numbers of nodes better: an
                                        # error that more seeds do not remove (docs: README, "in nodes")


def larger(reference: str, percent: float, capped: bool) -> str:
    """The reference on a machine that is so much larger, with the power for it."""
    return reference + say({"nodes": float(percent), **({"power_cap": float(percent)} if capped else {})})


def _falling(values: list[float]) -> list[float]:
    """The nearest sequence that never rises (pool adjacent violators): more nodes do not make things slower,
    a matter of luck aside."""
    blocks: list[list[float]] = []
    for v in values:
        blocks.append([v, 1])
        while len(blocks) > 1 and blocks[-2][0] < blocks[-1][0]:
            (a, n), (b, m) = blocks[-2], blocks[-1]
            blocks[-2:] = [[(a * n + b * m) / (n + m), n + m]]
    return [v for v, n in blocks for _ in range(int(n))]


def _invert(steps: list[float], gains: list[float], gain: float) -> float:
    """How many percent more nodes give `gain` (a logarithm, below 0 for better); inf beyond the last step."""
    if gain >= 0:
        return 0.0
    for (x0, g0), (x1, g1) in zip(zip(steps, gains), zip(steps[1:], gains[1:])):
        if gain >= g1:
            return x0 + (x1 - x0) * (gain - g0) / (g1 - g0) if g1 != g0 else x0
    return math.inf


def worth(board, metric: str = "turnaround_h", ladder=None, only: list[str] | None = None) -> dict:
    """Each scheduler and machine of the comparison in percent of more nodes: as much as that
    would do for the reference. The board needs the reference on larger machines, see larger().
    {"ladder": [...], "worth": {name: {"nodes", "low", "high"}}}; None is more than the largest.
    95% intervals from drawing the seeds again 2,000 times, and FIT on top of that."""
    from .matches import METRICS
    index = {(m["scheduler"], m["scenario"], m["seed"]): m.get(metric) for m in board.matches}
    floor = METRICS[metric][3]
    # Larger machines with the power for them, or without where no scenario has a cap: one kind only.
    steps, capped = max((([x for x in sorted(ladder or LADDER) if larger(board.reference, x, capped) in board.schedulers], capped) for capped in (True, False)), key=lambda k: len(k[0]))
    rungs = [larger(board.reference, x, capped) for x in steps]
    if len(steps) < 2:
        raise ValueError("the comparison needs the reference with at least two numbers of nodes")
    gains: dict[str, list[float]] = {}
    for who in board.schedulers:
        rows = []
        for seed in board.seeds:
            pairs = [(index.get((who, w, seed)), index.get((board.reference, w, seed))) for w in board.scenarios]
            if any(a is None or b is None or a + floor <= 0 or b + floor <= 0 for a, b in pairs):
                break
            rows.append(sum(math.log((a + floor) / (b + floor)) for a, b in pairs) / len(pairs))
        else:
            gains[who] = rows
    if any(r not in gains for r in rungs):
        raise ValueError("some matches with more nodes are missing")
    n, dice = len(board.seeds), random.Random(1)
    mean = lambda who, pick: math.fsum(gains[who][i] for i in pick) / len(pick)
    at = lambda who, pick: _invert([0.0, *map(float, steps)], _falling([0.0, *(mean(r, pick) for r in rungs)]), mean(who, pick))
    everyone = range(n)
    others = [w for w in (only or gains) if w in gains and w != board.reference and (only or w not in rungs)]
    draws = {w: [] for w in others}
    for _ in range(2000 if n > 1 else 0):
        pick = [int(dice.random() * n) for _ in range(n)]
        for w in others:
            draws[w].append(at(w, pick))
    out = {}
    for w in others:
        d = sorted(draws[w])
        clean = lambda x: None if math.isinf(x) else x
        out[w] = {"nodes": clean(at(w, everyone)), "low": clean(d[int(0.025 * len(d))] / (1 + FIT)) if d else None,
                  "high": clean(d[min(len(d) - 1, int(0.975 * len(d)))] * (1 + FIT)) if d else None}
    curve = _falling([0.0, *(mean(r, everyone) for r in rungs)])
    return {"metric": metric, "most": max(steps), "ladder": [{"nodes": x, "change": math.expm1(g)} for x, g in zip([0, *steps], curve)], "worth": out}


# ── A study: several upgrades at once ───────────────────────────────────────

SHOWN = ("turnaround_h", "delay", "wait_h", "wait95_h", "energy_mwh", "lost_node_h")


def contestants(reference: str, options: list[str], places, together: bool = True) -> tuple[list[str], list[str]]:
    """(everyone who has to play, those that were asked about). An option is a machine,
    "{nodes=+20%}", for the scheduler of today, or another scheduler, with or without one.
    `together` adds one more: all the machines' changes and the last other scheduler at once."""
    from . import scenarios
    from .schedulers import resolve
    today = resolve(reference)
    if getattr(today, "machine", None):
        raise ValueError("today's scheduler runs on today's machine: give it without braces")
    asked, all_parts, other = [], {}, None
    for option in options:
        agent = resolve(f"{today.name} {option.strip()}" if option.strip().startswith("{") else option)
        if agent.name == today.name:
            raise ValueError(f"'{option}' changes nothing")
        if agent.name not in asked:
            asked.append(agent.name)
        all_parts.update(agent.machine)
        if read(agent.name)[0] != today.name:
            other = read(agent.name)[0]
    if not asked:
        raise ValueError("choose at least one thing to change")
    if together and len(asked) > 1 and all_parts:
        everything = resolve((other or today.name) + say({k: all_parts[k] for k in PARTS if k in all_parts})).name
        if everything not in asked:
            asked.append(everything)
    capped = any(touches(*scenarios.config(p, 1)[:2], "power_cap") for p in places)
    rungs = [larger(today.name, x, capped) for x in LADDER]
    return [today.name, *dict.fromkeys(asked + rungs)], asked


def study(board, asked: list[str]) -> dict:
    """What each of them does, where the time of an average job goes, and what it is worth in nodes."""
    from .matches import Board
    who = [board.reference, *asked]
    part = Board(board.reference, who, board.scenarios, board.seeds, board.rules, [m for m in board.matches if m["scheduler"] in who])
    rows: dict[str, dict] = {w: {} for w in asked}
    for metric in SHOWN:
        for r in part.ranking(metric):
            if r["scheduler"] in rows:
                rows[r["scheduler"]][metric] = {"change": r["change"], "low": r["change_low"], "high": r["change_high"], "clear": r["clear"]}
    time = {}
    for w in who:
        spent = [m["time"] for m in part.matches if m["scheduler"] == w]
        time[w] = {k: math.fsum(t[k] for t in spent) / len(spent) for k in spent[0]}
    return {"reference": board.reference, "asked": asked, "scenarios": board.scenarios, "seeds": board.seeds, "foresaw": board.foresaw, "rows": rows, "time": time,
            "worth": {m: worth(board, m, only=asked) for m in ("turnaround_h", "delay")}}


def text(said: dict) -> str:
    """A study for a terminal."""
    def change(c: dict) -> str:
        f = lambda x: f"{100 * x:+.1f}%"
        return f(c["change"]) + ("" if c["low"] is None else f" [{f(c['low'])}, {f(c['high'])}]")
    width, n, out = max(map(len, [said["reference"], *said["asked"]])) + 2, lambda x: "150+" if x is None else f"{x:.0f}", []
    for metric, label in (("turnaround_h", "time to result"), ("delay", "delay (time to result / undisturbed run time)")):
        worth_all = said["worth"][metric]["worth"]
        out.append(f"{label}, change from {said['reference']} on today's machine, over {len(said['seeds'])} seeds with 95% intervals; and as how many % more nodes")
        for who in sorted(said["asked"], key=lambda w: said["rows"][w][metric]["change"]):
            w = worth_all[who]
            out.append(f"  {who:<{width}}{change(said['rows'][who][metric]):<28}{n(w['nodes']):>5}%  ({n(w['low'])} to {n(w['high'])})")
        out.append("")
    out.append("hours of an average job" + " " * max(1, width - 21) + "".join(f"{k:>9}" for k in said["time"][said["reference"]]))
    out += [f"  {who:<{width}}" + "".join(f"{v:>9.2f}" for v in t.values()) for who, t in said["time"].items()]
    return "\n".join(out)


def what_is_it_worth(scenario, options: list[str], reference: str = "fcfs", seeds=24, together: bool = True, **more):
    """(board, study) of several upgrades, for example

      board, said = what_is_it_worth(["baseline", "io_storm"], ["{files=+100%}", "{nodes=+20%}", "least_area"])
      said["worth"]["turnaround_h"]["worth"]
    """
    from . import scenarios
    from .matches import compare
    places = [scenario] if isinstance(scenario, (str, scenarios.Scenario)) else list(scenario)
    who, asked = contestants(reference, options, places, together)
    board = compare(who, places, seeds, **more)
    board.made_with["upgrade"] = asked
    return board, study(board, asked)
