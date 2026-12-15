"""What CQLib's functions give: results that can be printed, drawn and opened in the browser."""

from __future__ import annotations

import json
from pathlib import Path

from cqlab import doubts, page, show, upgrade, why
from cqlab.matches import METRICS, Board


class Result:
    """print(x): a table. x.plot(): a picture. x.dashboard(): the interactive page. In a notebook it shows itself."""

    def table(self) -> str:
        raise NotImplementedError

    def plot(self) -> show.Picture:
        raise NotImplementedError

    def dashboard(self, **how) -> str:
        raise NotImplementedError

    def __str__(self) -> str:
        return self.table()

    def __repr__(self) -> str:
        return self.table()

    def _repr_html_(self) -> str:
        import html
        return f'<pre style="line-height:1.35">{html.escape(self.table())}</pre>{self.plot().svg}'


class Listing(Result):
    """Names, and what they are."""

    def __init__(self, title: str, head: tuple, rows: list[tuple], foot: str = ""):
        self.title, self.head, self.rows, self.foot = title, head, rows, foot
        self.names = [r[0] for r in rows]

    def __iter__(self):
        return iter(self.names)

    def __len__(self) -> int:
        return len(self.names)

    def __contains__(self, name) -> bool:
        return name in self.names

    def table(self) -> str:
        wide = [max(len(str(x)) for x in column) for column in zip(self.head, *self.rows)]
        line = lambda r: "  ".join(str(v).ljust(w) for v, w in zip(r, wide)).rstrip()
        return "\n".join([line(self.head), line(["-" * w for w in wide]), *map(line, self.rows), *([self.foot] if self.foot else [])])

    def plot(self):
        raise TypeError("a list of names has no picture")

    def dashboard(self, **how) -> str:
        return show.open_page({"Scenarios": "#lab", "Schedulers": "#tune"}.get(self.title, ""), **how)

    def _repr_html_(self) -> str:
        return show.table_html(list(self.head), self.rows, self.title, self.foot)


