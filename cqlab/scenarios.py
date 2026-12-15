"""Scenarios by name: "network_heavy", "giant/heat_wave", "mine/..." or a config file.

A scenario and a seed give one workload on one machine. Everything that is drawn
at random follows the seed: the jobs, which nodes are slow, when nodes fail.
Generated files are kept in a cache folder and made when first needed.

In brackets stands how strong it is, in percent of itself:

  "giant/network_heavy (network=150%)"     half as much traffic again on every link
  "large/baseline (load=120% files=50%)"     more work offered, and a calmer file system
  "burst (vary_run=20% vary_power=30%)"       jobs of the same program differ more from each other

With + between them several happen at once, unless they contradict each other (synthetic.CONTRARY):

  "medium/network_heavy+failures+power_cap"
"""

from __future__ import annotations

import functools
import hashlib
import json
import math
import os
import re
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path

from . import edition, own, places, synthetic

DEFAULT_MACHINE = "mini"


@dataclass(frozen=True)
class Scenario:
    name: str                          # "mini/network_heavy", or the file's name
    about: str
    machine: str = ""
    nodes: int = 0
    file: Path | None = field(default=None, compare=False)
    recorded: bool = False             # one fixed list of jobs: a seed is another stretch of it, not another draw
    strength: tuple = ()               # what is stronger or weaker than usual: (("network", 1.5), ...)

    @property
    def generated(self) -> bool:
        return self.file is None


def names(machine: str = DEFAULT_MACHINE) -> list[str]:
    return [s for s, spec in synthetic.SCENARIOS.items() if synthetic.base_of(machine) in spec.get("only", (synthetic.base_of(machine),))]


def listing() -> list[Scenario]:
    """Every generated scenario, the small machine first, then your own."""
    out = [get(f"{m}/{s}") for m in synthetic.MACHINES for s in names(m)]
    for name in own.names():
        try:
            out.append(get(name))
        except ValueError:                           # a damaged file should not hide the others
            pass
    return out


# What can be made stronger or weaker: (lowest, highest, what it is).
STRENGTH = {
    "network": (0.1, 10, "traffic on every network link"),
    "files": (0.1, 10, "traffic to the file system"),
    "load": (0.2, 2, "work offered to the machine"),
}
# How much jobs of the same program differ from one to the next, beyond what they do anyway: the spread
# (standard deviation over mean) of a factor that every job draws for itself.
VARY = {
    "vary_run": (0, 1, "run time, from job to job"),
    "vary_network": (0, 1, "time spent on the network, and what is sent in it, from job to job"),
    "vary_power": (0, 1, "power above idle, from job to job"),
}
# The numbers a scenario is made of, set outright. The strengths above then still apply on top.
NUMBERS = {{"load": "offered"}.get(k, k): v for k, v in own.CHANGES.items() if k not in ("days", "reacts")}
NUMBERS.update({k: (0, 1e6, f"weight of {k} among the kinds of application") for k in own.MIX})
BRACKETS = re.compile(r"^([^()]*?)\s*\(([^()]*)\)\s*$")


def read_strength(text: str) -> tuple[str, tuple]:
    """"network_heavy (network=150% taper=0.1)" -> ("network_heavy", (("network", 1.5), ("taper", 0.1)))"""
    m = BRACKETS.match(text) if "(" in text and len(text) <= 1000 else None
    if not m:
        return text, ()
    out = {}
    for part in re.split(r"[\s,]+", m.group(2).strip()) if m.group(2).strip() else []:
        key, _, value = part.partition("=")
        if key in NUMBERS:
            low, high, what = NUMBERS[key]
            number = re.match(r"^(\d+(?:\.\d*)?(?:e[+-]?\d+)?)(%?)$", value)
            x = float(f"{float(number.group(1)) / (100 if number.group(2) and key not in own.MIX else 1):g}") if number else -1.0
            if key in out or not low <= x <= high:
                raise ValueError(f"cannot read '{part}': {key} is a number from {low:g} to {high:g}, once ({what})")
            out[key] = x
            continue
        if key not in STRENGTH and key not in VARY:
            raise ValueError(f"unknown strength '{key}'; there are: {', '.join([*STRENGTH, *VARY])}; and to set a scenario's own numbers: {', '.join(NUMBERS)}")
        low, high, what = STRENGTH.get(key) or VARY[key]
        if key in out or not re.match(r"^\d+(\.\d*)?%$", value) or not low <= float(value[:-1]) / 100 <= high:
            raise ValueError(f"cannot read '{part}': write {key}={'20%' if key in VARY else '150%'}, once, from {100 * low:g}% to {100 * high:g}% ({what})")
        out[key] = float(value[:-1]) / 100
    usual = {**dict.fromkeys(STRENGTH, 1), **dict.fromkeys(VARY, 0), **dict.fromkeys(NUMBERS)}
    return m.group(1), tuple((k, out[k]) for k, nothing in usual.items() if out.get(k, nothing) != nothing)       # in one order


