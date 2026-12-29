"use strict";
/* All text from torrents, archives and peers is untrusted. The page only ever creates
 * elements through h() and sets text nodes; there is no HTML parsing anywhere. */

const $ = id => document.getElementById(id);
function h(tag, props, ...kids) {
  const el = document.createElement(tag);
  for (const [k, v] of Object.entries(props || {})) {
    if (v === undefined || v === null || v === false) continue;
    if (k === "class") el.className = v;
    else if (k.startsWith("on")) el.addEventListener(k.slice(2), v);
    else if (k in el && k !== "list" && k !== "form") el[k] = v;
    else el.setAttribute(k, v);
  }
  el.append(...kids.flat().filter(k => k !== null && k !== undefined && k !== false));
  return el;
}
const ICONS = {
  dashboard: "M4 13a8 8 0 1 1 16 0M12 13l4-4M4 17h16", downloads: "M12 4v11m0 0-4.5-4.5M12 15l4.5-4.5M5 20h14", completed: "M4.5 12.5l5 5 10-11",
  installer: "M12 3l8 4.5v9L12 21l-8-4.5v-9zM4 7.5l8 4.5 8-4.5M12 12v9", files: "M3 7a2 2 0 0 1 2-2h4l2 2.5h8a2 2 0 0 1 2 2V17a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z",
  settings: "M4 7h9m4 0h3M4 17h3m4 0h9M15 4.5v5M9 14.5v5", diagnostics: "M3 12h4l2.5-7 5 14 2.5-7h4", about: "M12 11v6M12 7.2v.1M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18z",
  file: "M6 3h8l4 4v14H6zM14 3v4h4",
};
function icon(name) {
  const ns = "http://www.w3.org/2000/svg", s = document.createElementNS(ns, "svg"), p = document.createElementNS(ns, "path");
  for (const [k, v] of Object.entries({ viewBox: "0 0 24 24", fill: "none", stroke: "currentColor", "stroke-width": "1.7", "stroke-linecap": "round", "stroke-linejoin": "round", "aria-hidden": "true" })) s.setAttribute(k, v);
  p.setAttribute("d", ICONS[name]);
  s.append(p);
  return s;
}

/* ---- formatting ---- */
function size(n) {
  if (typeof n !== "number" || n < 0) return "–";
  let i = 0;
  while (n >= 1000 && i < 4) { n /= 1024; i++; }
  return n.toLocaleString(lang, { maximumFractionDigits: i === 0 || n >= 100 ? 0 : 1 }) + " " + UNITS[lang][i];
}
const rate = n => size(n) + (lang === "ru" ? "/с" : "/s");
function duration(s) {
  const u = lang === "ru" ? ["д", "ч", "мин", "с"] : ["d", "h", "min", "s"];
  const p = [Math.floor(s / 86400), Math.floor(s / 3600) % 24, Math.floor(s / 60) % 60, Math.floor(s % 60)], i = p.findIndex(v => v > 0);
  if (i < 0) return "0 " + u[3];
  return p[i] + " " + u[i] + (i < 3 && p[i + 1] ? " " + p[i + 1] + " " + u[i + 1] : "");
}
const date = s => new Date(s * 1000).toLocaleString(lang, { dateStyle: "medium", timeStyle: "short" });
const percent = x => Math.floor(x * 100) + "%";
const storageName = id => (id === "internal" ? t("storage.internal") : t("storage." + id.slice(0, 3), { n: Number(id[3]) + 1 }));

/* ---- API ---- */
let csrf = "";
class ApiError extends Error { constructor(code, message, details, status) { super(message); Object.assign(this, { code, details: details || {}, status }); } }
async function api(path, data, raw) {
  const opt = { headers: {}, credentials: "same-origin" };
  if (data !== undefined) {
    opt.method = "POST";
    opt.headers["X-PT-CSRF"] = csrf;
    opt.headers["Content-Type"] = raw ? "application/octet-stream" : "application/json";
    opt.body = raw ? data : JSON.stringify(data);
  }
  let res, j;
  try { res = await fetch(path, opt); j = await res.json(); } catch (_) { throw new ApiError("network", "no answer"); }
  if (!res.ok) {
    if (res.status === 401 && !path.startsWith("/api/auth")) boot();
    throw new ApiError(j.error, j.message, j.details, res.status);
  }
  return j;
}
function errorText(e) {
  if (!(e instanceof ApiError)) return t("e.other", { message: e.message });
  const d = Object.assign({}, e.details, { message: e.message });
  for (const k of ["needed", "available"]) if (typeof d[k] === "number") d[k] = size(d[k]);
  if (d.key) d.label = t("s." + d.key);
  return I18N.en["e." + e.code] ? t("e." + e.code, d) : t("e.other", d);
}
function toast(text, bad) {
  const el = h("div", { class: "toast" + (bad ? " bad" : "") }, text);
  $("toasts").append(el);
  setTimeout(() => el.remove(), bad ? 6500 : 3500);
}
/* Runs an action from a button: disabled while it runs, errors become a toast. */
const act = fn => async ev => {
  const b = ev && ev.currentTarget;
  if (b) b.disabled = true;
  try { await fn(b); } catch (e) { toast(errorText(e), true); } finally { if (b) b.disabled = false; }
};
const btn = (label, fn, cls) => h("button", { type: "button", class: "btn " + (cls || ""), onclick: act(fn) }, label);