class Recording(Result):
    """One match, for one scheduler or up to four side by side. recording.runs(0), .jobs(0) and .raw[0] hold everything
    that happened: where and when each job ran, what slowed it, power, links, heat."""

    SHOWN = (("slowdown", "slowdown"), ("wait_h", "average wait, h"), ("turnaround_h", "time to result, h"), ("unfair", "unequal treatment"), ("energy_mwh", "energy, MWh"))

    def __init__(self, raw: list[dict]):
        self.raw = raw

    @property
    def names(self) -> list[str]:
        return [r["match"]["scheduler"] for r in self.raw]

    def runs(self, which: int = 0) -> list[dict]:
        return self.raw[which]["runs"]

    def jobs(self, which: int = 0) -> list[dict]:
        return self.raw[which]["jobs"]

    def table(self) -> str:
        m, wide = self.raw[0]["match"], max(len(n) for n in self.names) + 2
        out = [f"{m['scenario']}, draw {m['seed']}: {m['jobs']:,} jobs that count, on a machine {100 * m['filled']:.0f}% full at the start", " " * wide + "".join(f"{label:>{len(label) + 3}}" for _, label in self.SHOWN)]
        return "\n".join(out + [f"{r['match']['scheduler']:<{wide}}" + "".join(f"{r['match'][k]:>{len(label) + 3}.2f}" for k, label in self.SHOWN) for r in self.raw] + ["One match says little about who is better: compare() does."])

    def plot(self, start_h: float | None = None, end_h: float | None = None) -> show.Picture:
        """Nodes busy and jobs waiting over time; for an agent also the rule in force. Hours since the first job."""
        head, over = self.raw[0], max(r["now"] for r in self.raw)
        begin = 0.0 if start_h is None else 3600 * start_h
        end = over if end_h is None else min(over, 3600 * end_h)
        if not 0 <= begin < end:
            raise ValueError(f"the match goes from 0 to {over / 3600:.1f} h")
        grid = [begin + (end - begin) * k / 500 for k in range(501)]
        panels: list[dict] = [{"title": "Nodes busy, %", "lines": [], "least": 100, "marks": []}, {"title": "Jobs waiting", "lines": [], "least": 5, "marks": []}]
        for r, color in zip(self.raw, show.RUNS):
            nodes = len(r["machine"]["nodes"]["rack"])
            busy, waiting = [], []
            sent = {j["id"]: j["submit"] for j in r["jobs"]}
            for run in r["runs"]:
                over = run["end"] if run["end"] is not None else float("inf")
                n = sum(last - first + 1 for first, last in run["nodes"])
                busy += [(run["start"], n), (over, -n)]
                waiting.append((run["start"], -1))
            waiting += [(t, 1) for t in sent.values()] + [(q["time"], 1) for q in r["requeues"] if "time" in q]
            for panel, events, size in ((panels[0], busy, 100 / nodes), (panels[1], waiting, 1)):
                events.sort()
                level, k, ys = 0, 0, []
                for t in grid:
                    while k < len(events) and events[k][0] <= t:
                        level += events[k][1]
                        k += 1
                    ys.append(level * size)
                panel["lines"].append({"color": color, "x": grid, "y": ys})
        for panel in panels:
            panel["marks"] = [head["took_over"]] if begin < head["took_over"] < end else []
        ticks = [(3600 * h, f"{h:g} h") for h in show._ticks(begin / 3600, end / 3600, 8)]
        strip, m = self._strip(begin, end), head["match"]
        return show.lines(panels, f"{m['scenario']}, draw {m['seed']}", "Dashed: the schedulers take over from first come, first served. Jobs sent later than those that count keep the machine busy.",
                          [(n, c) for n, c in zip(self.names, show.RUNS)] if len(self.raw) > 1 else [], {"low": begin, "high": end, "ticks": ticks}, strip)

    def _strip(self, begin: float, end: float) -> dict | None:
        """The rule in force, where an agent played."""
        calls = next((r["calls"] for r in self.raw if r.get("calls")), None)
        if not calls:
            return None
        colors, parts = {}, []
        for k, c in enumerate(calls):
            rule = c["in_force"]["rule"]
            colors.setdefault(rule, show.KINDS[len(colors)] if len(colors) < len(show.KINDS) else show.FAINT)
            until = min(end, calls[k + 1]["time"] if k + 1 < len(calls) else end)
            if until <= begin or c["time"] >= end:
                continue
            if parts and parts[-1][3] == rule:
                parts[-1][1] = until
            else:
                parts.append([max(begin, c["time"]), until, colors[rule], rule])
        return {"title": f"The rule in force: {len(calls)} questions to the agent", "parts": parts, "key": list(colors.items())[:8]}

    def dashboard(self, browser: bool = True, **_) -> str:
        """The match to play back, with every node, link and job: a page that needs no server."""
        return show.open_file(page.build(self.raw), "match.html", browser)

    def save(self, path: str | Path) -> Path:
        """.html to watch anywhere, .json for the raw recording."""
        path = Path(path)
        if path.suffix.lower() not in (".html", ".json"):
            raise ValueError(f"cannot save as {path}: a match is an .html or a .json")
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(page.build(self.raw) if path.suffix.lower() == ".html" else json.dumps(self.raw, allow_nan=False), encoding="utf-8")
        return path


def _tone(low, high, sure: bool = True) -> str:
    return show.OPEN if low is None or low <= 0 <= high or not sure else show.GOOD if high < 0 else show.BAD


