"""Results to look at: as a table, as a picture, and in the browser.

Whatever CQLab finds out can be shown in the same three ways, and none needs anything installed:

  print(x)         a table, in words and numbers
  x.plot()         a Picture: an SVG drawing, to save, to open, and shown by itself in a notebook
  x.dashboard()    the interactive page, with this result open
"""

from __future__ import annotations

import html
import json
import math
import socket
import sys
import tempfile
import threading
import time
import urllib.request
import webbrowser
from pathlib import Path
from urllib.parse import quote

INK, SOFT, FAINT, LINE, PAPER = "#18181c", "#62626e", "#a3a3ae", "#dddde4", "#ffffff"
GOOD, BAD, OPEN = "#257de0", "#c2410c", "#8b8b97"                  # clearly better, clearly worse, not clear: as on the page
RUNS = ("#3b93ea", "#8a4fe0", "#0a9a8f", "#e0620d")
KINDS = ("#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", "#008a17", "#6a4ce2", "#ec4647")
SANS, MONO = "'Avenir Next','Segoe UI','Helvetica Neue',Arial,sans-serif", "ui-monospace,'SF Mono',Menlo,Consolas,monospace"


class Picture:
    """An SVG drawing. In a notebook it appears by itself; elsewhere show() opens it and save() keeps it."""

    def __init__(self, svg: str, title: str):
        self.svg, self.title = svg, title

    def _repr_html_(self) -> str:
        return self.svg

    def save(self, path: str | Path) -> Path:
        """.svg, or .html for a page with nothing else."""
        path = Path(path)
        if path.suffix.lower() not in (".svg", ".html"):
            raise ValueError(f"cannot save as {path}: a picture is an .svg or an .html")
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(self.svg if path.suffix.lower() == ".svg" else f'<!DOCTYPE html><meta charset="utf-8"><title>{html.escape(self.title)}</title><body style="margin:24px;background:{PAPER}">{self.svg}', encoding="utf-8")
        return path

    def show(self) -> Path:
        """Open it in the browser."""
        path = self.save(Path(tempfile.mkdtemp(prefix="cqlib_")) / "picture.html")
        webbrowser.open(path.as_uri())
        return path

    def __repr__(self) -> str:
        return f"<Picture: {self.title}. show() opens it, save('name.svg') keeps it>"


def _t(x: float, y: float, text: str, size: float = 12, fill: str = INK, anchor: str = "start", mono: bool = False, bold: bool = False) -> str:
    font = f' font-family="{MONO}"' if mono else ""
    weight = ' font-weight="600"' if bold else ""
    return f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size:g}" fill="{fill}" text-anchor="{anchor}"{font}{weight}>{html.escape(text)}</text>'


def _svg(width: float, height: float, parts: list[str], title: str) -> Picture:
    return Picture(f'<svg xmlns="http://www.w3.org/2000/svg" width="{width:.0f}" height="{height:.0f}" viewBox="0 0 {width:.0f} {height:.0f}" font-family="{SANS}" role="img" aria-label="{html.escape(title, quote=True)}">'
                   f'<rect width="100%" height="100%" fill="{PAPER}"/>{"".join(parts)}</svg>', title)


def _cut(text: str, most: int) -> str:
    return text if len(text) <= most else text[:most - 1] + "…"


def _ticks(low: float, high: float, n: int = 5) -> list[float]:
    raw = (high - low) / n or 1.0
    power = 10.0 ** math.floor(math.log10(raw))
    step = next((k * power for k in (1, 2, 5, 10) if k * power >= raw * 0.999), 10 * power)
    first = math.ceil(low / step - 1e-9)
    return [k * step for k in range(first, math.floor(high / step + 1e-9) + 1)]


