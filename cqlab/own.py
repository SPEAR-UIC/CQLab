"""Your own scenarios: an existing one with changes, or a trace from a real machine.

Each is one small file in home()/mine, named "mine/<name>" wherever a scenario is
expected. A trace is kept beside it, rewritten as an extended SWF file.

  design("busy_net", base="network_heavy", machine="mini", changes={"load": 0.95, "taper": 0.1})
  bring("my_cluster", open("log.swf").read(), machine="giant", nodes=512, procs_per_node=64)
"""

from __future__ import annotations

import hashlib
import json
import math
import re
from datetime import datetime, timedelta, timezone
from pathlib import Path

from . import places, synthetic
from .synthetic import APPS, Dice, MACHINES, SCENARIOS

PREFIX = "mine"
NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,39}$")
MOST_JOBS = 1_000_000
MOST_NODES = 50_000
MOST_FAILURES = 20          # in an hour, on the whole machine

# What can be changed: (lowest, highest, what it is). Shares are 0 to 1.
CHANGES: dict[str, tuple[float, float, str]] = {
    "load": (0.1, 1.5, "work offered, as a share of what the machine could do"),
    "days": (1, 30, "days of submissions"),
    "campaign": (0.2, 20, "burstiness: how many jobs come together, relative to usual"),
    "size_scale": (0.1, 8, "size of jobs, relative to usual"),
    "run_scale": (0.1, 10, "length of jobs, relative to usual"),
    "capability": (0, 0.3, "share of sendings that are one job on a quarter of the machine or more (a sending brings about two jobs as a rule, so of jobs it is about half of that)"),
    "reacts": (0, 1, "share of submissions that wait for the user's last job to end, in the trace; the rules of a match say how many do there"),
    "giants": (0, 0.1, "share of sendings that are one giant: a large part of the machine, and everybody talks to everybody"),
    "big_memory": (0, 1, "share of jobs that need nodes with large memory, where there are some"),
    "estimate": (0.5, 20, "how much more time users ask for than usual"),
    "comm_scale": (0, 3, "time jobs spend communicating, relative to usual"),
    "traffic": (0, 50, "what jobs send while they communicate, relative to what was measured on real machines"),
    "io_scale": (0, 5, "time jobs spend on files, relative to usual"),
    "power_scale": (0.2, 8, "power jobs draw above idle, relative to what they usually draw on this machine"),
    "taper": (0.02, 2, "bandwidth out of a network group, as a share of its nodes' own"),
    "penalty": (0, 2, "extra time for traffic that leaves a network group, with nobody in the way"),
    "adaptive": (0, 1, "on a dragonfly, the share of detours that go where links are least busy; the others go evenly through all other groups"),
    "file_system": (0.02, 4, "bandwidth of the file system, relative to the machine's own"),
    "bursts": (0, 5, "how much traffic on a network link swings around its mean (standard deviation over mean); 0: steady"),
    "file_bursts": (0, 5, "the same for the file system"),
    "spread": (0, 0.3, "how much nodes differ in speed (standard deviation)"),
    "slow_fraction": (0, 0.5, "share of nodes that are much slower"),
    "slow_factor": (0.1, 1, "speed of those nodes"),
    "busy_speed": (0.1, 1, "speed of the whole system in working hours"),
    "bad_speed": (0.1, 1, "speed of the whole system on Wednesday afternoons"),
    "supply_c": (5, 60, "coolant temperature, °C"),
    "wave_c": (0, 40, "how much warmer the coolant gets in a heat wave, °C"),
    "cap": (0, 1, "power cap, as a share of the machine's peak; 0 for none"),
    "mtbf_hours": (0, 1e6, "hours between failures of one node; 0 for none"),
    "mttr_hours": (0.1, 1000, "hours until a failed node is back"),
}
# The kinds of application users' programs are of: each with its weight beside the others.
MIX = tuple(synthetic.DEFAULT_MIX)
# Those that change what is sent; the others change the machine it is sent to.
OF_JOBS = ("load", "days", "campaign", "size_scale", "run_scale", "capability", "giants", "big_memory", "estimate", "comm_scale", "traffic", "io_scale", "power_scale", "reacts")


def folder() -> Path:
    return places.folder("mine")


