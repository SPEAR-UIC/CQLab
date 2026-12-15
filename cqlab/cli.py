"""The command line: cqlab scenarios | schedulers | compare | agent | join | mcp | holds | sweep | test | keep | upgrade | record | design | trace | realism | web"""

from __future__ import annotations

import argparse
import json
import random
import re
import signal
import sys
import threading
import time
from pathlib import Path

import cqbridge

from . import agents, dialogue, doubts, edition, kept, own, scenarios, schedulers, synthetic, tune, upgrade
from .matches import METRICS, Board, Rules, as_in, compare, draws, fair, play, record
from .why import GROUPS


def _progress(n: int, total: int, row: dict) -> None:
    print(f"\r  match {n} of {total}   ", end="", file=sys.stderr, flush=True)


class _Patience:
    """with _Patience() as stop: the first Ctrl-C lets stop() say so, and what is complete is kept; the second ends it."""

    def __enter__(self):
        self.asked, self.before = False, None
        if threading.current_thread() is threading.main_thread():
            self.before = signal.signal(signal.SIGINT, self._hear)
        return lambda: self.asked

    def _hear(self, *_):
        if self.asked:
            raise KeyboardInterrupt
        self.asked = True
        print("\n  Stopping, and keeping the trials that everybody has finished. Ctrl-C again to leave at once.", file=sys.stderr, flush=True)

    def __exit__(self, *_):
        if self.before is not None:
            signal.signal(signal.SIGINT, self.before)


def _can_save(paths, kinds=(".json", ".csv")) -> None:
    """Say so before the work is done, not after it."""
    for path in map(Path, paths or []):
        if path.suffix.lower() not in kinds:
            raise ValueError(f"cannot save as {path}: the name has to end in {' or '.join(kinds)}")
        if path.is_dir():
            raise ValueError(f"cannot save as {path}: that is a folder")
        try:
            path.parent.mkdir(parents=True, exist_ok=True)
            there = path.exists()
            with open(path, "a", encoding="utf-8"):
                pass
            if not there:
                path.unlink()
        except OSError as exc:
            raise ValueError(f"cannot save as {path}: {exc.strerror}") from None


def cmd_scenarios(args) -> None:
    last = None
    for s in scenarios.listing():
        machine, _, name = s.name.partition("/")
        if machine != last:
            print("\nmine  (your own)" if machine == own.PREFIX else f"\n{machine}  ({s.nodes:,} nodes)")
            last = machine
        if machine in (scenarios.DEFAULT_MACHINE, own.PREFIX) or args.all:
            print(f"  {name:<16}{s.about}")
        elif name == "baseline":
            print("  the same scenarios: write them as " + s.name.replace("baseline", "<scenario>"))


def cmd_schedulers(args) -> None:
    for s in schedulers.listing():
        print(f"{s['name']:<16}{s['about']}{'   [' + s['formula'] + ']' if s['formula'] else ''}")
    print("\nOr a formula over these names, lowest value first:")
    from .formula import FUNCTIONS, JOB_NAMES, MACHINE_NAMES
    for title, names in (("job", JOB_NAMES), ("machine", MACHINE_NAMES)):
        print(f"  {title}: " + ", ".join(f"{k} ({v})" for k, v in names.items()))
    print(f"  functions: {', '.join(FUNCTIONS)}")
    print("\nAdd a placement with @, e.g. \"sjf @ group_aware\". Or give the path of a .py file with score(job, machine).")


def _rules(args, **more) -> Rules:
    ways = {"as_before": args.as_before, "go_on": not args.run_empty, "resend": False if args.killed_end else None, "short_sight": args.short_sight, "midnight": args.midnight or None}
    if args.as_in:
        ways = as_in(args.as_in)
    return Rules(jobs=args.jobs, warmup=args.warmup, react=args.react, backfill=args.backfill, settle=args.settle, **ways, **more)


