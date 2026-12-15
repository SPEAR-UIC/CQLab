/* CQLab: what an experiment found, and the matches behind it. */
"use strict";

/* One match out of an experiment, on the stage. Which one is chosen here. */
const Match = {
    places: [], all: [], who: [], seeds: null, rules: {}, seed: 1, base: 0, scenario: null,          // seed: the number of one draw; base: where the seed's draws begin

    init() {
        $("m-scenario").onchange = e => { this.scenario = e.target.value; this.ask(); };
        $("m-trial").onchange = e => { const k = Math.max(1, Math.round(Number(e.target.value)) || 1); this.seed = this.seeds ? this.seeds[Math.min(k, this.seeds.length) - 1] : this.base + Math.min(k, 200); this.ask(); };
        $("m-who").onclick = e => {
            const b = e.target.closest("button"); if (!b) return; const w = b.dataset.who;
            if (this.who.includes(w)) { if (this.who.length === 1) return; this.who = this.who.filter(x => x !== w); } else { if (this.who.length >= 4) return complain($("w-error"), "Four side by side at most: take one away first."); this.who.push(w); this.who.sort((a, b) => this.all.indexOf(a) - this.all.indexOf(b)); }
            this.ask();
        };
        Watch.onend = () => this.next();
        $("w-open").onchange = async e => {
            const f = e.target.files[0]; e.target.value = ""; if (!f) return; complain($("w-error"), "");
            try { const recs = parseRecording(await f.text()); Watch.take(Array.isArray(recs) ? recs : [recs]); this.loose(`${f.name}`); }
            catch (err) { complain($("w-error"), `${f.name} is not a recording made by CQLab.`); }
        };
    },
    /* What can be watched: the matches of this experiment. */
    offer(places, all, seeds, rules, who) {
        this.places = places; this.all = all; this.seeds = seeds; this.rules = rules; if (!places.includes(this.scenario)) this.scenario = places[0];
        if (seeds && !seeds.includes(this.seed)) this.seed = seeds[0];
        this.who = all.filter(w => !who || who.includes(w)).slice(0, 4); this.draw();
    },
    draw() {
        $("m-scenario").innerHTML = this.places.map(s => `<option value="${esc(s)}" ${s === this.scenario ? "selected" : ""}>${esc(Title(placeName(s)))}</option>`).join(""); $("m-scenario").parentElement.hidden = $("m-trial").parentElement.hidden = $("m-who").hidden = !this.places.length;
        $("m-trial").value = this.seeds ? this.seeds.indexOf(this.seed) + 1 : this.seed - this.base; $("m-trial").max = this.seeds ? this.seeds.length : 200;
        $("m-who").innerHTML = this.all.map(w => { const i = this.who.indexOf(w); return `<button type="button" data-who="${esc(w)}" aria-pressed="${i >= 0}">${i >= 0 ? `<i class="dot" style="background:var(--run${i + 1})"></i>` : ""}<code>${esc(w)}</code></button>`; }).join("");
    },
    loose(text) { this.places = []; this.draw(); $("m-say").textContent = text; },
    /* A dot in a figure, a cell in a table. */
    go(change) { Object.assign(this, change); this.who = this.all.filter(w => this.who.includes(w)).slice(0, 4); Tabs.show("watch"); this.ask(); $("tabs").scrollIntoView({ behavior: matchMedia("(prefers-reduced-motion: reduce)").matches ? "auto" : "smooth", block: "start" }); },
    page: Math.random().toString(36).slice(2),
    /* The match comes in pieces while it is simulated, so that a long one need not be waited for. With `play` it
       starts by itself, at the first job. */
    async ask(play) {
        this.draw(); complain($("w-error"), ""); Watch.pause(); if (!this.places.length) return;
        const turn = this.turn = (this.turn || 0) + 1, calm = matchMedia("(prefers-reduced-motion: reduce)").matches; $("m-say").textContent = "Playing the match…";
        try {
            let v = await ask("/api/watch/live", { ...this.rules, schedulers: this.who, scenario: this.scenario, seed: this.seed, page: this.page }), on = false, wait = 40;
            const id = v.live, seen = v.lanes.map(() => 0), recs = v.lanes.map(() => null);
            while (turn === this.turn) {
                if (v.error) throw new Error(v.error);
                const news = v.lanes.map((l, k) => l.piece > seen[k] ? k : -1).filter(k => k >= 0);
                if (news.length && (on || v.lanes.every(l => l.piece))) {
                    const parts = await Promise.all(news.map(k => ask(`/api/live/part?id=${id}&lane=${k}`))); if (turn !== this.turn) return;
                    recs.fill(null); news.forEach((k, i) => { recs[k] = parts[i]; seen[k] = v.lanes[k].piece; });
                    if (on) Watch.extend(recs); else { Watch.take(recs); on = true; if (!calm && (play || Watch.seen < Infinity)) Watch.fromStart(); }
                    this.say();
                }
                if (v.done && v.lanes.every((l, k) => l.piece === seen[k])) { Watch.saved(v.lanes.map(l => l.recording)); return this.say(); }
                await new Promise(r => setTimeout(r, wait)); wait = Math.min(400, wait * 1.5); v = { live: id, ...await ask(`/api/live?id=${id}`) };
            }
        } catch (e) { if (turn === this.turn) { $("m-say").textContent = ""; complain($("w-error"), e.message); } }
    },
    say() {
        const m = Watch.replays[0].rec.match, on = Watch.replays[0].rec.rules || {}, full = m.filled == null ? "" : `After ${m.warmup.toLocaleString()} warm-up jobs the machine was ${Math.round(100 * m.filled)}% full when the schedulers took over. `;
        $("m-say").textContent = m.cut ? `${full}These are the first ${m.cut[0].toLocaleString()} of its ${m.cut[1].toLocaleString()} jobs; the results count them all.`
            : m.partial ? `Still being simulated. The first ${m.warmup.toLocaleString()} jobs fill the machine, then the schedulers take over.` : `${full}${on.settle ? `The ${Number(on.settle).toLocaleString()} jobs after that do not count yet. ` : ""}${m.jobs.toLocaleString()} jobs ${on.go_on ? "count; those behind them only keep the machine busy" : "ended after that and count"}.`;
    },
    /* While an experiment runs, the next of its matches follows by itself. */
    next() {
        if (!Lab.busy() || Lab.work.kind !== "compare" || !this.places.length || !this.seeds) return;
        const k = this.places.indexOf(this.scenario) + 1;
        if (k < this.places.length) this.scenario = this.places[k]; else { this.scenario = this.places[0]; this.seed = this.seeds[(this.seeds.indexOf(this.seed) + 1) % this.seeds.length]; }
        this.ask(true);
    },
};