def _file(name: str) -> Path:
    short = name.split("/", 1)[1] if name.startswith(PREFIX + "/") else name
    if not NAME.match(short):
        raise ValueError("give it a name of letters, digits, _ or -, at most 40")
    return folder() / f"{short}.json"


def names() -> list[str]:
    return sorted(f"{PREFIX}/{p.stem}" for p in (places.home() / "mine").glob("*.json"))


def load(name: str) -> dict:
    path = _file(name)
    if not path.is_file():
        raise ValueError(f"you have no scenario '{path.stem}'" + (f"; there are: {', '.join(names())}" if names() else ""))
    try:
        d = json.loads(path.read_text(encoding="utf-8"))
        assert d["kind"] in ("design", "trace") and synthetic.known(d["machine"]) and all(isinstance(d[k], str) for k in ("name", "about"))
        assert d["nodes"] is None or type(d["nodes"]) is int and 0 < d["nodes"] <= MOST_NODES
        if d["kind"] == "design":
            number = lambda v: type(v) in (int, float) and math.isfinite(v)
            assert d["base"] in SCENARIOS and all(k in CHANGES and number(v) for k, v in d["changes"].items())
            assert d["mix"] is None or d["mix"] and all(k in APPS and number(v) for k, v in d["mix"].items())
        return d
    except (ValueError, KeyError, AssertionError, TypeError, AttributeError):
        raise ValueError(f"{path} is damaged: remove it, or make it again") from None


def remove(name: str) -> None:
    path = _file(name)
    load(name)
    path.unlink()
    path.with_suffix(".swf").unlink(missing_ok=True)


def _save(d: dict, replace: bool) -> dict:
    path = _file(d["name"])
    if path.exists() and not replace:
        raise ValueError(f"you already have a scenario '{path.stem}'")
    path.write_text(json.dumps(d, indent=1), encoding="utf-8")
    return d


# ── A scenario with changes ─────────────────────────────────────────────────

def check_design(base: str, machine: str, nodes: int | None, changes: dict, mix: dict | None) -> None:
    if not synthetic.known(machine):
        raise ValueError(f"unknown machine '{machine}'; there are: {', '.join(MACHINES)}")
    if base not in SCENARIOS or synthetic.base_of(machine) not in SCENARIOS[base].get("only", (synthetic.base_of(machine),)):
        raise ValueError(f"unknown scenario '{base}' on {machine}")
    _check_nodes(machine, nodes)
    for key, value in changes.items():
        if key not in CHANGES:
            raise ValueError(f"unknown setting '{key}'; there are: {', '.join(CHANGES)}")
        low, high, what = CHANGES[key]
        if isinstance(value, bool) or not isinstance(value, (int, float)) or not low <= value <= high:
            raise ValueError(f"{key} ({what}) must be between {low:g} and {high:g}")
    if changes.get("adaptive") and not synthetic.machine_spec(machine).get("detours"):
        raise ValueError(f"adaptive: {machine} is no dragonfly, so its traffic takes no detours")
    check_cap(machine, changes.get("cap"))
    check_failures(machine if nodes is None else synthetic.sized(machine, nodes), changes.get("mtbf_hours"))
    if mix is not None:
        if not isinstance(mix, dict) or set(mix) - set(APPS) or not all(
                isinstance(v, (int, float)) and not isinstance(v, bool) and 0 <= v <= 1e6 for v in mix.values()) or not sum(mix.values()) > 0:
            raise ValueError(f"the mix needs a weight of 0 or more for some of: {', '.join(APPS)}")


def check_cap(machine, cap) -> None:
    if cap:
        idle, peak = synthetic.watts(synthetic.machine_spec(machine))
        if cap < 1.05 * idle / peak:
            raise ValueError(f"a power cap of {cap:.0%} leaves no room for jobs: {machine if isinstance(machine, str) else machine['like']} draws {idle / peak:.0%} of its peak with nothing running")


def check_failures(machine, hours) -> None:
    """Beyond this hardly a job would ever end: it would start over until the failures stop with the trace."""
    nodes = synthetic.nodes_of(synthetic.machine_spec(machine))
    if hours and nodes / hours > MOST_FAILURES:
        raise ValueError(f"a node failing every {hours:g} hours makes {nodes / hours:,.0f} failures an hour on {nodes:,} nodes, and no long job would ever end: "
                         f"at least {math.ceil(nodes / MOST_FAILURES):,} hours")