/* ---- dialogs ---- */
const dialogs = [];
function dialog(title, content, actions, onclose) {
  const opener = document.activeElement;
  const box = h("div", { class: "dialog", role: "dialog", "aria-modal": "true", "aria-label": title }, h("h2", {}, title), h("div", { class: "scroll stack" }, content), h("div", { class: "actions" }, actions));
  const shade = h("div", { class: "shade", onclick: e => { if (e.target === shade) d.close(); } }, box);
  const d = { box, close() {
    const i = dialogs.indexOf(d);
    if (i < 0) return;
    dialogs.splice(i, 1);
    shade.remove();
    if (!dialogs.length) $("app").inert = false;
    if (onclose) onclose();
    if (opener && opener.isConnected) Nav.focus(opener); else focusView();
  } };
  dialogs.push(d);
  $("dialogs").append(shade);
  $("app").inert = true;
  Nav.focus(box.querySelector(".scroll input, .scroll button") || box.querySelector(".actions .primary") || box.querySelector("button"));
  return d;
}
function confirmDialog(title, text, label, fn, danger) {
  const d = dialog(title, [h("p", { class: "dim" }, text)], [
    btn(t("a.cancel"), async () => d.close()),
    btn(label, async () => { await fn(); d.close(); }, danger ? "danger" : "primary")]);
}

/* ---- state and routing ---- */
const TABS = ["dashboard", "downloads", "completed", "installer", "files", "settings", "diagnostics", "about"];
let tab = "dashboard", overview = null, online = true, session = {}, view = null, timer = 0, access = null, updateInfo = null;
const history60 = { down: [], up: [] };
const DONE = ["completed", "seeding"];
const isDone = x => DONE.includes(x.state) || (x.wanted > 0 && x.done === x.wanted && x.state !== "select" && x.state !== "metadata");

function drawRail() {
  $("rail").replaceChildren(h("div", { class: "brand" }, h("img", { src: "/icon.png", alt: "" }), "ProsperoTorrent"),
    ...TABS.map(k => h("button", { type: "button", class: "tab", id: "tab-" + k, "aria-current": k === tab ? "page" : undefined, onclick: () => go(k) }, icon(k), h("span", {}, t("nav." + k)), h("span", { class: "badge num", hidden: true }))));
  const key = (k, label) => h("span", {}, h("span", { class: "key" }, k), t(label));
  $("hints").replaceChildren(key("✛", "hint.move"), key("✕", "hint.ok"), key("○", "hint.back"), key("L1 R1", "hint.tabs"), key("△", "hint.add"));
}
function focusView() { Nav.focus($("view").querySelector("button:not(:disabled), input, select") || $("tab-" + tab)); }
function go(name, arg) {
  tab = name;
  for (const k of TABS) { if (k === name) $("tab-" + k).setAttribute("aria-current", "page"); else $("tab-" + k).removeAttribute("aria-current"); }
  $("title").textContent = t("nav." + name);
  const root = $("view");
  root.replaceChildren();
  root.classList.remove("enter");
  void root.offsetWidth;
  root.classList.add("enter");
  $("main").scrollTop = 0;
  view = VIEWS[name](root, arg) || {};
  if (overview && view.update) view.update(overview);
}
async function refresh() {
  clearTimeout(timer);
  try {
    overview = await api("/api/overview");
    online = true;
    history60.down.push(overview.totals.downloadRate);
    history60.up.push(overview.totals.uploadRate);
    if (history60.down.length > 90) { history60.down.shift(); history60.up.shift(); }
    if (view && view.update) view.update(overview);
  } catch (e) { if (e.code === "login_required") return; online = false; }
  drawStatus();
  timer = setTimeout(refresh, document.hidden ? 5000 : 1000);
}
function drawStatus() {
  const c = overview && overview.totals;
  const s = !online ? ["bad", "status.offline"] : !c ? ["", "state.loading"] : c.paused ? ["warn", "status.paused"] : !c.listening ? ["warn", "status.nolisten"] : ["good", "status.ok"];
  $("status").replaceChildren(h("span", { class: "dot " + s[0] }), t(s[1]));
  if (!overview) return;
  const count = { downloads: overview.torrents.filter(x => !isDone(x)).length, completed: overview.torrents.filter(isDone).length };
  for (const k of ["downloads", "completed"]) { const b = $("tab-" + k).querySelector(".badge"); b.hidden = !count[k]; b.textContent = count[k]; }
  const safe = overview.safeMode && c.paused;
  const upd = !safe && updateInfo && updateInfo.available;
  const key = safe ? "safe" : upd ? "upd:" + updateInfo.latest : "";
  if ($("notice").dataset.key !== key) {
    $("notice").dataset.key = key;
    $("notice").replaceChildren(...(safe ? [h("div", { class: "notice" }, t("safe.text"), btn(t("safe.go"), () => api("/api/engine/paused", { paused: false })))] : upd ? [h("div", { class: "notice" }, t("upd.banner", { version: updateInfo.latest }), btn(t("upd.open"), () => go("settings")))] : []));
  }
}