const Outcome = {
    board: null, name: "", metric: "slowdown", against: "lost_node_h", cut: false, study: null,

    async open(name) {
        Lab.progress(`<p class="small">Opening ${esc(name)}…</p>`);
        try { const b = await ask(`/api/result?name=${encodeURIComponent(name)}`), study = b.made_with.upgrade ? await ask(`/api/upgrade/study?name=${encodeURIComponent(name)}`) : null; Lab.progress(""); this.take(b, name, false, study); Setup.from(b); }
        catch (e) { Lab.progress(`<p class="notice bad">${esc(e.message)}</p>`); }
    },
    /* stay: the match on the stage is one of it, and goes on. */
    take(board, name, cut, study, stay) {
        this.board = board; this.name = name; this.cut = cut; this.study = study; this.metric = this.fitting(board); Change.fresh(board); Upgrade.study = study; Upgrade.saved = name;
        const r = board.rules, best = this.shown(board, board.tables[this.metric]).filter(x => x.scenario === this.all(board) && x.scheduler !== board.reference).sort((x, y) => x.change - y.change).map(x => x.scheduler);
        const names = this.contestants(board), rules = { jobs: r.jobs, warmup: r.warmup, go_on: !!r.go_on, resend: !!r.resend, short_sight: oldWays(board).short_sight, midnight: oldWays(board).midnight, settle: r.settle || 0, react: r.react || false, as_before: plannedBefore(board), backfill: r.backfill || "easy", predictions: r.predictions == null ? "exact" : r.predictions, same_jobs: !!r.same_jobs };
        const keep = stay && Watch.replays.length && Match.places.join() === board.scenarios.join() && board.seeds.includes(Match.seed) && Match.who.join() === names.filter(w => Match.who.includes(w)).join();
        Match.offer(board.scenarios, names, board.seeds, rules, keep ? Match.who : [board.reference, ...best.slice(0, 2)]);
        this.draw(); Lab.summary(board); if (!keep) Match.ask();
    },
    all: b => b.scenarios.length > 1 ? "all" : b.scenarios[0],
    /* Without the larger machines that only serve as a yardstick. */
    contestants(b) { const asked = b.made_with.upgrade; return asked ? b.schedulers.filter(w => w === b.reference || asked.includes(w)) : b.schedulers; },
    shown(b, rows) { const who = new Set(this.contestants(b)); return rows.filter(r => who.has(r.scheduler)); },

    change(r, kind, short) {
        const sign = (x, digits) => Math.abs(x) < 0.5 * 10 ** -digits ? "0" : `${x > 0 ? "+" : "−"}${num(Math.abs(x), digits)}`;                  // what rounds to nothing has no sign
        const f = kind === "ratio" ? x => `${sign(x * 100, 0)}%` : x => sign(x, Math.abs(x) < 10 ? 1 : 0);
        return f(r.change) + (short || r.change_low == null ? "" : ` (${f(r.change_low)} to ${f(r.change_high)})`);
    },
    /* As HTML: the answer in a sentence. */
    verdict(b, rows) {
        const m = Lab.about.metrics[this.metric], others = rows.filter(r => r.scheduler !== b.reference).sort((x, y) => x.change - y.change);
        if (!others.length) return "One scheduler alone: add a second to compare with.";
        const best = others[0], what = m.label.charAt(0).toLowerCase() + m.label.slice(1).split(":")[0], n = b.seeds.length;
        const who = `<code>${esc(best.scheduler)}</code>`, than = `<code>${esc(b.reference)}</code>`, on = b.scenarios.length > 1 && Change.where !== "all" ? ` in ${esc(Change.placed(b, Change.where))}` : "";
        if (best.change >= 0) return `Nobody beat ${than} on ${what}${on}.`;
        const size = this.change(best, m.kind, true).replace("−", ""); if (/^0%?$/.test(size)) return `No difference to speak of on ${what}${on}.`;
        if (best.clear) return `${who} did best${on}: ${what} ${size}${m.kind === "ratio" ? "" : " " + m.unit} lower than ${than}.`;
        return `${who} looks best on ${what}${on}, ${size} lower than ${than}, but ${n} trial${n === 1 ? " is" : "s are"} not enough to be sure.`;
    },
    /* Bounded slowdown divides by how long a job ran, which differs between machines. */
    fitting(b) { return b.rules.same_jobs ? (this.metric === "slowdown" ? "turnaround_h" : this.metric) : ["turnaround_h", "delay"].includes(this.metric) ? "slowdown" : this.metric; },
    size(b) { const r = b.rules; return `${typeof r.jobs === "number" ? r.jobs.toLocaleString() : r.jobs || "as many as suit the machine:"} jobs a match after ${typeof r.warmup === "number" ? `${r.warmup.toLocaleString()} of` : r.warmup ? `${r.warmup} of` : "the usual"} warm-up${r.settle ? ` and ${typeof r.settle === "number" ? r.settle.toLocaleString() : r.settle} to settle in` : ""}`; },

    /* With which draws. A seed found by chance can be kept. */
    trials(b) {
        const n = b.seeds.length, many = `${n} trial${n === 1 ? "" : "s"}`;
        return b.seed ? `${many} of seed ${b.seed}${b.by_chance ? `, found at random (<button type="button" class="link" id="reseed">use it again</button>)` : ""}` : `${many} (draws ${b.seeds[0]} to ${b.seeds[n - 1]})`;
    },
    /* glide: something was chosen, so what moves is seen to move. */
    draw(glide) {
        const b = this.board; if (!b) return;
        const usable = Object.keys(b.tables).filter(k => b.tables[k].length); if (!usable.includes(this.metric)) this.metric = "slowdown";
        const metrics = Lab.about.metrics, m = metrics[this.metric], places = Change.places(b); if (!places.includes(Change.where)) Change.fresh(b);
        const main = Change.rows(b, this.metric), others = this.contestants(b).length > 1, two = others && usable.length > 1, box = $("outcome");
        if (this.against === this.metric || !usable.includes(this.against)) this.against = usable.find(k => k !== this.metric && k === "lost_node_h") || usable.find(k => k !== this.metric);
        const at = box.contains(document.activeElement) ? document.activeElement.id : "", aside = $("by-place") ? $("by-place").scrollLeft : 0; if (glide) Change.places_now();
        box.hidden = false;
        box.innerHTML = `<div class="o-head"><div class="o-said"><p class="verdict">${this.verdict(b, main)}</p>
            <p class="small">${this.trials(b)}, ${this.size(b)}.${b.rules.predictions && b.rules.predictions !== "exact" ? ` Schedulers knew power and traffic ${b.rules.predictions === "hidden" ? "not at all" : `within about ${Math.round(100 * b.rules.predictions)}%`}.` : ""}${b.rules.react ? ` ${waits(b.rules.react)}.` : ""}${b.rules.backfill && b.rules.backfill !== "easy" ? ` ${b.rules.backfill === "none" ? "No" : "Conservative"} backfilling.` : ""}${b.turned_away > 0 ? ` ${b.turned_away < 1.5 ? "About one job" : `About ${num(b.turned_away, 0)} jobs`} a match ${b.turned_away < 1.5 ? "was" : "were"} turned away: too large for this machine or its power cap, whoever schedules.` : ""}${this.cut ? ` <b>Stopped early: only these trials were complete.</b>` : ""}${Object.entries(b.made_with.rules || {}).map(([k, v]) => `<br><code>${esc(k)}</code> is <code>${esc(v)}</code>`).join("")}</p></div>${this.compared(b)}</div>
            ${b.rules.same_jobs && this.metric === "slowdown" ? `<p class="notice old">Machines differ here. Bounded slowdown divides by how long a job ran on each of them, so a slower machine can look better: use time to result or delay.</p>` : ""}
            ${this.age(b) || this.outlook(b, main)}${Change.html(b, usable)}`;
        this.explain(b);
        $("p-cost").innerHTML = two ? `<h2>What it costs</h2><div class="tools"><label for="against">${esc(m.label)} against</label><select id="against">${usable.filter(k => k !== this.metric).map(k => `<option value="${k}" ${k === this.against ? "selected" : ""}>${esc(metrics[k].label)}</option>`).join("")}</select></div>
            <figure><figcaption><button type="button" class="quiet save" data-picture="trade-off">Save picture</button></figcaption><div id="tradeoff" class="scroll"></div></figure>` : "";
        $("p-worth").innerHTML = this.study ? `<div id="g-out"></div>` : "";
        Tabs.offer("why", others && this.name); Tabs.offer("cost", two); Tabs.offer("worth", !!this.study); Tabs.offer("hold", others && this.name);
        $("csv").onclick = () => this.saveCsv(b);
        for (const part of [box, $("p-cost")]) part.querySelectorAll("[data-picture]").forEach(p => p.onclick = () => savePicture(p.closest("figure"), p.dataset.picture));
        if ($("reseed")) $("reseed").onclick = () => { Setup.fixSeed(b.seed); Setup.fold(false); $("setup").scrollIntoView({ block: "start" }); };
        if ($("confirm")) $("confirm").onclick = () => Lab.again(b, Number($("confirm").dataset.seeds));
        Change.wire(b); Change.draw($("forest"), b, glide);
        if ($("by-place")) $("by-place").scrollLeft = aside; if (at && $(at)) $(at).focus({ preventScroll: true });
        if (two) $("against").onchange = e => { this.against = e.target.value; this.draw(); };
        this.view(Tabs.now);
    },
    /* Asked of the server, so only when there is something new to explain. */
    explain(b) {
        if (this.explained === b) return; this.explained = b; const others = this.name ? Change.rivals(b, "slowdown", this.all(b)) : []; $("p-why").innerHTML = others.length ? Why.html(b, others) : ""; if (others.length) Why.wire(b, this.name);
    },
    /* Everybody against another one. The trials are the same, the intervals are not, so the server works them out. */
    async refer(w) {
        const name = this.name;
        try { const b = await ask(`/api/result?${new URLSearchParams({ name, reference: w })}`); if (this.name === name) { this.board = b; this.draw(true); } }
        catch (e) { Lab.progress(`<p class="notice bad">${esc(e.message)}</p>`); }
    },
    /* Figures take the width they find, so they are drawn when they are seen. */
    view(tab) {
        if (!this.board) return;
        if (tab === "why") Why.show();
        if (tab === "cost" && $("tradeoff")) this.tradeoff($("tradeoff"), this.board, this.all(this.board));
        if (tab === "worth" && this.study) Upgrade.draw();
        if (tab === "hold" && this.name) Hold.show();
    },
    close() { this.board = this.explained = null; this.name = ""; this.study = null; $("outcome").hidden = true; $("outcome").innerHTML = ""; ["why", "cost", "worth", "hold"].forEach(t => Tabs.offer(t, false)); },
    /* Made under other rules than today's? */
    /* What has changed so much since that nothing can repeat it, or "". */
    changed(b) {
        const by = b.made_with && b.made_with.cqlab, before = v => older(b, v), old = before(0.011), note = t => `<p class="notice old">${t} Do not set these numbers beside newer ones: run it again.</p>`;
        if (b.foresaw) return note(`Made with ${by ? `CQLab ${esc(by)}` : "an earlier CQLab"}, when backfilling knew how long jobs would really run.`);
        if (this.dated(b)) return note(`Made with ${b.made_with && b.made_with.dataset ? `version ${esc(b.made_with.dataset)}` : "an earlier version"} of the synthetic jobs; today's is ${esc(Lab.about.dataset)}.`);
        if (old && b.scenarios.some(s => !/^(mini|mine)\//.test(s) && /network_heavy|noisy_neighbor|power_cap|failures|everything/.test(s))) return note(`Made with CQLab ${esc(by || "of an earlier version")}, when these scenarios were not yet fitted to the size of the machine.`);
        if (before(0.013) && b.scenarios.some(s => /^(frontier|aurora|elcapitan|perlmutter|summit\/everything)/.test(s))) return note(`Made with CQLab ${esc(by || "of an earlier version")}, before this machine had the network it was really built with.`);
        return "";
    },
    /* Can today's CQLab play it again to the last digit? */
    repeatable(b) { return !this.changed(b); },
    age(b) {
        const by = b.made_with && b.made_with.cqlab, before = v => older(b, v), note = t => `<p class="notice old">${t} Do not set these numbers beside newer ones: run it again.</p>`, gone = this.changed(b);
        if (gone) return gone;
        const old = plannedBefore(b), list = x => x.length > 1 ? `${x.slice(0, -1).join(", ")} and ${x[x.length - 1]}` : x[0];
        const did = [old && "planned a little less exactly", (old || before(0.015)) && "let a crowded network or file system carry more than it can", !b.rules.go_on && "sent nothing behind the last job that counts, which flatters rules that put large jobs off",
            !b.rules.resend && "counted jobs as ended that were killed only because they were slowed", oldWays(b).short_sight && "did not show the newest jobs of a very long queue to every scheduler", oldWays(b).midnight && "began every match at midnight by the machine's clock, so prices and slow hours fell anywhere in the users' day"].filter(Boolean);
        const said = !did.length ? "" : before(0.019) || old ? `<p class="small">${before(0.019) ? `Made with CQLab ${esc(by || "of an earlier version")}, which` : "Played as up to version 0.13: it"} ${list(did)}. New runs of the same seed differ${!old && before(0.015) ? "" : "; “Change the experiment” can repeat this one as it was"}.</p>` : `<p class="small">As you set it, this experiment ${list(did)}.</p>`;
        if (!old) return said;
        const at = b.schedulers.some(s => s.includes("@")), made = `${before(0.014) ? `Made with CQLab ${esc(by || "of an earlier version")}` : "Played as up to version 0.13"}, `;
        if ((b.rules.backfill || "easy") === "conservative") return note(`${made}when conservative backfilling kept places for the first 20 waiting jobs only, so waits came out too short.`);
        if (at) return note(`${made}when backfilled jobs took the first free nodes whatever the scheduler's placement (<code>@</code>).`);
        return said;
    },
    /* From another version of the generated jobs? Real traces stay the same. */
    dated(b) { return !((b.made_with || {}).dataset === Lab.about.dataset) && b.scenarios.some(s => !s.startsWith("mine/") || !(Lab.about.machines.flatMap(m => m.scenarios).find(x => x.name === s) || {}).recorded); },
    /* Against whom every change is measured: on top, where it is found first. */
    compared(b) {
        if (this.contestants(b).length < 2) return "";
        const switchable = this.name && !b.made_with.upgrade;
        return `<div class="o-ref">${switchable ? `<label for="reference">Compared with</label><select id="reference" title="Measure everybody against another one">${b.schedulers.map(w => `<option ${w === b.reference ? "selected" : ""}>${esc(w)}</option>`).join("")}</select>`
            : `<span class="o-ref-head">Compared with</span><code>${esc(b.reference)}</code>`}
            <p class="tiny">${switchable ? "Every change on this page is measured against it, trial by trial. Choose another to see everybody against that one." : "Every change on this page is measured against it, trial by trial."}</p></div>`;
    },
    /* What it would take to know, when this is not enough. */
    outlook(b, main) {
        const best = main.filter(r => r.scheduler !== b.reference).sort((x, y) => x.change - y.change)[0];
        if (!best || best.clear || best.change >= 0 || b.seeds.length < 3) return "";
        const n = best.seeds_needed, go = k => b.made_with.upgrade ? "" : `<button type="button" class="main" id="confirm" data-seeds="${k}">Try it on ${k} new trials</button>`;
        if (n == null || n > 200) return `<div class="o-next"><p><b>Not settled.</b> If there is a difference, it is too small or too uneven to settle with 200 trials.</p></div>`;
        return `<div class="o-next"><p><b>Not settled yet.</b> Going by these trials, a fresh test with about ${n} should show the difference, if it is real, at least 8 times in 10.
            <span class="soft">New trials make a fresh test: adding them to these and looking again would find differences that are not there.</span></p>${go(Math.max(5, n))}</div>`;
    },
    /* Two measures at once. Nobody beats those on the line on both. */
    tradeoff(box, b, all) {
        const X = Lab.about.metrics[this.metric], Y = Lab.about.metrics[this.against], at = (k, w) => b.tables[k].find(r => r.scheduler === w && r.scenario === all);
        const pts = this.contestants(b).map(w => ({ w, x: at(this.metric, w), y: at(this.against, w) })).filter(p => p.x && p.y).map(p => ({ w: p.w, x: p.x.change, y: p.y.change, a: p.x, b: p.y }));
        const W = Math.max(480, box.clientWidth), H = 320, L = 74, B = 44, range = k => { const v = pts.map(p => p[k]), lo = Math.min(...v), hi = Math.max(...v), d = (hi - lo || Math.abs(hi) || 1) * 0.12; return [lo - d, hi + d]; }, [x0, x1] = range("x"), [y0, y1] = range("y");
        const x = v => L + (v - x0) / (x1 - x0) * (W - L - 16), y = v => H - B - (v - y0) / (y1 - y0) * (H - B - 12), tick = (v, m) => m.kind === "ratio" ? `${v > 0 ? "+" : v < 0 ? "−" : ""}${num(Math.abs(v * 100), Math.abs(v * 100) % 1 > 0.01 ? 1 : 0)}%` : num(v, 0).replace("-", "−");
        const front = pts.filter(p => !pts.some(q => q.x <= p.x && q.y <= p.y && (q.x < p.x || q.y < p.y))).sort((p, q) => p.x - q.x), put = [];
        const label = p => {                                // beside its point, wherever there is room
            const w = p.w.length * 7.3 + 4, px = x(p.x), py = y(p.y);
            for (const [dx, dy] of [[9, 4], [9, -9], [9, 17], [-w - 7, 4], [-w - 7, -9], [-w - 7, 17], [-w / 2, -13], [-w / 2, 22]]) { const q = [px + dx, py + dy - 11, w, 14]; if (q[0] > L && q[0] + w < W && q[1] > 0 && !put.some(o => q[0] < o[0] + o[2] && o[0] < q[0] + q[2] && q[1] < o[1] + o[3] && o[1] < q[1] + q[3])) { put.push(q); return `<text class="mono" x="${q[0]}" y="${q[1] + 11}">${esc(p.w)}</text>`; } }
            return "";
        };
        pts.forEach(p => put.push([x(p.x) - 6, y(p.y) - 6, 12, 12]));
        box.innerHTML = `<svg width="${W}" height="${H}" role="img" aria-label="${esc(X.label)} against ${esc(Y.label)}">
            ${ticks(y0, y1).map(t => `<line x1="${L}" x2="${W - 16}" y1="${y(t)}" y2="${y(t)}" stroke="var(--line)" ${t === 0 ? 'stroke-width="2"' : ""}/><text class="soft" x="${L - 8}" y="${y(t) + 4}" text-anchor="end">${tick(t, Y)}</text>`).join("")}
            ${ticks(x0, x1).map(t => `<line x1="${x(t)}" x2="${x(t)}" y1="12" y2="${H - B}" stroke="var(--line)" ${t === 0 ? 'stroke-width="2"' : ""}/><text class="soft" x="${x(t)}" y="${H - B + 17}" text-anchor="middle">${tick(t, X)}</text>`).join("")}
            <path d="${front.map((p, i) => i ? `H${x(p.x)}V${y(p.y)}` : `M${x(p.x)},${y(p.y)}`).join("")}" fill="none" stroke="var(--accent)" stroke-width="1.5" stroke-dasharray="4 4"/>
            ${pts.map(p => `<circle cx="${x(p.x)}" cy="${y(p.y)}" r="5.5" fill="${front.includes(p) ? "var(--accent)" : "var(--surface)"}" stroke="${front.includes(p) ? "var(--accent)" : "var(--faint)"}" stroke-width="2"><title>${esc(p.w)}: ${tick(p.x, X)}, ${tick(p.y, Y)}</title></circle>`).join("")}${pts.map(label).join("")}
            <text class="soft" x="${(L + W) / 2}" y="${H - 6}" text-anchor="middle">${esc(X.label)}, change from ${esc(b.reference)}</text></svg>
            <p class="small">Up and down: ${esc(Y.label.charAt(0).toLowerCase() + Y.label.slice(1))}${Y.unit ? `, ${esc(Y.unit)}` : ""}. Lower left is better on both. Nobody beats the filled ones on both measures at once; averages only, without their uncertainty.</p>`;
    },
    saveCsv(b) {
        const cols = ["metric", "scheduler", "scenario", "mean", "change", "change_low", "change_high", "p", "p_adjusted", "clear", "seeds"];
        download("cqlab_comparison.csv", "text/csv", [cols].concat(Object.entries(b.tables).flatMap(([k, rows]) => rows.map(r => cols.map(c => c === "metric" ? k : r[c] ?? "")))).map(csvRow).join("\n"));
    },
};
