/* CQLab: a recorded match, ready to be asked "what did it look like at time t?"
   No drawing here. The recording comes from cqlab.record() (see matches.py). */
"use strict";

/* A job on its nodes, once. Which nodes is written as ranges; the list is made when someone needs it. */
class Run {
    constructor(r, i, job, counted) {
        Object.assign(this, r); this.i = i; this.job = job; this.counted = counted; this.stop = r.end == null ? Infinity : r.end;
        this.count = r.nodes.reduce((k, [a, b]) => k + b - a + 1, 0);
    }
    get list() {
        if (!this._list) { const out = this._list = new Int32Array(this.count); let k = 0; for (const [a, b] of this.nodes) for (let n = a; n <= b; n++) out[k++] = n; }
        return this._list;
    }
}

class Replay {
    constructor(rec) {
        this.rec = rec; this.machine = rec.machine; this.name = rec.match ? rec.match.scheduler : "now";
        const N = rec.machine.nodes;
        this.size = N.rack.length;
        this.groups = [];                                   // node numbers of each network group (or rack)
        N.group.forEach((g, i) => { (this.groups[g] = this.groups[g] || []).push(i); });
        rec.jobs.forEach(j => { if (!APPS.includes(j.app)) { j.program = j.program || j.app || ""; j.app = "other"; } });
        this.jobs = new Map(rec.jobs.map(j => [j.id, j]));
        this.start = rec.took_over; this.now = rec.now;
        let last = rec.now;
        // A match that is still being simulated ends nowhere yet; it goes on at least until its last job is sent.
        const m = rec.match || {}; this.partial = !!m.partial && !m.cut;
        // Between different machines the same jobs count, whoever started them.
        const left = rec.not_counted && new Set(rec.not_counted); this.goesOn = !!(rec.rules && rec.rules.go_on);      // jobs still ran when it ended
        this.runs = rec.runs.map((r, i) => {
            const job = this.jobs.get(r.job);
            return job && new Run(r, i, job, left ? !left.has(r.job) : i >= rec.warm_runs);
        }).filter(Boolean);
        this.begin = this.runs.reduce((a, r) => Math.min(a, r.start), this.runs.length ? Infinity : 0);
        this.seen = this.runs.reduce((a, r) => Number.isFinite(r.stop) ? Math.max(a, r.stop) : a, last);      // known until here
        this.end = this.partial ? Math.max(this.seen, rec.last_arrival || 0) : this.seen;
        // A job waits from its submission, or from being sent back, to its next start.
        this.byJob = new Map();
        this.runs.forEach(r => { if (!this.byJob.has(r.job.id)) this.byJob.set(r.job.id, []); this.byJob.get(r.job.id).push(r); });
        this.waits = [];
        this.byJob.forEach(runs => runs.forEach((r, k) => { r.ready = k ? runs[k - 1].stop : r.job.submit; r.again = k > 0; this.waits.push(r); }));
        // Why a run was cut short: "failure" of a node, or its "time limit".
        rec.requeues.forEach(q => { const r = (this.byJob.get(q.job) || []).find(r => Math.abs(r.stop - q.time) < 0.01); if (r) r.cut = q.reason; });
        this.waits.sort((a, b) => a.ready - b.ready);
        // Running totals, for the score so far.
        // Where nothing comes behind the jobs that count, the match counts what is lost by every job that ends after the take-over.
        const started = this.runs.filter(r => r.counted && !r.again), done = this.runs.filter(r => r.perf && (left ? r.counted : r.stop > this.start)).sort((a, b) => a.stop - b.stop);
        this.steady = rec.conditions.speed.every(x => x === 1);
        const total = (rows, key, value) => { let sum = 0; return { at: rows.map(key), sum: rows.map(r => sum += value(r)) }; };
        this.waited = total(started, r => r.start, r => r.start - r.job.submit);
        this.lost = total(done, r => r.stop, r => (r.perf.run - r.perf.nominal * r.perf.done) * r.count / 3600);
        const P = rec.power, mwh = []; let sum = 0;
        for (let k = 0; k < P.time.length; k++) {
            if (k) sum += P.watts[k - 1] * Math.max(0, P.time[k] - Math.max(P.time[k - 1], this.start)) / 3.6e9;
            mwh.push(sum);
        }
        this.energy = mwh;
        this.lines = this.series();
    }

    static index(times, t) {                                // the last entry at or before t, or -1
        let lo = 0, hi = times.length;
        while (lo < hi) { const mid = (lo + hi) >> 1; times[mid] <= t ? lo = mid + 1 : hi = mid; }
        return lo - 1;
    }