def say_strength(strength: tuple) -> str:
    return " (" + " ".join(f"{k}={v:g}" if k in NUMBERS else f"{k}={100 * v:g}%" for k, v in strength) + ")" if strength else ""


def get(name: str | Path | Scenario) -> Scenario:
    if isinstance(name, Scenario):
        return name
    text, strength = read_strength(str(name))
    if strength:
        s = get(text)
        if not s.generated:
            raise ValueError("a config file says itself how strong things are")
        if s.recorded and dict(strength).get("load"):
            raise ValueError(f"{s.name} is a real trace: bring it in again with faster arrivals for a higher load")
        _check_numbers(s, dict(strength))
        return Scenario(s.name + say_strength(strength), s.about, s.machine, s.nodes, recorded=s.recorded, strength=strength)
    if text.endswith(".json"):
        path = Path(text).resolve()
        if not path.is_file():
            raise ValueError(f"no such config: {text}")
        cfg = json.loads(path.read_text(encoding="utf-8"))
        return Scenario(path.stem, cfg.get("about", f"the workload of {path.name}"), file=path, recorded=True)
    machine, _, scenario = text.rpartition("/")
    if machine == own.PREFIX:
        d = own.load(scenario)
        m = synthetic.machine_spec(own.machine_of(d))
        return Scenario(f"{own.PREFIX}/{d['name']}", d["about"], own.PREFIX, sum(g["count"] for g in m["groups"]), recorded=d["kind"] == "trace")
    machine = machine or DEFAULT_MACHINE
    if machine not in synthetic.MACHINES and machine not in synthetic.VARIANTS:
        mine = f", and {own.PREFIX} for your own" if edition.has("page", "design") else ""
        raise ValueError(f"unknown machine '{machine}'; there are: {', '.join(synthetic.MACHINES)}{mine}. "
                         f"{', '.join(synthetic.INVENTED)} can have another network, such as mini-torus: {', '.join(synthetic.LAYOUTS)}")
    if "+" in scenario:
        parts = combination(machine, scenario.split("+"))
        if len(parts) > 1:
            return Scenario(f"{machine}/{'+'.join(parts)}", synthetic.combined(parts)["shows"], machine, synthetic.nodes_of(synthetic.machine_spec(machine)))
        scenario = parts[0]
    if scenario not in names(machine):
        raise ValueError(f"unknown scenario '{scenario}' on {machine}; there are: {', '.join(names(machine))}")
    return Scenario(f"{machine}/{scenario}", synthetic.SCENARIOS[scenario]["shows"], machine,
                    synthetic.nodes_of(synthetic.machine_spec(machine)))


def _check_numbers(s: Scenario, given: dict) -> None:
    there = numbers(s)["numbers"]
    for key in given:
        if key in NUMBERS and key not in there:
            raise ValueError(f"{key} cannot be set on {s.name}: " + ("a real trace has its own jobs" if s.recorded else "only a dragonfly takes detours" if key == "adaptive" else "its nodes all have the same memory"))
    own.check_cap(model(s), given.get("cap"))
    own.check_failures(model(s), given.get("mtbf_hours"))
    if not s.recorded:
        own.mixed({k: there[k] for k in own.MIX}, given)


