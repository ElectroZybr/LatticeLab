// Collapsing a group of the grid to the strip of its tabs, by a click on a tab or by dragging a sash past the minimum.
import { isHole, placeBetween, placeOf } from "./gridText.js";
import { PanelMinimum } from "./panels/registry.js";

const StripVariable = "--dv-tabs-and-actions-container-height";
const SashReach = 6;
const SlideMs = 200;
const CompactFactor = 1.5;
const GapSize = 200;
const easeOut = (progress) => 1 - (1 - progress) ** 3;
const axes = {
  h: { size: "width", minimum: "minimumWidth", maximum: "maximumWidth", floor: PanelMinimum.width, client: "clientX", start: "left", end: "right", across: ["top", "bottom", "clientY"] },
  v: { size: "height", minimum: "minimumHeight", maximum: "maximumHeight", floor: PanelMinimum.height, client: "clientY", start: "top", end: "bottom", across: ["left", "right", "clientX"] },
};

// `dock` returns the Dockview api, `styles` the tab styles by group id, `restyle` applies a style to a group,
// `removeGap` takes an empty place out of its window, `addGap` puts one beside a group, `insertGap` at a place of the tree.
export function createCollapse({ dock, styles, restyle, removeGap, addGap, insertGap }) {
  const sliding = new Set();
  const grids = () => {
    const layout = dock().toJSON();
    return [layout.grid, ...(layout.popoutGroups ?? []).map((entry) => entry.grid).filter(Boolean)];
  };
  const placeAmong = (all, id) => all.reduce((found, grid) => found ?? placeOf(grid, id), null);
  const placeIn = (group) => placeAmong(grids(), group.id);
  const stripSize = (group) => parseFloat(getComputedStyle(group.element).getPropertyValue(StripVariable));

  function canCollapse(group, place) {
    const style = styles()[group.id];
    if (!place || style?.collapsed || style?.tabs === "none") return false;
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
      style[styles()[group.id]?.edge === "right" ? "left" : "right"] = "0";
    } else {
      style.height = `${amount}px`;
      style.left = style.right = "0";
      const strip = `${stripSize(group)}px`;
      const below = styles()[group.id]?.edge === "bottom";
      if (last) style.top = below ? "0" : strip;
      else style.bottom = below ? strip : "0";
    }
  }

  function unpinContent(group) {
    const { style } = group.element.querySelector(".dv-content-container");
    group.element.classList.remove("sliding");
    for (const property of ["width", "height", "top", "bottom", "left", "right"]) style.removeProperty(property);
  }

  // Its own window: a timer of the main one stops while that window is minimized.
  function tween(group, frame, done) {
    const view = group.element.ownerDocument.defaultView;
    const duration = view.matchMedia("(prefers-reduced-motion: reduce)").matches ? 0 : SlideMs;
    const started = view.performance.now();
    sliding.add(group);
    const step = () => {
      const progress = duration ? Math.min((view.performance.now() - started) / duration, 1) : 1;
      frame(easeOut(progress));
      if (progress < 1) return view.requestAnimationFrame(step);
      sliding.delete(group);
      done?.();
    };
    view.requestAnimationFrame(step);
  }

  // The empty place takes or gives the difference when it shares the split, or the group would squeeze another panel.
  function slide(group, letter, target, done) {
    const { size } = axes[letter];
    const neighbours = placeIn(group)?.neighbours ?? [];
    const hole = dock().panels.find((panel) => isHole(panel.id) && neighbours.includes(panel.group.id))?.group;
    const shared = Boolean(hole);
    const from = group.api[size];
    const holeFrom = shared ? hole.api[size] : 0;
    tween(group, (eased) => {
      const current = Math.round(from + (target - from) * eased);
      group.api.setSize({ [size]: current });
      if (shared) hole.api.setSize({ [size]: holeFrom + from - current });
    }, done);
  }

  // The strip of tabs has to lie across the split the group shrinks along.
  function collapse(group, place, expanded) {
    const style = styles()[group.id] ?? { tabs: "standard", edge: "top" };
    const across = place.letter === "h" ? ["left", "right"].includes(style.edge) : ["top", "bottom"].includes(style.edge);
    if (!across) {
      if (place.letter === "h") restyle(group, "icons", place.last ? "right" : "left");
      else restyle(group, style.tabs, "top");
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
    const { tabs, edge, collapsed } = styles()[group.id];
    const { minimum, maximum, floor } = axes[collapsed.letter];
    const strip = stripSize(group);
    group.element.classList.remove("collapsed");
    pinContent(group, collapsed.letter, placeIn(group)?.last, collapsed.size - strip);
    group.api.setConstraints({ [maximum]: Number.MAX_SAFE_INTEGER });
    slide(group, collapsed.letter, collapsed.size, () => {
      group.api.setConstraints({ [minimum]: floor });
      unpinContent(group);
      restyle(group, collapsed.before?.tabs ?? tabs, collapsed.before?.edge ?? edge);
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
  function expandMoved() {
    const all = grids();
    for (const group of dock().groups) {
      const collapsed = styles()[group.id]?.collapsed;
      if (collapsed && !sliding.has(group) && placeAmong(all, group.id)?.letter !== collapsed.letter) expand(group);
    }
  }

  // The groups on both sides of a sash at the pointer.
  function touchingSash(sash, letter, event) {
    const { start, end, across } = axes[letter];
    const box = sash.getBoundingClientRect();
    const line = (box[start] + box[end]) / 2;
    const all = grids();
    const pointer = event[across[2]];
    const touching = [];
    for (const group of dock().groups) {
      const rect = group.element.getBoundingClientRect();
      if (group.element.ownerDocument !== sash.ownerDocument || pointer < rect[across[0]] || pointer > rect[across[1]]) continue;
      const before = Math.abs(rect[end] - line) <= SashReach;
      if (before || Math.abs(rect[start] - line) <= SashReach) touching.push({ group, rect, before, place: placeAmong(all, group.id) });
    }
    return touching;
  }

  // Two panels that met are parted again: an empty place opens between them, each giving half of it while it can.
  function openGap(sash, letter, event) {
    const { size, minimum } = axes[letter];
    const touching = touchingSash(sash, letter, event);
    const before = touching.find((side) => side.before);
    const after = touching.find((side) => !side.before);
    if (!before || !after || [before, after].some((side) => isHole(side.group.panels[0]?.id ?? "") || sliding.has(side.group))) return;
    const sides = [before, after].map(({ group }) => ({ group, from: group.api[size], room: Math.max(group.api[size] - group[minimum], 0) }));
    const wanted = Math.min(GapSize, sides[0].room + sides[1].room);
    if (wanted < GapSize / 4) return;
    const firstShare = Math.min(wanted / 2, sides[0].room);
    const shares = [Math.max(firstShare, wanted - sides[1].room), 0];
    shares[1] = wanted - shares[0];
    const hole = placeGap(before, after, letter);
    if (!hole) return;
    tween(hole, (eased) => {
      sides.forEach(({ group, from }, index) => group.api.setSize({ [size]: Math.round(from - shares[index] * eased) }));
      hole.api.setSize({ [size]: Math.max(Math.round(wanted * eased), hole[minimum]) });
    });
  }

  function placeGap(before, after, letter) {
    if (before.place?.letter === letter) return addGap(before.group, letter === "h" ? "right" : "below");
    if (after.place?.letter === letter) return addGap(after.group, letter === "h" ? "left" : "above");
    const path = placeBetween(dock().toJSON().grid, before.group.id, after.group.id);
    return path ? insertGap(path, before.group) : null;
  }

  // The groups a sash can squeeze: those of its split touching it at the pointer, with the size to return to.
  function sashTargets(sash, letter, event) {
    const { size, minimum, floor, start, end } = axes[letter];
    const touching = touchingSash(sash, letter, event);
    const targets = [];
    for (const { group, rect, before, place } of touching) {
      const hole = isHole(group.panels[0]?.id ?? "");
      if (place?.letter !== letter || (!hole && !canCollapse(group, place))) continue;
      const limit = before ? rect[start] + group[minimum] : rect[end] - group[minimum];
      // A group squeezed away by hand was too big: it comes back compact, never larger than it was.
      targets.push({
        group,
        place,
        hole,
        opposite: touching.find((other) => other.before !== before)?.group,
        expanded: Math.min(group.api[size], floor * CompactFactor),
        overshoot: (at) => (before ? limit - at : at - limit),
        reach: group[minimum] / 2,
      });
    }
    return targets;
  }

  // The empty place goes to the panel on the other side of the sash: the two come together.
  function squeezeHole({ group, opposite }, size) {
    const freed = group.api[size];
    const current = opposite?.api[size];
    removeGap(group);
    opposite?.api.setSize({ [size]: current + freed });
  }

  const splitOf = (sash) => (sash.closest(".dv-split-view-container").classList.contains("dv-horizontal") ? "h" : "v");

  // Dockview stops the sash at the minimum; the pointer running on past half of it collapses the group at once,
  // and coming back within the minimum during the same drag opens it again.
  function watchSashes(target) {
    const press = (event) => {
      const sash = event.target.closest?.(".dv-sash");
      if (!sash || sash.classList.contains("dv-disabled")) return;
      const letter = splitOf(sash);
      const { client, size } = axes[letter];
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
        if (!held.hole) return collapse(held.group, held.place, held.expanded);
        squeezeHole(held, size);
        release();
      };
      const release = () => {
        target.removeEventListener("pointermove", move, true);
        target.removeEventListener("pointerup", release, true);
      };
      target.addEventListener("pointermove", move, true);
      target.addEventListener("pointerup", release, true);
    };
    const part = (event) => {
      const sash = event.target.closest?.(".dv-sash");
      if (sash && !sash.classList.contains("dv-disabled")) openGap(sash, splitOf(sash), event);
    };
    target.addEventListener("pointerdown", press, true);
    target.addEventListener("dblclick", part, true);
    return () => {
      target.removeEventListener("pointerdown", press, true);
      target.removeEventListener("dblclick", part, true);
    };
  }

  return { toggle, adopt, expandMoved, watchSashes };
}