    /* The machine at one moment. */
    at(t) {
        t = Math.min(t, this.seen);                         // a match that is over stays as it ended
        const N = this.machine.nodes, C = this.rec.conditions, P = this.rec.power, th = this.machine.thermal;
        const s = { t, owner: new Int32Array(this.size).fill(-1), running: [], down: new Uint8Array(this.size) };
        for (const r of this.runs) {
            if (r.start > t) break;                         // runs come in order of start
            if (t < r.stop) { s.running.push(r); for (const [a, b] of r.nodes) s.owner.fill(r.i, a, b + 1); }
        }
        for (const w of this.rec.windows)
            if (w.kind !== "reservation" && w.start <= t && (w.end == null || t < w.end)) w.nodes.forEach(([a, b]) => { for (let n = a; n <= b; n++) s.down[n] = 1; });
        const c = Replay.index(C.time, t), p = Replay.index(P.time, t);
        s.links = this.machine.grouped ? new Array(this.groups.length).fill(0) : [];
        if (this.machine.grid) {                           // direct links to the neighbours: a group is as full as the fullest of its own
            const w = s.wires = new Float64Array(this.wires.count); for (const r of s.running) for (const [l, x] of r.uplinks) w[l] += x / this.wires.gbs(l);
            w.forEach((u, l) => { const g = Math.floor(l / this.wires.ways); if (g < s.links.length && u > s.links[g]) s.links[g] = u; });
        } else if (this.machine.grouped) for (const r of s.running) for (const [g, x] of r.uplinks) s.links[g] += x / this.machine.uplink_gbs[g];
        s.passing = null;
        if (this.detoured) { const d = this.detours(); for (const r of s.running) d.add(r, 1); s.passing = [...d.all(s.links.map((x, g) => x * this.machine.uplink_gbs[g]))]; s.passing.forEach((x, g) => { s.links[g] += x / this.machine.uplink_gbs[g]; }); }
        s.files = c < 0 ? 0 : C.files[c]; s.stretch = c < 0 ? 1 : C.stretch[c];
        s.watts = p < 0 ? 0 : P.watts[p]; s.cap = p < 0 ? 0 : P.cap[p];
        s.mwh = this.spent(t);
        s.nodeWatts = Float64Array.from(N.idle_w);
        for (const r of s.running) for (const n of r.list) s.nodeWatts[n] += r.intensity * (N.max_w[n] - N.idle_w[n]);
        s.temps = null;
        if (th) {                                           // the engine's own formula (performance.h)
            const racks = new Float64Array(this.machine.racks.length);
            for (let n = 0; n < this.size; n++) racks[N.rack[n]] += s.nodeWatts[n];
            const supply = c < 0 ? 25 : C.supply[c];
            s.temps = Float64Array.from(N.rack, (k, n) => supply + N.inlet_c[n] + th.rack_c_per_kw * racks[k] / 1000 + th.c_per_watt * s.nodeWatts[n]);
        }
        s.busy = s.owner.reduce((k, o) => k + (o >= 0), 0);
        return s;
    }

    /* MWh since the take-over. */
    spent(t) { t = Math.min(t, this.seen); const P = this.rec.power, p = Replay.index(P.time, t); return p < 0 ? 0 : this.energy[p] + P.watts[p] * Math.max(0, t - Math.max(P.time[p], this.start)) / 3.6e9; }

    waiting(t) {
        t = Math.min(t, this.seen); const out = [];
        for (const r of this.waits) { if (r.ready > t) break; if (t < r.start) out.push(r); }
        return out;
    }

    score(t) {
        const w = Replay.index(this.waited.at, t), l = Replay.index(this.lost.at, t);
        return { started: w + 1, wait: w < 0 ? 0 : this.waited.sum[w] / (w + 1), finished: l + 1, lost: l < 0 ? 0 : this.lost.sum[l] };
    }