def numbers(name: str | Scenario) -> dict:
    """The numbers a scenario is made of, by the names they have in brackets; "sets": those that make
    it what it is, where an ordinary day has others."""
    s = get(read_strength(str(name))[0] if not isinstance(name, Scenario) else read_strength(name.name)[0])
    if not s.generated:
        raise ValueError("only for generated machines")
    m, plain = synthetic.machine_spec(model(s)), None
    if s.machine == own.PREFIX:
        d = own.load(s.name.split("/")[1])
        spec = synthetic.on(m, "baseline") if s.recorded else own.scenario_of(d)
    else:
        spec = synthetic.on(m if s.machine != DEFAULT_MACHINE else DEFAULT_MACHINE, synthetic.combined(s.name.split("/")[1].split("+")))
    plain = own.numbers(synthetic.on(m, "baseline"), m)
    out = {("offered" if k == "load" else k): (v, v != plain[k]) for k, v in own.numbers(spec, m).items() if not (s.recorded and (k in own.OF_JOBS or k in own.MIX))}
    return {"scenario": s.name, "numbers": {k: v for k, (v, _) in out.items()}, "sets": [k for k, (_, own_) in out.items() if own_]}


def combination(machine: str, parts: list[str]) -> list[str]:
    """Scenarios to happen at once, in the order they are listed in. Says so if they cannot."""
    parts = [p.strip() for p in parts]
    for p in parts:
        if p not in names(machine):
            raise ValueError(f"unknown scenario '{p}' on {machine}; there are: {', '.join(names(machine))}")
        if p in synthetic.ALONE and len(set(parts)) > 1:
            raise ValueError(f"'{p}' cannot be combined: it is {'the day without anything special' if p == 'baseline' else 'a combination already'}")
    for what, rivals in synthetic.CONTRARY.items():
        both = [r for r in rivals if r in parts]
        if len(both) > 1:
            raise ValueError(f"{' and '.join(both)} contradict each other ({what}): choose one")
    return [s for s in synthetic.SCENARIOS if s in parts]


def _write(path: Path, text: str) -> None:
    """All at once, so nobody else, thread or process, ever sees half a file."""
    path.parent.mkdir(parents=True, exist_ok=True)
    temp = path.with_name(f"{path.name}.{os.getpid()}.{threading.get_ident()}.tmp")
    temp.write_text(text, encoding="utf-8")
    temp.replace(path)


CACHE_LIMIT = 2_000_000_000      # bytes of generated traces that are kept


def tidy(limit: int = CACHE_LIMIT, young: float = 3600) -> int:
    """Throw away the traces that were not used for longest, once there are too many: every new seed
    makes more. Any of them is made again, the same, when it is needed. Returns how many went."""
    files = []
    for path in places.folder("cache").glob("v*/*.swf"):
        try:
            s = path.stat()
            files.append((s.st_mtime, s.st_size, path))
        except OSError:
            pass
    total, gone, now = sum(f[1] for f in files), 0, time.time()
    for used, size, path in sorted(files):
        if total <= limit or now - used < young:       # those of the last hour may be in use
            break
        try:
            path.unlink()
            total, gone = total - size, gone + 1
        except OSError:
            pass
    return gone


MOST_JOBS = 400_000


def length(what: str, value, nodes: int) -> int:
    """A number of jobs from a number, or from a share of the nodes such as "50%"."""
    if isinstance(value, str):
        m = re.match(r"^\s*(\d+(?:\.\d*)?)\s*(%?)\s*$", value)
        if not m:
            raise ValueError(f"{what}: write a number of jobs, or a share of the nodes such as 50%, not '{value}'")
        if m.group(2) and not nodes:
            raise ValueError(f"{what}: give a number of jobs; this scenario does not say how many nodes it has")
        value = round(float(m.group(1)) / 100 * nodes) if m.group(2) else float(m.group(1))
    if isinstance(value, bool) or value != int(value) or not (0 if what in ("warmup", "settle") else 1) <= value <= MOST_JOBS:
        raise ValueError(f"{what}: a whole number of jobs, at most {MOST_JOBS:,}")
    return int(value)


