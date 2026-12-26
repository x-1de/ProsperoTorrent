"use strict";
/* Keyboard and controller navigation without a pointer.
 *
 * On the PS5 the browser itself turns the D-pad into arrow keys and moves its cursor
 * to the next control. Consuming those keys would leave the cursor (and what Cross
 * presses) behind, so there we only add L1/R1 and Circle. Everywhere else arrows and
 * the Gamepad API move the focus to the nearest control in that direction. */
const Nav = (() => {
  const isPS = /PlayStation/i.test(navigator.userAgent);
  const handlers = { back() {}, tab() {}, action() {} };
  const KEYS = { 9: "Tab", 13: "Enter", 27: "Escape", 32: " ", 33: "PageUp", 34: "PageDown", 37: "ArrowLeft", 38: "ArrowUp", 39: "ArrowRight", 40: "ArrowDown", 166: "BrowserBack", 167: "BrowserForward" };
  const DIRS = { ArrowLeft: "left", ArrowRight: "right", ArrowUp: "up", ArrowDown: "down" };

  const scope = () => {
    const d = document.querySelectorAll("#dialogs .shade");
    return d.length ? d[d.length - 1] : document.body;
  };
  const visible = el => !el.disabled && el.tabIndex >= 0 && el.offsetParent !== null && getComputedStyle(el).visibility !== "hidden";
  const controls = () => [...scope().querySelectorAll("button, input, select, a[href], [tabindex='0']")].filter(visible);

  function focus(el) {
    if (!el) return;
    el.classList.add("nav-focus");
    el.addEventListener("blur", () => el.classList.remove("nav-focus"), { once: true });
    el.focus({ preventScroll: true });
    el.scrollIntoView({ block: "nearest", inline: "nearest", behavior: "smooth" });
  }

  /* Distance along the direction plus a penalty for being off its axis. */
  function pick(from, items, dir) {
    const a = from.getBoundingClientRect();
    let best = null, bestScore = Infinity;
    for (const el of items) {
      if (el === from) continue;
      const b = el.getBoundingClientRect();
      const horizontal = dir === "left" || dir === "right";
      const gap = { left: a.left - b.right, right: b.left - a.right, up: a.top - b.bottom, down: b.top - a.bottom }[dir];
      const ahead = { left: a.left - b.left, right: b.right - a.right, up: a.top - b.top, down: b.bottom - a.bottom }[dir];
      if (ahead <= 1 || gap < -Math.min(horizontal ? b.width : b.height, horizontal ? a.width : a.height) / 2) continue;
      const off = horizontal ? Math.max(0, b.top - a.bottom, a.top - b.bottom) : Math.max(0, b.left - a.right, a.left - b.right);
      const centre = horizontal ? Math.abs((a.top + a.bottom - b.top - b.bottom) / 2) : Math.abs((a.left + a.right - b.left - b.right) / 2);
      const score = Math.max(0, gap) + off * 3 + centre * 0.25;
      if (score < bestScore) { bestScore = score; best = el; }
    }
    return best;
  }

  function move(dir) {
    const items = controls(), cur = document.activeElement;
    if (!items.includes(cur)) return focus(items.find(e => e.closest("#view, .dialog, .gate")) || items[0]);
    // up and down stay in the menu or in the page; left and right cross between them
    const vertical = dir === "up" || dir === "down", menu = el => !!el.closest("#rail");
    const next = pick(cur, vertical ? items.filter(el => menu(el) === menu(cur)) : items, dir);
    if (next) focus(next);
    else if (vertical) (cur.closest(".scroll, main") || document.getElementById("main")).scrollBy({ top: dir === "up" ? -160 : 160, behavior: "smooth" });
  }
  function press() {
    const el = document.activeElement;
    if (!controls().includes(el)) return move("down");
    if (el.tagName === "SELECT") { el.selectedIndex = (el.selectedIndex + 1) % el.options.length; el.dispatchEvent(new Event("change", { bubbles: true })); }
    else el.click();
  }

  document.addEventListener("keydown", e => {
    const key = e.key && e.key !== "Unidentified" ? e.key : KEYS[e.keyCode];
    const el = document.activeElement, typing = el && el.tagName === "INPUT" && !["checkbox", "radio"].includes(el.type);
    if (e.ctrlKey || e.altKey || e.metaKey) return;
    if (key === "Escape" || key === "BrowserBack") { if (handlers.back()) e.preventDefault(); return; }
    if (key === "BrowserForward" || (!typing && (key === "PageDown" || key === "PageUp"))) {
      e.preventDefault();
      if (!e.repeat) handlers.tab(key === "PageUp" ? -1 : 1);
      return;
    }
    if (key === "Tab" && scope() !== document.body) {
      const items = controls(), i = items.indexOf(el);
      e.preventDefault();
      return focus(items[(i + (e.shiftKey ? -1 : 1) + items.length) % items.length]);
    }
    if (isPS || !DIRS[key]) return;
    if ((typing || (el && el.tagName === "SELECT")) && (key === "ArrowLeft" || key === "ArrowRight")) return;
    if (el && el.tagName === "SELECT" && e.altKey) return;
    e.preventDefault();
    move(DIRS[key]);
  });

  /* Standard mapping: 0 Cross, 1 Circle, 2 Square, 3 Triangle, 4 L1, 5 R1, 12-15 D-pad */
  let last = "", repeatAt = 0, running = false;
  function poll(now) {
    let pads = [];
    try { pads = [...navigator.getGamepads()].filter(p => p && p.connected); } catch (_) { /* blocked by policy */ }
    if (!pads.length || document.hidden) { running = false; last = ""; return; }
    const p = pads[0], on = i => p.buttons[i] && p.buttons[i].pressed, ax = i => p.axes[i] || 0;
    let cmd = on(4) ? "prev" : on(5) ? "next" : on(3) ? "triangle" : on(2) ? "square" : "";
    if (!cmd && !isPS) cmd = on(0) ? "press" : on(1) ? "back" : on(12) || ax(1) < -.6 ? "up" : on(13) || ax(1) > .6 ? "down" : on(14) || ax(0) < -.6 ? "left" : on(15) || ax(0) > .6 ? "right" : "";
    if (!isPS && Math.abs(ax(3)) > .3) (scope().querySelector(".scroll") || document.getElementById("main")).scrollTop += ax(3) * 22;
    const dir = ["up", "down", "left", "right"].includes(cmd);
    if (cmd && (cmd !== last || (dir && now >= repeatAt))) {
      repeatAt = now + (cmd !== last ? 380 : 130);
      if (dir) move(cmd);
      else if (cmd === "press") press();
      else if (cmd === "back") handlers.back();
      else if (cmd === "prev" || cmd === "next") handlers.tab(cmd === "prev" ? -1 : 1);
      else handlers.action(cmd);
    }
    last = cmd;
    requestAnimationFrame(poll);
  }
  function start() { if (!running && navigator.getGamepads && !document.hidden) { running = true; requestAnimationFrame(poll); } }
  window.addEventListener("gamepadconnected", start);
  document.addEventListener("visibilitychange", start);
  if (isPS) document.documentElement.classList.add("ps");
  start();
  return { on(h) { Object.assign(handlers, h); }, focus, controls, isPS };
})();