class Sweep(Result):
    """One number of a formula at several values. sweep.rows holds them."""

    SHOWN = (("slowdown", "Slowdown"), ("wait_h", "Average wait"), ("unfair", "Unequal treatment"))

    def __init__(self, formula: str, number: int, rows: list[dict], trials: int):
        self.formula, self.number, self.rows, self.trials = formula, number, rows, trials

    def table(self) -> str:
        def say(c):
            f = (lambda x: f"{100 * x:+.1f}%") if c["kind"] == "ratio" else (lambda x: f"{x:+.1f}")
            return f(c["change"]) + ("" if c["low"] is None else f" [{f(c['low'])}, {f(c['high'])}]")
        out = [f"{self.formula}, number {self.number}: change from fcfs over {self.trials} trials, with 95% intervals. Lower is better.", f"{'value':>10}  " + "".join(f"{label:<28}" for _, label in self.SHOWN)]
        return "\n".join(out + [f"{r['value']:>10.4g}  " + "".join(f"{say(r[k]) if k in r else '-':<28}" for k, _ in self.SHOWN) for r in self.rows] + ["The best of many settings is partly the luckiest: test() it on fresh draws."])

    def plot(self) -> show.Picture:
        xs, panels = [r["value"] for r in self.rows], []
        for key, label in self.SHOWN[:2]:
            rows = [r for r in self.rows if key in r]
            panels.append({"title": f"{label}, change from fcfs in %", "lines": [{"color": show.GOOD, "x": [r["value"] for r in rows], "y": [100 * r[key]["change"] for r in rows], "low": [100 * r[key]["low"] for r in rows if r[key]["low"] is not None], "high": [100 * r[key]["high"] for r in rows if r[key]["high"] is not None],
                                                                                 "dots": lambda u, v: f"{u:g}: {v:+.1f}%"}]})
        return show.lines(panels, self.formula, f"Number {self.number} at several values, {self.trials} trials each, with 95% intervals. Lower is better.", xs={"low": min(xs), "high": max(xs), "ticks": [(x, f"{x:g}") for x in xs], "title": "value"})

    def dashboard(self, **how) -> str:
        """The page Tune, where every number has a slider."""
        return show.open_page("#tune", **how)


class Upgrade(Result):
    """What each option does, and what it is worth in nodes. upgrade.board holds the matches."""

    def __init__(self, board: Board, said: dict):
        self.board, self.said = board, said

    def table(self) -> str:
        return upgrade.text(self.said)

    def plot(self, metric: str = "turnaround_h") -> show.Picture:
        """Worth in nodes, with intervals."""
        rows = []
        for who, w in self.said["worth"][metric]["worth"].items():
            at = lambda x: 150.0 if x is None else x
            rows.append({"name": who, "value": at(w["nodes"]), "low": at(w["low"]), "high": at(w["high"]), "tone": show.GOOD, "label": "over 150%" if w["nodes"] is None else f"{w['nodes']:.0f}%"})
        return show.intervals(sorted(rows, key=lambda r: -r["value"]), "As much as a machine larger by …", f"{METRICS[metric][0].split(':')[0]}, measured against {self.said['reference']} on larger machines. {len(self.said['seeds'])} trials, 95% intervals.", ratio=False, zero=False, say=lambda v: f"{v:.0f}%")

    def dashboard(self, **how) -> str:
        return self.board.dashboard(**how)

    def save(self, path) -> Path:
        return self.board.save(path)


class Holds(Result):
    """The result again with each assumption changed. holds.said has the numbers."""

    def __init__(self, board: Board, said: dict):
        self.board, self.said = board, said

    def table(self, metric: str = "slowdown") -> str:
        return doubts.text(self.said, metric)

    def plot(self, scheduler: str | None = None, metric: str = "slowdown") -> show.Picture:
        others = [s for s in self.said["schedulers"] if s != self.said["reference"]]
        who = scheduler or others[0]
        if who not in others:
            raise ValueError(f"choose one of: {', '.join(others)}")
        place = "all" if len(self.said["scenarios"]) > 1 else self.said["scenarios"][0]
        it = self.said["measures"][metric]["places"][place][who]
        row = lambda name, r: {"name": name, "value": r["change"], "low": r["low"], "high": r["high"], "tone": _tone(r["low"], r["high"]), "mono": False}
        rows = [row("As it is", it["was"])] + [row(f"{a['name']}: {a['to']}", r) for a, r in zip(self.said["rows"], it["rows"]) if r]
        return show.intervals(rows, f"Does it hold? {who} against {self.said['reference']}", f"{METRICS[metric][0].split(':')[0]}, {self.said['trials']} trials, one assumption changed at a time", ratio=METRICS[metric][2] == "ratio")

    def dashboard(self, **how) -> str:
        return self.board.dashboard(**how)