/* ---- torrent cards ---- */
function torrentCard(x) {
  const el = {};
  const root = h("article", { class: "card torrent" },
    h("div", { class: "row between" }, h("div", { class: "grow" }, el.name = h("div", { class: "name ellipsis" }), el.chip = h("span", { class: "chip" })), el.pct = h("div", { class: "pct num" })),
    el.bar = h("div", { class: "bar", role: "progressbar", "aria-valuemin": 0, "aria-valuemax": 100 }, h("i")),
    el.problem = h("div", { class: "bad" }), el.meta = h("div", { class: "meta num" }), el.actions = h("div", { class: "row" }));
  let key = "";
  function update(n) {
    x = n;
    const checking = n.state === "checking", p = checking ? n.checkProgress : n.progress, waiting = n.state === "metadata" || n.state === "select";
    el.name.textContent = n.name;
    el.chip.textContent = t("state." + n.state);
    el.chip.className = "chip " + ({ error: "bad", select: "warn", completed: "good", seeding: "good" }[n.state] || "");
    el.pct.textContent = waiting ? "" : percent(p);
    el.bar.hidden = waiting;
    el.bar.className = "bar " + (n.state === "error" ? "bad" : isDone(n) && !checking ? "good" : n.state === "paused" ? "warn" : "");
    el.bar.firstChild.style.setProperty("--p", p);
    el.bar.setAttribute("aria-valuenow", Math.floor(p * 100));
    el.problem.hidden = !n.problem;
    el.problem.textContent = n.problem ? (I18N.en["e." + n.problem] ? t("e." + n.problem) : n.problemText) : "";
    const swarm = (a, b) => (b >= 0 ? t("t.inSwarm", { a, b: Math.max(a, b) }) : a);
    el.meta.replaceChildren(...[
      waiting ? n.size > 0 && size(n.size) : t("t.sizeOf", { done: size(n.done), total: size(n.wanted) }),
      n.state === "downloading" && "↓ " + rate(n.downloadRate), n.uploadRate > 0 && "↑ " + rate(n.uploadRate),
      n.state === "downloading" && n.eta !== null && t("t.eta", { time: duration(n.eta) }),
      n.state !== "select" && t("t.seeds", { n: swarm(n.seeds, n.swarmSeeds) }), n.state !== "select" && t("t.peers", { n: swarm(n.peers, n.swarmPeers) }),
      isDone(n) && t("t.uploaded", { size: size(n.uploaded) }), n.verified > 0 && t("t.verified", { date: date(n.verified) }), storageName(n.storage), n.careful && !isDone(n) && t("t.careful"),
    ].filter(Boolean).map(s => h("span", {}, s)));
    const k = n.state + n.problem + (n.queue < 0);
    if (k === key) return;
    const had = el.actions.contains(document.activeElement);
    key = k;
    const run = a => () => api(`/api/torrents/${n.id}/${a}`, {}).then(refresh), list = [];
    if (waiting) list.push(btn(t("a.choose"), () => chooseFiles(n.id), "primary"));
    else if (["paused", "completed", "error"].includes(n.state)) list.push(btn(t("a.resume"), run("resume"), isDone(n) ? "" : "primary"));
    else list.push(btn(t("a.pause"), run("pause")));
    if (isDone(n)) list.push(btn(t("a.install"), () => inspect(n.storage, n), "primary"), btn(t("a.recheck"), run("recheck")));
    if (n.state === "queued" || n.state === "downloading") list.push(btn(t("a.up"), () => api(`/api/torrents/${n.id}/queue`, { move: "up" }).then(refresh)), btn(t("a.down"), () => api(`/api/torrents/${n.id}/queue`, { move: "down" }).then(refresh)));
    if (n.state !== "loading" && n.problem !== "storage_missing") list.push(btn(t("a.details"), () => showDetails(n.id)));
    list.push(btn(t("a.remove"), async () => removeTorrent(n), "danger"));
    el.actions.replaceChildren(...list);
    if (had) Nav.focus(el.actions.firstChild);
  }
  update(x);
  return { root, update };
}
function torrentList(root, filter, empty) {
  const cards = new Map(), list = h("div", { class: "grid" }), none = h("div", { hidden: true }, empty());
  root.append(list, none);
  return o => {
    const items = o.torrents.filter(filter), seen = new Set(items.map(x => x.id));
    for (const [id, c] of cards) if (!seen.has(id)) { const f = c.root.contains(document.activeElement); c.root.remove(); cards.delete(id); if (f) focusView(); }
    items.forEach((x, i) => {
      if (cards.has(x.id)) cards.get(x.id).update(x); else cards.set(x.id, torrentCard(x));
      const el = cards.get(x.id).root;
      if (list.children[i] !== el && !el.contains(document.activeElement)) list.insertBefore(el, list.children[i] || null);
    });
    none.hidden = items.length > 0;
  };
}
const emptyState = (ic, title, text, ...more) => h("div", { class: "empty" }, icon(ic), h("h2", {}, title), text && h("p", {}, text), ...more);

