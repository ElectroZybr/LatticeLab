// Collapsing a group of the grid to the strip of its tabs, by a click on a tab or by dragging a sash past the minimum.
import { HoleId, placeOf } from "./gridText.js";
import { PanelMinimum } from "./panels/registry.js";

const StripVariable = "--dv-tabs-and-actions-container-height";
const SashReach = 6;
const SlideMs = 200;
const CompactFactor = 1.5;
const easeOut = (progress) => 1 - (1 - progress) ** 3;
const axes = {
  h: { size: "width", minimum: "minimumWidth", maximum: "maximumWidth", floor: PanelMinimum.width, client: "clientX", start: "left", end: "right", across: ["top", "bottom", "clientY"] },
  v: { size: "height", minimum: "minimumHeight", maximum: "maximumHeight", floor: PanelMinimum.height, client: "clientY", start: "top", end: "bottom", across: ["left", "right", "clientX"] },
};

// `dock` returns the Dockview api, `styles` the tab styles by group id, `restyle` applies a style to a group.
export function createCollapse({ dock, styles, restyle }) {
  const sliding = new Set();
  const placeIn = (group) => placeOf(dock().toJSON().grid, group.id);
  const stripSize = (group) => parseFloat(getComputedStyle(group.element).getPropertyValue(StripVariable));

  function canCollapse(group, place) {
    const style = styles()[group.id];
    if (group.api.location.type !== "grid" || !place || style?.collapsed || style?.tabs === "none") return false;
    return place.hasSplit || !place.neighbours.every((id) => styles()[id]?.collapsed);
  }

  function holdStrip(group, letter) {
    const { minimum, maximum } = axes[letter];
    const strip = stripSize(group);
    group.element.classList.add("collapsed");
    group.api.setConstraints({ [minimum]: strip, [maximum]: strip });
  }

  // The content keeps its size and slides with the moving edge, behind the strip of tabs.
  function pinContent(group, letter, last, amount) {
    const { style } = group.element.querySelector(".dv-content-container");
    group.element.classList.add("sliding");
    if (letter === "h") {
      style.setProperty("width", `${amount}px`, "important");
      style.top = style.bottom = "0";
      style[styles()[group.id]?.side === "right" ? "left" : "right"] = "0";
    } else {
      style.height = `${amount}px`;
      style.left = style.right = "0";
      if (last) style.top = `${stripSize(group)}px`;
      else style.bottom = "0";
    }
  }

  function unpinContent(group) {
    const { style } = group.element.querySelector(".dv-content-container");
    group.element.classList.remove("sliding");
    for (const property of ["width", "height", "top", "bottom", "left", "right"]) style.removeProperty(property);
  }

  // The background takes or gives the difference when it shares the split, or the group would squeeze another panel.
  function slide(group, letter, target, done) {
    const { size } = axes[letter];
    const hole = dock().panels.find((panel) => panel.id === HoleId)?.group;
    const shared = hole && placeIn(group)?.neighbours.includes(hole.id);
    const from = group.api[size];
    const holeFrom = shared ? hole.api[size] : 0;
    const duration = matchMedia("(prefers-reduced-motion: reduce)").matches ? 0 : SlideMs;
    const started = performance.now();
    sliding.add(group);
    const step = (now) => {
      const progress = duration ? Math.min((now - started) / duration, 1) : 1;
      const current = Math.round(from + (target - from) * easeOut(progress));
      group.api.setSize({ [size]: current });
      if (shared) hole.api.setSize({ [size]: holeFrom + from - current });
      if (progress < 1) return requestAnimationFrame(step);
      sliding.delete(group);
      done();
    };
    requestAnimationFrame(step);
  }

  // The strip of tabs has to lie across the split the group shrinks along.
  function collapse(group, place, expanded) {
    const style = styles()[group.id] ?? { tabs: "standard" };
    const across = place.letter === "h" ? style.tabs === "rail" : style.tabs !== "rail";
    if (!across) {
      if (place.letter === "h") restyle(group, "rail", place.last ? "right" : "left");
      else restyle(group, "standard");
    }
    styles()[group.id] = { ...(styles()[group.id] ?? style), collapsed: { size: expanded, before: across ? undefined : style, letter: place.letter } };
    const { size, minimum } = axes[place.letter];
    const strip = stripSize(group);
    pinContent(group, place.letter, place.last, group.api[size] - strip);
    group.api.setConstraints({ [minimum]: strip });
    slide(group, place.letter, strip, () => {
      holdStrip(group, place.letter);
      unpinContent(group);
    });
  }

  function expand(group) {
    const { tabs, side, collapsed } = styles()[group.id];
    const { minimum, maximum, floor } = axes[collapsed.letter];
    const strip = stripSize(group);
    group.element.classList.remove("collapsed");
    pinContent(group, collapsed.letter, placeIn(group)?.last, collapsed.size - strip);
    group.api.setConstraints({ [maximum]: Number.MAX_SAFE_INTEGER });
    slide(group, collapsed.letter, collapsed.size, () => {
      group.api.setConstraints({ [minimum]: floor });
      unpinContent(group);
      restyle(group, collapsed.before?.tabs ?? tabs, collapsed.before ? collapsed.before.side : side);
    });
  }

  function toggle(group, wasSelected) {
    if (sliding.has(group)) return;
    if (styles()[group.id]?.collapsed) return expand(group);
    const place = placeIn(group);
    if (wasSelected && canCollapse(group, place)) collapse(group, place, group.api[axes[place.letter].size]);
  }

  // A group restored as collapsed already has the size of its strip.
  function adopt(group, collapsed) {
    const place = collapsed && placeIn(group);
    if (!place) return;
    styles()[group.id].collapsed = { ...collapsed, letter: place.letter };
    holdStrip(group, place.letter);
  }

  // A collapsed group carried to another split or window no longer fits its strip.
  function expandMoved(grid) {
    for (const group of dock().groups) {
      const collapsed = styles()[group.id]?.collapsed;
      if (collapsed && !sliding.has(group) && placeOf(grid, group.id)?.letter !== collapsed.letter) expand(group);
    }
  }

  // The groups a sash can squeeze: those of its split touching it at the pointer, with the size to return to.
  function sashTargets(sash, letter, event) {
    const { size, minimum, floor, start, end, across } = axes[letter];
    const box = sash.getBoundingClientRect();
    const line = (box[start] + box[end]) / 2;
    const grid = dock().toJSON().grid;
    const pointer = event[across[2]];
    const targets = [];
    for (const group of dock().groups) {
      const place = placeOf(grid, group.id);
      const rect = group.element.getBoundingClientRect();
      if (place?.letter !== letter || group.panels[0]?.id === HoleId || !canCollapse(group, place)) continue;
      if (pointer < rect[across[0]] || pointer > rect[across[1]]) continue;
      const before = Math.abs(rect[end] - line) <= SashReach;
      if (!before && Math.abs(rect[start] - line) > SashReach) continue;
      const limit = before ? rect[start] + group[minimum] : rect[end] - group[minimum];
      // A group squeezed away by hand was too big: it comes back compact, never larger than it was.
      targets.push({ group, place, expanded: Math.min(group.api[size], floor * CompactFactor), overshoot: (at) => (before ? limit - at : at - limit), reach: group[minimum] / 2 });
    }
    return targets;
  }

  // Dockview stops the sash at the minimum; the pointer running on past half of it collapses the group at once,
  // and coming back within the minimum during the same drag opens it again.
  function watchSashes(target) {
    const press = (event) => {
      const sash = event.target.closest?.(".dv-sash");
      if (!sash || sash.classList.contains("dv-disabled")) return;
      const letter = sash.closest(".dv-split-view-container").classList.contains("dv-horizontal") ? "h" : "v";
      const { client } = axes[letter];
      const targets = sashTargets(sash, letter, event);
      if (!targets.length) return;
      let held = null;

      const move = (moved) => {
        const at = moved[client];
        if (held) {
          if (held.overshoot(at) >= 0 || sliding.has(held.group)) return;
          expand(held.group);
          held = null;
          return;
        }
        held = targets.find(({ group, overshoot, reach }) => overshoot(at) > reach && !sliding.has(group)) ?? null;
        if (!held) return;
        // Dockview would go on applying the sizes of its drag.
        target.dispatchEvent(new PointerEvent("pointercancel"));
        collapse(held.group, held.place, held.expanded);
      };
      const release = () => {
        target.removeEventListener("pointermove", move, true);
        target.removeEventListener("pointerup", release, true);
      };
      target.addEventListener("pointermove", move, true);
      target.addEventListener("pointerup", release, true);
    };
    target.addEventListener("pointerdown", press, true);
    return () => target.removeEventListener("pointerdown", press, true);
  }

  return { toggle, adopt, expandMoved, watchSashes };
}