class Why(Result):
    """Where a difference comes from. why.said has every group of jobs, why.words the sentences."""

    def __init__(self, board: Board, said: dict):
        self.board, self.said, self.words = board, said, said["words"]

    def table(self, by: str = "length") -> str:
        """by: "length", "asked", "size", "app" or "user"."""
        return why.text(self.said, by)

    def plot(self, by: str = "length") -> show.Picture:
        g = self.said["groups"][by]
        rows = [{"name": f"{r['name']} ({100 * r['jobs']:.0f}% of jobs)", "value": r["points"], "low": r.get("low"), "high": r.get("high"), "tone": _tone(r.get("low"), r.get("high")), "mono": False, "hint": f"waited {r['wait']:.0f} s, under {self.said['reference']} {r['wait_ref']:.0f} s"} for r in g["rows"]]
        return show.intervals(rows, f"Why {self.said['scheduler']} differs from {self.said['reference']}", f"{g['title']}: how much each kind of job adds to the change in slowdown, in points of percent", ratio=False, say=lambda v: "0.0" if abs(v) < 0.05 else f"{v:+.1f}")

    def dashboard(self, **how) -> str:
        return self.board.dashboard(**how)


class Realism(Result):
    """A scenario's jobs beside those of five real machines. realism.rows holds the statistics."""

    def __init__(self, scenario: str, rows: list[dict]):
        self.scenario, self.rows = scenario, rows

    @staticmethod
    def _say(r, x) -> str:
        if x is None:
            return "-"
        return (f"{x:,.0f} s" if x < 120 else f"{x / 60:,.0f} min" if x < 7200 else f"{x / 3600:,.1f} h") if r["unit"] == "s" else f"{100 * x:.1f}%" if r["unit"] == "%" else f"{x:.2f}"

    def table(self) -> str:
        wide = max(len(r["words"]) for r in self.rows) + 2
        return "\n".join([f"{self.scenario}: {sum(r['inside'] for r in self.rows)} of {len(self.rows)} statistics inside what five real machines show"]
                         + [f"{' ' if r['inside'] else '!'} {r['words']:<{wide}}{self._say(r, r['value']):>10}   real: {self._say(r, r['low'])} to {self._say(r, r['high'])}" for r in self.rows])

    def plot(self) -> show.Picture:
        """Where each statistic lies between the lowest (0) and the highest (1) of the real machines."""
        rows = []
        for r in self.rows:
            if r["value"] is None or r["high"] == r["low"]:
                continue
            at = min(2.0, max(-1.0, (r["value"] - r["low"]) / (r["high"] - r["low"])))
            rows.append({"name": r["words"], "value": at, "tone": show.GOOD if r["inside"] else show.BAD, "mono": False, "label": self._say(r, r["value"]), "hint": f"real machines: {self._say(r, r['low'])} to {self._say(r, r['high'])}",
                         "each": [min(2.0, max(-1.0, (v - r["low"]) / (r["high"] - r["low"]))) for v in r["middles"].values() if v is not None]})
        return show.intervals(rows, f"How real are the jobs of {self.scenario}?", "Each statistic between the lowest (0) and the highest (1) that five real machines show; small dots: their typical values", ratio=False, zero=False, say=lambda v: f"{v:g}")

    def dashboard(self, **how) -> str:
        return show.open_page("#design", **how)