/* ---- torrent dialogs ---- */
function addTorrent() {
  const uri = h("input", { type: "text", placeholder: "magnet:?xt=urn:btih:…", autocomplete: "off", spellcheck: false, "aria-label": t("add.magnet"), maxLength: 16000 });
  const file = h("input", { type: "file", accept: ".torrent,application/x-bittorrent", hidden: true });
  const added = r => { d.close(); go("downloads"); refresh(); chooseFiles(r.id); };
  file.addEventListener("change", act(async () => { if (file.files[0]) added(await api("/api/torrents/file", await file.files[0].arrayBuffer(), true)); }));
  uri.addEventListener("keydown", e => { if (e.key === "Enter") { e.preventDefault(); submit.click(); } });
  const submit = btn(t("add.submit"), async () => added(await api("/api/torrents/magnet", { uri: uri.value })), "primary");
  const d = dialog(t("add.title"), [h("label", { class: "stack" }, h("span", { class: "dim" }, t("add.magnet")), uri),
    h("div", { class: "row" }, btn(t("add.file"), async () => file.click()), file, h("span", { class: "dim small grow" }, t("add.or"))), h("p", { class: "dim small" }, t("add.legal"))],
    [btn(t("a.cancel"), async () => d.close()), submit]);
}
function removeTorrent(x) {
  const files = h("input", { type: "checkbox" }), started = !["metadata", "select"].includes(x.state);
  const d = dialog(t("rm.title"), [h("p", { class: "dim" }, x.name), started && h("label", { class: "item" }, files, t("rm.files"))],
    [btn(t("a.cancel"), async () => d.close()), btn(t("a.remove"), async () => { await api(`/api/torrents/${x.id}/remove`, { deleteFiles: files.checked }); d.close(); toast(t("rm.done")); refresh(); }, "danger")]);
}
function chooseFiles(id, change) {
  const list = h("div", { class: "list" }, h("p", { class: "dim" }, t("sel.waiting"))), sum = h("span", { class: "num grow" });
  let boxes = [], files = [], poll = 0, open = true;
  const go2 = btn(change ? t("a.save") : t("a.start"), async () => {
    await api(`/api/torrents/${id}/${change ? "files" : "start"}`, { priorities: files.map((f, i) => (boxes[i] ? (boxes[i].checked ? f.priority || 4 : 0) : 4)) });
    d.close();
    refresh();
  }, "primary");
  go2.disabled = true;
  const total = () => {
    const st = overview && overview.storages.find(s => s.id === (overview.torrents.find(x => x.id === id) || {}).storage);
    sum.textContent = t("sel.sum", { size: size(files.reduce((a, f, i) => a + (boxes[i] && boxes[i].checked ? f.size : 0), 0)) }) + (st ? " · " + t("sel.free", { size: size(st.usable) }) : "");
    go2.disabled = !boxes.some(b => b && b.checked);
  };
  const all = v => async () => { boxes.forEach(b => { if (b) b.checked = v; }); total(); };
  const d = dialog(t("sel.title"), [list], [sum, btn(t("sel.all"), all(true)), btn(t("sel.none"), all(false)), btn(t("a.close"), async () => d.close()), go2], () => { open = false; clearTimeout(poll); });
  (async function load() {
    try {
      const x = await api("/api/torrents/" + id);
      if (!open) return;
      if (!x.files.length) { poll = setTimeout(load, 1500); return; }
      files = x.files;
      boxes = files.map(f => (f.pad ? null : h("input", { type: "checkbox", checked: f.priority > 0, onchange: total })));
      list.replaceChildren(...files.map((f, i) => boxes[i] && h("label", { class: "item" }, boxes[i], h("span", { class: "grow" }, f.path), h("span", { class: "dim num" }, size(f.size)))).filter(Boolean));
      total();
      Nav.focus(go2);
    } catch (e) { toast(errorText(e), true); d.close(); }
  })();
}
async function showDetails(id) {
  const x = await api("/api/torrents/" + id);
  const down = h("input", { type: "number", min: 0, value: 0 }), up = h("input", { type: "number", min: 0, value: 0 });
  const section = (title, rows, none) => [h("h3", {}, title), rows.length ? h("div", { class: "list" }, rows) : h("p", { class: "dim" }, none)];
  const line = (a, b, cls) => h("div", { class: "row between small" }, h("span", { class: "grow" }, a), h("span", { class: "dim num " + (cls || "") }, b));
  const d = dialog(x.name, [h("dl", { class: "facts" }, h("dt", {}, t("d.path")), h("dd", { class: "mono" }, x.savePath), h("dt", {}, "ID"), h("dd", { class: "mono" }, x.id)),
    ...section(t("d.files"), x.files.filter(f => !f.pad).slice(0, 200).map(f => line(f.path, f.priority ? percent(f.size ? f.done / f.size : 1) + " · " + size(f.size) : "–"))),
    ...section(t("d.trackers"), x.trackers.map(k => line(k.host, k.ok ? "✓" : k.message || "…", k.ok ? "good" : k.message ? "warn" : "")), t("d.notrackers")),
    ...section(t("d.peers"), x.peerList.map(p => line(p.client || "?", percent(p.progress) + " · ↓ " + rate(p.downloadRate) + " · ↑ " + rate(p.uploadRate))), t("d.nopeers")),
    h("h3", {}, t("d.limits")), h("div", { class: "row" }, h("label", { class: "grow" }, "↓ " + t("dash.down"), down), h("label", { class: "grow" }, "↑ " + t("dash.up"), up), btn(t("a.save"), async () => { await api(`/api/torrents/${id}/limits`, { downloadKib: Number(down.value) || 0, uploadKib: Number(up.value) || 0 }); toast(t("set.saved")); }))],
    [x.state !== "select" && x.state !== "metadata" && btn(t("d.change"), async () => { d.close(); chooseFiles(id, true); }), btn(t("a.recheck"), async () => { await api(`/api/torrents/${id}/recheck`, {}); d.close(); }), btn(t("a.close"), async () => d.close(), "primary")].filter(Boolean));
}