def cmd_compare(args) -> None:
    began = time.time()
    rules = _rules(args, predictions=args.predictions)
    if args.seed is None:
        seeds = list(range(args.first_seed, args.first_seed + args.seeds))
    else:
        if args.seed != "random" and not args.seed.isdigit():
            raise ValueError("--seed takes a whole number, or the word random")
        value = random.SystemRandom().randrange(1000, 10 ** 6) if args.seed == "random" else int(args.seed)
        seeds = draws(value, args.seeds, args.on, rules)
        print(f"seed {value}: the same value gives the same result again\n")
    _can_save(args.save)
    with _Patience() as stop:
        board = compare(args.schedulers, args.on, seeds, rules=rules, workers=args.workers, on_result=_progress, stop=stop)
    print("\r" + " " * 40 + "\r", end="", file=sys.stderr)
    if not board.matches:
        raise ValueError("stopped before everybody had finished a trial: there is nothing to keep")
    if len(board.seeds) < len(seeds):
        print(f"Stopped: these are the {len(board.seeds)} of {len(seeds)} trials that everybody had finished.\n")
    for metric in args.metric:
        print(board.text(metric) + "\n")
    if args.why is not None:
        from .why import text
        names = [s for s in board.schedulers if s != board.reference]
        best = next((r["scheduler"] for r in board.ranking() if r["scheduler"] != board.reference), None)
        for name in ([resolve_name(args.why, names)] if args.why else [best] if best else []):
            print(text(board.why(name), args.by) + "\n")
    print(f"{len(board.matches)} matches in {time.time() - began:.0f} s")
    if args.holds and len(board.seeds) == len(seeds):
        _hold(board, args.schedulers, args.metric, args.workers)
    for path in args.save or []:
        print("saved", board.save(path))


def _hold(board: Board, who: list[str] | None, metrics: list[str], workers: int | None = None) -> None:
    with _Patience() as stop:
        said = doubts.check(board, who, workers=workers, on_result=_progress, stop=stop)
    print("\r" + " " * 40 + "\r", end="", file=sys.stderr)
    for metric in metrics:
        print("\n" + doubts.text(said, metric))


def _timing(args, text: str) -> str:
    """The agent with its options behind it, whichever way they were given."""
    apart = agents.take_apart(text) or (text, "")
    base, said = agents.split(apart[0])
    given = {k: v for k in dialogue.Timing.KEYS if (v := getattr(args, "on_" if k == "on" else k)) is not None}
    if said and given:
        raise ValueError(f"say when the agent is asked once: {said}, or with --{next(iter(given))}")
    t = said or dialogue.Timing(**{**given, **({"on": [e for x in given["on"] for e in x.split(",") if e]} if "on" in given else {})})
    return f"{base} {t}" + (f" {apart[1]}" if apart[1] else "")


def say_call(call: dict, state: dict) -> str:
    """One question and its answer on a line."""
    m, said = state["machine"], call["said"] or {}
    if call["problem"]:
        answer = f"!! {call['problem']}"
    elif "rule" not in said and "jobs" not in said:
        answer = f"as before ({call['in_force']['rule']})"
    else:
        jobs = [str(j["id"] if isinstance(j, dict) else j) for j in said.get("jobs", [])]
        answer = " ".join(filter(None, [f"jobs {', '.join(jobs[:6])}{f' and {len(jobs) - 6} more' if len(jobs) > 6 else ''}" if jobs else "", f"{'then ' if jobs else ''}{said['rule']}" if "rule" in said else ""]))
    return f"{call['call']:>5}  {call['clock']}  {', '.join(call['why']):<24} {m['queue']:>4} waiting, {100 * m['free'] / max(1, m['total']):>3.0f}% free   {answer}" + (f"   ({said['reason']})" if said.get("reason") else "")


