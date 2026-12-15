/* CQLab: small helpers used by every script. */
"use strict";

const $ = id => document.getElementById(id);
const esc = s => String(s).replace(/[&<>"']/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
const title = s => s.replace(/_/g, " ").replace(/\bio\b/g, "IO"), Title = s => title(s).replace(/^./, c => c.toUpperCase());
/* The numbers a scenario is made of. key: label, unit, how many shown units make one (shares are shown as %). */
const KNOBS = [
    ["Work", [["load", "Load", "% of the machine", 100], ["days", "Length", "days", 1], ["campaign", "Burstiness", "× usual", 1], ["size_scale", "Job size", "× usual", 1], ["run_scale", "Job length", "× usual", 1], ["capability", "Very large jobs", "% of sendings", 100], ["giants", "All-to-all giants", "% of sendings", 100], ["big_memory", "Large-memory jobs", "% of jobs", 100], ["estimate", "Over-asking for time", "× usual", 1], ["reacts", "Waits for the last job", "% of sendings", 100]]],
    ["Network and files", [["taper", "Bandwidth out of a group", "% of its nodes'", 100], ["penalty", "Extra time out of a group", "%", 100], ["adaptive", "Detours around busy links", "% of detours", 100], ["comm_scale", "Communication", "× usual", 1], ["traffic", "Sent while communicating", "× measured", 1], ["bursts", "Traffic swings by", "% of its mean", 100], ["file_system", "File system bandwidth", "% of its own", 100], ["file_bursts", "File traffic swings by", "% of its mean", 100], ["io_scale", "File access", "× usual", 1]]],
    ["Nodes, heat and power", [["spread", "Nodes differ by", "%", 100], ["slow_fraction", "Slow nodes", "% of nodes", 100], ["slow_factor", "Speed of slow nodes", "%", 100], ["busy_speed", "Speed in working hours", "%", 100], ["bad_speed", "Speed on bad Wednesdays", "%", 100], ["supply_c", "Coolant", "°C", 1], ["wave_c", "Heat wave", "°C warmer", 1], ["power_scale", "Power of jobs", "× usual", 1], ["cap", "Power cap", "% of peak, 0: none", 100], ["mtbf_hours", "A node fails every", "hours, 0: never", 1], ["mttr_hours", "Back after", "hours", 1]]],
];
/* One of them in words, by its name in a scenario's brackets: "taper=0.1" is "bandwidth out of a group 10%". */
function sayNumber(key, value) {
    if (key in APP_NAMES) return `${+Number(value).toPrecision(4)} parts ${APP_NAMES[key].replace(/^[A-Z](?=[a-z])/, c => c.toLowerCase())}`;
    const k = key === "offered" ? "load" : key, knob = KNOBS.flatMap(([, rows]) => rows).find(r => r[0] === k); if (!knob) return `${key} ${value}`;
    const [, label, unit, f] = knob, x = +(Number(value) * f).toPrecision(4);
    return `${label.toLowerCase()} ${unit.startsWith("%") ? `${x}%` : unit.startsWith("×") ? `×${x}` : unit.startsWith("°C") ? `${x} °C` : `${x} ${unit.split(",")[0]}`}`;
}
const inBrackets = text => text.split(" ").map(p => { const [k, v] = p.split("="); return k.startsWith("vary_") ? `${{ vary_run: "run time", vary_network: "network time", vary_power: "power" }[k]} ±${v}` : v.endsWith("%") ? `${k} ${v}` : sayNumber(k, v); }).join(", ");
/* "giant/network_heavy (network=150%)" in words; `bare` without the machine. */
/* Was it planned as up to version 0.13? (Rules.as_before in matches.py) */
const older = (b, v) => { const by = b.made_with && b.made_with.cqlab; return !by || by.split(".").map(Number).reduce((s, x, i) => s + x / 1000 ** i, 0) < v; };
const plannedBefore = b => !!(b.rules && b.rules.as_before) || older(b, 0.014);
/* Did some of its schedulers see only part of a very long queue? (Rules.short_sight) Only those that are asked step by step: of the names here random, what came from a file, and all where predictions were off. */
function shortSighted(b) {
    const r = b.rules || {}; if (r.short_sight) return true; if (!r.go_on || !older(b, 0.018)) return false; if (![undefined, null, "exact"].includes(r.predictions)) return true;
    return b.schedulers.some(s => { const name = s.replace(/ [@[{].*$/, ""); return name === "random" || /^[A-Za-z_]\w*$/.test(name) && !(name in Lab.about.names.job) && !Lab.about.schedulers.some(x => x.name === name); });
}
/* Did the machine's clock begin at midnight with every match? (Rules.midnight) It matters where something follows the hour. */
function atMidnight(b) {
    const r = b.rules || {}; if (r.midnight) return true; if (!older(b, 0.019)) return false;
    return b.scenarios.some(s => /temporal|power_cap|heat_wave|everything|busy_speed|bad_speed|wave_c|cap=/.test(s)) || b.schedulers.some(s => /\b(hour|price|carbon)\b/.test(s)) || Object.values((b.made_with || {}).rules || {}).some(s => /\b(hour|price|carbon)\b/.test(s));
}
/* What an older result did otherwise, in words: { as_before, short_sight, midnight }. */
function oldWays(b) {
    const ways = { as_before: plannedBefore(b), short_sight: !plannedBefore(b) && shortSighted(b), midnight: !plannedBefore(b) && atMidnight(b) };
    return { ...ways, any: ways.as_before || ways.short_sight || ways.midnight, how: [ways.as_before && "plans a little less exactly, and links that can carry too much", ways.short_sight && "schedulers such as random do not see the newest jobs of a very long queue", ways.midnight && "every match begins at midnight, whatever the hour of its first job"].filter(Boolean).join("; ") };
}
/* How a match says who waited for an earlier job: "40%" of submissions, or (true) those that do in the trace. */
const waits = react => react === true ? "Some users waited for their last job, as in the trace" : `${react} of submissions waited for their user's last job`;
/* Networks that a machine which is nobody's can have: "mini-torus". */
const LAYOUT_NAMES = { dragonfly: "dragonfly", fat_tree: "fat tree", thin_tree: "2:1 fat tree", torus: "3D torus", hypercube: "hypercube" };
const machineName = m => { const [base, layout] = m.split("-"); return LAYOUT_NAMES[layout] ? `${base} (${LAYOUT_NAMES[layout]})` : m; };
function placeName(s, bare) {
    s = String(s).replace(/\+/g, " + "); const m = s.match(/^(?:([^/]*)\/)?(.*?)(?:\s*\((.*)\))?$/), on = !bare && m[1] && m[1] !== "mine" ? ` on ${machineName(m[1])}` : "";
    return (bare === undefined ? title : Title)(m[2]) + (m[3] ? `, ${inBrackets(m[3])}` : "") + on;
}
/* A draw in words: 200 of them belong to one seed. */
const drawName = (n, scenario) => /^mine\//.test(scenario || "") && n <= 200 ? `draw ${n}` : `seed ${Math.floor((n - 1) / 200) + 1}, trial ${(n - 1) % 200 + 1}`;
const num = (x, d = 1) => Number(x).toLocaleString(undefined, { minimumFractionDigits: d, maximumFractionDigits: d });
const hours = s => s >= 86400 ? `${num(s / 86400)} d` : s >= 3600 ? `${num(s / 3600)} h` : s >= 60 ? `${Math.round(s / 60)} min` : `${Math.round(s)} s`;

async function ask(path, body) {
    let r;
    try { r = await fetch(path, body === undefined ? {} : { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) }); }
    catch { throw new Error("CQLab is not answering. Is it still running in its terminal?"); }
    const theirs = r.headers.get("X-CQLab");
    if (ask.version && theirs !== ask.version) {         // a newer CQLab took over at this address: so does its page, once
        if (Date.now() - (Number(sessionStorage.getItem("cqlab-again")) || 0) > 15000) { sessionStorage.setItem("cqlab-again", Date.now()); location.reload(); } else complain($("fatal"), "CQLab was started again in another version. Reload this page.");
    }
    ask.version = ask.version || theirs;
    const data = await r.json();
    if (!r.ok) throw new Error(data.error || `the server answered ${r.status}`);
    return data;
}
function complain(el, text) { el.textContent = text || ""; el.hidden = !text; }

/* A recording from a file may come from anyone: no text in it may act as markup.
   Names of schedulers are formulas, with < and >; they are escaped wherever they are shown. */
const parseRecording = text => JSON.parse(text, (k, v) => typeof v === "string" && k !== "scheduler" ? v.replace(/[<>&"'`]/g, "") : v);

/* Where things were, and then from there to where they are now. What has the same data-k is the same thing. */
const Glide = {
    from: box => new Map(box ? [...box.querySelectorAll("[data-k]")].map(e => [e.dataset.k, { transform: e.style.transform, width: e.style.width }]) : []),
    to(box, was) {
        if (!was || !was.size || matchMedia("(prefers-reduced-motion: reduce)").matches) return; const all = [...box.querySelectorAll("[data-k]")]; if (all.length > 1500) return;
        for (const e of all) { const o = was.get(e.dataset.k); if (!o) e.animate([{ opacity: 0 }, { opacity: 1 }], 260); else if (o.transform !== e.style.transform || o.width !== e.style.width) e.animate([{ transform: o.transform, ...(o.width ? { width: o.width } : {}) }, { transform: e.style.transform, ...(e.style.width ? { width: e.style.width } : {}) }], { duration: 420, easing: "cubic-bezier(.3,.7,.2,1)" }); }
    },
};

/* Round values between two ends, about five of them. */
function ticks(lo, hi) {
    const raw = (hi - lo) / 5, p = 10 ** Math.floor(Math.log10(raw)), step = [1, 2, 5, 10].map(k => k * p).find(s => s >= raw);
    const out = []; for (let t = Math.ceil(lo / step) * step; t <= hi; t += step) out.push(Math.abs(t) < step / 1e6 ? 0 : t); return out;
}

const csvRow = row => row.map(v => /[",\n]/.test(String(v)) ? `"${String(v).replace(/"/g, '""')}"` : v).join(",");
function download(name, type, data) {
    const a = document.createElement("a"); a.href = data instanceof Blob ? URL.createObjectURL(data) : URL.createObjectURL(new Blob([data], { type })); a.download = name; a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 2000);
}
/* A figure as a PNG, on the page's own background. */
function savePicture(figure, name) {
    const file = `cqlab_${name.replace(/[^A-Za-z0-9]+/g, "_")}.png`, c = figure.querySelector("canvas"), svg = figure.querySelector("svg");
    const finish = (w, h, draw) => { const out = document.createElement("canvas"); out.width = w; out.height = h; const g = out.getContext("2d"); g.fillStyle = Paint.theme.surface; g.fillRect(0, 0, w, h); draw(g); out.toBlob(b => download(file, "image/png", b)); };
    if (c) return finish(c.width, c.height, g => g.drawImage(c, 0, 0));
    const css = getComputedStyle(document.documentElement), w = svg.clientWidth, h = svg.clientHeight, copy = svg.cloneNode(true); copy.setAttribute("xmlns", "http://www.w3.org/2000/svg"); copy.setAttribute("width", w); copy.setAttribute("height", h);
    const text = copy.outerHTML.replace(/var\((--[a-z0-9-]+)\)/g, (_, k) => css.getPropertyValue(k).trim()).replace(/<svg([^>]*)>/, `<svg$1><style>text{font:12.5px Helvetica,Arial,sans-serif;fill:${css.getPropertyValue("--ink")}}.soft{fill:${css.getPropertyValue("--soft")}}</style>`);
    const img = new Image(); img.onload = () => finish(w * 2, h * 2, g => g.drawImage(img, 0, 0, w * 2, h * 2)); img.src = "data:image/svg+xml;charset=utf-8," + encodeURIComponent(text);
}