/* ---- homebrew ---- */
async function inspect(storage, x, path) {
  if (path === undefined) {  // a torrent: its top-level file or folder, relative to the storage folder
    const det = await api("/api/torrents/" + x.id), st = overview.storages.find(s => s.id === storage);
    path = (det.savePath.slice(st.folder.length + 1) + "/" + x.name).replace(/^\/+/, "");
    const single = det.files.filter(f => !f.pad && f.priority > 0 && /\.zip$/i.test(f.path));
    if (single.length === 1) path = (det.savePath.slice(st.folder.length + 1) + "/" + single[0].path).replace(/^\/+/, "");
  }
  await api("/api/installer/inspect", { storage, path });
  go("installer");
}
function installerView(root) {
  const box = h("div", { class: "stack" }), mine = h("div", { class: "list" }), lead = h("p", { class: "dim" });
  root.append(lead, h("div", { class: "section-head" }), box, h("div", { class: "section-head" }, h("h2", {}, t("inst.installed"))), mine);
  let shown = "", timer2 = 0, alive = true;
  async function poll() {
    if (!alive || tab !== "installer") return;
    let wait = 3000;
    try {
      const s = await api("/api/installer");
      lead.textContent = t("inst.lead", { dir: s.homebrewDir });
      if (s.job) {
        wait = 500;
        if (shown !== "job") { box.replaceChildren(h("div", { class: "card stack" }, h("h2"), h("div", { class: "dim" }), h("div", { class: "bar" }, h("i")), h("div", { class: "row" }, btn(t("a.cancel"), () => api("/api/installer/cancel", {}))))); shown = "job"; }
        box.querySelector("h2").textContent = t(s.job.kind === "install" ? "inst.installing" : "inst.checking");
        box.querySelector(".dim").textContent = t("step." + s.job.step) + " · " + percent(s.job.progress);
        box.querySelector(".bar i").style.setProperty("--p", s.job.progress);
      } else {
        const key = JSON.stringify([s.inspection, s.result]);
        if (key !== shown) { shown = key; box.replaceChildren(...result(s)); if (!dialogs.length && !$("rail").contains(document.activeElement)) focusView(); }
      }
      const ik = JSON.stringify(s.installed);
      if (mine.dataset.key !== ik) {
        mine.dataset.key = ik;
        mine.replaceChildren(...(s.installed.length ? s.installed.map(a => h("div", { class: "item" }, icon("installer"), h("span", { class: "grow" }, a.name, h("span", { class: "dim small" }, " · " + size(a.size) + " · " + (a.present ? date(a.installed) : t("inst.missing")))),
          btn(t("inst.uninstall"), async () => confirmDialog(t("un.title", { name: a.name }), t("un.text"), t("inst.uninstall"), async () => { const r = await api("/api/installer/uninstall", { name: a.name }); toast(t(r.keptUserFiles ? "un.kept" : "un.done")); kick(); }, true), "danger"))) : [h("p", { class: "dim" }, t("inst.none"))]));
      }
    } catch (e) { if (e.code === "login_required") return; }
    timer2 = setTimeout(poll, wait);
  }
  const kick = () => { clearTimeout(timer2); poll(); };
  function result(s) {
    const out = [], i = s.inspection;
    if (s.result && !s.result.ok) out.push(h("div", { class: "card bad" }, errorText(new ApiError(s.result.error, s.result.message, s.result.details))));
    if (!i) { out.push(h("div", { class: "card" }, emptyState("installer", t("inst.pick"), t("inst.pickText"), btn(t("nav.files"), async () => go("files"), "primary")))); return out; }
    const fact = (k, v, cls) => [h("dt", {}, t(k)), h("dd", { class: cls || "" }, v)];
    const elf = i.elfs[0], facts = h("dl", { class: "facts" }, fact("ins.source", i.file), fact("ins.size", size(i.size)), fact("ins.files", String(i.files)),
      i.elfs.flatMap(e => fact("ins.program", e.path + " · " + t("elf." + (e.reason || "ok")), e.compatible ? "" : "bad")), elf && elf.needed.length ? fact("ins.modules", elf.needed.join(", "), "small") : [], fact("SHA-256", i.sha256, "mono"));
    const card = h("div", { class: "card stack" }, h("div", { class: "row" }, i.icon && h("img", { class: "app-icon", src: "/api/installer/icon?" + i.id, alt: "" }), h("div", { class: "grow" }, h("h2", {}, i.installedAs || i.name), h("span", { class: "chip " + (i.kind === "websrv" && i.compatible ? "good" : "warn") }, t("kind." + i.kind)))), facts);
    out.push(card);
    if (i.installedAs) {
      const tor = overview && overview.torrents.find(x => x.id === i.torrent);
      const cleanup = async () => { await (tor ? api(`/api/torrents/${tor.id}/remove`, { deleteFiles: true }) : api("/api/files/delete", i.origin)); toast(t("ins.cleaned")); go(tor ? "completed" : "files"); refresh(); };
      card.append(h("h3", { class: "good" }, t("ins.done")), h("p", { class: "dim" }, t("ins.doneText")), h("div", { class: "row" }, btn(t("ins.cleanup"), cleanup, "danger"), btn(t("ins.keep"), async () => go("completed"), "primary")));
    } else if (!i.installable) {
      card.append(h("p", {}, t(i.kind === "websrv" ? "why.incompatible" : "why." + i.kind)));
    } else {
      const name = h("input", { type: "text", value: i.name, maxLength: 64, "aria-label": t("ins.name") }), ok = h("input", { type: "checkbox" }), rep = h("input", { type: "checkbox" });
      const goBtn = btn(t("ins.go"), async () => { await api("/api/installer/install", { inspection: i.id, name: name.value, replace: rep.checked, accept: ok.checked }); shown = ""; kick(); }, "primary");
      goBtn.disabled = true;
      ok.addEventListener("change", () => { goBtn.disabled = !ok.checked; });
      card.append(h("label", { class: "stack" }, h("span", { class: "dim" }, t("ins.name")), name), h("p", { class: "dim small mono" }, t("ins.target") + ": " + s.homebrewDir + "/"),
        h("ul", { class: "dim" }, [t("ins.unverified"), t("ins.fw"), i.warnings.includes("runs_script") && t("ins.script"), i.warnings.includes("no_icon") && t("ins.noicon")].filter(Boolean).map(w => h("li", {}, w))));
      if (i.conflict === "foreign") card.append(h("p", { class: "warn" }, t("ins.foreign")));
      if (i.conflict === "ours") card.append(h("label", { class: "item" }, rep, t("ins.replace")));
      card.append(h("label", { class: "item" }, ok, t("ins.accept")), h("div", { class: "row" }, goBtn));
    }
    return out;
  }
  poll();
  return { leave() { alive = false; clearTimeout(timer2); } };
}

