/* CQLab: the pictures under "Job by job", for the whole match. */
"use strict";

const Analysis = {
    WAITS: [[60, "1 min"], [600, "10 min"], [3600, "1 h"], [21600, "6 h"], [86400, "1 d"], [345600, "4 d"]],

    show(w) {
        this.w = w; this.runs = w.replays.map(r => r.runs.filter(q => q.counted && q.perf));
        if (!this.runs.some(r => r.length)) { $("w-analysis").innerHTML = `<p>No job finished in this match.</p>`; return; }
        const two = w.replays.length > 1, save = n => `<button type="button" class="quiet save" data-picture="${n}">Save picture</button>`, key = two ? `<div class="legend">${w.replays.map((r, i) => `<span><i style="background:var(--run${i + 1})"></i><code>${esc(r.name)}</code></span>`).join("")}</div>` : "";
        $("w-analysis").innerHTML = `${w.seen < Infinity ? `<p class="small">So far: this match is still being simulated.</p>` : ""}${key}<div class="charts">
            <figure><figcaption>How long jobs waited ${save("waits")}</figcaption><div id="a-cdf"></div></figure>
            <figure><figcaption>Job size and waiting${this.runs.reduce((n, r) => n + r.length, 0) > 4000 ? ", some of the jobs" : ""} ${save("size and waiting")}</figcaption><div id="a-dots"></div></figure>
            <figure><figcaption>Node-hours lost, by application and cause ${save("lost node-hours")}</figcaption><div class="legend">${CAUSES.map(([, l, c]) => `<span><i style="background:var(${c})"></i>${l}</span>`).join("")}</div><div id="a-lost"></div></figure>
            <figure><figcaption>Slowdown by network groups spanned ${save("groups")}</figcaption><div id="a-groups"></div></figure>
            <figure><figcaption>Energy by application, MWh ${save("energy")}</figcaption><div id="a-energy"></div></figure>
            <figure><figcaption>Average wait of the busiest users ${save("users")}</figcaption><div id="a-users"></div></figure>
            ${w.replays.map((r, i) => `<figure><figcaption>Whose jobs fill the machine${two ? `, <code>${esc(r.name)}</code>` : ""} ${save(`users over time ${esc(r.name)}`)}</figcaption><div class="legend" id="a-whose-key${i}"></div><div id="a-whose${i}"></div></figure>`).join("")}
            ${w.replays.map((r, i) => `<figure><figcaption>Average wait by size and time asked for${two ? `, <code>${esc(r.name)}</code>` : ""} ${save(`wait by size ${esc(r.name)}`)}</figcaption><div id="a-heat${i}"></div></figure>`).join("")}
            <figure><figcaption>The workload: how many nodes jobs ask for ${save("job sizes")}</figcaption><div id="a-sizes"></div></figure>
            <figure><figcaption>The workload: how long jobs would run undisturbed ${save("run times")}</figcaption><div id="a-runs"></div></figure></div>
            <h3>Jobs that lost the most node-hours</h3><div class="scroll">${this.table()}</div>`;
        this.cdf($("a-cdf")); this.dots($("a-dots")); this.lost($("a-lost")); this.spread($("a-groups")); this.heat(); this.energy($("a-energy")); this.users($("a-users")); this.whose(); this.workload();
        $("w-analysis").onpointermove = e => { const t = e.target.closest("[data-tip]"); t ? Tip.show(e, t.dataset.tip) : Tip.hide(); };
        $("w-analysis").onpointerleave = () => Tip.hide();
    },
    wait: q => Math.max(0, q.start - q.ready),
    extra: q => Math.max(0, q.perf.run - q.perf.nominal * q.perf.done) * q.count / 3600,
    waitAxis(longest) { const lo = Math.log(30), hi = Math.log(Math.max(3600, longest) * 1.1); return [v => (Math.log(Math.max(30, v)) - lo) / (hi - lo), this.WAITS.filter(([s]) => s <= longest * 1.1 || s <= 3600)]; },

    cdf(box) {
        const W = Math.max(300, box.clientWidth), H = 240, L = 44, B = 30, R = 12, all = this.runs.map(r => r.map(this.wait).sort((a, b) => a - b)), [f, marks] = this.waitAxis(Math.max(...all.map(a => a[a.length - 1] || 0)));
        const x = v => L + f(v) * (W - L - R), y = p => 8 + (1 - p) * (H - B - 8);
        box.innerHTML = `<svg width="${W}" height="${H}" role="img" aria-label="Share of jobs that waited at most so long">
            ${[0, 0.25, 0.5, 0.75, 1].map(p => `<line x1="${L}" x2="${W - R}" y1="${y(p)}" y2="${y(p)}" stroke="var(--line)"/><text class="soft" x="${L - 7}" y="${y(p) + 4}" text-anchor="end">${p * 100}%</text>`).join("")}
            ${marks.map(([s, l]) => `<text class="soft" x="${x(s)}" y="${H - 10}" text-anchor="middle">${l}</text>`).join("")}
            ${all.map((a, i) => { let d = `M${L},${y(0)}`, n = a.length, px = -9, py = -9; a.forEach((v, k) => { const X = x(v), Y = y((k + 1) / n); if (k === n - 1 || Math.abs(X - px) > 0.7 || Math.abs(Y - py) > 0.7) { d += `L${X.toFixed(1)},${Y.toFixed(1)}`; px = X; py = Y; } }); return `<path d="${d}L${W - R},${y(1)}" fill="none" stroke="var(--run${i + 1})" stroke-width="2"/>`; }).join("")}
            ${marks.map(([s, l], k) => { const a = k ? x(marks[k - 1][0]) : L, b = x(s); return `<rect x="${a}" y="0" width="${Math.max(0, b - a)}" height="${H - B}" fill="transparent" data-tip="${esc(all.map((v, i) => `<code>${esc(this.w.replays[i].name)}</code>: ${Math.round(100 * v.filter(q => q <= s).length / Math.max(1, v.length))}% waited ${l} or less`).join("<br>"))}"/>`; }).join("")}</svg>`;
    },
    dots(box) {
        const W = Math.max(300, box.clientWidth), H = 240, L = 48, B = 30, R = 12, size = this.w.replays[0].size, [f, marks] = this.waitAxis(this.runs.reduce((a, r) => r.reduce((b, q) => Math.max(b, this.wait(q)), a), 0)), x = n => L + 6 + Math.log2(n) / Math.log2(size) * (W - L - R - 12), y = v => H - B - 4 - f(v) * (H - B - 14);
        const sizes = []; for (let n = 1; n <= size; n *= size > 1024 ? 8 : 4) sizes.push(n);
        box.innerHTML = `<svg width="${W}" height="${H}" role="img" aria-label="Waiting time against job size">
            ${marks.map(([s, l]) => `<line x1="${L}" x2="${W - R}" y1="${y(s)}" y2="${y(s)}" stroke="var(--line)"/><text class="soft" x="${L - 7}" y="${y(s) + 4}" text-anchor="end">${l}</text>`).join("")}
            ${sizes.map(n => `<text class="soft" x="${x(n)}" y="${H - 10}" text-anchor="middle">${n}${n === 1 ? " node" : ""}</text>`).join("")}
            ${this.runs.map((r, i) => r.filter((_, k) => k % Math.ceil(r.length * this.runs.length / 4000) === 0).map(q => `<circle cx="${(x(q.count) + (q.job.id * 7919 % 100 / 100 - 0.5) * 7).toFixed(1)}" cy="${y(this.wait(q)).toFixed(1)}" r="3" fill="var(--run${i + 1})" fill-opacity=".5" data-job="${q.job.id}" data-tip="${esc(`<b>Job ${q.job.id}</b>: ${this.w.sayJob(q.job)}<br>${this.w.sayRun(this.w.replays[i], q)}`)}" style="cursor:pointer"/>`).join("")).join("")}</svg>`;
    },
    lost(box) {
        const two = this.runs.length > 1, rows = [];
        APPS.concat(["other"]).forEach(app => this.runs.forEach((r, i) => {
            const sum = Object.fromEntries(CAUSES.map(([k]) => [k, 0])); let any = 0;
            r.filter(q => q.job.app === app).forEach(q => { const c = this.w.replays[i].causes(q), all = CAUSES.reduce((s, [k]) => s + c[k], 0), hours = this.extra(q); if (all > 1e-6) { CAUSES.forEach(([k]) => { sum[k] += hours * Math.max(0, c[k]) / all; }); any += hours; } });
            if (r.some(q => q.job.app === app)) rows.push({ app, i, sum, any });
        }));
        const W = Math.max(300, box.clientWidth), L = 112, H = two ? 15 : 22, top = Math.max(1e-9, ...rows.map(r => r.any)); let y = 4, last = null;
        const body = rows.map(r => {
            if (last !== null && last !== r.app) y += 7; const first = last !== r.app; last = r.app; let x = L;
            const bar = CAUSES.map(([k, l, c]) => { const w = r.sum[k] / top * (W - L - 62); if (w < 0.4) return ""; const s = `<rect x="${x}" y="${y}" width="${Math.max(0.5, w - 1.5)}" height="${H - 3}" rx="2" fill="var(${c})" data-tip="${esc(`${two ? `<code>${esc(this.w.replays[r.i].name)}</code><br>` : ""}${l}: <b>${num(r.sum[k], 0)}</b> node-hours`)}"/>`; x += w; return s; }).join("");
            const out = (first ? `<text x="0" y="${y + (two ? H + 1 : 14)}">${APP_NAMES[r.app]}</text>` : "") + (two ? `<rect x="${L - 8}" y="${y}" width="4" height="${H - 3}" fill="var(--run${r.i + 1})"/>` : "") + bar + `<text class="soft" x="${x + 5}" y="${y + H / 2 + 3}">${num(r.any, 0)}</text>`; y += H; return out;
        }).join("");
        box.innerHTML = `<svg width="${W}" height="${y + 4}" role="img" aria-label="Node-hours lost by application and cause">${body}</svg>`;
    },
    spread(box) {
        const bins = [[1, 1, "1"], [2, 2, "2"], [3, 4, "3–4"], [5, 8, "5–8"], [9, 16, "9–16"], [17, 1e9, "17+"]], rows = bins.map(([a, b, l]) => ({ l, v: this.runs.map(r => { const q = r.filter(q => q.perf.groups >= a && q.perf.groups <= b); return { n: q.length, x: q.length ? q.reduce((s, q) => s + q.perf.stretch - 1, 0) / q.length * 100 : null }; }) })).filter(r => r.v.some(x => x.n));
        const W = Math.max(300, box.clientWidth), H = 240, L = 44, B = 46, top = Math.max(1, ...rows.flatMap(r => r.v.map(x => x.x || 0))), levels = ticks(0, top * 1.05), slot = (W - L - 8) / rows.length, y = v => 8 + (1 - v / (top * 1.05)) * (H - B - 8), bw = Math.min(44, slot * 0.7 / this.runs.length);
        box.innerHTML = `<svg width="${W}" height="${H}" role="img" aria-label="How much longer jobs ran by network groups spanned">
            ${levels.map(t => `<line x1="${L}" x2="${W - 8}" y1="${y(t)}" y2="${y(t)}" stroke="var(--line)"/><text class="soft" x="${L - 7}" y="${y(t) + 4}" text-anchor="end">${num(t, t % 1 ? 1 : 0)}%</text>`).join("")}
            ${rows.map((r, k) => r.v.map((v, i) => v.x == null ? "" : `<rect x="${L + slot * (k + 0.5) - bw * this.runs.length / 2 + i * bw + 1}" y="${y(v.x)}" width="${bw - 2}" height="${Math.max(1, y(0) - y(v.x))}" rx="2" fill="var(--run${i + 1})" data-tip="${esc(`${this.runs.length > 1 ? `<code>${esc(this.w.replays[i].name)}</code><br>` : ""}${v.n} jobs, on average <b>${num(v.x, 1)}%</b> longer`)}"/>`).join("") + `<text class="soft" x="${L + slot * (k + 0.5)}" y="${H - 28}" text-anchor="middle">${r.l}</text>`).join("")}
            <text class="soft" x="${L + (W - L) / 2}" y="${H - 8}" text-anchor="middle">network groups the job was spread over</text></svg>`;
    },
    /* Rows of bars, one bar a match. rows: [name, [value a match], tip] */
    bars(box, rows, say, label) {
        const two = this.runs.length > 1, W = Math.max(300, box.clientWidth), L = 112, H = two ? 13 : 20, top = Math.max(1e-9, ...rows.flatMap(r => r[1]).map(x => x || 0)); let y = 2;
        box.innerHTML = `<svg width="${W}" height="${rows.length * (H * this.runs.length + 7) + 2}" role="img" aria-label="${label}">${rows.map(([name, values, tip]) => {
            const s = `<text x="0" y="${y + H * values.length / 2 + 4}">${esc(name)}</text>` + values.map((v, i) => v == null ? "" : `<rect x="${L}" y="${y + i * H}" width="${Math.max(1, v / top * (W - L - 70))}" height="${H - 2}" rx="2" fill="var(--run${i + 1})" data-tip="${esc(`${two ? `<code>${esc(this.w.replays[i].name)}</code><br>` : ""}<b>${say(v)}</b>${tip ? `, ${tip[i]}` : ""}`)}"/><text class="soft" x="${L + Math.max(1, v / top * (W - L - 70)) + 5}" y="${y + i * H + H / 2 + 3}">${say(v)}</text>`).join("");
            y += H * values.length + 7; return s;
        }).join("")}</svg>`;
    },
    energy(box) {
        const mwh = (q, N) => q.list.reduce((s, n) => s + N.idle_w[n] + q.intensity * (N.max_w[n] - N.idle_w[n]), 0) * q.perf.run / 3.6e9;
        const rows = APPS.concat(["other"]).map(app => { const q = this.runs.map(r => r.filter(q => q.job.app === app)); return [APP_NAMES[app], q.map((r, i) => r.reduce((s, q) => s + mwh(q, this.w.replays[i].machine.nodes), 0)), q.map(r => `${r.length} jobs`)]; }).filter(r => r[1].some(x => x > 0));
        this.bars(box, rows, v => num(v, v < 1 ? 2 : 1), "Energy by application");
    },
    /* Nodes held over time, by user. The same five users have the same colours in both matches. */
    whose() {
        const held = new Map(), span = (q, r, a, b) => Math.max(0, Math.min(b, q.stop, r.end) - Math.max(a, q.start));
        this.w.replays.forEach(r => r.runs.forEach(q => held.set(q.job.user, (held.get(q.job.user) || 0) + q.count * span(q, r, r.start, r.end))));
        const top = [...held].sort((a, b) => b[1] - a[1]).slice(0, 5).map(x => x[0]), names = top.map(u => `User ${u}`).concat("Everyone else"), color = k => k < 5 ? `var(--c${k + 1})` : "var(--soft)";
        const longest = Math.max(...this.w.replays.map(r => r.end - r.start));
        this.w.replays.forEach((r, i) => {
            const box = $(`a-whose${i}`), W = Math.max(300, box.clientWidth), H = 220, L = 44, B = 26, R = 8, n = Math.max(1, Math.round((W - L - R) / 5 * (r.end - r.start) / longest)), step = (r.end - r.start) / n, bins = Array.from({ length: n }, () => new Float64Array(6));
            r.runs.forEach(q => {
                const k = top.indexOf(q.job.user), a = Math.max(0, Math.floor((q.start - r.start) / step)), b = Math.min(n - 1, Math.floor((Math.min(q.stop, r.end) - r.start) / step));
                for (let t = a; t <= b; t++) bins[t][k < 0 ? 5 : k] += q.count * span(q, r, r.start + t * step, r.start + (t + 1) * step) / step / r.size;
            });
            const w = (W - L - R) * (r.end - r.start) / longest, x = t => L + w * t / n, y = v => 6 + (1 - v) * (H - B - 6), base = new Float64Array(n);
            const layers = names.map((_, k) => { const low = base.slice(); bins.forEach((b, t) => { base[t] += b[k]; }); let up = "", down = ""; for (let t = 0; t < n; t++) { up += `L${x(t).toFixed(1)},${y(base[t]).toFixed(1)}H${x(t + 1).toFixed(1)}`; down = `L${x(t + 1).toFixed(1)},${y(low[t]).toFixed(1)}H${x(t).toFixed(1)}` + down; } return `<path d="M${up.slice(1)}${down}Z" fill="${color(k)}"${k > 4 ? ' fill-opacity=".45"' : ""}/>`; });
            const all = bins.reduce((s, b) => { b.forEach((v, k) => { s[k] += v / n; }); return s; }, new Float64Array(6)), days = ticks(0, longest / 3600);
            $(`a-whose-key${i}`).innerHTML = names.map((m, k) => `<span><i style="background:${color(k)}${k > 4 ? ";opacity:.45" : ""}"></i>${m}, ${num(100 * all[k], 0)}%</span>`).join("");
            box.innerHTML = `<svg width="${W}" height="${H}" role="img" aria-label="Share of the nodes each user holds over time">${[0, 0.5, 1].map(p => `<line x1="${L}" x2="${W - R}" y1="${y(p)}" y2="${y(p)}" stroke="var(--line)"/><text class="soft" x="${L - 7}" y="${y(p) + 4}" text-anchor="end">${p * 100}%</text>`).join("")}${layers.join("")}
                ${days.map(h => `<text class="soft" x="${L + (W - L - R) * h * 3600 / longest}" y="${H - 8}" text-anchor="${h ? "middle" : "start"}">${h ? `${num(h, 0)} h` : "take-over"}</text>`).join("")}
                ${bins.map((b, t) => `<rect x="${x(t)}" y="0" width="${w / n}" height="${H - B}" fill="transparent" data-tip="${esc(`<b>${hours((t + 0.5) * step)} after the take-over</b><br>` + names.map((m, k) => `${m}: ${num(100 * b[k], 0)}%`).join("<br>") + `<br>Empty: ${num(100 * Math.max(0, 1 - b.reduce((s, v) => s + v, 0)), 0)}%`)}"/>`).join("")}</svg>`;
        });
    },
    users(box) {
        const count = new Map(); this.runs[0].forEach(q => count.set(q.job.user, (count.get(q.job.user) || 0) + 1));
        const rows = [...count].sort((a, b) => b[1] - a[1]).slice(0, 10).map(([u, n]) => { const q = this.runs.map(r => r.filter(q => q.job.user === u)); return [`User ${u}`, q.map(r => r.length ? r.reduce((s, q) => s + this.wait(q), 0) / r.length : null), q.map(r => `${r.length} jobs`)]; });
        this.bars(box, rows, hours, "Average wait by user");
    },
    workload() {
        const jobs = this.runs[0], draw = (box, bins, value, label) => {
            const n = bins.map(([, a, b]) => jobs.filter(q => value(q) > a && value(q) <= b).length), W = Math.max(300, box.clientWidth), H = 190, L = 44, B = 26, top = Math.max(1, ...n), slot = (W - L - 8) / bins.length, y = v => 8 + (1 - v / (top * 1.05)) * (H - B - 8);
            box.innerHTML = `<svg width="${W}" height="${H}" role="img" aria-label="${label}">${ticks(0, top * 1.05).filter(t => t % 1 === 0).map(t => `<line x1="${L}" x2="${W - 8}" y1="${y(t)}" y2="${y(t)}" stroke="var(--line)"/><text class="soft" x="${L - 7}" y="${y(t) + 4}" text-anchor="end">${t}</text>`).join("")}${bins.map(([l], i) => `<rect x="${L + slot * i + 2}" y="${y(n[i])}" width="${slot - 4}" height="${y(0) - y(n[i])}" rx="2" fill="var(--faint)" data-tip="<b>${n[i]}</b> jobs"/><text class="soft" x="${L + slot * (i + 0.5)}" y="${H - 8}" text-anchor="middle">${l}</text>`).join("")}</svg>`;
        };
        const sizes = []; for (let a = 0, b = 1; a < this.w.replays[0].size; a = b, b *= this.w.replays[0].size > 1024 ? 4 : 2) sizes.push([a + 1 === b ? b : `≤${b}`, a, b]);
        draw($("a-sizes"), sizes, q => q.count, "Jobs by size");
        draw($("a-runs"), [["≤1 min", 0, 60], ["≤10 min", 60, 600], ["≤30 min", 600, 1800], ["≤1 h", 1800, 3600], ["≤3 h", 3600, 10800], ["≤6 h", 10800, 21600], ["≤12 h", 21600, 43200], ["longer", 43200, 1e12]], q => q.perf.nominal, "Jobs by run time");
    },
    heat() {
        const size = this.w.replays[0].size, sizes = size > 1024 ? [1, 8, 64, 512, 1e9] : [1, 3, 9, 33, 1e9], asks = [0, 1800, 3600 * 2, 3600 * 6, 3600 * 12, 1e12], names = ["≤30 min", "≤2 h", "≤6 h", "≤12 h", "longer"];
        const cells = this.runs.map(r => sizes.slice(0, -1).map((a, i) => asks.slice(0, -1).map((b, k) => { const q = r.filter(q => q.count >= a && q.count < sizes[i + 1] && q.job.walltime > b && q.job.walltime <= asks[k + 1]); return q.length ? [q.reduce((s, q) => s + this.wait(q), 0) / q.length, q.length] : null; })));
        const top = Math.max(60, ...cells.flat(2).filter(Boolean).map(c => c[0])), shade = v => Math.log1p(v / 60) / Math.log1p(top / 60), dark = Paint.theme.dark;
        cells.forEach((grid, i) => {
            const box = $(`a-heat${i}`), W = Math.max(300, box.clientWidth), L = 92, h = 36, w = (W - L) / names.length;
            box.innerHTML = `<svg width="${W}" height="${h * grid.length + 26}" role="img" aria-label="Average wait by size and requested time">${grid.map((row, a) => `<text class="soft" x="${L - 8}" y="${a * h + h / 2 + 4}" text-anchor="end">${sizes[a + 1] > 1e8 ? `${sizes[a]}+` : sizes[a + 1] - 1 === sizes[a] ? sizes[a] : `${sizes[a]}–${sizes[a + 1] - 1}`} nodes</text>` + row.map((c, b) => {
                const s = c ? shade(c[0]) : 0, light = dark ? s > 0.55 : s < 0.5;
                return `<rect x="${L + b * w}" y="${a * h}" width="${w - 2}" height="${h - 2}" rx="2" fill="${c ? Paint.ramp(Paint.theme.warm, s) : "var(--page)"}" ${c ? `data-tip="${c[1]} jobs, average wait <b>${hours(c[0])}</b>"` : ""}/>` + (c ? `<text x="${L + b * w + w / 2 - 1}" y="${a * h + h / 2 + 3}" text-anchor="middle" pointer-events="none" style="fill:${light ? "#18181c" : "#ffffff"}">${hours(c[0])}</text>` : "");
            }).join("")).join("")}${names.map((n, b) => `<text class="soft" x="${L + b * w + w / 2}" y="${h * grid.length + 18}" text-anchor="middle">${n}</text>`).join("")}</svg>`;
        });
    },
    table() {
        const two = this.runs.length > 1, rows = this.runs.flatMap((r, i) => r.map(q => [q, i, this.extra(q)])).sort((a, b) => b[2] - a[2]).slice(0, 10);
        return `<table><thead><tr><th>Job</th>${two ? "<th class=word>Scheduler</th>" : ""}<th class="word">Application</th><th>Nodes</th><th>Groups</th><th>Ran longer by</th><th>Lost node-hours</th><th>Mostly from</th></tr></thead><tbody>${rows.map(([q, i, x]) => { const c = this.w.replays[i].causes(q), top = CAUSES.reduce((a, b) => c[b[0]] > c[a[0]] ? b : a); return `<tr class="open" data-job="${q.job.id}" data-go="${q.start + 1}" tabindex="0"><td>${q.job.id}</td>${two ? `<td class="word"><code>${esc(this.w.replays[i].name)}</code></td>` : ""}<td class="word">${APP_NAMES[q.job.app]}</td><td>${q.count}</td><td>${q.perf.groups}</td><td>${num((q.perf.stretch - 1) * 100, 0)}%</td><td>${num(x, 0)}</td><td>${top[1].toLowerCase()}</td></tr>`; }).join("")}</tbody></table>`;
    },
};
