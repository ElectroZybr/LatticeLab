// Puts the groups of Dockview where the areas say: every group floats at the exact rectangle of its area.
import { computed, ref, shallowRef } from "vue";
import { getPanelData } from "dockview-vue";
import { drag, fitAreas, grabAt, linesOf, panelsOf, removeArea, snap, splitArea, tearsOf, withEmpties } from "./areas.js";
import { areaSides, inferAreaLinks, sideOf, sideSource, updateAreaLinks } from "./areaLinks.js";
import { isHole } from "./dockGrid.js";
import { cssLength } from "./cssLength.js";
import { tween } from "./motion.js";
import { PanelMinimum } from "./registry.js";

const GapMinimum = 40;
const StripVariable = "--dv-tabs-and-actions-container-height";
const sides = { left: "left", right: "right", top: "top", bottom: "bottom", above: "top", below: "bottom" };
const rectOf = ({ x, y, w, h }) => ({ left: x, top: y, width: w, height: h });

export function createAreaDock({ dock, stage, nameOf, acceptsGroup, placeGroup, createGroup, styles, restyle, createPanel, onChange, onGaps, snapReach, requestFold }) {
  const areas = shallowRef([]);
  const animatedAreas = shallowRef(null);
  const visibleAreas = computed(() => animatedAreas.value ?? areas.value);
  const rigid = (area, axis) => area.collapsed?.axis === axis;
  let size = { width: 0, height: 0 };
  // With Ctrl held a handle is what tears off: the panels at that point, so the one that will go shows on hover.
  const tearing = ref(false);
  const held = ref(null);
  const sashKey = (sash) => `${sash.axis}|${sash.edges.map(({ id, trailing }) => `${id}:${trailing}`).join(",")}`;
  // Torn pieces overlap: the held one is the shortest under the cursor, the one that was grabbed.
  const holds = (sash) => held.value?.axis === sash.axis && held.value.pos === sash.pos && held.value.at >= sash.start && held.value.at <= sash.end;
  const isHeld = (sash) => holds(sash) && !sashes.value.some((other) => other !== sash && holds(other) && other.end - other.start < sash.end - sash.start);
  const byId = computed(() => new Map(areas.value.map((area) => [area.id, area])));
  const source = (edge, axis) => sideSource(byId.value.get(edge.id), axis, edge.trailing);
  const lines = computed(() => linesOf(visibleAreas.value, size, { rigid, source }));
  const sashes = computed(() => (tearing.value ? tearsOf(visibleAreas.value, size, { rigid }) : lines.value));
  // The drawn borders of the panels: a group's own outline would lie under the neighbour that floats above it.
  const dividers = computed(() => linesOf(visibleAreas.value, size));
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
  const empties = computed(() => visibleAreas.value.filter((area) => area.group === null));
  let nextArea = 1;
  let busy = false;
  let stopAnimation;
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
      const area = visibleAreas.value.find((candidate) => candidate.group === entry.group.id);
      layout(area?.w ?? width, area?.h ?? height);
    };
  }

  const placed = new WeakMap();

  function applyOverlayBounds(entry, area, prev, force) {
    const overlay = entry.overlay;
    if (!overlay?.element) {
      entry.position(rectOf(area));
      return;
    }
    const { style } = overlay.element;
    if (force || !prev) {
      style.right = "auto";
      style.bottom = "auto";
      overlay.horiziontalAlignment = "left";
      overlay.verticalAlignment = "top";
    }
    if (force || !prev || prev.x !== area.x) style.left = `${area.x}px`;
    if (force || !prev || prev.y !== area.y) style.top = `${area.y}px`;
    if (force || !prev || prev.w !== area.w) style.width = `${area.w}px`;
    if (force || !prev || prev.h !== area.h) style.height = `${area.h}px`;
  }

  function place(force = false) {
    const current = visibleAreas.value;
    if (placeGroup) {
      for (const area of current) {
        if (area.group !== null) placeGroup(area);
      }
      onGaps(empties.value.length);
      return;
    }
    const byGroup = new Map(dock().component.floatingGroups.map((entry) => [entry.group.id, entry]));
    const toLayout = [];
    for (const area of current) {
      if (area.group === null) continue;
      const entry = byGroup.get(area.group);
      if (!entry) continue;
      followModel(entry);
      const prev = placed.get(entry);
      if (!force && prev && prev.x === area.x && prev.y === area.y && prev.w === area.w && prev.h === area.h) continue;
      applyOverlayBounds(entry, area, prev, force);
      const resized = force || !prev || prev.w !== area.w || prev.h !== area.h;
      placed.set(entry, { x: area.x, y: area.y, w: area.w, h: area.h });
      if (resized) toLayout.push([entry, area.w, area.h]);
    }
    for (const [entry, w, h] of toLayout) entry.gridview.layout(w, h);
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

  // Draw intermediate bounds separately. Geometry and saved links come from the completed layout.
  function animatePlacement(from, done) {
    const view = stage().ownerDocument.defaultView;
    const previous = new Map(from.map((area) => [area.id, area]));
    const between = (a, b, eased) => Math.round(a + (b - a) * eased);
    const finish = () => {
      stopAnimation = undefined;
      animatedAreas.value = null;
      done?.();
      place();
    };
    animatedAreas.value = from;
    place();
    const cancel = tween(view, (eased) => {
      animatedAreas.value = settle(panelsOf(areas.value).map((area) => {
        const start = previous.get(area.id);
        if (!start) return area;
        const x = between(start.x, area.x, eased);
        const y = between(start.y, area.y, eased);
        const right = between(start.x + start.w, area.x + area.w, eased);
        const bottom = between(start.y + start.h, area.y + area.h, eased);
        return { ...area, x, y, w: right - x, h: bottom - y };
      }));
      place();
    }, finish);
    stopAnimation = () => {
      cancel();
      finish();
    };
  }

  function transition(next) {
    const from = visibleAreas.value;
    stopAnimation?.();
    areas.value = settle(updateAreaLinks(areas.value, named(next)));
    busy = true;
    animatePlacement(from, () => {
      busy = false;
      finishGeometry();
    });
  }

  function animateFold(from, groups) {
    stopAnimation?.();
    for (const group of groups) group.element.classList.add("sliding");
    animatePlacement(from, () => {
      for (const group of groups) group.element.classList.remove("sliding");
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
  function adopt(rectangles, inferLinks = false, animateFolds = false) {
    if (!animateFolds) stopAnimation?.();
    const from = visibleAreas.value;
    size = stageSize();
    const previous = new Map(panelsOf(areas.value).map((area) => [area.group, area]));
    const changed = [];
    const placed = named(rectangles.map(({ id, x, y, w, h, collapsed, links, tabs, edge = styles()[id]?.edge }) => {
      const group = dock()?.getGroup?.(id);
      const style = styles()[id];
      if (animateFolds && group && (style?.tabs !== tabs || style?.edge !== edge)) restyle?.(group, tabs, edge);
      let fold = collapsed?.axis ? collapsed : undefined;
      if (!fold && (collapsed?.letter === "h" || collapsed?.letter === "v")) {
        const axis = collapsed.letter === "h" ? "x" : "y";
        const from = axis === "x" ? x : y;
        const to = axis === "x" ? x + w : y + h;
        const extent = axis === "x" ? size.width : size.height;
        const trailing = from === 0 || (to !== extent && (edge === "left" || edge === "top"));
        fold = { axis, size: collapsed.size, trailing, before: collapsed.before };
      }
      const old = previous.get(id);
      if (animateFolds && group && old && Boolean(old.collapsed) !== Boolean(fold)) changed.push(group);
      group?.element.classList.toggle("collapsed", Boolean(fold));
      return { id: old?.id ?? newId(), group: id, x, y, w, h, links, collapsed: fold };
    }));
    areas.value = settle(inferLinks ? inferAreaLinks(placed, size) : updateAreaLinks(placed, placed, false));
    remember();
    if (changed.length) animateFold(from, changed);
    else place(true);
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
    if (!basis || busy || held.value || !next.width || !next.height) return false;
    if (next.width === size.width && next.height === size.height) return false;
    size = next;
    areas.value = settle(updateAreaLinks(basis.areas, fitAreas(basis.areas, basis.size, next, minimum, rigid, source), false));
    return true;
  }

  function placeAfterResize() {
    const view = stage()?.ownerDocument.defaultView;
    if (!view) return;
    place(true);
    // Dockview can reposition its floating groups after this observer.
    view.requestAnimationFrame(() => { if (stage()) place(true); });
  }

  function resized() {
    if (!stage()) return;
    const changed = fitToStage();
    placeAfterResize();
    if (changed) onChange();
  }

  function finishGeometry(saveOptions) {
    remember();
    if (fitToStage()) placeAfterResize();
    else place(true);
    onChange(saveOptions);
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

  const stripOf = (group) => cssLength(group.element, StripVariable);
  const areaOf = (group) => areas.value.find((candidate) => candidate.group === group.id);

  function foldMetrics(window) {
    const strips = {};
    for (const area of panelsOf(areas.value)) {
      const group = dock().getGroup(area.group);
      const style = styles()[area.group];
      if (!group?.element.parentElement || !style) continue;
      const current = Math.round(stripOf(group));
      let sideways = current;
      if (style.edge !== "left" && style.edge !== "right" && style.tabs !== "icons") {
        const probe = group.element.ownerDocument.createElement(group.element.localName);
        probe.className = group.element.className;
        probe.classList.remove("tabs-" + style.tabs, "tabs-edge-" + style.edge, "collapsed");
        probe.classList.add("tabs-icons", "tabs-edge-left");
        probe.style.cssText = "position:absolute;visibility:hidden;pointer-events:none;border:0;padding:0;margin:0;width:0;height:0;";
        group.element.parentElement.append(probe);
        sideways = Math.round(cssLength(probe, StripVariable));
        probe.remove();
      }
      if (Number.isFinite(current) && Number.isFinite(sideways)) strips[area.name] = [sideways, current];
    }
    return { window, extent: [size.width, size.height], minimum: [PanelMinimum.width, PanelMinimum.height], strips };
  }

  async function toggle(group, wasSelected) {
    const area = areaOf(group);
    if (!area || busy || held.value || !requestFold) return;
    if (!area.collapsed && !wasSelected) return;
    const style = styles()[group.id] ?? { tabs: "standard", edge: "top" };
    if (!area.collapsed && style.tabs === "none") return;
    busy = true;
    try {
      if (area.collapsed) {
        const { axis, trailing } = area.collapsed;
        await requestFold("toggleFold", { group: area.name, side: sideOf(axis, trailing) });
        return;
      }
      const sideways = style.edge === "left" || style.edge === "right";
      const preferred = style.edge === "left" || style.edge === "top";
      for (const axis of sideways ? ["x", "y"] : ["y", "x"]) {
        for (const trailing of [preferred, !preferred]) {
          if (await requestFold("toggleFold", { group: area.name, side: sideOf(axis, trailing) })) return;
        }
      }
    } finally {
      busy = false;
    }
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

  // Ask the layout for the transitions of a held line. Its membership may change with the direction of a tear.
  function boundaryMotion(base, grab, options, reach, refresh, from) {
    const { axis } = grab;
    const extent = axis === "x" ? options.size.width : options.size.height;
    const byName = new Map(base.map((area) => [area.name, area]));
    const byArea = new Map(base.map((area) => [area.id, area.name]));
    let plans;
    const active = (increasing) => grab.edges
      .filter(({ trailing }) => !grab.part || trailing !== increasing)
      .map(({ id, trailing }) => byArea.get(id) + "." + sideOf(axis, trailing));
    const first = grab.edges[0];
    const ready = requestFold?.("foldBoundary", {
      group: byArea.get(first.id), side: sideOf(axis, first.trailing), start: grab.pos / extent, preview: true,
      edges: { increasing: active(true), decreasing: active(false) },
    }).then((result) => {
      plans = result;
      refresh();
    });

    function project(panels, delta, release) {
      const moved = drag(panels, grab, delta, minimum, options);
      const plan = plans?.[delta > 0 ? "increasing" : "decreasing"];
      const requested = (grab.pos + delta) / extent;
      if (plan && Math.sign(delta) * (requested - plan.threshold) > 1e-9) {
        const folds = plan.groups.map((entry) => ({ ...entry, id: byName.get(entry.group)?.id }));
        const toFold = new Map(folds.map((entry) => [entry.id, entry.collapsed]));
        if (folds.every(({ id }) => id && panels.some((area) => area.id === id && !area.collapsed))) {
          const target = Math.round(plan.position * extent) - grab.pos;
          const compactMinimum = (panel, along) => {
            if (!toFold.has(panel.id)) return minimum(panel, along);
            const width = axis === "x" ? panel.w : panel.h;
            return width - Math.abs(target);
          };
          const compact = drag(panels, grab, target, compactMinimum, options);
          if (compact.applied === target)
            return {
              ...compact, folds,
              panels: compact.panels.map((panel) => toFold.has(panel.id) ? { ...panel, collapsed: toFold.get(panel.id) } : panel),
            };
        }
      }
      return { ...(release && delta ? snapOnRelease(panels, grab, moved, reach, options, from) : moved), folds: [] };
    }
    const contacts = (delta) => delta && from === undefined ? active(delta > 0) : [];
    return { ready, project, contacts };
  }

  function foldPreview(base) {
    const views = new Map(base.filter(({ group }) => group !== null).map(({ id, group }) => [id, group]));
    const shown = new Map();
    return (folds) => {
      const next = new Map(folds.map((fold) => [fold.id, fold]));
      const changed = new Set();
      for (const [id, { view, style, plan }] of shown) {
        const fold = next.get(id);
        if (fold && fold.tabs === plan.tabs && fold.edge === plan.edge) {
          next.delete(id);
          continue;
        }
        if (style) restyle?.(view, style.tabs, style.edge);
        view.element.classList.remove("collapsed");
        changed.add(view);
        shown.delete(id);
      }
      for (const [id, plan] of next) {
        const view = dock().getGroup(views.get(id));
        if (!view) continue;
        shown.set(id, { view, style: styles()[view.id], plan });
        restyle?.(view, plan.tabs, plan.edge);
        view.element.classList.add("collapsed");
        changed.add(view);
      }
      return [...changed];
    };
  }

  // A plain drag moves the glued line, Ctrl takes its sides at the cursor, Shift takes the line through crosses.
  // Every projection starts at the geometry of the press.
  function startSash(sash, event) {
    if (busy || held.value || stopAnimation || event.button !== 0) return;
    event.preventDefault();
    const { axis } = sash;
    const client = axis === "x" ? "clientX" : "clientY";
    const box = stage().getBoundingClientRect();
    const at = axis === "x" ? event.clientY - box.top : event.clientX - box.left;
    const mode = event.ctrlKey ? "tear" : event.shiftKey ? "through" : "line";
    const grab = grabAt(areas.value, size, axis, sash.pos, at, mode, rigid, source) ?? sash;
    const base = areas.value;
    const options = { size, rigid, push: false };
    const origin = event[client];
    let delta = 0;
    let finished = false;
    const showFolds = foldPreview(base);
    held.value = { axis, pos: grab.pos, at };
    const motion = boundaryMotion(base, grab, options, snapReach(), () => {
      if (!finished && delta) preview();
    }, mode === "tear" ? grab.pos : undefined);

    function preview() {
      const from = visibleAreas.value;
      const moved = motion.project(base, delta, false);
      const changed = showFolds(moved.folds);
      areas.value = settle(moved.panels);
      held.value = { axis, pos: grab.pos + moved.applied, at };
      if (changed.length) animateFold(from, changed);
      else place();
    }

    async function finish(released) {
      finished = true;
      if (released && delta) await motion.ready;
      const from = visibleAreas.value;
      let changed;
      if (released && delta) {
        const moved = motion.project(base, delta, true);
        changed = showFolds(moved.folds);
        areas.value = settle(updateAreaLinks(base, moved.panels, true, motion.contacts(delta)));
      } else {
        changed = showFolds([]);
        areas.value = base;
      }
      held.value = null;
      if (changed.length) animateFold(from, changed);
      finishGeometry({ immediate: released && delta !== 0 });
    }

    followDivider(event, (event) => {
      delta = Math.round(event[client] - origin);
      preview();
    }, finish);
  }

  // A corner projects the same motion along each axis, checking the second against the first's geometry.
  function startCorner({ x, y }, event) {
    if (busy || held.value || stopAnimation || event.button !== 0) return;
    event.preventDefault();
    const base = areas.value;
    const options = { size, rigid, push: false };
    const reach = snapReach();
    const originX = event.clientX;
    const originY = event.clientY;
    let deltaX = 0;
    let deltaY = 0;
    let finished = false;
    const showFolds = foldPreview(base);
    held.value = { axis: "corner", pos: 0, at: 0 };
    const refresh = () => { if (!finished && (deltaX || deltaY)) preview(); };
    const horizontal = boundaryMotion(base, x, options, reach, refresh);
    const vertical = boundaryMotion(base, y, options, reach, refresh);

    function project(released) {
      const first = horizontal.project(base, deltaX, released);
      const second = vertical.project(first.panels, deltaY, released);
      return { panels: second.panels, folds: [...first.folds, ...second.folds] };
    }

    function preview() {
      const from = visibleAreas.value;
      const moved = project(false);
      const changed = showFolds(moved.folds);
      areas.value = settle(moved.panels);
      if (changed.length) animateFold(from, changed);
      else place();
    }

    async function finish(released) {
      finished = true;
      if (released && (deltaX || deltaY)) await Promise.all([horizontal.ready, vertical.ready]);
      const from = visibleAreas.value;
      let changed;
      if (released && (deltaX || deltaY)) {
        const contacts = [...horizontal.contacts(deltaX), ...vertical.contacts(deltaY)];
        const moved = project(true);
        changed = showFolds(moved.folds);
        areas.value = settle(updateAreaLinks(base, moved.panels, true, contacts));
      } else {
        changed = showFolds([]);
        areas.value = base;
      }
      held.value = null;
      if (changed.length) animateFold(from, changed);
      finishGeometry({ immediate: released && (deltaX !== 0 || deltaY !== 0) });
    }

    followDivider(event, (event) => {
      deltaX = Math.round(event.clientX - originX);
      deltaY = Math.round(event.clientY - originY);
      preview();
    }, finish);
  }

  function followDivider(event, move, finish) {
    const { pointerId } = event;
    const view = stage().ownerDocument.defaultView;
    let frame = 0;
    let latestEvent = null;
    const flush = () => {
      frame = 0;
      const ev = latestEvent;
      latestEvent = null;
      if (ev) move(ev);
    };
    const end = (released) => {
      if (frame) {
        view.cancelAnimationFrame(frame);
        frame = 0;
      }
      if (released && latestEvent) {
        const ev = latestEvent;
        latestEvent = null;
        move(ev);
      } else {
        latestEvent = null;
      }
      view.removeEventListener("pointermove", update, true);
      view.removeEventListener("pointerup", release, true);
      view.removeEventListener("pointercancel", cancel, true);
      view.removeEventListener("blur", cancel);
      finish(released);
    };
    const update = (event) => {
      if (event.pointerId !== pointerId) return;
      if (!event.buttons) {
        end(true);
        return;
      }
      latestEvent = event;
      if (!frame) frame = view.requestAnimationFrame(flush);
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

  return { areas, visibleAreas, sashes, dividers, corners, sashKey, isHeld, startCorner, held, tearing, hovered, empties, adopt, geometry, foldMetrics, resized, groupRemoved, willDrop, dropInto, startSash, freePlace, openIn, holdGroups, toggle, splitEmpty, poppedOut, adoptStrays };
}