def _check_nodes(machine: str, nodes: int | None) -> None:
    if nodes is not None and (isinstance(nodes, bool) or not isinstance(nodes, int) or not 8 <= nodes <= MOST_NODES):
        raise ValueError(f"nodes must be a whole number between 8 and {MOST_NODES:,}")


def design(name: str, base: str = "baseline", machine: str = "mini", nodes: int | None = None, changes: dict | None = None,
           mix: dict | None = None, about: str = "", replace: bool = False) -> dict:
    """An existing scenario with changes. Returns and saves its definition."""
    changes = dict(changes or {})
    check_design(base, machine, nodes, changes, mix)
    said = ", ".join([f"{k.replace('_', ' ')} {v:g}" for k, v in changes.items()] + (["its own mix of applications"] if mix else []))
    return _save({"kind": "design", "name": _file(name).stem, "base": base, "machine": machine, "nodes": nodes, "changes": changes, "mix": mix,
                  "about": str(about)[:300] or f"{base} on {machine}{f' with {nodes:,} nodes' if nodes else ''}, with {said or 'no changes'}."}, replace)


def machine_of(d: dict) -> dict | str:
    usual = synthetic.nodes_of(synthetic.machine_spec(d["machine"]))
    return d["machine"] if d.get("nodes") in (None, usual) else synthetic.sized(d["machine"], d["nodes"])


def scenario_of(d: dict) -> dict:
    """The generator's settings for a design."""
    s = synthetic.on(machine_of(d), d["base"])
    s.pop("only", None)
    s["shows"] = d["about"]
    if d.get("mix"):
        s["mix"] = {k: v for k, v in d["mix"].items() if v > 0}
    return change(s, d["changes"])


def mixed(mix: dict | None, weights: dict) -> dict:
    """A mix of applications with some of its weights set. The order stays: it decides which draw is which kind."""
    out = {**(mix or synthetic.DEFAULT_MIX), **{k: weights[k] for k in MIX if k in weights}}
    if not sum(out.values()) > 0:
        raise ValueError("the mix needs at least one kind of application with a weight above 0")
    return {k: v for k, v in out.items() if v > 0}


def change(s: dict, c: dict) -> dict:
    """A scenario, as the generator has it, with some of its numbers set (CHANGES and MIX say which there are)."""
    if any(k in c for k in MIX):
        s["mix"] = mixed(s.get("mix"), c)
    perf = s.setdefault("system", {}).setdefault("performance", {})
    for key in OF_JOBS:
        if key in c:
            s[key] = int(c[key]) if key == "days" else c[key]
    if "estimate" in c:
        s.pop("tight", None)
    if "taper" in c:
        perf.setdefault("network", {})["taper"] = c["taper"]
    if "penalty" in c:
        perf.setdefault("network", {})["cross_group_penalty"] = c["penalty"]
    if "busy_speed" in c or "bad_speed" in c:
        had = "system_speed" in perf
        busy = c.get("busy_speed", 0.88 if had else 1.0)
        perf["system_speed"] = {"values": synthetic.weekly_speed(busy, c.get("bad_speed", 0.65 if had else busy)), "step_seconds": 3600}
    if "file_system" in c:
        s["files"] = True
        perf.setdefault("file_system", {})["gbs"] = c["file_system"]
    if "adaptive" in c:
        perf.setdefault("network", {})["adaptive"] = c["adaptive"]
    if "bursts" in c:
        perf.setdefault("network", {})["burst_cv"] = c["bursts"]
    if "file_bursts" in c:
        perf.setdefault("file_system", {})["burst_cv"] = c["file_bursts"]
    for key in ("spread", "slow_fraction", "slow_factor"):
        if key in c:
            perf.setdefault("node_speed", {})[key] = c[key]
    if "supply_c" in c:
        perf.setdefault("thermal", {})["supply_c"] = c["supply_c"]
    if "wave_c" in c:
        perf.setdefault("thermal", {})["supply_c"] = {"values": synthetic.heat_wave(c.get("supply_c", 25), c["wave_c"]), "step_seconds": 3600}
    if "cap" in c:
        s.pop("cap", None)
        if c["cap"] > 0:
            s["cap"] = c["cap"]
    if "mtbf_hours" in c:
        s.pop("node_events", None)
        if c["mtbf_hours"] > 0:
            s["node_events"] = {"failures": {"mtbf_hours": c["mtbf_hours"], "mttr_hours": 8, "seed": 5}}
    if "mttr_hours" in c and "node_events" in s:
        s["node_events"]["failures"]["mttr_hours"] = c["mttr_hours"]
    return s


