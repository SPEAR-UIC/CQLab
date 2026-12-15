/* CQLab: drawing. Each function paints one picture on one canvas, from a Replay
   (replay.js) and its state at a moment. They keep nothing but hit areas. */
"use strict";

const APPS = ["halo_cfd", "spectral", "ai_training", "molecular", "ensemble", "analytics", "debug", "all_to_all"];
const APP_NAMES = { halo_cfd: "Grid codes", spectral: "Materials (DFT)", ai_training: "AI model", molecular: "Molecular", ensemble: "Ensemble", analytics: "Analytics", debug: "Debug", all_to_all: "All-to-all", other: "Other" };

const Paint = {
    theme: {},
    /* The page's colours, read once per theme. */
    refresh() {
        const css = getComputedStyle(document.documentElement), v = k => css.getPropertyValue(k).trim();
        this.theme = { dark: document.documentElement.dataset.theme === "dark", surface: v("--surface"), page: v("--page"), line: v("--line"), ink: v("--ink"), soft: v("--soft"), faint: v("--faint"),
            accent: v("--accent"), idle: v("--idle"), bad: v("--critical"), apps: APPS.map((_, i) => v(`--c${i + 1}`)), runs: [1, 2, 3, 4].map(i => v(`--run${i}`)),
            blue: v("--ramp-blue").split(" "), warm: v("--ramp-warm").split(" ") };
        this.sans = v("--sans");
    },
    /* A canvas the width of its box, sharp on any screen. Returns its 2d context in CSS pixels. */
    canvas(c, height) {
        const dpr = Math.min(3, devicePixelRatio || 1), w = Math.max(120, Math.floor(c.parentElement.clientWidth)), h = Math.round(height);
        if (c.width !== Math.round(w * dpr) || c.height !== Math.round(h * dpr)) { c.width = Math.round(w * dpr); c.height = Math.round(h * dpr); c.style.width = w + "px"; c.style.height = h + "px"; }
        const g = c.getContext("2d"); g.setTransform(dpr, 0, 0, dpr, 0, 0); g.clearRect(0, 0, w, h); g.font = `12px ${this.sans}`; g.globalAlpha = 1; g.textAlign = "left"; g.textBaseline = "alphabetic";
        return [g, w, h];
    },
    _ramps: new Map(),
    ramp(colors, x) {                                       // 200 steps are as good as any number, and asked for a million times
        const key = Math.round(200 * Math.min(1, Math.max(0, x))), known = this._ramps.get(colors) || this._ramps.set(colors, []).get(colors);
        return known[key] = known[key] || this._ramp(colors, key / 200);
    },
    _ramp(colors, x) {
        x *= colors.length - 1;
        const i = Math.min(colors.length - 2, Math.floor(x)), f = x - i, a = this.rgb(colors[i]), b = this.rgb(colors[i + 1]);
        return `rgb(${a.map((v, k) => Math.round(v + (b[k] - v) * f)).join(",")})`;
    },
    _rgb: {},
    rgb(hex) { return this._rgb[hex] = this._rgb[hex] || [1, 3, 5].map(i => parseInt(hex.slice(i, i + 2), 16)); },
    /* Only to tell neighbours apart: the colour itself means nothing. */
    tint(n) { const h = (n * 137.508) % 360, l = [0.62, 0.7, 0.55][n % 3]; return `oklch(${this.theme.dark ? l - 0.04 : l + 0.04} 0.11 ${h.toFixed(0)})`; },
    /* The same, as numbers, for pictures made pixel by pixel. */
    parts(color) { return color[0] === "#" ? this.rgb(color) : color.match(/[\d.]+/g).slice(0, 3).map(Number); },
    load(x) { return x > 1 ? this.theme.bad : this.ramp(this.theme.blue, 0.12 + 0.8 * x); },
};

/* What a node's colour can stand for. value() gives 0..1 for a scale, or a colour. */
const COLORINGS = {
    app: { label: "Application", color: (r) => { const i = APPS.indexOf(r.job.app); return i < 0 ? Paint.theme.faint : Paint.theme.apps[i]; }, say: r => APP_NAMES[r.job.app] || "unknown" },
    job: { label: "Job", color: r => Paint.tint(r.job.id), say: r => `job ${r.job.id}` },
    user: { label: "User", color: r => Paint.tint(r.job.user), say: r => `user ${r.job.user}` },
    wait: { label: "How long it waited", ramp: "warm", of: (r) => Math.log1p((r.start - r.ready) / 60) / Math.log1p(2880), ends: ["not at all", "2 days"] },
    slow: { label: "How much it is slowed", ramp: "warm", of: r => r.perf ? (r.perf.stretch - 1) / 0.6 : 0, ends: ["0%", "60% longer"] },
    net: { label: "Network traffic", ramp: "blue", of: (r, n, m) => (r.job.net_gbs || 0) / m.netTop, ends: ["none", "most"] },
    files: { label: "File traffic", ramp: "blue", of: (r, n, m) => (r.job.io_gbs || 0) / m.ioTop, ends: ["none", "most"] },
    memory: { label: "Memory in use", ramp: "blue", of: (r, n, m) => m.nodes.memory_mb[n] ? r.job.mem_per_node_mb / m.nodes.memory_mb[n] : 0, ends: ["0%", "100%"] },
    power: { label: "Power drawn", ramp: "warm", node: (s, n, m) => (s.nodeWatts[n] - m.nodes.idle_w[n]) / (m.nodes.max_w[n] - m.nodes.idle_w[n]), ends: ["idle", "full"] },
    heat: { label: "Temperature", ramp: "warm", node: (s, n, m) => s.temps ? (s.temps[n] - 25) / ((m.thermal ? m.thermal.throttle_c : 90) - 25) : 0, ends: ["25 °C", "throttling"], needs: m => m.thermal },
    speed: { label: "Node speed", ramp: "blue", node: (s, n, m) => (m.nodes.speed[n] - m.slowest) / Math.max(1e-6, m.fastest - m.slowest), ends: ["slowest", "fastest"] },
};