def cmd_agent(args) -> None:
    """One match with an agent, to see what is said, beside rules on the same jobs."""
    spec, rules = _timing(args, args.agent), _rules(args, predictions=args.predictions)
    who = schedulers.resolve(spec)
    _can_save(args.save, (".html", ".json"))
    log = open(args.log, "w", encoding="utf-8") if args.log else None

    def heard(call, state):
        if not args.quiet:
            print(say_call(call, state), flush=True)
        if log:
            log.write(json.dumps({"state": state, "answer": call["said"], "ms": call["ms"], "problem": call["problem"]}) + "\n")
            log.flush()
    who.on_call = heard
    beside = [schedulers.resolve(s) for s in args.beside]
    rules = fair(rules, [who, *beside])
    try:
        made: dict = {}
        mine = play(who, args.on, args.seed, rules, made) if not args.save else None
        recorded = [record(who, args.on, args.seed, rules)] if args.save else []
        rows = [mine or recorded[0]["match"]]
        for s in beside:
            recorded += [record(s, args.on, args.seed, rules)] if args.save else []
            rows.append(recorded[-1]["match"] if args.save else play(s, args.on, args.seed, rules))
    finally:
        if log:
            log.close()
    a, width = rows[0]["agent"], max(len(r["scheduler"]) for r in rows) + 2
    print(f"\n{a['asked']} questions, {a['ms']:g} ms for an answer in the middle" + (f", {a['faults']} without one that could be used" if a["faults"] else "") + f". {args.on}, draw {args.seed}:")
    print(f"  {'':<{width}}{'slowdown':>10}{'average wait':>14}{'time to result':>16}{'unequal':>9}")
    for r in rows:
        print(f"  {r['scheduler']:<{width}}{r['slowdown']:>10.1f}{r['wait_h']:>12.2f} h{r['turnaround_h']:>14.2f} h{r['unfair']:>9.1f}")
    others = " ".join(f'"{s}"' if re.search(r"\W", s) else s for s in args.beside) or "fcfs"
    print(f"One match says little. With more:  lab compare {others} '{spec}' --on '{args.on}' --seeds 12")
    for path in map(Path, args.save or []):
        path.parent.mkdir(parents=True, exist_ok=True)
        if path.suffix == ".html":
            from .page import build
            path.write_text(build(recorded[:4]), encoding="utf-8")
        else:
            path.write_text(json.dumps(recorded, allow_nan=False), encoding="utf-8")
        print("saved", path)
    if args.log:
        print("saved", args.log)


def cmd_join(args) -> None:
    """An agent of this terminal for the web page."""
    at = cqbridge.Page(args.at).address
    print(f"Joined {at}: waiting for a match whose agent \"connects here\". Ctrl-C to leave.", flush=True)

    if agents.find(args.agent) and agents.find(args.agent).name == "joined":
        raise ValueError("give the agent that is to join: a .py file with decide(state), \"run <program>\", an address ...")

    def heard(state, said, problem):
        if state["type"] == "end":
            print(f"  the match is over after {state['calls']} questions: " + ", ".join(f"{k} {v}" for k, v in state["score"]["so_far"].items() if k in ("wait_h", "slowdown")), flush=True)
        elif not args.quiet:
            print(f"{state['call']:>5}  {state['clock']}  {', '.join(state['why']):<24} {state['machine']['queue']:>4} waiting   {problem or json.dumps(said)[:160]}", flush=True)
    cqbridge.join(args.agent if agents.find(args.agent) else str(Path(args.agent)), at, heard)


def cmd_mcp(args) -> None:
    """CQLab's matches for an app that uses tools, such as Claude."""
    from cqbridge.mcp import serve_stdio
    serve_stdio(cqbridge.Page(args.at))


def cmd_holds(args) -> None:
    board = Board.load(args.result)
    if args.again or not board.doubts:
        _hold(board, args.only and [args.only], args.metric)
        board.save(args.result)
    else:
        for metric in args.metric:
            print(doubts.text(doubts.weigh(board), metric) + "\n")


def resolve_name(text: str, names: list[str]) -> str:
    name = schedulers.resolve(text).name
    if name not in names:
        raise ValueError(f"--why needs one of the others: {', '.join(names)}")
    return name