def intervals(rows: list[dict], title: str, under: str = "", ratio: bool = True, zero: bool = True, say=None, left: str = "lower is better", right: str = "higher") -> Picture:
    """One row for each thing compared: a dot with its 95% interval, and small dots for what is behind it.

    rows: {"name", "value", "low", "high", "tone": a colour, "each": [...], "hint"}. With `ratio` values are relative
    changes, drawn so that half as much and twice as much are equally far from nothing."""
    place = (lambda v: math.log(max(1e-4, 1 + v))) if ratio else (lambda v: v)
    say = say or ((lambda v: f"{100 * v:+.0f}%") if ratio else (lambda v: f"{v:+.1f}"))
    shown = [x for r in rows for x in (r["value"], r.get("low"), r.get("high")) if x is not None] + ([0.0] if zero else [])
    lo, hi = min(map(place, shown)), max(map(place, shown))
    lo, hi = max(lo, math.log(0.02)) if ratio else lo, min(hi, math.log(40)) if ratio else hi
    pad = 0.06 * ((hi - lo) or 1)
    lo, hi = lo - pad, hi + pad
    wide = min(330.0, 24 + 7.3 * max(len(_cut(r["name"], 42)) for r in rows))
    W, L, R, top, step = 860.0, wide, 730.0, 74.0, 30.0
    x = lambda v: L + (min(max(place(v), lo), hi) - lo) / (hi - lo) * (R - L)
    H = top + step * len(rows) + 34
    out = [_t(16, 26, title, 15, bold=True), _t(16, 45, under, 12, SOFT)]
    marks = [v for v in (-0.95, -0.9, -0.75, -0.5, -0.25, 0, 0.5, 1, 3, 9, 30) if lo <= place(v) <= hi] if ratio else [v for v in _ticks(lo, hi)]
    if ratio and len(marks) < 4:
        marks = [v for v in (-0.5, -0.4, -0.3, -0.2, -0.1, -0.05, 0, 0.05, 0.1, 0.2, 0.3, 0.4) if lo <= place(v) <= hi]
    last = -1e9
    for v in marks:
        out.append(f'<line x1="{x(v):.1f}" x2="{x(v):.1f}" y1="{top - 8}" y2="{H - 26}" stroke="{SOFT if v == 0 and zero else LINE}" stroke-width="1"/>')
        if x(v) - last > 44:
            out.append(_t(x(v), H - 10, "0" if v == 0 else say(v), 11, SOFT, "middle"))
            last = x(v)
    if zero and lo < 0 < hi:
        if x(0) - L > 110:
            out.append(_t(x(0) - 8, top - 13, f"← {left}", 11, SOFT, "end"))
        if R - x(0) > 60:
            out.append(_t(x(0) + 8, top - 13, f"{right} →", 11, SOFT))
    for k, r in enumerate(rows):
        y, tone = top + step * k + 12, r.get("tone", OPEN)
        span = "" if r.get("low") is None else f" [{say(r['low'])} to {say(r['high'])}]"
        out.append(f'<g><title>{html.escape(r["name"] + ": " + say(r["value"]) + span + (". " + r["hint"] if r.get("hint") else ""))}</title><rect x="0" y="{y - step / 2:.1f}" width="{W:.0f}" height="{step:.0f}" fill="transparent"/>')
        out.append(_t(16, y + 4, _cut(r["name"], 42), 12, mono=r.get("mono", True)))
        for v in r.get("each", []):                        # those beyond the edge stand at it, hollow
            beyond = not lo <= place(v) <= hi
            out.append(f'<circle cx="{x(v):.1f}" cy="{y - 8:.1f}" r="{1.6 if beyond else 1.8}" fill="{PAPER if beyond else FAINT}"{f" stroke={chr(34)}{FAINT}{chr(34)}" if beyond else ""}/>')
        if r.get("low") is not None:
            out.append(f'<line x1="{x(r["low"]):.1f}" x2="{x(r["high"]):.1f}" y1="{y}" y2="{y}" stroke="{tone}" stroke-width="4" stroke-linecap="round" stroke-opacity=".35"/>')
        hollow = tone == OPEN
        out.append(f'<circle cx="{x(r["value"]):.1f}" cy="{y}" r="5" fill="{PAPER if hollow else tone}" stroke="{tone if hollow else PAPER}" stroke-width="{1.8 if hollow else 1.5}"/>')
        out.append(_t(W - 16, y + 4, r.get("label") or say(r["value"]), 12, anchor="end", bold=not hollow) + "</g>")
    return _svg(W, H, out, title)


