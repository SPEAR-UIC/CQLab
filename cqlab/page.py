"""A match as one web page that needs nothing else: to mail, to publish, to open in five years.

  build([record("fcfs", "burst"), record("sjf", "burst")])  ->  the page's text
"""

from __future__ import annotations

import base64
import gzip
import html
import json

from . import __version__, places

STATIC = places.PACKAGE / "web" / "static"
SCRIPTS = ["util.js", "replay.js", "draw.js", "watch.js", "analysis.js"]


def build(recordings: list[dict]) -> str:
    if not 1 <= len(recordings) <= 4:
        raise ValueError("a page shows up to four matches side by side")
    read = lambda name: (STATIC / name).read_text(encoding="utf-8")
    index = read("index.html")
    part = lambda name: index[index.index(f"<!-- {name} -->"):index.index(f"<!-- /{name} -->")]
    stage = part("tabs") + part("stage")
    data = base64.b64encode(gzip.compress(json.dumps(recordings, allow_nan=False, separators=(",", ":")).encode(), 9)).decode()
    match = recordings[0]["match"]
    title = f"{', '.join(r['match']['scheduler'] for r in recordings)} on {match['scenario']}, seed {match['seed']}"
    scripts = "\n".join(read(s) for s in SCRIPTS)
    return f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="generator" content="CQLab {__version__}">
<title>{html.escape(title)}</title>
<style>
{read("style.css")}
</style>
</head>
<body>
<main>
<h1 class="shared">{html.escape(title)}</h1>
<p class="small">A recorded match of CQLab {__version__}. Machine and jobs are simulated. Press Play, or click anything. <button type="button" class="link" id="theme">Light or dark</button></p>
<div id="w-error" class="notice bad" hidden></div>
<div id="page-lab">
{stage}
</div>
</main>
<div id="tip" role="status" hidden></div>
<script type="text/plain" id="recordings">{data}</script>
<script>
{scripts}
embed();
</script>
</body>
</html>
"""