def numbers(s: dict, m: dict) -> dict:
    """What CHANGES are in a scenario `s` that was made for machine `m`, and the weights of its applications."""
    perf, usual = s.get("system", {}).get("performance", {}), synthetic.COMMON_PERFORMANCE
    net, speed, supply = perf.get("network", {}), {**usual["node_speed"], **perf.get("node_speed", {})}, perf.get("thermal", {}).get("supply_c", usual["thermal"]["supply_c"])
    fails, slows, wave = s.get("node_events", {}).get("failures", {}), "system_speed" in perf, isinstance(supply, dict)
    out = {"load": s.get("load", synthetic.usual_load(m)), **{k: s.get(k, 1.0) for k in ("campaign", "size_scale", "run_scale", "estimate", "comm_scale", "traffic", "io_scale", "power_scale")},
           **{k: s.get(k, 0.0) for k in ("capability", "giants", "big_memory")},
           "taper": net.get("taper", m["taper"]), "penalty": net.get("cross_group_penalty", usual["cross_group_penalty"]), "adaptive": net.get("adaptive", 0.0),
           "file_system": perf.get("file_system", {}).get("gbs", 1.0), "bursts": net.get("burst_cv", usual["network_burst_cv"]),
           "file_bursts": perf.get("file_system", {}).get("burst_cv", usual["file_system_burst_cv"]), "spread": speed["spread"], "slow_fraction": speed["slow_fraction"], "slow_factor": speed["slow_factor"],
           "busy_speed": 0.88 if slows else 1.0, "bad_speed": 0.65 if slows else 1.0, "supply_c": 25 if wave else supply, "wave_c": 12 if wave else 0,
           "cap": s.get("cap", 0), "mtbf_hours": fails.get("mtbf_hours", 0), "mttr_hours": fails.get("mttr_hours", 8)}
    if not synthetic.has_large_nodes(m):
        del out["big_memory"]
    if not m.get("detours"):
        del out["adaptive"]
    return {**out, **{k: s.get("mix", synthetic.DEFAULT_MIX).get(k, 0) for k in MIX}}


def seal(d: dict) -> str:
    """Names the generated files, so a changed design never finds an older one's trace."""
    return hashlib.sha256(json.dumps([d[k] for k in ("base", "machine", "nodes", "changes", "mix")], sort_keys=True).encode()).hexdigest()[:12]


# ── A trace from a real machine ─────────────────────────────────────────────

def _number(text: str) -> float:
    try:
        x = float(text)
    except ValueError:
        return -1.0
    return x if math.isfinite(x) else -1.0


def read_swf(text: str) -> tuple[list[dict], dict, dict]:
    """(jobs, header, what was left out). Plain or extended SWF."""
    header: dict[str, str] = {}
    jobs: list[dict] = []
    out = {"unreadable lines": 0, "jobs without a run time or size": 0}
    extra: list[str] = []
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        if line.startswith(";"):
            key, colon, value = line[1:].partition(":")
            if colon and len(header) < 200:
                header.setdefault(key.strip(), value.strip())
                if key.strip() == "ExtFields":
                    extra = value.split()
            continue
        cells = line.split()
        if len(cells) < 9 or _number(cells[0]) < 0 and cells[0] != "-1":
            out["unreadable lines"] += 1
            continue
        v = [_number(c) for c in cells[:18]] + [-1.0] * (18 - len(cells))
        procs, run = v[7] if v[7] > 0 else v[4], v[3]
        if procs < 1 or run <= 0 or v[1] < 0 or max(procs, run, v[1]) > 1e10:
            out["jobs without a run time or size"] += 1
            continue
        more = dict(zip(extra, cells[18:]))
        jobs.append({"id": int(v[0]), "after": int(v[16]), "think": max(0.0, v[17]), "wait": v[2], "submit": v[1], "run": run, "procs": int(procs), "walltime": v[8] if v[8] > 0 else run, "state": int(v[10]),
                     "user": int(v[11]), "group": int(v[12]), "exe": int(v[13]), "more": more})
        if len(jobs) > MOST_JOBS:
            raise ValueError(f"the trace has more than {MOST_JOBS:,} jobs: cut it into parts")
    if not jobs:
        raise ValueError("no jobs found: CQLab reads SWF files, one job a line with 18 numbers")
    jobs.sort(key=lambda j: j["submit"])
    for a, b in zip(jobs, jobs[1:]):
        if b["submit"] - a["submit"] > 5 * 365.25 * 86400:
            raise ValueError(f"two jobs are submitted {(b['submit'] - a['submit']) / (365.25 * 86400):.0f} years apart: is a date wrong?")
    return jobs, header, {k: n for k, n in out.items() if n}


