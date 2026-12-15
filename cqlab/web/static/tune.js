/* CQLab: the Tune page. Each number in a formula gets a slider, and every setting plays
   the same practice matches. What the best one is worth, a test on fresh trials says. */
"use strict";

const Tune = {
    ROWS: [["slowdown", "Bounded slowdown"], ["wait_h", "Average wait"], ["wait95_h", "Longest waits"], ["unfair", "Unequal treatment of users"], ["lost_node_h", "Node-hours lost"], ["energy_mwh", "Energy"]],
    MARKS: ["sjf", "least_area", "fair_share", "multifactor"],
    page: Math.random().toString(36).slice(2), turn: 0, picked: new Set(["mini/baseline", "mini/burst", "mini/network_heavy"]),
    text: "", knobs: [], start: null, now: null, tried: [], marks: {}, sweep: null, busy: false, opened: false, test: null, failed: "",

    init(about) {
        this.about = about; this.fillStarts();
        $("u-place").innerHTML = about.allocators.map(a => `<option value="${a}">${title(a)}</option>`).join("");
        $("u-form").onsubmit = e => e.preventDefault();
        $("u-start").onchange = () => this.begin($("u-start").value);
        let wait; $("u-text").oninput = () => { clearTimeout(wait); wait = setTimeout(() => this.read($("u-text").value), 400); };
        $("u-place").onchange = () => this.judge(); $("u-limit").onchange = () => this.judge();
        $("u-knobs").oninput = e => { const i = e.target.dataset.slide; if (i != null) this.turnTo(Number(i), this.value(this.knobs[i], Number(e.target.value))); };
        $("u-knobs").onchange = e => { const i = e.target.dataset.number; if (i != null) { const v = Number(e.target.value); if (e.target.value.trim() && Number.isFinite(v)) this.turnTo(Number(i), v); else this.drawKnobs(); } this.reword(); };
        $("u-knobs").onclick = e => { const b = e.target.closest("button"); if (!b) return; if (b.dataset.sweep) this.run(Number(b.dataset.sweep)); if (b.dataset.weigh) { $("u-text").value = b.dataset.weigh; this.read(b.dataset.weigh); } };
        $("u-seeds").onchange = () => this.practise(); $("u-picks").onchange = e => { e.target.checked ? this.picked.add(e.target.value) : this.picked.delete(e.target.value); this.practise(); };
        $("u-out").onpointermove = e => { const t = e.target.closest("[data-tip]"); t ? Tip.show(e, t.dataset.tip) : Tip.hide(); };
        $("u-out").onpointerleave = () => Tip.hide();
        $("u-out").onclick = e => this.click(e);
        $("u-out").onkeydown = e => { if ((e.key === "Enter" || e.key === " ") && e.target.dataset && e.target.dataset.go) { e.preventDefault(); this.click(e); } };
    },
    fillStarts() {
        const was = $("u-start").value, mine = this.about.schedulers.filter(s => s.mine), rules = this.about.schedulers.filter(s => !s.mine && s.formula);
        const group = (l, rows) => rows.length ? `<optgroup label="${l}">${rows.map(([v, t]) => `<option value="${esc(v)}">${esc(t)}</option>`).join("")}</optgroup>` : "";
        $("u-start").innerHTML = group("Yours", mine.map(s => [s.formula, s.name])) + group("Made to be tuned", Object.entries(this.about.starts).map(([t, f]) => [f, t])) + group("Rules", rules.map(s => [s.formula, `${s.name}: ${s.about}`]));
        if (was) $("u-start").value = was;
    },
    open() {
        this.drawPicks();
        if (!this.opened) { this.opened = true; $("u-start").value = Object.values(this.about.starts)[0]; this.begin($("u-start").value); }
        else this.draw();
    },
    drawPicks() {
        const here = this.about.machines.filter(m => ["mini", "mine"].includes(m.name) || m.scenarios.some(s => this.picked.has(s.name))).flatMap(m => m.scenarios), all = new Set(here.map(s => s.name));
        this.picked = new Set([...this.picked].filter(n => all.has(n)));
        $("u-picks").innerHTML = here.map(s => `<label><input type="checkbox" value="${esc(s.name)}" ${this.picked.has(s.name) ? "checked" : ""}><b>${esc(title(s.name.replace("mini/", "")))}</b><span>${esc(s.about)}</span></label>`).join("");
        this.say();
    },
    say() { const n = this.picked.size; $("u-what").textContent = `${n} scenario${n === 1 ? "" : "s"}, ${$("u-seeds").value} trials`; },

    // ── The rule ───────────────────────────────────────────────────────────

    /* A rule may carry a placement and a limit behind its formula: those have fields of their own. */
    split(spec) {
        const m = spec.match(/^([^@[\]]*)(?:@\s*(\w+))?\s*(?:\[([^\]]*)\])?\s*$/), nodes = m && m[3] && m[3].match(/nodes=([\d.]+)%/);
        return m ? { text: m[1].trim(), place: m[2] || "first_fit", limit: nodes ? nodes[1] : "", jobs: (m[3] && (m[3].match(/jobs=\d+/) || [])[0]) || "" } : { text: spec, place: "first_fit", limit: "", jobs: "" };
    },
    rule(text = this.text) {
        const place = $("u-place").value, limits = [this.jobs, $("u-limit").value && `nodes=${$("u-limit").value}%`].filter(Boolean).join(" ");
        return text + (place === "first_fit" ? "" : ` @ ${place}`) + (limits ? ` [${limits}]` : "");
    },
    async begin(spec) {
        const s = this.split(spec); $("u-place").value = s.place; $("u-limit").value = s.limit; this.jobs = s.jobs;
        $("u-text").value = s.text; this.sweep = null; this.start = null; this.note = this.failed = ""; if (this.test && !this.test.running) this.test = null;
        await this.read(s.text);
    },
    async read(text, quietly) {
        try {
            const k = await ask("/api/tune/read", { text });
            this.text = k.text; this.knobs = k.knobs; this.weighted = k.weighted; complain($("u-error"), ""); if (document.activeElement !== $("u-text")) $("u-text").value = k.text;
            if (!this.start) this.start = this.rule();
            if (this.sweep && !this.knobs[this.sweep.i]) this.sweep = null;
            this.drawKnobs(); if (!quietly) this.judge();
        } catch (e) { complain($("u-error"), e.message); }
    },
    value(k, at) { const x = k.scale === "log" ? k.low * (k.high / k.low) ** at : k.low + (k.high - k.low) * at; return k.kind === "power" ? Math.round(x * 20) / 20 : Number(x.toPrecision(k.scale === "log" ? 2 : 3)); },
    place(k) { const x = k.scale === "log" ? Math.log(Math.max(k.value, k.low) / k.low) / Math.log(k.high / k.low) : (k.value - k.low) / (k.high - k.low); return Math.max(0, Math.min(1, x)); },
    shown(k, v) { return k.kind === "time" ? hours(v) : k.kind === "share" ? `${Number((100 * v).toPrecision(3))}%` : String(v); },
    written(text, knobs, i, v) { const k = knobs[i]; return text.slice(0, k.start) + String(v) + text.slice(k.end); },
    turnTo(i, v) {
        const k = this.knobs[i], longer = String(v).length - (k.end - k.start);
        this.text = this.written(this.text, this.knobs, i, v); k.value = v; k.end += longer;
        this.knobs.forEach((o, j) => { if (j > i) { o.start += longer; o.end += longer; } });
        $("u-text").value = this.text;
        const row = $("u-knobs").children[i]; row.querySelector("code b").textContent = String(v); row.querySelector("output").textContent = this.shown(k, v); row.querySelector("[data-number]").value = v; const s = row.querySelector("[data-slide]"); if (document.activeElement !== s) s.value = this.place(k);
        this.judge();
    },
    /* The words around a number may hold another number, which has changed. The ranges stay. */
    async reword() {
        const text = this.text; let k; try { k = (await ask("/api/tune/read", { text })).knobs; } catch { return; }
        if (text !== this.text || k.length !== this.knobs.length) return;
        k.forEach((o, i) => { Object.assign(this.knobs[i], { before: o.before, after: o.after }); $("u-knobs").children[i].querySelector("code").innerHTML = `${esc(o.before)}<b>${esc(text.slice(o.start, o.end))}</b>${esc(o.after)}`; });
    },
    drawKnobs() {
        $("u-knobs").innerHTML = this.knobs.map((k, i) => `<div class="turn"><code>${esc(k.before)}<b>${esc(this.text.slice(k.start, k.end))}</b>${esc(k.after)}</code><output>${esc(this.shown(k, k.value))}</output>
            <input type="range" min="0" max="1" step="0.005" value="${this.place(k)}" data-slide="${i}" aria-label="Number ${i + 1}: ${esc(k.before)} … ${esc(k.after)}">
            <input type="text" inputmode="decimal" value="${k.value}" data-number="${i}" aria-label="Number ${i + 1}, exactly"><button type="button" class="quiet" data-sweep="${i}" title="Try this number from low to high">Sweep</button></div>`).join("")
            || `<p class="small">There is no number in it to turn. ${this.weighted ? `<button type="button" class="link" data-weigh="${esc(this.weighted)}">Give every name a weight</button>` : "Write one in, such as <code>walltime ** 1.5</code>."}</p>`;
    },

    // ── Judging ────────────────────────────────────────────────────────────

    where() { return { scenarios: [...this.picked], seeds: Number($("u-seeds").value) }; },
    key() { return JSON.stringify(this.where()); },
    /* Other practice matches: what was tried says nothing about them. */
    practise() { this.say(); this.tried = []; this.marks = {}; this.sweep = null; this.now = null; this.judge(); },

    /* Asks about the rule as it is now. While one question is open, a later one takes its place. */
    async judge() {
        if (!this.picked.size) { $("u-state").textContent = "Choose at least one scenario to practise on."; return; }
        this.sweeping = false;
        const mine = ++this.turn, key = this.key(), rule = this.rule(), known = this.tried.find(t => t.rule === rule && t.from === this.start);
        if (known) { this.now = known; this.busy = false; this.draw(); return this.landmarks(); }
        this.busy = true; this.draw();
        await new Promise(r => setTimeout(r, 130));                         // a slider on the move
        if (mine !== this.turn) return;
        try {
            const r = await this.put(rule, mine);
            if (mine !== this.turn || key !== this.key()) return;
            this.busy = false; if (r) { this.now = r; complain($("u-error"), ""); } this.draw(); this.landmarks();
        } catch (e) { if (mine === this.turn) { this.busy = false; complain($("u-error"), e.message); this.draw(); } }
    },
    async put(rule, turn) {
        const key = this.key(), from = this.start, r = await ask("/api/tune/judge", { page: this.page, turn, rule, start: from, ...this.where() });
        if (r.overtaken || key !== this.key()) return null;
        const t = { ...r, rule, from }; if (!this.tried.some(x => x.rule === rule && x.from === from)) this.tried.push(t);
        return t;
    },
    /* The well-known rules, to see where on the map one stands. They wait for a quiet moment. */
    async landmarks() {
        const turn = this.turn, key = this.key();
        for (const m of this.MARKS) {
            if (this.marks[m]) continue;
            try { const r = await ask("/api/tune/judge", { page: this.page, turn, rule: m, ...this.where() }); if (r.overtaken || key !== this.key()) return; this.marks[m] = r; if (!this.busy) this.drawMap(); } catch { return; }
            if (turn !== this.turn) return;
        }
    },
    /* One number from low to high, the others as they are. */
    async run(i) {
        const k = this.knobs[i], turn = ++this.turn, key = this.key(), text = this.text, knobs = this.knobs.map(x => ({ ...x }));
        const values = [...new Set([...Array(11).keys()].map(s => this.value(k, s / 10)))];
        this.sweep = { i, kind: k.kind, scale: k.scale, low: k.low, high: k.high, before: k.before, after: k.after, rows: [], of: values.length }; this.sweeping = true; this.busy = false; this.draw(); $("u-sweep").scrollIntoView({ block: "nearest", behavior: "smooth" });
        for (const v of values) {
            const rule = this.rule(this.written(text, knobs, i, v)), known = this.tried.find(t => t.rule === rule && t.from === this.start);
            try { const r = known || await this.put(rule, turn); if (!r || turn !== this.turn || key !== this.key()) return; this.sweep.rows.push({ v, ...r }); } catch (e) { complain($("u-error"), e.message); break; }
            this.drawSweep(); this.drawMap();
        }
        this.sweeping = false; this.draw(); this.landmarks();
    },

    // ── Drawing ────────────────────────────────────────────────────────────

    fmt(c, x) { if (x == null) return "–"; const t = c.kind === "ratio" ? `${x > 0 ? "+" : ""}${num(100 * x, Math.abs(x) < 0.0995 ? 1 : 0)}%` : `${x > 0 ? "+" : ""}${num(x, Math.abs(x) < 99.5 ? 1 : 0)}`; return t.replace("-", "−"); },
    span(c) { return c.low == null ? "" : `${this.fmt(c, c.low)} to ${this.fmt(c, c.high)}`; },
    draw() {
        const n = this.tried.filter(t => t.from === this.start).length;
        $("u-state").textContent = this.busy ? "Playing the practice matches…" : this.sweeping ? "Trying one value after another…" : this.now ? `Practice: ${this.picked.size * Number($("u-seeds").value)} matches a setting. You have looked at ${n} setting${n === 1 ? "" : "s"}.` : "";
        $("u-now").classList.toggle("dim", this.busy);
        this.drawNow(); this.drawMap(); this.drawSweep(); this.drawTest();
    },
    drawNow() {
        const r = this.now; if (!r) { $("u-now").innerHTML = ""; return; }
        const same = r.rule === r.from, tone = c => c.low == null || c.low <= 0 && c.high >= 0 ? "" : c.change < 0 ? "better clear" : "worse clear";
        $("u-now").innerHTML = `<div class="scroll"><table class="nowtable"><thead><tr><th>Lower is better</th><th>Against <code>fcfs</code></th>${same ? "" : "<th>Against your start</th>"}</tr></thead><tbody>${this.ROWS.filter(([m]) => r[m]).map(([m, l]) => { const b = r.beside && r.beside[m];
            return `<tr><td>${l}${m === "unfair" ? " <small>points of the Gini index</small>" : ""}</td><td class="${tone(r[m])}">${this.fmt(r[m], r[m].change)}<small>${this.span(r[m])}</small></td>${same ? "" : `<td class="${b ? tone(b) : ""}">${b ? this.fmt(b, b.change) : "–"}<small>${b ? this.span(b) : ""}</small></td>`}</tr>`; }).join("")}</tbody></table></div>`;
    },
    drawMap() {
        const box = $("u-map"), here = this.tried.filter(t => t.from === this.start && t.slowdown && t.unfair); if (!here.length) { box.innerHTML = ""; return; }
        const marks = Object.entries(this.marks).filter(([, m]) => m.slowdown && m.unfair), W = Math.max(300, box.clientWidth || 700), H = 340, L = 52, B = 42, R = 16, T = 12;
        const px = t => 100 * t.slowdown.change, py = t => t.unfair.change, all = [...here, ...marks.map(m => m[1])], xs = [0, ...all.map(px)], ys = [0, ...all.map(py)];
        // One absurd setting must not squeeze the others: past the edge they sit on it.
        const cut = (v, lo, hi) => Math.max(lo, Math.min(hi, v)), sx = [...xs].sort((a, b) => a - b), q = sx[Math.floor(0.9 * (sx.length - 1))], x1 = Math.min(Math.max(...xs), Math.max(25, 2 * q)), x0 = Math.min(...xs), y0 = Math.min(...ys), y1 = Math.max(...ys);
        const padx = Math.max(3, (x1 - x0) * 0.07), pady = Math.max(0.5, (y1 - y0) * 0.1), X = v => L + (cut(v, x0 - padx, x1 + padx) - x0 + padx) / (x1 - x0 + 2 * padx) * (W - L - R), Y = v => T + (y1 + pady - cut(v, y0 - pady, y1 + pady)) / (y1 - y0 + 2 * pady) * (H - T - B);
        const tip = t => esc(`<code>${esc(t.rule)}</code><br>slowdown ${this.fmt(t.slowdown, t.slowdown.change)}, unequal treatment ${this.fmt(t.unfair, t.unfair.change)}`), now = this.now && here.includes(this.now) ? this.now : null, first = here.find(t => t.rule === t.from);
        const taken = [], label = (x, y, text) => { let dy = 4; while (taken.some(([a, b]) => Math.abs(a - x) < 90 && Math.abs(b - (y + dy)) < 13)) dy += 13; taken.push([x, y + dy]); const left = x > W - 110; return `<text class="soft mono" x="${x + (left ? -9 : 9)}" y="${y + dy}" text-anchor="${left ? "end" : "start"}">${esc(text)}</text>`; };
        box.innerHTML = `<h3>Speed and fairness, every setting you tried</h3><svg width="${W}" height="${H}" role="group" aria-label="Change in slowdown against change in unequal treatment">
            ${ticks(x0 - padx, x1 + padx).map(v => `<line x1="${X(v)}" x2="${X(v)}" y1="${T}" y2="${H - B}" stroke="var(--line)" ${v ? "" : 'stroke-width="2"'}/><text class="soft" x="${X(v)}" y="${H - B + 17}" text-anchor="middle">${this.fmt({ kind: "ratio" }, v / 100).replace(/[.,]0%/, "%")}</text>`).join("")}
            ${ticks(y0 - pady, y1 + pady).map(v => `<line x1="${L}" x2="${W - R}" y1="${Y(v)}" y2="${Y(v)}" stroke="var(--line)" ${v ? "" : 'stroke-width="2"'}/><text class="soft" x="${L - 7}" y="${Y(v) + 4}" text-anchor="end">${v > 0 ? "+" : v < 0 ? "−" : ""}${Math.abs(Number(v.toPrecision(3)))}</text>`).join("")}
            <text class="soft" x="${(L + W - R) / 2}" y="${H - 6}" text-anchor="middle">← slowdown against fcfs. Best is down and to the left: faster, and users treated more alike</text>
            ${now && now.slowdown.low != null ? `<g stroke="var(--accent)" stroke-width="1.5" opacity=".55"><line x1="${X(100 * now.slowdown.low)}" x2="${X(100 * now.slowdown.high)}" y1="${Y(py(now))}" y2="${Y(py(now))}"/><line x1="${X(px(now))}" x2="${X(px(now))}" y1="${Y(now.unfair.low)}" y2="${Y(now.unfair.high)}"/></g>` : ""}
            ${[["fcfs", X(0), Y(0), "fcfs, the reference"], ...marks.map(([n, m]) => [n, X(px(m)), Y(py(m)), tip(m)])].map(([n, x, y, t]) => `<rect x="${x - 4}" y="${y - 4}" width="8" height="8" fill="var(--soft)" data-tip="${t}"/>${label(x, y, n)}`).join("")}
            ${here.filter(t => t !== now && t !== first).map(t => `<circle cx="${X(px(t))}" cy="${Y(py(t))}" r="5" fill="var(--accent)" fill-opacity=".4" data-tip="${tip(t)}" data-go="${esc(t.rule)}" tabindex="0" role="button" aria-label="Go back to ${esc(t.rule)}" style="cursor:pointer"/>`).join("")}
            ${first && first !== now ? `<circle cx="${X(px(first))}" cy="${Y(py(first))}" r="6" fill="var(--surface)" stroke="var(--accent)" stroke-width="2" data-tip="Your start: ${tip(first)}" data-go="${esc(first.rule)}" tabindex="0" role="button" aria-label="Go back to your start" style="cursor:pointer"/>` : ""}
            ${now ? `<circle cx="${X(px(now))}" cy="${Y(py(now))}" r="8" fill="var(--accent)" stroke="var(--surface)" stroke-width="2" data-tip="Now: ${tip(now)}"/>` : ""}</svg>
            <div class="legend"><span><i style="background:var(--accent)"></i>now, with its 95% intervals</span><span><i style="border:2px solid var(--accent);width:9px;height:9px"></i>where you started</span><span><i style="background:var(--accent);opacity:.4"></i>tried: click to go back</span><span><i style="background:var(--soft);border-radius:0"></i>known rules</span></div>`;
    },
    drawSweep() {
        const s = this.sweep, box = $("u-sweep"); if (!s) { box.innerHTML = ""; return; }
        const rows = s.rows, at = v => s.scale === "log" ? Math.log(v / s.low) / Math.log(s.high / s.low) : (v - s.low) / (s.high - s.low), W = Math.max(280, Math.min(560, ((box.clientWidth || 700) - 24) / (box.clientWidth > 700 ? 2 : 1))), H = 190, L = 52, B = 26, R = 14, now = this.knobs[s.i] && this.knobs[s.i].value;
        const chart = (m, name) => {
            const good = rows.filter(r => r[m]), c = good[0] && good[0][m], k = c && c.kind === "ratio" ? 100 : 1; if (!c) return "";
            const low = Math.min(0, ...good.map(r => k * r[m].low)), high = Math.min(Math.max(0.5, ...good.map(r => k * r[m].high)), Math.max(k === 100 ? 60 : 8, 3 * Math.max(...good.map(r => Math.abs(k * r[m].low))))), y = v => 8 + (high - Math.max(low, Math.min(high, v))) / (high - low) * (H - B - 8), x = v => L + at(v) * (W - L - R), line = f => good.map((r, i) => `${i ? "L" : "M"}${x(r.v).toFixed(1)},${y(k * f(r[m])).toFixed(1)}`).join("");
            return `<figure><figcaption>${name}</figcaption><svg width="${W}" height="${H}" role="img" aria-label="${name} against the value">${ticks(low, high).map(v => `<line x1="${L}" x2="${W - R}" y1="${y(v)}" y2="${y(v)}" stroke="var(--line)" ${v ? "" : 'stroke-width="2"'}/><text class="soft" x="${L - 7}" y="${y(v) + 4}" text-anchor="end">${v < 0 ? "−" : v > 0 ? "+" : ""}${Math.abs(Number(v.toPrecision(3)))}${k === 100 ? "%" : ""}</text>`).join("")}
                <path d="${line(c => c.high)}${good.slice().reverse().map(r => `L${x(r.v).toFixed(1)},${y(k * r[m].low).toFixed(1)}`).join("")}Z" fill="var(--accent)" opacity=".14"/><path d="${line(c => c.change)}" fill="none" stroke="var(--accent)" stroke-width="2"/>
                ${now != null && at(now) >= 0 && at(now) <= 1 ? `<line x1="${x(now)}" x2="${x(now)}" y1="4" y2="${H - B}" stroke="var(--ink)" stroke-dasharray="3 3"/>` : ""}
                ${good.map(r => `<circle cx="${x(r.v)}" cy="${y(k * r[m].change)}" r="5" fill="var(--accent)" stroke="var(--surface)" stroke-width="1.5" data-value="${r.v}" data-go="value" tabindex="0" role="button" aria-label="Take ${this.shown(s, r.v)}" style="cursor:pointer" data-tip="${esc(`<b>${this.shown(s, r.v)}</b>: ${this.fmt(r[m], r[m].change)} (${this.span(r[m])})<br>Click to take it`)}"/>`).join("")}
                ${[...new Set([0, 0.25, 0.5, 0.75, 1].map(f => this.value(s, f)))].map((v, i, a) => `<text class="soft" x="${x(v)}" y="${H - 8}" text-anchor="${i === 0 ? "start" : i === a.length - 1 ? "end" : "middle"}">${this.shown(s, v)}</text>`).join("")}</svg></figure>`;
        };
        box.innerHTML = `<h3>From low to high: <code>${esc(s.before)}<b>?</b>${esc(s.after)}</code></h3><p class="small">Change from <code>fcfs</code> with 95% intervals; the other numbers as they were. ${rows.length < s.of && this.sweeping ? `${rows.length} of ${s.of}` : "Dashed: your setting."}</p><div class="two-charts">${chart("slowdown", "Bounded slowdown")}${chart("unfair", "Unequal treatment of users, Gini points")}</div>`;
    },
    // ── The test on fresh trials, and rules worth keeping ───────────────────

    drawTest() {
        const box = $("u-test"), n = this.tried.filter(t => t.from === this.start).length, t = this.test, typed = $("u-name") ? $("u-name").value : ""; if (!this.now) { box.innerHTML = ""; return; }
        const bar = t && t.running ? `<div class="bar"><div style="width:${100 * t.done / Math.max(1, t.total)}%"></div></div><p class="small">Testing <code>${esc(t.rule)}</code> on draws ${t.seeds[0]} to ${t.seeds[1]}: ${t.done.toLocaleString()} of ${t.total.toLocaleString()} matches. <button type="button" class="link" data-do="stop">Stop</button></p>` : "";
        box.innerHTML = `<h3>Is it really better?</h3>${t && t.verdict ? this.sayTest(t) : ""}${bar || `<p class="small">${n > 1 ? `You chose this setting after looking at ${n} on the same matches, so a part of its result is luck.` : "Practice uses few matches."} A test plays it on seeds that neither you nor an earlier test has looked at, beside <code>fcfs</code>${this.rule() === this.start ? "" : " and your start"}.</p>
            <div class="tools"><button type="button" class="main" data-do="test" ${this.busy || this.sweeping ? "disabled" : ""}>Test it on fresh trials</button><label class="inline">How many <input id="u-fresh" type="number" min="5" max="200" value="${this.fresh || 40}"></label></div>${this.failed ? `<p class="notice bad">${esc(this.failed)}</p>` : ""}`}
            <h3>Keep it</h3><div class="tools"><input id="u-name" type="text" maxlength="40" placeholder="a name, such as patient" aria-label="Name" value="${esc(typed)}"><button type="button" data-do="keep">Keep this rule</button><button type="button" class="quiet" data-do="compare">Add to Compare</button><button type="button" class="quiet" data-do="watch">Watch it beside fcfs</button></div><p id="u-kept" class="small" role="status"></p>
            ${this.about.schedulers.some(s => s.mine) ? `<h3>Your rules</h3><div class="scroll"><table><tbody>${this.about.schedulers.filter(s => s.mine).map(s => `<tr><td><code>${esc(s.name)}</code><small><code>${esc(s.formula)}</code></small></td><td><button type="button" class="quiet" data-do="load" data-name="${esc(s.formula)}">Tune</button><button type="button" class="quiet" data-do="forget" data-name="${esc(s.name)}">Remove</button></td></tr>`).join("")}</tbody></table></div>` : ""}`;
        $("u-kept").textContent = this.note || "";
        if ($("u-fresh")) $("u-fresh").onchange = e => { this.fresh = Number(e.target.value) || 40; };
    },
    sayTest(t) {
        const v = t.verdict, c = v.change.slowdown, s = v.start && v.start.change.slowdown, old = t.practice, sure = x => x.high < 0 ? "better" : x.low > 0 ? "worse" : "";
        const rows = [["slowdown", "Bounded slowdown"], ["wait_h", "Average wait"], ["wait95_h", "Longest waits"], ["unfair", "Unequal treatment of users"]], cell = x => x ? `<td class="${sure(x) ? `${sure(x)} clear` : ""}">${this.fmt(x, x.change)}<small>${this.span(x)}</small></td>` : "<td>–</td>";
        const head = !c ? "The test is done." : `${sure(c) === "better" ? `Yes against ${esc(v.reference)}: it cuts slowdown by ${num(-100 * c.change, 0)}%` : sure(c) === "worse" ? `No: slowdown rises by ${num(100 * c.change, 0)}% against ${esc(v.reference)}` : `The test cannot tell it from ${esc(v.reference)}`}.${!s ? "" : sure(s) === "better" ? ` It also beats your start, by ${num(-100 * s.change, 1)}%.` : sure(s) === "worse" ? ` But your start was better, by ${num(100 * s.change, 1)}%.` : " No clear difference from your start."}`;
        return `${this.rule() === t.verdict.rule || this.rule() === this.keptAs(t.verdict.rule) ? "" : `<p class="small">The last test, of another setting:</p>`}<p class="verdict">${head}</p><p class="small"><code>${esc(v.rule)}</code>, on ${v.seeds} fresh seeds. <a href="#lab/${encodeURIComponent(t.saved)}">Open the whole comparison</a></p>
            <div class="scroll"><table class="nowtable"><thead><tr><th>Lower is better</th>${old ? `<th>Practice said</th>` : ""}<th>Fresh trials say</th>${v.start ? "<th>Against your start, fresh trials</th>" : ""}</tr></thead><tbody>${rows.map(([m, l]) => `<tr><td>${l}</td>${old ? cell(old[m]) : ""}${cell(v.change[m])}${v.start ? cell(v.start.change[m]) : ""}</tr>`).join("")}</tbody></table></div>`;
    },
    keptAs(name) { const s = this.about.schedulers.find(s => s.name === name); return s ? s.formula : name; },
    async startTest() {
        const practice = this.now, rule = this.rule(); this.note = this.failed = "";
        try {
            const w = await ask("/api/tune/test", { rule, start: this.start === rule ? null : this.start, fresh: Number($("u-fresh").value) || 40, ...this.where() });
            this.test = { rule: w.testing, practice, running: true, done: 0, total: w.total, seeds: w.span, id: w.id }; complain($("u-error"), ""); this.drawTest(); Lab.follow(); this.follow();
        } catch (e) { this.failed = e.message; this.drawTest(); }
    },
    async follow() {
        const t = this.test; let w; try { w = await ask("/api/work"); } catch { setTimeout(() => this.follow(), 2000); return; }
        if (t !== this.test) return;
        if (w.id !== t.id) { t.running = false; return this.drawTest(); }
        t.done = w.done || 0; t.running = w.status === "running";
        if (t.running) setTimeout(() => this.follow(), 400);
        else if (w.verdict) { t.verdict = w.verdict; t.saved = w.saved; }
        else { this.test = null; this.failed = w.status === "failed" ? w.error : "Stopped before one trial was complete."; }
        if (!$("page-tune").hidden) this.drawTest();
    },
    async act(what, name) {
        if (what === "test") return this.startTest();
        if (what === "stop") return ask("/api/stop", {});
        if (what === "load") { this.begin(name); scrollTo({ top: 0, behavior: "smooth" }); return; }
        if (what === "compare") { if (!Setup.who.includes(this.rule())) Setup.add(this.rule()); Setup.fold(false); location.hash = "#lab"; return; }
        if (what === "watch") { location.hash = `#watch/${new URLSearchParams({ on: [...this.picked][0] || "mini/baseline", a: "fcfs", b: this.rule() })}`; return; }
        try {
            const r = what === "keep" ? await ask("/api/tune/keep", { name: $("u-name").value.trim(), rule: this.rule() }) : await ask("/api/tune/remove", { name });
            this.about.schedulers = r.schedulers; this.note = r.kept ? `Kept as ${r.kept}. Use that name on every page and in the terminal.` : `${name} is removed. Results that used it still say what it was.`;
            if (r.kept) $("u-name").value = "";
            this.fillStarts(); Setup.fillRules();
        } catch (e) { this.note = e.message; }
        this.drawTest();
    },

    async click(e) {
        const d = e.target.closest("[data-do]"); if (d) return this.act(d.dataset.do, d.dataset.name);
        const t = e.target.closest("[data-go]"); if (!t) return;
        if (t.dataset.go === "value") return this.sweep && this.turnTo(this.sweep.i, Number(t.dataset.value));
        const start = this.start, sweep = this.sweep, s = this.split(t.dataset.go); $("u-place").value = s.place; $("u-limit").value = s.limit; this.jobs = s.jobs; $("u-text").value = s.text; this.sweep = sweep; this.start = start; await this.read(s.text);
    },
};
