/* CQLab: upgrades of the machine in an experiment. The same jobs on a changed machine, beside a
   better scheduler, and what each is worth in nodes. */
"use strict";

const Upgrade = {
    /* key: [what it is called, usual amount, its sign, unit shown, how to say it] */
    PARTS: {
        nodes: ["More nodes", 20, 1, "%", v => `${v}% more nodes`], speed: ["Faster nodes", 20, 1, "%", v => `nodes ${v}% faster`],
        network: ["More bandwidth between groups", 100, 1, "%", v => `network +${v}%`], files: ["Faster file system", 100, 1, "%", v => `file system +${v}%`],
        slow_nodes: ["Replace the slow nodes", 100, -1, "% of them", v => v === 100 ? "no slow nodes" : `${v}% fewer slow nodes`], coolant: ["Cooler coolant", 5, -1, "°C less", v => `coolant ${v} °C cooler`],
        power_cap: ["Higher power cap", 25, 1, "%", v => `power cap +${v}%`], failures: ["Fewer failures", 50, -1, "% less", v => v === 100 ? "no failures" : `${v}% fewer failures`],
    },
    MEASURES: { turnaround_h: ["Time to result", "from sending a job to its end, average; long jobs weigh most"], delay: ["Delay", "time to result against the undisturbed run time, average; short jobs weigh most"] },
    SPENT: [["wait", "Waiting", "--c7"], ["run", "Running, undisturbed", "--idle"], ["network", "Lost: busy network", "--c1"], ["nodes", "Lost: slow or hot nodes", "--c2"], ["files", "Lost: busy file system", "--c3"], ["machine", "Lost: whole machine slower", "--c4"]],
    measure: "turnaround_h", study: null, saved: "", touched: null,

    init(about) {
        this.about = about;
        $("g-parts").innerHTML = Object.entries(this.PARTS).map(([k, [label, usual, sign, unit]]) => { const p = about.parts[k]; return `<div class="part" data-part="${k}" title="${esc(p.about)}"><label><input type="checkbox" data-on="${k}"> ${label}</label><span><input type="number" step="any" min="0.1" max="${sign > 0 ? p.high : -p.low}" value="${usual}" data-amount="${k}" aria-label="${label}: how much"> ${unit}</span></div>`; }).join("");
        $("s-upgrades").oninput = () => Setup.cost(); $("s-upgrades").onchange = () => { this.count(); Setup.cost(); };
    },
    /* Not every scenario has a power cap, or failures: what would change nothing is not offered. */
    async touch() {
        this.count(); const names = Setup.names(); if (!names.length) return;
        const asked = names.join();
        try { const t = await ask("/api/upgrade/parts", { scenarios: names }); if (asked !== Setup.names().join()) return; this.touched = t; } catch { return; }
        document.querySelectorAll("#g-parts [data-part]").forEach(row => { const n = this.touched[row.dataset.part].length; row.hidden = !n; row.title = n < names.length ? `Only ${n} of these scenarios ${n === 1 ? "has" : "have"} one` : this.about.parts[row.dataset.part].about; });
        this.count(); Setup.cost();
    },
    on(k) { const b = document.querySelector(`[data-on="${k}"]`); return b && b.checked && !b.closest(".part").hidden; },
    options() { return Object.entries(this.PARTS).filter(([k]) => this.on(k)).map(([k, [, , sign]]) => `{${k}=${sign > 0 ? "+" : "-"}${Number(document.querySelector(`[data-amount="${k}"]`).value)}${this.about.parts[k].unit}}`); },
    count() { const n = this.options().length; $("g-count").textContent = n ? `${n} chosen` : "optional"; $("g-note").hidden = !(this.touched && this.touched.power_cap.length && this.on("nodes") && !this.on("power_cap")); },
    /* As they were in a finished experiment. */
    set(asked, reference) {
        document.querySelectorAll("[data-on]").forEach(b => { b.checked = false; });
        asked.forEach(w => { const m = w.match(/^(.*?) \{([^ }]+)=([+-][\d.]+)[^ }]*\}$/); if (!m || m[1] !== reference) return; const b = document.querySelector(`[data-on="${m[2]}"]`); if (b) { b.checked = true; document.querySelector(`[data-amount="${m[2]}"]`).value = Math.abs(Number(m[3])); } });
        if (asked.length) $("s-upgrades").open = true; this.count();
    },

    // ── In words ───────────────────────────────────────────────────────────

    say(name) {
        const s = this.study, m = name.match(/^(.*?)\s*(?:\{([^}]*)\})?$/), rule = m[1], parts = (m[2] || "").split(/\s+/).filter(Boolean);
        if (name === s.reference) return `Today: ${name}`;
        if (parts.length > 1 || parts.length && rule !== s.reference) return "All of them together";
        if (parts.length) { const [k, v] = parts[0].split("="), t = this.PARTS[k][4](Math.abs(parseFloat(v))); return t.charAt(0).toUpperCase() + t.slice(1); }
        return rule.startsWith(`${s.reference} @ `) ? `Placed by ${title(rule.slice(s.reference.length + 3))}` : `${rule} instead of ${s.reference}`;
    },
    pct: x => `${x > 0 ? "+" : x < 0 ? "−" : ""}${num(100 * Math.abs(x), Math.abs(x) < 0.0995 ? 1 : 0)}%`,
    many: w => w.nodes == null ? "more than 150%" : w.nodes < 0.5 ? "none" : `about ${num(w.nodes, 0)}%`,
    range(w) { const n = x => x == null ? "over 150" : num(x, 0); return w.nodes != null && w.nodes < 0.5 && (w.high == null ? false : w.high < 1.5) ? "" : `${n(w.low)} to ${n(w.high)}%`; },
    verdict() {
        const s = this.study, worth = s.worth[this.measure].worth, c = w => s.rows[w][this.measure], single = s.asked.filter(w => this.say(w) !== "All of them together"), best = [...single].sort((a, b) => c(a).change - c(b).change)[0], rule = [...single].sort((a, b) => c(a).change - c(b).change).find(w => !w.includes("{") && !w.startsWith(`${s.reference} @ `)), out = [];
        if (rule && c(rule).high < 0) out.push(`Switching to ${rule} does as much as a machine ${this.many(worth[rule])} larger.`);
        if (best && c(best).high < 0 && best !== rule) out.push(`The most comes from: ${this.say(best).toLowerCase()}. ${this.measure === "delay" ? "Delay falls" : "Results come"} ${num(-100 * c(best).change, 0)}% ${this.measure === "delay" ? "" : "sooner"}.`.replace(" .", "."));
        const worse = single.filter(w => c(w).clear && c(w).low > 0).sort((a, b) => c(b).change - c(a).change)[0];
        if (worse) out.push(`Beware: ${this.say(worse).toLowerCase()} would make it worse, by ${num(100 * c(worse).change, 0)}%.`);
        return out.join(" ") || "None of these changes clearly helps on these scenarios.";
    },

    // ── Drawing ────────────────────────────────────────────────────────────

    draw() {
        const box = $("g-out"), s = this.study; if (!box || !s) return;
        box.onpointermove = e => { const t = e.target.closest("[data-tip]"); t ? Tip.show(e, t.dataset.tip) : Tip.hide(); }; box.onpointerleave = () => Tip.hide();
        const save = n => `<button type="button" class="quiet save" data-picture="${n}">Save picture</button>`, [label, about] = this.MEASURES[this.measure];
        box.innerHTML = `<h2>What each upgrade is worth</h2><p class="verdict">${esc(this.verdict())}</p><p class="small">The same jobs on every machine. Prices are not known here, and neither is what users do with a better machine, which is to send more.</p>
            <div class="tools"><label for="g-measure">Measure</label><select id="g-measure">${Object.entries(this.MEASURES).map(([k, [l]]) => `<option value="${k}" ${k === this.measure ? "selected" : ""}>${l}</option>`).join("")}</select><span class="small">${about}</span></div>
            <h3>What each change does</h3><figure><figcaption>${save("upgrades")}</figcaption><div id="g-bars" class="scroll"></div></figure>
            <p class="small">Change from today, with 95% intervals. Solid: clear, counting every change looked at. “As a larger machine”: how many more nodes of the same kind, with the power for them, would do as much. It allows 15% for how well jobs fit a number of nodes.</p>
            <h3>Where an average job's time goes</h3><div class="legend">${this.SPENT.map(([, l, c]) => `<span><i style="background:var(${c});border-radius:2px"></i>${l}</span>`).join("")}</div><figure><figcaption>${save("where time goes")}</figcaption><div id="g-time" class="scroll"></div></figure>
            <h3>More and more nodes</h3><figure><figcaption>${save("more nodes")}</figcaption><div id="g-curve" class="scroll"></div></figure>
            <p class="small">${label} on larger machines with ${esc(s.reference)}. Each change stands where the curve does as much.</p>`;
        $("g-measure").onchange = e => { this.measure = e.target.value; this.draw(); };
        box.querySelectorAll("[data-picture]").forEach(p => p.onclick = () => savePicture(p.closest("figure"), p.dataset.picture));
        this.bars($("g-bars")); this.time($("g-time")); this.curve($("g-curve"));
    },
    order() { const s = this.study; return [...s.asked].sort((a, b) => s.rows[a][this.measure].change - s.rows[b][this.measure].change); },
    /* Room for the longest name. */
    wide(rows, W) { return Math.min(W * 0.42, Math.max(150, Math.max(...rows.map(w => this.say(w).length)) * 6.7 + 14)); },
    bars(box) {
        const s = this.study, worth = s.worth[this.measure].worth, rows = this.order(), W = Math.max(480, box.clientWidth), slim = W < 680, L = this.wide(rows, W), R = slim ? 168 : 290, row = 34, T = 22, at = w => s.rows[w][this.measure];
        const lo = Math.min(-0.02, ...rows.map(w => at(w).low)), hi = Math.max(0.02, ...rows.map(w => Math.min(at(w).high, 0.5))), pad = (hi - lo) * 0.04, x = v => L + (Math.max(lo, Math.min(hi, v)) - lo + pad) / (hi - lo + 2 * pad) * (W - L - R), H = T + rows.length * row + 22;
        box.innerHTML = `<svg width="${W}" height="${H}" role="img" aria-label="Change of each upgrade">${ticks(100 * lo, 100 * hi).map(v => `<line x1="${x(v / 100)}" x2="${x(v / 100)}" y1="${T - 6}" y2="${H - 20}" stroke="var(--line)" ${v ? "" : 'stroke-width="2"'}/><text class="soft" x="${x(v / 100)}" y="${H - 5}" text-anchor="middle">${v > 0 ? "+" : v < 0 ? "−" : ""}${Math.abs(Number(v.toPrecision(3)))}%</text>`).join("")}
            <text class="soft" x="${W - R + 14}" y="11">change</text><text class="soft" x="${W - 8}" y="11" text-anchor="end">${slim ? "larger machine" : "as a larger machine"}</text>
            ${rows.map((w, i) => { const c = at(w), y = T + i * row + row / 2, k = worth[w], good = c.change < 0; return `<g data-tip="${esc(`<b>${esc(this.say(w))}</b><br><code>${esc(w)}</code><br>${Object.entries({ turnaround_h: "time to result", delay: "delay", wait_h: "average wait", wait95_h: "longest waits", energy_mwh: "energy" }).filter(([m]) => s.rows[w][m]).map(([m, l]) => `${l} ${this.pct(s.rows[w][m].change)}`).join("<br>")}<br>as a machine ${this.many(k)} larger${this.range(k) ? ` (${this.range(k)})` : ""}`)}"><rect x="0" y="${y - row / 2}" width="${W}" height="${row}" fill="transparent"/>
                <text x="0" y="${y + 4}">${esc(this.say(w))}</text><rect x="${Math.min(x(0), x(c.change))}" y="${y - 7}" width="${Math.max(1, Math.abs(x(c.change) - x(0)))}" height="14" rx="3" fill="var(${good ? "--c1" : "--c2"})" ${c.clear ? "" : 'fill-opacity=".35"'}/><line x1="${x(c.low)}" x2="${x(c.high)}" y1="${y}" y2="${y}" stroke="var(--ink)" stroke-opacity=".6"/>
                <text x="${W - R + 14}" y="${y + 4}" ${c.clear ? 'font-weight="700"' : ""}>${this.pct(c.change)}</text><text x="${W - 8}" y="${y + 4}" text-anchor="end"><tspan ${c.clear ? 'font-weight="700"' : ""}>${this.many(k)}</tspan><tspan class="soft">${this.range(k) && !slim ? `  (${this.range(k)})` : ""}</tspan></text></g>`; }).join("")}</svg>`;
    },
    time(box) {
        const s = this.study, rows = [s.reference, ...this.order()], W = Math.max(480, box.clientWidth), L = this.wide(rows, W), R = 60, row = 28, H = rows.length * row + 24, spent = w => { const t = { ...s.time[w] }; this.SPENT.slice(2).forEach(([k]) => { if (t[k] < 0) { t.run += t[k]; t[k] = 0; } }); return t; }, whole = w => Object.values(s.time[w]).reduce((a, b) => a + b, 0), top = Math.max(...rows.map(whole)), x = h => h / top * (W - L - R);
        box.innerHTML = `<svg width="${W}" height="${H}" role="img" aria-label="Hours of an average job">${ticks(0, top).map(v => `<line x1="${L + x(v)}" x2="${L + x(v)}" y1="0" y2="${H - 20}" stroke="var(--line)"/><text class="soft" x="${L + x(v)}" y="${H - 5}" text-anchor="middle">${v ? hours(3600 * v) : "0"}</text>`).join("")}
            ${rows.map((w, i) => { const t = spent(w), y = i * row + 4; let at = L; return `<text x="0" y="${y + 15}" ${i ? "" : 'font-weight="700"'}>${esc(this.say(w))}</text>${this.SPENT.map(([k, l, c]) => { const b = x(t[k]), r = b < 0.4 ? "" : `<rect x="${at}" y="${y}" width="${Math.max(0.6, b - 1)}" height="${row - 8}" rx="2" fill="var(${c})" data-tip="${esc(`<b>${esc(this.say(w))}</b><br>${l}: ${hours(3600 * t[k])} of ${hours(3600 * whole(w))}`)}"/>`; at += Math.max(0, b); return r; }).join("")}<text class="soft" x="${at + 6}" y="${y + 15}">${hours(3600 * whole(w))}</text>`; }).join("")}</svg>`;
    },
    curve(box) {
        const s = this.study, v = s.worth[this.measure], line = v.ladder, W = Math.max(560, box.clientWidth), H = 300, L = 52, B = 40, R = 20, T = 14, most = v.most, low = Math.min(...line.map(p => p.change)) * 1.06, x = n => L + Math.log1p(n / 12) / Math.log1p(most / 12) * (W - L - R), y = c => T + c / low * (H - T - B), taken = [];
        const on = n => { const i = Math.max(1, line.findIndex(p => p.nodes >= n)), a = line[i - 1], b = line[i]; return a.change + (b.change - a.change) * (n - a.nodes) / (b.nodes - a.nodes); };
        const marks = this.order().filter(w => v.worth[w] && (v.worth[w].nodes == null || v.worth[w].nodes >= 0.5)).map(w => ({ w, n: v.worth[w].nodes == null ? most : v.worth[w].nodes, over: v.worth[w].nodes == null })).sort((a, b) => a.n - b.n);
        const label = (px, py, text) => { const w = text.length * 6.6; for (const [dx, dy, left] of [[10, -8, 0], [-10, 16, 1], [10, 12, 0], [-10, 32, 1], [10, -24, 0], [10, -40, 0], [-10, 48, 1], [10, -56, 0]]) { const q = [left ? px + dx - w : px + dx, py + dy - 11, w, 14]; if (q[0] > L && q[0] + w < W && q[1] > 0 && q[1] < H - B - 8 && !taken.some(o => q[0] < o[0] + o[2] && o[0] < q[0] + q[2] && q[1] < o[1] + o[3] && o[1] < q[1] + q[3])) { taken.push(q); return `<text x="${q[0]}" y="${q[1] + 11}">${esc(text)}</text>`; } } return ""; };
        marks.forEach(m => taken.push([x(m.n) - 7, y(on(m.n)) - 7, 14, 14]));
        box.innerHTML = `<svg width="${W}" height="${H}" role="img" aria-label="Change against the number of nodes">${ticks(100 * low, 0).map(t => `<line x1="${L}" x2="${W - R}" y1="${y(t / 100)}" y2="${y(t / 100)}" stroke="var(--line)"/><text class="soft" x="${L - 7}" y="${y(t / 100) + 4}" text-anchor="end">${t ? `−${Math.abs(Number(t.toPrecision(3)))}%` : "0"}</text>`).join("")}
            ${[0, ...line.slice(1).map(p => p.nodes)].map(n => `<text class="soft" x="${x(n)}" y="${H - 20}" text-anchor="middle">${n ? `+${n}%` : "today"}</text>`).join("")}<text class="soft" x="${(L + W) / 2}" y="${H - 4}" text-anchor="middle">more nodes</text>
            <path d="${line.map((p, i) => `${i ? "L" : "M"}${x(p.nodes)},${y(p.change)}`).join("")}" fill="none" stroke="var(--soft)" stroke-width="2"/>${line.slice(1).map(p => `<circle cx="${x(p.nodes)}" cy="${y(p.change)}" r="3" fill="var(--soft)"/>`).join("")}
            ${marks.map(m => `<circle cx="${x(m.n)}" cy="${y(on(m.n))}" r="6.5" fill="var(--accent)" stroke="var(--surface)" stroke-width="2" data-tip="${esc(`<b>${esc(this.say(m.w))}</b><br>as much as ${this.many(v.worth[m.w])} more nodes (${this.range(v.worth[m.w])})`)}"/>`).join("")}${marks.map(m => label(x(m.n), y(on(m.n)), this.say(m.w) + (m.over ? " →" : ""))).join("")}</svg>`;
    },
};