def _say(c: dict | None) -> str:
    if c is None:
        return "-"
    f = (lambda x: f"{100 * x:+.1f}%") if c["kind"] == "ratio" else (lambda x: f"{x:+.1f}")
    return f(c["change"]) + ("" if c["low"] is None else f" [{f(c['low'])}, {f(c['high'])}]")


SAID = (("slowdown", "slowdown"), ("wait_h", "average wait"), ("unfair", "unequal treatment"))


def cmd_sweep(args) -> None:
    k = tune.knobs(args.formula)
    if not 1 <= args.number <= len(k["knobs"]):
        raise ValueError(f"the formula has {len(k['knobs'])} number(s)" + (f"; try \"{k['weighted']}\"" if k["weighted"] else ""))
    knob = k["knobs"][args.number - 1]
    print(f"{knob['before']}?{knob['after']}: change from fcfs over {args.seeds} seeds, with 95% intervals. Lower is better.")
    print(f"{'value':>10}  " + "".join(f"{label:<28}" for _, label in SAID))
    bench = tune.Bench(args.on, args.seeds, rules=Rules(jobs=args.jobs, warmup=args.warmup))
    for v in args.values or tune.steps(knob):
        r = bench.judge(tune.turned(k["text"], knob, v))
        print(f"{v:>10.4g}  " + "".join(f"{_say(r.get(m)):<28}" for m, _ in SAID), flush=True)
    print("The best of many settings is partly the luckiest: check it with `cqlab test`.")


def cmd_test(args) -> None:
    bench = tune.Bench(args.on, args.practised, rules=Rules(jobs=args.jobs, warmup=args.warmup))
    board = bench.test(args.rule, args.start, args.seeds, on_result=_progress)
    print("\r" + " " * 40 + "\r", end="", file=sys.stderr)
    said = tune.verdict(board, schedulers.resolve(args.rule).name, schedulers.resolve(args.start).name if args.start else None)
    print(f"{said['rule']} on {said['seeds']} fresh seeds ({board.seeds[0]} to {board.seeds[-1]}), with 95% intervals. Lower is better.")
    for m, label in SAID:
        print(f"  {label:<20}against {said['reference']}: {_say(said['change'].get(m)):<28}" + (f"against {args.start}: {_say(said['start']['change'].get(m))}" if "start" in said else ""))


def cmd_keep(args) -> None:
    if args.remove:
        kept.remove(args.name or "")
        print(f"removed {args.name}")
    elif args.rule:
        d = kept.keep(args.name, args.rule, args.about)
        print(f"{d['name']} = {d['rule']}")
    elif args.name:
        print(f"{kept.load(args.name)['rule']}")
    else:
        print("\n".join(f"{n} = {kept.load(n)['rule']}" for n in kept.names()) or "you keep no rules yet: cqlab keep NAME RULE")


def cmd_upgrade(args) -> None:
    _can_save(args.save)
    board, said = upgrade.what_is_it_worth(args.on, args.options, args.today, args.seeds, not args.apart, on_result=_progress)
    print("\r" + " " * 40 + "\r", end="", file=sys.stderr)
    print(upgrade.text(said))
    for path in args.save or []:
        print("saved", board.save(path))


def cmd_record(args) -> None:
    rules = fair(_rules(args), [schedulers.resolve(s) for s in args.schedulers])
    if len(args.schedulers) > 4:
        raise ValueError("record up to four schedulers")
    _can_save(args.save, (".html", ".json"))
    made = [record(s, args.on, args.seed, rules) for s in args.schedulers]
    for path in map(Path, args.save):
        path.parent.mkdir(parents=True, exist_ok=True)
        if path.suffix == ".html":
            from .page import build
            path.write_text(build(made), encoding="utf-8")
        else:
            path.write_text(json.dumps(made, allow_nan=False), encoding="utf-8")
        print("saved", path)