def usual(scenario: "Scenario") -> tuple[int, str]:
    """(jobs that count, warm-up as a share of the nodes) that suit its machine."""
    if not scenario.generated:
        return 1500, "500"
    kind = scenario.machine
    if scenario.machine == own.PREFIX:
        kind = own.load(read_strength(scenario.name)[0].split("/")[1])["machine"]
    m = synthetic.machine_spec(kind)
    return m["measure"], f"{m['warmup']}%"


START = 0.2              # where in a generated trace matches begin: not at its first, quiet hour
MOST_DAYS = 210


@functools.lru_cache(maxsize=4096)
def _jobs_in(path: str, changed: float) -> int:
    with open(path, encoding="utf-8", errors="ignore") as fh:
        return sum(1 for line in fh if line.strip() and not line.startswith(";"))


def jobs_in(path: Path) -> int:
    return _jobs_in(str(path), path.stat().st_mtime)


MOST_TRACE = 400_000     # jobs in a trace whose numbers somebody set: beyond, it covers fewer days


@functools.lru_cache(maxsize=512)
def _fewer_days(machine: str, workload: str, plain: str) -> int | None:
    """With other numbers a day may have a hundred times the jobs: how many days are then enough.
    None for the usual ones. Looked up on a fiftieth of the work of one day; all three are JSON."""
    machine, workload, plain = json.loads(machine), json.loads(workload), json.loads(plain)

    def a_day(w: dict) -> float:
        return sum(len(synthetic.build_jobs(machine, {**w, "load": w.get("load", synthetic.usual_load(machine)) / 50}, seed, 1)) for seed in (1, 2, 3)) * 50 / 3
    n, usual = a_day(workload), workload.get("days", synthetic.machine_spec(machine)["days"])
    if n * usual <= MOST_TRACE or n <= 1.5 * a_day(plain):
        return None
    if n > 4 * MOST_TRACE:
        raise ValueError(f"that would be about {n / 1e6:.0f} million jobs a day, too many to make: give larger or longer jobs more weight")
    return max(1, int(MOST_TRACE / n))


def _generated(folder: Path, stem: str, machine, workload, seed: int, jobs: int, first: int | None = None) -> Path:
    """The trace of this workload, long enough for a match of `jobs`. A longer one than usual is
    another draw, not more of the same. `first`: the days to begin with, if not the usual ones."""
    def made(days: int | None) -> Path:
        path = folder / f"{stem}{f'_d{days}' if days else ''}_s{seed}.swf"
        if not path.is_file():
            _write(path, synthetic.trace_text(machine, workload, seed, synthetic.build_jobs(machine, workload, seed, days)))
        elif time.time() - path.stat().st_mtime > 1800:
            os.utime(path)                             # used again: see tidy()
        return path
    trace = made(first)
    if jobs_in(trace) >= jobs:                         # enough, if a match may begin a little earlier in it
        return trace
    need = math.ceil(jobs / (1 - START)) + 1
    days = first or synthetic.scenario_spec(workload).get("days", synthetic.machine_spec(machine)["days"])
    while jobs_in(trace) < need and days < MOST_DAYS:
        days = min(MOST_DAYS, max(days + 7, 7 * math.ceil(days * need / jobs_in(trace) * 1.05 / 7)))
        trace = made(days)
    return trace


@functools.lru_cache(maxsize=4096)
def _days_of(trace: str, jobs: int) -> float:
    """How many days the jobs of a match are sent over."""
    with open(trace, encoding="utf-8") as fh:
        at = [float(line.split(None, 2)[1]) for line in fh if line.strip() and not line.startswith(";")]
    jobs = jobs or len(at)
    first = min(int(START * len(at)), max(0, len(at) - jobs))
    return (at[min(len(at), first + jobs) - 1] - at[first]) / 86400


def _varied(folder: Path, trace: Path, vary: dict, machine, seed) -> Path:
    """The same jobs, each a little different from how the trace has it."""
    how = "-".join(f"{100 * vary.get(k, 0):g}" for k in VARY)
    path = folder / f"{trace.stem}{'' if seed else f'_{int(trace.stat().st_mtime)}'}_vary{how}.swf"
    if not path.is_file():
        _write(path, synthetic.varied(trace.read_text(encoding="utf-8"), machine, seed or trace.stem, *(vary.get(k, 0) for k in VARY)))
    elif time.time() - path.stat().st_mtime > 1800:
        os.utime(path)
    return path


