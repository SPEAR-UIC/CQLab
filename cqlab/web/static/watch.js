/* CQLab: the stage. Up to four schedulers on the same match, played back side by side. */
"use strict";

const SPEEDS = [[60, "1 min"], [300, "5 min"], [900, "15 min"], [1800, "30 min"], [3600, "1 hour"], [10800, "3 hours"], [43200, "12 hours"], [86400, "1 day"]];
const CAUSES = [["network", "Busy network", "--c1"], ["nodes", "Slow or hot nodes", "--c2"], ["files", "Busy file system", "--c3"], ["other", "Whole machine slower", "--faint"]];
const GRAPHS = [
    ["race", "Average wait so far", "h", {}], ["busy", "Nodes busy", "%", { least: 100 }], ["queue", "Jobs waiting", "", {}], ["power", "Power", "MW", {}],
    ["link", "Busiest network link", "% of its bandwidth wanted", { limit: 100, limitName: "full", least: 100 }], ["files", "File system", "% of its bandwidth wanted", { limit: 100, limitName: "full", least: 100 }],
    ["stretch", "Running jobs take longer by", "%", {}], ["heat", "Hottest node", "°C", { zero: false }], ["scatter", "Free nodes not in one piece", "%", { least: 100 }], ["arrive", "Jobs submitted", "per hour", {}], ["finish", "Jobs finished", "per hour", {}], ["price", "Electricity price", "per kWh", {}], ["carbon", "Grid carbon", "g CO₂ per kWh", {}],
];

/* What an agent was asked, and what it said (the "calls" of a recording). */
const Asked = {
    WHY: { start: "the match begins", timer: "a fixed time", sent: "a job was sent", ended: "a job ended", cut: "a job was cut short", nodes: "nodes failed or came back", stuck: "nothing runs, and nobody may start" },
    why: q => q.why.map(w => esc(Asked.WHY[w] || w)).join(", "),
    answer(q) {
        const s = q.said || {}, jobs = (s.jobs || []).length, rule = s.rule && (s.rule === "none" ? "nobody else" : `<code>${esc(s.rule)}</code>`);
        return (q.problem ? `<b class="worse">no answer that could be used</b>` : jobs ? `${jobs} job${jobs > 1 ? "s" : ""} first${rule ? `, then ${rule}` : ""}` : rule ? (s.rule === "none" ? "nobody may start" : rule) : `as before${q.in_force ? `, ${q.in_force.rule === "none" ? "only the jobs it names" : `<code>${esc(q.in_force.rule)}</code>`}` : ""}`) + (s.reason ? ` <span class="small">${esc(s.reason)}</span>` : "");
    },
    at(r, t) { const c = r.rec.calls || []; let last = null; for (const q of c) { if (q.time > t) break; last = q; } return last; },
};

/* A small label by the pointer, shared by every picture. */
const Tip = {
    show(e, html) { const t = $("tip"); if (!html) return this.hide(); t.innerHTML = html; t.hidden = false; const w = t.offsetWidth, h = t.offsetHeight; t.style.left = Math.max(6, Math.min(innerWidth - w - 8, e.clientX + 14)) + "px"; t.style.top = (e.clientY + h + 22 > innerHeight ? e.clientY - h - 12 : e.clientY + 16) + "px"; },
    hide() { $("tip").hidden = true; },
    on(canvas, find, click) {
        const at = e => { const b = canvas.getBoundingClientRect(); return [e.clientX - b.left, e.clientY - b.top]; };
        canvas.onpointermove = e => this.show(e, find(...at(e)));
        canvas.onpointerleave = () => { this.hide(); find(-1, -1); };
        if (click) canvas.onclick = e => click(...at(e), e);
    },
};

/* The views of the page. An element with data-pane="watch time" is there under these tabs. */
const Tabs = {
    now: "watch", onshow: null,
    wire() {
        const bar = $("tabs");
        bar.onclick = e => { const b = e.target.closest("[data-tab]"); if (b) this.show(b.dataset.tab); };
        bar.onkeydown = e => {
            const all = [...bar.querySelectorAll("[data-tab]:not([hidden])")], k = all.findIndex(b => b.dataset.tab === this.now), to = { ArrowRight: k + 1, ArrowLeft: k - 1, Home: 0, End: all.length - 1 }[e.key];
            if (to === undefined) return; e.preventDefault(); e.stopPropagation(); const b = all[(to + all.length) % all.length]; this.show(b.dataset.tab); b.focus();
        };
        this.show(this.now);
    },
    /* Some views are there only after an experiment. */
    offer(name, yes) { const b = document.querySelector(`[data-tab="${name}"]`); if (b) b.hidden = !yes; if (!yes && this.now === name) this.show("watch"); },
    show(name) {
        this.now = name;
        document.querySelectorAll("[data-tab]").forEach(b => { const on = b.dataset.tab === name; b.setAttribute("aria-selected", on); b.tabIndex = on ? 0 : -1; });
        document.querySelectorAll("[data-pane]").forEach(p => p.classList.toggle("off", !p.dataset.pane.split(" ").includes(name)));
        $("stage").dataset.view = name; Tip.hide(); Watch.resize(); if (this.onshow) this.onshow(name);
    },
};