def lines(panels: list[dict], title: str, under: str = "", names: list[tuple[str, str]] = (), xs=None, strip: dict | None = None) -> Picture:
    """Pictures over one common axis, under each other. panels: {"title", "lines": [{"color", "x", "y", "low", "high"}], "least", "zero"}.
    xs: {"low", "high", "ticks": [(value, text)], "title", "place"}. strip: {"title", "parts": [(from, to, color, text)], "key"}."""
    W, L, R, tall, gap = 860.0, 64.0, 840.0, 128.0, 34.0
    top = 62.0 + (20 if names else 0)
    out = [_t(16, 26, title, 15, bold=True), _t(16, 45, under, 12, SOFT)]
    at = 16.0
    for name, color in names:
        out.append(f'<line x1="{at:.0f}" x2="{at + 16:.0f}" y1="62" y2="62" stroke="{color}" stroke-width="3"/>' + _t(at + 22, 66, _cut(name, 60), 12, mono=True))
        at += 40 + 7.3 * len(_cut(name, 60))
    place = xs.get("place") or (lambda v: v)
    a, b = place(xs["low"]), place(xs["high"])
    x = lambda v: L + (place(v) - a) / ((b - a) or 1) * (R - L)
    y0 = top
    if strip:
        out.append(_t(16, y0 + 14, strip["title"], 12, SOFT))
        for start, end, color, text in strip["parts"]:
            w = max(1.0, x(end) - x(start) - 1)
            out.append(f'<rect x="{x(start):.1f}" y="{y0 + 22:.1f}" width="{w:.1f}" height="18" rx="2" fill="{color}"><title>{html.escape(text)}</title></rect>')
        at = 64.0
        for text, color in strip["key"]:
            out.append(f'<rect x="{at:.0f}" y="{y0 + 48:.1f}" width="11" height="11" rx="2" fill="{color}"/>' + _t(at + 16, y0 + 58, _cut(text, 40), 11, SOFT, mono=True))
            at += 34 + 6.8 * len(_cut(text, 40))
        y0 += 76
    for p in panels:
        ys = [v for s in p["lines"] for k in ("y", "low", "high") for v in s.get(k) or [] if v is not None and math.isfinite(v)]
        lo, hi = min([*ys, *([0.0] if p.get("zero", True) else [])], default=0.0), max([*ys, p.get("least", 1e-9)], default=1.0)
        hi += 0.04 * ((hi - lo) or 1)
        y = lambda v, lo=lo, hi=hi, y0=y0: y0 + 22 + tall - (v - lo) / ((hi - lo) or 1) * tall
        out.append(_t(16, y0 + 12, p["title"], 12, bold=True))
        for v in _ticks(lo, hi, 4):
            out.append(f'<line x1="{L}" x2="{R}" y1="{y(v):.1f}" y2="{y(v):.1f}" stroke="{SOFT if v == 0 and lo < 0 else LINE}" stroke-width="1"/>' + _t(L - 8, y(v) + 4, (p.get("say") or (lambda v: f"{v:,.6g}"))(v), 11, SOFT, "end"))
        for s in p["lines"]:
            if s.get("low"):
                edge = [(x(u), y(v)) for u, v in zip(s["x"], s["high"])] + [(x(u), y(v)) for u, v in zip(reversed(s["x"]), reversed(s["low"]))]
                out.append(f'<polygon points="{" ".join(f"{u:.1f},{v:.1f}" for u, v in edge)}" fill="{s["color"]}" fill-opacity=".14"/>')
            out.append(f'<polyline points="{" ".join(f"{x(u):.1f},{y(v):.1f}" for u, v in zip(s["x"], s["y"]))}" fill="none" stroke="{s["color"]}" stroke-width="1.8" stroke-linejoin="round"/>')
            for u, v in zip(s["x"], s["y"]) if s.get("dots") else ():
                out.append(f'<circle cx="{x(u):.1f}" cy="{y(v):.1f}" r="4" fill="{s["color"]}" stroke="{PAPER}" stroke-width="1.5"><title>{html.escape(s["dots"](u, v))}</title></circle>')
        for when in p.get("marks", []):
            out.append(f'<line x1="{x(when):.1f}" x2="{x(when):.1f}" y1="{y0 + 22:.1f}" y2="{y0 + 22 + tall:.1f}" stroke="{SOFT}" stroke-dasharray="3 3"/>')
        y0 += 22 + tall + gap
    for v, text in xs["ticks"]:
        out.append(_t(x(v), y0 - gap + 16, text, 11, SOFT, "middle"))
    if xs.get("title"):
        out.append(_t((L + R) / 2, y0 - gap + 33, xs["title"], 11, SOFT, "middle"))
    return _svg(W, y0 + (12 if xs.get("title") else -6), out, title)