def who_follows_whom(jobs: list[dict]) -> int:
    """Fills "after" (a job) and "think", and returns how many follow another.

    If the trace says so itself, that holds. Else it is guessed from the waits it
    recorded: a user with nothing left in the machine who sends a job within ten
    minutes of their last one's end is taken to have waited for it. On real traces
    chance gives a third of these guesses or less (docs/SYNTHETIC_DATASET.md)."""
    number = {j["id"]: j for j in jobs}
    told = [j for j in jobs if j["after"] >= 0]
    for j in jobs:
        p = number.get(j["after"]) if told else None
        j["after"] = p if p is not None and p is not j and p["submit"] <= j["submit"] else None
    if told or any(j["wait"] < 0 for j in jobs[:1000]):
        return sum(j["after"] is not None for j in jobs)
    mine: dict = {}                                              # user -> [jobs still there, last one over, last campaign's head]
    for j in jobs:
        there, over, head = mine.setdefault(j["user"], [[], None, None])
        for p in [p for p in there if p["submit"] + p["wait"] + p["run"] <= j["submit"]]:
            there.remove(p)
            if over is None or p["submit"] + p["wait"] + p["run"] > over["submit"] + over["wait"] + over["run"]:
                over = p
        leader = head is not None and j["submit"] - head["last"] <= 60 and (j["procs"], j["walltime"]) == head["what"]
        if leader:                                               # the rest of a campaign comes with its first job
            if head["job"]["after"] is not None:
                p = head["job"]["after"]
                j["after"], j["think"] = p, head["job"]["think"] + j["submit"] - head["job"]["submit"]
            head["last"] = j["submit"]
        else:
            gap = j["submit"] - (over["submit"] + over["wait"] + over["run"]) if over is not None and not there else math.inf
            if gap <= 600:
                j["after"], j["think"] = over, gap
            head = {"job": j, "last": j["submit"], "what": (j["procs"], j["walltime"])}
        there.append(j)
        mine[j["user"]] = [there, over, head]
    return sum(j["after"] is not None for j in jobs)


DAYS = ("Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday")


def calendar(header: dict, at: float) -> tuple[float, str] | None:
    """When a trace's time `at` was, in seconds after Monday, midnight, and in words; None if its header does not say."""
    unix = _number(header.get("UnixStartTime", "-1"))
    if unix < 86400 * 365:                                       # 0 stands for "unknown"
        return None
    zone, said = timezone.utc, "UTC; its header names no time zone"
    name, offset = header.get("TimeZoneString", "").strip(), _number(header.get("TimeZone", "nan"))
    try:
        from zoneinfo import ZoneInfo
        zone, said = ZoneInfo(name), name
    except (ImportError, ValueError, OSError, KeyError):
        if header.get("TimeZone") and abs(offset) <= 14 * 3600:
            zone, said = timezone(timedelta(seconds=offset)), f"UTC{offset / 3600:+g}"
    try:
        t = datetime.fromtimestamp(unix + at, zone)
    except (OverflowError, ValueError, OSError):
        return None
    return t.weekday() * 86400.0 + t.hour * 3600 + t.minute * 60 + t.second, f"{DAYS[t.weekday()]}, {t:%H:%M} ({said})"