def cmd_design(args) -> None:
    def number(text: str) -> float:
        try:
            return float(text)
        except ValueError:
            raise ValueError(f"'{text}' is not a number") from None
    pairs = [s.partition("=") for s in args.set or []]
    mix = [s.partition("=") for s in args.mix or []]
    d = own.design(args.name, args.base, args.machine, args.nodes, {k: number(v) for k, _, v in pairs}, {k: number(v) for k, _, v in mix} or None, replace=args.replace)
    print(f"{own.PREFIX}/{d['name']}: {d['about']}")


def cmd_trace(args) -> None:
    import gzip
    data = Path(args.file).read_bytes()
    text = (gzip.decompress(data) if data[:2] == b"\x1f\x8b" else data).decode("utf-8", "replace")
    d = own.bring(args.name or "".join(c if c.isalnum() or c in "-_" else "_" for c in Path(args.file).name.split(".")[0])[:40], text, args.machine, args.nodes,
                  args.procs_per_node, not args.no_invent, args.faster, replace=args.replace)
    print(f"{own.PREFIX}/{d['name']}: {d['about']}")
    for why, n in d["left_out"].items():
        print(f"  left out: {n:,} {why}")


def cmd_realism(args) -> None:
    from . import realism
    say = {"s": lambda x: f"{x:,.0f} s" if x < 120 else f"{x / 60:,.0f} min" if x < 7200 else f"{x / 3600:,.1f} h",
           "%": lambda x: f"{100 * x:.1f}%" if x < 0.1 else f"{100 * x:.0f}%", "x": lambda x: f"{x:.2f}"}
    for name in args.scenarios:
        rows = realism.beside(realism.of_scenario(name, args.seed))
        print(f"{name}: {sum(r['inside'] for r in rows)} of {len(rows)} inside what five real machines show")
        for r in rows:
            f = say[r["unit"]]
            print(f"  {' ' if r['inside'] else '!'} {r['words']:<64}{'-' if r['value'] is None else f(r['value']):>9}   real: {f(r['low'])} to {f(r['high'])}")


def cmd_web(args) -> None:
    from .web.server import serve
    serve(args.port, open_browser=not args.no_browser, beside=args.beside)


def lengths(p) -> None:
    p.add_argument("--jobs", metavar="N", help="jobs that count in a match, or a share of the nodes such as 100%% (default: what suits the machine)")
    p.add_argument("--warmup", metavar="N", help="jobs before them, which fill the machine, or a share of the nodes such as 50%% (default: what suits the machine)")


