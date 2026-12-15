/* CQLab: setting up an experiment. First the machine, then what happens on it, who schedules,
   and how much evidence. */
"use strict";

const Setup = {
    machine: "mini", layout: "", picked: new Set(["network_heavy", "slow_nodes"]), strength: { load: 100, network: 100, files: 100, vary_run: 0, vary_network: 0, vary_power: 0 }, who: ["fcfs", "sjf", "least_area @ group_aware"],
    last: "network_heavy", facts: new Map(), correction: 1,
    /* Several scenarios apart from each other, or all at once; then `mix` is what happens, and of those that contradict
       each other `side` is the one its switch stands on. */
    numbers: {}, plain: new Map(),          // "mini/burst" -> { campaign: 12 }, and what the server says it is made of
    mode: "apart", mix: new Set(["network_heavy", "slow_nodes"]), side: {}, unit: "%",
    /* key: [what it is called, lowest and highest on the slider, what weaker and stronger mean] */
    STRENGTH: { load: ["Work offered", 50, 150], network: ["Network traffic", 25, 400], files: ["File traffic", 25, 400] },
    /* How much jobs of one program differ from each other: none is as the scenario has it. */
    VARY: { vary_run: ["Run time", 0, 100], vary_network: ["Network time", 0, 100], vary_power: ["Power", 0, 100] },
    nothing: k => k.startsWith("vary_") ? 0 : 100,

    init(about) {
        this.about = about; this.correction = Number(localStorage.getItem("cqlab-pace")) || 1;
        const row = (k, [label, lo, hi], at) => `<div class="strength" data-strength="${k}" title="${esc(about.strength[k].about)}"><label for="s-${k}">${label}</label><input id="s-${k}" type="range" min="${at(lo)}" max="${at(hi)}" step="any"><span><input type="number" min="${100 * about.strength[k].low}" max="${100 * about.strength[k].high}" step="any" aria-label="${label}, in percent"> %</span></div>`;
        $("s-strength").innerHTML = Object.entries(this.STRENGTH).map(([k, v]) => row(k, v, Math.log)).join("");
        $("s-vary").innerHTML = Object.entries(this.VARY).map(([k, v]) => row(k, v, x => x)).join("");
        document.querySelectorAll("[data-strength]").forEach(row => {
            const k = row.dataset.strength, [slide, box] = row.querySelectorAll("input"), usual = this.nothing(k);
            slide.oninput = () => { const v = usual ? Math.exp(Number(slide.value)) : Number(slide.value), near = usual && Math.abs(v - 100) < 4 ? 100 : 5 * Math.round(v / 5); this.setStrength(k, near); };
            box.onchange = () => this.setStrength(k, box.value === "" ? usual : Number(box.value));
        });
        $("s-machines").onchange = e => this.choose(e.target.value);
        $("s-layout").onchange = e => { this.layout = e.target.value; this.layouts(); this.drawNumbers(); this.meaning(); Upgrade.touch(); this.cost(); };
        $("s-scenarios").onchange = e => { e.target.checked ? this.picked.add(e.target.value) : this.picked.delete(e.target.value); this.last = e.target.checked || !this.picked.size ? e.target.value : [...this.picked].pop(); this.scenarios(); };
        $("s-scenarios").onclick = e => { const b = e.target.closest("[data-pick]"); if (!b) return; this.picked = new Set(b.dataset.pick === "all" ? this.here().scenarios.map(s => s.short) : []); this.scenarios(); };
        $("s-scenarios").onpointerover = e => { const l = e.target.closest("label"); if (l) this.say(l.querySelector("input").value); };
        $("s-scenarios").onpointerleave = () => this.say();
        $("s-mode").onchange = e => { this.mode = e.target.value; this.scenarios(); };
        $("s-mix").onchange = e => {
            const { mix, side } = e.target.dataset;
            if (side) { this.mix.delete(this.side[side]); this.side[side] = e.target.value; this.mix.add(e.target.value); }          // turning the switch also turns it on
            else e.target.checked ? this.mix.add(this.side[mix] || mix) : this.mix.delete(this.side[mix] || mix);
            this.scenarios();
        };
        $("s-mix").onpointerover = e => { const l = e.target.closest("[data-about]"); if (l) this.say(l.dataset.about); };
        $("s-mix").onpointerleave = () => this.say();
        $("warmup").oninput = () => { $("warmup-n").value = $("warmup").value; this.cost(); };
        $("warmup-n").oninput = () => { $("warmup").value = $("warmup-n").value; this.cost(); };
        document.querySelectorAll("[name=w-unit]").forEach(r => r.onchange = () => { const jobs = this.warm(); this.setWarm(r.value === "jobs" ? jobs : Number((100 * jobs / this.kind().nodes).toPrecision(3)), r.value); this.cost(); });
        document.querySelectorAll("[name=s-seed]").forEach(r => r.onchange = () => this.cost());
        ["trials", "jobs", "backfill", "seed", "go-on", "settle", "resend"].forEach(id => $(id).oninput = () => this.cost());
        $("react").oninput = () => this.setReact($("react").value); $("react-n").onchange = () => this.setReact($("react-n").value); this.setReact(0);
        $("s-advanced").ontoggle = e => { if (e.target === $("s-advanced")) this.drawNumbers(); };
        $("a-which").onchange = e => { this.which = this.last = e.target.value; this.drawNumbers(); this.say(); this.meaning(); };
        $("a-numbers").onchange = e => { if (e.target.dataset.number) this.setNumber(e.target); };
        $("a-reset").onclick = () => { delete this.numbers[this.keyOf(this.edited())]; this.drawNumbers(); this.meaning(); this.cost(); };
        $("s-open").onclick = () => this.fold(false);
        Object.entries(about.contrary).forEach(([k, all]) => { this.side[k] = all[0]; });
        this.schedulers(); Upgrade.init(about); this.machines(); this.drawWho(); this.choose(this.machine);
        $("setup").onsubmit = e => { e.preventDefault(); Lab.run(); };
    },

    // ── The machine ────────────────────────────────────────────────────────

    machines() {
        const all = this.about.machines.filter(m => m.scenarios.length);
        if (!all.some(m => m.name === this.machine)) this.machine = "mini";
        const groups = [["Invented", all.filter(m => m.invented)], ["Modelled on real ones", all.filter(m => !m.invented && m.name !== "mine")], ["", all.filter(m => m.name === "mine")]];
        $("s-machines").innerHTML = groups.filter(([, ms]) => ms.length).map(([head, ms]) => `<div class="chips">${head ? `<span class="chip-head">${head}</span>` : ""}${ms.map(m => `<label title="${esc(m.title)}"><input type="radio" name="machine" value="${m.name}" ${m.name === this.machine ? "checked" : ""}><b>${m.name === "mine" ? "Your own" : esc(m.name)}</b>${m.nodes ? ` ${m.nodes.toLocaleString()} nodes` : ` ${m.scenarios.length} scenario${m.scenarios.length > 1 ? "s" : ""}`}</label>`).join("")}</div>`).join("");
    },
    /* A machine that is nobody's has the network you give it. Its jobs stay the same, so layouts can be compared. */
    layouts() {
        const all = this.here().layouts || [], box = $("s-layout"); box.hidden = !all.length; if (!all.some(l => l.name === this.layout)) this.layout = "";
        box.innerHTML = !all.length ? "" : `<span class="chip-head">Network layout</span>${all.map(l => `<label title="${esc(l.say)}"><input type="radio" name="layout" value="${l.name}" ${l.name === this.layout ? "checked" : ""}>${this.sketch(l.name || (this.machine === "mini" ? "" : "dragonfly"))}<span>${esc(l.label)}</span></label>`).join("")}`;
        const m = this.here(); $("machine-say").textContent = m.name === "mine" ? "" : all.length ? all.find(l => l.name === this.layout).say : m.wires ? m.wires.say : "";
    },
    /* A few lines that show how its groups are joined. */
    sketch(layout) {
        const ring = n => Array.from({ length: n }, (_, i) => [20 + 14 * Math.sin(2 * Math.PI * i / n), 17 - 13 * Math.cos(2 * Math.PI * i / n)]), line = ([a, b], [c, d], thin) => `<path d="M${a.toFixed(1)} ${b.toFixed(1)}L${c.toFixed(1)} ${d.toFixed(1)}"${thin ? ' stroke-width=".8"' : ""}/>`, dots = ps => ps.map(([x, y]) => `<circle cx="${x.toFixed(1)}" cy="${y.toFixed(1)}" r="2.6"/>`).join("");
        let ps = [], lines = "";
        if (layout === "dragonfly") { ps = ring(6); ps.forEach((p, i) => ps.slice(i + 1).forEach(q => { lines += line(p, q, true); })); }
        else if (layout === "fat_tree" || layout === "thin_tree") { ps = [5, 15, 25, 35].map(x => [x, 29]); const top = layout === "fat_tree" ? [10, 20, 30] : [20]; ps.forEach(p => top.forEach(x => { lines += line(p, [x, 6], layout === "fat_tree"); })); ps = [...ps, ...top.map(x => [x, 6])]; }
        else if (layout === "torus") { for (const y of [6, 17, 28]) for (const x of [9, 20, 31]) ps.push([x, y]); [6, 17, 28].forEach(y => { lines += line([2, y], [38, y]); }); [9, 20, 31].forEach(x => { lines += line([x, 0], [x, 34]); }); }
        else if (layout === "hypercube") { ps = [[6, 12], [24, 12], [6, 30], [24, 30], [15, 4], [33, 4], [15, 22], [33, 22]]; [[0, 1], [2, 3], [0, 2], [1, 3], [4, 5], [6, 7], [4, 6], [5, 7], [0, 4], [1, 5], [2, 6], [3, 7]].forEach(([a, b]) => { lines += line(ps[a], ps[b]); }); }
        else { ps = ring(6); ps.forEach(p => { lines += line(p, [20, 17]); }); }
        return `<svg viewBox="0 0 40 34" width="40" height="34" aria-hidden="true"><g stroke="currentColor" fill="none" stroke-width="1.2" opacity=".55">${lines}</g><g fill="currentColor">${dots(ps)}</g></svg>`;
    },
    /* "mini", or "mini-torus" */
    full() { return this.layout ? `${this.machine}-${this.layout}` : this.machine; },
    here() { return this.about.machines.find(m => m.name === this.machine); },
    scenario(short) { return this.here().scenarios.find(s => s.short === short); },
    /* Of what the picked scenarios run on; one's own may each have another machine. */
    kind() { const m = this.here(); return m.name === "mine" ? this.scenario([...this.picked][0]) || m.scenarios[0] : m; },
    choose(name) {
        const [base, layout] = name.split("-"); if (layout || base !== this.machine) this.layout = layout || "";
        this.machine = base; const m = this.here(), all = m.scenarios.map(s => s.short);
        this.picked = new Set([...this.picked].filter(s => all.includes(s))); if (!this.picked.size) this.picked.add(all[0]);
        if (!this.picked.has(this.last)) this.last = [...this.picked][0];
        this.suit(); this.machines(); this.layouts(); this.scenarios();
    },
    /* Back to the lengths that suit the machine. */
    suit() { const k = this.kind(); this.setWarm(this.unit === "%" ? k.warmup : Math.round(k.warmup / 100 * k.nodes)); $("jobs").value = k.jobs; },
    /* The warm-up is a share of the nodes or a number of jobs, as the user likes. */
    setWarm(v, unit) {
        if (unit) this.unit = unit; const k = this.kind(), pct = this.unit === "%", most = pct ? Math.max(400, 2 * k.warmup) : Math.max(1000, 10 * Math.ceil(0.4 * k.nodes), 10 * Math.ceil(0.2 * k.warmup / 100 * k.nodes));
        document.querySelector(`[name=w-unit][value="${this.unit}"]`).checked = true; $("warmup-unit").textContent = pct ? "%" : "jobs";
        const s = $("warmup"); s.max = most; s.step = pct ? 5 : Math.max(1, Math.round(most / 200)); s.value = v; $("warmup-n").value = v;
    },
    /* In jobs, whatever the unit. */
    warm() { const v = Number($("warmup-n").value) || 0; return this.unit === "%" ? Math.round(v / 100 * this.kind().nodes) : Math.round(v); },

    // ── The scenarios ──────────────────────────────────────────────────────

    combining() { return this.mode === "together" && this.machine !== "mine"; },
    /* What happens at once, in the order the scenarios are listed in. */
    together() { return this.here().scenarios.map(s => s.short).filter(s => this.mix.has(s)); },
    drawMix() {
        const here = new Set(this.here().scenarios.map(s => s.short)), rivals = Object.entries(this.about.contrary), taken = new Set([...rivals.flatMap(([, all]) => all), ...this.about.alone]);
        rivals.forEach(([k, all]) => { const on = all.filter(s => this.mix.has(s)); if (on.length) this.side[k] = on[0]; on.slice(1).forEach(s => this.mix.delete(s)); });
        const row = (key, on, what, label) => `<div class="one ${on ? "on" : ""}"><input type="checkbox" data-mix="${esc(key)}" ${on ? "checked" : ""} aria-label="${esc(label)}">${what}</div>`;
        $("s-mix").innerHTML = `<p class="small">Everything you tick happens in the same matches. Two that contradict each other share a switch: one or the other.</p><div class="rivals">`
            + rivals.map(([k, all]) => row(k, this.mix.has(this.side[k]), `<span class="switch tiny" role="radiogroup" aria-label="${esc(k)}">${all.map(s => `<label data-about="${s}"><input type="radio" name="mix-${esc(k)}" data-side="${esc(k)}" value="${s}" ${this.side[k] === s ? "checked" : ""}> ${esc(Title(s))}</label>`).join("")}</span>`, `${k}: ${title(this.side[k])}`)).join("")
            + `</div><div class="free">${[...here].filter(s => !taken.has(s)).map(s => `<label class="one ${this.mix.has(s) ? "on" : ""}" data-about="${s}"><input type="checkbox" data-mix="${s}" ${this.mix.has(s) ? "checked" : ""}> ${esc(Title(s))}</label>`).join("")}</div>`;
    },
    scenarios() {
        const both = this.combining(); $("s-mode").hidden = this.machine === "mine"; document.querySelector(`[name=s-mode][value=${this.mode}]`).checked = true; $("s-scenarios").hidden = both; $("s-mix").hidden = !both;
        if (both) this.drawMix();
        $("s-scenarios").innerHTML = this.here().scenarios.map(s => `<label><input type="checkbox" value="${esc(s.short)}" ${this.picked.has(s.short) ? "checked" : ""}>${esc(Title(s.short))}</label>`).join("") + `<span class="pickers"><button type="button" class="link" data-pick="all">all</button><button type="button" class="link" data-pick="none">none</button></span>`;
        const count = both ? this.together().length : this.picked.size; $("picked-count").textContent = !count ? "" : both ? `${count} at once` : `${count} chosen`;
        if (this.machine === "mine") this.suit();
        this.say(); this.drawStrength(); this.drawNumbers(); this.meaning(); Upgrade.touch(); this.cost();
    },
    say(short) {
        const all = this.together(); if (!short && this.combining()) { $("s-about").textContent = all.length > 1 ? "One kind of match, with all of it at once. Where several bring their own kinds of job, these are mixed in equal parts." : all.length ? "Tick another one to combine it with." : "Nothing ticked: an ordinary day, the baseline."; return; }
        const s = this.scenario(short || this.last); $("s-about").textContent = s ? `${Title(s.short)}: ${s.about}` : "";
    },
    setStrength(k, v) {
        const { low, high } = this.about.strength[k]; this.strength[k] = Math.min(100 * high, Math.max(100 * low, Math.round(10 * v) / 10)); this.drawStrength(); this.cost();
        clearTimeout(this.wait); this.wait = setTimeout(() => this.meaning(), 250);
    },
    drawStrength() {
        document.querySelectorAll("[data-strength]").forEach(row => {
            const k = row.dataset.strength, [slide, box] = row.querySelectorAll("input"), fixed = k === "load" && !this.combining() && [...this.picked].every(s => (this.scenario(s) || {}).recorded);
            slide.value = this.nothing(k) ? Math.log(this.strength[k]) : this.strength[k]; box.value = this.strength[k]; row.classList.toggle("changed", this.strength[k] !== this.nothing(k) && !fixed); slide.disabled = box.disabled = fixed;
        });
    },
    /* "giant/network_heavy (network=150%)" */
    name(short) {
        const s = this.scenario(short) || { name: `${this.machine}/${short}` }, place = this.layout && this.machine !== "mine" ? s.name.replace(/^[^/]+/, this.full()) : s.name, parts = Object.keys(this.about.strength).filter(k => this.strength[k] !== this.nothing(k) && !(k === "load" && s.recorded)).map(k => `${k}=${this.strength[k]}%`);
        const own = this.numbers[this.keyOf(short)] || {}; Object.keys(this.about.numbers).forEach(k => { if (k in own) parts.push(`${k}=${+own[k].toPrecision(6)}`); });
        return place + (parts.length ? ` (${parts.join(" ")})` : "");
    },
    /* Numbers belong to a scenario; in a combination to whatever is ticked. */
    keyOf(short) { return this.combining() ? `${this.machine}/+` : `${this.machine}/${short}`; },
    /* The scenario whose numbers are shown. */
    edited() { return this.combining() ? this.together().join("+") || "baseline" : this.picked.has(this.which) ? this.which : this.picked.has(this.last) ? this.last : [...this.picked][0]; },
    async drawNumbers() {
        if (!$("s-advanced").open) return this.countNumbers();
        const short = this.edited(), box = $("a-numbers"), all = this.here().scenarios.filter(s => this.picked.has(s.short)), one = this.combining() || all.length < 2;
        $("a-which").hidden = one; $("a-which").innerHTML = one ? "" : all.map(s => `<label><input type="radio" name="a-which" value="${esc(s.short)}" ${s.short === short ? "checked" : ""}>${esc(Title(s.short))}</label>`).join("");
        if (!short) { box.innerHTML = ""; return this.countNumbers(); }
        const name = `${this.full()}/${short}`;
        if (!this.plain.has(name)) { try { this.plain.set(name, await ask(`/api/numbers?scenario=${encodeURIComponent(name)}`)); } catch (e) { box.innerHTML = `<p class="small">${esc(e.message)}</p>`; return; } if (this.edited() !== short || `${this.full()}/${short}` !== name) return; }
        const { numbers, sets } = this.plain.get(name), own = this.numbers[this.keyOf(short)] || {}, was = k => box.querySelector(`details[data-part=${k}]`), open = !!was("rest") && was("rest").open, kinds = Object.keys(this.about.mix).filter(a => a in numbers), special = kinds.some(a => sets.includes(a));
        const row = ([k, l, u, f]) => { const key = k === "load" ? "offered" : k, c = this.about.numbers[key]; if (!c || !(key in numbers)) return ""; const v = key in own ? own[key] : numbers[key];
            return `<label class="knob" title="${esc(c.about)}"><span>${l}</span><input type="number" step="any" min="${+(c.low * f).toPrecision(6)}" max="${+(c.high * f).toPrecision(6)}" value="${+(v * f).toPrecision(5)}" data-number="${key}" data-f="${f}" class="${key in own ? "changed" : ""}"><span>${u}</span></label>`; };
        const its = r => sets.includes(r[0] === "load" ? "offered" : r[0]), rows = KNOBS.flatMap(([, r]) => r), rest = KNOBS.map(([title, r]) => [title, r.filter(x => !its(x)).map(row).join("")]).filter(x => x[1]);
        const its_own = rows.filter(its).map(row).join(""), mix = !kinds.length ? "" : `<details data-part="mix" ${box.dataset.of === name && was("mix") ? was("mix").open ? "open" : "" : special || kinds.some(a => a in own) ? "open" : ""}><summary>Applications</summary><p class="small">What kind of programs the users have. The weights count beside each other.</p>${kinds.map(a => `<label class="knob" title="${esc(this.about.numbers[a].about)}"><span>${APP_NAMES[a]}</span><input type="number" step="any" min="0" value="${+(a in own ? own[a] : numbers[a]).toPrecision(5)}" data-number="${a}" data-f="1" class="${a in own ? "changed" : ""}"><span data-share="${a}"></span></label>`).join("")}</details>`;
        box.innerHTML = (its_own ? its_own : special ? "" : `<p class="small">${this.machine === "mine" ? "Yours" : "This one"} has nothing special: every number is that of an ordinary day.</p>`) + mix + `<details data-part="rest" ${open || !sets.length ? "open" : ""}><summary>All other numbers</summary>${rest.map(([title, r]) => `<h4>${title}</h4>${r}`).join("")}</details>`;
        box.dataset.of = name; this.shares(); this.countNumbers();
    },
    /* What the weights come to: the share of the users' programs that is of each kind. */
    shares() {
        const all = [...document.querySelectorAll("#a-numbers [data-share]")], weight = s => Number(document.querySelector(`#a-numbers [data-number=${s.dataset.share}]`).value) || 0, sum = all.reduce((x, s) => x + weight(s), 0);
        all.forEach(s => { s.textContent = sum > 0 ? `${num(100 * weight(s) / sum, 0)}% of programs` : ""; });
    },
    countNumbers() {
        const n = (this.combining() ? [""] : [...this.picked]).reduce((k, s) => k + Object.keys(this.numbers[this.keyOf(s)] || {}).length, 0), here = this.edited();
        $("a-count").textContent = n ? `${n} set` : "optional"; $("a-reset-line").hidden = !here || !Object.keys(this.numbers[this.keyOf(here)] || {}).length;
    },
    setNumber(input) {
        if (!this.plain.has(`${this.full()}/${this.edited()}`)) return this.drawNumbers();      // another machine or network, whose own values are still on their way
        const short = this.edited(), key = input.dataset.number, f = Number(input.dataset.f), own = this.numbers[this.keyOf(short)] = this.numbers[this.keyOf(short)] || {}, usual = this.plain.get(`${this.full()}/${short}`).numbers[key], { low, high } = this.about.numbers[key];
        const v = Math.min(high, Math.max(low, Number(input.value) / f)), same = input.value.trim() === "" || !Number.isFinite(v) || +(v * f).toPrecision(5) === +(usual * f).toPrecision(5);
        if (same) delete own[key]; else own[key] = +v.toPrecision(6);
        input.value = +((same ? usual : own[key]) * f).toPrecision(5); input.classList.toggle("changed", !same); this.shares(); this.last = this.combining() ? this.last : short; this.countNumbers(); this.meaning(); this.cost();
    },
    names() { return this.combining() ? [this.name(this.together().join("+") || "baseline")] : this.here().scenarios.filter(s => this.picked.has(s.short)).map(s => this.name(s.short)); },
    /* The one that the grey box is about. */
    shown() { return this.combining() ? this.names()[0] : this.scenario(this.last) ? this.name(this.last) : ""; },

    /* What the scenario comes to on this machine. */
    async meaning() {
        const name = this.shown(), box = $("s-facts"); if (!name) return;
        if (!this.facts.has(name)) {
            box.classList.add("dim");
            try { this.facts.set(name, await ask(`/api/facts?scenario=${encodeURIComponent(name)}`)); } catch (e) { if (this.shown() === name) { box.classList.remove("dim"); box.innerHTML = `<p class="small">${esc(e.message)}</p>`; } return; }
            if (this.shown() !== name) return;
        }
        const f = this.facts.get(name), p = x => `${num(100 * x, Math.abs(100 * x) < 9.95 && x ? 1 : 0)}%`, n = x => Number(x.toPrecision(3)).toLocaleString(), mw = x => num(x, x < 1 ? 2 : 1), rows = [
            ["Jobs", `about ${n(f.jobs_a_day)} a day; half want ${f.median_nodes > 1 ? `${f.median_nodes} nodes` : "one node"} or less, the largest ${f.largest_nodes.toLocaleString()}${f.quarter >= 0.0005 ? `; ${num(100 * f.quarter, 1)}% take a quarter of the machine or more` : ""}`], ["Work", `${p(f.load)} of what the nodes could do`],
            name.includes("+") && ["Applications", Object.entries(f.mix).sort((a, b) => b[1] - a[1]).slice(0, 4).map(([k, v]) => `${(APP_NAMES[k] || k).replace(/^[A-Z](?=[a-z])/, c => c.toLowerCase())} ${p(v)}`).join(", ")],
            ["Network", `${n(f.link_gbs)} GB/s out of a group, ${p(f.link_gbs / f.link_inside_gbs)} of what its nodes can send`, f.link_gbs < 0.999 * f.link_usual_gbs || f.link_gbs > 1.001 * f.link_usual_gbs ? `usually ${p(f.link_usual_gbs / f.link_inside_gbs)}` : ""],
            ["Files", `${n(f.files_gbs)} GB/s for everybody`, Math.abs(f.files_gbs / f.files_usual_gbs - 1) > 0.001 ? `usually ${n(f.files_usual_gbs)}` : ""],
            ["Power", `${mw(f.idle_mw)} MW idle, ${mw(f.peak_mw)} at most`, f.cap_mw ? `the site allows ${mw(f.cap_mw)}` : ""],
            f.failure_every_h && ["Failures", `a node every ${hours(3600 * f.failure_every_h)}, back after ${hours(3600 * f.back_after_h)}`, "!"], f.slow_share > 0.011 && ["Slow nodes", `${p(f.slow_share)} of them run at ${p(f.slow_factor)}`, "!"],
            f.coolant_c[1] !== f.coolant_c[0] && ["Coolant", `from ${num(f.coolant_c[0], 0)} to ${num(f.coolant_c[1], 0)} °C`, "!"], f.whole_machine_slows && ["All nodes", "slower in working hours", "!"],
        ].filter(Boolean);
        box.classList.remove("dim");
        box.innerHTML = `<h3>${esc(Title(placeName(name, true)))} on ${f.nodes.toLocaleString()} nodes</h3><dl>${rows.map(([a, b, c]) => `<div><dt>${a}</dt><dd ${c ? 'class="on"' : ""}>${b}${c && c !== "!" ? `; <b>${c}</b>` : ""}</dd></div>`).join("")}</dl>`;
    },

    // ── The schedulers ─────────────────────────────────────────────────────

    schedulers() {
        const a = this.about; this.fillRules();
        $("add-place").innerHTML = a.allocators.map(x => `<option value="${x}">${title(x)}</option>`).join("");
        /* What goes behind a rule's name: where its jobs are put, and what one user may have running. */
        const behind = () => {
            const place = $("add-place").value, jobs = $("limit-jobs").value, share = $("limit-nodes").value, limits = [jobs && `jobs=${jobs}`, share && `nodes=${share}%`].filter(Boolean).join(" ");
            return (place === "first_fit" ? "" : ` @ ${place}`) + (limits ? ` [${limits}]` : "");
        };
        $("add-rule-go").onclick = () => this.add($("add-rule").value + behind());
        const addFormula = async () => {
            const text = $("add-formula").value.trim(); if (!text) return;
            try { await ask("/api/formula", { text }); } catch (e) { return complain($("run-error"), e.message); }
            this.add(text + behind()); $("add-formula").value = "";
        };
        $("add-formula-go").onclick = addFormula;
        $("add-formula").onkeydown = e => { if (e.key === "Enter") { e.preventDefault(); addFormula(); } };
        const names = { ...a.names.job, ...a.names.machine };
        $("names").innerHTML = Object.entries(names).map(([k, v]) => `<dt>${k}</dt><dd>${esc(v)}</dd>`).join("") + `<dt>functions</dt><dd>${a.names.functions.join(", ")}</dd>`;
        $("names").onclick = e => { if (e.target.tagName === "DT" && e.target.textContent !== "functions") { $("add-formula").value += e.target.textContent; $("add-formula").focus(); } };
        $("show-names").onclick = () => { $("names").hidden = !$("names").hidden; };
    },
    fillRules() { $("add-rule").innerHTML = Lab.ruleGroups(s => `<option value="${esc(s.name)}" title="${esc(s.about)}">${esc(s.name)}: ${esc(s.about)}</option>`); },
    add(spec) {
        if (this.who.includes(spec)) return complain($("run-error"), `${spec} is already in the list.`);
        if (this.who.length >= 12) return complain($("run-error"), "Twelve schedulers at most.");
        this.who.push(spec); complain($("run-error"), ""); this.drawWho();
    },
    drawWho() {
        $("who").innerHTML = this.who.map((w, i) => `<li><code>${esc(w)}</code>${i === 0 ? `<span class="ref">reference</span>` : `<button type="button" class="quiet" data-ref="${i}" title="Measure the others against this one">Make reference</button>`}<button type="button" class="quiet" data-drop="${i}" aria-label="Remove ${esc(w)}">✕</button></li>`).join("");
        $("who").onclick = e => {
            const ref = e.target.dataset.ref, drop = e.target.dataset.drop;
            if (ref) this.who.unshift(this.who.splice(Number(ref), 1)[0]);
            if (drop) this.who.splice(Number(drop), 1);
            if (ref || drop) this.drawWho();
        };
        this.cost();
    },

    // ── How much ───────────────────────────────────────────────────────────

    /* Null: a new one every time. */
    seed() { return document.querySelector("[name=s-seed]:checked").value === "fixed" ? Math.min(999999, Math.max(1, Math.round(Number($("seed").value)) || 1)) : null; },
    fixSeed(v) { document.querySelector(`[name=s-seed][value=${v ? "fixed" : "random"}]`).checked = true; if (v) $("seed").value = v; this.cost(); },

    cost() {
        const k = this.kind(), warm = this.warm(), count = Number($("jobs").value) || 0, trials = Number($("trials").value) || 0, up = Upgrade.options().length, places = this.names().length, pct = this.unit === "%", suits = pct ? k.warmup : Math.round(k.warmup / 100 * k.nodes);
        const own = this.machine === "mine" && this.picked.size > 1, share = num(100 * count / k.nodes, 0);
        $("warmup-say").innerHTML = `${pct ? `${warm.toLocaleString()} jobs` : `They`} fill the machine first come, first served, and do not count. ${pct ? "" : `That is ${num(100 * warm / k.nodes, 0)}% of the nodes. `}${Math.abs(Number($("warmup-n").value) - suits) < 0.5 ? "About what this machine needs." : `<button type="button" class="link" id="s-suit">${suits.toLocaleString()}${pct ? "%" : " jobs"} suits this machine</button>`}${own && pct ? " Each of your machines gets the share of its own nodes." : ""}`;
        if ($("s-suit")) $("s-suit").onclick = () => { this.suit(); this.cost(); };
        $("seed").hidden = this.seed() === null; $("seed-say").textContent = this.seed() === null ? "New draws in every run. The seed it got stands with the result, so any run can be repeated." : "The same seed and settings give exactly the same result, every time. Another seed gives other draws.";
        $("jobs-say").textContent = `${share}% of the nodes. ${warm + this.settle() + count > this.about.most.watch ? `Of matches this long, the first ${this.about.most.watch.toLocaleString()} jobs are played back.` : ""}`;
        const settle = this.settle(), on = $("go-on").value === "yes";
        $("go-on-say").textContent = on ? "They keep the machine busy until the last one that counts has ended, and do not count." : "The machine runs empty. That flatters rules that put large jobs off. It was so up to version 0.15.";
        $("resend-say").textContent = $("resend").value === "yes" ? "As their users would have to. The run that was killed counts as work that had to be done again." : "With whatever they got done, which can make a crowded network look better than it is. It was so up to version 0.16.";
        $("settle-say").textContent = settle ? `The first ${settle.toLocaleString()} jobs after the warm-up are scheduled by everyone's own rule, but do not count.` : `Everything counts from the moment a scheduler takes over, when it still works off the queue it was left. ${k.jobs.toLocaleString()} jobs or more show how it does in the long run.`;
        const players = this.who.length + (up ? up + 6 + (up + this.who.length - 1 > 1 && $("g-together").checked ? 1 : 0) : 0), matches = players * places * trials, cores = Math.max(1, (navigator.hardwareConcurrency || 4) - 1);
        const slow = $("backfill").value === "conservative" ? (k.nodes > 1000 ? 15 : 2) : 1 + 3 * this.who.filter(w => w.includes("@ contiguous")).length / Math.max(1, this.who.length);       // it plans a start for everybody who waits; and nodes side by side take a search
        const s = matches * (warm + settle + count * (on ? 2.2 : 1)) / 1000 * k.pace * slow * this.correction / Math.min(cores, matches || 1); this.guess = slow > 1 ? 0 : s;
        $("cost").textContent = !places ? "Choose at least one scenario." : !this.who.length ? "Choose at least one scheduler." : up && trials < 4 ? "What an upgrade is worth takes at least 4 trials."
            : `${matches.toLocaleString()} matches, roughly ${hours(Math.max(1, s))}.${up ? " Six of the machines played are larger ones, to measure the upgrades by." : ""}${trials < 3 ? " One or two trials cannot tell luck from skill." : ""}${Lab.busy() && Lab.work.kind === "doubts" ? " First the check whether a result holds has to end." : ""}`;
        $("run").disabled = !matches || up && trials < 4 || Lab.busy();
    },
    /* As an older version played, if an older result was opened and that is still ticked. */
    ways() { const on = !$("before-line").hidden && $("as-before").checked, w = this.old || {}; return { as_before: on && !!w.as_before, short_sight: on && !!w.short_sight, midnight: on && !!w.midnight }; },
    settle() { return Math.max(0, Math.round(Number($("settle").value)) || 0); },
    /* The guess gets better with every experiment. */
    learned(w) { if (!this.asked || !(w.seconds > 2)) return; this.correction = Math.min(8, Math.max(0.2, this.correction * w.seconds / Math.max(1, this.asked))); localStorage.setItem("cqlab-pace", this.correction); this.asked = 0; },

    body() {
        return { schedulers: this.who, scenarios: this.names(), trials: Number($("trials").value), seed: this.seed(), jobs: Number($("jobs").value), warmup: this.unit === "%" ? `${$("warmup-n").value || 0}%` : this.warm(), predictions: $("predictions").value, react: this.react === true || `${this.react}%`,
            go_on: $("go-on").value === "yes", resend: $("resend").value === "yes", settle: this.settle(), backfill: $("backfill").value, ...this.ways(), upgrades: Upgrade.options(), together: $("g-together").checked };
    },

    /* How many submissions wait for the user's last job; true: those that wait in the trace, which is all an older result can say. */
    setReact(v) {
        this.react = v === true || Math.min(100, Math.max(0, Math.round(10 * (Number(v) || 0)) / 10));
        $("react").value = v === true ? 0 : this.react; $("react-n").value = v === true ? "" : this.react; $("react-n").placeholder = v === true ? "trace" : "";
        $("react-say").textContent = v === true ? "Those that wait in the trace. Choose a number to set the share yourself." : !this.react ? "All jobs are sent at fixed times."
            : `${this.react === 100 ? "Every submission waits" : `${this.react}% of submissions wait`} for the last result, then a little longer. ${this.react === 100 ? "Only a user's first one comes at a fixed time." : "The rest come at fixed times."}${this.react >= 70 ? " With this many waiting, the machine gets emptier and a match can take twice as long." : ""}`;
    },
    /* Once it runs, one line says what was asked. */
    fold(yes) { $("s-line").hidden = !yes; $("s-cols").hidden = $("s-go").hidden = $("s-facts").hidden = yes; if (!yes) this.cost(); },
    line(text) { $("s-said").innerHTML = text; },
    /* The form as it was for a finished experiment, to change something and run it again. */
    from(b) {
        const tokens = x => (x || "").split(" ").filter(Boolean), percents = x => tokens(x).filter(p => p.endsWith("%"));
        const read = b.scenarios.map(s => s.match(/^([^/]+)\/([^ ]+)(?: \((.*)\))?$/)); if (read.some(r => !r || r[1] !== read[0][1] || percents(r[3]).join() !== percents(read[0][3]).join()) || !this.about.machines.some(m => m.name === read[0][1].split("-")[0] && m.scenarios.length)) return;
        const named = read[0][1]; [this.machine, this.layout = ""] = named.split("-"); this.strength = Object.fromEntries(Object.keys(this.strength).map(k => [k, this.nothing(k)]));
        percents(read[0][3]).forEach(p => { const [k, v] = p.split("="); this.strength[k] = parseFloat(v); });
        const both = read.length === 1 && read[0][2].includes("+"); if (!both && read.some(r => r[2].includes("+"))) return;
        this.mode = both ? "together" : "apart"; if (both) this.mix = new Set(read[0][2].split("+")); else this.picked = new Set(read.map(r => r[2]).filter(s => this.scenario(s))); this.last = [...this.picked][0];
        read.forEach(r => { const own = tokens(r[3]).filter(p => !p.endsWith("%")).map(p => p.split("=")).filter(([k]) => k in this.about.numbers), key = both ? `${this.machine}/+` : `${this.machine}/${r[2]}`; if (own.length) this.numbers[key] = Object.fromEntries(own.map(([k, v]) => [k, Number(v)])); else delete this.numbers[key]; });
        if (read.some(r => tokens(r[3]).some(p => !p.endsWith("%")))) $("s-advanced").open = true;
        this.choose(named);
        const r = b.rules, asked = b.made_with.upgrade; if (typeof r.jobs === "number") $("jobs").value = r.jobs;
        if (r.warmup != null) { const k = this.kind(), n = typeof r.warmup === "number", suits = Math.round(k.warmup / 100 * k.nodes); if (!n) this.setWarm(parseFloat(r.warmup), "%"); else if (r.warmup === suits) this.setWarm(this.unit === "%" ? k.warmup : suits); else this.setWarm(r.warmup, "jobs"); }
        this.fixSeed(b.seed); const ways = this.old = oldWays(b), then = ways.any && Outcome.repeatable(b), by = b.made_with && b.made_with.cqlab; $("before-line").hidden = !then; $("as-before").checked = then;
        $("before-what").textContent = older(b, 0.019) && by ? `Play as version ${by} did` : "Play as in an earlier version"; $("before-how").textContent = ways.how;
        $("go-on").value = r.go_on ? "yes" : "no"; $("resend").value = r.resend ? "yes" : "no"; $("settle").value = parseFloat(r.settle) || 0;
        $("trials").value = b.seeds.length; this.setReact(r.react === true || parseFloat(r.react) || 0); $("backfill").value = r.backfill || "easy"; if ([...$("predictions").options].some(o => o.value === String(r.predictions))) $("predictions").value = String(r.predictions);
        this.who = b.schedulers.filter(w => !w.includes("{") && (!asked || w === b.reference || asked.includes(w))); this.who.sort((x, y) => (y === b.reference) - (x === b.reference)); Upgrade.set(asked || [], b.reference); this.drawWho();
    },
};