    /* Torus and hypercube. Link 2 * dimensions * group + 2 * d + s leads one step up (s = 0) or down (1) in dimension d (system_model.h). */
    get wires() {
        if (this._wires) return this._wires; const { size, gbs } = this.machine.grid, D = size.length, places = size.reduce((a, b) => a * b, 1), steps = size.map((_, d) => size.slice(0, d).reduce((a, b) => a * b, 1));
        const at = g => size.map((n, d) => Math.floor(g / steps[d]) % n), next = (g, d, s) => { const x = at(g)[d], n = size[d]; return g + ((x + (s ? n - 1 : 1)) % n - x) * steps[d]; };
        return this._wires = { size, D, places, ways: 2 * D, count: 2 * D * places, gbs: l => gbs[Math.floor(l / 2) % D], at, next };
    }
    /* A dragonfly: what two groups send each other beyond their direct links goes through the others,
       evenly, and takes up room on their way out (the engine's rule, performance.h). Where it seeks the least
       busy links (machine.adaptive: the share that does), it fills those with most room to one level. */
    get detoured() { return !!this.machine.detours && this.groups.length > 2; }
    direct(a, b) { const u = this.machine.uplink_gbs; return Math.min(u[a], u[b]) / (u.length - 1); }
    detours() {
        const G = this.groups.length, sent = new Float64Array(G * G), over = new Float64Array(G), u = this.machine.uplink_gbs, all = u.reduce((a, b) => a + b, 0), seeks = this.machine.adaptive || 0; let total = 0;
        return {
            add: (r, sign) => {
                for (const [a, b, x] of this.flows(r)) {
                    const k = a * G + b, room = this.direct(a, b), before = Math.max(0, sent[k] - room); sent[k] = Math.max(0, sent[k] + sign * x); if (sent[k] < 1e-9 * room) sent[k] = 0;
                    const more = (Math.max(0, sent[k] - room) - before) / Math.max(1e-9, all - u[a] - u[b]); if (more) { over[a] += more; over[b] += more; total += more; }
                }
            },
            passing: g => Math.max(0, 2 * (total - over[g])) * u[g],                  // as large a part as its links
            /* Of every group, given what its own jobs send. */
            all(own) {
                const even = over.map((_, g) => this.passing(g)), part = seeks; if (!part) return even; const sum = even.reduce((a, b) => a + b, 0); if (!(sum > 0)) return even;
                const by = [...u.keys()].sort((a, b) => own[a] / u[a] - own[b] / u[b]); let room = 0, used = 0, level = 0;
                for (let k = 0; k < G; k++) { room += u[by[k]]; used += own[by[k]]; level = (sum + used) / room; if (k + 1 < G && level <= own[by[k + 1]] / u[by[k + 1]]) break; }
                return even.map((x, g) => (1 - part) * x + part * Math.max(0, level * u[g] - own[g]));
            },
        };
    }

    /* Traffic between groups that one run offers, GB/s each way: the rule the engine uses. */
    flows(r) {
        if (r.flows) return r.flows;
        const out = [], G = this.machine.nodes.group, gbs = r.job.net_gbs || 0, n = r.count;
        if (this.machine.grouped && gbs > 0 && n > 1) {
            const add = new Map(), put = (a, b, x) => { const k = a < b ? `${a},${b}` : `${b},${a}`; add.set(k, (add.get(k) || 0) + x); };
            if (r.job.neighbor) {
                for (let i = 0; i < n; i++) { const a = G[r.list[i]], b = G[r.list[(i + 1) % n]]; if (a !== b) put(a, b, gbs / 2); }
            } else {
                const per = new Map(); r.list.forEach(x => per.set(G[x], (per.get(G[x]) || 0) + 1));
                const all = [...per];
                for (let i = 0; i < all.length; i++) for (let j = i + 1; j < all.length; j++) out.push([Math.min(all[i][0], all[j][0]), Math.max(all[i][0], all[j][0]), gbs * all[i][1] * all[j][1] / (n - 1)]);
            }
            add.forEach((x, k) => { const [a, b] = k.split(",").map(Number); out.push([a, b, x]); });
        }
        return r.flows = out;
    }

    /* Why a run took longer: the extra share of its time, by cause. */
    causes(r) {
        const p = r.perf, j = r.job;
        if (!p) return null;
        const f = j.comm_frac || 0, h = this.machine.file_system_gbs > 0 ? Math.min(j.io_frac || 0, 1 - f) : 0;
        const out = { network: f * (p.comm - 1), nodes: (1 - f - h) * (p.compute - 1), files: h * (p.io - 1) }, sum = out.network + out.nodes + out.files, all = p.stretch - 1;
        // Averages over the run do not add up to the last percent; the total is what is exact.
        if (sum > 0 && all > 0 && (this.steady || sum > all)) for (const k in out) out[k] *= all / sum;
        out.other = this.steady ? 0 : Math.max(0, all - Math.max(0, sum));
        return out;
    }

