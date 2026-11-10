// Puts the groups of Dockview where the areas say: every group floats at the exact rectangle of its area.
import { computed, ref, shallowRef } from "vue";
import { getPanelData } from "dockview-vue";
import { alignment, chainAt, chainsOf, tearPiecesOf, decodeAreas, encodeAreas, fitAreas, freeEdge, mergeEmpties, moveChain, moveCorner, openGap, peel, piecesOf, removeArea, scaleAreas, splitArea } from "./areas.js";
import { isHole, parseTabStyle, tabStyleText } from "./gridText.js";
import { pinContent, tween, unpinContent } from "./motion.js";
import { PanelMinimum } from "./registry.js";

const GapMinimum = 40;
const GapSize = 200;
const SnapReach = 8;
const MagnetPull = 0.4;
const PeelStart = 6;
const SqueezeReach = GapMinimum / 2;
const CompactFactor = 1.5;
const StripVariable = "--dv-tabs-and-actions-container-height";
const sides = { left: "left", right: "right", top: "top", bottom: "bottom", above: "top", below: "bottom" };
const rectOf = ({ x, y, w, h }) => ({ left: x, top: y, width: w, height: h });

// `createPanel(kind, options)` opens a new panel, `showPanel(name, options)` one that exists in the runtime.
export function createAreaDock({ dock, stage, styles, restyle, createPanel, showPanel, onChange, onGaps }) {
  const areas = shallowRef([]);
  const rigid = (area, axis) => area.collapsed?.axis === axis;
  const chains = computed(() => chainsOf(areas.value).filter((chain) => ![...chain.before, ...chain.after].some((area) => rigid(area, chain.axis))));
  // With Ctrl held every stretch of a line is its own handle, so the one that will tear off shows on hover.
  const tearing = ref(false);
  const held = ref(null);
  const sashKey = (chain) => `${chain.axis}|${chain.pos === undefined ? "" : [...chain.before, ...chain.after].map((area) => area.id).sort().join()}|${chain.start}|${chain.end}`;
  // Torn pieces overlap: the held one is the shortest under the cursor, the one that was grabbed.
  const holds = (sash) => held.value?.axis === sash.axis && held.value.pos === sash.pos && held.value.at >= sash.start && held.value.at <= sash.end;
  const isHeld = (sash) => holds(sash) && !sashes.value.some((other) => other !== sash && holds(other) && other.end - other.start < sash.end - sash.start);
  // Only what borders a panel is a handle: between two empty places there is nothing to grab or to light up.
  function handles(chain, split = tearing.value) {
    const [along, length] = chain.axis === "x" ? ["y", "h"] : ["x", "w"];
    if (split) return tearPiecesOf(chain);
    const pieces = piecesOf(chain).filter((piece) => [...chain.before, ...chain.after].some((area) => area.group !== null && area[along] < piece.end && area[along] + area[length] > piece.start));
    const runs = [];
    for (const piece of pieces) {
      const last = runs.at(-1);
      if (last?.end === piece.start) last.end = piece.end;
      else runs.push({ ...piece });
    }
    return runs;
  }
  const sashes = computed(() => chains.value.flatMap((chain) => handles(chain)));
  // The drawn borders of the panels: a group's own outline would lie under the neighbour that floats above it.
  const dividers = computed(() => chainsOf(areas.value).flatMap((chain) => handles(chain, false)));
  // Where two lines meet both can be dragged at once.
  const corners = computed(() => {
    const across = sashes.value.filter((sash) => sash.axis === "x");
    const along = sashes.value.filter((sash) => sash.axis === "y");
    const found = new Map();
    for (const x of across) {
      for (const y of along) {
        if (y.pos >= x.start && y.pos <= x.end && x.pos >= y.start && x.pos <= y.end) found.set(`${x.pos},${y.pos}`, { x, y });
      }
    }
    return [...found.values()];
  });
  const empties = computed(() => areas.value.filter((area) => area.group === null));
  let size = { width: 0, height: 0 };
  let nextArea = 1;
  let busy = false;
  const newId = () => `area-${nextArea++}`;
  const minimum = (area, axis) => (area.group === null ? GapMinimum : axis === "x" ? PanelMinimum.width : PanelMinimum.height);

  // Dockview's resize observer reports a size a frame late; during a drag it would put the content back one step.
  const followed = new WeakSet();
  function followModel(entry) {
    if (followed.has(entry)) return;
    followed.add(entry);
    const layout = entry.gridview.layout.bind(entry.gridview);
    entry.gridview.layout = (width, height) => {
      const area = areas.value.find((candidate) => candidate.group === entry.group.id);
      layout(area?.w ?? width, area?.h ?? height);
    };
  }

  function place() {
    const floating = dock().component.floatingGroups;
    for (const area of areas.value) {
      if (area.group === null) continue;
      const entry = floating.find((candidate) => candidate.group.id === area.group);
      if (!entry) continue;
      followModel(entry);
      entry.position(rectOf(area));
      entry.gridview.layout(area.w, area.h);
    }
    onGaps(empties.value.length);
  }

  // What a later window size change starts from, so a shrunk window can come back exactly.
  let basis = null;
  function remember() {
    basis = { areas: areas.value, size };
  }

  function commit(next) {
    areas.value = next;
    place();
    remember();
    onChange();
  }

  // Everything that keeps an area moves there together with the rest of the frame.
  function transition(next, done) {
    const from = new Map(areas.value.map((area) => [area.id, area]));
    const between = (a, b, eased) => Math.round(a + (b - a) * eased);
    busy = true;
    tween(window, (eased) => {
      areas.value = next.map((area) => {
        const start = from.get(area.id);
        return start ? { ...area, x: between(start.x, area.x, eased), y: between(start.y, area.y, eased), w: between(start.w, area.w, eased), h: between(start.h, area.h, eased) } : area;
      });
      place();
    }, () => {
      areas.value = next;
      busy = false;
      place();
      done?.();
      remember();
      onChange();
    });
  }

  const stageSize = () => ({ width: stage().clientWidth, height: stage().clientHeight });

  function fill(area, names, style, open) {
    const first = open(names[0], { floating: { position: rectOf(area) } });
    for (const name of names.slice(1)) open(name, { position: { referenceGroup: first.group } });
    area.group = first.group.id;
    if (style) restyle(first.group, style.tabs, style.edge);
    return first.group;
  }

  function compose(composition, known) {
    size = stageSize();
    const centre = { id: newId(), x: 0, y: 0, w: size.width, h: size.height, group: null };
    let current = [centre];
    const placed = {};
    for (const description of composition.group ?? []) {
      const { id, side = "left", beside, size: amount, tabs = "standard", edge, panels: names = [] } = description;
      const wanted = names.filter((name) => known[name]);
      if (!wanted.length) continue;
      const created = { id: newId(), group: null };
      const parent = placed[beside] ?? centre.id;
      const across = sides[side] === "left" || sides[side] === "right" ? size.width : size.height;
      current = splitArea(current, parent, sides[side], amount ?? Math.round(across / 4), created);
      const area = current.find((candidate) => candidate.id === created.id);
      const fromSide = tabs === "icons" && (sides[side] === "left" || sides[side] === "right") ? sides[side] : undefined;
      fill(area, wanted, { tabs, edge: edge ?? fromSide ?? (tabs === "icons" ? "left" : "top") }, createPanel);
      if (id) placed[id] = area.id;
    }
    areas.value = current;
    place();
    remember();
  }

  function restore(text, alive) {
    const decoded = decodeAreas(text);
    size = stageSize();
    const scaled = scaleAreas(decoded.areas.map((area) => ({ ...area, group: null })), decoded, size).map((area, index) => ({ ...area, id: newId(), content: decoded.areas[index].content }));
    for (const area of scaled) {
      const [body, state] = area.content.split("!");
      const [namesText, styleText] = body.split("@");
      const entries = namesText ? namesText.split("+").map((name) => ({ name: name.replace(/^\*/, ""), active: name.startsWith("*") })) : [];
      const names = entries.map((entry) => entry.name).filter((name) => alive.has(name));
      delete area.content;
      if (!names.length) continue;
      const group = fill(area, names, styleText ? parseTabStyle(styleText) : null, showPanel);
      const active = entries.find((entry) => entry.active && names.includes(entry.name));
      if (active) group.panels.find((panel) => panel.id === active.name)?.api.setActive();
      if (state) {
        const [axis, amount, trailing, before] = state.split(":");
        area.collapsed = { axis, size: Number(amount), trailing: trailing === "1", before: before ? parseTabStyle(before) : undefined };
        group.element.classList.add("collapsed");
      }
    }
    areas.value = scaled;
    place();
    remember();
  }

  function describe(area) {
    const group = dock().getGroup(area.group);
    const names = group.panels.map((panel) => (group.panels.length > 1 && panel.id === group.activePanel?.id ? `*${panel.id}` : panel.id));
    const { collapsed } = area;
    const state = collapsed ? `!${collapsed.axis}:${collapsed.size}:${collapsed.trailing ? 1 : 0}:${collapsed.before ? tabStyleText(collapsed.before).slice(1) || "standard" : ""}` : "";
    return names.join("+") + tabStyleText(styles()[group.id]) + state;
  }

  const text = () => encodeAreas(areas.value, size.width, size.height, describe);

  function resized() {
    const next = stageSize();
    if (!areas.value.length || !basis || busy || !next.width || !next.height || (next.width === size.width && next.height === size.height)) return;
    areas.value = fitAreas(basis.areas, basis.size, next, minimum, rigid);
    size = next;
    place();
    // Dockview keeps floating groups inside the root on its own, and it may do that after this observer.
    requestAnimationFrame(place);
    onChange();
  }

  function vacate(id) {
    const area = areas.value.find((candidate) => candidate.id === id);
    return removeArea(areas.value, id) ?? areas.value.map((candidate) => (candidate === area ? { ...candidate, group: null } : candidate));
  }

  function groupRemoved(group) {
    const area = areas.value.find((candidate) => candidate.group === group.id);
    if (area) commit(vacate(area.id));
  }

  // Groups that came back from their own windows land wherever Dockview put them; each gets an area.
  function adoptStrays() {
    for (const group of dock().groups) {
      const { type } = group.api.location;
      if (type === "popout" || !group.panels.length || isHole(group.panels[0].id) || areas.value.some((area) => area.group === group.id)) continue;
      let home = empties.value[0];
      if (!home) {
        const largest = [...areas.value].sort((a, b) => b.w * b.h - a.w * a.h)[0];
        const created = { id: newId(), group: null };
        areas.value = splitArea(areas.value, largest.id, largest.w >= largest.h ? "right" : "bottom", Math.floor((largest.w >= largest.h ? largest.w : largest.h) / 2), created);
        home = areas.value.find((area) => area.id === created.id);
      }
      if (type !== "floating") dock().addFloatingGroup(group, { position: rectOf(home) });
      setGroup(home.id, group.id);
    }
  }

  function poppedOut(group) {
    const area = areas.value.find((candidate) => candidate.group === group.id);
    if (area) commit(vacate(area.id));
  }

  function splitEmpty(group, side) {
    const area = areas.value.find((candidate) => candidate.group === group.id);
    if (!area || busy || area.collapsed) return;
    const axis = side === "left" || side === "right" ? "x" : "y";
    const size = axis === "x" ? area.w : area.h;
    const amount = Math.min(Math.floor(size / 2), size - minimum(area, axis));
    if (amount < GapMinimum) return;
    transition(splitArea(areas.value, area.id, side, amount, { id: newId(), group: null }));
  }

  const stripOf = (group) => parseFloat(getComputedStyle(group.element).getPropertyValue(StripVariable));
  const areaOf = (group) => areas.value.find((candidate) => candidate.group === group.id);

  // The group's content stays where it is while the moving edge covers it, behind the strip of tabs.
  function pin(group, axis, amount, trailing, strip) {
    const edge = styles()[group.id]?.edge;
    if (axis === "x") return pinContent(group, { width: `${amount}px`, top: "0", bottom: "0", [trailing ? "right" : "left"]: "0" });
    const below = edge === "bottom";
    pinContent(group, { height: `${amount}px`, left: "0", right: "0", ...(trailing ? { bottom: below ? `${strip}px` : "0" } : { top: below ? "0" : `${strip}px` }) });
  }

  function foldEdge(area, axis, edge) {
    const trailingFirst = edge === "left" || edge === "top";
    for (const trailing of [trailingFirst, !trailingFirst]) {
      const found = freeEdge(areas.value, area.id, axis, trailing);
      if (found) return { ...found, trailing };
    }
    return null;
  }

  // An area folds into the strip of its tabs by moving one edge the neighbours on the other side can follow.
  // `forced` is the edge a dragged sash has already pressed; the tabs then move across that direction if they have to.
  function collapse(area, expanded, forced) {
    const group = dock().getGroup(area.group);
    const style = styles()[group.id] ?? { tabs: "standard", edge: "top" };
    if (style.tabs === "none" || area.collapsed || busy) return false;
    const sideways = style.edge === "left" || style.edge === "right";
    let axis = forced?.axis ?? (sideways ? "x" : "y");
    let edge = forced ? freeEdge(areas.value, area.id, axis, forced.trailing) : foldEdge(area, axis, style.edge);
    if (edge && forced) edge = { ...edge, trailing: forced.trailing };
    if (!edge && forced) return false;
    if (!edge) {
      axis = sideways ? "y" : "x";
      edge = foldEdge(area, axis, style.edge);
      if (!edge) return false;
    }
    let before;
    if ((axis === "x") !== sideways) {
      before = style;
      if (axis === "x") restyle(group, "icons", edge.trailing ? "left" : "right");
      else restyle(group, style.tabs, edge.trailing ? "top" : "bottom");
    }
    const strip = stripOf(group);
    const size = axis === "x" ? area.w : area.h;
    const shrinkOnly = (candidate, along) => (candidate.id === area.id ? strip : minimum(candidate, along));
    const moved = moveChain(areas.value, axis, edge.pos, edge.at, edge.trailing ? strip - size : size - strip, shrinkOnly);
    if (!moved) return false;
    pin(group, axis, size - strip, edge.trailing, strip);
    const next = moved.areas.map((candidate) => (candidate.id === area.id ? { ...candidate, collapsed: { axis, size: expanded ?? size, trailing: edge.trailing, before } } : candidate));
    transition(next, () => {
      group.element.classList.add("collapsed");
      unpinContent(group);
    });
    return true;
  }

  function expand(area) {
    if (busy) return;
    const group = dock().getGroup(area.group);
    const { axis, size, trailing, before } = area.collapsed;
    const current = axis === "x" ? area.w : area.h;
    const pos = axis === "x" ? area.x + (trailing ? area.w : 0) : area.y + (trailing ? area.h : 0);
    const at = axis === "x" ? area.y + area.h / 2 : area.x + area.w / 2;
    const moved = moveChain(areas.value, axis, pos, at, trailing ? size - current : current - size, minimum);
    if (!moved) return;
    const strip = stripOf(group);
    group.element.classList.remove("collapsed");
    pin(group, axis, size - strip, trailing, strip);
    const next = moved.areas.map((candidate) => {
      if (candidate.id !== area.id) return candidate;
      const { collapsed, ...open } = candidate;
      return open;
    });
    transition(next, () => {
      unpinContent(group);
      if (before) restyle(group, before.tabs, before.edge);
    });
  }

  function toggle(group, wasSelected) {
    const area = areaOf(group);
    if (!area || busy) return;
    if (area.collapsed) expand(area);
    else if (wasSelected) collapse(area);
  }


  // What is being dragged lands in `area`, which is already in the model; whole groups keep their tabs.
  function land(area, panel, group) {
    const rect = rectOf(area);
    if (panel) {
      dock().addFloatingGroup(panel, { position: rect });
      setGroup(area.id, panel.group.id);
    } else {
      const source = areas.value.find((candidate) => candidate.group === group.id);
      commit(vacate(source.id).map((candidate) => (candidate.id === area.id ? { ...candidate, group: group.id } : candidate)));
    }
  }

  function setGroup(id, group) {
    commit(areas.value.map((candidate) => (candidate.id === id ? { ...candidate, group } : candidate)));
  }

  function dragged(data) {
    const panel = data?.panelId ? dock().getPanel(data.panelId) : null;
    const group = data?.groupId ? dock().getGroup(data.groupId) : null;
    return { panel, group };
  }

  // A drop on an edge of a group cuts its area; tabs and the centre stay with Dockview.
  function willDrop(event) {
    if (event.position === "center" || !sides[event.position] || event.kind === "tab" || event.kind === "header_space") return;
    const target = areas.value.find((area) => area.group === event.group?.id);
    if (!target) return;
    const { panel, group } = dragged(event.getData());
    event.preventDefault();
    const side = sides[event.position];
    // Its only tab dropped on an edge of its own group: the group moves to that half.
    if ((!panel && group?.id === target.group) || (panel && panel.group.id === target.group && panel.group.size === 1)) return shiftToHalf(target, side);
    const created = { id: newId(), group: null };
    const amount = Math.floor((side === "left" || side === "right" ? target.w : target.h) / 2);
    areas.value = splitArea(areas.value, target.id, side, amount, created);
    place();
    land(areas.value.find((area) => area.id === created.id), panel, group);
  }

  function shiftToHalf(target, side) {
    if (busy) return;
    const opposite = { left: "right", right: "left", top: "bottom", bottom: "top" }[side];
    const axis = side === "left" || side === "right" ? "x" : "y";
    const size = axis === "x" ? target.w : target.h;
    const amount = Math.min(Math.floor(size / 2), size - minimum(target, axis));
    if (amount >= GapMinimum) transition(splitArea(areas.value, target.id, opposite, amount, { id: newId(), group: null }));
  }

  const hovered = ref(null);

  function dropInto(empty) {
    hovered.value = null;
    const { panel, group } = dragged(getPanelData());
    if (panel || group) land(empty, panel, group);
  }

  // Plain drags move a piece of a line, Ctrl tears an area's own edge off it, Shift takes the whole line through its crosses.
  function startSash(chain, event) {
    if (busy) return;
    event.preventDefault();
    const { axis } = chain;
    const client = axis === "x" ? "clientX" : "clientY";
    const box = stage().getBoundingClientRect();
    const offset = axis === "x" ? box.left : box.top;
    const at = axis === "x" ? event.clientY - box.top : event.clientX - box.left;
    let base = areas.value;
    let pos = chain.pos;
    let origin = event[client];
    let peeled = false;
    let folded = null;
    let current = chain.pos;
    let free = false;
    held.value = { axis, pos: chain.pos, at };
    const start = areas.value;
    // A strip just torn off is thinner than any minimum until the drag makes it wider; too small a tear is undone.
    const fresh = new Set();
    const limit = (area, along) => (fresh.has(area.id) ? 1 : minimum(area, along));
    const finish = () => {
      window.removeEventListener("pointermove", move, true);
      window.removeEventListener("pointerup", finish, true);
      held.value = null;
      const tooThin = areas.value.some((area) => fresh.has(area.id) && (axis === "x" ? area.w : area.h) < GapMinimum);
      // The magnet only leans on the line during the drag; letting go near a neighbour is what joins them.
      const landing = current === null || free ? null : chainAt(areas.value, axis, current, at);
      const off = landing ? alignment(areas.value, landing, SnapReach) : 0;
      const settled = off ? (moveChain(areas.value, axis, current, at, off, limit)?.areas ?? areas.value) : areas.value;
      areas.value = tooThin ? start : mergeEmpties(settled);
      place();
      remember();
      onChange();
    };
    function move(moved) {
      if (!moved.buttons) return finish();
      if (folded) {
        const here = moved[client] - offset;
        const back = folded.forward ? here < folded.limit : here > folded.limit;
        const area = areas.value.find((candidate) => candidate.id === folded.id);
        if (back && area?.collapsed && !busy) {
          expand(area);
          finish();
        }
        return;
      }
      // Whole pixels: with a fractional display scale the pointer is not, and borders have to meet exactly.
      let delta = Math.round(moved[client] - origin);
      if (moved.ctrlKey && !peeled && Math.abs(delta) >= PeelStart) {
        const torn = peel(base, axis, pos, at, delta, minimum, newId, rigid);
        if (torn) {
          for (const area of torn.areas) if (!base.some((old) => old.id === area.id)) fresh.add(area.id);
          base = torn.areas;
          pos += torn.applied;
          origin += torn.applied;
          delta = Math.round(moved[client] - origin);
          peeled = true;
        }
      }
      const options = { through: moved.shiftKey, rigid };
      const step = moveChain(base, axis, pos, at, delta, limit, options);
      if (!step) return;
      const squeezed = delta - step.applied;
      const reached = chainAt(step.areas, axis, pos + step.applied, at, options);
      const pressed = squeezed > 0 ? reached?.after : reached?.before;
      const gap = Math.abs(squeezed) > SqueezeReach ? pressed?.find((area) => area.group === null && !fresh.has(area.id)) : null;
      const closed = gap ? removeArea(step.areas, gap.id, { axis, forward: squeezed < 0 }) : null;
      if (closed) {
        areas.value = closed;
        current = null;
        place();
        return finish();
      }
      const full = pressed?.find((area) => area.group !== null && Math.abs(squeezed) > minimum(area, axis) / 2);
      if (full) {
        const size = axis === "x" ? "w" : "h";
        const start = axis === "x" ? full.x : full.y;
        const floor = axis === "x" ? PanelMinimum.width : PanelMinimum.height;
        const before = base.find((area) => area.id === full.id);
        const limit = squeezed > 0 ? start + full[size] - minimum(full, axis) : start + minimum(full, axis);
        areas.value = step.areas;
        current = null;
        place();
        if (collapse(step.areas.find((area) => area.id === full.id), Math.min(before[size], Math.round(floor * CompactFactor)), { axis, trailing: squeezed < 0 })) folded = { id: full.id, limit, forward: squeezed > 0 };
        return;
      }
      free = moved.shiftKey;
      const lean = reached && !free ? Math.round(alignment(step.areas, reached, SnapReach) * MagnetPull) : 0;
      areas.value = lean ? (moveChain(step.areas, axis, pos + step.applied, at, lean, limit, options)?.areas ?? step.areas) : step.areas;
      current = pos + step.applied + lean;
      held.value = { axis, pos: current, at };
      place();
    }
    window.addEventListener("pointermove", move, true);
    window.addEventListener("pointerup", finish, true);
  }

  // A corner moves the two lines that meet there; each stops at its own minimums.
  function startCorner({ x, y }, event) {
    if (busy) return;
    event.preventDefault();
    const atX = Math.min(Math.max(y.pos, x.start + 1), x.end - 1);
    const side = y.end === x.pos ? -1 : 1;
    const base = areas.value;
    const originX = event.clientX;
    const originY = event.clientY;
    held.value = { axis: "corner", pos: 0, at: 0 };
    const finish = () => {
      window.removeEventListener("pointermove", move, true);
      window.removeEventListener("pointerup", finish, true);
      held.value = null;
      remember();
      onChange();
    };
    function move(moved) {
      if (!moved.buttons) return finish();
      const next = moveCorner(base, { pos: x.pos, at: atX }, { pos: y.pos, side }, Math.round(moved.clientX - originX), Math.round(moved.clientY - originY), minimum, rigid);
      if (!next) return;
      areas.value = next;
      place();
    }
    window.addEventListener("pointermove", move, true);
    window.addEventListener("pointerup", finish, true);
  }

  function partSash(chain, event) {
    const box = stage().getBoundingClientRect();
    const at = chain.axis === "x" ? event.clientY - box.top : event.clientX - box.left;
    const next = openGap(areas.value, chain.axis, chain.pos, at, GapSize, minimum, newId);
    if (next) transition(next);
  }

  // The roomiest empty place that can hold a panel.
  function freePlace() {
    const fits = empties.value.filter((area) => area.w >= PanelMinimum.width && area.h >= PanelMinimum.height);
    return [...fits].sort((a, b) => b.w * b.h - a.w * a.h)[0] ?? null;
  }

  function openIn(empty, kind) {
    const panel = createPanel(kind, { floating: { position: rectOf(empty) } });
    setGroup(empty.id, panel.group.id);
    return panel;
  }

  // The header of a floating group would carry the group around; only tabs and drags between groups may move things here.
  function holdGroups(event) {
    const header = event.target.closest?.(".dv-tabs-and-actions-container");
    if (event.shiftKey || (header && !event.target.closest(".dv-tab, button"))) event.preventDefault();
  }

  return { areas, chains, sashes, dividers, corners, sashKey, isHeld, startCorner, held, tearing, hovered, empties, compose, restore, text, resized, groupRemoved, willDrop, dropInto, startSash, partSash, freePlace, openIn, holdGroups, toggle, splitEmpty, poppedOut, adoptStrays };
}
