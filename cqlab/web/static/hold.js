/* CQLab: would a result stand if our numbers were wrong? The experiment again, with one assumption at a time half and
   twice as large. Colours as everywhere: blue is clearly lower, orange clearly higher, gray cannot be told. */
"use strict";

const Hold = {
    name: "", reference: "", about: null, said: null, open: null, all: true, live: false, error: "",
    SIDES: { half: "½", twice: "×2", "15% less": "−15%", "15% more": "+15%", "all kinds alike": "alike", "±30% more": "+30%", "35% of submissions": "35%", "half to twice": "all", "around busy links": "seek" },

    /* Asked once the tab is looked at. */
    async show() {
        const b = Outcome.board, name = Outcome.name; if (!b || !name) return;
        if (this.name === name && this.reference === b.reference && (this.said || this.about)) return this.draw();
        this.name = name; this.reference = b.reference; this.said = this.about = this.open = null; this.error = ""; $("p-hold").innerHTML = `<h2>Does it hold?</h2><p class="small">Looking…</p>`;
        try { const d = await ask(`/api/doubts?${new URLSearchParams({ name, reference: b.reference })}`); if (this.name !== name) return; this.said = d.said || null; this.about = d; } catch (e) { this.error = e.message; }
        this.draw();
    },
    running() { const w = Lab.work; return w && w.kind === "doubts" && w.status === "running" && w.name === this.name ? w : null; },
    async start() {
        this.error = "";
        try { Lab.work = await ask("/api/doubts", { name: this.name, ...(this.all ? {} : { schedulers: [this.reference, this.who()].filter(w => w) }) }); Lab.follow(); } catch (e) { this.error = e.message; }
        this.draw();
    },
    /* What the server says while it runs, and at the end. */
    async news(w, was) {
        if (w.name !== this.name) return;
        if (w.status === "running") { if (w.said) { if (!this.said) this.open = null; this.said = w.said; } this.live = true; return this.draw(); }
        if (was !== "running") return; this.live = false; const error = w.status === "failed" ? w.error : "";
        this.name = ""; await this.show(); if (error) { this.error = error; this.draw(); }
        if (Outcome.board && !error) Outcome.board.doubted = true;
    },

    places(b) { return Change.places(b); },
    who() { const b = Outcome.board, others = (this.said ? this.said.schedulers : Outcome.contestants(b)).filter(w => w !== this.reference); return others.includes(Change.focus) ? Change.focus : others[0]; },
    metric() { const m = this.said.measures; return m[Outcome.metric] ? Outcome.metric : Object.keys(m)[0]; },
    list: x => x.length > 1 ? `${x.slice(0, -1).join(", ")} and ${x[x.length - 1]}` : x[0] || "",
    /* "If ..." */
    ENDS: { load: ["15% less work is offered", "15% more work is offered"], campaign: ["jobs come half as bunched", "jobs come twice as bunched"], size_scale: ["jobs are half as large", "jobs are twice as large"], estimate: ["users overestimate half as much", "users overestimate twice as much"],
        mix: ["", "all kinds of application are equally common"], vary_run: ["", "runs of one program differ by 30% more"], react: ["", "35% of submissions wait for a result"], network: ["the network is half as fast", "the network is twice as fast"], files: ["the file system is half as fast", "the file system is twice as fast"],
        bursts: ["traffic is half as bursty", "traffic is twice as bursty"], nodes: ["nodes differ half as much", "nodes differ twice as much"], power_scale: ["jobs draw half the power", "jobs draw twice the power"], mtbf_hours: ["nodes fail twice as often", "nodes fail half as often"], adaptive: ["", "detours always find the least busy links"], everything: ["", "all of it is changed at random"] },
    end(r) { return (this.ENDS[r.key] || [r.name, r.name])[r.up ? 1 : 0]; },

    draw() {
        const box = $("p-hold"); if (!box || !this.name || Tabs.now !== "hold") return; const run = this.running(), said = this.said, b = Outcome.board;
        const intro = `<p class="small">Much of a simulated machine and its jobs is assumed, and no public trace lets anybody check it. So the experiment is played again with one assumption at a time half and twice as large, and once with all of them at random. If the result stays, it does not hang on our numbers.</p>`;
        const progress = !run ? "" : `<div class="running"><b>${run.total ? `${run.done.toLocaleString()} of ${run.total.toLocaleString()} matches` : "Getting ready"}${run.done > 20 && run.elapsed > 8 ? `, ${hours(run.elapsed / run.done * (run.total - run.done))} to go` : ""}</b><div class="bar"><div style="width:${run.total ? 100 * run.done / run.total : 0}%"></div></div><button type="button" class="link small" id="h-stop">Stop, and keep what is complete</button></div>${!run.done && run.made ? `<p class="small">Making the jobs: ${run.made[0]} of ${run.made[1]}.</p>` : ""}`;
        const wrong = this.error ? `<p class="notice bad">${esc(this.error)}</p>` : "", was = Tabs.now === "hold" && $("h-chart") ? Glide.from($("h-chart")) : null, at = box.contains(document.activeElement) ? document.activeElement.id : "";
        if (!said) {
            const d = this.about || {}, others = Outcome.contestants(b).filter(w => w !== this.reference), time = n => d.pace ? `, about ${hours(Math.max(5, n * d.pace))}` : "", n = k => (d.matches + (d.again ? b.scenarios.length : 0)) * d.trials * k;
            box.innerHTML = `<h2>Does it hold?</h2>${intro}${wrong}${progress}${run ? "" : d.cannot ? `<p class="notice old">${esc(d.cannot.charAt(0).toUpperCase() + d.cannot.slice(1))}.</p>` : d.changes ? `${others.length > 1 ? `<div class="picks2"><label><input type="radio" name="h-all" value="all" ${this.all ? "checked" : ""}> Everybody, to see whether the best stays the best${time(n(others.length + 1))}</label><label><input type="radio" name="h-all" value="one" ${this.all ? "" : "checked"}> Only <code>${esc(this.who())}</code> against <code>${esc(this.reference)}</code>${time(n(2))}</label></div>` : ""}
                <p><button type="button" class="main" id="h-go" ${Lab.work && Lab.work.status === "running" ? "disabled" : ""}>Check it</button> <span class="small">${Lab.work && Lab.work.status === "running" ? "Something else is running: this has to wait. " : ""}${d.changes} changes, ${d.trials} trials each${others.length > 1 ? "" : time(n(2))}. It is kept with the result.</span>${d.said ? ` <button type="button" class="link small" id="h-back">Back to what came out</button>` : ""}</p>${d.trials < 10 ? `<p class="small">With ${d.trials} trials intervals are wide, and little can be told. An experiment with 12 or more is worth checking.</p>` : ""}` : ""}`;
            if ($("h-go")) $("h-go").onclick = () => this.start(); if ($("h-back")) $("h-back").onclick = () => { this.said = d.said; this.draw(); }; box.querySelectorAll("[name=h-all]").forEach(r => r.onchange = () => { this.all = r.value === "all"; });
        } else {
            const metrics = Lab.about.metrics, k = this.metric(), m = said.measures[k], places = this.places(b).filter(p => m.places[p]), where = places.includes(Change.where) ? Change.where : places[0], others = said.schedulers.filter(w => w !== said.reference && m.places[where][w]), who = others.includes(this.who()) ? this.who() : others[0], it = m.places[where][who];
            this.now = { k, where, who, it, said, kind: metrics[k].kind, best: m.best[where] };
            box.innerHTML = `<h2>Does it hold?</h2>${progress}${wrong}<p class="verdict">${this.verdict()}</p><p class="small">${this.more()}</p>
                <div class="tools">${others.length > 1 ? `<label for="h-who">Scheduler</label><select id="h-who">${others.map(w => `<option ${w === who ? "selected" : ""}>${esc(w)}</option>`).join("")}</select>` : ""}<label for="h-metric">Measure</label><select id="h-metric">${Object.keys(said.measures).map(x => `<option value="${x}" ${x === k ? "selected" : ""}>${esc(Change.NAMES[x] || metrics[x].label)}</option>`).join("")}</select>
                ${places.length > 1 ? `<label for="h-where">Scenario</label><select id="h-where">${places.map(p => `<option value="${esc(p)}" ${p === where ? "selected" : ""}>${esc(Change.place(b, p))}</option>`).join("")}</select>` : ""}</div>
                <figure><figcaption><span>${esc((Change.NAMES[k] || metrics[k].label).split(":")[0])}: change from <code>${esc(said.reference)}</code> with <code>${esc(who)}</code></span><button type="button" class="quiet save" data-picture="does it hold">Save picture</button></figcaption><div id="h-chart"></div></figure>
                <div class="legend"><span><i style="background:var(--c1)"></i>lower</span><span><i style="background:var(--c2)"></i>higher</span><span><i style="border:2px solid var(--faint)"></i>the interval includes zero</span><span>Bar: 95% interval. Shaded: the result as it is. On top: where a difference from it is most likely. Click one to look closer.</span></div><div id="h-closer">${this.closer()}</div>
                ${run ? "" : `<p class="small">${said.trials} trials each${said.rows.length < said.planned ? `, stopped after ${said.rows.length} of ${said.planned} changes` : ""}. ${this.about && this.about.changes ? `<button type="button" class="link" id="h-go">Check it again</button> ` : ""}It says that a result does not hang on one number, not that the model has the right parts.</p>`}`;
            if ($("h-who")) $("h-who").onchange = e => { Change.focus = e.target.value; Change.picked = true; this.draw(); }; $("h-metric").onchange = e => { Outcome.metric = e.target.value; this.draw(); }; if ($("h-where")) $("h-where").onchange = e => { Change.where = e.target.value; this.draw(); };
            if ($("h-go")) $("h-go").onclick = () => { this.said = null; this.draw(); }; box.querySelector("[data-picture]").onclick = e => savePicture(e.target.closest("figure"), "does it hold");
            if ($("h-set")) $("h-set").onclick = () => this.setup(); this.chart($("h-chart")); if (was) Glide.to($("h-chart"), was);
        }
        if ($("h-stop")) $("h-stop").onclick = () => ask("/api/stop", {}); if (at && $(at)) $(at).focus({ preventScroll: true });
    },

    // ── In words ───────────────────────────────────────────────────────────

    f(x) { return Outcome.change({ change: x }, this.now.kind, true); },
    verdict() {
        const { it, said, who } = this.now, rows = it.rows.map((r, k) => ({ ...r, k, ok: !!r })).filter(r => r.ok), name = `<code>${esc(who)}</code>`, than = `<code>${esc(said.reference)}</code>`, n = rows.length, ahead = it.was.change < 0, side = ahead ? "ahead of" : "behind", turned = rows.filter(r => r.holds < 0), held = rows.filter(r => r.holds > 0), every = n === 1 ? "the one change played so far" : `all ${n} changes`;
        if (turned.length) return `${it.was.clear ? "It depends" : "The result itself is not clear yet"}: ${name} stays ${side} ${than} under ${n - turned.length} of ${n} changes, and falls ${ahead ? "behind" : "ahead"} if ${this.list(turned.slice(0, 2).map(r => esc(this.end(said.rows[r.k]))))}${turned.length > 2 ? `, and ${turned.length - 2} more` : ""}.`;
        return it.was.clear ? `${held.length >= 0.8 * n ? "It holds" : "It mostly holds"}: ${name} stays ${side} ${than} under ${every}.` : `The result itself is not clear yet, but ${name} stays ${side} ${than} under ${every}.`;
    },
    more() {
        const { it, said, who, best } = this.now, rows = it.rows.map((r, k) => r && { ...r, k }).filter(Boolean), by = [...rows].sort((x, y) => x.change - y.change), moved = rows.filter(r => r.moved).sort((x, y) => Math.abs(y.change - it.was.change) - Math.abs(x.change - it.was.change)), names = k => esc(this.end(said.rows[k])), out = []; if (!by.length) return "";
        out.push(`As it is: ${this.f(it.was.change)}. With the changes, between ${this.f(by[0].change)} and ${this.f(by[by.length - 1].change)}${(h => h === rows.length ? ", and zero is always outside the interval" : `; zero is outside the interval under ${h} of ${rows.length}`)(rows.filter(r => r.holds > 0).length)}.`);
        const say = list => this.list(list.slice(0, 3).map(r => `${names(r.k)} (${this.f(r.change)})`)) + (list.length > 3 ? `, and ${list.length - 3} more` : ""), maybe = moved.filter(r => r.moved === 1), sure = moved.filter(r => r.moved === 2);
        if (sure.length) out.push(`It clearly differs if ${say(sure)}.`); if (maybe.length) out.push(`It seems to differ if ${say(maybe)}; one in twenty does so by chance.`);
        if (it.shows && rows.length > 1) out.push(`With ${said.trials} trials a shift shows from about ${this.f(it.shows[0])} or ${this.f(it.shows[1])} on: smaller ones may be there unseen.`);
        if (said.schedulers.length > 2 && best[0] !== said.reference) { const rest = best.slice(1), other = rest.filter(w => w !== best[0]), who2 = [...new Set(other)]; out.push(other.length ? `<code>${esc(best[0])}</code> does best as it is, and under ${rest.length - other.length} of ${rest.length} changes; else ${this.list(who2.map(w => `<code>${esc(w)}</code>`))}.` : `<code>${esc(best[0])}</code> does best every time.`); }
        return out.join(" ");
    },
    /* The change that was clicked: everybody's result under it, and the way there. */
    closer() {
        const { said, k, where, kind } = this.now, i = this.open; if (i == null || !said.rows[i]) return ""; const r = said.rows[i], m = said.measures[k].places[where], others = said.schedulers.filter(w => w !== said.reference && m[w] && m[w].rows[i]), can = r.key !== "everything" && Outcome.board.scenarios.every(s => !r.where[s] || r.where[s].length === 1);
        return `<div class="closer"><div><p><b>If ${esc(this.end(r))}</b></p><table class="tiny wide"><tr><td></td><td>as it is</td><td>then</td><td></td></tr>${others.map(w => { const x = m[w].rows[i]; return `<tr ${w === this.now.who ? 'class="on"' : ""}><td>${esc(w)}</td><td>${this.f(m[w].was.change)}</td><td>${this.f(x.change)}${x.low == null ? "" : ` <span class="small">(${this.f(x.low)} to ${this.f(x.high)})</span>`}</td><td class="small">${["", "seems to differ", "differs clearly"][x.moved]}</td></tr>`; }).join("")}</table><p class="small">${esc(r.rests_on)}.${Object.keys(r.where).length < Outcome.board.scenarios.length ? ` It changes nothing in ${esc(this.list(Outcome.board.scenarios.filter(s => !r.where[s]).map(s => Change.placed(Outcome.board, s))))}.` : ""}</p></div>
            ${can ? `<div class="acts"><button type="button" id="h-set">Set up this experiment</button></div>` : ""}</div>`;
    },
    setup() {
        const b = Outcome.board, r = this.said.rows[this.open]; Setup.from({ ...b, scenarios: b.scenarios.map(s => r.where[s] ? r.where[s][0] : s), rules: r.key === "react" ? { ...b.rules, react: "35%" } : b.rules });
        Setup.fold(false); $("setup").scrollIntoView({ behavior: Change.calm() ? "auto" : "smooth", block: "start" });
    },

    // ── The picture ────────────────────────────────────────────────────────

    /* One row an assumption, a line for each way it was changed. Sorted by evidence, not by how far they lie apart: that is mostly luck. */
    chart(box) {
        const { it, said, kind, best } = this.now, W = Math.max(320, box.clientWidth), narrow = W < 640, ratio = kind === "ratio", L = 21, groups = [];
        said.rows.forEach((r, k) => { const x = it.rows[k]; if (!x) return; let g = groups.find(g => g.key === r.key); if (!g) groups.push(g = { key: r.key, name: r.name, ends: [] }); g.ends.push({ k, r, x }); });
        const s = Change.scale([{ ...it.was, change_low: it.was.low, change_high: it.was.high }, ...groups.flatMap(g => g.ends.map(e => ({ change: e.x.change, change_low: e.x.low, change_high: e.x.high })))], kind), doubt = g => g.key === "everything" ? -1 : Math.min(...g.ends.map(e => e.x.p ?? 1));
        groups.sort((a, b) => doubt(a) - doubt(b));
        const name = narrow ? 0 : Math.min(W * 0.3, 228), side = 50, value = narrow ? 52 : 168, left = name + side + 6, right = W - value - 14, x = v => left + s.at(v) * (right - left), x0 = x(0), xw = x(it.was.change), head = 34, top = narrow ? 18 : 0, tall = g => top + g.ends.length * L + 13; let y = head; groups.forEach(g => { g.y = y; y += tall(g); }); const base = y;
        const marks = [], label = t => ratio ? `${t > 0 ? "+" : t < 0 ? "−" : ""}${Math.round(Math.abs(t * 100))}%` : num(t, Math.abs(t) % 1 > 0.001 ? 1 : 0).replace("-", "−"); let last = -1e9;
        (ratio ? [-0.95, -0.9, -0.75, -0.5, -0.25, 0, 0.5, 1, 3, 7] : ticks(s.lo, s.hi)).filter(s.holds).forEach(t => { if (x(t) - last > 46 || t === 0) { if (t === 0 && x0 - last <= 46) marks.pop(); marks.push(t); last = x(t); } });
        const tone = e => !e.x.sure ? "var(--faint)" : e.x.change < 0 ? "var(--c1)" : "var(--c2)";
        const line = (g, e, i) => {
            const c = tone(e), at = top + 6 + i * L + L / 2, other = said.schedulers.length > 2 && best[e.k + 1] !== best[0] ? best[e.k + 1] : "";
            return `<g class="end" data-end="${e.k}"><rect x="${name}" y="${at - L / 2}" width="${W - name}" height="${L}" rx="5" fill="${this.open === e.k ? "var(--accent-soft)" : "transparent"}"/><text class="soft" x="${name + side - 6}" y="${at + 4}" text-anchor="end" style="font-size:12px">${this.SIDES[e.r.to] || esc(e.r.to)}</text>
                ${e.x.low == null ? "" : `<rect data-k="span ${e.k}" style="transform:translate(${x(e.x.low).toFixed(1)}px,${at - 3}px);width:${Math.max(2, x(e.x.high) - x(e.x.low)).toFixed(1)}px" width="${Math.max(2, x(e.x.high) - x(e.x.low)).toFixed(1)}" height="6" rx="3" fill="${c}" fill-opacity=".3"/>`}
                <circle data-k="dot ${e.k}" r="5.5" style="transform:translate(${x(e.x.change).toFixed(1)}px,${at}px)" fill="${e.x.sure ? c : "var(--surface)"}" stroke="${e.x.sure ? "var(--surface)" : c}" stroke-width="2"/>
                <text x="${right + 60}" y="${at + 4}" text-anchor="end" style="font-size:13px;font-weight:${e.x.sure ? 700 : 500}" ${e.x.sure ? "" : 'class="soft"'}>${this.f(e.x.change)}</text>${narrow ? "" : `<text class="soft" x="${right + 70}" y="${at + 4}" style="font-size:11.5px">${e.x.holds < 0 ? "turns round" : other ? `best: ${esc(other.length > 13 ? other.slice(0, 12) + "…" : other)}` : ["", "seems to differ", "differs clearly"][e.x.moved]}</text>`}</g>`;
        };
        box.innerHTML = `<svg width="${W}" height="${base + 24}" role="img" aria-label="${esc(`${this.now.who}: as it is ${this.f(it.was.change)}. ${groups.map(g => `${g.name}: ${g.ends.map(e => `${e.r.to} ${this.f(e.x.change)}`).join(", ")}`).join("; ")}`)}">
            ${it.was.low == null ? "" : `<rect data-k="was" style="transform:translate(${x(it.was.low).toFixed(1)}px,${head - 4}px);width:${(x(it.was.high) - x(it.was.low)).toFixed(1)}px" width="${(x(it.was.high) - x(it.was.low)).toFixed(1)}" height="${base - head + 4}" fill="var(--accent)" fill-opacity=".07"/>`}
            ${marks.map(t => `<line x1="${x(t)}" x2="${x(t)}" y1="${head - 4}" y2="${base}" stroke="${t === 0 ? "var(--soft)" : "var(--line)"}" ${t === 0 ? 'stroke-width="1.5"' : ""}/><text class="soft" x="${x(t)}" y="${base + 17}" text-anchor="middle">${t === 0 ? "0" : label(t)}</text>`).join("")}
            <line data-k="now" style="transform:translate(${xw.toFixed(1)}px,0px)" x1="0" x2="0" y1="${head - 4}" y2="${base}" stroke="var(--accent)" stroke-width="1.5" stroke-dasharray="4 3"/><text data-k="now text" style="transform:translate(${Math.min(Math.max(xw, 40), W - 60).toFixed(1)}px,${head - 11}px);font-weight:600;fill:var(--accent)" text-anchor="middle">as it is ${this.f(it.was.change)}</text>
            ${groups.map(g => `<g data-k="row ${g.key}" style="transform:translate(0px,${g.y}px)"><line x1="0" x2="${W}" y1="0" y2="0" stroke="var(--line)"/><text x="2" y="${narrow ? 15 : 6 + g.ends.length * L / 2 + 4}" style="font-size:13px;font-weight:600">${esc(g.name)}</text>
                ${g.ends.length > 1 ? `<line x1="${x(g.ends[0].x.change)}" y1="${top + 6 + L / 2}" x2="${x(g.ends[1].x.change)}" y2="${top + 6 + 1.5 * L}" stroke="var(--faint)" stroke-width="1.2"/>` : ""}${g.ends.map((e, i) => line(g, e, i)).join("")}</g>`).join("")}</svg>`;
        const svg = box.firstElementChild, spot = e => { const t = e.target.closest("[data-end]"); return t ? Number(t.dataset.end) : null; };
        svg.onpointermove = e => { const k = spot(e); svg.style.cursor = k == null ? "" : "pointer"; Tip.show(e, k == null ? "" : this.told(k)); }; svg.onpointerleave = () => Tip.hide();
        svg.onclick = e => { const k = spot(e); if (k == null) return; Tip.hide(); this.open = this.open === k ? null : k; this.draw(); };
    },
    told(k) {
        const { said, it, who } = this.now, r = said.rows[k], x = it.rows[k];
        return `<b>If ${esc(this.end(r))}</b><br><code>${esc(who)}</code> ${this.f(x.change)}${x.low == null ? "" : ` (${this.f(x.low)} to ${this.f(x.high)})`}, as it is ${this.f(it.was.change)}<br>${["These trials show no difference from the result as it is.", "It seems to differ from the result as it is; one in twenty does so by chance.", "It clearly differs from the result as it is."][x.moved]}<br><span class="small">${esc(r.rests_on)}.</span>`;
    },
};