def _jobs_of(s: Scenario) -> str:
    """The scenario whose jobs this one plays, under its machine: "mini/slow_nodes" has those of "mini/baseline"."""
    name = read_strength(s.name)[0]
    if not s.generated or s.machine == own.PREFIX:
        return name
    machine, scenario = name.split("/")
    return f"{synthetic.base_of(machine)}/{'+'.join(_bring_jobs(scenario.split('+')))}"


def _bring_jobs(parts: list[str]) -> list[str]:
    """Those of these scenarios that have jobs of their own, or the baseline."""
    return [p for p in parts if synthetic.trace_scenario(p) == p] or ["baseline"]


def waiting(name: str | Scenario, seed: int, trace: Path, share: float) -> Path:
    """The trace of a match in which this share of submissions waits for the user's last job to end."""
    s, folder = get(name), places.folder("cache") / f"v{synthetic.VERSION}"
    known = "" if trace.parent == folder else f"_{hashlib.sha1(str(trace.resolve()).encode()).hexdigest()[:8]}_{int(trace.stat().st_mtime)}"
    # Scenarios with the same jobs have the same ones waiting, and draws of one scenario others; stretches of one
    # recorded trace are parts of the same one. The file is named after it: up to version 0.15 it was not, and
    # what waited could depend on which of several scenarios had been played first.
    who = _jobs_of(s) + ("" if s.recorded or not s.generated else f"/{seed}")
    path = folder / f"{trace.stem}{known}_waits{100 * share:g}_{hashlib.sha1(who.encode()).hexdigest()[:6]}.swf"
    if not path.is_file():
        _write(path, synthetic.waiting(trace.read_text(encoding="utf-8"), who, share))
    elif time.time() - path.stat().st_mtime > 1800:
        os.utime(path)
    return path


def _bring_forward(spec: dict, trace: Path, jobs: int) -> None:
    """Where a heat wave comes on top, jobs may come so fast that a match is over before its day 6. Then
    it comes some days earlier, with day and night where they were."""
    supply = spec["system"]["performance"]["thermal"]["supply_c"]
    early = 24 * max(0, math.floor(6 - 0.65 * _days_of(str(trace), jobs)))
    supply["values"] = supply["values"][early:] + supply["values"][:early]


