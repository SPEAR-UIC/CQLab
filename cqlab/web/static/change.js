/* What a comparison found, as one linked picture: every measure, every scheduler's change with its trials behind it,
   and the same by scenario. What is chosen in one part is shown in the others. Colour says one thing everywhere:
   blue is clearly lower, orange clearly higher, gray is not clear. */
const Change = {
    where: "", focus: null, picked: false, every: false, was: null,

    FIRST: ["slowdown", "wait_h", "turnaround_h", "unfair", "energy_mwh", "lost_node_h"],
    NAMES: { slowdown: "Bounded slowdown", wait_h: "Waiting time", turnaround_h: "Time to result", unfair: "Unequal treatment", energy_mwh: "Energy", lost_node_h: "Node-hours lost", redone_node_h: "Node-hours done again",
        timeouts: "Runs killed", cost: "Cost of energy", co2_t: "CO2", makespan_h: "Time to finish", wait95_h: "Longest waits", delay: "Delay" },

    fresh(b) { this.where = this.places(b)[0]; this.focus = null; this.picked = false; },
    /* "all" only means something against somebody. */
    places(b) { return b.scenarios.length > 1 && Outcome.contestants(b).length > 1 ? ["all", ...b.scenarios] : b.scenarios; },
    /* Named with its machine only where there are several. */
    one: b => new Set(b.scenarios.map(s => s.split("/")[0])).size === 1,
    place(b, s) { return s === "all" ? "All together" : placeName(s, this.one(b)); },
    placed(b, s) { return s === "all" ? "all scenarios together" : this.one(b) ? placeName(s).replace(/ on (?!.* on ).*$/, "") : placeName(s); },
    rows(b, k, where = this.where) { return Outcome.shown(b, b.tables[k]).filter(r => r.scenario === where); },
    rivals(b, k, where) { return this.rows(b, k, where).filter(r => r.scheduler !== b.reference).sort((x, y) => x.change - y.change); },
    tone: r => !r.clear ? "var(--faint)" : r.change < 0 ? "var(--c1)" : "var(--c2)",
    mean: (r, m) => `${num(r.mean, Math.abs(r.mean) >= 100 ? 0 : 2)}${m.unit ? " " + m.unit : ""}`,
    won: r => r.each.filter(x => x < 0).length,
    /* Nearly always on one side (a coin would do that less than once in 20 times), though the average is not clear. */
    lopsided(r) { const x = r.each.filter(v => v !== 0), n = x.length, k = Math.min(this.won(r), n - this.won(r)); let c = 1, sum = 0; for (let i = 0; i <= k; i++) { sum += c; c = c * (n - i) / (i + 1); } return n > 0 && 2 * sum / 2 ** n < 0.05; },

    /* Where a change lies between the ends of a picture, 0 to 1. Halving and doubling are equally far from zero. */
    scale(rows, kind, each) {
        const ratio = kind === "ratio", f = ratio ? x => Math.log(Math.max(0.02, 1 + x)) : x => x;
        const ends = rows.flatMap(r => [r.change, r.change_low ?? r.change, r.change_high ?? r.change]).map(f); let lo = Math.min(0, ...ends), hi = Math.max(0, ...ends);
        if (each) { let least = lo, most = hi; const room = (hi - lo) / 2; for (const r of rows) for (const v of r.each) { least = Math.min(least, f(v)); most = Math.max(most, f(v)); } lo = Math.max(least, lo - room); hi = Math.min(most, hi + room); }       // one wild trial must not squeeze the rest
        if (ratio) { lo = Math.max(lo, Math.log(0.03)); hi = Math.min(hi, Math.log(8)); }
        const pad = (hi - lo || 1) * 0.06; lo -= pad; hi += pad;
        return { lo, hi, f, holds: v => f(v) >= lo && f(v) <= hi, at: v => (Math.min(hi, Math.max(lo, f(v))) - lo) / (hi - lo) };
    },
    /* A change and its interval on a line, small enough for a card or a cell. */
    strip(r, s, others = []) {
        const p = v => `${(100 * s.at(v)).toFixed(2)}%`;
        return `<span class="strip" style="--tone:${r ? this.tone(r) : "var(--faint)"}"><i class="zero" style="left:${p(0)}"></i>${others.map(o => `<i class="other" style="left:${p(o.change)}"></i>`).join("")}${!r ? "" : `${r.change_low == null ? "" : `<i class="span" style="left:${p(r.change_low)};right:calc(100% - ${p(r.change_high)})"></i>`}<i class="point${r.clear ? "" : " open"}" style="left:${p(r.change)}"></i>`}</span>`;
    },

    html(b, usable) {
        const metrics = Lab.about.metrics, k = Outcome.metric, m = metrics[k], places = this.places(b); if (!places.includes(this.where)) this.where = places[0];
        const ranked = this.rivals(b, k), many = Outcome.contestants(b).length > 1; if (!this.picked || !ranked.some(r => r.scheduler === this.focus)) { this.focus = ranked.length ? ranked[0].scheduler : null; this.picked = false; }
        const few = places.length < 5, rank = x => (this.FIRST.indexOf(x) + 1 || 99), sorted = [...usable].sort((x, y) => rank(x) - rank(y)), less = sorted.filter(x => this.FIRST.includes(x) || x === k);
        return `<h3>${many && this.focus ? `<code>${esc(this.focus)}</code> against <code>${esc(b.reference)}</code>, measure by measure` : "Measures"}</h3>
            <div class="measures" role="radiogroup" aria-label="Measure">${(this.every ? sorted : less).map(x => this.card(b, x, k)).join("")}</div>
            ${less.length < usable.length || this.every ? `<button type="button" class="link small" id="every">${this.every ? "Fewer measures" : `All ${usable.length} measures`}</button>` : ""}
            <figure class="change"><figcaption><span class="said">${many ? `${esc(m.label.split(":")[0])}: change from <code>${esc(b.reference)}</code>` : esc(m.label)}</span>
                ${places.length > 1 ? (few ? `<span class="switch tiny" role="radiogroup" aria-label="Scenario">${places.map((s, i) => `<label><input type="radio" name="place" id="at-${i}" value="${esc(s)}" ${s === this.where ? "checked" : ""}>${esc(this.place(b, s))}</label>`).join("")}</span>`
                    : `<select id="at" aria-label="Scenario">${places.map(s => `<option value="${esc(s)}" ${s === this.where ? "selected" : ""}>${esc(this.place(b, s))}</option>`).join("")}</select>`) : ""}
                <button type="button" class="quiet save" data-picture="${esc(`${k} against ${b.reference}`)}">Save picture</button></figcaption>
                <div id="forest"></div></figure>
            ${many ? `<div class="legend"><span><i style="background:var(--c1)"></i>clearly lower</span><span><i style="background:var(--c2)"></i>clearly higher</span><span><i style="border:2px solid var(--faint)"></i>not clear, once every comparison is counted</span><span>Bar: 95% interval. Small dots: trials<span id="beyond" hidden>, open where they lie beyond the edge</span>. Point at one to find it in every row, click to watch it.</span></div>${this.closer(b, ranked, m)}` : ""}
            ${b.scenarios.length > 1 ? `<h3>By scenario</h3><div class="scroll" id="by-place">${this.table(b, k, m, ranked)}</div>` : ""}
            <p class="small">${b.scenarios.length > 1 && many ? `Click a cell to look closer, ▶ to watch it. Colour: clear at the 5% level after correcting for the number of comparisons. ` : ""}<button type="button" id="csv" class="link">Save table (CSV)</button></p>`;
    },
    card(b, k, now) {
        const m = Lab.about.metrics[k], rivals = this.rivals(b, k), r = rivals.find(x => x.scheduler === this.focus), own = this.rows(b, k).find(x => x.scheduler === b.reference);
        const said = r ? `${Outcome.change(r, m.kind, true)}${m.kind === "ratio" || !m.unit ? "" : ` <small>${esc(m.unit)}</small>`}` : !rivals.length && own && own.mean != null ? this.mean(own, m) : "–";
        return `<label ${r ? "" : `title="${esc(m.label)}"`}><input type="radio" name="measure" id="by-${k}" value="${k}" ${k === now ? "checked" : ""}><span>${esc(this.NAMES[k] || m.label)}</span><b ${r && r.clear ? `class="${r.change < 0 ? "better" : "worse"}"` : ""}>${said}</b>${rivals.length ? this.strip(r, this.scale(rivals, m.kind), rivals.filter(x => x !== r)) : ""}</label>`;
    },
    /* The one that is chosen, in words, and its matches. */
    closer(b, ranked, m) {
        const r = ranked.find(x => x.scheduler === this.focus); if (!r) return `<p class="small">Nothing to compare here: this is not measured in ${esc(this.placed(b, this.where))}.</p>`;
        const n = r.each.length, won = this.won(r), base = this.rows(b, Outcome.metric).find(x => x.scheduler === b.reference), f = x => Outcome.change({ change: x }, m.kind, true), what = this.NAMES[Outcome.metric] || m.label;
        const by = this.where !== "all" ? [] : b.scenarios.map(s => this.rows(b, Outcome.metric, s).find(x => x.scheduler === r.scheduler)).filter(Boolean).sort((x, y) => x.change - y.change), lo = by[0], hi = by[by.length - 1];
        const order = r.each.map((v, k) => [v, k]).sort((x, y) => x[0] - y[0]), usual = order.slice().sort((x, y) => Math.abs(x[0] - r.change) - Math.abs(y[0] - r.change))[0];
        const go = (what, [v, k]) => `<button type="button" data-trial="${k}" title="Trial ${k + 1}: ${f(v)}">${what}</button>`;
        return `<div class="closer"><p><code>${esc(r.scheduler)}</code> was lower than <code>${esc(b.reference)}</code> in ${n === 1 ? (won ? "its only trial" : "no trial, of one") : `<b>${won} of ${n}</b> trials`}.
            ${r.mean != null ? `${esc(what)}: ${this.mean(base, m)} → <b>${this.mean(r, m)}</b> on average.` : lo && hi !== lo ? `It did best in ${esc(this.placed(b, lo.scenario))} (${f(lo.change)}) and least well in ${esc(this.placed(b, hi.scenario))} (${f(hi.change)}).` : ""}
            ${r.clear ? "" : n < 2 ? "One trial alone cannot say whether that is chance." : r.p != null && r.p < 0.05 ? "Not clear once all comparisons are counted." : this.lopsided(r) ? `${2 * won > n ? "Lower" : "Higher"} nearly every time, but by such different amounts that the average is not settled.` : "That may be chance."}</p>
            <div class="acts"><span>Watch</span>${go(n > 2 ? "A typical trial" : "Trial 1", n > 2 ? usual : [r.each[0], 0])}${n > 2 ? go("Its best", order[0]) + go("Its worst", order[n - 1]) : ""}${Outcome.name ? `<button type="button" id="explain">Why?</button><button type="button" id="doubt">Does it hold?</button>` : ""}</div></div>`;
    },
    table(b, k, m, ranked) {
        const rows = Outcome.shown(b, b.tables[k]), at = (w, s) => rows.find(r => r.scheduler === w && r.scenario === s), places = this.places(b), rivals = rows.filter(r => r.scheduler !== b.reference), s = this.scale(rivals, m.kind), most = Math.max(1e-9, ...rivals.map(r => Math.abs(s.f(r.change))));
        const who = [b.reference, ...ranked.map(r => r.scheduler)]; Outcome.contestants(b).forEach(w => who.includes(w) || who.push(w));
        const cell = (w, p) => {
            const r = at(w, p), on = p === this.where ? " on" : ""; if (!r) return `<td class="${on}">–</td>`;
            if (w === b.reference) return `<td class="own${on}">${r.mean == null ? "" : `${this.mean(r, m)}`}</td>`;
            return `<td class="${on}" ${r.clear ? `style="background:color-mix(in srgb, ${this.tone(r)} ${Math.round(6 + 24 * Math.min(1, Math.abs(s.f(r.change)) / most))}%, transparent)"` : ""}><button type="button" class="cell" id="c-${places.indexOf(p)}-${who.indexOf(w)}" data-cell="${esc(JSON.stringify([p, w]))}" aria-pressed="${p === this.where && w === this.focus}"><b class="${r.clear ? (r.change < 0 ? "better" : "worse") : "open"}">${Outcome.change(r, m.kind, true)}</b>${this.strip(r, s)}<small>${r.mean == null ? `${this.won(r)} of ${r.each.length} trials` : this.mean(r, m)}</small></button>${p === "all" ? "" : `<button type="button" class="play" data-look="${esc(JSON.stringify([p, w]))}" aria-label="Watch ${esc(w)} in ${esc(this.placed(b, p))}" title="Watch it">▶</button>`}</td>`;
        };
        return `<table class="places"><thead><tr><th>Scheduler</th>${places.map(p => `<th ${p === this.where ? `class="on" aria-sort="ascending"` : ""}><button type="button" data-place="${esc(p)}">${esc(this.place(b, p))}</button></th>`).join("")}</tr></thead><tbody>
            ${who.map(w => `<tr ${w === this.focus ? `class="on"` : ""}><td>${w === b.reference ? `<code>${esc(w)}</code>` : `<button type="button" data-focus="${esc(w)}"><code>${esc(w)}</code></button>`}</td>${places.map(p => cell(w, p)).join("")}</tr>`).join("")}</tbody></table>`;
    },

    wire(b) {
        const box = $("outcome"), again = () => Outcome.draw(true), m = Lab.about.metrics[Outcome.metric];
        box.querySelectorAll("[name=measure]").forEach(r => r.onchange = () => { Outcome.metric = r.value; again(); });
        box.querySelectorAll("[name=place]").forEach(r => r.onchange = () => { this.where = r.value; again(); });
        if ($("at")) $("at").onchange = e => { this.where = e.target.value; again(); };
        if ($("every")) $("every").onclick = () => { this.every = !this.every; again(); };
        if ($("reference")) $("reference").onchange = e => Outcome.refer(e.target.value);
        if ($("explain")) $("explain").onclick = () => { Why.scheduler = this.focus; Why.scenario = this.where === "all" ? "" : this.where; Outcome.explained = null; Outcome.explain(b); Tabs.show("why"); $("tabs").scrollIntoView({ behavior: this.calm() ? "auto" : "smooth" }); };
        if ($("doubt")) $("doubt").onclick = () => { Tabs.show("hold"); $("tabs").scrollIntoView({ behavior: this.calm() ? "auto" : "smooth" }); };
        box.onclick = e => {
            const t = e.target.closest("[data-look],[data-cell],[data-place],[data-focus],[data-trial]"); if (!t) return; const d = t.dataset; Tip.hide();
            if (d.look) { const [scenario, w] = JSON.parse(d.look); return Match.go({ scenario, who: [b.reference, w] }); }
            if (d.trial) return this.watch(b, this.focus, Number(d.trial));
            if (d.cell) { [this.where, this.focus] = JSON.parse(d.cell); this.picked = true; } else if (d.place) this.where = d.place; else { this.focus = d.focus; this.picked = true; }
            again();
        };
        const cards = box.querySelector(".measures");
        cards.onpointermove = e => { const l = e.target.closest("label"), k = l && l.querySelector("input").value, r = k && this.rivals(b, k).find(x => x.scheduler === this.focus); Tip.show(e, r ? `${esc(Lab.about.metrics[k].label)}<br>${this.told(b, r, Lab.about.metrics[k])}` : ""); }; cards.onpointerleave = () => Tip.hide();
        const table = $("by-place");
        if (table) { table.onpointermove = e => { const c = e.target.closest("[data-cell]"); if (!c) return Tip.hide(); const [p, w] = JSON.parse(c.dataset.cell); Tip.show(e, this.told(b, this.rows(b, Outcome.metric, p).find(r => r.scheduler === w), m, p)); }; table.onpointerleave = () => Tip.hide(); }
    },
    calm: () => matchMedia("(prefers-reduced-motion: reduce)").matches,
    watch(b, who, k) { Match.go({ ...(this.where === "all" ? {} : { scenario: this.where }), seed: b.seeds[k], who: [b.reference, who] }); },
    told(b, r, m, where) {
        return `<b>${esc(r.scheduler)}</b>${where ? `, ${esc(this.placed(b, where))}` : ""}<br>${Outcome.change(r, m.kind, true)}${m.kind !== "ratio" && m.unit ? ` ${esc(m.unit)}` : ""} from ${esc(b.reference)}${r.change_low == null ? "" : `<br>95% interval ${Outcome.change({ change: r.change_low }, m.kind, true)} to ${Outcome.change({ change: r.change_high }, m.kind, true)}`}<br>lower in ${this.won(r)} of ${r.each.length} trial${r.each.length === 1 ? "" : "s"}${r.clear ? "" : "<br>not clear"}`;
    },

    /* Everybody's change on one scale, with the trials above the interval. The reference is the line at zero. */
    draw(box, b, glide) {
        const k = Outcome.metric, m = Lab.about.metrics[k], rows = this.rivals(b, k), own = this.rows(b, k).find(r => r.scheduler === b.reference), ratio = m.kind === "ratio";
        if (!rows.length) { box.innerHTML = own && own.mean != null ? `<p class="alone"><b>${this.mean(own, m)}</b> <code>${esc(b.reference)}</code></p>` : ""; return; }
        const W = Math.max(300, box.clientWidth), narrow = W < 640, n = rows[0].each.length, tight = rows.length > 9, R = n > 60 ? 2.2 : 3, H = narrow ? 70 : tight ? 42 : 56, head = 26, first = head + (narrow ? 22 : 30), longest = Math.max(b.reference.length, ...rows.map(r => r.scheduler.length));
        const name = narrow ? 0 : Math.min(W * 0.3, longest * 7.4 + 34), value = narrow ? 12 : 128, wins = W > 820 ? 104 : 0, s = this.scale(rows, m.kind, true), left = name + 8, right = W - value - wins - 18, x = v => left + s.at(v) * (right - left), x0 = x(0), base = first + rows.length * H;
        const label = t => ratio ? `${t > 0 ? "+" : t < 0 ? "−" : ""}${Math.abs(t * 100)}%` : num(t, Math.abs(t) % 1 > 0.001 ? 1 : 0).replace("-", "−"), marks = [], zero = `${b.reference}${own && own.mean != null ? `: ${this.mean(own, m)}` : ""}`;
        let last = -1e9; (ratio ? [-0.95, -0.9, -0.75, -0.5, -0.25, 0, 0.5, 1, 3, 7] : ticks(s.lo, s.hi)).filter(s.holds).forEach(t => { if (x(t) - last > 46 || t === 0) { if (t === 0 && x0 - last <= 46) marks.pop(); marks.push(t); last = x(t); } });
        const short = w => { const most = Math.floor((narrow ? W * 0.62 : name - 14) / 7.4); return w.length > most ? w.slice(0, most - 1) + "…" : w; }, dots = new Map();
        const row = (r, i) => {
            const mid = narrow ? H / 2 + 10 : H / 2 + 2, c = this.tone(r), put = [], spots = r.each.map((v, t) => [v, t]).sort((p, q) => p[0] - q[0]).map(([v, t]) => {
                const at = x(v); let up = 0; while (up < (tight ? 2 : 3) && put.some(q => q[1] === up && Math.abs(q[0] - at) < 2 * R + 1)) up++; put.push([at, up]); return { t, v, x: at, y: mid - 8 - up * (2 * R + 0.6) };
            }), mark = mid + 5; dots.set(r.scheduler, spots.map(p => ({ ...p, y: first + i * H + p.y })));
            const key = esc(r.scheduler), says = `<text x="${W - 10}" y="${narrow ? 16 : mid + 1}" text-anchor="end" style="font-size:${narrow ? 14 : 15}px;font-weight:${r.clear ? 700 : 500}">${Outcome.change(r, m.kind, true)}</text>`;
            return `<g class="row" data-k="row ${key}" style="transform:translate(0px,${first + i * H}px)"><text class="mono" x="${narrow ? 2 : 10}" y="${narrow ? 16 : mid + (r.mean == null ? 4 : -2)}" style="font:12px ui-monospace,Menlo,monospace;${r.scheduler === this.focus ? "font-weight:700" : ""}">${esc(short(r.scheduler))}</text>
                ${r.mean == null || narrow ? "" : `<text class="soft" x="10" y="${mid + 13}" style="font-size:11.5px">${esc(this.mean(r, m))}</text>`}
                ${spots.map(p => `<circle class="trial" data-t="${p.t}" data-k="${key} ${p.t}" r="${R}" style="transform:translate(${p.x.toFixed(1)}px,${p.y.toFixed(1)}px)" ${s.holds(p.v) ? `fill="${c}" fill-opacity=".55"` : `fill="none" stroke="${c}" stroke-opacity=".7"`}/>`).join("")}
                ${r.change_low == null ? "" : `<rect data-k="span ${key}" style="transform:translate(${x(r.change_low).toFixed(1)}px,${mark - 3}px);width:${Math.max(2, x(r.change_high) - x(r.change_low)).toFixed(1)}px" width="${Math.max(2, x(r.change_high) - x(r.change_low)).toFixed(1)}" height="6" rx="3" fill="${c}" fill-opacity=".32"/>`}
                <circle data-k="mean ${key}" style="transform:translate(${x(r.change).toFixed(1)}px,${mark}px)" r="6" fill="${r.clear ? c : "var(--surface)"}" stroke="${r.clear ? "var(--surface)" : c}" stroke-width="2"/>
                ${says}${narrow || r.change_low == null ? "" : `<text class="soft" x="${W - 10}" y="${mid + 16}" text-anchor="end" style="font-size:11.5px">${Outcome.change({ change: r.change_low }, m.kind, true)} to ${Outcome.change({ change: r.change_high }, m.kind, true)}</text>`}
                ${!wins ? "" : `<text x="${W - value - 12}" y="${mid + 4}" text-anchor="end">${this.won(r)} <tspan class="soft">of ${r.each.length}</tspan></text>`}</g>`;
        };
        box.innerHTML = `<svg width="${W}" height="${base + 24}" tabindex="0" id="change-svg" role="img" aria-label="${esc(`${m.label}: change from ${b.reference}. ${rows.map(r => `${r.scheduler} ${Outcome.change(r, m.kind)}`).join("; ")}. Up and down choose a scheduler, left and right one of its trials, Enter plays it.`)}">
            ${rows.map((r, i) => `<rect class="band${r.scheduler === this.focus ? " on" : ""}" data-k="band ${esc(r.scheduler)}" x="0" width="${W}" height="${H - 4}" rx="7" style="transform:translate(0px,${first + i * H + 2}px)" fill="${r.scheduler === this.focus ? "var(--accent-soft)" : "transparent"}"/>`).join("")}
            <rect x="${left}" y="${head - 8}" width="${Math.max(0, x0 - left)}" height="${base - head + 8}" fill="var(--c1)" fill-opacity=".045"/><rect x="${x0}" y="${head - 8}" width="${Math.max(0, right - x0)}" height="${base - head + 8}" fill="var(--c2)" fill-opacity=".045"/>
            ${marks.map(t => `<line x1="${x(t)}" x2="${x(t)}" y1="${head - 8}" y2="${base}" stroke="${t === 0 ? "var(--soft)" : "var(--line)"}" ${t === 0 ? 'stroke-width="1.5"' : ""}/><text class="soft" x="${x(t)}" y="${base + 17}" text-anchor="middle">${t === 0 ? "0" : label(t)}</text>`).join("")}
            ${x0 - left > 70 ? `<text class="soft" x="${x0 - 8}" y="${head + 6}" text-anchor="end">← lower is better</text>` : ""}${right - x0 > 60 ? `<text class="soft" x="${x0 + 8}" y="${head + 6}">higher →</text>` : ""}
            ${narrow ? "" : `<text class="soft" x="${W - 10}" y="${head - 13}" text-anchor="end">average change</text>`}<text x="${Math.min(x0, W - (narrow ? 12 : value + wins + 40) - 4 * zero.length)}" y="${head - 13}" text-anchor="middle" style="font:12px ui-monospace,Menlo,monospace">${esc(zero)}</text>${wins ? `<text class="soft" x="${W - value - 12}" y="${head - 13}" text-anchor="end">trials it won</text>` : ""}
            <path class="link" fill="none" stroke="var(--ink)" stroke-opacity=".45" stroke-width="1.5"/>${rows.map(row).join("")}</svg>`;
        this.now = { b, m, rows, dots, first, H, trial: null, svg: box.firstElementChild }; if (glide) { Glide.to(box, this.was); this.was = null; }
        $("beyond").hidden = rows.every(r => r.each.every(s.holds)); this.touch(box);
    },
    places_now() { this.was = Glide.from($("forest")); },
    /* One trial in every row, joined by a line: a hard draw is hard for everybody, or is it? */
    mark(t) {
        const g = this.now; if (!g || g.trial === t) return; g.trial = t; g.svg.classList.toggle("linked", t != null); g.svg.querySelectorAll(".trial.on").forEach(c => c.classList.remove("on"));
        if (t != null) g.svg.querySelectorAll(`.trial[data-t="${t}"]`).forEach(c => c.classList.add("on"));
        const at = t == null ? [] : g.rows.map(r => g.dots.get(r.scheduler).find(p => p.t === t)).filter(Boolean); g.svg.querySelector(".link").setAttribute("d", at.map((p, i) => `${i ? "L" : "M"}${p.x.toFixed(1)},${p.y.toFixed(1)}`).join(""));
    },
    trial(t, who) {
        const { b, m, rows } = this.now, f = r => Outcome.change({ change: r.each[t] }, m.kind, true), by = rows.filter(r => r.each[t] != null).sort((p, q) => p.each[t] - q.each[t]), show = by.length < 9 ? by : by.filter((r, i) => i < 7 || r.scheduler === who);
        return `<b>Trial ${t + 1}</b>, change from ${esc(b.reference)}<table class="tiny">${show.map(r => `<tr ${r.scheduler === who ? `class="on"` : ""}><td>${esc(r.scheduler)}</td><td>${f(r)}</td></tr>`).join("")}</table>${by.length > show.length ? `<span class="small">${by.length - show.length} more. </span>` : ""}<span class="small">Click to watch it</span>`;
    },
    touch(box) {
        const svg = this.now.svg, spot = e => {
            const { rows, first, H, dots } = this.now, f = svg.getBoundingClientRect(), zoom = svg.clientWidth ? svg.width.baseVal.value / f.width : 1, px = (e.clientX - f.left) * zoom, py = (e.clientY - f.top) * zoom, i = Math.floor((py - first) / H), r = rows[i]; if (!r || px < 0) return {};
            let best = null, near = 13; for (const p of dots.get(r.scheduler)) { const d = Math.hypot(p.x - px, (p.y - py) * 0.8); if (d < near) { near = d; best = p; } } return { r, p: best };
        };
        const light = r => svg.querySelectorAll(".band").forEach((x, i) => x.classList.toggle("near", !!r && this.now.rows[i] === r));
        svg.onpointermove = e => { const { r, p } = spot(e); light(r); this.mark(p ? p.t : null); svg.style.cursor = r ? "pointer" : ""; Tip.show(e, p ? this.trial(p.t, r.scheduler) : r ? this.told(this.now.b, r, this.now.m) : ""); };
        svg.onpointerleave = () => { light(null); this.mark(null); Tip.hide(); };
        svg.onclick = e => { const { r, p } = spot(e); if (!r) return; e.stopPropagation(); Tip.hide(); if (p) return this.watch(this.now.b, r.scheduler, p.t); this.focus = r.scheduler; this.picked = true; Outcome.draw(true); };
        svg.onkeydown = e => {
            const { b, rows } = this.now, i = rows.findIndex(r => r.scheduler === this.focus), to = { ArrowDown: 1, ArrowUp: -1 }[e.key], side = { ArrowRight: 1, ArrowLeft: -1 }[e.key];
            if (to) { const r = rows[i + to]; e.preventDefault(); if (r) { this.focus = r.scheduler; this.picked = true; Outcome.draw(true); } }
            else if (side) { e.preventDefault(); const row = this.now.dots.get(this.focus), k = row.findIndex(p => p.t === this.now.trial), p = row[k < 0 ? (side > 0 ? 0 : row.length - 1) : Math.min(row.length - 1, Math.max(0, k + side))]; if (!p) return; this.mark(p.t); const f = svg.getBoundingClientRect(); Tip.show({ clientX: f.left + p.x, clientY: f.top + p.y }, this.trial(p.t, this.focus)); }
            else if (e.key === "Enter" && this.now.trial != null) { e.preventDefault(); Tip.hide(); this.watch(b, this.focus, this.now.trial); }
            else if (e.key === "Escape") { this.mark(null); Tip.hide(); }
        };
        svg.onblur = () => { this.mark(null); Tip.hide(); };
    },
};