/* ---- views ---- */
function sparkline(canvas) {
  const w = canvas.width = canvas.clientWidth * (devicePixelRatio || 1), hgt = canvas.height = canvas.clientHeight * (devicePixelRatio || 1), c = canvas.getContext("2d");
  const max = Math.max(65536, ...history60.down, ...history60.up) * 1.15;
  for (const [data, color, fill] of [[history60.down, "#4d8dff", "rgba(77,141,255,.26)"], [history60.up, "#9a6bff", "rgba(154,107,255,.18)"]]) {
    if (data.length < 2) continue;
    const px = i => w - (data.length - 1 - i) * (w / 89), py = v => hgt - (v / max) * hgt * .94 - 2;
    c.beginPath();
    data.forEach((v, i) => (i ? c.lineTo(px(i), py(v)) : c.moveTo(px(i), py(v))));
    c.lineWidth = hgt / 60; c.strokeStyle = color; c.lineJoin = "round"; c.stroke();
    c.lineTo(w, hgt); c.lineTo(px(0), hgt); c.closePath();
    const g = c.createLinearGradient(0, 0, 0, hgt); g.addColorStop(0, fill); g.addColorStop(1, "transparent"); c.fillStyle = g; c.fill();
  }
}
const VIEWS = {
  dashboard(root) {
    const down = h("b", { class: "num" }), up = h("b", { class: "num" }), chart = h("canvas", { "aria-hidden": "true" }), stores = h("div", { class: "stack" }), svc = h("dl", { class: "facts" });
    root.append(h("div", { class: "hero" },
      h("div", { class: "card speed" }, h("div", { class: "figures" }, h("div", { class: "figure" }, h("span", { class: "legend" }, h("i"), t("dash.down")), down), h("div", { class: "figure" }, h("span", { class: "legend" }, h("i", { class: "up" }), t("dash.up")), up)), chart),
      h("div", { class: "card stack" }, h("h2", {}, t("dash.storage")), stores)),
      h("div", { class: "section-head" }, h("h2", {}, t("dash.active")), btn(t("add"), async () => addTorrent(), "primary")));
    const list = torrentList(root, x => !isDone(x) && x.state !== "paused", () => h("div", { class: "card" }, emptyState("downloads", t("dash.none"), t("dash.noneText"))));
    const phone = h("div", { class: "card stack", hidden: true });
    root.append(h("div", { class: "section-head" }), h("div", { class: "grid cols-2" }, h("div", { class: "card stack" }, h("h2", {}, t("dash.service")), svc), phone));
    const loadAccess = async () => {
      try { access = await api("/api/auth/devices"); } catch (_) { return; }
      phone.hidden = !session.localScreen || !access.urls.length;
      phone.replaceChildren(h("h2", {}, t("dash.phone")), h("p", { class: "dim" }, t("dash.phoneText")), h("div", {}, access.urls[0]), h("div", { class: "code" }, access.code.replace(/(\d{4})/, "$1 ")));
    };
    loadAccess();
    const every = setInterval(loadAccess, 10000);
    return { leave: () => clearInterval(every), update(o) {
      down.textContent = rate(o.totals.downloadRate);
      up.textContent = rate(o.totals.uploadRate);
      sparkline(chart);
      stores.replaceChildren(...o.storages.map(s => { const i = h("i"); i.style.setProperty("--p", s.total ? 1 - s.free / s.total : 0);
        return h("div", { class: "stack" }, h("div", { class: "row between" }, h("span", {}, storageName(s.id)), h("span", { class: "dim small num" }, t("free.of", { free: size(s.free), total: size(s.total) }))), h("div", { class: "bar " + (s.usable < 5e9 ? "warn" : "") }, i), h("span", { class: "dim small num" }, t("free.usable", { size: size(s.usable) }))); }));
      const f = (k, v) => [h("dt", {}, k), h("dd", { class: "num" }, v)];
      svc.replaceChildren(...f(t("dash.peers"), String(o.totals.connections)), ...f(t("dash.dht"), t(o.totals.dht ? "on" : "off")), ...f(t("dash.port"), String(o.totals.port || "–")), ...f(t("diag.engine"), o.totals.library));
      list(o);
    } };
  },
  downloads(root) {
    root.append(h("div", { class: "row" }, btn(t("add"), async () => addTorrent(), "primary")), h("div", { class: "section-head" }));
    return { update: torrentList(root, x => !isDone(x), () => h("div", { class: "card" }, emptyState("downloads", t("down.empty"), t("dash.noneText")))) };
  },
  completed(root) { return { update: torrentList(root, isDone, () => h("div", { class: "card" }, emptyState("completed", t("comp.empty"), t("comp.emptyText")))) }; },
  installer: installerView,
  files(root, arg) {
    let at = arg || { storage: (overview && overview.downloadStorage) || "internal", path: "" };
    const bar = h("div", { class: "row between" }), list = h("div", { class: "list" });
    root.append(h("div", { class: "card stack" }, bar, list));
    const call = (op, data) => api("/api/files/" + op, Object.assign({ storage: at.storage }, data)).then(() => load());
    const ask = (title, value, fn) => { const i = h("input", { type: "text", value, maxLength: 255, "aria-label": t("f.name") }); const d = dialog(title, [i], [btn(t("a.cancel"), async () => d.close()), btn(t("a.save"), async () => { await fn(i.value); d.close(); }, "primary")]); };
    const join = n => (at.path ? at.path + "/" : "") + n;
    function menu(f) {
      const full = join(f.name), done = fn => async () => { d.close(); await fn(); };
      const d = dialog(f.name, [h("div", { class: "list" },
        f.type === "file" && /\.torrent$/i.test(f.name) && btn(t("a.addTorrent"), done(async () => { const r = await api("/api/torrents/from-storage", { storage: at.storage, path: full }); go("downloads"); chooseFiles(r.id); }), "primary"),
        f.type === "dir" && btn(t("a.open"), done(async () => load(full)), "primary"),
        !/\.torrent$/i.test(f.name) && btn(t("a.install"), done(() => inspect(at.storage, null, full))),
        btn(t("a.rename"), done(async () => ask(t("a.rename"), f.name, name => call("rename", { path: full, name })))),
        btn(t("a.delete"), done(async () => confirmDialog(t("f.del", { name: f.name }), t("f.delText"), t("a.delete"), () => call("delete", { path: full }), true)), "danger"))], [btn(t("a.close"), async () => d.close())]);
    }
    async function load(path) {
      if (path !== undefined) at.path = path;
      let r;
      try { r = await api("/api/files?storage=" + encodeURIComponent(at.storage) + "&path=" + encodeURIComponent(at.path)); }
      catch (e) { toast(errorText(e), true); if (at.path) { at.path = ""; load(); } return; }
      if (tab !== "files") return;
      const pick = h("select", { "aria-label": t("f.storage"), onchange: () => { at = { storage: pick.value, path: "" }; load(); } }, ((overview && overview.storages) || [{ id: "internal" }]).map(s => h("option", { value: s.id, selected: s.id === at.storage }, storageName(s.id))));
      bar.replaceChildren(h("div", {}, pick), h("div", { class: "grow dim ellipsis" }, "/ " + at.path.split("/").join(" / ")), btn(t("a.newFolder"), async () => ask(t("a.newFolder"), "", n => call("mkdir", { path: join(n) }))));
      list.replaceChildren(...[at.path && h("button", { type: "button", class: "item", onclick: () => load(at.path.split("/").slice(0, -1).join("/")) }, icon("files"), ".. " + t("a.back")),
        ...r.items.map(f => h("button", { type: "button", class: "item", onclick: () => (f.type === "dir" && !/^\./.test(f.name) ? dirClick(f) : menu(f)) }, icon(f.type === "dir" ? "files" : "file"), h("span", { class: "grow ellipsis" }, f.name), h("span", { class: "dim small num" }, f.type === "dir" ? "" : size(f.size)), h("span", { class: "dim small num" }, date(f.modified)))),
        !r.items.length && h("p", { class: "dim" }, t("f.empty")), r.truncated && h("p", { class: "warn" }, t("f.truncated"))].filter(Boolean));
      if (!dialogs.length && path !== undefined) focusView();
    }
    const dirClick = f => menu(f);
    load();
    return { back() { if (!at.path) return false; load(at.path.split("/").slice(0, -1).join("/")); return true; } };
  },
  settings(root) {
    (async () => {
      const r = await api("/api/settings");
      access = await api("/api/auth/devices");
      if (tab !== "settings") return;
      try { updateInfo = await api("/api/update"); } catch (_) {}
      const s = r.settings;
      const save = (k, v, el) => act(async () => { const x = await api("/api/settings", { [k]: v() }); Object.assign(s, x.settings); toast(t(x.restartRequired ? "set.restart" : "set.saved")); if (k === "language") { setLang(s.language); drawRail(); go("settings"); } })().finally(() => { if (el.type === "number") el.value = s[k]; });
      const label = (k, input, check) => h("label", { class: "field" + (check ? " check" : "") }, h("span", {}, t("s." + k), I18N.en["s." + k + ".hint"] && h("div", { class: "dim small" }, t("s." + k + ".hint"))), input);
      const num = k => { const i = h("input", { type: "number", value: s[k], onchange: () => save(k, () => Math.round(Number(i.value)), i) }); return label(k, i); };
      const flag = k => { const i = h("input", { type: "checkbox", checked: s[k], onchange: () => save(k, () => i.checked, i) }); return label(k, i, true); };
      const pick = (k, opts) => { const i = h("select", { onchange: () => save(k, () => i.value, i) }, opts.map(([v, n]) => h("option", { value: v, selected: v === s[k] }, n))); return label(k, i); };
      const text = k => { const i = h("input", { type: "text", value: s[k], maxLength: 200, onchange: () => save(k, () => i.value, i) }); return label(k, i); };
      const group = (title, ...f) => h("div", { class: "card" }, h("h2", {}, t(title)), f);
      const stores = r.storages.map(x => [x.id, storageName(x.id)]);
      if (!stores.some(x => x[0] === s.downloadStorage)) stores.push([s.downloadStorage, storageName(s.downloadStorage)]);
      const code = h("span", { class: "code" }, access.code);
      root.append(h("div", { class: "grid cols-2" },
        h("div", { class: "stack" }, group("set.downloads", pick("downloadStorage", stores), text("downloadSubfolder"), num("reserveMb"), num("downloadLimitKib"), num("uploadLimitKib"), num("maxActiveDownloads"), num("maxActiveSeeds"), num("seedRatioPercent")),
          group("set.system", pick("language", [["auto", t("s.language.auto")], ["en", "English"], ["ru", "Русский"]]), num("maxUnpackedGb"), num("memoryLimitMb"), pick("diskBackend", [["pread", t("s.diskBackend.pread")], ["posix", t("s.diskBackend.posix")]]),
            session.platform === "ps5" && h("div", { class: "field" }, h("span", {}, t("sys.tile"), h("div", { class: "dim small" }, t("sys.tileText")), h("div", { class: "small " + (r.tile.state === "added" ? "good" : r.tile.error ? "bad" : "dim") }, t("sys.tile." + r.tile.state), r.tile.error && ": " + r.tile.error)), btn(t("sys.tileAdd"), async () => { try { await api("/api/system/tile", {}); toast(t("sys.tileDone")); } finally { go("settings"); } })),
            h("div", { class: "field" }, h("span", {}, t("upd.title"), h("div", { class: "dim small" }, t("upd.text"))), h("div", { class: "small dim", id: "upd-state" }, t("upd.current", { version: session.version || "" })),
              h("div", { class: "row" }, btn(t("upd.check"), async () => { updateInfo = await api("/api/update/check", {}); drawUpdate(updateInfo); }), btn(t("upd.install"), async () => confirmDialog(t("upd.install"), t("upd.ready", { version: (updateInfo && updateInfo.latest) || "" }), t("upd.install"), async () => { toast(t("upd.installing", { version: updateInfo.latest })); const x = await api("/api/update/install", {}); clearTimeout(timer); toast(t(x.loader ? "upd.restart" : "upd.manual")); })))),
            h("div", { class: "field" }, h("span", {}, t("sys.quit"), h("div", { class: "dim small" }, t("sys.quitText"))), btn(t("sys.quit"), async () => confirmDialog(t("sys.quit"), t("sys.quitText"), t("a.confirm"), async () => { await api("/api/system/quit", {}); clearTimeout(timer); toast(t("sys.stopped")); }, true), "danger")))),
        h("div", { class: "stack" }, group("set.network", num("maxConnections"), num("torrentPort"), flag("dht"), flag("pex"), flag("lsd"), flag("upnp"), pick("encryption", ["enabled", "forced", "disabled"].map(v => [v, t("s.encryption." + v)]))),
          group("set.access", flag("lanAccess"), num("webPort"), h("div", { class: "field" }, h("span", {}, t("dev.code"), h("div", {}, code)), btn(t("dev.new"), async () => { code.textContent = (await api("/api/auth/code", {})).code; })),
            h("h3", {}, t("dev.title")), h("div", { class: "list" }, access.devices.map(d => h("div", { class: "item" }, h("span", { class: "grow" }, d.device, h("span", { class: "dim small" }, " · " + (d.current ? t("dev.this") : t("dev.seen", { date: date(d.seen) })))),
              d.current ? btn(t("logout"), async () => { await api("/api/auth/logout", {}); boot(true); }) : btn(t("dev.revoke"), async () => { await api("/api/auth/revoke", { key: d.key }); go("settings"); }, "danger"))))))));
      drawUpdate(updateInfo);
    })().catch(e => toast(errorText(e), true));
  },
  diagnostics(root) {
    (async () => {
      const d = await api("/api/diagnostics");
      if (tab !== "diagnostics") return;
      const f = (k, v) => [h("dt", {}, t(k)), h("dd", { class: "num" }, v)];
      root.append(h("div", { class: "grid cols-2" }, h("dl", { class: "card facts" }, ...f("diag.version", d.app.version + " (" + d.app.platform + ")"), ...f("diag.fw", d.firmware || t("unknown")), ...f("diag.uptime", duration(d.app.uptime)), ...f("diag.mem", (d.memory.used ? size(d.memory.used) + ", " : "") + t("diag.peak", { size: size(d.memory.peak) })), ...f("diag.prev", d.previousExit)),
        h("dl", { class: "card facts" }, ...f("diag.engine", d.engine.library), ...f("diag.listen", d.engine.listening ? t("dash.port") + " " + d.engine.port : d.engine.listenError || t("off")), ...f("dash.dht", t(d.engine.dht ? "on" : "off")), ...f("diag.web", d.web.addresses.map(a => a + ":" + d.web.port).join(", ") || "–"), ...f("diag.websrv", t(d.services.websrv ? "diag.found" : "diag.notfound")), ...f("diag.pm", t(d.services.payloadManager ? "diag.found" : "diag.notfound")))),
        h("div", { class: "section-head" }, h("h2", {}, t("diag.log")), h("div", { class: "row" }, h("span", { class: "dim small" }, t("diag.exportText")), btn(t("diag.export"), async () => { const a = h("a", { href: "/api/diagnostics/export", download: "prosperotorrent-diagnostics.txt" }); document.body.append(a); a.click(); a.remove(); }))),
        h("div", { class: "card log", tabIndex: 0 }, d.log.reverse().map(l => h("div", { class: l.level }, new Date(l.time * 1000).toLocaleTimeString(lang) + "  [" + l.module + "] " + l.text))));
    })().catch(e => toast(errorText(e), true));
  },
  about(root) {
    root.append(h("div", { class: "card stack" }, h("div", { class: "row" }, h("img", { class: "app-icon", src: "/icon.png", alt: "" }), h("div", {}, h("h2", {}, "ProsperoTorrent " + (session.version || "")), h("p", { class: "dim" }, t("about.lead")))),
      h("h3", {}, t("about.limits")), h("ul", {}, ["about.l1", "about.l2", "about.l3", "about.l4"].map(k => h("li", {}, t(k)))), h("p", { class: "dim small" }, t("about.lic"))));
  },
};
/* views with timers get a chance to stop them */
for (const k of TABS) { const f = VIEWS[k]; VIEWS[k] = (r, a) => { if (view && view.leave) view.leave(); return f(r, a); }; }