const Draw = {
    /* Facts about a machine the colourings need, worked out once. */
    prepare(replay) {
        const m = replay.machine; if (m.netTop) return;
        m.netTop = Math.max(1e-9, ...replay.rec.jobs.map(j => j.net_gbs || 0)); m.ioTop = Math.max(1e-9, ...replay.rec.jobs.map(j => j.io_gbs || 0));
        m.slowest = m.nodes.speed.reduce((a, b) => Math.min(a, b)); m.fastest = m.nodes.speed.reduce((a, b) => Math.max(a, b));
    },
    nodeColor(how, replay, s, n) {
        const m = replay.machine, r = s.owner[n] < 0 ? null : replay.runs[s.owner[n]];
        if (how.node) return Paint.ramp(Paint.theme[how.ramp], how.node(s, n, m));
        if (!r) return Paint.theme.idle;
        return how.color ? how.color(r) : Paint.ramp(Paint.theme[how.ramp], how.of(r, n, m));
    },

    /* ── The node grid: one cell a node, one block a network group ───────── */
    grid(canvas, replay, s, o) {
        canvas.style.marginTop = "";
        this.prepare(replay);
        const blocks = replay.groups, biggest = Math.max(...blocks.map(b => b.length)), cols = Number.isInteger(Math.log2(biggest)) ? 2 ** Math.ceil(Math.log2(biggest) / 2) : Math.ceil(Math.sqrt(biggest * 1.4));
        const rows = Math.ceil(biggest / cols), W = Math.max(120, canvas.parentElement.clientWidth), many = blocks.length > 24, head = many ? 0 : 17, gap = blocks.length > 200 ? 3 : many ? 6 : 14;
        const fit = blocks.map((_, i) => { const k = i + 1, lines = Math.ceil(blocks.length / k); return { k, empty: lines * k - blocks.length, cell: Math.min(34, (W - gap * i) / (k * cols), ((o.height || 420) - lines * (head + gap)) / (lines * rows)) }; });
        const best = Math.max(...fit.map(f => f.cell));     // nearly the largest cells, in the fullest rows
        let { cell, k: across } = fit.filter(f => f.cell >= best * 0.8).reduce((a, b) => b.empty < a.empty || (b.empty === a.empty && b.cell > a.cell) ? b : a);
        cell = Math.max(0.4, Math.min(34, cell)); if (cell > 4) cell = Math.floor(cell * 2) / 2;
        const down = Math.ceil(blocks.length / across), [g, w] = Paint.canvas(canvas, down * (rows * cell + head + gap) - gap + 2), T = Paint.theme;
        const left = Math.max(0, (w - across * cols * cell - (across - 1) * gap) / 2), seam = cell > 12 ? 2 : cell > 5 ? 1 : 0.5, how = COLORINGS[o.color] || COLORINGS.app;
        const at = new Float32Array(replay.size * 2);
        const paint = this.painter(g, how, replay, s, o);
        blocks.forEach((nodes, b) => {
            const x0 = left + (b % across) * (cols * cell + gap), y0 = Math.floor(b / across) * (rows * cell + head + gap) + head;
            if (head) {
                g.fillStyle = o.group === b ? T.accent : T.soft; g.font = `${o.group === b ? 700 : 500} 11.5px ${Paint.sans}`; g.textAlign = "left"; g.fillText(`Group ${b}`, x0, y0 - 5);
                const u = s.links[b]; if (u != null && cols * cell > 110) { g.textAlign = "right"; g.fillStyle = u > 1 ? T.bad : T.soft; g.fillText(`link ${Math.round(u * 100)}%`, x0 + cols * cell - seam, y0 - 5); }
            }
            paint(nodes, cols, x0, y0, cell, cell, seam, at, b);
        });
        g.globalAlpha = 1;
        canvas.hit = this.finder(replay, at, cell, cell);
    },
    finder: (replay, at, w, h) => (px, py) => { for (let n = 0; n < replay.size; n++) if (px >= at[2 * n] && px < at[2 * n] + w && py >= at[2 * n + 1] && py < at[2 * n + 1] + h) return n; return -1; },

    /* Cells in rows of `cols`, one a node. Those of one job run together; a seam parts them from the next. */
    painter(g, how, replay, s, o) {
        const T = Paint.theme, focus = o.job != null || o.app || o.group != null;
        return (nodes, cols, x0, y0, cw, ch, seam, at, b) => {
            const own = s.owner, same = (i, j) => j < nodes.length && own[nodes[i]] >= 0 && own[nodes[i]] === own[nodes[j]], N = replay.machine.nodes.group;
            for (let i = 0; i < nodes.length;) {
                const n = nodes[i], c = i % cols, x = x0 + c * cw, y = y0 + Math.floor(i / cols) * ch, run = own[n] < 0 ? null : replay.runs[own[n]];
                at[2 * n] = x; at[2 * n + 1] = y;
                let k = 1; const d = same(i, i + cols) ? 0 : seam;
                // Neighbours that look the same are one block: most of a large machine is a few large jobs.
                if (!how.node && !s.down[n] && !o.chosen) while (c + k < cols && i + k < nodes.length && own[nodes[i + k]] === own[n] && !s.down[nodes[i + k]] && (run || !seam) && (same(i + k, i + k + cols) ? 0 : seam) === d && (!how.of || replay.machine.nodes.memory_mb[nodes[i + k]] === replay.machine.nodes.memory_mb[n])) { at[2 * nodes[i + k]] = x + k * cw; at[2 * nodes[i + k] + 1] = y; k++; }
                if (focus) g.globalAlpha = (o.job != null && !(run && run.job.id === o.job)) || (o.group != null && o.group !== N[n]) || (o.app && !(run && run.job.app === o.app)) ? 0.22 : 1;
                const r = c + k < cols && same(i + k - 1, i + k) ? 0 : seam;
                g.fillStyle = s.down[n] ? T.page : this.nodeColor(how, replay, s, n); g.fillRect(x, y, k * cw - r, ch - d);
                if (s.down[n]) { g.globalAlpha = 1; if (cw > 3 && ch > 3) { g.strokeStyle = T.bad; g.lineWidth = Math.max(1, Math.min(cw, ch) / 10); g.beginPath(); g.moveTo(x + cw * 0.22, y + ch * 0.22); g.lineTo(x + cw * 0.72, y + ch * 0.72); g.moveTo(x + cw * 0.72, y + ch * 0.22); g.lineTo(x + cw * 0.22, y + ch * 0.72); g.stroke(); } else { g.fillStyle = T.bad; g.fillRect(x, y, Math.max(1, cw - seam), Math.max(1, ch - seam)); } }
                if (o.chosen && o.chosen.has(n)) { g.globalAlpha = 1; g.strokeStyle = T.ink; g.lineWidth = 2; g.strokeRect(x + 1, y + 1, cw - seam - 2, ch - seam - 2); }
                i += k;
            }
            g.globalAlpha = 1;
        };
    },

    /* ── The machine room: cabinets in their rows, seen from the front ─────
       What is inside a cabinet is drawn as it is built: chassis, blades side by side, the nodes of a
       blade one above the other. The colour under a cabinet is the load on its way out. */
    room(replay) {
        if (replay.roomPlan) return replay.roomPlan;
        const f = replay.machine.floor, N = replay.machine.nodes.rack, racks = []; N.forEach((r, n) => { (racks[r] = racks[r] || []).push(n); });
        const cols = f.chassis[0] * f.slots, deep = r => Math.ceil(r.length / (cols * f.chassis[1])) * f.chassis[1], rows = [];
        // Rows as given, or as even as they can be; what an upgrade adds stands in rows of its own.
        let k = 0; const lengths = Array.isArray(f.rows) ? f.rows : Array.from({ length: f.rows }, (_, i) => Math.ceil(((f.cabinets || racks.length) - i) / f.rows));
        for (const n of lengths) { rows.push(racks.slice(k, k + n)); k += n; }
        const usual = Math.max(...lengths); while (k < racks.length) { rows.push(racks.slice(k, k + usual)); k += usual; }
        return replay.roomPlan = { racks, rows: rows.filter(r => r.length), cols, deep, cdu: f.cdu };
    },
    floor(canvas, replay, s, o) {
        this.prepare(replay);
        const p = this.room(replay), W = Math.max(120, canvas.parentElement.clientWidth), T = Paint.theme, units = row => row.length + (p.cdu ? Math.ceil(row.length / p.cdu) * 0.5 : 0), widest = Math.max(...p.rows.map(units));
        const labels = p.rows.length > 1 && W > 420 ? 42 : 0, over = 34, gap = widest > 24 ? 2 : widest > 12 ? 3 : 8, box = (W - labels - gap * Math.max(...p.rows.map(row => row.length + (p.cdu ? Math.ceil(row.length / p.cdu) : 0)))) / widest, pad = box > 60 ? 3 : 1;
        const deep = p.rows.map(r => Math.max(...r.map(p.deep))), tall = deep.reduce((a, b) => a + b, 0), cw = (Math.min(box, 260) - 2 * pad) / p.cols, foot = 5, aisle = p.rows.length > 5 ? 12 : 22, head = box > 64 ? 15 : 0;
        // A real cabinet is about twice as high as wide; less where that would not fit.
        const shape = row => 1.9 * p.cols * cw / deep[row], fit = ((o.height || 420) - p.rows.length * (2 * pad + foot + aisle + head)) / tall, ch = deep.map((_, i) => Math.max(1, Math.min(shape(i), Math.max(fit, cw * 0.6), 30)));
        const H = p.rows.reduce((h, _, i) => h + deep[i] * ch[i] + 2 * pad + foot + head + aisle, 0) - aisle + 4 + over, [g, w] = Paint.canvas(canvas, H), how = COLORINGS[o.color] || COLORINGS.app, at = new Float32Array(replay.size * 2), paint = this.painter(g, how, replay, s, o), G = replay.machine.nodes.group;
        const seam = cw > 12 && ch[0] > 8 ? 2 : cw > 4 ? 1 : 0.4, full = Math.min(box, 260), sizes = new Float32Array(replay.size);
        canvas.style.marginTop = `${-over}px`;               // room above the first row, for lines between cabinets
        let y = 2 + over, id = 0;
        p.rows.forEach((row, r) => {
            const high = deep[r] * ch[r] + 2 * pad; let x = labels;
            if (labels) { g.fillStyle = T.soft; g.font = `500 11px ${Paint.sans}`; g.textAlign = "left"; g.fillText(`Row ${r + 1}`, 0, y + head + high / 2 + 4); }
            row.forEach((nodes, k) => {
                if (p.cdu && k % p.cdu === 0) {                // the cooling unit of the cabinets that follow
                    const c = full * 0.5; g.globalAlpha = 0.55; g.fillStyle = T.line; g.fillRect(x + c * 0.14, y + head, c * 0.72, high); g.globalAlpha = 1;
                    if (c > 22) { g.fillStyle = T.soft; g.font = `500 10px ${Paint.sans}`; g.textAlign = "center"; g.fillText("cooling", x + c / 2, y + head + high / 2 + 3, c * 0.7); }
                    x += c + gap;
                }
                const b = G[nodes[0]], lit = o.group != null && nodes.some(n => G[n] === o.group), top = y + head + high - 2 * pad - p.deep(nodes) * ch[r];
                g.fillStyle = T.page; g.fillRect(x, top, full, p.deep(nodes) * ch[r] + 2 * pad); g.strokeStyle = lit ? T.accent : T.line; g.lineWidth = lit ? 2 : 1; g.strokeRect(x + 0.5, top + 0.5, full - 1, p.deep(nodes) * ch[r] + 2 * pad - 1);
                if (head) { g.fillStyle = lit ? T.accent : T.soft; g.font = `500 11px ${Paint.sans}`; g.textAlign = "left"; g.fillText(`Cabinet ${id}`, x, top - 4); const u = s.links[b]; if (u != null && full > 120) { g.textAlign = "right"; g.fillStyle = u > 1 ? T.bad : T.soft; g.fillText(`link ${Math.round(u * 100)}%`, x + full, top - 4); } }
                paint(this.slots(nodes, p, replay.machine.floor), p.cols, x + pad, top + pad, cw, ch[r], seam, at, b); for (const n of nodes) sizes[n] = ch[r];
                if (replay.machine.grouped) { const inside = [...new Set(nodes.map(n => G[n]))], part = full / inside.length; inside.forEach((c, i) => { const u = s.links[c] || 0, at = x + i * part, long = part - (i + 1 < inside.length ? 1 : 0); g.fillStyle = T.idle; g.fillRect(at, y + head + high + 2, long, foot - 2); if (u > 0.004) { g.fillStyle = Paint.load(u); g.fillRect(at, y + head + high + 2, long * Math.min(1, u), foot - 2); } }); }
                id++;
                x += full + gap;
            });
            y += high + foot + head + aisle;
        });
        if (o.job != null || o.group != null) this.cables(g, replay, s, o, replay.groups.map((all, c) => { const run = o.job != null && s.running.find(r => r.job.id === o.job), own = run ? run.list.filter(n => G[n] === c) : [], nodes = own.length ? own : all; let X = 0, Y = 0; for (const n of nodes) { X += at[2 * n] + cw / 2; Y += at[2 * n + 1] + sizes[n] / 2; } return [X / nodes.length, Y / nodes.length]; }));
        canvas.hit = (px, py) => { for (let n = 0; n < replay.size; n++) if (px >= at[2 * n] && px < at[2 * n] + cw && py >= at[2 * n + 1] && py < at[2 * n + 1] + sizes[n]) return n; return -1; };
    },
    /* Node numbers run through a chassis blade by blade; the picture has the chassis side by side. */
    slots(nodes, p, f) {
        const [across, down] = f.chassis, a = Math.ceil(nodes.length / (p.cols * down)), each = f.slots * a; if (across === 1 && a === 1) return nodes;
        if (nodes.placed) return nodes.placed;
        const out = new Array(p.cols * down * a).fill(-1);
        nodes.forEach((n, i) => { const c = Math.floor(i / each), k = i % each, slot = Math.floor(k / a), up = k % a, row = Math.floor(c / across) * a + up; out[row * p.cols + (c % across) * f.slots + slot] = n; });
        // A cabinet that is not full has gaps at its end; they close up, so that every place drawn is a node.
        return nodes.placed = nodes.length === out.length ? out : nodes;
    },
    /* What the chosen job, or everybody in the chosen group, sends between cabinets. */
    cables(g, replay, s, o, middle) {
        const m = replay.machine;
        const sum = new Map(); for (const r of s.running) if (o.job == null || r.job.id === o.job) for (const [a, b, x] of replay.flows(r)) if (o.job != null || a === o.group || b === o.group) { const k = `${a},${b}`; sum.set(k, (sum.get(k) || 0) + x); }
        const room = Math.max(1e-9, ...m.uplink_gbs || [1]), all = [...sum].sort((a, b) => b[1] - a[1]).slice(0, 300);
        g.strokeStyle = Paint.theme.accent; g.lineCap = "round";
        for (const [k, x] of all) {
            const [[x1, y1], [x2, y2]] = k.split(",").map(c => middle[Number(c)]);
            g.globalAlpha = all.length > 60 ? 0.3 : 0.6; g.lineWidth = Math.max(0.6, Math.min(8, Math.sqrt(x / room) * 8)); g.beginPath(); g.moveTo(x1, y1); g.quadraticCurveTo((x1 + x2) / 2, Math.min(y1, y2) - Math.min(60, 10 + Math.abs(x1 - x2) / 6), x2, y2); g.stroke();
        }
        g.globalAlpha = 1;
    },

    /* ── The network: groups on a ring, and what they send each other ────── */
    network(canvas, replay, s, o) {
        this.prepare(replay);
        const m = replay.machine, G = replay.groups.length, T = Paint.theme, W = Math.max(120, canvas.parentElement.clientWidth), H = Math.min(o.height || 420, W * 0.86) + 34;
        const [g, w] = Paint.canvas(canvas, H), cx = w / 2, cy = (H - 34) / 2, names = G <= 26, R = Math.min(cx - (names ? 44 : 10), cy - (names ? 20 : 8)), ring = Math.max(7, R * 0.085), inner = R - ring - 3;
        const step = 2 * Math.PI / G, angle = i => -Math.PI / 2 + (i + 0.5) * step, on = (i, r) => [cx + r * Math.cos(angle(i)), cy + r * Math.sin(angle(i))], tree = m.topology === "fat_tree";
        // Who sends how much to whom.
        const sum = new Map(), mine = new Map(), pick = r => (o.job != null && r.job.id === o.job) || (o.app && r.job.app === o.app);
        for (const r of s.running) for (const [a, b, x] of replay.flows(r)) { const k = a * G + b; sum.set(k, (sum.get(k) || 0) + x); if (pick(r)) mine.set(k, (mine.get(k) || 0) + x); }
        const room = Math.max(1e-9, ...m.uplink_gbs || [1]), focus = o.job != null || !!o.app, thin = Math.min(1, Math.sqrt(26 / G)), wide = x => Math.max(0.5, Math.min(16, Math.sqrt(x / room) * 15) * thin);
        const dots = (x, path, color) => {                  // traffic on the move
            if (o.phase == null) return;
            const count = Math.max(1, Math.min(5, Math.round(wide(x) / 3)));
            g.fillStyle = color;
            for (let k = 0; k < count; k++) for (const way of [0, 1]) { let f = (o.phase + k / count + way * 0.5 / count) % 1; if (way) f = 1 - f; const [px, py] = path(f); g.beginPath(); g.arc(px, py, Math.max(1.3, wide(x) / 5), 0, 7); g.fill(); }
        };
        const chord = (a, b, x, color, alpha, move) => {
            const [x1, y1] = on(a, inner), [x2, y2] = on(b, inner), far = Math.min(Math.abs(a - b), G - Math.abs(a - b)) / (G / 2), bend = 0.72 * (1 - far) + 0.06, qx = cx + (((x1 + x2) / 2) - cx) * bend, qy = cy + (((y1 + y2) / 2) - cy) * bend;
            g.globalAlpha = alpha; g.strokeStyle = color; g.lineWidth = wide(x); g.lineCap = "round"; g.beginPath(); g.moveTo(x1, y1); g.quadraticCurveTo(qx, qy, x2, y2); g.stroke(); g.globalAlpha = 1;
            if (move) dots(x, f => [(1 - f) ** 2 * x1 + 2 * f * (1 - f) * qx + f * f * x2, (1 - f) ** 2 * y1 + 2 * f * (1 - f) * qy + f * f * y2], color);
        };
        const spoke = (a, x, color, alpha, move) => {
            const [x1, y1] = on(a, inner), [x2, y2] = [cx + (x1 - cx) * 0.2, cy + (y1 - cy) * 0.2];
            g.globalAlpha = alpha; g.strokeStyle = color; g.lineWidth = Math.min(wide(x), step * inner * 0.4); g.beginPath(); g.moveTo(x1, y1); g.lineTo(x2, y2); g.stroke(); g.globalAlpha = 1;
            if (move) dots(x, f => [x1 + (x2 - x1) * f, y1 + (y2 - y1) * f], color);
        };
        const layer = (flows, strong) => {
            if (tree) {                                     // everything between groups climbs to the core
                const up = new Array(G).fill(0); flows.forEach((x, k) => { up[Math.floor(k / G)] += x; up[k % G] += x; });
                up.forEach((x, a) => { if (x > 0) spoke(a, x, strong ? T.accent : T.faint, strong ? 0.95 : focus ? 0.18 : 0.25 + 0.4 * Math.min(1, x / room), (strong || !focus) && (G <= 40 || a % Math.ceil(G / 40) === 0)); });
            } else {
                const all = [...flows].sort((p, q) => q[1] - p[1]).slice(0, 500).reverse();
                all.forEach(([k, x], i) => chord(Math.floor(k / G), k % G, x, strong ? T.accent : T.faint, strong ? 0.85 : focus ? 0.12 : 0.38 * Math.max(0.4, thin), (strong || !focus) && all.length - i <= 70));
            }
        };
        let over = null;
        if (m.grid) over = this.lattice(g, replay, s, o, cx, cy, Math.min(cx, w / 2) - 14, cy - 12); else { layer(sum, false); if (focus) layer(mine, true); }
        if (tree) { g.fillStyle = T.surface; g.strokeStyle = T.faint; g.lineWidth = 2; g.beginPath(); g.arc(cx, cy, R * 0.19, 0, 7); g.fill(); g.stroke(); g.fillStyle = T.soft; g.textAlign = "center"; g.fillText("core", cx, cy + 4); }
        if (m.netTop <= 1e-9 && m.grouped) { g.fillStyle = T.soft; g.textAlign = "center"; g.fillText("Nothing is known of these jobs' traffic.", cx, cy + 4); }
        // The ring: each group's way out, coloured by how full it is.
        const pad = Math.min(0.02, step * 0.1);
        for (let i = 0; i < G && !m.grid; i++) {
            const a0 = angle(i) - step / 2 + pad, a1 = angle(i) + step / 2 - pad, u = s.links[i] || 0;
            g.globalAlpha = o.group != null && o.group !== i ? 0.3 : 1;
            g.strokeStyle = T.idle; g.lineWidth = ring; g.lineCap = "butt"; g.beginPath(); g.arc(cx, cy, R - ring / 2, a0, a1); g.stroke();
            if (u > 0.002) { g.strokeStyle = Paint.load(u); g.beginPath(); g.arc(cx, cy, R - ring / 2, a0, a0 + (a1 - a0) * Math.min(1, u)); g.stroke(); }
            if (names) {
                const [x, y] = on(i, R + 13); g.textAlign = Math.abs(Math.cos(angle(i))) < 0.25 ? "center" : Math.cos(angle(i)) > 0 ? "left" : "right";
                g.fillStyle = u > 1 ? T.bad : T.soft; g.font = `${u > 1 ? 700 : 500} 11.5px ${Paint.sans}`; g.fillText(G <= 12 ? `${i}: ${Math.round(u * 100)}%` : i, x, y + 4);
            }
            g.globalAlpha = 1;
        }
        // The file system: one pipe everybody shares.
        if (m.file_system_gbs > 0) {
            const x0 = Math.max(0, cx - 170), x1 = Math.min(w, cx + 170), y = H - 12, label = `Files ${Math.round(s.files * 100)}%`, from = x0 + 74;
            g.font = `500 11.5px ${Paint.sans}`; g.textAlign = "left"; g.fillStyle = s.files > 1 ? T.bad : T.soft; g.fillText(label, x0, y + 4);
            g.lineCap = "round"; g.lineWidth = 9; g.strokeStyle = T.idle; g.beginPath(); g.moveTo(from, y); g.lineTo(x1 - 5, y); g.stroke();
            if (s.files > 0.01) {
                const to = from + (x1 - 5 - from) * Math.min(1, s.files); g.strokeStyle = Paint.load(s.files); g.beginPath(); g.moveTo(from, y); g.lineTo(to, y); g.stroke();
                if (o.phase != null) { g.fillStyle = T.surface; for (let k = 0; k < 6; k++) { const f = (o.phase + k / 6) % 1; g.beginPath(); g.arc(from + (to - from) * f, y, 1.7, 0, 7); g.fill(); } }
            }
        }
        canvas.hit = over || ((px, py) => { const d = Math.hypot(px - cx, py - cy); if (d < inner - 4 || d > R + 26) return -1; let a = Math.atan2(py - cy, px - cx) + Math.PI / 2; if (a < 0) a += 2 * Math.PI; return Math.min(G - 1, Math.floor(a / step)); });
    },

    /* Torus and hypercube: the groups where they stand in the grid, and every link as full as it is. Links around the edge are
       drawn as stubs at both ends. */
    lattice(g, replay, s, o, cx, cy, rx, ry) {
        const W = replay.wires, T = Paint.theme, G = replay.groups.length, cube = replay.machine.topology === "hypercube", deep = cube ? 0.36 : Math.min(0.34, 0.8 / Math.max(1, W.size[2] - 1));
        const out = cube ? Array.from({ length: W.D }, (_, d) => d === 0 ? [1, 0] : d === 1 ? [0, 1] : d === 2 ? [deep, -deep] : d % 2 ? [1.95 * 2 ** ((d - 3) / 2), 0] : [0, 1.95 * 2 ** ((d - 4) / 2)]) : [[1, 0], [0, 1], [deep, -deep]];
        const flat = Array.from({ length: W.places }, (_, i) => W.at(i).reduce(([x, y], k, d) => [x + k * out[d][0], y + k * out[d][1]], [0, 0])), xs = flat.map(p => p[0]), ys = flat.map(p => p[1]), x0 = Math.min(...xs), x1 = Math.max(...xs), y0 = Math.min(...ys), y1 = Math.max(...ys);
        const stub = cube ? 0.1 : 0.34, unit = Math.min(2 * rx / (x1 - x0 + 2 * stub + 0.2), 2 * ry / (y1 - y0 + 2 * stub + 0.2)), on = flat.map(([x, y]) => [cx + (x - (x0 + x1) / 2) * unit, cy + (y - (y0 + y1) / 2) * unit]), R = Math.max(3, Math.min(15, unit * 0.13));
        const focus = o.job != null || !!o.app, mine = new Float64Array(W.count); if (focus) for (const r of s.running) if (r.job.id === o.job || (o.app && r.job.app === o.app)) for (const [l, x] of r.uplinks) mine[l] += x / W.gbs(l);
        const move = [];
        const stroke = (a, b, u, own, full) => {
            const dim = focus && own <= 0 || o.group != null && !full.includes(o.group); g.globalAlpha = dim ? 0.3 : 1; g.lineCap = "round"; g.strokeStyle = u > 0.002 ? own > 0 ? T.accent : Paint.load(Math.min(u, 1.01)) : T.line; g.lineWidth = u > 0.002 ? 1.5 + Math.min(1.3, u) * Math.min(5, R * 0.7) : 1.2;
            g.beginPath(); g.moveTo(...a); g.lineTo(...b); g.stroke(); g.globalAlpha = 1; if (u > 0.02 && !dim) move.push([a, b, u, own]);
        };
        for (let d = W.D - 1; d >= 0; d--) for (let i = 0; i < W.places; i++) {
            const k = W.at(i)[d], n = W.size[d]; if (n < 2 || (n === 2 && k)) continue;
            const j = W.next(i, d, 0), up = W.ways * i + 2 * d, down = W.ways * j + 2 * d + 1, pair = n === 2 ? [up, up + 1, down, down - 1] : [up, down], u = Math.max(...pair.map(l => s.wires[l])), own = Math.max(...pair.map(l => mine[l])), a = on[i], b = on[j];
            if (n > 2 && k === n - 1) { const e = [out[d][0] * unit * stub, out[d][1] * unit * stub]; stroke(a, [a[0] + e[0], a[1] + e[1]], u, own, [i, j]); stroke(b, [b[0] - e[0], b[1] - e[1]], u, own, [i, j]); } else stroke(a, b, u, own, [i, j]);
        }
        if (o.phase != null && move.length <= 400) { g.fillStyle = T.ink; move.sort((p, q) => q[2] - p[2]).slice(0, 90).forEach(([a, b, u]) => { for (const way of [0, 1]) { let f = (o.phase + way * 0.5) % 1; if (way) f = 1 - f; g.globalAlpha = 0.55; g.beginPath(); g.arc(a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f, 1 + Math.min(1.4, u), 0, 7); g.fill(); } }); g.globalAlpha = 1; }
        for (let i = 0; i < W.places; i++) {
            const [x, y] = on[i], here = i < G, busy = here ? replay.groups[i].reduce((k, n) => k + (s.owner[n] >= 0), 0) / replay.groups[i].length : 0;
            g.globalAlpha = o.group != null && o.group !== i ? 0.45 : 1; g.beginPath(); g.arc(x, y, here ? R : R * 0.4, 0, 7); g.fillStyle = here ? T.surface : T.idle; g.fill(); g.strokeStyle = o.group === i ? T.accent : T.soft; g.lineWidth = o.group === i ? 2.5 : 1.2; g.stroke();
            if (busy > 0) { g.beginPath(); g.moveTo(x, y); g.arc(x, y, R - 1.5, -Math.PI / 2, -Math.PI / 2 + 2 * Math.PI * busy); g.closePath(); g.fillStyle = T.faint; g.fill(); }
            if (here && R >= 8) { g.fillStyle = T.ink; g.font = `600 ${Math.min(11, R)}px ${Paint.sans}`; g.textAlign = "center"; g.fillText(i, x, y + R * 0.36); }
            g.globalAlpha = 1;
        }
        return (px, py) => { let best = -1, near = Math.max(14, R * 2) ** 2; on.forEach(([x, y], i) => { const d = (px - x) ** 2 + (py - y) ** 2; if (i < G && d < near) { near = d; best = i; } }); return best; };
    },

    /* ── The queue: a block a job, wide = time asked for, tall = nodes ───── */
    queue(canvas, replay, s, o) {
        const [g, w, h] = Paint.canvas(canvas, o.height || 64), T = Paint.theme, waiting = replay.waiting(s.t), how = COLORINGS[o.color] || COLORINGS.app, areas = [];
        let x = 0, shown = 0;
        for (const r of waiting) {
            const bw = 5 + 46 * Math.min(1, Math.sqrt(r.job.walltime / 86400)), bh = 5 + (h - 8) * Math.sqrt(r.count / replay.size);
            if (x + bw > w - 70 && shown < waiting.length - 1) break;
            g.globalAlpha = (o.job != null && o.job !== r.job.id) || (o.app && o.app !== r.job.app) ? 0.25 : 1;
            g.fillStyle = how.color ? how.color(r) : COLORINGS.app.color(r); g.beginPath(); g.roundRect(x, h - bh, bw, bh, 2); g.fill();
            areas.push([x, bw, r]); x += bw + 3; shown++;
        }
        g.globalAlpha = 1; g.fillStyle = T.soft;
        if (!waiting.length) g.fillText("Nobody is waiting.", 0, h - 6); else if (shown < waiting.length) g.fillText(`+${waiting.length - shown} more`, x + 4, h - 4);
        canvas.hit = px => { const a = areas.find(([x0, bw]) => px >= x0 && px <= x0 + bw + 3); return a ? a[2] : null; };
        return waiting.length;
    },

    /* ── The schedule: every job as a block over time and nodes ──────────── */
    schedule(canvas, replay, from, to, o) {
        const [g, w, h] = Paint.canvas(canvas, o.height || 220), T = Paint.theme, L = o.left, how = COLORINGS[o.color] || COLORINGS.app, s = { owner: [] };
        const order = new Int32Array(replay.size); let k = 0; const marks = [];
        replay.groups.forEach(b => { marks.push(k); b.forEach(n => { order[n] = k++; }); });
        const x = t => L + (t - from) / (to - from) * (w - L), px = h / replay.size;
        g.fillStyle = T.idle; g.fillRect(L, 0, w - L, h);
        g.save(); g.beginPath(); g.rect(L, 0, w - L, h); g.clip();
        for (const r of replay.runs) {
            const stop = Math.min(r.stop, replay.seen); if (r.start > to || stop < from) continue;
            const x0 = x(r.start), bw = Math.max(0.8, x(stop) - x0 - (x(stop) - x0 > 4 ? 1 : 0));
            g.globalAlpha = (o.job != null && o.job !== r.job.id) || (o.app && o.app !== r.job.app) ? 0.15 : r.counted || r.start < replay.start ? 1 : 0.45;
            g.fillStyle = how.color ? how.color(r) : how.of ? Paint.ramp(T[how.ramp], how.of(r, r.nodes[0][0], replay.machine)) : COLORINGS.app.color(r);
            for (const [a, b] of r.nodes) { const y = order[a] * px, bh = (b - a + 1) * px; g.fillRect(x0, y, bw, Math.max(0.7, bh - (bh > 3 ? 0.8 : 0))); }
        }
        g.globalAlpha = 1;
        for (const v of replay.rec.windows) if (v.kind !== "reservation") { g.fillStyle = T.bad; v.nodes.forEach(([a, b]) => g.fillRect(x(v.start), order[a] * px, Math.max(1, x(v.end ?? replay.seen) - x(v.start)), Math.max(1.5, (b - a + 1) * px))); }
        if (replay.start > from) { g.fillStyle = T.surface; g.globalAlpha = 0.55; g.fillRect(L, 0, x(replay.start) - L, h); g.globalAlpha = 1; }
        g.restore();
        if (replay.groups.length <= 24) { g.strokeStyle = T.surface; g.lineWidth = 1; marks.slice(1).forEach(q => { g.beginPath(); g.moveTo(L, q * px); g.lineTo(w, q * px); g.stroke(); }); g.fillStyle = T.soft; g.textAlign = "right"; g.font = `500 11px ${Paint.sans}`; marks.forEach((q, i) => { if (h / marks.length >= 13) g.fillText(`Group ${i}`, L - 7, (q + replay.groups[i].length / 2) * px + 4); }); }
        canvas.hit = (mx, my) => {
            const t = from + (mx - L) / (w - L) * (to - from), n = my / px; if (mx < L) return null;
            return replay.runs.find(r => r.start <= t && t < Math.min(r.stop, replay.seen) && r.nodes.some(([a, b]) => order[a] <= n && n < order[a] + b - a + 1)) || null;
        };
    },

    /* ── Every link over time: one row a group, the colour how full it is ── */
    links(canvas, replay, from, to, o) {
        const [g, w, h] = Paint.canvas(canvas, o.height || 96), T = Paint.theme, L = o.left, loads = replay.loads(), G = replay.groups.length, wide = Math.max(1, Math.floor(w - L));
        const tones = Array.from({ length: 102 }, (_, i) => Paint.parts(i === 0 ? T.idle : Paint.load(i / 100))), small = document.createElement("canvas"); small.width = wide; small.height = G;
        const s = small.getContext("2d"), img = s.createImageData(wide, G);
        for (let k = 0; k < G; k++) {
            const { at, v } = loads[k]; let i = Replay.index(at, from);
            for (let x = 0; x < wide; x++) {                // the fullest it got within this pixel
                const end = from + (x + 1) / wide * (to - from); let u = i < 0 || from + x / wide * (to - from) > replay.seen ? 0 : v[i]; while (i + 1 < at.length && at[i + 1] <= end) u = Math.max(u, v[++i]);
                const c = tones[u > 1 ? 101 : Math.round(u * 100)], p = 4 * (k * wide + x); img.data[p] = c[0]; img.data[p + 1] = c[1]; img.data[p + 2] = c[2]; img.data[p + 3] = 255;
            }
        }
        s.putImageData(img, 0, 0); g.imageSmoothingEnabled = false; g.drawImage(small, L, 0, wide, h);
        if (G <= 24) { g.fillStyle = T.surface; for (let k = 1; k < G; k++) g.fillRect(L, k * h / G - 0.5, w - L, 1); g.fillStyle = T.soft; g.font = `500 11px ${Paint.sans}`; g.textAlign = "right"; if (h / G >= 11) for (let k = 0; k < G; k++) g.fillText(`Group ${k}`, L - 7, (k + 0.5) * h / G + 4); }
        if (o.start > from) { g.fillStyle = T.surface; g.globalAlpha = 0.55; g.fillRect(L, 0, (o.start - from) / (to - from) * (w - L), h); g.globalAlpha = 1; }
        canvas.hit = (mx, my) => { if (mx < L) return null; const k = Math.max(0, Math.min(G - 1, Math.floor(my / h * G))), i = Replay.index(loads[k].at, from + (mx - L) / (w - L) * (to - from)); return [k, i < 0 ? 0 : loads[k].v[i]]; };
    },

    /* ── Values over time, as steps; one line a match ────────────────────── */
    lines(canvas, sets, from, to, o) {
        const [g, w, h] = Paint.canvas(canvas, o.height || 110), T = Paint.theme, L = o.left, top = 8, base = h - 4;
        let hi = o.least || 0, lo = o.zero === false ? Infinity : 0;
        const spans = sets.map(([at, v]) => { const a = Math.max(0, Replay.index(at, from)), b = Math.max(0, Replay.index(at, to)); for (let i = a; i <= b; i++) if (v[i] != null) { hi = Math.max(hi, v[i]); lo = Math.min(lo, v[i]); } return [a, b]; });
        if (lo < 0 && lo > -0.1 * hi) lo = 0;               // a hair below zero needs no axis of its own
        if (!(hi > lo)) hi = lo + 1;
        const raw = (hi - lo) / 3, p = 10 ** Math.floor(Math.log10(raw)), unit = [1, 2, 2.5, 5, 10].map(k => k * p).find(k => k >= raw); lo = Math.floor(lo / unit) * unit; hi = Math.ceil(hi / unit - 1e-9) * unit;
        const x = t => L + (t - from) / (to - from) * (w - L), y = v => base - (v - lo) / (hi - lo) * (base - top);
        g.font = `500 11px ${Paint.sans}`; g.textAlign = "right"; g.lineWidth = 1;
        for (let v = lo; v <= hi + unit / 1e6; v += unit) { g.strokeStyle = T.line; g.beginPath(); g.moveTo(L, y(v)); g.lineTo(w, y(v)); g.stroke(); g.fillStyle = T.soft; g.fillText(+v.toFixed(6), L - 7, y(v) + 4); }
        if (o.limit != null && o.limit <= hi && o.limit > lo) { g.strokeStyle = T.bad; g.setLineDash([5, 4]); g.beginPath(); g.moveTo(L, y(o.limit)); g.lineTo(w, y(o.limit)); g.stroke(); g.setLineDash([]); o.limitAt = y(o.limit); }
        g.save(); g.beginPath(); g.rect(L, 0, w - L, h); g.clip();
        sets.forEach(([at, v], k) => {
            const [a, b] = spans[k]; if (!at.length) return;
            g.strokeStyle = o.colors[k]; g.lineWidth = sets.length > 1 ? 1.6 : 1.8; g.lineJoin = "round"; g.beginPath(); let last = null;
            // Where many changes share a pixel, draw their range.
            for (let i = a; i <= b;) {
                const X = Math.max(L, x(at[i])), here = Math.floor(X); let least = v[i], most = v[i], end = v[i], j = i + 1;
                while (j <= b && Math.floor(x(at[j])) === here) { least = Math.min(least, v[j]); most = Math.max(most, v[j]); end = v[j]; j++; }
                if (last == null) g.moveTo(X, y(v[i])); else g.lineTo(X, y(last));
                if (j > i + 1) { g.lineTo(X, y(most)); g.lineTo(X, y(least)); } g.lineTo(X, y(end)); last = end; i = j;
            }
            const edge = o.until && o.until[k] != null ? x(Math.min(o.until[k], Math.max(to, at[b]))) : x(Math.max(to, at[b]));      // a match still being simulated is known only so far
            if (last != null) g.lineTo(Math.min(w, Math.max(edge, x(at[b]))), y(last));
            g.stroke();
            if (sets.length === 1) { g.lineTo(Math.min(w, Math.max(edge, x(at[b]))), base); g.lineTo(L, base); g.globalAlpha = 0.1; g.fillStyle = o.colors[k]; g.fill(); g.globalAlpha = 1; }
        });
        if (o.start > from) { g.fillStyle = T.surface; g.globalAlpha = 0.6; g.fillRect(L, 0, x(o.start) - L, h); g.globalAlpha = 1; }
        g.restore();
        if (o.limitAt != null) { g.fillStyle = T.bad; g.textAlign = "right"; g.fillText(o.limitName || "", w - 2, o.limitAt > 16 ? o.limitAt - 4 : o.limitAt + 12); }
    },

    /* What is still to be simulated, on the strip. */
    unknown(canvas, seen, from, to) {
        if (!Number.isFinite(seen) || seen >= to) return; const g = canvas.getContext("2d"), w = canvas.clientWidth, h = canvas.clientHeight, x = (seen - from) / (to - from) * w;
        g.save(); g.beginPath(); g.rect(x, 0, w - x, h); g.clip(); g.fillStyle = Paint.theme.page; g.fillRect(x, 0, w - x, h); g.strokeStyle = Paint.theme.line; g.lineWidth = 1; for (let k = x - h; k < w; k += 9) { g.beginPath(); g.moveTo(k, h); g.lineTo(k + h, 0); g.stroke(); }
        if (w - x > 130) { const text = "being simulated"; g.font = `500 11.5px ${Paint.sans}`; g.textAlign = "center"; const m = (x + w) / 2, b = g.measureText(text).width + 14; g.fillStyle = Paint.theme.surface; g.beginPath(); g.roundRect(m - b / 2, h / 2 - 10, b, 20, 5); g.fill(); g.fillStyle = Paint.theme.soft; g.fillText(text, m, h / 2 + 4); }
        g.restore();
    },

    /* The playhead, on a layer of its own over a finished picture. */
    playhead(canvas, t, from, to, left, height) {
        const [g, w, h] = Paint.canvas(canvas, height); if (t < from || t > to) return;
        const x = left + (t - from) / (to - from) * (w - left); g.strokeStyle = Paint.theme.ink; g.lineWidth = 1.5; g.beginPath(); g.moveTo(x, 0); g.lineTo(x, h); g.stroke();
    },
};