def waits(p) -> None:
    p.add_argument("--settle", default=0, metavar="N", help="jobs sent after the schedulers took over that do not count yet, or a share of the nodes: for how they do in the long run (default: 0)")
    p.add_argument("--killed-end", action="store_true", help="jobs that their time limit ends only because they were slowed count as ended, as up to version 0.16, instead of being sent again with twice the time")
    p.add_argument("--short-sight", action="store_true", help="schedulers in Python, random, and every rule with --predictions see only as many waiting jobs as there are up to the last that counts, as in versions 0.16 and 0.17, instead of all")
    p.add_argument("--midnight", action="store_true", help="every match begins on Monday at midnight by the machine's clock, as up to version 0.18, whatever the hour of its first job")
    p.add_argument("--as-in", metavar="VERSION", help="all of these as a version had them, such as 0.15, to repeat one of its results")
    p.add_argument("--run-empty", action="store_true", help="nothing comes behind the jobs that count, as up to version 0.15, instead of jobs that keep the machine busy")
    p.add_argument("--as-before", action="store_true", help="play as versions up to 0.13 did, to repeat their results exactly")
    p.add_argument("--waiting", dest="react", default=False, metavar="SHARE", type=lambda x: x if x.endswith("%") else f"{x}%", help="this share of submissions, such as 40%%, is sent when the user's last job has ended; the rest at fixed times (default: all)")
    p.add_argument("--react", action="store_true", default=False, help="the same for those submissions that wait in the trace")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="cqlab", description="CQLab: scheduling experiments on synthetic machines.")
    sub = ap.add_subparsers(dest="command", required=True)
    p = sub.add_parser("scenarios", help="what can be played")
    p.add_argument("--all", action="store_true", help="spell them out for every machine")
    p.set_defaults(run=cmd_scenarios)
    p = sub.add_parser("schedulers", help="who can play, and how to write your own")
    p.set_defaults(run=cmd_schedulers)
    p = sub.add_parser("compare", help="several schedulers on the same matches",
                       epilog="example: cqlab compare fcfs sjf \"walltime * procs\" --on network_heavy slow_nodes --seeds 8")
    p.add_argument("schedulers", nargs="+", help="names, formulas or .py files; the first is the reference")
    p.add_argument("--on", nargs="+", default=["baseline"], metavar="SCENARIO")
    p.add_argument("--seeds", type=int, default=5)
    p.add_argument("--metric", nargs="+", default=["slowdown"], choices=list(METRICS))
    lengths(p)
    p.add_argument("--seed", metavar="VALUE", help="another value, other jobs; the same value, the same result. Or: random")
    p.add_argument("--first-seed", type=int, default=1, help="start at another draw, counted from 1")
    p.add_argument("--predictions", default="exact", help="what schedulers know of a job's power and traffic: exact, hidden, or 0.5 for about 50%% off")
    p.add_argument("--why", nargs="?", const="", metavar="SCHEDULER", help="say where its advantage comes from, and who pays (default: the best one)")
    p.add_argument("--by", default="length", choices=list(GROUPS), help="sort jobs by this in --why")
    p.add_argument("--holds", action="store_true", help="then play it again with one of our assumptions at a time half and twice as large: does the result hold?")
    waits(p)
    p.add_argument("--backfill", default="easy", choices=["easy", "conservative", "none"])
    p.add_argument("--workers", type=int)
    p.add_argument("--save", nargs="+", metavar="FILE", help=".json (everything) or .csv (one row per match)")
    p.set_defaults(run=cmd_compare)
    p = sub.add_parser("agent", help="one match with an agent that is asked now and then, and what is said",
                       epilog="example: cqlab agent my_agent.py --on network_heavy --every 30min --events ended,nodes --when \"queue > 50\" --gap 5min")
    p.add_argument("agent", help="a .py file with decide(state), \"run <program>\", an address such as http://127.0.0.1:9000, or example/switch")
    p.add_argument("--on", default="baseline", metavar="SCENARIO")
    p.add_argument("--seed", type=int, default=1, help="which draw of it")
    p.add_argument("--every", metavar="TIME", help="ask at fixed times, such as 30min (default, if nothing else is said)")
    p.add_argument("--events", dest="on_", action="append", metavar="EVENT", help="ask when this happens: " + "; ".join(f"{k} ({v})" for k, v in dialogue.EVENTS.items()))
    p.add_argument("--when", action="append", metavar="CONDITION", help="ask when this turns true, such as \"queue > 50\" or \"free > 0.1 * total and queue > 0\"; may be given several times")
    p.add_argument("--gap", metavar="TIME", help="but never sooner than this after the last question")
    p.add_argument("--thinks", metavar="TIME", help="an answer holds only so much later, and the machine goes on meanwhile; or: real, for as long as it took")
    p.add_argument("--rules", type=lambda x: tuple(x.split(",")), metavar="RULES", help="what it may choose from, such as fcfs,sjf,least_area (default: every rule, and formulas)")
    p.add_argument("--show", type=int, help="how many waiting and how many running jobs it is told of (default: 50)")
    p.add_argument("--patience", metavar="TIME", help="how long to wait for an answer, in our time (default: 2min)")
    p.add_argument("--beside", nargs="*", default=["fcfs", "sjf", "least_area"], metavar="SCHEDULER", help="rules on the same match (default: fcfs sjf least_area)")
    lengths(p)
    waits(p)
    p.add_argument("--backfill", default="easy", choices=["easy", "conservative", "none"])
    p.add_argument("--predictions", default="exact")
    p.add_argument("--quiet", action="store_true", help="only what came out")
    p.add_argument("--log", metavar="FILE", help="every state and answer in full, one a line, in JSON")
    p.add_argument("--save", nargs="+", metavar="FILE", help=".html (to watch, beside the rules) or .json (the recordings)")
    p.set_defaults(run=cmd_agent)
    p = sub.add_parser("join", help="an agent of yours for the web page", epilog="example: cqlab join my_agent.py, and on the page Agent: it connects here")
    p.add_argument("agent", help="a .py file with decide(state), \"run <program>\", an address, or an example")
    p.add_argument("--at", metavar="ADDRESS", help="where the web page is (default: the one that runs on this computer)")
    p.add_argument("--quiet", action="store_true")
    p.set_defaults(run=cmd_join)
    p = sub.add_parser("mcp", help="an MCP server for an app that uses tools, such as Claude: it plays on the web page",
                       epilog="the app starts it. Claude Code: claude mcp add --transport stdio cqlab -- /path/to/CQLab/lab mcp. Or without it, while the page runs: claude mcp add --transport http cqlab http://127.0.0.1:8200/mcp")
    p.add_argument("--at", metavar="ADDRESS", help="where the web page is (default: the one that runs on this computer)")
    p.set_defaults(run=cmd_mcp)
    p = sub.add_parser("holds", help="would a saved result stand if our assumptions were wrong?", epilog="example: cqlab compare fcfs sjf --on burst --seeds 12 --save b.json; cqlab holds b.json")
    p.add_argument("result", help="a .json that compare saved; what comes out is kept in it")
    p.add_argument("--metric", nargs="+", default=["slowdown"], choices=list(METRICS))
    p.add_argument("--only", metavar="SCHEDULER", help="just this one beside the reference")
    p.add_argument("--again", action="store_true", help="play it once more, though it was done before")
    p.set_defaults(run=cmd_holds)
    p = sub.add_parser("sweep", help="a formula with one of its numbers from low to high",
                       epilog="example: cqlab sweep \"walltime ** 1 * procs ** 1\" --number 2 --values 0 0.5 1 1.5 --on baseline burst")
    p.add_argument("formula")
    p.add_argument("--number", type=int, default=1, help="which one, counted from the left (default: the first)")
    p.add_argument("--values", type=float, nargs="+", help="default: nine over a sensible range")
    p.add_argument("--on", nargs="+", default=["baseline"], metavar="SCENARIO")
    p.add_argument("--seeds", type=int, default=24)
    lengths(p)
    p.set_defaults(run=cmd_sweep)
    p = sub.add_parser("test", help="a rule you tuned, on seeds that nobody has looked at")
    p.add_argument("rule")
    p.add_argument("--start", metavar="RULE", help="also measure it against the rule you started from")
    p.add_argument("--on", nargs="+", default=["baseline"], metavar="SCENARIO")
    p.add_argument("--seeds", type=int, default=40)
    p.add_argument("--practised", type=int, default=24, help="seeds 1 to this were practised on")
    lengths(p)
    p.set_defaults(run=cmd_test)
    p = sub.add_parser("keep", help="rules of your own by name: mine/NAME", epilog="without a rule it shows what the name stands for; without a name, all of them")
    p.add_argument("name", nargs="?")
    p.add_argument("rule", nargs="?")
    p.add_argument("--about", default="")
    p.add_argument("--remove", action="store_true")
    p.set_defaults(run=cmd_keep)
    p = sub.add_parser("upgrade", help="what a better machine is worth, beside another scheduler",
                       epilog="example: cqlab upgrade \"{nodes=+20%%}\" \"{network=+100%%}\" least_area --on network_heavy. Parts: "
                              + "; ".join(f"{k}: {v[3]}" for k, v in upgrade.PARTS.items()))
    p.add_argument("options", nargs="+", help="machines in braces, or other schedulers")
    p.add_argument("--today", default="fcfs", metavar="SCHEDULER")
    p.add_argument("--on", nargs="+", default=["baseline"], metavar="SCENARIO")
    p.add_argument("--seeds", type=int, default=24)
    p.add_argument("--apart", action="store_true", help="leave out all of them together")
    lengths(p)
    p.add_argument("--save", nargs="+", metavar="FILE")
    p.set_defaults(run=cmd_upgrade)
    p = sub.add_parser("record", help="one match, to watch or to share", epilog="example: cqlab record fcfs sjf --on burst --save match.html")
    p.add_argument("schedulers", nargs="+", help="up to four, to see side by side")
    p.add_argument("--on", default="baseline", metavar="SCENARIO")
    p.add_argument("--seed", type=int, default=1)
    lengths(p)
    waits(p)
    p.add_argument("--backfill", default="easy", choices=["easy", "conservative", "none"])
    p.add_argument("--save", nargs="+", required=True, metavar="FILE", help=".html (a page that needs nothing else) or .json (the recording)")
    p.set_defaults(run=cmd_record)
    p = sub.add_parser("design", help="a scenario of your own: one of ours with changes",
                       epilog="settings: " + "; ".join(f"{k}: {what}" for k, (_, _, what) in own.CHANGES.items()).replace("%", "%%"))
    p.add_argument("name")
    p.add_argument("--base", default="baseline", metavar="SCENARIO")
    p.add_argument("--machine", default="mini", choices=[*synthetic.MACHINES, *synthetic.VARIANTS], metavar="MACHINE")
    p.add_argument("--nodes", type=int)
    p.add_argument("--set", nargs="+", metavar="KEY=VALUE", help="e.g. load=0.95 taper=0.1")
    p.add_argument("--mix", nargs="+", metavar="APP=WEIGHT", help=f"of: {', '.join(synthetic.APPS)}")
    p.add_argument("--replace", action="store_true")
    p.set_defaults(run=cmd_design)
    p = sub.add_parser("trace", help="a scenario of your own: a real trace in SWF")
    p.add_argument("file", help=".swf or .swf.gz")
    p.add_argument("--name")
    p.add_argument("--machine", default="mini", choices=[*synthetic.MACHINES, *synthetic.VARIANTS], metavar="MACHINE", help="the kind of machine to play it on")
    p.add_argument("--nodes", type=int, help="default: as large as the trace says")
    p.add_argument("--procs-per-node", type=int, default=1)
    p.add_argument("--faster", type=float, default=1.0, help="squeeze the arrivals, for a higher load")
    p.add_argument("--no-invent", action="store_true", help="leave power, network, file and memory use out where the trace does not tell them")
    p.add_argument("--replace", action="store_true")
    p.set_defaults(run=cmd_trace)
    p = sub.add_parser("realism", help="how a scenario's jobs compare with those of five real machines")
    p.add_argument("scenarios", nargs="+", metavar="SCENARIO")
    p.add_argument("--seed", type=int, default=1)
    p.set_defaults(run=cmd_realism)
    p = sub.add_parser("web", help="the web interface, on this computer only; it takes the place of one that is still running")
    p.add_argument("--port", type=int, help="default: 8200, or the next one free")
    p.add_argument("--beside", action="store_true", help="leave a CQLab that is running alone, and run beside it")
    p.add_argument("--no-browser", action="store_true")
    p.set_defaults(run=cmd_web)
    for name in [n for n in sub.choices if not edition.has("command", n)]:      # an edition with fewer, such as the beta
        del sub.choices[name]
    sub._choices_actions[:] = [a for a in sub._choices_actions if edition.has("command", a.dest)]
    sub.metavar = "{" + ",".join(sub.choices) + "}"
    args = ap.parse_args(argv)
    try:
        args.run(args)
    except (ValueError, RuntimeError, OSError) as exc:
        print(f"cqlab: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130
    return 0