/* ---- start ---- */
function gate() {
  const code = h("input", { type: "text", inputMode: "numeric", autocomplete: "one-time-code", maxLength: 9, "aria-label": t("dev.code") }), err = h("p", { class: "bad" });
  const device = /iPhone/.test(navigator.userAgent) ? "iPhone" : /iPad/.test(navigator.userAgent) ? "iPad" : /Android/.test(navigator.userAgent) ? "Android" : /Windows/.test(navigator.userAgent) ? "Windows" : /Mac/.test(navigator.userAgent) ? "Mac" : "Browser";
  const send = btn(t("gate.go"), async () => { try { await api("/api/auth/pair", { code: code.value.replace(/\D/g, ""), device }); boot(); } catch (e) { err.textContent = errorText(e); code.select(); } }, "primary");
  code.addEventListener("keydown", e => { if (e.key === "Enter") send.click(); });
  $("gate").replaceChildren(h("div", { class: "gate-box" }, h("div", { class: "row" }, h("img", { class: "app-icon", src: "/icon.png", alt: "" }), h("h1", {}, t("gate.title"))), h("p", { class: "dim" }, t("gate.text")), code, err, send));
  $("gate").hidden = false;
  $("app").hidden = true;
  Nav.focus(code);
}
async function boot(signedOut) {
  clearTimeout(timer);
  while (dialogs.length) dialogs[dialogs.length - 1].close();
  try {
    session = await api("/api/session");
    if (!session.authenticated && session.localScreen && !signedOut) { await api("/api/auth/local", {}); session = await api("/api/session"); }
  } catch (_) { setLang("auto"); toast(t("e.network"), true); setTimeout(boot, 3000); return; }
  setLang(session.language);
  if (!session.authenticated) return gate();
  csrf = session.csrf;
  $("gate").hidden = true;
  $("app").hidden = false;
  drawRail();
  go("dashboard");
  await refresh();
  focusView();
  api("/api/update/check", {}).then(x => { updateInfo = x; drawStatus(); }).catch(() => {});
}
function drawUpdate(u) {
  const el = $("upd-state");
  if (!el || !u) return;
  el.replaceChildren(t("upd.current", { version: u.current || session.version || "" }), u.latest ? " · " + t("upd.latest", { version: u.latest }) : "", h("div", { class: u.available ? "good" : "dim" }, t(u.available ? "upd.ready" : "upd.none", { version: u.latest || "" })));
  const install = el.parentElement && el.parentElement.querySelectorAll("button")[1];
  if (install) install.disabled = !u.available;
}
Nav.on({
  back() {
    if (dialogs.length) { dialogs[dialogs.length - 1].close(); return true; }
    if (view && view.back && view.back()) return true;
    if (tab !== "dashboard" && !$("app").hidden) { go("dashboard"); focusView(); return true; }
    return false;  // on the PS5 this lets Circle close the browser
  },
  tab(step) { if (!dialogs.length && !$("app").hidden) { go(TABS[(TABS.indexOf(tab) + step + TABS.length) % TABS.length]); focusView(); } },
  action(name) { if (name === "triangle" && !dialogs.length && !$("app").hidden) addTorrent(); },
});
document.addEventListener("visibilitychange", () => { if (!document.hidden && csrf) refresh(); });
boot();
