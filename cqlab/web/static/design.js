/* CQLab: the Design page. Scenarios of your own: one of ours with changes, or a real trace. */
"use strict";

const round = x => +x.toPrecision(6);

const Design = {
    mine: [], look: null, shown: null,

    init(about) {
        this.about = about;
        const ours = about.machines.filter(m => m.name !== "mine");
        for (const id of ["d-machine", "t-machine"]) $(id).innerHTML = ours.map(m => `<option value="${m.name}">${esc(m.name)}, usually ${m.nodes.toLocaleString()} nodes</option>`).join("");
        for (const id of ["d", "t"]) $(`${id}-machine`).addEventListener("change", () => this.layouts(id)), this.layouts(id);
        $("d-machine").onchange = () => this.bases(); $("d-base").onchange = () => this.start();
        document.querySelectorAll("[name=d-kind]").forEach(r => r.onchange = () => this.kind(r.value));
        $("d-knobs").innerHTML = KNOBS.map(([name, rows], i) => `<details ${i ? "" : "open"}><summary>${name} <span class="count" data-count="${i}"></span></summary>${rows.map(([k, l, u, f]) => { const c = about.changes[k]; return `<label class="knob" title="${esc(c.about)}"><span>${l}</span><input type="number" step="any" min="${round(c.low * f)}" max="${round(c.high * f)}" data-key="${k}"><span>${u}</span></label>`; }).join("")}</details>`).join("")
            + `<details><summary>Applications <span class="count" data-count="mix"></span></summary><p class="small">How many of the users' programs are of each kind, relative to the others.</p>${Object.keys(about.mix).map(a => `<label class="knob"><span>${APP_NAMES[a]}</span><input type="number" step="any" min="0" data-mix="${a}"><span></span></label>`).join("")}</details>`;
        $("d-knobs").oninput = () => this.count();
        $("d-form").onsubmit = e => { e.preventDefault(); this.make(false); };
        $("t-form").onsubmit = e => { e.preventDefault(); this.bring(false); };
        $("t-file").onchange = () => { const f = $("t-file").files[0]; if (f && !$("t-name").value) $("t-name").value = f.name.replace(/\.(swf|txt|gz)/gi, "").replace(/[^A-Za-z0-9_-]+/g, "_").slice(0, 40); };
        $("d-list").onclick = e => { const b = e.target.closest("button[data-do]"); if (b) this.act(b.dataset.do, b.dataset.name); };
        $("d-real").onclick = () => this.real(`${$("d-machine").value}/${$("d-base").value}`);
        this.bases();
    },
    layouts(id) {
        const all = this.about.machines.find(m => m.name === $(`${id}-machine`).value).layouts || []; $(`${id}-layout-box`).hidden = !all.length;
        $(`${id}-layout`).innerHTML = all.map(l => `<option value="${l.name}">${esc(l.label)}</option>`).join("");
    },
    machine(id) { const l = $(`${id}-layout`).value; return $(`${id}-machine`).value + (l ? `-${l}` : ""); },
    /* Beside what real machines were sent: a bar from the lowest to the highest, a mark for this one. */
    async real(name) {
        const box = $("d-realism"); box.innerHTML = `<p class="small">Looking at its jobs…</p>`;
        let said; try { said = await ask(`/api/realism?scenario=${encodeURIComponent(name)}`); } catch (e) { box.innerHTML = `<p class="notice bad">${esc(e.message)}</p>`; return; }
        const show = { s: x => hours(x), "%": x => `${num(100 * x, x < 0.1 ? 1 : 0)}%`, x: x => num(x, 2) }, inside = said.rows.filter(r => r.inside).length, names = Object.keys(said.machines);
        const at = (r, v) => { const f = r.unit === "x" ? x => x : x => Math.log(Math.max(x, r.unit === "s" ? 0.5 : 1e-4)), a = f(r.low), b = f(r.high), pad = (b - a) * 0.35 || 1; return 100 * Math.min(1, Math.max(0, (f(v) - a + pad) / (b - a + 2 * pad))); };
        box.innerHTML = `<div class="tools first"><h2>How real is ${esc(title(name.replace(/^mini\//, "")))}?</h2><button type="button" class="quiet" id="d-real-close">Close</button></div>
            <p>${inside} of ${said.rows.length} statistics of its jobs lie inside what five real machines show: ${esc(names.join(", "))}.${inside < said.rows.length ? " The others are marked: a scenario may well be meant to be unusual." : ""}</p>
            <div class="real">${said.rows.map(r => `<div class="${r.inside ? "" : "out"}"><span>${esc(r.words)}</span><i data-tip="${esc(names.map(n => `${n}: ${show[r.unit](r.middles[n])}`).join("<br>"))}"><u style="left:${at(r, r.low)}%;right:${100 - at(r, r.high)}%"></u>${names.map(n => `<s style="left:${at(r, r.middles[n])}%"></s>`).join("")}${r.value == null ? "" : `<b style="left:${at(r, r.value)}%"></b>`}</i><span>${r.value == null ? "–" : show[r.unit](r.value)}</span></div>`).join("")}</div>
            <p class="small">Bar: from the lowest machine to the highest, over windows of two weeks. Ticks: each machine's middle. Dot: this scenario. This is about what is submitted; network, file, power and memory use have no such reference.</p>`;
        $("d-real-close").onclick = () => { box.innerHTML = ""; };
        box.onpointermove = e => { const t = e.target.closest("[data-tip]"); t ? Tip.show(e, t.dataset.tip) : Tip.hide(); }; box.onpointerleave = () => Tip.hide();
        box.scrollIntoView({ block: "start" }); scrollBy(0, -70);
    },
    kind(k) { $("d-form").hidden = k !== "design"; $("t-form").hidden = k !== "trace"; },
    bases() {
        const m = this.about.machines.find(m => m.name === $("d-machine").value), old = $("d-base").value || "baseline";
        $("d-base").innerHTML = m.scenarios.map(s => `<option value="${s.short}" ${s.short === old ? "selected" : ""}>${title(s.short)}</option>`).join("");
        $("d-nodes").placeholder = m.nodes; this.start();
    },
    /* The values the chosen scenario starts from. */
    start(changes = {}, mix = null) {
        const from = this.from = this.about.designs[$("d-base").value];
        for (const [, rows] of KNOBS) for (const [k, , , f] of rows) {
            const i = document.querySelector(`[data-key=${k}]`), v = changes[k] ?? from[k];
            i.value = v == null ? "" : round(v * f); i.placeholder = from[k] == null ? (k === "supply_c" ? "varies" : "its own") : "";
        }
        document.querySelectorAll("[data-mix]").forEach(i => { i.value = (mix || from.mix)[i.dataset.mix] || 0; });
        $("d-base-about").textContent = (this.about.machines[0].scenarios.find(s => s.short === $("d-base").value) || {}).about || "";
        this.count();
    },
    changes() {
        const out = {};
        for (const [, rows] of KNOBS) for (const [k, , , f] of rows) {
            const text = document.querySelector(`[data-key=${k}]`).value; if (text === "") continue;
            const v = Number(text) / f; if (this.from[k] == null || Math.abs(v - this.from[k]) > 1e-9) out[k] = round(v);
        }
        return out;
    },
    mix() {
        const now = Object.fromEntries([...document.querySelectorAll("[data-mix]")].map(i => [i.dataset.mix, Number(i.value) || 0]));
        return Object.keys(now).some(k => now[k] !== (this.from.mix[k] || 0)) ? now : null;
    },
    count() {
        const c = this.changes(), say = n => n ? `${n} changed` : "";
        KNOBS.forEach(([, rows], i) => { document.querySelector(`[data-count="${i}"]`).textContent = say(rows.filter(([k]) => k in c).length); });
        for (const i of document.querySelectorAll("[data-key]")) i.classList.toggle("changed", i.dataset.key in c);
        document.querySelector('[data-count="mix"]').textContent = this.mix() ? "changed" : "";
    },

    async open() { try { this.take(await ask("/api/mine")); } catch (e) { complain($("d-error"), e.message); } },
    take(said) {
        this.mine = said.mine; this.about.machines = said.machines; if (said.look) { this.look = said.look; this.shown = said.scenario; }
        if (!this.mine.some(d => d.scenario === this.shown)) this.look = this.shown = null;
        Lab.machines(); this.list();
    },
    async send(button, error, path, body, again) {
        complain($(error), ""); $(button).disabled = true; const was = $(button).textContent; $(button).textContent = "Making it…";
        try { this.take(await ask(path, body)); $("d-list").scrollIntoView({ block: "nearest" }); }
        catch (e) {
            if (/already have/.test(e.message)) { $(error).innerHTML = `${esc(e.message)}. <button type="button" class="link">Replace it</button>`; $(error).hidden = false; $(error).querySelector("button").onclick = again; }
            else complain($(error), e.message);
        }
        $(button).disabled = false; $(button).textContent = was;
    },
    make(replace) { return this.send("d-go", "d-error", "/api/mine/design", { name: $("d-name").value.trim(), base: $("d-base").value, machine: this.machine("d"), nodes: Number($("d-nodes").value) || null, changes: this.changes(), mix: this.mix(), replace }, () => this.make(true)); },
    async bring(replace) {
        const f = $("t-file").files[0]; let text = "";
        if (!f) return complain($("t-error"), "Choose a trace file first.");
        try { text = /\.gz$/i.test(f.name) ? await new Response(f.stream().pipeThrough(new DecompressionStream("gzip"))).text() : await f.text(); } catch { return complain($("t-error"), `${f.name} could not be read.`); }
        return this.send("t-go", "t-error", "/api/mine/trace", { name: $("t-name").value.trim(), text, machine: this.machine("t"), nodes: Number($("t-nodes").value) || null, procs_per_node: Number($("t-ppn").value) || 1, faster: Number($("t-faster").value) || 1, invent: $("t-invent").checked, replace }, () => this.bring(true));
    },

    list() {
        $("d-list").innerHTML = this.mine.length ? this.mine.map(d => {
            const left = Object.entries(d.left_out || {}).map(([k, n]) => `${n.toLocaleString()} ${k}`).join(", ");
            return `<article class="own"><h3>${esc(title(d.name))} <span class="count">${d.kind === "trace" ? "real trace" : d.kind === "design" ? "designed" : "damaged"}</span></h3><p class="small">${esc(d.about)}${d.began ? ` It begins on ${esc(d.began)}.` : d.kind === "trace" ? " It is not known at what hour it begins, so that counts as Monday, midnight." : ""}${left ? ` Left out: ${esc(left)}.` : ""}${d.kind === "trace" && d.follow != null ? (d.follow > 0.005 ? ` ${num(100 * d.follow, 0)}% of its jobs were sent after another of the user's had ended${d.follow_guessed ? " (our guess, from the recorded waits)" : ""}.` : " It does not tell which jobs waited for another.") : ""}</p>
                <div class="tools">${d.kind === "damaged" ? "" : `<button type="button" data-do="watch" data-name="${esc(d.scenario)}">Watch</button><button type="button" data-do="compare" data-name="${esc(d.scenario)}">Experiment with it</button><button type="button" data-do="real" data-name="${esc(d.scenario)}">How real is it?</button>${d.kind === "design" ? `<button type="button" data-do="change" data-name="${esc(d.scenario)}">Change</button>` : ""}`}<button type="button" class="quiet" data-do="remove" data-name="${esc(d.scenario)}">Remove</button></div>${this.look && this.shown === d.scenario ? `<div id="d-look"></div>` : ""}</article>`;
        }).join("") : `<p>None yet. What you make here appears as a machine called “Your own”.</p>
            <p class="small">A designed scenario draws new jobs for every trial, like ours. A real trace has only its own jobs, so a trial there is another stretch of it.</p>`;
        if (this.look && $("d-look")) this.draw($("d-look"));
    },
    draw(box) {
        const k = this.look, over = k.load > 1;
        box.innerHTML = `<dl class="tiles">${[["Jobs", k.jobs.toLocaleString()], ["Nodes", k.nodes.toLocaleString()], ["Length", `${num(k.days, 1)} days`], ["Load", `${num(k.load * 100, 0)}%`], ["Median run", hours(k.median_run)], ["Users", k.users]].map(([a, b]) => `<div><dt>${a}</dt><dd>${b}</dd></div>`).join("")}</dl>
            ${over ? `<p class="small">More work arrives than the machine can do: the queue will grow until submissions stop.</p>` : k.load < 0.3 ? `<p class="small">The machine will be mostly idle: schedulers may not differ.</p>` : ""}
            <div class="charts"><figure><figcaption>Node-hours submitted over time</figcaption><div data-c="work"></div></figure><figure><figcaption>Jobs by size, in nodes</figcaption><div data-c="sizes"></div></figure></div>`;
        const bars = (where, values, labels, tips) => {
            const b = box.querySelector(`[data-c=${where}]`), W = Math.max(240, b.clientWidth), H = 130, top = Math.max(...values), slot = W / values.length;
            b.innerHTML = `<svg width="${W}" height="${H + 18}" role="img" aria-label="${where}">${values.map((v, i) => `<rect x="${i * slot + slot * 0.06}" y="${H - v / top * (H - 6)}" width="${slot * 0.88}" height="${v / top * (H - 6)}" rx="1.5" fill="var(--accent)" data-tip="${tips(i)}"/>`).join("")}${labels.map(([i, l, a]) => `<text class="soft" x="${a === "end" ? W : a === "start" ? 0 : (i + 0.5) * slot}" y="${H + 14}" text-anchor="${a || "middle"}">${l}</text>`).join("")}</svg>`;
        };
        bars("work", k.work, [[0, "start", "start"], [k.work.length - 1, `${num(k.days, 1)} days`, "end"]], i => `day ${num(i / k.work.length * k.days + 1, 1)}: <b>${num(k.work[i], 0)}</b> node-hours, ${k.arrivals[i].toLocaleString()} jobs`);
        const every = Math.ceil(k.sizes.length / 8);
        bars("sizes", k.sizes.map(s => s[1]), k.sizes.map(([n], i) => [i, n > 1 ? `≤${n.toLocaleString()}` : 1]).filter(([i]) => i % every === 0), i => `<b>${k.sizes[i][1].toLocaleString()}</b> jobs`);
        box.onpointermove = e => { const t = e.target.closest("[data-tip]"); t ? Tip.show(e, t.dataset.tip) : Tip.hide(); }; box.onpointerleave = () => Tip.hide();
    },
    async act(what, name) {
        const d = this.mine.find(d => d.scenario === name);
        if (what === "watch") { location.hash = `#watch/${new URLSearchParams({ on: name, a: Setup.who[0] || "fcfs", b: Setup.who[1] || "" })}`; return; }
        if (what === "real") return this.real(name);
        if (what === "compare") { Setup.last = name.split("/")[1]; Setup.picked = new Set([Setup.last]); Setup.choose("mine"); Setup.fold(false); location.hash = "#lab"; return; }
        if (what === "change") {
            document.querySelector("[name=d-kind][value=design]").checked = true; this.kind("design");
            $("d-name").value = d.name; const [kind, layout = ""] = d.machine.split("-"); $("d-machine").value = kind; this.layouts("d"); $("d-layout").value = layout; this.bases(); $("d-base").value = d.base;
            const usual = this.about.machines.find(m => m.name === d.machine.split("-")[0]).nodes; $("d-nodes").value = d.nodes === usual ? "" : d.nodes; this.start(d.changes || {}, d.mix); $("d-form").scrollIntoView({ block: "nearest" }); return;
        }
        if (what === "remove") {
            const b = document.querySelector(`[data-do=remove][data-name="${CSS.escape(name)}"]`);
            if (!b.dataset.sure) { b.dataset.sure = 1; b.textContent = d.kind === "trace" ? "Remove it and its trace?" : "Really remove it?"; b.classList.remove("quiet"); return; }
            try { this.take(await ask("/api/mine/remove", { name: d.name })); } catch (e) { complain($("d-error"), e.message); }
        }
    },
};
