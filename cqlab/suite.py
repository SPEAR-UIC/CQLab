"""The standing benchmark: every scenario of the small machine, over many seeds.

    python3 -m cqlab.suite --seeds 50 --out results/suite
    python3 -m cqlab.suite --limits --out results/limits      # limits on what one user may have running

Writes the board (.json, .csv) and a Markdown report.
"""

from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

from . import __version__, scenarios, synthetic
from .matches import METRICS, Board, Rules, compare

# The best order also plays with other placements, to tell what the order does from what the placement does.
FIELD = ["fcfs", "random", "wfp3", "unicep", "sjf", "least_area", "fair_short", "fair_share", "multifactor", "aging", "turns", "express",
         "least_area @ group_aware", "least_area @ fastest"]
RULES = Rules(jobs=1500, warmup=2560)           # mini's own warm-up, 1,000% of its nodes, in numbers
LIMITS = ["fcfs", *(f"{rule} [{limit}]" for rule in ("fcfs", "fair_share") for limit in ("jobs=10", "jobs=50", "nodes=25%", "nodes=50%", "nodes=75%")), "fair_share"]


def overview(board: Board, metrics=("slowdown", "wait_h", "wait95_h", "unfair")) -> str:
    """All scenarios together: each scheduler's change in speed and fairness, with its 95% interval."""
    if len(board.scenarios) < 2:
        return ""
    heads = {"slowdown": "Bounded slowdown", "wait_h": "Average wait", "wait95_h": "Longest waits (95% wait less)", "unfair": "Unequal treatment of users (Gini points)"}
    rows = {m: {r["scheduler"]: r for r in board.ranking(m)} for m in metrics}
    out = [f"**All scenarios together**, change from {board.reference}; lower is better", "",
           "| Scheduler | " + " | ".join(heads[m] for m in metrics) + " |", "|" + "---|" * (len(metrics) + 1)]
    for s in sorted((s for s in board.schedulers if s != board.reference and s in rows[metrics[0]]), key=lambda s: rows[metrics[0]][s]["change"]):
        cells = []
        for m in metrics:
            r = rows[m][s]
            say = (lambda x: f"{100 * x:+.0f}") if METRICS[m][2] == "ratio" else (lambda x: f"{x:+.1f}")
            text = say(r["change"]) + ("%" if METRICS[m][2] == "ratio" else "")
            cells.append((f"**{text}**" if r["clear"] else text) + f" ({say(r['change_low'])} to {say(r['change_high'])})")
        out.append(f"| `{s}` | " + " | ".join(cells).replace("-", "−") + " |")
    return "\n".join(out) + "\n\n"


def report(board: Board, metrics=("slowdown", "lost_node_h")) -> str:
    warmup = board.rules["warmup"]
    warmup = f"{warmup:,}" if isinstance(warmup, int) else warmup
    out = [f"CQLab {__version__}, dataset {synthetic.VERSION}; {len(board.seeds)} seeds, {board.rules['jobs']:,} jobs a match "
           f"after {warmup} of warm-up, {len(board.matches):,} matches. Change from {board.reference} on the same seeds; "
           "bold where it is clear (5% level, Holm's correction over the table).", "", overview(board).rstrip("\n"), ""]
    for metric in metrics:
        label, unit, kind, _ = METRICS[metric]
        rows = {(r["scheduler"], r["scenario"]): r for r in board.table(metric)}
        fmt = (lambda x: f"{x * 100:+.0f}%") if kind == "ratio" else (lambda x: f"{x:+,.0f}")
        field = [s for s in board.schedulers if s != board.reference]
        out += [f"**{label}**" + (f" ({unit})" if unit else "") + ", lower is better", "",
                "| Scenario | " + f"{board.reference} | " + " | ".join(f"`{s}`" for s in field) + " |", "|" + "---|" * (len(field) + 2)]
        for where in board.scenarios + ["all"]:
            base = rows.get((board.reference, where))
            if base is None:
                continue
            cells = []
            for s in field:
                r = rows.get((s, where))
                text = "–" if r is None else fmt(r["change"]).replace("-", "−")
                cells.append(f"**{text}**" if r and r["clear"] else text)
            name = "*all together*" if where == "all" else where.replace("mini/", "").replace("_", " ")
            out.append(f"| {name} | {'' if base['mean'] is None else format(base['mean'], ',.1f')} | " + " | ".join(cells) + " |")
        out.append("")
    return "\n".join(out) + "\n"


def main() -> int:
    ap = argparse.ArgumentParser(prog="python3 -m cqlab.suite", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--seeds", type=int, default=50)
    ap.add_argument("--out", default="results/suite")
    ap.add_argument("--workers", type=int)
    ap.add_argument("--limits", action="store_true", help="play the limits on users instead of the rules")
    args = ap.parse_args()
    began = time.time()
    board = compare(LIMITS if args.limits else FIELD, scenarios.names(), args.seeds, workers=args.workers, rules=RULES,
                    on_result=lambda n, total, row: print(f"\r  match {n} of {total}", end="", file=sys.stderr))
    out = Path(args.out)
    board.save(out.with_suffix(".json"))
    board.save(out.with_suffix(".csv"))
    text = report(board, ("slowdown",)) if args.limits else report(board)
    out.with_suffix(".md").write_text(text, encoding="utf-8")
    print(f"\n{text}\n{time.time() - began:.0f} s; saved {out}.json, .csv and .md")
    return 0


if __name__ == "__main__":
    sys.exit(main())