def config(name: str | Scenario, seed: int = 1, jobs: int = 0, counted: int = 0) -> tuple[dict, Path, int]:
    """(engine config, folder its paths are relative to, number of jobs in its trace). `jobs`: how
    many a match needs; a generated trace is then made long enough. `counted`: the last of them that counts, if not all do."""
    s = get(name)
    if not s.generated:
        cfg = json.loads(s.file.read_text(encoding="utf-8"))
        for base in (Path.cwd(), s.file.parent, *s.file.parents):
            if (base / cfg.get("swf_path", "")).is_file():
                return cfg, base, jobs_in(base / cfg["swf_path"])
        raise ValueError(f"{s.file}: trace not found: {cfg.get('swf_path')}")

    machine, scenario = read_strength(s.name)[0].split("/")
    strength, recorded, jobs_on = dict(s.strength), False, None
    folder = places.folder("cache") / f"v{synthetic.VERSION}"
    if machine == own.PREFIX:
        d = own.load(scenario)
        machine, recorded = own.machine_of(d), d["kind"] == "trace"
        label = d["machine"] if isinstance(machine, str) else f"{d['machine']}-{s.nodes}"
        spec, jobs_on = {} if recorded else own.scenario_of(d), machine if isinstance(machine, dict) else synthetic.base_of(machine)
        stem, workload = "" if recorded else f"mine_{own.seal(d)}", spec
    else:
        parts = scenario.split("+")
        together = synthetic.combined(parts)
        label, spec = machine, synthetic.on(machine, together)
        # Only those that change the jobs make other jobs: with the others the trace stays the same.
        jobs_by = _bring_jobs(parts)
        workload = jobs_by[0] if len(jobs_by) == 1 else synthetic.combined(jobs_by)
        jobs_on = synthetic.base_of(machine)                        # the same jobs, whatever the network
        stem = f"{jobs_on}_{'+'.join(jobs_by)}"
    first = None
    given = {("load" if k == "offered" else k): v for k, v in s.strength if k in NUMBERS}
    wave = isinstance(spec.get("system", {}).get("performance", {}).get("thermal", {}).get("supply_c"), dict)
    if given:
        if "supply_c" in given and "wave_c" not in given and wave:
            given["wave_c"] = 12                               # another temperature, the same wave
        own.change(spec, given)
        sent = {k: v for k, v in given.items() if k in own.OF_JOBS or k in own.MIX}
        if sent:
            plain = json.dumps(synthetic.scenario_spec(workload))
            workload = own.change(json.loads(plain), sent)
            first = _fewer_days(json.dumps(jobs_on), json.dumps(workload), plain)
            stem += "_set" + hashlib.sha256(json.dumps(sorted(sent.items())).encode()).hexdigest()[:10]
    if recorded:
        trace = own.folder() / f"{d['name']}.swf"
        if not trace.is_file():
            raise ValueError(f"{s.name}: its trace is gone ({trace}); bring it in again")
    else:
        if synthetic.scenario_spec(workload).get("big_memory") and not synthetic.has_large_nodes(machine):
            workload = {k: v for k, v in synthetic.scenario_spec(workload).items() if k != "big_memory"}
            stem += "_fit"                                     # jobs that no node here could hold would only be turned away
        if "load" in strength:                                 # more work is another workload
            usual = synthetic.scenario_spec(workload)
            workload = {**usual, "load": min(1.5, usual.get("load", synthetic.usual_load(jobs_on)) * strength["load"])}
            stem += f"_load{100 * strength['load']:g}"
        trace = _generated(folder, stem, jobs_on, workload, seed, jobs, first)
        if "+" in scenario and "heat_wave" in scenario.split("+") or given.get("wave_c") and not wave:
            _bring_forward(spec, trace, counted or jobs)
    vary = {k: strength[k] for k in VARY if k in strength}
    if vary:
        trace = _varied(folder, trace, vary, jobs_on, "" if recorded else seed)
    system = folder / f"{label}_net2.json"                     # the networks as they are built: not those of version 0.12
    if not system.is_file():
        _write(system, synthetic.dump(synthetic.build_system(machine)))
    m = synthetic.machine_spec(machine)
    overrides, events = synthetic.settings(m, spec)
    cfg = {"swf_path": str(trace), "system_path": str(system), "mode": "real", "system_overrides": overrides,
           "clock": float(d.get("clock") or 0.0) if recorded else 0.0,        # its time 0, in seconds after Monday, midnight
           **({"node_events": events} if events else {})}
    perf = cfg["system_overrides"].setdefault("performance", {})
    # Twice the traffic on a link is the same as half the link.
    if "network" in strength:
        net = perf.setdefault("network", {})
        net["taper"] = net.get("taper", m["taper"]) / strength["network"]
    if "files" in strength:
        files = perf.setdefault("file_system", {})
        files["gbs"] = files.get("gbs", m["file_system_gbs"]) / strength["files"]
    # Another seed is also another draw of which nodes are slow and when they fail.
    perf.setdefault("node_speed", {})["seed"] = 1000 + seed
    if "node_events" in cfg:
        cfg["node_events"]["failures"]["seed"] = 2000 + seed
    return cfg, folder, jobs_in(trace)


def model(scenario: "Scenario"):
    """The generated machine behind it: a name, or a description where it was resized."""
    machine, short = read_strength(scenario.name)[0].split("/")
    return own.machine_of(own.load(short)) if machine == own.PREFIX else machine


