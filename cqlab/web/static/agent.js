/* CQLab: an agent that is asked now and then. One match, with everything that is said in it. */
"use strict";

const Agent = {
    about: null, kind: "example", example: "", events: new Set(["ended"]), when: ["queue > 50"], beside: new Set(["fcfs", "sjf", "least_area"]),
    talk: null, calls: [], open: 0, seen: 0, live: null, auto: 0, turn: 0,

    EVENTS: { sent: "A job is sent", ended: "A job ends", cut: "A job is cut short", nodes: "Nodes fail or come back" },
    /* Conditions one might like, in words. */
    IDEAS: [["queue > 50", "more than 50 jobs wait"], ["free > 0.1 * total and queue > 0", "a tenth of the nodes idles while jobs wait"], ["longest > 12 * 3600", "somebody has waited for 12 hours"], ["demand > 2 * total", "jobs for two whole machines wait"], ["network_load > 1", "a network link is over full"], ["hour < 1", "a new day begins"]],

    init(about) {
        this.about = about; this.example = about.agents.examples[0].name;
        $("ag-events").innerHTML = Object.entries(this.EVENTS).map(([k, label]) => `<button type="button" data-event="${k}" aria-pressed="${this.events.has(k)}" title="${esc(about.agents.events[k])}">${label}</button>`).join("");
        $("ag-events").onclick = e => { const b = e.target.closest("[data-event]"); if (!b) return; const k = b.dataset.event; this.events.has(k) ? this.events.delete(k) : this.events.add(k); b.setAttribute("aria-pressed", this.events.has(k)); };
        $("ag-ideas").innerHTML = this.IDEAS.map(([f, say]) => `<option value="${esc(f)}">${say}</option>`).join("");
        const addWhen = async () => {
            const text = $("ag-when").value.trim(); if (!text) return true;
            try { await ask("/api/agent/spec", { agent: "you", timing: { when: [text] } }); } catch (e) { complain($("ag-error"), e.message); return false; }
            if (!this.when.includes(text)) this.when.push(text); $("ag-when").value = ""; complain($("ag-error"), ""); this.drawWhen(); return true;
        };
        this.addWhen = addWhen; $("ag-when-go").onclick = addWhen; $("ag-when").onkeydown = e => { if (e.key === "Enter") { e.preventDefault(); addWhen(); } };
        $("ag-whens").onclick = e => { const b = e.target.closest("[data-drop]"); if (b) { this.when.splice(Number(b.dataset.drop), 1); this.drawWhen(); } };
        $("ag-who").onchange = e => { if (e.target.name === "ag-kind") { this.kind = e.target.value; this.drawWho(); } };
        $("ag-beside").innerHTML = ["fcfs", "sjf", "least_area", "fair_share", "aging"].map(s => `<button type="button" data-rule="${s}" aria-pressed="${this.beside.has(s)}">${s}</button>`).join("");
        $("ag-beside").onclick = e => { const b = e.target.closest("[data-rule]"); if (!b) return; const s = b.dataset.rule; if (this.beside.has(s)) this.beside.delete(s); else { if (this.beside.size >= 3) return complain($("ag-error"), "Three rules at most beside an agent."); this.beside.add(s); } complain($("ag-error"), ""); b.setAttribute("aria-pressed", this.beside.has(s)); };
        $("ag-thinks").onchange = () => { $("ag-thinks-n").parentElement.hidden = $("ag-thinks").value !== "fixed"; };
        $("ag-form").onsubmit = e => { e.preventDefault(); this.start(); };
        $("ag-calls").onclick = e => { const b = e.target.closest("[data-call]"); if (b) this.look(Number(b.dataset.call)); };
        this.drawWhen(); this.drawWho(); this.lists();
    },
    /* The scenarios, one's own among them. */
    lists() {
        const now = $("ag-scenario").value || "mini/network_heavy";
        $("ag-scenario").innerHTML = this.about.machines.filter(m => m.scenarios.length).map(m => `<optgroup label="${esc(m.title_short)}">${m.scenarios.map(s => `<option value="${esc(s.name)}" ${s.name === now ? "selected" : ""}>${esc(Title(s.short))}</option>`).join("")}</optgroup>`).join("");
    },
    drawWhen() { $("ag-whens").innerHTML = this.when.map((w, i) => `<li><code>${esc(w)}</code><button type="button" class="quiet" data-drop="${i}" aria-label="Remove ${esc(w)}">✕</button></li>`).join(""); },
    drawWho() {
        const here = location.origin, ex = this.about.agents.examples.find(x => x.name === this.example);
        $("ag-about").innerHTML = {
            example: () => `<div class="row"><select id="ag-example" aria-label="Example">${this.about.agents.examples.map(x => `<option ${x.name === this.example ? "selected" : ""}>${esc(x.name)}</option>`).join("")}</select></div><p class="small">${esc(ex.about)}</p><details><summary>Its code, to start from</summary><pre class="code">${esc(ex.code.replace(/^def \w+/, "def decide"))}</pre></details>`,
            joined: () => `<p class="small">Start the match, then your agent, in either order. With Python, write <code>decide(state)</code> into a file and run:</p><pre class="code">./lab join my_agent.py</pre><p class="small">Anything else that can open a web address joins too, a language model with a terminal among them. <a href="/api/agent" target="_blank" rel="noopener">What it needs to know</a> stands at:</p><pre class="code">${here}/api/agent</pre><p class="small">An app that uses tools over MCP, such as Claude, connects to this address and is then simply asked to play:</p><pre class="code">${here}/mcp</pre>`,
            address: () => `<label class="field">Address <input id="ag-url" type="text" value="${esc(this.url || "http://127.0.0.1:9000")}" spellcheck="false"></label><p class="small">Your server gets every state in a POST, and answers with its selection in the reply. It has to run on this computer.</p>`,
            you: () => `<p class="small">You are asked here, beside the machine, and answer with a rule or with jobs. The clock stands still while you think.</p>`,
        }[this.kind]();
        if ($("ag-example")) $("ag-example").onchange = e => { this.example = e.target.value; this.drawWho(); };
        if ($("ag-url")) $("ag-url").oninput = e => { this.url = e.target.value; };
    },

    timing() {
        const t = {}, pick = id => `${$(id).value || 0}${$(`${id}-unit`).value}`;
        if ($("ag-fixed").checked) t.every = pick("ag-every");
        if ($("ag-happens").checked) { t.on = [...this.events]; t.when = this.when; }
        if (Number($("ag-gap").value) > 0) t.gap = pick("ag-gap");
        const thinks = $("ag-thinks").value; if (thinks === "real") t.thinks = "real"; if (thinks === "fixed") t.thinks = `${$("ag-thinks-n").value || 0}s`;
        const menu = $("ag-rules").value.split(",").map(s => s.trim()).filter(Boolean); if (menu.length) t.rules = menu;
        if (Number($("ag-show").value) !== 50) t.show = Math.round(Number($("ag-show").value)) || 0;
        return t;
    },
    base() { return { example: this.example, joined: "joined", address: (this.url || "http://127.0.0.1:9000").trim(), you: "you" }[this.kind]; },
    setup() { return { agent: this.base(), timing: this.timing(), scenario: $("ag-scenario").value, seed: Number($("ag-seed").value) || 1, jobs: Number($("ag-jobs").value) || null, beside: [...this.beside] }; },

    async start() {
        complain($("ag-error"), ""); if (!await this.addWhen()) return;
        const body = this.setup();
        if (!$("ag-fixed").checked && !($("ag-happens").checked && (this.events.size || this.when.length))) return complain($("ag-error"), "Say when the agent is asked: at fixed times, when something happens, or both.");
        $("ag-go").disabled = true;
        try {
            if (this.talk && this.talk.status === "running") await ask("/api/agent/stop", { id: this.talk.talk });
            this.take(await ask("/api/agent/start", body), body);
        } catch (e) { complain($("ag-error"), e.message); }
        $("ag-go").disabled = false;
    },
    take(v, body) {
        this.talk = v; this.body = body; this.calls = []; this.open = 0; this.seen = 0; this.live = null; this.auto = 0; this.asked = null; this.named = new Set();
        $("ag-empty").hidden = true; $("ag-match").hidden = false; $("ag-look").hidden = $("ag-question").hidden = $("ag-after").hidden = true; $("ag-calls").innerHTML = ""; $("ag-grid").parentElement.hidden = true; $("ag-strip").innerHTML = $("ag-more").textContent = ""; $("ag-strip").previousElementSibling.hidden = true;
        this.follow(++this.turn);
    },
    async follow(turn) {
        let wait = 60;
        while (turn === this.turn) {
            let v; try { v = await ask(`/api/agent/talk?id=${this.talk.talk}&from=${this.calls.length}&scene=${this.seen}`); } catch (e) { if (turn === this.turn) complain($("ag-error"), e.message); return; }
            if (turn !== this.turn) return;
            this.talk = v; this.seen = v.scenes; this.calls.push(...v.calls); if (v.scene) this.live = new Replay(v.scene);
            this.draw(v.calls.length > 0, !!v.scene);
            if (v.status !== "running" && this.calls.length >= v.asked && v.rows.slice(1).every(Boolean)) return;
            if (v.question && v.question.call === this.said) wait = 40;
            await new Promise(r => setTimeout(r, wait)); wait = v.calls.length || v.question ? 120 : Math.min(500, wait * 1.4);
        }
    },

    /* A match that somebody else started, such as an app over MCP: offer to look on. */
    async others() {
        clearTimeout(this.watching); if ($("page-agent").hidden) return;
        let all = []; try { all = await ask("/api/agent/talks"); } catch { /* the next time */ }
        const mine = this.talk && this.talk.talk, busy = this.talk && this.talk.status === "running", t = busy ? null : all.find(x => x.status === "running" && x.talk !== mine), box = $("ag-other");
        box.hidden = !t;
        if (t) { box.innerHTML = `<div class="tools first"><h2>An agent is playing</h2><button type="button" class="main" id="ag-join">Look on</button></div><p class="small"><code>${esc(t.agent)}</code> on ${esc(placeName(t.scenario))}, ${t.asked} question${t.asked === 1 ? "" : "s"} so far. It was not started on this page.</p>`; $("ag-join").onclick = async () => { box.hidden = true; try { this.take(await ask(`/api/agent/talk?id=${t.talk}`), { scenario: t.scenario, jobs: t.jobs }); } catch (e) { complain($("ag-error"), e.message); } }; }
        this.watching = setTimeout(() => this.others(), 3000);
    },
    draw(news = true, scene = true) {
        const v = this.talk; if (!v) return;
        const last = this.calls[this.calls.length - 1], on = v.status === "running", ms = this.calls.length ? this.calls.map(c => c.ms).sort((a, b) => a - b)[this.calls.length >> 1] : 0, faults = this.calls.filter(c => c.problem).length;
        const alone = on && v.joins && !v.here && !this.calls.length;
        $("ag-title").innerHTML = v.status === "failed" ? "The match could not go on" : alone ? "Waiting for your agent to join" : on ? (last ? `${last.clock}, the match goes on` : "The match goes on") : v.status === "stopped" ? "Stopped" : "The match is over";
        $("ag-said").innerHTML = alone ? `Run <code>./lab join my_agent.py</code>, or have it ask at <code>${esc(location.origin)}/api/agent/next</code>.`
            : `${this.calls.length.toLocaleString()} question${this.calls.length === 1 ? "" : "s"}${this.calls.length && this.kindOf() !== "you" ? `, ${ms < 10 ? num(ms, ms < 1 ? 2 : 1) : num(ms, 0)} ms for an answer` : ""}${faults ? `, <b class="worse">${faults} without an answer that could be used</b>` : ""}. <span class="small"><code>${esc(v.agent)}</code> on ${esc(placeName(v.scenario))}</span>`;
        $("ag-stop").hidden = !on; $("ag-stop").onclick = () => ask("/api/agent/stop", { id: v.talk }).catch(() => {});
        complain($("ag-fail"), v.error);
        if (news || !on) { this.strip(); this.list(); }
        if (!on) $("ag-grid").parentElement.hidden = true; else if (scene && this.live) this.machine();
        this.question(v.question);
        if (!on && this.calls.length >= v.asked) this.after();
    },
    kindOf() { return this.talk.agent.startsWith("you ") ? "you" : ""; },

    /* Which rule was in force when, and when it was asked. */
    strip() {
        const box = $("ag-strip"), c = this.calls; if (!c.length) return; box.previousElementSibling.hidden = false;
        const W = Math.max(320, box.clientWidth), H = 64, a = c[0].time, b = Math.max(c[c.length - 1].time + (this.talk.status === "running" ? 0 : 1800), a + 3600, this.live ? this.live.now : 0), x = t => (t - a) / (b - a) * W;
        const rules = [], color = r => { let i = rules.indexOf(r); if (i < 0) { i = rules.length; rules.push(r); } return i < 8 ? `var(--c${i + 1})` : "var(--faint)"; };
        const parts = []; c.forEach(q => { const r = q.in_force.rule, p = parts[parts.length - 1]; if (p && p.r === r) return; if (p) p.to = q.time; parts.push({ r, from: q.time, to: b }); });
        const marks = c.length > W / 2 ? c.filter((_, i) => i % Math.ceil(2 * c.length / W) === 0) : c;
        box.innerHTML = `<svg width="${W}" height="${H}" role="img" aria-label="The rule in force over time">${parts.map(p => `<rect x="${x(p.from).toFixed(1)}" y="8" width="${Math.max(1, x(p.to) - x(p.from) - 1).toFixed(1)}" height="22" rx="2" fill="${color(p.r)}"/>`).join("")}
            ${marks.map(q => `<path d="M${x(q.time).toFixed(1)} ${q.why.includes("timer") || q.why.includes("start") ? "34v7" : "45v7"}" stroke="${q.problem ? "var(--critical)" : "var(--soft)"}"/>`).join("")}</svg>
            <div class="key">${rules.slice(0, 8).map(r => `<span><i style="background:${color(r)}"></i>${r === "none" ? "only the jobs it names" : `<code>${esc(r)}</code>`}</span>`).join("")}${rules.length > 8 ? `<span><i style="background:var(--faint)"></i>${rules.length - 8} more</span>` : ""}<span class="small">Marks: asked at a fixed time (upper row), because something happened (lower row)</span></div>`;
        const svg = box.querySelector("svg"), find = px => { const t = a + px / W * (b - a); let best = c[0]; for (const q of c) { if (q.time > t) break; best = q; } return best; };
        svg.onpointermove = e => { const q = find(e.clientX - svg.getBoundingClientRect().left); Tip.show(e, `<b>${esc(q.clock)}</b>, ${Asked.why(q)}<br>${q.queue} waiting, ${num(100 * q.free / q.total, 0)}% of the nodes free<br>${Asked.answer(q)}`); };
        svg.onpointerleave = () => Tip.hide(); svg.onclick = e => this.look(find(e.clientX - svg.getBoundingClientRect().left).call);
    },
    list() {
        const c = this.calls, shown = c.slice(-300).reverse();
        $("ag-calls").innerHTML = shown.map(q => `<tr class="open ${q.call === this.open ? "on" : ""} ${q.problem ? "fault" : ""}" data-call="${q.call}"><td>${esc(q.clock)}</td><td>${Asked.why(q)}</td><td>${q.queue}</td><td>${num(100 * q.free / q.total, 0)}%</td><td><button type="button" class="link" title="See the whole state">${Asked.answer(q)}</button></td></tr>`).join("");
        $("ag-more").textContent = c.length > 300 ? `The latest 300 of ${c.length.toLocaleString()}. Click the picture above for an earlier one.` : "";
    },
    /* One question and its answer, in full. */
    async look(n) {
        const q = this.calls.find(x => x.call === n); if (!q) return; this.open = n; this.list();
        try { const s = await ask(`/api/agent/state?id=${this.talk.talk}&call=${n}`); if (this.open !== n) return;
            $("ag-look").hidden = false; $("ag-look").innerHTML = `<div class="tools first"><h2>Question ${n}, ${esc(q.clock)}</h2><button type="button" class="quiet" id="ag-prev" ${n > 1 ? "" : "disabled"}>Earlier</button><button type="button" class="quiet" id="ag-next" ${n < this.calls.length ? "" : "disabled"}>Later</button><button type="button" class="quiet" id="ag-shut">Close</button></div>
                <div class="two-json"><div><h3>What CQLab sent</h3><pre class="code">${esc(this.json(s))}</pre></div><div><h3>What the agent selected</h3><pre class="code">${esc(q.said ? this.json(q.said) : "{}")}</pre><p class="small">${q.problem ? `Its answer could not be used: ${esc(q.problem)}. ` : q.said && (q.said.rule || q.said.jobs) ? "" : "Nothing new: what was in force goes on. "}In force after that: <code>${esc(q.in_force.rule)}</code>${q.in_force.jobs.length ? `, after ${q.in_force.jobs.length} job${q.in_force.jobs.length > 1 ? "s" : ""} of its choice` : ""}.</p></div></div>`;
            $("ag-prev").onclick = () => this.look(n - 1); $("ag-next").onclick = () => this.look(n + 1); $("ag-shut").onclick = () => { $("ag-look").hidden = true; this.open = 0; this.list(); };
        } catch (e) { complain($("ag-fail"), e.message); }
    },
    /* JSON with one job a line, so that it can be read. */
    json(o) {
        const flat = x => JSON.stringify(x), one = (k, v) => Array.isArray(v) && v.length && typeof v[0] === "object" ? `  ${flat(k)}: [\n${v.map(x => `    ${flat(x)}`).join(",\n")}\n  ]` : v && typeof v === "object" && !Array.isArray(v) && flat(v).length > 90 ? `  ${flat(k)}: {\n${Object.entries(v).map(([a, b]) => `    ${flat(a)}: ${flat(b)}`).join(",\n")}\n  }` : `  ${flat(k)}: ${flat(v)}`;
        return `{\n${Object.entries(o).filter(([k]) => k !== "ticket").map(([k, v]) => one(k, v)).join(",\n")}\n}`;
    },
    machine() {
        const r = this.live, s = r.at(r.now); $("ag-grid").parentElement.hidden = false;
        Draw.grid($("ag-grid"), r, s, { color: "app", height: 260 });
        const busy = s.owner.filter(o => o >= 0).length; $("ag-now").textContent = `The machine, ${Watch.clock(r.now, r.rec)}: ${num(100 * busy / r.size, 0)}% of the nodes busy, coloured by application`;
        Tip.on($("ag-grid"), (x, y) => { const n = x < 0 || !$("ag-grid").hit ? -1 : $("ag-grid").hit(x, y); return n < 0 ? "" : Watch.sayNode(r, n, s); });
    },

    // ── When you are the agent ─────────────────────────────────────────────

    question(q) {
        const box = $("ag-question");
        if (!q || this.talk.status !== "running") { if (this.talk.status !== "running" || !this.auto) box.hidden = true; return; }
        if (this.said === q.call && !q.problem && this.waited > Date.now() - 400) return;
        if (this.auto > 0 && !q.problem) { this.auto--; return this.say(q, {}); }
        const key = `${this.talk.talk}/${q.call}/${q.problem || ""}`; if (this.asked === key) return; this.asked = key; this.named = new Set();
        const m = q.machine, force = q.in_force.rule; box.hidden = false;
        box.innerHTML = `<div class="tools first"><h2>Your turn, ${esc(q.clock)}</h2></div><p>Asked because: ${Asked.why(q)}. ${m.queue} job${m.queue === 1 ? "" : "s"} wait${m.queue === 1 ? "s" : ""}, ${m.free.toLocaleString()} of ${m.total.toLocaleString()} nodes are free, ${m.running} jobs run. Since the last question ${q.news.sent} were sent, ${q.news.started} started and ${q.news.ended} ended.</p>
            ${q.problem ? `<p class="notice bad">${esc(q.problem)}</p>` : ""}
            <div class="row"><label class="inline">From now on <select id="ag-rule">${(q.choices.rules || []).map(r => `<option ${r === force ? "selected" : ""}>${esc(r)}</option>`).join("")}${q.choices.rules.includes(force) ? "" : `<option selected>${esc(force)}</option>`}<option value="none" ${force === "none" ? "selected" : ""}>none: only the jobs I name</option></select></label>
            <button type="button" class="main" id="ag-answer">Go on</button><button type="button" id="ag-ten">Go on, and the same for 10 questions</button></div>
            ${q.queue.length ? `<p class="small">Or name jobs that go first, in the order you click them:</p><div class="chips jobs">${q.queue.slice(0, 40).map(j => `<button type="button" data-name="${j.id}" aria-pressed="false" title="${esc(`asks for ${hours(j.walltime)}, has waited ${hours(j.waited)}`)}"><b></b>${j.procs} node${j.procs > 1 ? "s" : ""}, ${hours(j.walltime)}${j.fits ? "" : " ·"}</button>`).join("")}</div><p class="small">${q.queue.some(j => !j.fits) ? "Those with a dot do not fit now: nodes would be held for them. " : ""}${q.queue_more || q.queue.length > 40 ? `${q.queue_more + Math.max(0, q.queue.length - 40)} more wait.` : ""}</p>` : ""}`;
        box.onclick = e => {
            const b = e.target.closest("[data-name]"); if (b) { const id = Number(b.dataset.name); this.named.has(id) ? this.named.delete(id) : this.named.add(id); box.querySelectorAll("[data-name]").forEach(x => { const i = [...this.named].indexOf(Number(x.dataset.name)); x.setAttribute("aria-pressed", i >= 0); x.querySelector("b").textContent = i >= 0 ? `${i + 1}. ` : ""; }); return; }
            const go = e.target.id === "ag-answer" ? 0 : e.target.id === "ag-ten" ? 9 : -1; if (go < 0) return;
            const said = {}, r = $("ag-rule").value; if (r !== force || this.named.size) said.rule = r; if (this.named.size) said.jobs = [...this.named]; this.auto = go; this.say(q, said);
        };
    },
    async say(q, said) {
        this.said = q.call; this.waited = Date.now(); $("ag-question").querySelectorAll("button").forEach(b => { b.disabled = true; });
        try { await ask("/api/agent/say", { id: this.talk.talk, call: q.call, said }); } catch (e) { if (this.talk.status === "running") complain($("ag-fail"), e.message); }
    },

    // ── When it is over ────────────────────────────────────────────────────

    after() {
        const v = this.talk, rows = v.rows.filter(r => r && !r.error), mine = v.rows[0], box = $("ag-after"); box.hidden = false;
        const order = [...rows].sort((a, b) => a.slowdown - b.slowdown), place = mine ? order.indexOf(mine) : -1, watch = v.recordings.filter(Boolean).slice(0, 4);
        const spec = this.kindOf() === "you" ? "" : v.agent, quoted = s => `"${s}"`;
        box.innerHTML = `${mine ? `<p class="verdict">${place === 0 ? `<code>${esc(mine.scheduler.split(" <")[0])}</code> did best on these jobs.` : `<code>${esc(order[0].scheduler)}</code> did better on these jobs.`}</p><p class="small">One match says little about who is better. An experiment with many trials can tell.</p>` : v.status === "stopped" && rows.length ? `<p class="small">The rules played the same match to its end:</p>` : ""}
            ${rows.length ? `<div class="scroll"><table><thead><tr><th>Scheduler</th><th>Bounded slowdown</th><th>Average wait</th><th>Time to result</th><th>Unequal treatment</th></tr></thead><tbody>${order.map(r => `<tr><td class="${r === mine ? "clear" : ""}"><code>${esc(r.scheduler)}</code></td><td>${num(r.slowdown, 2)}</td><td>${hours(r.wait_h * 3600)}</td><td>${hours(r.turnaround_h * 3600)}</td><td>${num(r.unfair, 0)}</td></tr>`).join("")}</tbody></table></div>` : ""}
            <div class="tools">${watch.length ? `<a class="button" href="#watch/ids=${watch.join(",")}">Watch ${watch.length > 1 ? "them side by side" : "it"}</a>` : ""}${spec && v.status === "done" ? `<button type="button" id="ag-compare">Compare over 12 trials</button>` : ""}<button type="button" class="quiet" id="ag-save">Save the dialogue (JSON)</button></div>
            ${spec ? `<p class="small">The same in the terminal${/^(joined|http)/.test(spec) ? ", with a file of yours" : ""}:</p><pre class="code">./lab compare ${[...this.beside].join(" ") || "fcfs"} ${esc(quoted(spec.replace(/^joined(?= )/, "my_agent.py")))} --on ${esc(/[^\w/]/.test(v.scenario) ? quoted(v.scenario) : v.scenario)} --seeds 12</pre>` : ""}`;
        if ($("ag-compare")) $("ag-compare").onclick = () => {
            const [machine, short] = v.scenario.split("/"), who = [...(this.beside.size ? this.beside : ["fcfs"]), spec], jobs = this.body.jobs;
            location.hash = "#lab"; Setup.mode = "apart"; Setup.picked = new Set([short]); Setup.last = short; Setup.choose(machine); Setup.who = who; Setup.drawWho(); if (jobs) $("jobs").value = jobs; $("trials").value = 12; Setup.cost();
            Lab.run();
        };
        $("ag-save").onclick = async () => {
            const all = []; $("ag-save").disabled = true;
            for (const q of this.calls) all.push({ state: await ask(`/api/agent/state?id=${v.talk}&call=${q.call}`), answer: q.said, in_force: q.in_force, ms: q.ms, problem: q.problem });
            download("cqlab_dialogue.json", "application/json", JSON.stringify({ agent: v.agent, scenario: v.scenario, draw: v.seed, result: mine || null, calls: all })); $("ag-save").disabled = false;
        };
    },
};
