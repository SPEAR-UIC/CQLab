/* CQLab: why one scheduler did better than the reference. */
"use strict";

const Why = {
    group: "length", scheduler: null, scenario: "", said: null,

    /* A place for it in the outcome; the rest is asked for once it is there. */
    html(b, others) {
        return `<h2>Why?</h2><div class="tools"><label for="why-who">Explain</label><select id="why-who">${others.map(r => `<option value="${esc(r.scheduler)}" ${r.scheduler === this.scheduler ? "selected" : ""}>${esc(r.scheduler)}</option>`).join("")}</select>
            <label for="why-where">on</label><select id="why-where"><option value="">${b.scenarios.length > 1 ? "all scenarios together" : esc(title(b.scenarios[0].replace("mini/", "")))}</option>${b.scenarios.length > 1 ? b.scenarios.map(s => `<option value="${esc(s)}" ${s === this.scenario ? "selected" : ""}>${esc(title(s.replace("mini/", "")))}</option>`).join("") : ""}</select></div><div id="why"></div>`;
    },
    wire(b, name) {
        this.name = name; $("why-who").onchange = $("why-where").onchange = () => this.load(b);
        this.load(b);
    },
    async load(b) {
        const who = this.scheduler = $("why-who").value, where = this.scenario = $("why-where").value, box = $("why");
        box.innerHTML = `<p class="small">Taking it apart…</p>`;
        try {
            const said = await ask(`/api/why?${new URLSearchParams({ name: this.name, scheduler: who, scenario: where, reference: b.reference })}`);
            if ($("why-who") && $("why-who").value === who && $("why-where").value === where) { this.said = said; this.show(); }
        } catch (e) { box.innerHTML = `<p class="notice ${/made before/.test(e.message) ? "old" : "bad"}">${esc(e.message)}</p>`; }
    },
    show() {
        const e = this.said, box = $("why"); if (!e || !box || !box.offsetParent) return;
        box.innerHTML = `<div class="words">${e.words.map(w => `<p>${esc(w)}</p>`).join("")}</div>
            <div class="switch small" role="radiogroup" aria-label="Sort jobs by">${Object.entries(e.groups).map(([k, g]) => `<label><input type="radio" name="why-by" value="${k}" ${k === this.group ? "checked" : ""}> ${esc(g.title.replace(", as a share of the machine", ""))}</label>`).join("")}</div>
            <figure><figcaption><button type="button" class="quiet save" data-picture="why">Save picture</button></figcaption><div id="why-bars" class="scroll"></div></figure>
            <div class="charts"><figure><figcaption>The same jobs under both</figcaption><div id="why-split"></div></figure><figure><figcaption>Node-hours lost a match, by cause</figcaption><div id="why-lost"></div></figure></div>`;
        box.querySelectorAll("[name=why-by]").forEach(r => r.onchange = () => { this.group = r.value; this.bars(); });
        box.querySelector("[data-picture]").onclick = ev => savePicture(ev.target.closest("figure"), `why ${e.scheduler}`);
        box.onpointermove = ev => { const t = ev.target.closest("[data-tip]"); t ? Tip.show(ev, t.dataset.tip) : Tip.hide(); }; box.onpointerleave = () => Tip.hide();
        this.bars(); this.split(); this.lost();
    },

    time: h => h < 1 / 60 ? `${Math.round(h * 3600)} s` : h < 1 ? `${Math.round(h * 60)} min` : `${num(h, 1)} h`,
    points: x => `${x < 0 ? "−" : "+"}${num(Math.abs(x), Math.abs(x) < 10 ? 1 : 0)}`,

    /* One row a kind of job: its part of the change, and what happened to its wait. */
    bars() {
        const e = this.said, rows = e.groups[this.group].rows, box = $("why-bars"), W = Math.max(600, box.clientWidth), H = 30, top = 40, L = 140, share = 56, wait = 190, x0 = L + share + 8, x1 = W - wait - 12;
        const ends = rows.flatMap(r => [r.points, r.low ?? r.points, r.high ?? r.points]), lo0 = Math.min(0, ...ends), hi0 = Math.max(0, ...ends), pad = (hi0 - lo0 || 1) * 0.06, lo = lo0 - pad, hi = hi0 + pad, x = v => x0 + (v - lo) / (hi - lo) * (x1 - x0), base = top + rows.length * H;
        const named = r => this.group === "app" ? APP_NAMES[r.name] || r.name : r.name;
        box.innerHTML = `<svg width="${W}" height="${base + 40}" role="img" aria-label="Which jobs the change in slowdown came from">
            <text class="soft" x="${L + share - 8}" y="20" text-anchor="end">of jobs</text><text class="soft" x="${x0}" y="20">part of the change in slowdown</text><text class="soft" x="${W}" y="20" text-anchor="end">average wait, then now</text>
            ${ticks(lo, hi).map(t => `<line x1="${x(t)}" x2="${x(t)}" y1="${top - 8}" y2="${base}" stroke="var(--line)" ${t === 0 ? 'stroke-width="2"' : ""}/><text class="soft" x="${x(t)}" y="${base + 17}" text-anchor="middle">${t === 0 ? "0" : this.points(t)}</text>`).join("")}
            ${rows.map((r, i) => {
                const y = top + i * H, c = r.points < 0 ? "var(--c1)" : "var(--c2)", a = x(Math.min(0, r.points)), w = Math.max(1, Math.abs(x(r.points) - x(0)));
                const tip = esc(`<b>${esc(named(r))}</b>, ${num(100 * r.jobs, 0)}% of jobs<br>${this.points(r.points)} of ${this.points(100 * e.change.change)} points${r.low == null ? "" : ` (${this.points(r.low)} to ${this.points(r.high)})`}<br>wait ${this.time(r.wait_ref)} → ${this.time(r.wait)}${r.clear ? "" : ", not clear"}`);
                return `<g data-tip="${tip}"><rect x="0" y="${y}" width="${W}" height="${H}" fill="transparent"/><text x="0" y="${y + 17}">${esc(named(r))}</text><text class="soft" x="${L + share - 8}" y="${y + 17}" text-anchor="end">${num(100 * r.jobs, 0)}%</text>
                    <rect x="${a}" y="${y + 5}" width="${w}" height="${H - 13}" rx="2" fill="${c}"/>${r.low == null ? "" : `<line x1="${x(r.low)}" x2="${x(r.high)}" y1="${y + 13.5}" y2="${y + 13.5}" stroke="var(--ink)" stroke-opacity=".55" stroke-width="1.5"/>`}
                    <text x="${W}" y="${y + 17}" text-anchor="end" ${r.clear ? 'font-weight="700"' : 'class="soft"'}>${this.time(r.wait_ref)} → ${this.time(r.wait)}</text></g>`;
            }).join("")}
            <text class="soft" x="${(x0 + x1) / 2}" y="${base + 35}" text-anchor="middle">percentage points; together ${this.points(100 * e.change.change)}</text></svg>
            <p class="small">Blue kinds of job made slowdown lower, orange ones higher. Line: 95% interval. Bold waits changed clearly, counting every kind of job looked at.</p>`;
    },
    /* How many gained, how many paid. */
    split() {
        const e = this.said, j = e.jobs, box = $("why-split"), W = Math.max(280, box.clientWidth), L = 48; if (!j) { box.innerHTML = `<p class="small">Not kept for this comparison.</p>`; return; }
        const bar = (name, y, less, more, all) => { const part = [[less, "var(--c1)", "less"], [all - less - more, "var(--idle)", "about the same"], [more, "var(--c2)", "longer"]]; let x = L;
            return `<text x="0" y="${y + 17}">${name}</text>` + part.map(([n, c, w]) => { const l = n / all * (W - L), s = n ? `<rect x="${x}" y="${y}" width="${Math.max(0, l - 1.5)}" height="26" rx="2" fill="${c}" data-tip="${esc(`<b>${num(100 * n / all, 0)}%</b> of the ${name.toLowerCase()} waited ${w}`)}"/>${l > 34 ? `<text x="${x + l / 2}" y="${y + 17}" text-anchor="middle" pointer-events="none" ${w === "about the same" ? "" : 'style="fill:#fff"'}>${num(100 * n / all, 0)}%</text>` : ""}` : ""; x += l; return s; }).join(""); };
        box.innerHTML = `<div class="legend"><span><i style="background:var(--c1)"></i>waited less</span><span><i style="background:var(--idle)"></i>about the same</span><span><i style="background:var(--c2)"></i>longer</span></div>
            <svg width="${W}" height="72" role="img" aria-label="Share of jobs and users that waited less or longer">${bar("Jobs", 2, j.less, j.more, j.jobs)}${bar("Users", 38, j.users_better, j.users_worse, j.users)}</svg>
            <p class="small">${j.less ? `Those who waited less saved ${this.time(j.saved_h / j.less)} on average. ` : ""}${j.more ? `Those who waited longer lost ${this.time(j.added_h / j.more)}.` : ""} Users by their average.</p>`;
    },
    lost() {
        const e = this.said, box = $("why-lost"), W = Math.max(280, box.clientWidth), L = 146, all = Object.values(e.causes), top = Math.max(1e-9, ...all.flatMap(c => [c.reference, c.mine])), H = 15; let y = 2;
        const rows = all.filter(c => Math.max(c.reference, c.mine) > 0.002 * top).map(c => { const s = `<text x="0" y="${y + H + 4}">${esc(c.name)}</text>` + [[c.reference, "var(--faint)", e.reference], [c.mine, "var(--accent)", e.scheduler]].map(([v, f, who], i) => { const w = Math.max(1, Math.max(0, v) / top * (W - L - 14 - 7.2 * num(top, 0).length)); return `<rect x="${L}" y="${y + i * H}" width="${w}" height="${H - 2}" rx="2" fill="${f}" data-tip="${esc(`<code>${esc(who)}</code>: <b>${num(v, 0)}</b> node-hours`)}"/><text class="soft" x="${L + w + 5}" y="${y + i * H + 11}">${num(v, 0)}</text>`; }).join(""); y += 2 * H + 9; return s; }).join("");
        box.innerHTML = `<div class="legend"><span><i style="background:var(--faint)"></i><code>${esc(e.reference)}</code></span><span><i style="background:var(--accent)"></i><code>${esc(e.scheduler)}</code></span></div><svg width="${W}" height="${y + 2}" role="img" aria-label="Node-hours lost by cause">${rows}</svg>`;
    },
};