def _mix_of(s: Scenario) -> dict[str, float]:
    """Which kinds of application users run, as shares."""
    machine, short = read_strength(s.name)[0].split("/")
    if machine == own.PREFIX:
        d = own.load(short)
        mix = {} if d["kind"] == "trace" else own.scenario_of(d).get("mix", synthetic.DEFAULT_MIX)
    else:
        mix = synthetic.combined(short.split("+")).get("mix", synthetic.DEFAULT_MIX)
    weights = {k: v for k, v in s.strength if k in own.MIX}
    mix = own.mixed(mix, weights) if weights else mix
    return {k: v / sum(mix.values()) for k, v in mix.items() if v}


def facts(name: str | Scenario) -> dict:
    """What a scenario comes to on its machine, in numbers: seed 1 and the machine as the engine gets them."""
    s = get(name)
    if not s.generated:
        raise ValueError("only for generated machines")
    cfg, folder, n = config(s, 1)
    m, over = synthetic.machine_spec(model(s)), cfg["system_overrides"]
    net, files = over["performance"].get("network", {}), over["performance"].get("file_system", {})
    big = max(m["groups"], key=lambda g: g["nodes_per_network_group"] * g["node_gbs"])
    inside = big["nodes_per_network_group"] * big["node_gbs"]
    idle, peak = synthetic.watts(m)
    pue = synthetic.PUE
    cap, speed = over.get("power", {}).get("cap_watts"), {**synthetic.COMMON_PERFORMANCE["node_speed"], **over["performance"].get("node_speed", {})}
    supply, fails = over["performance"].get("thermal", {}).get("supply_c", synthetic.COMMON_PERFORMANCE["thermal"]["supply_c"]), cfg.get("node_events", {}).get("failures")
    nodes, work, sizes, first, last = synthetic.nodes_of(m), 0.0, [], None, 0.0
    with open(folder / cfg["swf_path"], encoding="utf-8", errors="ignore") as fh:
        for line in fh:
            if line.strip() and not line.startswith(";"):
                c = line.split()
                first = float(c[1]) if first is None else first
                last = float(c[1])
                work += float(c[3]) * int(c[7])
                sizes.append(int(c[7]))
    days, sizes = max(0.01, (last - (first or 0)) / 86400), sorted(sizes) or [0]
    jobs, warmup = usual(s)
    return {"scenario": s.name, "nodes": nodes, "groups": sum(math.ceil(g["count"] / g["nodes_per_network_group"]) for g in m["groups"]),
            "link_gbs": inside * net.get("taper", m["taper"]), "link_usual_gbs": inside * m["taper"], "link_inside_gbs": inside,
            "files_gbs": files.get("gbs", m["file_system_gbs"]), "files_usual_gbs": m["file_system_gbs"],
            "idle_mw": pue * idle / 1e6, "peak_mw": pue * peak / 1e6, "cap_mw": cap / 1e6 if cap else None,
            "failure_every_h": fails["mtbf_hours"] / nodes if fails else None, "back_after_h": fails["mttr_hours"] if fails else None,
            "slow_share": speed["slow_fraction"], "slow_factor": speed["slow_factor"],
            "coolant_c": [min(supply["values"]), max(supply["values"])] if isinstance(supply, dict) else [supply, supply],
            "whole_machine_slows": bool(over["performance"].get("system_speed")),
            "mix": _mix_of(s), "jobs_a_day": n / days, "load": work / (nodes * days * 86400), "median_nodes": sizes[len(sizes) // 2], "largest_nodes": sizes[-1], "quarter": sum(x >= nodes / 4 for x in sizes) / len(sizes),
            "jobs": jobs, "warmup": warmup, "warmup_jobs": length("warmup", warmup, nodes)}


def applications(name: str | Scenario, seed: int = 1, jobs: int = 0) -> dict[int, str]:
    """job id -> its kind of application, if the trace says (extended SWF, field x_app)."""
    cfg, folder, _ = config(name, seed, jobs)
    at, out = None, {}
    with open(folder / cfg["swf_path"], encoding="utf-8", errors="ignore") as fh:
        for line in fh:
            if line.startswith(";"):
                key, _, value = line[1:].partition(":")
                if key.strip() == "ExtFields" and "x_app" in value.split():
                    at = 18 + value.split().index("x_app")
            elif at is None:
                break
            else:
                cells = line.split()
                if len(cells) > at:
                    out[int(cells[0])] = cells[at]
    return out