def _typical(job: dict, nodes: int, m: dict, habits: dict, seed: str) -> dict:
    """Invented traits for a job of a trace that does not tell them. One user's runs of
    one program behave alike; what kind of application it is follows from its size."""
    key = (job["user"], job["exe"])
    if key not in habits:
        d = Dice(f"{seed}/{key[0]}/{key[1]}")
        lean = {k: w * math.exp(-abs(math.log2(nodes) - m["size"][0] * APPS[k]["size"]) / 2.5) for k, w in synthetic.DEFAULT_MIX.items()}
        kind = d.pick(lean)
        habits[key] = {"kind": kind, "pattern": APPS[kind]["pattern"], **synthetic.traits(d, kind, drive=m.get("drive", 1.0))}
    return habits[key]


def bring(name: str, text: str, machine: str = "mini", nodes: int | None = None, procs_per_node: int = 1, invent: bool = True,
          faster: float = 1.0, about: str = "", replace: bool = False) -> dict:
    """A real trace on one of the machines, resized. Returns and saves its definition.

    procs_per_node  how many of the trace's processors make one node here
    invent          traces rarely say what jobs draw, send, read and keep in memory:
                    give those that do not typical values (else they count as none)
    faster          squeeze the arrivals, for a higher load
    """
    target = _file(name)
    if target.exists() and not replace:
        raise ValueError(f"you already have a scenario '{target.stem}'")
    if not synthetic.known(machine):
        raise ValueError(f"unknown machine '{machine}'; there are: {', '.join(MACHINES)}")
    _check_nodes(machine, nodes)
    if isinstance(procs_per_node, bool) or not isinstance(procs_per_node, int) or not 1 <= procs_per_node <= 100000:
        raise ValueError("processors per node must be a whole number of 1 or more")
    if not 0.05 <= faster <= 20:
        raise ValueError("arrivals can be between 0.05 and 20 times as fast")
    raw, header, left_out = read_swf(text)
    size = lambda j: -(-j["procs"] // procs_per_node)
    if nodes is None:                                            # as large as the trace says, or needs
        said = max(_number(header.get("MaxProcs", "-1")) / procs_per_node, _number(header.get("MaxNodes", "-1")) if procs_per_node == 1 else -1)
        nodes = int(min(MOST_NODES, max(8, said if said > 0 else max(size(j) for j in raw))))
    d = {"kind": "trace", "name": target.stem, "machine": machine, "nodes": nodes}
    m = synthetic.machine_spec(machine_of(d))
    total = sum(g["count"] for g in m["groups"])
    g = m["groups"][0]
    largest = total if "queues" not in m else g["count"]         # separate partitions: jobs go to the first
    jobs, habits, told, origin = [], {}, set(), raw[0]["submit"]
    says = any(j["after"] >= 0 for j in raw)
    who_follows_whom(raw)
    here: dict[int, dict] = {}                                   # by the trace's own job
    too_big = 0
    for j in raw:
        n = size(j)
        if n > largest:
            too_big += 1
            continue
        more = {k: _number(v) for k, v in j["more"].items()}
        told.update(k for k, v in more.items() if v >= 0)
        t = _typical(j, n, m, habits, target.stem) if invent else {"kind": "", "pattern": "uniform", "comm": 0.0, "inject": 0.0, "io": 0.0, "files": 0.0, "power": None, "memory": 0.0}
        idle, peak = g["idle_watts"], g["max_watts"]
        comm = min(1.0, more["comm_frac"]) if more.get("comm_frac", -1) >= 0 else 0.0 if n == 1 else t["comm"]
        io = min(1.0 - comm, more["io_frac"] if more.get("io_frac", -1) >= 0 else t["io"])
        power = more["power_w"] if more.get("power_w", -1) > 0 else n * (idle + t["power"] * (peak - idle)) if t["power"] is not None else -1
        power = min(power, n * peak)
        net = more["net_gbs"] if more.get("net_gbs", -1) >= 0 else comm * t["inject"] * g["node_gbs"]
        files = more["io_gbs"] / io if more.get("io_gbs", -1) >= 0 and io > 0 else t["files"]
        memory = more["mem_per_node_mb"] if more.get("mem_per_node_mb", -1) > 0 else int(t["memory"] * g["memory_mb"])
        pattern = j["more"].get("comm_pattern", t["pattern"])
        kind = j["more"].get("x_app", t["kind"]) or "unknown"
        here[id(j)] = job = {"submit": int((j["submit"] - origin) / faster), "run": max(1, int(j["run"])), "nodes": n, "walltime": max(1, int(j["walltime"])),
                     "user": j["user"], "group": j["group"], "queue": 1, "state": "completed" if j["state"] in (1, -1) else "failed",
                     "kind": re.sub(r"[^A-Za-z0-9_.+-]", "_", kind)[:40], "gpus": 0, "memory": min(memory, g["memory_mb"]), "power": power, "peak": power,
                     "net": min(net, g["node_gbs"]), "comm": comm, "io": io, "files": files, "pattern": "neighbor" if pattern == "neighbor" else "uniform"}
        if j["after"] is not None and id(j["after"]) in here:
            job["after"], job["think"] = here[id(j["after"])], int(j["think"])
        jobs.append(job)
    if too_big:
        left_out[f"jobs larger than the machine ({largest:,} nodes)"] = too_big
    if len(jobs) < 20:
        raise ValueError(f"only {len(jobs)} of the trace's {len(raw):,} jobs fit a machine of {largest:,} nodes: "
                         "give it more nodes, or more processors per node")
    wanted = {"power_w": "power", "net_gbs": "network", "io_gbs": "file", "mem_per_node_mb": "memory"}
    invented = [w for k, w in wanted.items() if k not in told] if invent else []
    lines = ["; Version: 2.2", f"; Computer: {header.get('Computer', 'unknown')}", "; Note: A real trace, rewritten by CQLab: one processor here is a node.",
             f"; Note: processors per node {procs_per_node}, arrivals {faster:g} times as fast.",
             f"; Note: {'invented by CQLab, not measured: ' + ', '.join(invented) + ' figures' if invented else 'nothing was invented'}.",
             f"; MaxNodes: {total}", f"; MaxProcs: {total}", "; ExtVersion: 1", f"; ExtFields: {synthetic.FIELDS}", f"; ExtUnits: {synthetic.UNITS}"]
    target.with_suffix(".swf").write_text("\n".join(lines + synthetic.trace_lines(jobs)) + "\n", encoding="utf-8")
    follow = sum("after" in j for j in jobs) / len(jobs)
    if began := calendar(header, origin):
        d.update(clock=began[0], began=began[1])
    d.update(jobs=len(jobs), follow=round(follow, 3), follow_guessed=bool(follow) and not says, left_out=left_out, invented=invented, procs_per_node=procs_per_node, faster=faster,
             about=str(about)[:300] or f"{len(jobs):,} jobs of {header.get('Computer', 'a real trace')} on {machine} with {total:,} nodes."
                   + (f" Invented, not measured: {', '.join(invented)} figures." if invented else ""))
    return _save(d, True)


# ── What a scenario holds, at a glance ──────────────────────────────────────

def summary(jobs: list[dict], nodes: int) -> dict:
    """jobs need submit, run (seconds) and nodes."""
    first, last = min(j["submit"] for j in jobs), max(j["submit"] for j in jobs)
    span = max(1.0, last - first)
    bins = min(120, max(12, int(span // 3600) or 12))
    arrivals, work = [0] * bins, [0.0] * bins
    sizes: dict[int, int] = {}
    kinds: dict[str, float] = {}
    for j in jobs:
        k = min(bins - 1, int((j["submit"] - first) / span * bins))
        arrivals[k] += 1
        work[k] += j["run"] * j["nodes"] / 3600
        b = 1 if j["nodes"] <= 1 else 2 ** math.ceil(math.log2(j["nodes"]))
        sizes[b] = sizes.get(b, 0) + 1
        kinds[j["kind"]] = kinds.get(j["kind"], 0) + j["run"] * j["nodes"] / 3600
    runs = sorted(j["run"] for j in jobs)
    return {"jobs": len(jobs), "nodes": nodes, "days": span / 86400, "load": sum(j["run"] * j["nodes"] for j in jobs) / (nodes * span),
            "median_run": runs[len(runs) // 2], "users": len({j["user"] for j in jobs}), "arrivals": arrivals, "work": work,
            "sizes": sorted(sizes.items()), "kinds": sorted(kinds.items(), key=lambda x: -x[1])}