def table_html(head: list[str], rows: list[list], title: str = "", foot: str = "") -> str:
    """A plain table for notebooks. Cells are texts; the first column is a name."""
    cell = lambda v, tag, k: f'<{tag} style="text-align:{"left" if not k else "right"};padding:3px 12px 3px 0;border-bottom:1px solid #8883">{html.escape(str(v))}</{tag}>'
    return (f"<p><b>{html.escape(title)}</b></p>" if title else "") + '<table style="border-collapse:collapse;font-variant-numeric:tabular-nums"><tr>' + "".join(cell(h, "th", k) for k, h in enumerate(head)) + "</tr>" \
        + "".join("<tr>" + "".join(cell(v, "td", k) for k, v in enumerate(r)) + "</tr>" for r in rows) + "</table>" + (f'<p style="opacity:.7">{html.escape(foot)}</p>' if foot else "")


# ── The page in the browser ─────────────────────────────────────────────────

_OURS: dict = {}                                       # the server that this process started


def _interactive() -> bool:
    """Whether this process lives on by itself: a notebook, or Python's prompt."""
    return hasattr(sys, "ps1") or bool(sys.flags.interactive) or "ipykernel" in sys.modules


def page_address() -> tuple[str, bool]:
    """(the address of CQLab's page, whether this process had to start it). One that runs already is used if it is this
    very CQLab; otherwise a server starts here and ends with the process."""
    from . import __version__, places
    from .web import server
    if _OURS:
        return _OURS["url"], True
    for port in server.PORTS:
        about = server._who_is_at(port) if _open(port) else None
        if about and about.get("version") == __version__ and about.get("home") == str(places.home()) and not about.get("updated"):
            return f"http://127.0.0.1:{port}", False
    _OURS["url"] = server.start_here()
    return _OURS["url"], True


def _open(port: int) -> bool:
    with socket.socket() as probe:
        probe.settimeout(0.3)
        return not probe.connect_ex(("127.0.0.1", port))


def open_page(where: str = "", send: tuple[str, dict] | None = None, browser: bool = True, wait: bool | None = None) -> str:
    """Open CQLab's page in the browser, at `where`, such as "#tune". `send`: (name, result) is brought there first and
    opened. In a script the call waits until Ctrl-C if the page is served by the script itself, as it ends with it;
    `wait` decides otherwise."""
    at, ours = page_address()
    if send:
        name, result = send
        body = json.dumps({"name": name, "text": json.dumps(result, separators=(",", ":"))}).encode()
        with urllib.request.urlopen(urllib.request.Request(f"{at}/api/result/bring", body, {"Content-Type": "application/json"}), timeout=120) as r:
            where = f"#lab/{quote(json.loads(r.read())['name'])}"
    url = f"{at}/{where}"
    if browser:
        webbrowser.open(url)
    if ours and (not _interactive() if wait is None else wait) and threading.current_thread() is threading.main_thread():
        print(f"The dashboard is at {url}\nCtrl-C closes it and goes on.", flush=True)
        try:
            while True:
                time.sleep(3600)
        except KeyboardInterrupt:
            print()
    return url


def open_file(text: str, name: str, browser: bool = True) -> str:
    """A page that needs no server, kept in a temporary folder."""
    path = Path(tempfile.mkdtemp(prefix="cqlib_")) / name
    path.write_text(text, encoding="utf-8")
    if browser:
        webbrowser.open(path.as_uri())
    return path.as_uri()
