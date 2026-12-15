/* CQLab: the page. Everything it shows comes from /api/, on this computer. */
"use strict";

const Lab = {
    about: null, work: null, armed: null, chosen: new Set(), timer: null, game: null, place: "first_fit",

    async init() {
        const saved = localStorage.getItem("cqlab-theme");
        this.theme(saved || (matchMedia("(prefers-color-scheme: dark)").matches ? "dark" : "light"));
        $("theme").onclick = () => { this.theme(document.documentElement.dataset.theme === "dark" ? "light" : "dark"); localStorage.setItem("cqlab-theme", document.documentElement.dataset.theme); this.redraw(); };
        try { this.about = await ask("/api/about"); }
        catch (e) { complain($("fatal"), `CQLab could not start: ${e.message}`); return; }
        if (!this.about.strength) { complain($("fatal"), "CQLab was updated while its server was running. Stop it (Ctrl-C in its terminal), start it again, and reload this page."); return; }
        this.edition(this.about.edition); Paint.refresh(); Watch.wire(); Tabs.onshow = tab => Outcome.view(tab); Match.init(); Setup.init(this.about); Design.init(this.about); Tune.init(this.about); Agent.init(this.about); this.setupPlay();
        addEventListener("hashchange", () => this.route());
        let wait; addEventListener("resize", () => { clearTimeout(wait); wait = setTimeout(() => this.redraw(), 150); });
        this.route();
        this.follow();
    },
    theme(t) { document.documentElement.dataset.theme = t; Paint.refresh(); },
    /* An edition with fewer pages, such as the beta, hides the others and what points to them. */
    edition(e) {
        const pages = e && e.pages; if (!pages) return;
        document.querySelectorAll("nav a").forEach(a => { if (!pages.includes(a.hash.slice(1))) a.hidden = true; });
        document.querySelectorAll("nav .side").forEach(s => { s.hidden = ![...s.querySelectorAll("a")].some(a => !a.hidden); });
        const note = $("formula-note"), to = note && note.querySelector('a[href="#agent"]');
        if (to && !pages.includes("agent")) { const before = to.previousSibling; while (to.nextSibling) to.nextSibling.remove(); to.remove(); if (before && before.nodeType === 3) before.textContent = before.textContent.replace(/\s*An\s*$/, ""); }
        if (e.release) document.querySelector(".brand span").textContent = `CQLab ${e.release} beta`;
    },

    route() {
        const hash = location.hash.slice(1) || "lab", cut = hash.indexOf("/"), page = cut < 0 ? hash : hash.slice(0, cut), arg = cut < 0 ? "" : hash.slice(cut + 1);
        const open = p => !this.about || !this.about.edition || !this.about.edition.pages || this.about.edition.pages.includes(p);
        const known = ["tune", "play", "agent", "design", "results"].includes(page) && open(page) ? page : "lab";        // #watch, #compare and #upgrade were pages of their own once
        document.querySelectorAll(".page").forEach(p => { p.hidden = p.id !== `page-${known}`; });
        document.querySelectorAll("nav a").forEach(a => a.hash === `#${known}` ? a.setAttribute("aria-current", "page") : a.removeAttribute("aria-current"));
        Tip.hide(); if (known !== "lab" && Watch.playing) Watch.pause();
        if (["compare", "upgrade"].includes(page)) history.replaceState(null, "", `#lab${arg && `/${arg}`}`);
        if (known === "lab") return page === "watch" && arg ? this.match(new URLSearchParams(arg)) : this.lab(decodeURIComponent(arg));
        if (known === "results") this.listResults();
        if (known === "design") Design.open();
        if (known === "tune") Tune.open();
        if (known === "agent") Agent.others();
        this.redraw();
    },
    redraw() {
        if (!$("page-lab").hidden) { Outcome.draw(); Watch.legendSafe(); Watch.resize(); }
        if (!$("page-play").hidden) this.drawGame();
        if (!$("page-agent").hidden) Agent.draw();
        if (!$("page-design").hidden) Design.list();
        if (!$("page-tune").hidden) Tune.draw();
    },

    // ── The experiment ─────────────────────────────────────────────────────

    lab(name) {
        if (name && name !== Outcome.name) return Outcome.open(name);
        if (!Watch.replays.length && !Match.turn) this.preview(); else this.redraw();
    },
    /* Opening the page: a first match is there without asking. */
    preview() { const s = Setup.body(); Match.base = 200 * ((s.seed || 1) - 1); if (Match.seed <= Match.base || Match.seed > Match.base + 200) Match.seed = Match.base + 1; Match.offer(s.scenarios, s.schedulers, null, this.rules(s)); Match.ask(); },
    rules: s => ({ jobs: s.jobs, warmup: s.warmup, go_on: s.go_on !== false, resend: s.resend !== false, short_sight: !!s.short_sight, midnight: !!s.midnight, settle: s.settle || 0, react: s.react, as_before: !!s.as_before, backfill: s.backfill, predictions: s.predictions, same_jobs: !!(s.upgrades && s.upgrades.length) }),
    /* #watch/ids=1,2 (recordings the server has) or #watch/on=...&seed=...&a=...&b=... */
    async match(p) {
        history.replaceState(null, "", "#lab");
        if (p.get("ids")) { complain($("w-error"), ""); Match.turn = (Match.turn || 0) + 1; try { await Watch.load(p.get("ids").split(",").map(Number)); Match.loose(""); } catch (e) { complain($("w-error"), e.message); } Tabs.show("watch"); $("tabs").scrollIntoView({ block: "start" }); return; }
        const on = p.get("on"), who = [p.get("a") || "fcfs", p.get("b")].filter(Boolean); if (on) { const [machine, short] = on.split("/"); Setup.mode = "apart"; Setup.picked = new Set([short]); Setup.last = short; Setup.choose(machine); }
        Setup.who = [...new Set([...who, ...Setup.who])]; Setup.drawWho(); const s = Setup.body(); Match.scenario = on || Match.scenario; Match.seed = Number(p.get("seed")) || 1; Match.base = 200 * Math.floor((Match.seed - 1) / 200); Match.offer(s.scenarios, s.schedulers, null, this.rules(s), who); Match.ask(); Tabs.show("watch"); $("tabs").scrollIntoView({ block: "start" });
    },

    busy() { return !!(this.work && this.work.status === "running"); },
    progress(html) { $("progress").innerHTML = html; $("progress").hidden = !html; },
    async run(body) {
        complain($("run-error"), ""); const s = body || Setup.body();
        try { this.work = await ask("/api/compare", s); } catch (e) { complain($("run-error"), e.message); $("run-error").scrollIntoView({ block: "center" }); return; }
        history.replaceState(null, "", "#lab"); Outcome.close(); Tabs.show("watch"); Setup.asked = body ? 0 : Setup.guess; Setup.fold(true);
        this.summary({ schedulers: [...s.schedulers, ...(s.upgrades || [])], scenarios: s.scenarios, rules: s, seeds: this.work.seeds });
        // While it runs, its matches play one after the other.
        const draws = this.work.seeds, shown = [s.schedulers[0], ...(s.upgrades || []).map(u => `${s.schedulers[0]} ${u}`), ...s.schedulers.slice(1)];       // in the order the result will have
        Match.offer(s.scenarios, shown, draws, this.rules(s)); Match.ask(true); this.follow();
    },
    /* The same again on other draws. */
    again(b, trials) {
        const r = b.rules;
        this.run({ schedulers: [b.reference, ...b.schedulers.filter(s => s !== b.reference)], scenarios: b.scenarios, trials, seed: null, jobs: r.jobs, warmup: r.warmup, go_on: r.go_on !== false, resend: r.resend !== false, settle: r.settle || 0, predictions: r.predictions || "exact", react: r.react || false, backfill: r.backfill || "easy" });
    },
    summary(b) {
        const who = Outcome.contestants({ made_with: {}, ...b }), machine = b.scenarios[0].split("/")[0], one = b.scenarios.every(s => s.split("/")[0] === machine), names = b.scenarios.map(s => placeName(s, one));
        Setup.line(`${one ? `<b>${machine === "mine" ? "Your own" : esc(machineName(machine))}</b>: ` : ""}${esc(names.slice(0, 5).join("; "))}${names.length > 5 ? ` and ${names.length - 5} more` : ""}<br><span class="small">${who.slice(0, 6).map(w => `<code>${esc(w)}</code>`).join(", ")}${who.length > 6 ? ` and ${who.length - 6} more` : ""}; ${b.seeds.length} trial${b.seeds.length > 1 ? "s" : ""}</span>`);
        Setup.fold(true);
    },

    async follow() {
        clearTimeout(this.timer);
        let w;
        try { w = await ask("/api/work"); } catch { this.timer = setTimeout(() => this.follow(), 3000); return; }
        const was = this.work && this.work.status;
        this.work = w; Setup.cost();
        if (w.kind === "compare" && !w.testing) {
            if (w.status === "running") {
                this.progress(`<div class="running"><h2>Playing ${w.total.toLocaleString()} matches</h2><div class="bar"><div style="width:${100 * w.done / w.total}%"></div></div></div>
                    <p class="small">${!w.done && w.made && w.made[0] < w.made[1] ? `Making the jobs: ${w.made[0]} of ${w.made[1]}. ` : ""}${w.done.toLocaleString()} done, ${hours(w.elapsed)}${w.done > 4 && w.elapsed > 5 ? `; about ${hours(w.elapsed / w.done * (w.total - w.done))} to go` : ""}. <button type="button" class="link" id="stop">Stop, and keep the trials that are complete</button></p>${w.agent_awaited ? `<p class="notice old">The matches wait for your agent to join: <code>./lab join my_agent.py</code> in a terminal, or see <a href="/api/agent" target="_blank" rel="noopener">what it needs to know</a>.</p>` : ""}`);
                $("stop").onclick = () => ask("/api/stop", {});
            } else if (was === "running") {
                if (w.board) { this.progress(""); Setup.learned(w); if (!$("page-lab").hidden) history.replaceState(null, "", `#lab/${encodeURIComponent(w.saved)}`); Outcome.take(w.board, w.saved, w.cut, w.study || null, true); }
                else { this.progress(`<h2>${w.status === "failed" ? "That did not work" : "Stopped"}</h2><p>${esc(w.error || "No trial was complete, so nothing was saved.")}</p>`); Setup.fold(false); }
            }
        }
        if (w.kind === "doubts") Hold.news(w, was);
        if (w.status === "running") this.timer = setTimeout(() => this.follow(), 500);
    },

    ruleGroups(option, not = "") {
        return [["Yours", s => s.mine], ["Simple orders", s => !s.mine && !s.site], ["As sites run them", s => s.site]].map(([label, fits]) => [label, this.about.schedulers.filter(s => fits(s) && s.name !== not)])
            .filter(([, all]) => all.length).map(([label, all]) => `<optgroup label="${label}">${all.map(option).join("")}</optgroup>`).join("");
    },
    /* The lists that your own scenarios appear in. */
    machines() {
        const played = $("play-scenario").value || "mini/network_heavy";
        $("play-scenario").innerHTML = this.about.machines.filter(m => ["mini", "mine"].includes(m.name) && m.scenarios.length).map(m => `<optgroup label="${esc(m.title_short)}">${m.scenarios.map(s => `<option value="${esc(s.name)}" ${s.name === played ? "selected" : ""}>${esc(title(s.short))}</option>`).join("")}</optgroup>`).join("");
        Setup.machines(); Setup.choose(Setup.machine); Agent.about = this.about; Agent.lists();
    },

    // ── Play ───────────────────────────────────────────────────────────────

    setupPlay() {
        this.machines();
        $("play-start").onclick = () => this.turn("/api/play", { scenario: $("play-scenario").value, seed: Number($("play-seed").value), jobs: Number($("play-jobs").value) });
    },
    async turn(path, body) {
        if (this.turning) return;
        this.turning = true;
        document.querySelectorAll("#game button, #play-start").forEach(b => b.disabled = true);
        try { this.game = await ask(path, body); this.showGame(); }
        catch (e) { $("game").insertAdjacentHTML("afterbegin", `<p class="notice bad">${esc(e.message)}</p>`); document.querySelectorAll("#game button").forEach(b => b.disabled = false); }
        this.turning = false; $("play-start").disabled = false;
    },
    traits(j, g) {
        const t = [];
        if (j.comm_frac > 0.2) t.push(j.neighbor ? "talks to neighbours" : "heavy network");
        if (j.io_frac > 0.12) t.push("heavy on files");
        const per = j.power_w / j.procs, top = (g.machine.power_max_w || 0) / g.system.total_procs;
        if (top && per > 0.55 * top) t.push("runs hot");
        if (j.mem_per_node_mb > 262144) t.push("needs big memory");
        return t.join(", ");
    },
    showGame() {
        const g = this.game, m = g.machine, r = g.result, free = g.system.free_procs;
        if (g.over) return this.gameOver();
        const links = m.uplink_load || [], byHand = this.place === "by_hand";
        if (!byHand || !g.queue.some(j => j.id === this.armed)) this.armed = null;
        this.chosen = new Set(); this.live = new Replay(g.scene);
        $("game").innerHTML = `<div class="board"><div class="panel"><h2>${g.system.queue_len} waiting, ${free} of ${g.system.total_procs} nodes free</h2>
            <div class="tools"><label for="place">Place it by</label><select id="place">${this.about.allocators.map(a => `<option value="${a}" ${a === this.place ? "selected" : ""}>${title(a)}</option>`).join("")}<option value="by_hand" ${byHand ? "selected" : ""}>hand: I choose the nodes</option></select></div>
            <p class="small">${byHand ? "Pick a job, then click the node it should start from. Shift-click adds or removes one node." : "Wide blocks ask for more time, tall ones for more nodes. Pale ones do not fit now: picking one holds nodes for it."}</p>
            <div class="queue">${g.queue.map((j, i) => {
                const fits = j.procs <= free, w = 20 + 80 * Math.min(1, Math.sqrt(j.walltime / 86400)), h = 6 + 34 * Math.sqrt(j.procs / g.system.total_procs), t = this.traits(j, g), c = APPS.indexOf(j.app);
                return `<button type="button" class="job ${fits ? "" : "wait"}" data-row="${i}" data-id="${j.id}"><i class="shape" style="width:${w}%;height:${h}px;${c >= 0 ? `background:var(--c${c + 1})` : ""}"></i><b>${j.procs} node${j.procs > 1 ? "s" : ""}, ${hours(j.walltime)}</b><span>${APP_NAMES[j.app] || ""}${APP_NAMES[j.app] ? ", " : ""}waiting ${hours(j.waited)}</span>${t ? `<span>${t}</span>` : ""}<span>user ${j.user}: ${j.user_jobs ? `${j.user_jobs} running` : "none running"}, ${num(100 * j.used, 0)}% of recent use</span></button>`;
            }).join("")}</div></div>
            <aside class="panel"><h2>The machine, ${Watch.clock(g.scene.now, g.scene)}</h2>
            <p id="hand" class="small" hidden></p>
            <div><canvas id="g-grid" aria-label="Which job holds each node"></canvas></div>
            <div id="g-key" class="key"></div>
            <div><canvas id="g-net" aria-label="Traffic between network groups"></canvas></div>
            <dl class="facts"><dt>Busiest link</dt><dd>${links.length ? num(100 * Math.max(...links), 0) + "% wanted" : "–"}</dd><dt>Running jobs take</dt><dd>${num(100 * ((m.stretch_mean || 1) - 1), 0)}% longer</dd>
            <dt>Hottest node</dt><dd>${m.hottest_c ? num(m.hottest_c, 0) + " °C" : "–"}</dd>${m.power_cap_w ? `<dt>Power</dt><dd>${num(100 * m.power_w / m.power_cap_w, 0)}% of the cap</dd>` : ""}
            <dt>Your picks</dt><dd>${g.moves}</dd><dt>Average wait so far</dt><dd>${hours(r.wait_h * 3600)}</dd><dt>Bounded slowdown so far</dt><dd>${num(r.slowdown, 2)}</dd><dt>Lost node-hours so far</dt><dd>${num(r.lost_node_h, 0)}</dd></dl>
            <h2>Let a rule play</h2><div class="row"><select id="helper" aria-label="Rule">${this.ruleGroups(s => `<option title="${esc(s.about)}">${esc(s.name)}</option>`, "random")}</select></div>
            <div class="row"><button type="button" data-steps="1">1 pick</button><button type="button" data-steps="20">20 picks</button><button type="button" data-steps="5000">To the end</button></div></aside></div>`;
        $("place").onchange = e => { this.place = e.target.value; this.showGame(); };
        $("game").querySelectorAll("[data-row]").forEach(b => b.onclick = () => {
            if (this.place === "by_hand") { this.armed = Number(b.dataset.id); this.chosen = new Set(); this.drawGame(); return; }
            this.turn("/api/play/move", { session: g.session, row: Number(b.dataset.row), allocator: this.place });
        });
        $("game").querySelectorAll("[data-steps]").forEach(b => b.onclick = () => this.turn("/api/play/let", { session: g.session, scheduler: $("helper").value, steps: Number(b.dataset.steps) }));
        const here = new Set(this.live.runs.map(q => q.job.app));
        $("g-key").innerHTML = APPS.map((a, i) => here.has(a) ? `<span><i style="background:var(--c${i + 1})"></i>${APP_NAMES[a]}</span>` : "").join("") + `<span><i style="background:var(--idle)"></i>idle</span>`;
        Tip.on($("g-grid"), (x, y) => { const n = x < 0 || !$("g-grid").hit ? -1 : $("g-grid").hit(x, y); return n < 0 ? "" : Watch.sayNode(this.live, n, this.scene); }, (x, y, e) => this.choose($("g-grid").hit(x, y), e.shiftKey));
        Tip.on($("g-net"), (x, y) => { const k = x < 0 || !$("g-net").hit ? -1 : $("g-net").hit(x, y); return k < 0 ? "" : Watch.sayGroup(this.live, this.scene, k); });
        this.drawGame();
    },
    drawGame() {
        if (!this.live || !$("g-grid")) return;
        const s = this.scene = this.live.at(this.live.now), need = this.needed(), hint = $("hand");
        Draw.grid($("g-grid"), this.live, s, { color: "app", height: 330, chosen: this.chosen }); Draw.network($("g-net"), this.live, s, { height: 330 });
        document.querySelectorAll("#game .job").forEach(b => b.classList.toggle("armed", Number(b.dataset.id) === this.armed));
        hint.hidden = this.place !== "by_hand";
        if (hint.hidden) return;
        const groups = new Set([...this.chosen].map(n => this.live.machine.nodes.group[n])).size, ready = need && this.chosen.size === need;
        hint.innerHTML = !need ? "Pick a job on the left first." : `Job ${this.armed}: ${this.chosen.size} of ${need} nodes chosen${this.chosen.size ? `, in ${groups} group${groups > 1 ? "s" : ""}` : ""}. <button type="button" id="hand-go" ${ready ? "" : "disabled"}>Start it here</button>`;
        if ($("hand-go")) $("hand-go").onclick = () => { const row = this.game.queue.findIndex(j => j.id === this.armed); this.turn("/api/play/move", { session: this.game.session, row, allocator: "first_fit", nodes: [...this.chosen].sort((a, b) => a - b) }); };
    },
    needed() { const j = this.game.queue.find(j => j.id === this.armed); return j ? j.procs : 0; },
    /* A click takes the free nodes from there on, as many as the job needs; with Shift, just that one. */
    choose(n, one) {
        const need = this.needed(), free = k => this.scene.owner[k] < 0 && !this.scene.down[k];
        if (this.place !== "by_hand" || !need || n < 0 || !free(n)) return;
        if (one) this.chosen.has(n) ? this.chosen.delete(n) : this.chosen.size < need && this.chosen.add(n);
        else { this.chosen = new Set(); for (let k = 0; k < this.live.size && this.chosen.size < need; k++) { const q = (n + k) % this.live.size; if (free(q)) this.chosen.add(q); } }
        this.drawGame();
    },
    gameOver() {
        const g = this.game, all = [{ scheduler: "you", ...g.result }, ...(g.rivals || [])].sort((a, b) => a.slowdown - b.slowdown); this.live = null;
        const mine = g.result.slowdown, near = x => Math.abs(x.slowdown - mine) < 1e-6 * mine, ties = (g.rivals || []).filter(near).map(x => x.scheduler), place = (g.rivals || []).filter(x => !near(x) && x.slowdown < mine).length;
        $("game").innerHTML = `<div class="panel" style="margin-top:1.2rem"><p class="verdict">${place === 0 && !ties.length ? "You beat every rule." : `You came ${["first", "second", "third", "fourth", "fifth"][place]} of ${all.length}${ties.length ? `, level with ${esc(ties.join(" and "))}` : ""}.`}</p>
            <p class="small">One short match says little about who is better: that is what an experiment is for.</p><div class="scroll"><table><thead><tr><th>Scheduler</th><th>Bounded slowdown</th><th>Average wait</th><th>Lost node-hours</th><th>Energy</th><th></th></tr></thead><tbody>
            ${all.map(x => `<tr><td class="${x.scheduler === "you" ? "clear" : ""}">${esc(x.scheduler)}</td><td>${num(x.slowdown, 2)}</td><td>${hours(x.wait_h * 3600)}</td><td>${num(x.lost_node_h, 0)}</td><td>${num(x.energy_mwh, 2)} MWh</td><td>${x.recording ? `<a href="#watch/ids=${g.mine},${x.recording}">Watch it beside yours</a>` : `<a href="#watch/ids=${g.mine}">Watch yours</a>`}</td></tr>`).join("")}</tbody></table></div></div>`;
    },

    // ── Results ────────────────────────────────────────────────────────────

    async listResults() {
        try { this.drawResults(await ask("/api/results")); } catch (e) { $("result-list").innerHTML = `<p class="notice bad">${esc(e.message)}</p>`; }
    },
    drawResults(list) {
        const box = $("result-list"), day = s => new Date(s * 1000).toLocaleString(undefined, { day: "numeric", month: "short", hour: "2-digit", minute: "2-digit" });
        const many = (n, one) => `${n} ${one}${n === 1 ? "" : "s"}`;
        box.innerHTML = list.length ? list.map(r => r.damaged ? `<article class="own"><h3>${esc(r.name)}</h3><p class="small">This file cannot be read.</p><div class="tools"><button type="button" class="quiet" data-do="remove" data-name="${esc(r.name)}">Remove</button></div></article>`
            : `<article class="own"><h3><a href="#lab/${encodeURIComponent(r.name)}">${esc(r.name)}</a></h3>
            <p>${r.best == null ? "" : r.best === r.reference || r.change >= 0 ? `Nobody beat <code>${esc(r.reference)}</code> on ${r.measure}.` : r.clear ? `<code>${esc(r.best)}</code> did best: ${r.measure} ${num(-100 * r.change, 0)}% lower than <code>${esc(r.reference)}</code>.` : `No clear winner. <code>${esc(r.best)}</code> looks best.`}</p>
            <p class="small">${day(r.when)}. ${many(r.schedulers.length, "scheduler")}, ${many(r.scenarios.length, "scenario")}, ${many(r.seeds, "trial")}${r.seed ? ` of seed ${r.seed}` : ""}${r.dataset && r.dataset !== this.about.dataset ? `, jobs of version ${esc(r.dataset)}` : ""}${r.foresaw ? ", made when backfilling knew run times" : ""}.${r.upgrade ? " With upgrades of the machine." : ""}${r.doubted ? " Checked whether it holds." : ""}</p>
            <div class="tools"><button type="button" data-do="open" data-name="${esc(r.name)}">Open</button><button type="button" class="quiet" data-do="rename" data-name="${esc(r.name)}">Rename</button><a class="button quiet" href="/api/result/file?name=${encodeURIComponent(r.name)}" download>Save a copy</a><button type="button" class="quiet" data-do="remove" data-name="${esc(r.name)}">Remove</button></div></article>`).join("")
            : `<p>None yet. Every experiment you run is kept here.</p>`;
        $("r-open").onchange = async e => {
            const f = e.target.files[0]; e.target.value = ""; if (!f) return; complain($("r-error"), "");
            try { const said = await ask("/api/result/bring", { name: f.name, text: await f.text() }); this.drawResults(said.results); location.hash = `#lab/${encodeURIComponent(said.name)}`; } catch (err) { complain($("r-error"), err.message); }
        };
        box.onclick = async e => {
            const b = e.target.closest("button[data-do]"); if (!b) return; const name = b.dataset.name, tools = b.closest(".tools");
            const go = async (path, body) => { try { this.drawResults(await ask(path, body)); } catch (err) { tools.insertAdjacentHTML("afterend", `<p class="notice bad">${esc(err.message)}</p>`); } };
            if (b.dataset.do === "open") location.hash = `#lab/${encodeURIComponent(name)}`;
            if (b.dataset.do === "remove") { if (b.dataset.sure) return go("/api/result/remove", { name }); b.dataset.sure = 1; b.textContent = "Really remove it?"; b.classList.remove("quiet"); }
            if (b.dataset.do === "rename") {
                tools.innerHTML = `<form class="row"><input type="text" maxlength="60" aria-label="New name" value="${esc(name)}"><button type="submit">Save name</button></form>`;
                const i = tools.querySelector("input"); i.focus(); i.select(); tools.querySelector("form").onsubmit = ev => { ev.preventDefault(); go("/api/result/rename", { name, to: i.value }); };
            }
        };
    },
};
Lab.init();
