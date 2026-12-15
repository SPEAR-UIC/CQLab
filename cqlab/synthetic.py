"""Generate the synthetic clusters, workloads and scenarios.

NOTHING THIS WRITES WAS MEASURED. The machines are modelled on published figures
of DOE systems where those exist and on stated assumptions where they do not;
every system file lists which is which under "about". The jobs are drawn from
distributions shaped after public traces (docs/SYNTHETIC_DATASET.md has the
side-by-side comparison).

CQLab calls build_system(), build_jobs() and build_config() and keeps what it
makes in its own cache. tools/make_synthetic.py in the CQTwin repository writes
the same data as files for offline runs and the dashboard:

  python3 tools/make_synthetic.py                     # the whole dataset
  python3 tools/make_synthetic.py --list              # machines and scenarios
  python3 tools/make_synthetic.py --machine giant --scenario heat_wave --seed 7
  python3 tools/make_synthetic.py --export release/   # a folder ready to publish

That is data/Systems/syn_<machine>.json, data/InputFiles/syn_<machine>_<scenario>.swf
and data/Synthetic/<machine>_<scenario>.json (a config for `cqtwin run`).

The same seed gives the same bytes on every platform and Python version: only
random.random() is used, which Python guarantees to be reproducible.
Standard library only.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import random
import shutil
from pathlib import Path

from . import places

ROOT = places.REPO or Path.cwd()      # files go to CQTwin's repository, or to where it is run
VERSION = "3.0"
DRAWS = "3.0"          # part of what the dice are seeded with
DAY = 86400.0

# --------------------------------------------------------------------------- #
# Machines
# --------------------------------------------------------------------------- #

KLOCKWOOD = "https://glennklockwood.com/garden/systems/"
EX4000 = "https://www.hpe.com/us/en/collaterals/collateral.a00094635enw.html"

# "warmup": jobs before a scheduler takes over, in % of the nodes, until a machine is about as
# full as if it had always been running (measured: docs/SYNTHETIC_DATASET.md, "Warm-up").
# "measure": how many jobs count after it, unless told otherwise.
# "floor": how cabinets stand in the room, for pictures only. "chassis" (across, down) in a cabinet,
# "slots" blades in a chassis, "cdu" a cooling unit after so many cabinets (0: none drawn).

MACHINES: dict[str, dict] = {
    "mini": {
        "title": "Mini dragonfly: a small machine for fast experiments",
        "groups": [
            {"name": "std", "count": 192, "nodes_per_rack": 32, "nodes_per_network_group": 32,
             "memory_mb": 262144, "gpus": 4, "node_gbs": 100, "idle_watts": 600, "max_watts": 2500, "off_watts": 40},
            {"name": "big", "count": 64, "nodes_per_rack": 32, "nodes_per_network_group": 32,
             "memory_mb": 1048576, "gpus": 4, "node_gbs": 100, "idle_watts": 650, "max_watts": 2550, "off_watts": 40},
        ],
        "topology": "dragonfly", "file_system_gbs": 250, "taper": 0.57,
        "published": {},
        "assumed": ["Everything: it is not modelled on one machine. Network and node figures follow those of large machines of today."],
        "days": 14, "users": 60, "size": (2.458, 1.288), "run_scale": 1.0, "warmup": 1000, "measure": 1500,
        "floor": {"rows": 2, "chassis": (1, 4), "slots": 8, "cdu": 4, "say": "Invented, like the machine: two rows of four cabinets with 32 nodes each."},
    },
    "medium": {
        "title": "Medium: an invented cluster of 1,024 nodes",
        "groups": [
            {"name": "std", "count": 768, "nodes_per_rack": 64, "nodes_per_network_group": 64,
             "memory_mb": 262144, "gpus": 4, "node_gbs": 100, "idle_watts": 600, "max_watts": 2500, "off_watts": 40},
            {"name": "big", "count": 256, "nodes_per_rack": 64, "nodes_per_network_group": 64,
             "memory_mb": 1048576, "gpus": 4, "node_gbs": 100, "idle_watts": 650, "max_watts": 2550, "off_watts": 40},
        ],
        "topology": "dragonfly", "file_system_gbs": 1000, "taper": 0.57,
        "published": {},
        "assumed": ["Everything: it is not modelled on one machine. Its nodes are those of mini; job sizes lie between those of the real machines."],
        "days": 14, "users": 120, "size": (3.800, 1.600), "run_scale": 1.0, "warmup": 400, "measure": 2000,
        "floor": {"rows": 2, "chassis": (2, 4), "slots": 8, "cdu": 4, "say": "Invented, like the machine: two rows of eight cabinets with 64 nodes each."},
    },
    "large": {
        "title": "Large: an invented cluster of 4,096 nodes",
        "groups": [
            {"name": "std", "count": 3072, "nodes_per_rack": 128, "nodes_per_network_group": 128,
             "memory_mb": 262144, "gpus": 4, "node_gbs": 100, "idle_watts": 600, "max_watts": 2500, "off_watts": 40},
            {"name": "big", "count": 1024, "nodes_per_rack": 128, "nodes_per_network_group": 128,
             "memory_mb": 1048576, "gpus": 4, "node_gbs": 100, "idle_watts": 650, "max_watts": 2550, "off_watts": 40},
        ],
        "topology": "dragonfly", "file_system_gbs": 4000, "taper": 0.57,
        "published": {},
        "assumed": ["Everything: it is not modelled on one machine. Its nodes are those of mini; job sizes lie between those of the real machines."],
        "days": 14, "users": 240, "size": (5.000, 1.800), "run_scale": 1.0, "warmup": 300, "measure": 4000,
        "floor": {"rows": 4, "chassis": (2, 4), "slots": 8, "cdu": 4, "say": "Invented, like the machine: four rows of eight cabinets with 128 nodes each."},
    },
    "giant": {
        "title": "Giant: an invented cluster of 16,384 nodes, larger than any of the real ones here",
        "groups": [
            {"name": "std", "count": 12288, "nodes_per_rack": 128, "nodes_per_network_group": 256,
             "memory_mb": 262144, "gpus": 4, "node_gbs": 100, "idle_watts": 600, "max_watts": 2500, "off_watts": 40},
            {"name": "big", "count": 4096, "nodes_per_rack": 128, "nodes_per_network_group": 256,
             "memory_mb": 1048576, "gpus": 4, "node_gbs": 100, "idle_watts": 650, "max_watts": 2550, "off_watts": 40},
        ],
        "topology": "dragonfly", "file_system_gbs": 16000, "taper": 0.57,
        "published": {},
        "assumed": ["Everything: it is not modelled on one machine. Its nodes are those of mini; job sizes lie between those of the real machines."],
        "days": 14, "users": 400, "size": (6.200, 1.900), "run_scale": 1.0, "warmup": 200, "measure": 4000,
        "floor": {"rows": 8, "chassis": (2, 4), "slots": 8, "cdu": 4, "say": "Invented, like the machine: eight rows of sixteen cabinets with 128 nodes each."},
    },
}

# The networks as they are built. MACHINES above keeps what dataset 2.1 was published with, where every
# group has one way out and Perlmutter's GPU cabinets are one group each; CQLab plays on these.
#
# "links": direct links between every two groups of a dragonfly, 25 GB/s each way. "taper" follows from
# them: links x 25 GB/s x (groups - 1), over what the nodes of a group can send. "detours": what two
# groups send each other beyond their direct links goes through a third group, and takes up room there.
# "group": nodes in a network group, where that differs from above.
from . import edition as _edition                     # the beta has the invented machines only
if _edition.MACHINES is not None:
    MACHINES = {k: v for k, v in MACHINES.items() if k in _edition.MACHINES}

NETWORKS: dict[str, dict] = {}


def _as_built(name: str) -> dict:
    m, net = MACHINES[name], NETWORKS.get(name)
    if not net:
        return m
    out = json.loads(json.dumps(m))
    out["size"], out["wires"] = m["size"], {"say": net["say"], "from": list(net["published"].values()), **({"links": net["links"]} if "links" in net else {})}
    out.update({k: net[k] for k in ("taper", "detours") if k in net})
    for g in out["groups"]:
        g["nodes_per_network_group"] = net.get("group", {}).get(g["name"], g["nodes_per_network_group"])
    out["published"] = {**{k: v for k, v in m["published"].items() if "bandwidth leaves" not in k}, **net["published"]}
    about = ("dragonfly group", "bandwidth leaves", "global bandwidth")          # what was assumed about the older one
    out["assumed"] = [a for a in m["assumed"] if not any(x in a for x in about)] + net.get("assumed", [])
    return out


# The machines that are nobody's: their network is for you to choose. mini has one of its own besides, which
# it always had: one way out of every group, and nothing else.
INVENTED = ("mini", "medium", "large", "giant")
LAYOUTS = {"dragonfly": "Dragonfly", "fat_tree": "Fat tree, full bandwidth", "thin_tree": "Fat tree, 2:1", "torus": "3D torus", "hypercube": "Hypercube"}
LINK_GBS = 25              # one link of today's networks, each way: 200 Gb/s


def _block(nodes: int) -> tuple[int, int, int]:
    """Three sides of a block of so many nodes, as alike as can be, the shortest first."""
    return min(((a, b, nodes // a // b) for a in range(1, nodes + 1) if nodes % a == 0 and a ** 3 <= nodes
                for b in range(a, nodes // a + 1) if nodes // a % b == 0 and b * b <= nodes // a), key=lambda s: (s[2] - s[0], s[2] - s[1]))


def _grid(groups: int) -> tuple[int, int, int]:
    """Three sides of a grid with room for so many blocks, the longest first: without empty places if the sides are then
    not too different, or else with a few."""
    side = math.ceil(groups ** (1 / 3)) + 3
    return min(((a, b, c) for c in range(1, side) for b in range(c, side + 8) for a in (max(b, math.ceil(groups / b / c)),)),
               key=lambda s: (not (math.prod(s) == groups and max(s) < 3 * min(s)), math.prod(s) > 1.25 * groups, max(s) / min(s) if min(s) > 1 else 9 * max(s), math.prod(s)))


def grown(layout: str, groups: int) -> list[int]:
    """The grid of a torus or hypercube with this many groups. It may have places that stay empty."""
    return [2] * max(1, math.ceil(math.log2(max(2, groups)))) if layout == "hypercube" else list(_grid(groups))


def laid_out(m: dict, layout: str) -> dict:
    """This machine with another network. All of it assumed: the figures are typical, not those of a product."""
    if layout not in LAYOUTS:
        raise ValueError(f"unknown network layout '{layout}'; there are: {', '.join(LAYOUTS)}")
    m = {**json.loads(json.dumps(m)), "size": m["size"], "layout": layout}
    for k in ("detours", "grid", "faces", "wires"):
        m.pop(k, None)
    per, gbs = max(g["nodes_per_network_group"] for g in m["groups"]), m["groups"][0]["node_gbs"]
    groups = sum(math.ceil(g["count"] / g["nodes_per_network_group"]) for g in m["groups"])
    cluster = f"{groups} groups of {per} nodes"
    if layout == "dragonfly":
        links = max(1, round(0.57 * per * gbs / LINK_GBS / max(1, groups - 1)))
        m.update(topology="dragonfly", detours=True, taper=round(links * LINK_GBS * max(1, groups - 1) / (per * gbs), 4))
        say = (f"Dragonfly: {cluster}. {links} direct link{'s' if links > 1 else ''} of {LINK_GBS} GB/s between every two groups; what does not fit on them goes through a third group. "
               "As on Frontier, Aurora and most large Slingshot machines.")
    elif layout in ("fat_tree", "thin_tree"):
        m.update(topology="fat_tree", taper=1.0 if layout == "fat_tree" else 0.5)
        say = (f"Fat tree: {cluster}, each below switches of its own, all joined by a core. "
               + ("As many links lead up as down, so what nodes send evenly always fits. As on Summit, and on many InfiniBand clusters." if layout == "fat_tree"
                  else "Half as many links lead up as down, which saves switches and cables. Common on InfiniBand and Ethernet clusters."))
    elif layout == "torus":
        sides, grid = _block(per), _grid(groups)                       # the long way through the grid is the short way through a block
        faces = [per // s for s in sides]
        m.update(topology="torus", grid=list(grid), faces=faces, taper=round(2 * sum(faces) / (3 * per), 4))
        say = (f"3D torus: {' x '.join(str(a * b) for a, b in zip(grid, sides))} nodes, each linked to its six neighbours and around the edges. No switches between. Here in {grid[0]} x {grid[1]} x {grid[2]} blocks of "
               f"{sides[0]} x {sides[1]} x {sides[2]} nodes. Traffic passes through all blocks on its way. Assumed: a link carries a third of what a node can send. As on Titan and Blue Waters; Fugaku and Blue Gene/Q have more dimensions.")
    else:
        grid = grown(layout, groups)
        m.update(topology="hypercube", grid=grid, faces=[1] * len(grid), taper=round(0.25 * len(grid), 4))
        say = (f"Hypercube of {len(grid)} dimensions: {cluster}, each linked to {len(grid)} others, whose number differs in one binary digit. Traffic passes through up to {len(grid) - 1} groups on its way. "
               "Assumed: towards each neighbour, links for a quarter of what the group's nodes can send. As on NASA's Pleiades.")
    m["wires"] = {"say": say, "from": [], **({"links": links} if layout == "dragonfly" else {})}
    return m


# How nodes differ and heat up, on every machine. Nodes differ as GPUs of one model do on five
# clusters (Sinha et al., SC22): 8% between the usual extremes, a few up to 1.5 times slower; how
# many are that slow is ours. Heat and bursts are assumed. PUE: Summit's average was 1.11.
COMMON_PERFORMANCE = {
    "node_speed": {"spread": 0.015, "seed": 11, "slow_fraction": 0.01, "slow_factor": 0.8},
    "cross_group_penalty": 0.05,
    # Traffic and file access come in bursts: links wait well before they are full on average.
    "network_burst_cv": 1.0, "file_system_burst_cv": 1.5,
    # Temperatures at full node power: 25 + 4 (far end of the room) + rack + node
    # rise = about 80 C, 5 below the limit.
    "thermal": {"supply_c": 25, "inlet_gradient_c": 4, "rack_rise_c": 6, "node_rise_c": 45,
                "throttle_c": 85, "slowdown_per_c": 0.02, "min_speed": 0.5},
}


PUE = 1.1                  # a watt of cooling and losses for every ten that the nodes draw


def machine_spec(machine: str | dict) -> dict:
    """By name: "mini", or with another network "mini-torus"."""
    return (AS_BUILT.get(machine) or VARIANTS[machine]) if isinstance(machine, str) else machine


AS_BUILT = {name: laid_out(MACHINES[name], "dragonfly") if name in INVENTED[1:] else _as_built(name) for name in MACHINES}
VARIANTS = {f"{name}-{layout}": laid_out(MACHINES[name], layout) for name in INVENTED for layout in LAYOUTS}


def known(machine) -> bool:
    return isinstance(machine, str) and (machine in MACHINES or machine in VARIANTS)


def base_of(machine: str) -> str:
    """The machine without its network: the jobs are the same on all networks."""
    return machine.split("-")[0] if machine in VARIANTS else machine


def scenario_spec(scenario: str | dict) -> dict:
    return SCENARIOS[scenario] if isinstance(scenario, str) else scenario


def sized(machine: str, nodes: int) -> dict:
    """The same kind of machine with this many nodes; the last network group may be a small
    one. The file system grows with it, and typical jobs more slowly than it (our assumption)."""
    m = json.loads(json.dumps(machine_spec(machine)))
    ratio = nodes / sum(g["count"] for g in m["groups"])
    for g in m["groups"][1:]:
        g["count"] = max(1, round(g["count"] * ratio))
    m["groups"][0]["count"] = max(1, nodes - sum(g["count"] for g in m["groups"][1:]))
    for g in m["groups"]:                                 # half a machine in one group would have no network
        while g["count"] <= g["nodes_per_network_group"] and g["nodes_per_network_group"] >= 8 and nodes < 2 * g["nodes_per_network_group"]:
            g["nodes_per_network_group"] //= 2
            g["nodes_per_rack"] = min(g["nodes_per_rack"], g["nodes_per_network_group"])
    m["file_system_gbs"] = round(m["file_system_gbs"] * ratio, 3)
    m["size"] = (max(0.5, m["size"][0] + 0.6 * math.log2(ratio)), m["size"][1])
    rows = m["floor"]["rows"]
    m["floor"] = {**m["floor"], "rows": max(1, round((len(rows) if isinstance(rows, list) else rows) * math.sqrt(ratio))), "say": m["floor"]["say"] + " Resized, so the rows are assumed."}
    if "layout" in m:
        m = laid_out(m, m["layout"])
    elif "wires" in m:
        m["wires"]["say"] = f"Resized: a smaller or larger {m['topology'].replace('_', ' ')} of the same kind, with groups of {' and '.join(str(g['nodes_per_network_group']) for g in m['groups'])} nodes."
        m["wires"].pop("links", None)
    m["title"] += f", resized to {sum(g['count'] for g in m['groups']):,} nodes"
    m["like"] = base_of(machine)
    return m


def build_system(name: str | dict, m: dict | None = None) -> dict:
    """`m`: its figures, if not as machine_spec has them."""
    m = m or machine_spec(name)
    hottest = max(m["groups"], key=lambda g: g["max_watts"])
    rack_kw = hottest["max_watts"] * hottest["nodes_per_rack"] / 1000.0
    t = COMMON_PERFORMANCE["thermal"]
    system = {
        "name": f"syn_{name if isinstance(name, str) else m['like']}",
        "about": {
            "synthetic": "A model for simulation, not a measurement of any machine.",
            "title": m["title"],
            "published": m["published"],
            "assumed": m["assumed"] + ["node speed spread, temperatures and throttling",
                                       "burstiness of traffic", "power usage effectiveness"],
            "generator": f"tools/make_synthetic.py {VERSION}",
        },
        "allocation": "exclusive",
        "allocator": "first_fit",
        "power": {"pue": PUE},
        "node_groups": [dict({"procs": 1}, **g) for g in m["groups"]],
        "performance": {
            "network": {"topology": m["topology"], "node_gbs": m["groups"][0]["node_gbs"], "taper": m["taper"],
                        "cross_group_penalty": COMMON_PERFORMANCE["cross_group_penalty"],
                        "burst_cv": COMMON_PERFORMANCE["network_burst_cv"], **({"detours": True} if m.get("detours") else {}), **({"grid": m["grid"], "faces": m["faces"]} if m.get("grid") else {})},
            "file_system": {"gbs": m["file_system_gbs"], "burst_cv": COMMON_PERFORMANCE["file_system_burst_cv"]},
            "node_speed": COMMON_PERFORMANCE["node_speed"],
            "thermal": {
                "supply_c": t["supply_c"], "inlet_gradient_c": t["inlet_gradient_c"],
                "rack_c_per_kw": round(t["rack_rise_c"] / rack_kw, 6),
                "c_per_watt": round(t["node_rise_c"] / hottest["max_watts"], 6),
                "throttle_c": t["throttle_c"], "slowdown_per_c": t["slowdown_per_c"], "min_speed": t["min_speed"],
            },
        },
    }
    if "queues" in m:
        system["queues"] = m["queues"]
    return system


# --------------------------------------------------------------------------- #
# Applications: what a job of each kind asks of the machine
# --------------------------------------------------------------------------- #
#   comm    share of its nominal run time spent communicating: between these, evenly
#   inject  how much of the node's bandwidth it uses while it communicates: the middle one
#   io      share of its nominal run time spent on files, at files GB/s per node
#   power   typical place of its nodes between idle (0) and maximum (1) draw, on a machine
#           like Marconi100 or Polaris; "drive" of a machine says how much harder its jobs work it
#   memory  share of the standard node's memory: the middle one
#   size    factor on the machine's typical job size (log2 nodes); run: median run time, s
#
# No trace tells these for a kind of application. The order among the kinds is ours. Their level
# and spread are set so that all jobs together are as measured elsewhere: see MEASURED.

APPS: dict[str, dict] = {
    "halo_cfd":    dict(pattern="neighbor", comm=(0.15, 0.75), inject=0.0060, io=(0.02, 0.08), files=(0.3, 1.2), power=0.13, memory=0.22, size=1.2, run=2000),
    "spectral":    dict(pattern="uniform",  comm=(0.15, 0.75), inject=0.0090, io=(0.01, 0.05), files=(0.3, 1.2), power=0.14, memory=0.2, size=0.9, run=2400),
    "ai_training": dict(pattern="uniform",  comm=(0.05, 0.45), inject=0.0090, io=(0.05, 0.15), files=(0.3, 1.5), power=0.21, memory=0.25, size=1.0, run=4200),
    "molecular":   dict(pattern="neighbor", comm=(0.10, 0.50), inject=0.0040, io=(0.01, 0.04), files=(0.2, 0.7), power=0.155, memory=0.07, size=0.75, run=2400),
    "ensemble":    dict(pattern="uniform",  comm=(0.00, 0.06), inject=0.0020, io=(0.02, 0.12), files=(0.2, 0.7), power=0.135, memory=0.13, size=0.0, run=300),
    "analytics":   dict(pattern="uniform",  comm=(0.05, 0.30), inject=0.0030, io=(0.15, 0.40), files=(0.3, 1.5), power=0.055, memory=0.30, size=0.3, run=500),
    "debug":       dict(pattern="uniform",  comm=(0.00, 0.20), inject=0.0020, io=(0.00, 0.10), files=(0.1, 0.3), power=0.028, memory=0.08, size=0.15, run=45),
}
# How much programs of one kind differ from each other (log-normal, log): a few send or keep very
# much, most very little. Nobody fills a node beyond 97% of its memory.
# The most of a fortnight's work one user had on Polaris, Aurora or Marconi100 (64 fortnights): 45%.
# Allocations and fair share keep one project from taking a machine; without a limit our heaviest user took up to 93%.
MOST_OF_ONE = 0.45
DIFFER = {"inject": 1.7, "memory": 1.25, "power": 0.4, "files": 0.4}
MOST_MEMORY = 0.97


def traits(d: "Dice", kind: str, s: dict | None = None, drive: float = 1.0) -> dict:
    """What one program of this kind does, in shares of what a node has."""
    a, s = APPS[kind], s or {}
    return {"comm": min(0.85, d.u(*a["comm"]) * s.get("comm_scale", 1.0)),
            "inject": min(1.0, d.lognormal(a["inject"], DIFFER["inject"]) * s.get("traffic", 1.0)),
            "io": d.u(*a["io"]), "files": d.lognormal(math.sqrt(a["files"][0] * a["files"][1]), DIFFER["files"]),
            "power": min(1.0, d.lognormal(a["power"], DIFFER["power"]) * s.get("power_scale", 1.0) * drive),
            "memory": min(MOST_MEMORY, d.lognormal(a["memory"], DIFFER["memory"]))}


# How users behave, whatever they run. Fitted to what was submitted (never to how it
# was scheduled) on Polaris, Aurora and PM100 together, in windows of two weeks: see
# realism.py and docs/SYNTHETIC_DATASET.md. A machine may have habits of its own (MACHINES).
HABITS = {
    "user_slope": 1.297,           # how steeply activity falls from the busiest user to the next
    "run_level": 1.422,            # run times relative to the kinds' own
    "program_run": 1.853,          # spread (log) of a program's usual run time around its kind's
    "campaign_run": 0.076,         # ... of a campaign's around its program's
    "steady": (0.016, 0.066),      # ... of a job's around its campaign's: a program's habit, between these
    "broken": 0.329,               # share of campaigns whose jobs all end early: tests, mistakes, nothing to do
    "crash": 0.065,                # share of other jobs that do
    "early_end": (16.38, 0.824),   # seconds until then: median and spread (log)
    "campaign_size": 0.215,        # jobs submitted in a row, relative to the kinds' own
    "one_node": 0.182,             # share of programs that never use more than one node
    "powers": 0.619,               # share of sizes that are rounded to a power of two
    "asks": (1.878, 0.738),        # how many times the time usually needed a user asks for: median and spread (log)
    "day_mood": 0.203,             # busy and quiet days, beyond the weekly rhythm (log)
    # Users who react: measured as submissions soon after one's own job ended, beyond what chance gives.
    "reacts": 0.35,             # share of campaigns sent only when the user's previous one has ended
    "thinks": (300.0, 1.5),     # seconds in between: median and spread (log)
}
# Weights of the users' programs. Set so that a third of the node-hours goes to "spectral", as to density functional
# theory at NERSC and on ARCHER, and about as much to grid codes; the rest is our estimate.
DEFAULT_MIX = {"halo_cfd": 9, "spectral": 15, "ai_training": 5, "molecular": 9, "ensemble": 27, "analytics": 14, "debug": 21}
WALLTIMES = [600, 900, 1800, 3600, 7200, 10800, 14400, 21600, 28800, 43200, 64800, 86400]

# Share of a day's submissions per hour: the mean of Marconi100, Fugaku, Polaris, Aurora and Mira, the last three shifted
# to the daytime of the first, as their logs do not say the hour. And of a week's per day, Monday first: the four with enough weeks.
HOURS = [2.8, 2.1, 1.7, 1.5, 1.3, 1.4, 1.7, 2.2, 3.2, 5.1, 6.2, 6.8, 6.0, 6.1, 6.9, 7.4, 7.2, 6.4, 5.2, 4.1, 3.9, 3.9, 3.7, 3.2]
WEEKDAYS = [1.15, 1.2, 1.2, 1.15, 1.2, 0.6, 0.5]


# --------------------------------------------------------------------------- #
# Scenarios
# --------------------------------------------------------------------------- #

def daily(mean: float, swing: float) -> list[float]:
    """24 hourly values around `mean`, highest at 15:00."""
    return [round(mean + swing * math.cos(2 * math.pi * (h - 15) / 24), 3) for h in range(24)]


def weekly_speed(busy: float = 0.88, bad: float = 0.65) -> list[float]:
    """168 hourly system speeds: busy working hours, a bad Wednesday, calm nights."""
    out = []
    for h in range(168):
        day, hour = divmod(h, 24)
        speed = 1.0
        if day < 5 and 9 <= hour < 18:
            speed = busy
        if day == 2 and 11 <= hour < 17:
            speed = bad
        out.append(speed)
    return out


def heat_wave(usual: float = 25, warmer: float = 12.0) -> list[float]:
    """Two weeks of hourly coolant temperature, 12 C warmer in days 4 to 8."""
    out = []
    for h in range(14 * 24):
        day = h / 24.0
        wave = warmer * math.exp(-((day - 6.0) / 1.6) ** 2)
        out.append(round(usual + 3 * math.cos(2 * math.pi * (h % 24 - 15) / 24) + wave, 2))
    return out


GRID = {"price_per_kwh": [round(v, 4) for v in daily(0.08, 0.04)],
        "carbon_g_per_kwh": [round(v, 1) for v in daily(330, -140)],   # cleanest in the afternoon sun
        "temperature_c": daily(18, 7)}

SCENARIOS: dict[str, dict] = {
    "baseline": dict(
        shows="An ordinary two weeks: day and night, campaigns, mixed applications. The reference for the others."),
    "burst": dict(
        shows="The same work arriving in large campaigns: long quiet spells, then hundreds of jobs in minutes.",
        campaign=8.0),
    "capability": dict(
        shows="Very large jobs (a quarter to all of the machine) among ordinary ones: draining and backfilling.",
        load=0.80, capability=0.02),
    "many_small": dict(
        shows="High-throughput work: thousands of one- and two-node jobs of a few minutes.",
        mix={"ensemble": 70, "debug": 20, "analytics": 10}, size_scale=0.7, run_scale=2.0, load=0.70, days=2),
    "network_heavy": dict(
        shows="A stress test: jobs that send twenty times what was measured, on a strongly tapered network. Where a job lands decides how long it runs.",
        mix={"spectral": 45, "ai_training": 25, "halo_cfd": 20, "ensemble": 10}, comm_scale=1.35, traffic=20,
        system={"performance": {"network": {"taper": 0.2, "cross_group_penalty": 0.15}}}, taper=0.2),
    "noisy_neighbor": dict(
        shows="A few all-to-all giants share the network with many jobs that only need a little of it.",
        mix={"halo_cfd": 35, "molecular": 35, "ensemble": 25, "spectral": 5}, giants=0.015,
        system={"performance": {"network": {"taper": 0.2, "cross_group_penalty": 0.10}}}, taper=0.2),
    "slow_nodes": dict(
        shows="Spatial variation: nodes differ by 4% and one in twelve runs at 60%; a job is as fast as its slowest node.",
        system={"performance": {"node_speed": {"spread": 0.04, "slow_fraction": 0.08, "slow_factor": 0.6}}}),
    "temporal": dict(
        shows="Variation over time: the whole system slows in working hours, badly on Wednesdays, and walltimes are tight.",
        tight=True, system={"performance": {"system_speed": {"values": weekly_speed(), "step_seconds": 3600}}}),
    "heat_wave": dict(
        shows="Cooling under stress: power-hungry jobs, and coolant 12 C warmer in mid-trace; hot racks throttle.",
        mix={"ai_training": 40, "molecular": 25, "halo_cfd": 15, "ensemble": 12, "debug": 8}, power_scale=3.6, hot=True,
        system={"performance": {"thermal": {"supply_c": {"values": heat_wave(), "step_seconds": 3600}, "inlet_gradient_c": 8}}}),
    "io_storm": dict(
        shows="Data-heavy jobs share one file system: the more of them run at once, the longer each takes.",
        mix={"analytics": 40, "ai_training": 25, "halo_cfd": 20, "ensemble": 15}, io_scale=1.6, run_scale=3.0,
        system={"performance": {"file_system": {"gbs": 0.35}}}, files=True),
    "power_cap": dict(
        shows="A site limit on power that binds when the machine fills, with prices and grid carbon that follow the day.",
        cap=0.34, system={"power": {"facility": GRID}}),
    "memory_tiers": dict(
        shows="A quarter of the machine has big memory and a fifth of the work needs it.",
        big_memory=0.2, only=INVENTED),
    "failures": dict(
        shows="Nodes fail and come back; interrupted jobs start over.",
        node_events={"failures": {"mtbf_hours": 1500, "mttr_hours": 8, "seed": 5}}),
    "bad_estimates": dict(
        shows="Users ask for far more time than they need, so reservations are made on fiction.",
        estimate=6.0),
    "everything": dict(
        shows="All of it together: tapered network, uneven and hot nodes, a daily slowdown, a power cap, failures.",
        mix={"halo_cfd": 18, "spectral": 18, "ai_training": 18, "molecular": 14, "ensemble": 16, "analytics": 8, "debug": 8},
        big_memory=0.1, cap=0.55, power_scale=2.4, hot=True, giants=0.005, taper=0.25, traffic=10,
        system={"power": {"facility": GRID},
                "performance": {"network": {"taper": 0.25, "cross_group_penalty": 0.10},
                                "node_speed": {"spread": 0.03, "slow_fraction": 0.04, "slow_factor": 0.7},
                                "system_speed": {"values": weekly_speed(), "step_seconds": 3600},
                                "thermal": {"supply_c": {"values": heat_wave(), "step_seconds": 3600}}}},
        node_events={"failures": {"mtbf_hours": 4000, "mttr_hours": 8, "seed": 5}}),
}


# Scenarios that contradict each other: both set the same thing, in different ways. Only one of a
# group can be in a combination.
CONTRARY = {
    "network": ("network_heavy", "noisy_neighbor"),       # everybody talks a lot, or a few giants do
    "job sizes": ("many_small", "capability"),            # thousands of tiny jobs, or some that take the machine
    "time asked for": ("temporal", "bad_estimates"),      # hardly more than needed, or far too much
}
ALONE = ("baseline", "everything")                        # nothing special, and all of it at once


def combined(names: tuple | list) -> dict:
    """Several scenarios at once, as one. What only one of them sets is kept. Where several bring
    their own applications, the kinds of job are mixed in equal parts, and what stretches or shrinks
    those jobs is the geometric mean."""
    parts = [json.loads(json.dumps(SCENARIOS[n])) for n in names]
    if len(parts) == 1:
        return parts[0]
    out: dict = {"shows": "At once: " + ", ".join(n.replace("_", " ") for n in names) + "."}
    mixes = [p for p in parts if "mix" in p]
    if len(mixes) == 1:
        out["mix"] = mixes[0]["mix"]
    elif mixes:
        share = {k: sum(p["mix"].get(k, 0) / sum(p["mix"].values()) for p in mixes) / len(mixes) for k in DEFAULT_MIX}
        out["mix"] = {k: round(100 * v, 3) for k, v in share.items() if v}
    for key in ("run_scale", "size_scale"):
        values = [p.get(key, 1.0) for p in mixes]
        if any(v != 1.0 for v in values):
            out[key] = values[0] if len(values) == 1 else round(math.prod(values) ** (1 / len(values)), 4)
    for key in ("comm_scale", "io_scale", "power_scale", "campaign", "estimate", "capability", "giants", "big_memory", "load", "traffic"):
        values = [p[key] for p in parts if key in p]
        if values:
            out[key] = max(values)
    for key, choose in (("days", min), ("tight", any), ("files", any), ("hot", any)):
        values = [p[key] for p in parts if key in p]
        if values:
            out[key] = choose(values)
    for p in parts:
        for key in ("system", "node_events"):
            if key in p:
                out[key] = _together(out.get(key, {}), p[key])
        if "cap" in p:
            out["cap"] = p["cap"]
    if "cap" in out and out.get("power_scale", 1.0) != 1.0:      # jobs that draw more under the same cap: as tight as it was
        low, high = watts(MACHINES["mini"])
        out["cap"] = min(1.0, (PUE * low + (out["cap"] * high - PUE * low) * out["power_scale"]) / high)
    return out


def _together(a: dict, b: dict) -> dict:
    out = dict(a)
    for k, v in b.items():
        out[k] = _together(out[k], v) if isinstance(v, dict) and isinstance(out.get(k), dict) else v
    return out


def on(machine: str | dict, scenario: str | dict) -> dict:
    """The scenario as it is on this machine. Jobs, power, memory and traffic follow the machine by
    themselves: they are shares of what its nodes have. Three things are set here so that a scenario
    is as hard on one machine as on another:

      network   the bandwidth that leaves a group shrinks by the same part of the machine's own
      cap       the power left above an idle machine is the same part of what its nodes can add,
                for jobs that drive them as hard as on that machine
      power     where jobs are made to run hot, they do so as hot on every machine (see hotter)
      failures  the machine as a whole fails as often: a node of a large one far more rarely
    """
    m, small, s = machine_spec(machine), MACHINES["mini"], json.loads(json.dumps(scenario_spec(scenario)))
    net = s.get("system", {}).get("performance", {}).get("network", {})
    if "taper" in net:
        net["taper"] = round(net["taper"] * m["taper"] / small["taper"], 4)
    before = s.get("power_scale", 1.0)
    s = hotter(m, s)
    if "cap" in s:
        idle, peak = watts(m)
        low, high = watts(small)
        harder = m.get("drive", 1.0) * s.get("power_scale", 1.0) / before
        if m is not small:                                # the cap is on what the site draws, cooling included
            left = (s["cap"] * high - PUE * low) / (high - low) * harder
            s["cap"] = min(1.0, (PUE * idle + left * (peak - idle)) / peak)
    failures = s.get("node_events", {}).get("failures")
    if failures:
        failures["mtbf_hours"] = round(failures["mtbf_hours"] * nodes_of(m) / nodes_of(small))
    return s


def hotter(m: dict, s: dict) -> dict:
    """A scenario whose jobs run hot (heat wave, everything) sets how hard, the same on every machine. Elsewhere
    its power_scale is on top of what jobs usually draw on that machine, and so it is afterwards."""
    if s.get("hot"):
        s = {k: v for k, v in s.items() if k != "hot"}
        s["power_scale"] = round(max(1.0, s.get("power_scale", 1.0) / m.get("drive", 1.0)), 4)
    return s


def has_large_nodes(machine: str | dict) -> bool:
    """Whether some nodes have more memory than the rest, for the same jobs to use."""
    m = machine_spec(machine)
    return "queues" not in m and len({g["memory_mb"] for g in m["groups"]}) > 1


def cabinets_of(m: dict) -> int:
    return sum(math.ceil(g["count"] / g["nodes_per_rack"]) for g in m["groups"])


def nodes_of(m: dict) -> int:
    return sum(g["count"] for g in m["groups"])


def watts(m: dict) -> tuple[float, float]:
    """(idle, peak) of all its nodes."""
    return sum(g["count"] * g["idle_watts"] for g in m["groups"]), sum(g["count"] * g["max_watts"] for g in m["groups"])


# What is generated by default: every scenario on the mini machine, and for each
# DOE-like machine the baseline and the scenario it illustrates best.
DEFAULT_SET = [("mini", s) for s in SCENARIOS]
DEFAULT_SET = [("mini", s) for s in SCENARIOS]


# --------------------------------------------------------------------------- #
# Workload
# --------------------------------------------------------------------------- #

class Dice:
    """Every distribution from random.random() alone (see the module notes)."""

    def __init__(self, seed_text: str):
        self.r = random.Random(int.from_bytes(hashlib.sha256(seed_text.encode()).digest()[:8], "big"))

    def u(self, a: float = 0.0, b: float = 1.0) -> float:
        return a + (b - a) * self.r.random()

    def normal(self) -> float:
        return math.sqrt(-2.0 * math.log(1.0 - self.r.random())) * math.cos(2.0 * math.pi * self.r.random())

    def lognormal(self, median: float, sigma: float) -> float:
        return median * math.exp(sigma * self.normal())

    def pick(self, weights: dict):
        x = self.r.random() * sum(weights.values())
        for key, w in weights.items():
            x -= w
            if x < 0:
                return key
        return key

    def index(self, cumulative: list[float]) -> int:
        x = self.r.random() * cumulative[-1]
        lo, hi = 0, len(cumulative) - 1
        while lo < hi:
            mid = (lo + hi) // 2
            if cumulative[mid] > x:
                hi = mid
            else:
                lo = mid + 1
        return lo


def running_sum(values: list[float]) -> list[float]:
    out, total = [], 0.0
    for v in values:
        total += v
        out.append(total)
    return out


def typical_nodes(d: Dice, app: dict, mu: float, sigma: float, limit: int, scale: float, rounded: float) -> int:
    """Log-normal in powers of two; this share of them lands exactly on one. What the machine could not hold is drawn again."""
    for _ in range(12):
        x = mu * app["size"] + sigma * d.normal() * (1.0 if app["size"] >= 0.5 else 0.45)
        n = 2.0 ** max(0.0, x) * scale
        n = 2 ** round(math.log2(n)) if n >= 1 and d.u() < rounded else round(n)
        if n <= limit:
            break
    return max(1, min(limit, int(n)))


LOAD = 0.75               # work offered, as a share of what a machine could do, unless the machine or scenario says otherwise


def usual_load(machine) -> float:
    return machine_spec(machine).get("load", LOAD)


def walltime_habit(d: Dice, s: dict, asks: tuple = None) -> float:
    usual = d.lognormal(*(asks or HABITS["asks"]))
    return 1.05 + 0.15 * min(usual, 3.0) / 3.0 if s.get("tight") else usual * s.get("estimate", 1.0)


# The settings that shape jobs. A scenario with none of them runs the baseline's trace.
WORKLOAD_KEYS = {"mix", "comm_scale", "load", "campaign", "capability", "giants", "big_memory", "size_scale",
                 "run_scale", "tight", "estimate", "days", "power_scale", "io_scale", "reacts", "traffic"}


def trace_scenario(scenario: str) -> str:
    return scenario if WORKLOAD_KEYS & set(SCENARIOS[scenario]) else "baseline"


def build_jobs(machine: str | dict, scenario: str | dict, seed: int, days: int | None = None) -> list[dict]:
    """days: for longer than usual, which is another draw."""
    m, s = machine_spec(machine), hotter(machine_spec(machine), scenario_spec(scenario))
    machine = machine if isinstance(machine, str) else m["like"]
    # The seed does not name the scenario, and walltime habits have dice of their
    # own: scenarios share users, sizes and run times wherever their settings
    # allow, so a difference in results comes from what the scenario changes.
    d = Dice(f"cqtwin-synthetic/{DRAWS}/{machine}/{seed}")
    habits = Dice(f"cqtwin-synthetic/{DRAWS}/{machine}/{seed}/walltimes")
    moods = Dice(f"cqtwin-synthetic/{DRAWS}/{machine}/{seed}/moods")
    ways = {**HABITS, **m.get("habits", {})}
    days = days or s.get("days", m["days"])
    horizon = days * DAY
    mood = [math.exp(ways["day_mood"] * moods.normal()) for _ in range(days)]
    profile = running_sum([HOURS[h % 24] * WEEKDAYS[(h // 24) % 7] * mood[h // 24] for h in range(days * 24)])
    mix = s.get("mix", DEFAULT_MIX)
    mu, sigma = m["size"]
    partitions = m["groups"] if "queues" in m else [None]

    users = []
    for k in range(m["users"]):
        apps = []
        for _ in range(1 + int(d.u(0, 3))):
            kind = d.pick(mix)
            a = APPS[kind]
            apps.append({
                "kind": kind, **traits(d, kind, s, m.get("drive", 1.0)),
                "run": min(86400.0, d.lognormal(a["run"] * ways["run_level"], ways["program_run"]) * m["run_scale"] * s.get("run_scale", 1.0)),
                "steady": math.exp(d.u(math.log(ways["steady"][0]), math.log(ways["steady"][1]))),
                "single": d.u() < ways["one_node"],
                "part": int(d.u(0, len(partitions))),
                "size_bias": 2.0 ** (0.8 * d.normal()),         # larger programs keep more in each node's memory, as on ARCHER
                # How much longer than needed this user asks for, as a habit.
                "factor": walltime_habit(habits, s, ways["asks"]),
            })
        for a in apps:
            a["memory"] = min(MOST_MEMORY, a["memory"] * a["size_bias"] ** 0.9)
        users.append({"id": k + 1, "group": 1 + k % max(1, m["users"] // 8), "apps": apps, "weight": 1.0 / (k + 1) ** ways["user_slope"]})
    cumulative = running_sum([u["weight"] for u in users])

    # Work is added campaign by campaign until the offered load is reached,
    # separately for each partition.
    load = s.get("load", usual_load(m))
    target = [load * horizon * (g["count"] if g else sum(x["count"] for x in m["groups"])) for g in partitions]
    work = [0.0] * len(partitions)
    jobs: list[dict] = []
    campaigns: dict[int, list[list[dict]]] = {}       # of each user
    theirs: dict[int, float] = {}                     # work of each user
    most = s.get("most_of_one", MOST_OF_ONE) * sum(target)
    guard = 0
    while any(w < t for w, t in zip(work, target)) and guard < 4000000:
        guard += 1
        user = users[d.index(cumulative)]
        if theirs.get(user["id"], 0.0) >= most:
            continue                            # has had all one user may have
        app = user["apps"][int(d.u(0, len(user["apps"])))]
        p = app["part"]
        if work[p] >= target[p]:
            p = next(i for i in range(len(partitions)) if work[i] < target[i])
        g = partitions[p] or m["groups"][0]
        machine_nodes = g["count"] if partitions[p] else sum(x["count"] for x in m["groups"])
        kind = APPS[app["kind"]]

        special = d.u()
        capability = special < s.get("capability", 0.0)
        giant = not capability and special < s.get("capability", 0.0) + s.get("giants", 0.0)
        big_memory = d.u() < s.get("big_memory", 0.0)
        if capability:
            nodes = int(machine_nodes * d.u(0.25, 1.0))
        elif giant:
            nodes = max(2, int(machine_nodes * d.u(0.15, 0.35)))
        else:
            nodes = typical_nodes(d, kind, mu, sigma, machine_nodes, app["size_bias"] * s.get("size_scale", 1.0), ways["powers"])
            nodes = 1 if app["single"] else nodes
        if big_memory:
            nodes = min(nodes, m["groups"][-1]["count"] // 2)

        count = 1
        if not capability and not giant:
            mean = (6.0 if kind["size"] < 0.5 else 2.0) * ways["campaign_size"] * s.get("campaign", 1.0)
            count = max(1, min(600, int(d.lognormal(mean, 1.3))))
        if capability or giant:
            count = 1
        hour = d.index(profile)
        at = (hour + d.u()) * 3600.0
        special = capability or giant
        base_run = d.lognormal(3600.0, 0.6) if special else app["run"] * math.exp(ways["campaign_run"] * d.normal())
        # Users ask by what the program usually takes, not by what this run will take.
        wanted = base_run * 1.3 * d.u(1.3, 2.5) if special else app["run"] * 1.3 * app["factor"]
        walltime = next((w for w in WALLTIMES if w >= wanted), WALLTIMES[-1])
        broken = not special and d.u() < ways["broken"]

        campaign: list[dict] = []
        for _ in range(count):
            run = base_run * math.exp((0.25 if special else app["steady"]) * d.normal())
            state = "completed"
            if broken or d.u() < (0.03 if special else ways["crash"]):
                run = min(run, d.lognormal(*ways["early_end"]))
                state = "failed" if moods.u() < 0.4 else "completed"      # most short jobs end well, as in PM100
            work[p] += run * nodes              # before any timeout: walltimes must not change the job list
            theirs[user["id"]] = theirs.get(user["id"], 0.0) + run * nodes
            whole = run                         # without the limit: when users come must not depend on it either
            if run >= walltime:
                run, state = walltime, "timeout"
            run = max(1, int(run))
            comm = 0.0 if nodes == 1 else (d.u(0.5, 0.8) if giant else app["comm"])
            inject = d.u(0.85, 1.0) if giant else app["inject"]
            idle, peak = g["idle_watts"], g["max_watts"]
            level = min(1.0, app["power"] * math.exp(m.get("power_spread", 0.3) * d.normal()))
            watts = nodes * (idle + level * (peak - idle))
            std_memory = g["memory_mb"]
            memory = int(app["memory"] * std_memory / 1024) * 1024
            if big_memory:
                memory = int(d.u(1.1, 3.0) * std_memory / 1024) * 1024
            campaign.append({
                "submit": int(at), "whole": max(1, int(whole)), "run": run, "nodes": nodes, "walltime": walltime, "user": user["id"],
                "group": user["group"], "queue": p + 1, "state": state, "kind": "all_to_all" if giant else app["kind"],
                "gpus": nodes * g["gpus"], "memory": max(1024, memory), "power": watts,
                "peak": min(nodes * peak, watts * (1.0 + d.lognormal(0.15, 1.0))),
                # Averaged over the run: it sends only while it communicates.
                "net": comm * inject * g["node_gbs"], "comm": comm,
                "io": min(1.0 - comm, app["io"] * s.get("io_scale", 1.0)), "files": app["files"],
                "pattern": "uniform" if giant else kind["pattern"],
            })
            at += d.lognormal(5.0, 1.4)
            if work[p] >= target[p] or theirs[user["id"]] >= most:
                break                           # a last big campaign must not overshoot the load, nor one user's share
        jobs += campaign
        campaigns.setdefault(user["id"], []).append(campaign)
    react(campaigns, Dice(f"cqtwin-synthetic/{DRAWS}/{machine}/{seed}/reactions"), horizon, s.get("reacts", ways["reacts"]))
    jobs.sort(key=lambda j: (j["submit"], j["user"], j["nodes"]))
    origin = jobs[0]["submit"]
    for j in jobs:
        j["submit"] -= origin
    return jobs


def react(campaigns: dict[int, list[list[dict]]], d: Dice, horizon: float, share: float) -> None:
    """Some users look at a result before they send the next jobs. The trace then says
    so (SWF fields 17 and 18), and has them where they would come if nobody ever waited."""
    for mine in campaigns.values():
        mine.sort(key=lambda c: c[0]["submit"])
        before = None
        for campaign in mine:
            if before is not None and d.u() < share:
                last = max(before, key=lambda j: j["submit"] + j["whole"])
                first = last["submit"] + last["whole"] + int(d.lognormal(*HABITS["thinks"]))
                if first < horizon:
                    shift = first - campaign[0]["submit"]
                    for j in campaign:
                        j["submit"] += shift
                        j["after"], j["think"] = last, j["submit"] - last["submit"] - last["run"]
            before = campaign


FIELDS = "power_w max_power_w nodes gpus mem_per_node_mb net_gbs comm_frac comm_pattern end_state x_app io_gbs io_frac"
UNITS = "W W count count MB GB/s share text text text GB/s share"
STATUS = {"completed": 1, "failed": 0, "timeout": 0}


def trace_text(machine: str | dict, scenario: str | dict, seed: int, jobs: list[dict]) -> str:
    m, s = machine_spec(machine), scenario_spec(scenario)
    total = sum(g["count"] for g in m["groups"])
    names = [x if isinstance(x, str) else "custom" for x in (machine, scenario)]
    out = [
        "; Version: 2.2",
        f"; Computer: SYNTHETIC ({m['title']})",
        "; Note: Generated data. No job here ever ran on any machine.",
        f"; Note: {s['shows']}",
        "; Note: procs are nodes. Run time is nominal: every node at speed 1, no congestion, no throttling.",
        f"; Generator: tools/make_synthetic.py {VERSION} --machine {names[0]} --scenario {names[1]} --seed {seed}",
        "; UnixStartTime: 1767571200",
        f"; MaxNodes: {total}",
        f"; MaxProcs: {total}",
        "; ExtVersion: 1",
        f"; ExtFields: {FIELDS}",
        f"; ExtUnits: {UNITS}",
    ]
    return "\n".join(out + trace_lines(jobs)) + "\n"


def trace_lines(jobs: list[dict]) -> list[str]:
    """One line a job, numbered in this order. "after" is the job (dict) it follows."""
    out = []
    number = {id(j): i for i, j in enumerate(jobs, start=1)}
    for i, j in enumerate(jobs, start=1):
        out.append(
            f"{i} {j['submit']} -1 {j['run']} {j['nodes']} -1 -1 {j['nodes']} {j['walltime']} -1 {STATUS[j['state']]} "
            f"{j['user']} {j['group']} -1 {j['queue']} -1 {number.get(id(j.get('after')), -1)} {j['think'] if id(j.get('after')) in number else -1} "
            f"{j['power']:.0f} {j['peak']:.0f} {j['nodes']} {j['gpus']} {j['memory']} {j['net']:.3f} {j['comm']:.4f} "
            f"{j['pattern']} {j['state']} {j['kind']} {j['io'] * j['files']:.4f} {j['io']:.4f}")
    return out


def varied(text: str, machine: str | dict, seed, run: float, network: float, power: float) -> str:
    """A trace whose jobs differ more from each other: one job's run time, the time it spends on the
    network and its power above idle are each multiplied by a factor of its own, log-normal with mean 1
    and these spreads. When it is sent, its size and the time it asks for stay as they are."""
    m = machine_spec(machine)
    dice = {k: Dice(f"cqtwin-synthetic/{DRAWS}/varies/{k}/{m.get('like', machine if isinstance(machine, str) else '')}/{seed}") for k in ("run", "network", "power")}

    def factor(kind: str, spread: float) -> float:
        z = dice[kind].normal()                        # always drawn: the same job stands out at every spread
        sigma = math.sqrt(math.log(1.0 + spread * spread))
        return math.exp(sigma * z - sigma * sigma / 2)
    fields = FIELDS.split()
    at = {k: 18 + fields.index(k) for k in ("power_w", "max_power_w", "net_gbs", "comm_frac", "end_state", "io_gbs", "io_frac")}
    out = []
    for line in text.splitlines():
        c = line.split()
        if line.startswith(";") or len(c) < 18 + len(fields):
            out.append(line)
            continue
        took, sent, drew = factor("run", run), factor("network", network), factor("power", power)
        length, nodes, asked = float(c[3]), int(c[7]), float(c[8])
        comm, io = max(0.0, float(c[at["comm_frac"]])), max(0.0, float(c[at["io_frac"]]))
        if comm > 0 and network > 0:                   # it communicates longer, and sends that much more
            stretch = 1.0 - comm + comm * sent
            c[at["comm_frac"]] = f"{min(0.95, comm * sent / stretch):.4f}"
            c[at["net_gbs"]] = f"{float(c[at['net_gbs']]) * sent / stretch:.3f}"
            c[at["io_frac"]], c[at["io_gbs"]] = f"{io / stretch:.4f}", f"{max(0.0, float(c[at['io_gbs']])) / stretch:.4f}"
            length *= stretch
        if length > 0:
            length = max(1.0, length * took)
            if 0 < asked <= length and (run > 0 or network > 0):
                length, c[10], c[at["end_state"]] = asked, "0", "timeout"
            c[3] = f"{int(length)}"
        if power > 0 and float(c[at["power_w"]]) > 0:
            g = m["groups"][min(len(m["groups"]), max(1, int(c[14]))) - 1 if "queues" in m else 0]
            idle, most = nodes * g["idle_watts"], nodes * g["max_watts"]
            watts = min(most, idle + max(0.0, float(c[at["power_w"]]) - idle) * drew)
            c[at["power_w"]], c[at["max_power_w"]] = f"{watts:.0f}", f"{max(watts, min(most, float(c[at['max_power_w']]))):.0f}"
        out.append(" ".join(c))
    return "\n".join(out) + "\n"


def waiting(text: str, seed, share: float) -> str:
    """A trace in which this share of submissions waits for the user's last job to end, and no other
    does. Nothing else changes: this only fills SWF fields 17 and 18, which count when users react.

    Jobs of one size that a user sends within ten minutes are one submission. A user's first one has
    nothing to wait for and is not counted. Those that wait in the trace already are the first to be
    chosen, the others follow in an order of their own, so a larger share adds to a smaller one."""
    lines = text.splitlines()
    jobs, sent, last = {}, {}, {}                          # line -> job; user -> submissions; (user, what) -> its latest
    for at, line in enumerate(lines):
        c = line.split()
        if not c or line.startswith(";") or len(c) < 18:
            continue
        j = {"c": c, "at": at, "id": c[0], "submit": float(c[1]), "end": float(c[1]) + max(0.0, float(c[3])), "what": (c[7], c[8])}
        jobs[at] = j
        told = float(c[16]) >= 0
        key = (c[11], c[16] if told else j["what"])
        one = last.get(key)
        if one is None or one["told"] != told or not told and j["submit"] - one["jobs"][-1]["submit"] > 600:
            one = last[key] = {"told": told, "jobs": []}
            sent.setdefault(c[11], []).append(one)
        one["jobs"].append(j)
    d = Dice(f"cqtwin-synthetic/{DRAWS}/waits/{seed}")
    could = []
    for mine in sent.values():
        for k, one in enumerate(mine):
            u, think = d.u(), d.lognormal(*HABITS["thinks"])
            if k:
                could.append((not one["told"], u, len(could), one, mine[k - 1], think))
    could.sort(key=lambda x: x[:3])
    chosen = {id(x[3]) for x in could[:math.floor(share * len(could) + 0.5)]}
    for _, _, _, one, before, think in could:
        head = one["jobs"][0]
        if id(one) not in chosen:
            for j in one["jobs"]:
                j["c"][16] = j["c"][17] = "-1"
        elif not one["told"]:
            # After the gap there was, or a look at the result where the trace has both at the same time.
            p = max((j for j in before["jobs"] if j["at"] < head["at"]), key=lambda j: j["end"])      # two may overlap
            gap = head["submit"] - p["end"] if head["submit"] > p["end"] else think
            for j in one["jobs"]:
                j["c"][16], j["c"][17] = p["id"], f"{int(gap + j['submit'] - head['submit'])}"
    return "\n".join(" ".join(jobs[at]["c"]) if at in jobs else line for at, line in enumerate(lines)) + "\n"


# --------------------------------------------------------------------------- #
# Configs
# --------------------------------------------------------------------------- #

def build_config(machine: str, scenario: str) -> dict:
    m, s = machine_spec(machine), scenario_spec(scenario)
    overrides, events = settings(m, s)        # CQTwin's files keep the same numbers on every machine: see on()
    easy = {"backfilling": True}
    config = {
        "about": s["shows"],
        "output_dir": f"data/native_results/syn_{machine}_{scenario}",
        "swf_path": f"data/InputFiles/syn_{machine}_{trace_scenario(scenario)}.swf",
        "system_path": f"data/Systems/syn_{machine}.json",
        "mode": "real",
        "drivers": [
            dict(type="fcfs", tag="fcfs_easy", **easy),
            dict(type="wfp3", tag="wfp3_easy", **easy),
            dict(type="sjf", tag="sjf_easy", **easy),
            dict(type="fcfs", tag="fcfs_group_aware", allocator="group_aware", **easy),
            dict(type="fcfs", tag="fcfs_fastest", allocator="fastest", **easy),
            dict(type="fcfs", tag="fcfs_nominal", performance=False, **easy),
        ],
        "objectives": [{"metric": "bsld10_avg", "goal": "min"}, {"metric": "energy_kwh", "goal": "min"}],
    }
    if overrides:
        config["system_overrides"] = overrides
    if events:
        config["node_events"] = events
    return config


def settings(m: dict, s: dict) -> tuple[dict, dict]:
    """What a scenario changes about a machine, and its node events, as the engine reads them."""
    overrides = json.loads(json.dumps(s.get("system", {})))
    if s.get("files"):          # the scenario gives a share of the machine's own bandwidth
        files = overrides["performance"]["file_system"]
        files["gbs"] = round(files["gbs"] * m["file_system_gbs"], 3)
    if "cap" in s:
        peak = sum(g["count"] * g["max_watts"] for g in m["groups"])
        overrides.setdefault("power", {})["cap_watts"] = round(s["cap"] * peak)
    return overrides, json.loads(json.dumps(s.get("node_events", {})))


def dump(data: dict) -> str:
    """JSON with short lists kept on one line, so system files stay readable."""
    text = json.dumps(data, indent=2)
    out, buffer = [], None
    for line in text.split("\n"):
        stripped = line.strip()
        if buffer is None and stripped.endswith("["):
            buffer = [line]
        elif buffer is not None:
            buffer.append(stripped)
            if stripped.startswith("]"):
                joined = buffer[0] + " ".join(buffer[1:-1]) + buffer[-1]
                simple = not any(b.startswith(("{", "}", "[")) for b in buffer[1:-1])
                out.extend([joined] if simple else [buffer[0]] + buffer[1:])
                if not simple:                       # nested: give up on compaction
                    return text + "\n"
                buffer = None
        else:
            out.append(line)
    return "\n".join(out) + "\n"


def write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def generate(pairs: list[tuple[str, str]], seed: int, root: Path) -> list[Path]:
    written = []
    for machine in dict.fromkeys(p[0] for p in pairs):
        path = root / "data" / "Systems" / f"syn_{machine}.json"
        write(path, dump(build_system(machine, MACHINES[machine])))      # as published
        written.append(path)
    for machine, scenario in pairs:
        cfg = root / "data" / "Synthetic" / f"{machine}_{scenario}.json"
        write(cfg, dump(build_config(machine, scenario)))
        written.append(cfg)
    for machine, scenario in dict.fromkeys((m, trace_scenario(s)) for m, s in pairs):
        jobs = build_jobs(machine, scenario, seed)
        swf = root / "data" / "InputFiles" / f"syn_{machine}_{scenario}.swf"
        write(swf, trace_text(machine, scenario, seed, jobs))
        written.append(swf)
        nodes = sum(g["count"] for g in MACHINES[machine]["groups"])
        span = max(j["submit"] for j in jobs)
        print(f"{machine + '_' + scenario:<28} {len(jobs):>7,} jobs  {span / DAY:5.1f} days  "
              f"offered load {sum(j['run'] * j['nodes'] for j in jobs) / (nodes * span):.2f}")
    return written


def export(files: list[Path], folder: Path, seed: int) -> None:
    folder.mkdir(parents=True, exist_ok=True)
    manifest = {"name": "CQTwin synthetic scheduling dataset", "version": VERSION, "seed": seed,
                "synthetic": True, "files": {}}
    for path in files:
        rel = path.relative_to(ROOT) if path.is_relative_to(ROOT) else Path(path.name)
        target = folder / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
        manifest["files"][str(rel)] = {"bytes": target.stat().st_size,
                                       "sha256": hashlib.sha256(target.read_bytes()).hexdigest()}
    card = (places.REPO or places.PROJECT) / "docs" / "SYNTHETIC_DATASET.md"
    if card.exists():
        shutil.copyfile(card, folder / "README.md")
    shutil.copyfile(Path(__file__), folder / Path(__file__).name)
    write(folder / "MANIFEST.json", json.dumps(manifest, indent=2) + "\n")
    print(f"exported {len(files)} files to {folder}")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--machine", choices=sorted(MACHINES), help="one machine instead of the whole set")
    ap.add_argument("--scenario", choices=sorted(SCENARIOS), help="one scenario instead of the whole set")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--root", default=str(ROOT), help="where data/ is")
    ap.add_argument("--export", help="also copy everything, with checksums, to this folder")
    ap.add_argument("--list", action="store_true", help="describe machines and scenarios and stop")
    args = ap.parse_args()

    if args.list:
        for name, m in MACHINES.items():
            print(f"{name:<12} {sum(g['count'] for g in m['groups']):>7,} nodes  {m['title']}")
        print()
        for name, s in SCENARIOS.items():
            print(f"{name:<15} {s['shows']}")
        return

    pairs = DEFAULT_SET
    if args.machine or args.scenario:
        pairs = [(a, b) for a in ([args.machine] if args.machine else MACHINES)
                 for b in ([args.scenario] if args.scenario else SCENARIOS)
                 if a in SCENARIOS[b].get("only", (a,))]
        if not pairs:
            ap.error(f"{args.scenario} is defined only on: {', '.join(SCENARIOS[args.scenario]['only'])}")
    files = generate(pairs, args.seed, Path(args.root))
    if args.export:
        export(files, Path(args.export), args.seed)


if __name__ == "__main__":
    main()