const Watch = {
    replays: [], t: 0, playing: false, speed: 1800, color: "app", job: null, app: null, group: null, span: "all", phase: 0, plan: "floor",

    hidden: () => $("stage").hidden || !$("stage").offsetParent,

    /* What a page needs whether or not a server is behind it. */
    wire() {
        $("w-speed").innerHTML = SPEEDS.map(([v, l]) => `<option value="${v}">${l}</option>`).join("");
        $("w-speed").onchange = e => { this.speed = Number(e.target.value); };
        $("w-play").onclick = () => this.toggle();
        $("w-color").innerHTML = Object.entries(COLORINGS).map(([k, c]) => `<option value="${k}">${c.label}</option>`).join("");
        $("w-color").onchange = e => { this.color = e.target.value; this.forced = false; this.app = null; this.legend(); this.still(); this.paint(); };
        $("w-plan").onchange = e => { this.plan = e.target.value; this.build(); };
        $("w-span").onchange = e => { this.span = e.target.value; this.still(); this.paint(); };
        $("w-save-jobs").onclick = () => this.saveJobs(); $("w-save-all").onclick = () => this.saveAll();
        $("stage").addEventListener("click", e => {
            const b = e.target.closest("[data-job],[data-go],[data-app],[data-picture]"); if (!b) return;
            if (b.dataset.picture) return savePicture(b.closest("figure"), b.dataset.picture);
            if (b.dataset.app !== undefined) { this.app = this.app === b.dataset.app ? null : b.dataset.app; this.job = null; this.legend(); this.still(); return this.paint(); }
            if (b.dataset.job) this.select(Number(b.dataset.job));
            if (b.dataset.go) { this.seek(Number(b.dataset.go)); if (Tabs.now === "jobs") Tabs.show("watch"); }
        });
        const strip = $("w-strip"); let drag = false;
        const to = e => { const b = strip.getBoundingClientRect(); this.seek(this.begin + (e.clientX - b.left) / b.width * (this.end - this.begin)); };
        strip.onpointerdown = e => { drag = true; strip.setPointerCapture(e.pointerId); to(e); };
        strip.onpointermove = e => { if (drag) to(e); }; strip.onpointerup = strip.onpointercancel = () => { drag = false; };
        addEventListener("keydown", e => {
            if (this.hidden() || Tabs.now === "jobs" || !this.replays.length || /INPUT|SELECT|TEXTAREA/.test(e.target.tagName) || e.metaKey || e.ctrlKey) return;
            if (e.key === " " && e.target.tagName !== "BUTTON") { e.preventDefault(); this.toggle(); }
            if (e.key === "ArrowRight" || e.key === "ArrowLeft") { e.preventDefault(); this.seek(this.t + (e.key === "ArrowRight" ? 1 : -1) * (this.end - this.begin) / (e.shiftKey ? 20 : 200)); }
            if (e.key === "Escape") this.select(null);
        });
        Tabs.wire();
    },

    async load(ids) {
        const recs = await Promise.all(ids.map(id => ask(`/api/recording?id=${id}`)));
        this.take(recs); this.saved(ids);
    },
    /* The server has it whole: it can be saved as a page. */
    saved(ids) { this.ids = ids; $("w-page").href = `/api/page?ids=${ids.join(",")}`; $("w-page").hidden = false; },
    /* Up to four recordings, from wherever. */
    take(recs) {
        if (!recs.length || recs.length > 4 || recs.some(r => !r || !r.machine || !r.runs || !r.conditions || !r.match)) throw new Error("not a recording");
        const made = recs.map(r => new Replay(r));
        if (made.some(r => !r.runs.length)) throw new Error("nothing ran in this match");
        this.pause(); this.replays = made; this.ids = null; if ($("w-page")) $("w-page").hidden = true;
        this.reach(); this.t = this.takeover(); this.untouched = true; this.job = this.app = this.group = null;
        const want = (this.end - this.t) / 75; this.speed = SPEEDS.reduce((a, b) => Math.abs(Math.log(b[0] / want)) < Math.abs(Math.log(a[0] / want)) ? b : a)[0]; $("w-speed").value = this.speed;
        this.build();
    },
    reach() { this.begin = Math.min(...this.replays.map(r => r.begin)); this.end = Math.max(...this.replays.map(r => r.end)); this.seen = Math.min(...this.replays.map(r => r.partial ? r.seen : Infinity)); },
    takeover() { return Math.max(...this.replays.map(r => r.start)); },
    /* More of the same match: one longer recording a lane, or null where there is no news. The clock goes on. */
    extend(recs) {
        recs.forEach((rec, k) => { if (rec) this.replays[k] = new Replay(rec); });
        this.reach(); if (this.untouched && !this.playing) this.t = this.takeover();
        this.build();
    },
    /* From the first job, at a pace that shows the whole match in about a minute. */
    fromStart() {
        this.t = this.begin; const want = (this.end - this.begin) / 60; this.speed = SPEEDS.reduce((a, b) => Math.abs(Math.log(b[0] / want)) < Math.abs(Math.log(a[0] / want)) ? b : a)[0]; $("w-speed").value = this.speed;
        this.play();
    },

    // ── The stage ──────────────────────────────────────────────────────────

    build() {
        const two = this.replays.length > 1, floor = !!this.replays[0].machine.floor && this.plan === "floor", about = this.replays[0].machine.floor, m = this.replays[0].rec.match, save = n => `<button type="button" class="quiet save" data-picture="${esc(n)}">Save picture</button>`;
        $("stage").hidden = false;
        const how = this.replays[0].rec.rules || {};
        $("w-what").textContent = `${placeName(m.scenario)}, ${drawName(m.seed, m.scenario)}${how.react ? `, ${waits(how.react).replace(/^S/, "s")}` : ""}${how.backfill && how.backfill !== "easy" ? `, ${how.backfill === "none" ? "no" : how.backfill} backfilling` : ""}`;
        for (const o of $("w-color").options) { const need = COLORINGS[o.value].needs; o.hidden = o.disabled = !!need && !need(this.replays[0].machine); }
        if (this.color === "heat" && !this.replays[0].machine.thermal) this.color = "app";
        // Without application names one grey would cover everything.
        if (this.color === "app" && this.replays.every(r => r.rec.jobs.every(j => j.app === "other"))) { this.color = "job"; this.forced = true; }
        else if (this.forced && this.color === "job") { this.color = "app"; this.forced = false; }
        $("w-color").value = this.color;
        $("w-plan").parentElement.hidden = !about; const wires = this.replays[0].machine.wires; $("w-plan-say").innerHTML = [floor ? `<b>Room.</b> ${esc(about.say)}` : "", wires ? `<b>Network, as built.</b> ${esc(wires.say)}` : ""].filter(Boolean).join("<br>"); $("w-plan-say").hidden = !floor && !wires;
        $("lanes").className = `lanes n${this.replays.length}`;
        $("lanes").innerHTML = this.replays.map((r, i) => `<section class="lane panel" aria-label="${esc(r.name)}">
            <h2>${two ? `<i class="dot" style="background:var(--run${i + 1})"></i>` : ""}<code>${esc(r.name)}</code> <span class="small" data-over hidden>has ended</span></h2>
            ${r.rec.calls ? `<p class="small asked" data-tile="asked"></p>` : ""}
            <dl class="tiles">${[["waiting", "Waiting"], ["busy", "Nodes busy"], ["wait", "Average wait"], ["lost", "Lost node-hours"], ["power", "Power"], ["mwh", "Energy"]].map(([k, l]) => `<div><dt>${l}</dt><dd data-tile="${k}">–</dd></div>`).join("")}</dl>
            <div class="pictures">
            <figure><figcaption>${floor ? "Machine room" : "Nodes"} ${save(`nodes ${r.name}`)}</figcaption><div><canvas data-what="grid" aria-label="Which job holds each node"></canvas></div></figure>
            <figure><figcaption>${r.machine.grouped ? "Network" : "Racks"} ${save(`network ${r.name}`)}</figcaption><div><canvas data-what="network" aria-label="Traffic between network groups"></canvas></div></figure></div>
            <figure><figcaption>Queue, longest waiting first</figcaption><div><canvas data-what="queue" aria-label="Waiting jobs"></canvas></div></figure></section>`).join("");
        this.lanes = [...$("lanes").children].map((el, i) => {
            const r = this.replays[i], c = k => el.querySelector(`[data-what=${k}]`), tiles = {}; el.querySelectorAll("[data-tile]").forEach(d => tiles[d.dataset.tile] = d); tiles.over = el.querySelector("[data-over]");
            Tip.on(c("grid"), (x, y) => { const n = x < 0 || !c("grid").hit ? -1 : c("grid").hit(x, y); this.near(null); return n < 0 ? "" : this.sayNode(r, n); }, (x, y) => { const n = c("grid").hit(x, y), o = n < 0 ? -1 : this.lanes[i].state.owner[n]; this.select(o < 0 ? null : r.runs[o].job.id); });
            Tip.on(c("network"), (x, y) => { const g = x < 0 || !c("network").hit ? -1 : c("network").hit(x, y); this.near(g < 0 ? null : g); return g < 0 ? "" : this.sayGroup(r, this.lanes[i].state, g); });
            Tip.on(c("queue"), x => { const q = x < 0 || !c("queue").hit ? null : c("queue").hit(x); return q ? `<b>Job ${q.job.id}</b>: ${this.sayJob(q.job)}<br>waiting ${hours(this.t - q.ready)}` : ""; }, x => { const q = c("queue").hit(x); this.select(q ? q.job.id : null); });
            return { r, c, tiles };
        });
        $("w-moments").hidden = this.replays[0].partial;         // there will be others
        $("w-moments").innerHTML = this.replays[0].moments().sort((a, b) => a.t - b.t).map(x => `<button type="button" data-go="${x.t}" ${x.run ? `data-job="${x.run.job.id}"` : ""}>${x.label}</button>`).join("") + (two ? `<span class="small">in <code>${esc(this.replays[0].name)}</code></span>` : "");
        $("w-schedules").innerHTML = this.replays.map((r, i) => `<figure><figcaption>${two ? `<i class="dot" style="background:var(--run${i + 1})"></i>` : ""}Schedule of <code>${esc(r.name)}</code>${!i && r.runs.some(q => !q.counted && q.start >= r.start) ? ` <span class="small">paler: does not count</span>` : ""} ${save(`schedule ${r.name}`)}</figcaption><div class="layered"><canvas></canvas><canvas class="over"></canvas></div></figure>`).join("") + (this.replays[0].machine.grouped ? this.replays.map((r, i) => `<figure data-links="${i}"><figcaption>${two ? `<i class="dot" style="background:var(--run${i + 1})"></i>` : ""}Every network link${two ? ` under <code>${esc(r.name)}</code>` : ""} <span class="key"><i style="background:var(--critical)"></i>over full</span> ${save(`links ${r.name}`)}</figcaption><div class="layered"><canvas></canvas><canvas class="over"></canvas></div></figure>`).join("") : "");
        const first = this.replays[0], caps = this.replays.map(r => r.rec.power.cap.find(x => x > 0)), cap = caps.every(c => c === caps[0]) ? caps[0] : undefined;
        this.graphs = GRAPHS.filter(([k]) => this.replays.some(r => r.lines[k])).map(([key, name, unit, o]) => ({ key, name, unit, o: { ...o, ...(key === "power" && cap ? { limit: cap / 1e6, limitName: "cap" } : {}), ...(key === "heat" && first.machine.thermal ? { limit: first.machine.thermal.throttle_c, limitName: "nodes slow down", least: first.machine.thermal.throttle_c } : {}) } }));
        $("w-graphs").innerHTML = this.graphs.map(g => `<figure><figcaption>${g.name}${g.unit ? `, ${g.unit}` : ""} ${save(g.name)}</figcaption><div class="layered"><canvas></canvas><canvas class="over"></canvas></div></figure>`).join("");
        this.legend(); this.inspect(); this.still(); this.paint(); this.analyse();
    },
    resize() { if (!this.replays.length || this.hidden()) return; this.still(); this.paint(); this.analyse(); },
    analyse() { if (Tabs.now === "jobs" && this.replays.length) Analysis.show(this); },

    legendSafe() { if (this.replays.length) { this.legend(); this.inspect(); } },
    legend() {
        const how = COLORINGS[this.color], box = $("w-legend"), here = new Set(this.replays.flatMap(r => r.rec.jobs.map(j => j.app)));
        if (this.color === "app") box.innerHTML = APPS.concat(["other"]).map((a, i) => here.has(a) ? `<button type="button" data-app="${a}" aria-pressed="${this.app === a}"><i style="background:var(${i < 8 ? `--c${i + 1}` : "--faint"})"></i>${APP_NAMES[a]}</button>` : "").join("");
        else if (how.ramp) box.innerHTML = `<span>${how.ends[0]}</span><i class="ramp" style="background:linear-gradient(90deg,${Paint.theme[how.ramp].join(",")})"></i><span>${how.ends[1]}</span>`;
        else box.innerHTML = `<span>Colours only tell neighbours apart.</span>`;
        box.insertAdjacentHTML("beforeend", `<span><i style="background:var(--idle)"></i>idle</span>`);
        if (this.replays.some(r => r.rec.windows.length)) box.insertAdjacentHTML("beforeend", `<span><b class="cross">✕</b>down</span>`);
    },

    view() {                                                // what the time pictures show
        if (this.span === "all") return [this.begin, this.end];
        const w = Math.min(Number(this.span), this.end - this.begin), a = Math.min(Math.max(this.begin, this.t - w / 2), this.end - w);
        return [a, a + w];
    },
    left() { return this.replays[0].groups.length <= 24 ? 62 : 46; },

    /* The pictures that do not change while time runs. */
    still() {
        if (!this.replays.length) return;
        const [a, b] = this.shown = this.view(), L = this.left(), until = this.replays.map(r => r.partial || r.goesOn ? r.seen : null);
        if (Tabs.now === "jobs" || this.hidden()) return;
        Draw.lines($("w-strip-back"), this.replays.map(r => r.lines.busy), this.begin, this.end, { height: 44, left: 0, colors: Paint.theme.runs, least: 100, start: this.replays[0].start, until });
        Draw.unknown($("w-strip-back"), this.seen, this.begin, this.end);
        if (Tabs.now !== "time") return;
        [...$("w-schedules").children].forEach((f, i) => {
            const [back, over] = f.querySelectorAll("canvas"), r = this.replays[f.dataset.links ?? i];
            if (f.dataset.links) {
                Draw.links(back, r, a, b, { left: L, start: r.start, height: r.groups.length <= 24 ? Math.max(90, r.groups.length * 12) : 130 });
                Tip.on(over, (x, y) => { const q = x < 0 ? null : back.hit(x, y); return !q ? "" : `<b>Group ${q[0]}</b>: ${Math.round(q[1] * 100)}% of its link wanted<br>${this.clock(a + (x - L) / (over.clientWidth - L) * (b - a))}`; }, x => { if (x >= L) this.seek(a + (x - L) / (over.clientWidth - L) * (b - a)); });
                return;
            }
            Draw.schedule(back, r, a, b, { left: L, color: this.color, job: this.job, app: this.app, height: this.replays.length > 1 ? 170 : 230 });
            const run = (x, y) => back.hit(x, y), time = x => a + (x - L) / (over.clientWidth - L) * (b - a);
            Tip.on(over, (x, y) => { const q = x < 0 ? null : run(x, y); return q ? `<b>Job ${q.job.id}</b>: ${this.sayJob(q.job)}<br>${this.sayRun(r, q)}` : ""; }, (x, y) => { const q = run(x, y); if (q) this.select(q.job.id); if (x >= L) this.seek(time(x)); });
        });
        [...$("w-graphs").children].forEach((f, i) => {
            const [back, over] = f.querySelectorAll("canvas"), g = this.graphs[i], sets = this.replays.map(r => r.lines[g.key]);
            Draw.lines(back, sets, a, b, { ...g.o, left: L, height: 116, colors: Paint.theme.runs, start: this.replays[0].start, until });
            const time = x => a + (x - L) / (over.clientWidth - L) * (b - a);
            Tip.on(over, x => {
                if (x < L) return "";
                const t = time(x); return `${this.clock(t)}<br>` + sets.map(([at, v], k) => { const j = Replay.index(at, t); return `${sets.length > 1 ? `<code>${esc(this.replays[k].name)}</code>: ` : ""}<b>${j < 0 || v[j] == null || until[k] != null && t > until[k] ? "–" : num(v[j], Math.abs(v[j]) < 10 ? 2 : 0)}</b> ${g.unit}`; }).join("<br>");
            }, x => { if (x >= L) this.seek(time(x)); });
        });
    },

    /* Everything that moves. */
    paint() {
        if (!this.replays.length || this.hidden() || Tabs.now === "jobs") return;
        const two = this.replays.length > 1, calm = matchMedia("(prefers-reduced-motion: reduce)").matches, scores = this.replays.map(r => r.score(this.t));
        const o = { color: this.color, job: this.job, app: this.app, group: this.group, phase: this.playing && !calm ? this.phase : null };
        if (Tabs.now === "watch") this.lanes.forEach((lane, i) => {
            lane.tiles.over.hidden = lane.r.partial || !two || this.t <= lane.r.seen;
            const s = lane.state = lane.r.at(this.t), k = scores[i], put = (n, v, best) => { lane.tiles[n].textContent = v; lane.tiles[n].classList.toggle("ahead", !!best); }, ahead = f => two && scores.every((x, j) => j === i || f(k) < f(x));
            const wide = lane.c("grid").parentElement.clientWidth, height = two ? Math.min(330, wide * 0.8) : Math.min(470, Math.max(300, wide * 0.82));
            if (this.plan === "floor" && lane.r.machine.floor) Draw.floor(lane.c("grid"), lane.r, s, { ...o, height: wide > 900 ? 520 : 400 }); else Draw.grid(lane.c("grid"), lane.r, s, { ...o, height }); Draw.network(lane.c("network"), lane.r, s, { ...o, height });
            put("waiting", Draw.queue(lane.c("queue"), lane.r, s, o).toLocaleString()); put("busy", `${Math.round(100 * s.busy / lane.r.size)}%`);
            put("wait", k.started ? hours(k.wait) : "–", k.started > 9 && ahead(x => x.wait)); put("lost", num(k.lost, 0), k.finished > 9 && ahead(x => x.lost));
            if (lane.tiles.asked) { const q = Asked.at(lane.r, this.t); lane.tiles.asked.innerHTML = q ? `Asked ${esc(String(q.clock))} because ${Asked.why(q)}: ${Asked.answer(q)}` : "Its first question comes when the machine is full."; }
            put("power", `${num(s.watts / 1e6, 2)} MW`); put("mwh", `${num(s.mwh, 1)} MWh`, s.mwh > 0.1 && two && this.lanes.every((q, j) => j === i || s.mwh < q.r.spent(this.t)));
        });
        $("w-clock").textContent = this.clock(this.t); $("w-strip").classList.toggle("holding", this.playing && this.t >= this.seen);
        const strip = $("w-strip"); strip.setAttribute("aria-valuenow", Math.round(100 * (this.t - this.begin) / (this.end - this.begin))); strip.setAttribute("aria-valuetext", this.clock(this.t));
        Draw.playhead(strip.querySelector(".over"), this.t, this.begin, this.end, 0, 44);
        if (Tabs.now !== "time") return;
        const [a, b] = this.view(); if (Math.abs(a - this.shown[0]) > (b - a) / 3 || (this.span !== "all" && !this.playing && a !== this.shown[0])) this.still();
        const [c, d] = this.shown, L = this.left();
        document.querySelectorAll("#w-schedules .over, #w-graphs .over").forEach(x => Draw.playhead(x, this.t, c, d, L, x.previousElementSibling.clientHeight));
    },

    /* By the machine's clock: a match may begin on a Tuesday afternoon, and that is still its day 1. */
    clock(t, rec = (this.replays[0] || {}).rec || {}) { const began = rec.clock || 0, week = Math.floor((t + began) / 86400) % 7; t += began % 86400; const day = Math.floor(t / 86400), h = Math.floor(t % 86400 / 3600), m = Math.floor(t % 3600 / 60); return `Day ${day + 1}${rec.clock != null ? ` ${["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"][week]}` : ""}, ${String(h).padStart(2, "0")}:${String(m).padStart(2, "0")}`; },
    seek(t) { this.untouched = false; this.t = Math.min(this.end, this.seen, Math.max(this.begin, t)); this.paint(); },
    toggle() { this.playing ? this.pause() : this.play(); },
    play() {
        if (!this.lanes) return;
        if (this.t >= this.end) this.t = this.replays[0].start;
        this.untouched = false; this.playing = true; $("w-play").textContent = "Pause"; let before = performance.now();
        const step = now => {
            if (!this.playing) return;
            const dt = Math.min(0.2, Math.max(0, now - before) / 1000); before = now; this.phase = (this.phase + dt * 0.45) % 1;
            this.t = Math.min(this.end, this.seen, this.t + dt * this.speed); this.paint();
            if (this.t >= this.end) { this.pause(); if (this.onend) this.onend(); return; }
            requestAnimationFrame(step);
        };
        requestAnimationFrame(step);
    },
    pause() { this.playing = false; $("w-play").textContent = "Play"; if (this.lanes) this.paint(); },
    near(g) { if (this.group !== g) { this.group = g; if (!this.playing) this.paint(); } },
    select(id) { this.job = this.job === id ? null : id; this.app = null; this.legend(); this.inspect(); this.still(); this.paint(); },

    // ── In words ───────────────────────────────────────────────────────────

    sayJob(j) { return `${j.procs} node${j.procs > 1 ? "s" : ""}${j.app !== "other" ? `, ${APP_NAMES[j.app]}` : ""}, asked for ${hours(j.walltime)}`; },
    sayRun(r, q) { return `waited ${hours(q.start - q.ready)}, ran ${hours(Math.min(q.stop, r.end) - q.start)}${q.perf && q.perf.stretch > 1.005 ? `, ${Math.round((q.perf.stretch - 1) * 100)}% longer than it should` : ""}`; },
    sayNode(r, n, state) {
        const s = state || this.lanes.find(l => l.r === r).state, N = r.machine.nodes, o = s.owner[n], run = o < 0 ? null : r.runs[o];
        return `<b>Node ${n}</b>, ${r.machine.floor ? `cabinet ${N.rack[n]}, ` : ""}group ${N.group[n]}<br>${s.down[n] ? "down" : run ? `Job ${run.job.id}: ${this.sayJob(run.job)}` : "idle"}<br>` +
            [s.temps ? `${num(s.temps[n], 0)} °C` : "", `${num(s.nodeWatts[n] / 1000, 2)} kW`, N.speed[n] !== 1 ? `speed ${num(N.speed[n] * 100, 0)}%` : "", N.memory_mb[n] ? `${Math.round(N.memory_mb[n] / 1024)} GB` : ""].filter(Boolean).join(", ");
    },
    sayGroup(r, s, g) {
        const nodes = r.groups[g], busy = nodes.filter(n => s.owner[n] >= 0).length, cap = (r.machine.uplink_gbs || [])[g], u = s.links[g];
        if (r.machine.grid) {
            const W = r.wires, own = s.wires.slice(g * W.ways, (g + 1) * W.ways), l = own.reduce((b, x, i) => x > own[b] ? i : b, 0), d = l >> 1, to = W.next(g, d, l & 1), most = s.running.map(q => [q, q.uplinks.filter(([k]) => Math.floor(k / W.ways) === g).reduce((a, [, x]) => Math.max(a, x), 0)]).filter(x => x[1] > 0).sort((a, b) => b[1] - a[1]).slice(0, 3);
            return `<b>Group ${g}</b>, at ${W.at(g).join(", ")} in the ${r.machine.topology === "hypercube" ? "cube" : "grid"}: ${busy} of ${nodes.length} nodes busy<br>fullest link, to group ${to}: ${Math.round(own[l] * 100)}% wanted of ${num(W.gbs(l), 0)} GB/s` + most.map(([q, x]) => `<br>job ${q.job.id} puts up to ${num(x, 0)} GB/s on one`).join("");
        }
        const top = s.running.map(q => [q, (q.uplinks.find(([k]) => k === g) || [0, 0])[1]]).filter(x => x[1] > 0).sort((a, b) => b[1] - a[1]).slice(0, 3);
        return `<b>Group ${g}</b>: ${busy} of ${nodes.length} nodes busy` + (cap ? `<br>its jobs want ${Math.round(u * 100)}% of its link, ${num(u * cap, 0)} of ${num(cap, 0)} GB/s${s.passing && s.passing[g] > 0.5 ? `, ${num(s.passing[g], 0)} of it passing through` : ""}` : "") + top.map(([q, x]) => `<br>job ${q.job.id} sends ${num(x, 0)} GB/s`).join("");
    },

    inspect() {
        const box = $("inspect"), id = this.job;
        box.classList.toggle("idle", id == null);
        if (id == null) { box.innerHTML = `<p class="small">Click a job anywhere to follow it: on the nodes, in the queue, or in the schedule.</p>`; return; }
        const j = this.replays.map(r => r.jobs.get(id)).find(Boolean); if (!j) return;
        const fact = (a, b) => `<dt>${a}</dt><dd>${b}</dd>`, two = this.replays.length > 1;
        box.innerHTML = `<h2>Job ${j.id}</h2><div class="about"><dl class="facts">${fact("Size", `${j.procs} node${j.procs > 1 ? "s" : ""}`)}${fact("Application", j.app !== "other" ? APP_NAMES[j.app] : esc(j.program && j.program !== "other" ? j.program : "unknown"))}${fact("User", j.user)}${fact("Asked for", hours(j.walltime))}</dl>
            <dl class="facts">${fact("Power", j.power_w > 0 ? `${num(j.power_w / 1000, 1)} kW` : "–")}${fact("Memory per node", `${Math.round(j.mem_per_node_mb / 1024)} GB`)}${fact("Network per node", `${num(j.net_gbs, 1)} GB/s${j.procs > 1 ? (j.neighbor ? ", to neighbours" : ", to all its nodes") : ""}`)}${fact("Files per node", `${num(j.io_gbs, 2)} GB/s`)}</dl></div>
            <div class="lanes n${this.replays.length}">` + this.replays.map((r, i) => {
            const runs = r.byJob.get(id) || [];
            const me = r.jobs.get(id), p = me && me.after >= 0 ? (r.byJob.get(me.after) || [])[0] : null;      // whose end its user waited for
            const sent = p ? `<p class="small">${(r.rec.rules || {}).react ? "Its user sent it" : "In the trace, its user sent it"} ${hours(me.think)} after <button type="button" class="link" data-job="${p.job.id}" data-go="${p.start}">job ${p.job.id}</button> had ended.</p>` : "";
            return `<section>${two ? `<h3><i class="dot" style="background:var(--run${i + 1})"></i><code>${esc(r.name)}</code></h3>` : ""}` + (runs.length ? runs.map(q => {
                const why = r.causes(q), w = r.waitedFor(q), extra = why ? CAUSES.map(([k, l, c]) => [why[k], l, c]).filter(x => x[0] > 0.004) : [], groups = new Set(Array.from(q.list, n => r.machine.nodes.group[n])).size;
                return `<p>It ${this.sayRun(r, q)}, on ${groups} network group${groups > 1 ? "s" : ""}.${q.perf && q.perf.timed_out ? " <b>It ran out of time only because it was slowed.</b>" : q.cut === "time limit" ? " <b>It ran out of time only because it was slowed, and was sent again with twice the time.</b>" : q.cut ? " <b>A node failed, and it had to start over.</b>" : ""}</p>` +
                    (extra.length ? `<div class="cause">${extra.map(([x, l, c]) => `<span><i style="background:var(${c})"></i>${l}: +${num(x * 100, x < 0.1 ? 1 : 0)}%</span>`).join("")}</div>` : "") +
                    (w ? `<p class="small">It could start when <button type="button" class="link" data-job="${w.job.id}" data-go="${q.start}">job ${w.job.id}</button> left its nodes.</p>` : "") +
                    `<div class="tools"><button type="button" data-go="${q.ready}">Submitted</button><button type="button" data-go="${q.start}">Starts</button>${Number.isFinite(q.stop) ? `<button type="button" data-go="${q.stop - 1}">Ends</button>` : ""}</div>`;
            }).join("") : `<p>It never ran.</p>`) + sent + `</section>`;
        }).join("") + `</div>`;
    },

    // ── Taking it away ─────────────────────────────────────────────────────

    saveJobs() {
        const cols = ["scheduler", "job", "app", "nodes", "groups", "user", "submit_s", "start_s", "end_s", "wait_s", "run_s", "nominal_s", "longer_share", "from_network", "from_nodes", "from_files", "counted"];
        const rows = this.replays.flatMap(r => r.runs.map(q => { const w = r.causes(q) || {}, p = q.perf || {}; return [r.name, q.job.id, q.job.app || "", q.count, p.groups ?? "", q.job.user, q.job.submit, q.start, Number.isFinite(q.stop) ? q.stop : "", q.start - q.ready, p.run ?? "", p.nominal ?? "", p.stretch ? p.stretch - 1 : "", w.network ?? "", w.nodes ?? "", w.files ?? "", q.counted ? 1 : 0]; }));
        download("cqlab_jobs.csv", "text/csv", [cols].concat(rows).map(csvRow).join("\n"));
    },
    saveAll() { download("cqlab_recording.json", "application/json", JSON.stringify(this.replays.map(r => r.rec))); },
};

/* In a page saved by CQLab (page.py): no server, the recordings are inside. */
async function embed() {
    const theme = t => { document.documentElement.dataset.theme = t; Paint.refresh(); };
    theme(matchMedia("(prefers-color-scheme: dark)").matches ? "dark" : "light"); Watch.wire(); $("w-page").remove();
    $("theme").onclick = () => { theme(document.documentElement.dataset.theme === "dark" ? "light" : "dark"); Watch.legendSafe(); Watch.resize(); };
    let wait; addEventListener("resize", () => { clearTimeout(wait); wait = setTimeout(() => Watch.resize(), 150); });
    try {
        const bytes = Uint8Array.from(atob($("recordings").textContent), c => c.charCodeAt(0));
        Watch.take(parseRecording(await new Response(new Blob([bytes]).stream().pipeThrough(new DecompressionStream("gzip"))).text()));
    } catch (e) { complain($("w-error"), `This page could not be opened: ${e.message}. It needs a browser from 2023 or later.`); }
}