    /* The job whose leaving let this one start: the last to give up one of its nodes. */
    waitedFor(r) {
        if (r.start - r.ready < 1) return null;
        let best = null;
        for (const q of this.runs) {
            if (q.start >= r.start) break;
            if (q.stop <= r.start && q.stop > r.ready && (!best || q.stop > best.stop) && q.nodes.some(([a, b]) => r.nodes.some(([c, d]) => a <= d && c <= b))) best = q;
        }
        return best;
    }

    /* Everything that can be drawn over time, as steps: [times, values]. */
    series() {
        const C = this.rec.conditions, P = this.rec.power, steps = (ups, downs, size) => {
            const e = ups.map(([t, x]) => [t, x]).concat(downs.map(([t, x]) => [t, -x])).filter(x => Number.isFinite(x[0])).sort((a, b) => a[0] - b[0]);
            const at = [], v = []; let sum = 0;
            e.forEach(([t, x]) => { sum += x; if (at[at.length - 1] === t) v[v.length - 1] = sum / size; else { at.push(t); v.push(sum / size); } });
            return [at, v];
        };
        const pct = x => x.map(y => y * 100), some = v => v.some(x => x > 0), out = {
            busy: steps(this.runs.map(r => [r.start, r.count]), this.runs.map(r => [r.stop, r.count]), this.size / 100),
            queue: steps(this.waits.map(r => [r.ready, 1]), this.waits.map(r => [r.start, 1]), 1),
            power: [P.time, P.watts.map(x => x / 1e6)],
        };
        if (this.machine.grouped) out.link = this.busiest();
        const avg = this.waited; if (avg.at.length) out.race = [avg.at, avg.sum.map((x, k) => x / (k + 1) / 3600)];
        if (this.machine.file_system_gbs > 0) out.files = [C.time, pct(C.files)];
        out.stretch = [C.time, pct(C.stretch.map(x => x - 1))];
        if (this.machine.thermal) out.heat = [C.time, C.hottest];
        out.scatter = this.scatter();
        const hourly = times => { const n = Math.ceil((this.seen - this.begin) / 3600), c = new Array(n + 1).fill(0); times.forEach(t => { const k = Math.floor((t - this.begin) / 3600); if (k >= 0 && k <= n) c[k]++; }); return [c.map((_, k) => this.begin + k * 3600), c]; };
        out.arrive = hourly(this.rec.jobs.map(j => j.submit)); out.finish = hourly(this.runs.map(r => r.stop).filter(t => t <= this.seen));
        if (some(P.price) && new Set(P.price).size > 1) out.price = [P.time, P.price];
        if (some(P.carbon) && new Set(P.carbon).size > 1) out.carbon = [P.time, P.carbon];
        return out;
    }

    /* Each group's way out over time, as steps: {at, v}, v its load (1 = full). The sum over the jobs
       that are on it, as the engine has it. */
    loads() {
        if (this._loads) return this._loads;
        if (this.detoured) {                               // one job changes the load of every group: kept where it shows
            const d = this.detours(), G = this.groups.length, cap = this.machine.uplink_gbs, own = new Float64Array(G), out = this.groups.map(() => ({ at: [], v: [] })), events = [];
            for (const r of this.runs) if (r.uplinks.length) { events.push([r.start, r, 1]); if (Number.isFinite(r.stop)) events.push([r.stop, r, -1]); }
            events.sort((a, b) => a[0] - b[0]);
            events.forEach(([t, r, sign], k) => {
                for (const [g, x] of r.uplinks) own[g] += sign * x; d.add(r, sign); if (k + 1 < events.length && events[k + 1][0] === t) return;
                const through = d.all(own);
                for (let g = 0; g < G; g++) { const u = Math.max(0, own[g] + through[g]) / cap[g], l = out[g], v = u < 1e-6 ? 0 : u, last = l.v.length ? l.v[l.v.length - 1] : 0; if (Math.abs(v - last) > 0.002 || (v === 0 && last !== 0)) { l.at.push(t); l.v.push(v); } }
            });
            return this._loads = out;
        }
        if (this.machine.grid) {                           // of a group the fullest of its links at every moment
            const W = this.wires, now = new Float64Array(W.count), events = [], out = this.groups.map(() => ({ at: [], v: [] }));
            for (const r of this.runs) if (r.uplinks.length) { events.push([r.start, r, 1]); if (Number.isFinite(r.stop)) events.push([r.stop, r, -1]); }
            events.sort((a, b) => a[0] - b[0]); let touched = new Set();
            events.forEach(([t, r, sign], k) => {
                for (const [l, x] of r.uplinks) { now[l] = Math.max(0, now[l] + sign * x / W.gbs(l)); touched.add(Math.floor(l / W.ways)); }
                if (k + 1 < events.length && events[k + 1][0] === t) return;
                for (const g of touched) { if (g >= out.length) continue; let top = 0; for (let l = g * W.ways; l < (g + 1) * W.ways; l++) top = Math.max(top, now[l]); out[g].at.push(t); out[g].v.push(top < 1e-6 ? 0 : top); }
                touched = new Set();
            });
            return this._loads = out;
        }
        const steps = this.groups.map(() => []);
        for (const r of this.runs) for (const [g, x] of r.uplinks) { steps[g].push([r.start, x]); if (Number.isFinite(r.stop)) steps[g].push([r.stop, -x]); }
        return this._loads = steps.map((e, g) => {
            e.sort((a, b) => a[0] - b[0]); const at = [], v = [], cap = this.machine.uplink_gbs[g]; let sum = 0;
            e.forEach(([t, x], k) => { sum += x; if (k + 1 < e.length && e[k + 1][0] === t) return; at.push(t); v.push(Math.max(0, sum) / cap); });
            return { at, v };
        });
    }
    busiest() {
        const all = this.loads(), now = new Float64Array(all.length), events = [], at = [this.begin], v = [0];
        all.forEach((l, g) => l.at.forEach((t, k) => events.push([t, g, l.v[k]]))); events.sort((a, b) => a[0] - b[0]);
        events.forEach(([t, g, x], k) => {
            now[g] = x; if (k + 1 < events.length && events[k + 1][0] === t) return;
            let top = 0; for (const y of now) if (y > top) top = y; at.push(t); v.push(100 * top);
        });
        return [at, v];
    }

