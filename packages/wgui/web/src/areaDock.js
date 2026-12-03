// Puts the groups of Dockview where the areas say: every group floats at the exact rectangle of its area.
import { computed, ref, shallowRef } from "vue";
import { getPanelData } from "dockview-vue";
import { drag, edgeGrab, fitAreas, grabAt, linesOf, panelsOf, removeArea, snap, splitArea, tearsOf, withEmpties } from "./areas.js";
import { areaSides, inferAreaLinks, sideOf, sideSource, updateAreaLinks } from "./areaLinks.js";
import { isHole } from "./dockGrid.js";
import { pinContent, tween, unpinContent } from "./motion.js";
import { PanelMinimum } from "./registry.js";

const GapMinimum = 40;
const CompactFactor = 1.5;
const StripVariable = "--dv-tabs-and-actions-container-height";
const sides = { left: "left", right: "right", top: "top", bottom: "bottom", above: "top", below: "bottom" };
const rectOf = ({ x, y, w, h }) => ({ left: x, top: y, width: w, height: h });

export function createAreaDock({ dock, stage, nameOf, acceptsGroup, placeGroup, createGroup, styles, restyle, createPanel, onChange, onGaps, snapReach }) {
  const areas = shallowRef([]);
  const rigid = (area, axis) => area.collapsed?.axis === axis;
  let size = { width: 0, height: 0 };
  // With Ctrl held a handle is what tears off: the panels at that point, so the one that will go shows on hover.
  const tearing = ref(false);
  const held = ref(null);
  const sashKey = (sash) => `${sash.axis}|${sash.pos}|${sash.start}|${sash.end}|${sash.edges.map(({ id, trailing }) => `${id}:${trailing}`).join(",")}`;
  // Torn pieces overlap: the held one is the shortest under the cursor, the one that was grabbed.
  const holds = (sash) => held.value?.axis === sash.axis && held.value.pos === sash.pos && held.value.at >= sash.start && held.value.at <= sash.end;
  const isHeld = (sash) => holds(sash) && !sashes.value.some((other) => other !== sash && holds(other) && other.end - other.start < sash.end - sash.start);
  const byId = computed(() => new Map(areas.value.map((area) => [area.id, area])));
  const source = (edge, axis) => sideSource(byId.value.get(edge.id), axis, edge.trailing);
  const lines = computed(() => linesOf(areas.value, size, { rigid, source }));
  const sashes = computed(() => (tearing.value ? tearsOf(areas.value, size, { rigid }) : lines.value));
  // The drawn borders of the panels: a group's own outline would lie under the neighbour that floats above it.
  const dividers = computed(() => linesOf(areas.value, size));
  // Where two lines meet both can be dragged at once.
  const corners = computed(() => {
    const across = lines.value.filter((line) => line.axis === "x");
    const along = lines.value.filter((line) => line.axis === "y");
    const found = new Map();
    for (const x of across) {
      for (const y of along) {
        if (y.pos >= x.start && y.pos <= x.end && x.pos >= y.start && x.pos <= y.end) found.set(`${x.pos},${y.pos}`, { x, y });
      }
    }
    return [...found.values()];
  });
  const empties = computed(() => areas.value.filter((area) => area.group === null));
  let nextArea = 1;
  let busy = false;
  const newId = () => `area-${nextArea++}`;
  const minimum = (area, axis) => (area.group === null ? 0 : axis === "x" ? PanelMinimum.width : PanelMinimum.height);
  // Only panels are kept; the empty places are what they leave free.
  const settle = (next) => withEmpties(next, size, newId);
  const named = (next) => next.map((area) => area.group === null ? area : { ...area, name: nameOf(area.group) ?? area.group });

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
    const floating = placeGroup ? [] : dock().component.floatingGroups;
    for (const area of areas.value) {
      if (area.group === null) continue;
      if (placeGroup) {
        placeGroup(area);
        continue;
      }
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
    areas.value = settle(updateAreaLinks(areas.value, named(next)));
    place();
    remember();
    onChange();
  }

  // Everything that keeps an area moves there together with the rest of the frame.
  function transition(next, done) {
    next = settle(updateAreaLinks(areas.value, named(next)));
    const from = new Map(areas.value.map((area) => [area.id, area]));
    const between = (a, b, eased) => Math.round(a + (b - a) * eased);
    busy = true;
    tween(stage().ownerDocument.defaultView, (eased) => {
      areas.value = next.map((area) => {
        const start = from.get(area.id);
        if (!start) return area;
        const x = between(start.x, area.x, eased);
        const y = between(start.y, area.y, eased);
        const right = between(start.x + start.w, area.x + area.w, eased);
        const bottom = between(start.y + start.h, area.y + area.h, eased);
        return { ...area, x, y, w: right - x, h: bottom - y };
      });
      place();
    }, () => {
      areas.value = next;
      busy = false;
      done?.();
      finishGeometry();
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

  // Dockview already owns the views. Adopt their new rectangles without reopening the panels.
  function adopt(rectangles, inferLinks = false) {
    size = stageSize();
    const previous = new Map(panelsOf(areas.value).map((area) => [area.group, area.id]));
    const placed = named(rectangles.map(({ id, x, y, w, h, collapsed, links }) => {
      if (collapsed?.axis) dock().getGroup(id)?.element.classList.add("collapsed");
      return { id: previous.get(id) ?? newId(), group: id, x, y, w, h, links, collapsed: collapsed?.axis ? collapsed : undefined };
    }));
    areas.value = settle(inferLinks ? inferAreaLinks(placed, size) : updateAreaLinks(placed, placed, false));
    place();
    remember();
  }

  function geometry() {
    const { width, height } = size;
    if (!width || !height) return [];
    return panelsOf(areas.value).map((area) => {
      const { left, top, right, bottom } = areaSides(area);
      return { id: area.group, left: left / width, top: top / height, right: right / width, bottom: bottom / height,
        links: area.links, collapsed: area.collapsed };
    });
  }

  function fitToStage() {
    const next = stageSize();
    if (!areas.value.length || !basis || busy || held.value || !next.width || !next.height) return false;
    if (next.width === size.width && next.height === size.height) return false;
    size = next;
    areas.value = settle(updateAreaLinks(basis.areas, fitAreas(basis.areas, basis.size, next, minimum, rigid, source), false));
    return true;
  }

  function placeAfterResize() {
    const view = stage()?.ownerDocument.defaultView;
    if (!view) return;
    place();
    // Dockview can reposition its floating groups after this observer.
    view.requestAnimationFrame(() => { if (stage()) place(); });
  }

  function resized() {
    if (!stage()) return;
    const changed = fitToStage();
    placeAfterResize();
    if (changed) onChange();
  }

  function finishGeometry() {
    remember();
    if (fitToStage()) placeAfterResize();
    else place();
    onChange();
  }

  // The panels around that cover one side exactly take the place; otherwise it is left free.
  function vacate(id) {
    const panels = panelsOf(areas.value);
    return removeArea(panels, id) ?? panels.filter((panel) => panel.id !== id);
  }

  function groupRemoved(group) {
    const area = areas.value.find((candidate) => candidate.group === group.id);
    if (area) commit(vacate(area.id));
  }

  // Groups that came back from their own windows land wherever Dockview put them; each gets an area.
  function adoptStrays() {
    for (const group of dock().groups) {
      const { type } = group.api.location;
      if (!(acceptsGroup?.(group) ?? type !== "popout") || !group.panels.length || isHole(group.panels[0].id) || areas.value.some((area) => area.group === group.id)) continue;
      let home = empties.value[0];
      if (!home) {
        const largest = [...areas.value].sort((a, b) => b.w * b.h - a.w * a.h)[0];
        const created = { id: newId(), group: null };
        areas.value = splitArea(areas.value, largest.id, largest.w >= largest.h ? "right" : "bottom", Math.floor((largest.w >= largest.h ? largest.w : largest.h) / 2), created);
        home = areas.value.find((area) => area.id === created.id);
      }
      if (!placeGroup && type !== "floating") dock().addFloatingGroup(group, { position: rectOf(home) });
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
    for (const trailing of [trailingFirst, !trailingFirst]) if (edgeGrab(areas.value, size, area.id, axis, trailing, source)) return trailing;
    return null;
  }

  // An area folds into the strip of its tabs by moving one of its edges; the panels it faces there follow.
  // `forced` is the edge a dragged sash has already pressed; the tabs then move across that direction if they have to.
  function collapse(area, expanded, forced) {
    const group = dock().getGroup(area.group);
    const style = styles()[group.id] ?? { tabs: "standard", edge: "top" };
    if (style.tabs === "none" || area.collapsed || busy) return false;
    const sideways = style.edge === "left" || style.edge === "right";
    let axis = forced?.axis ?? (sideways ? "x" : "y");
    let trailing = forced ? (edgeGrab(areas.value, size, area.id, axis, forced.trailing, source) ? forced.trailing : null) : foldEdge(area, axis, style.edge);
    if (trailing === null && forced) return false;
    if (trailing === null) {
      axis = sideways ? "y" : "x";
      trailing = foldEdge(area, axis, style.edge);
      if (trailing === null) return false;
    }
    let before;
    if ((axis === "x") !== sideways) {
      before = style;
      if (axis === "x") restyle(group, "icons", trailing ? "left" : "right");
      else restyle(group, style.tabs, trailing ? "top" : "bottom");
    }
    const strip = Math.round(stripOf(group));
    const extent = axis === "x" ? area.w : area.h;
    const shrinkOnly = (candidate, along) => (candidate.id === area.id ? strip : minimum(candidate, along));
    const delta = trailing ? strip - extent : extent - strip;
    const grab = edgeGrab(areas.value, size, area.id, axis, trailing, source);
    const moved = drag(areas.value, grab, delta, shrinkOnly, { size, rigid, push: false });
    if (!delta || moved.applied !== delta) {
      if (before) restyle(group, before.tabs, before.edge);
      return false;
    }
    pin(group, axis, extent - strip, trailing, strip);
    const next = moved.panels.map((candidate) => (candidate.id === area.id ? { ...candidate, collapsed: { axis, size: expanded ?? extent, trailing, before } } : candidate));
    transition(next, () => {
      group.element.classList.add("collapsed");
      unpinContent(group);
    });
    return true;
  }

  function expand(area) {
    if (busy) return;
    const group = dock().getGroup(area.group);
    const { axis, size: open, trailing, before } = area.collapsed;
    const current = axis === "x" ? area.w : area.h;
    const grab = edgeGrab(areas.value, size, area.id, axis, trailing, source);
    if (!grab) return;
    const unfolded = areas.value.map((candidate) => (candidate.id === area.id ? { ...candidate, collapsed: undefined } : candidate));
    const moved = drag(unfolded, grab, trailing ? open - current : current - open, minimum, { size, rigid, push: false });
    const actual = moved.panels.find((candidate) => candidate.id === area.id);
    if (!moved.applied || (axis === "x" ? actual.w : actual.h) < minimum(area, axis)) return;
    const strip = stripOf(group);
    group.element.classList.remove("collapsed");
    pin(group, axis, open - strip, trailing, strip);
    const next = moved.panels.map((candidate) => {
      if (candidate.id !== area.id) return candidate;
      const { collapsed, ...rest } = candidate;
      return rest;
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
    const source = group && !panel && areas.value.find((candidate) => candidate.group === group.id);
    if (source) {
      commit([...vacate(source.id), { ...area, group: group.id }]);
      return;
    }
    if (createGroup) {
      const created = createGroup();
      setGroup(area.id, created.id);
      (panel ?? group).api.moveTo({ group: created, position: "center" });
    } else {
      const first = panel ?? group.panels[0];
      dock().addFloatingGroup(panel ?? group, { position: rectOf(area) });
      const destination = areas.value.find((entry) => entry.id === area.id) ??
        empties.value.find((entry) => entry.x <= area.x && entry.y <= area.y && entry.x + entry.w >= area.x + area.w && entry.y + entry.h >= area.y + area.h);
      if (destination) commit([...panelsOf(areas.value), { ...area, group: first.group.id }]);
      else adoptStrays();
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
    if (!panel && !group) return;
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

  function snapOnRelease(base, grab, moved, reach, options, from) {
    if (!reach) return moved;
    const { size } = options;
    const extent = grab.axis === "x" ? size.width : size.height;
    const min = grab.pos + drag(base, grab, -extent, minimum, options).applied;
    const max = grab.pos + drag(base, grab, extent, minimum, options).applied;
    const off = snap(moved.panels, grab, moved.applied, reach, { size, min, max, from });
    return off ? drag(base, grab, moved.applied + off, minimum, options) : moved;
  }

  // A plain drag moves the glued edges of a line, Ctrl only the panels at the cursor, Shift the line through its crosses.
  // What moves is taken at the press; every step starts again from the layout of the press, in either direction.
  function startSash(sash, event) {
    if (busy || held.value || event.button !== 0) return;
    event.preventDefault();
    const { axis } = sash;
    const client = axis === "x" ? "clientX" : "clientY";
    const box = stage().getBoundingClientRect();
    const offset = axis === "x" ? box.left : box.top;
    const at = axis === "x" ? event.clientY - box.top : event.clientX - box.left;
    const mode = event.ctrlKey ? "tear" : event.shiftKey ? "through" : "line";
    const grab = grabAt(areas.value, size, axis, sash.pos, at, mode, rigid, source) ?? sash;
    const base = areas.value;
    const options = { size, rigid, push: false };
    const reach = snapReach();
    const origin = event[client];
    let delta = 0;
    let moved = null;
    let folded = null;
    held.value = { axis, pos: grab.pos, at };
    const finish = (released) => {
      held.value = null;
      // A facing edge joins on release; a torn piece does not go back to its starting line.
      if (released && moved && !folded) {
        moved = snapOnRelease(base, grab, moved, reach, options, mode === "tear" ? grab.pos : undefined);
        const pressed = mode !== "tear" && !moved.applied && delta
          ? grab.edges.filter(({ trailing }) => trailing === (delta > 0)).map(({ id, trailing }) =>
              `${byId.value.get(id).name}.${sideOf(axis, trailing)}`)
          : [];
        areas.value = settle(updateAreaLinks(base, moved.panels, true, pressed));
      }
      if (!released && !folded) areas.value = base;
      finishGeometry();
    };
    function move(event) {
      if (folded) {
        const here = event[client] - offset;
        const back = folded.forward ? here < folded.limit : here > folded.limit;
        const area = areas.value.find((candidate) => candidate.id === folded.id);
        if (back && area?.collapsed && !busy) {
          expand(area);
          end(true);
        }
        return;
      }
      // Whole pixels: with a fractional display scale the pointer is not, and borders have to meet exactly.
      delta = Math.round(event[client] - origin);
      moved = drag(base, grab, delta, minimum, options);
      areas.value = settle(moved.panels);
      held.value = { axis, pos: grab.pos + moved.applied, at };
      place();
      // Pressed on past half its minimum, a panel folds into the strip of its tabs.
      const pressed = Math.abs(delta) - Math.abs(moved.applied);
      const full = moved.blocker;
      if (!full || pressed <= minimum(full, axis) / 2) return;
      const extent = axis === "x" ? "w" : "h";
      const start = axis === "x" ? full.x : full.y;
      const floor = axis === "x" ? PanelMinimum.width : PanelMinimum.height;
      const before = base.find((area) => area.id === full.id);
      const limit = delta > 0 ? start + full[extent] - minimum(full, axis) : start + minimum(full, axis);
      const area = areas.value.find((candidate) => candidate.id === full.id);
      if (collapse(area, Math.min(before[extent], Math.round(floor * CompactFactor)), { axis, trailing: delta < 0 })) folded = { id: full.id, limit, forward: delta > 0 };
    }
    const end = followDivider(event, move, finish);
  }

  // A corner moves the two lines that meet there; each stops at its own walls.
  function startCorner({ x, y }, event) {
    if (busy || held.value || event.button !== 0) return;
    event.preventDefault();
    const base = areas.value;
    const options = { size, rigid, push: false };
    const reach = snapReach();
    const originX = event.clientX;
    const originY = event.clientY;
    let deltaX = 0;
    let deltaY = 0;
    held.value = { axis: "corner", pos: 0, at: 0 };
    function cornerPanels(release) {
      const along = (panels, grab, delta) => {
        const moved = drag(panels, grab, delta, minimum, options);
        return (release ? snapOnRelease(panels, grab, moved, reach, options) : moved).panels;
      };
      return along(along(base, x, deltaX), y, deltaY);
    }
    const finish = (released) => {
      held.value = null;
      if (released && (deltaX || deltaY)) areas.value = settle(updateAreaLinks(base, cornerPanels(true)));
      else if (!released) areas.value = base;
      finishGeometry();
    };
    function move(event) {
      deltaX = Math.round(event.clientX - originX);
      deltaY = Math.round(event.clientY - originY);
      areas.value = settle(cornerPanels(false));
      place();
    }
    followDivider(event, move, finish);
  }

  function followDivider(event, move, finish) {
    const { pointerId } = event;
    const view = stage().ownerDocument.defaultView;
    const end = (released) => {
      view.removeEventListener("pointermove", update, true);
      view.removeEventListener("pointerup", release, true);
      view.removeEventListener("pointercancel", cancel, true);
      view.removeEventListener("blur", cancel);
      finish(released);
    };
    const update = (event) => {
      if (event.pointerId !== pointerId) return;
      if (event.buttons) move(event);
      else end(true);
    };
    const release = (event) => { if (event.pointerId === pointerId) end(true); };
    const cancel = (event) => { if (event.type === "blur" || event.pointerId === pointerId) end(false); };
    view.addEventListener("pointermove", update, true);
    view.addEventListener("pointerup", release, true);
    view.addEventListener("pointercancel", cancel, true);
    view.addEventListener("blur", cancel);
    return end;
  }

  // The roomiest empty place that can hold a panel.
  function freePlace() {
    const fits = empties.value.filter((area) => area.w >= PanelMinimum.width && area.h >= PanelMinimum.height);
    return [...fits].sort((a, b) => b.w * b.h - a.w * a.h)[0] ?? null;
  }

  function openIn(empty, kind) {
    const placement = createGroup ? { position: { referenceGroup: createGroup() } } : { floating: { position: rectOf(empty) } };
    const panel = createPanel(kind, placement);
    setGroup(empty.id, panel.group.id);
    return panel;
  }

  // The header of a floating group would carry the group around; only tabs and drags between groups may move things here.
  function holdGroups(event) {
    const header = event.target.closest?.(".dv-tabs-and-actions-container");
    if (event.shiftKey || (header && !event.target.closest(".dv-tab, button"))) event.preventDefault();
  }

  return { areas, sashes, dividers, corners, sashKey, isHeld, startCorner, held, tearing, hovered, empties, adopt, geometry, resized, groupRemoved, willDrop, dropInto, startSash, freePlace, openIn, holdGroups, toggle, splitEmpty, poppedOut, adoptStrays };
}