    /* How broken up the free space is: the share of free nodes outside the largest free stretch. */
    scatter() {
        const events = []; this.runs.forEach(r => { events.push([r.start, r, 1]); if (Number.isFinite(r.stop)) events.push([r.stop, r, 0]); });
        events.sort((a, b) => a[0] - b[0] || a[2] - b[2]);
        const used = new Uint8Array(this.size), at = [], v = [], every = Math.ceil(events.length * this.size / 2e7);      // a look takes a pass over all nodes
        events.forEach(([t, r, on], k) => {
            for (const [a, b] of r.nodes) used.fill(on, a, b + 1);
            if (k % every || k + 1 < events.length && events[k + 1][0] === t) return;
            let free = 0, run = 0, best = 0; for (let n = 0; n < this.size; n++) { if (used[n]) run = 0; else { free++; if (++run > best) best = run; } }
            at.push(t); v.push(free ? 100 * (1 - best / free) : 0);
        });
        return [at, v];
    }

    /* Moments worth jumping to. */
    moments() {
        const out = [], peak = (key, label) => {
            const s = this.lines[key]; if (!s) return;
            let k = -1; s[0].forEach((t, i) => { if (t >= this.start && (k < 0 || s[1][i] > s[1][k])) k = i; });
            if (k >= 0 && s[1][k] > 0) out.push({ t: s[0][k], label });
        };
        if (!this.partial || this.start < this.seen) out.push({ t: this.start, label: "Scheduler takes over" });
        peak("queue", "Longest queue"); peak("link", "Busiest network link"); peak("files", "Busiest file system"); peak("heat", "Hottest node");
        const counted = this.runs.filter(r => r.counted && r.perf);
        if (counted.length) {
            const top = f => counted.reduce((a, b) => f(b) > f(a) ? b : a);
            const big = top(r => r.count), slow = top(r => (r.perf.stretch - 1) * r.count * r.perf.run), wait = top(r => r.start - r.ready);
            out.push({ t: big.start, label: "Biggest job starts", run: big });
            if (slow.perf.stretch > 1.02) out.push({ t: slow.start + Math.min(60, slow.perf.run / 2), label: "Costliest slowdown", run: slow });
            if (wait.start - wait.ready > 60) out.push({ t: wait.start, label: "Longest wait ends", run: wait });
        }
        const fail = this.rec.windows.find(w => w.kind === "failure" && w.start >= this.start && w.start <= this.end);
        if (fail) out.push({ t: fail.start, label: "Node failure" });
        const back = this.rec.requeues.find(q => q.time >= this.start);
        if (back) out.push({ t: back.time, label: back.reason === "time limit" ? "A job is killed and sent again" : "A job is sent back" });
        return out;
    }
}
