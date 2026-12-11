// A window as panels; what they leave free are empty places, rebuilt from them after every change (`withEmpties`).
// An area is { id, x, y, w, h, group }: a panel shows `group`, an empty place has none (null). Empty places have no
// edges, no minimum and no memory: only panels move, push and stop. `minimum(panel, axis)` is a panel's smallest size.

export type Axis = "x" | "y";
export type Side = "left" | "right" | "top" | "bottom";
export type TabEdge = Side;
export type DragMode = "line" | "through" | "tear";

export interface Size {
  width: number;
  height: number;
}

export interface CollapseState {
  axis?: Axis;
  letter?: "h" | "v";
  size?: number;
  trailing?: boolean;
  before?: { tabs?: string; edge?: TabEdge };
}

export interface Area {
  id: string;
  group: string | null;
  name?: string;
  x: number;
  y: number;
  w: number;
  h: number;
  links?: Partial<Record<Side, string>>;
  collapsed?: CollapseState;
  tabs?: string;
  edge?: TabEdge;
}

export interface BoundarySpan {
  trailing: boolean;
  start: number;
  end: number;
}

export interface GrabEdge {
  id: string;
  trailing: boolean;
}

export interface Grab {
  axis: Axis;
  pos: number;
  start: number;
  end: number;
  edges: GrabEdge[];
  part?: boolean;
}

export interface DragResult {
  panels: Area[];
  applied: number;
  blocker: Area | null;
}

export type MinimumFn = (area: Area, axis: Axis) => number;
export type RigidFn = (area: Area, axis: Axis) => boolean;
export type SourceFn = (edge: GrabEdge, axis: Axis) => string;

interface EdgeAt extends GrabEdge, BoundarySpan {}

interface AxisFields {
  place: "x" | "y";
  size: "w" | "h";
  along: "y" | "x";
  length: "h" | "w";
}

const fieldsOf = (axis: Axis): AxisFields =>
  axis === "x"
    ? { place: "x", size: "w", along: "y", length: "h" }
    : { place: "y", size: "h", along: "x", length: "w" };

const copy = (areas: readonly Area[]): Area[] => areas.map((area) => ({ ...area }));
const overlap = (a: Area, b: Area, { along, length }: AxisFields): number =>
  Math.min(a[along] + a[length], b[along] + b[length]) - Math.max(a[along], b[along]);
const extentOf = (axis: Axis, size: Size): number => (axis === "x" ? size.width : size.height);

export const panelsOf = (areas: readonly Area[]): Area[] => areas.filter((area) => area.group !== null);

// The panels and the free rest of the window as empty places: bands across y, each joined with the next while the
// same stretch is free in both.
export function withEmpties(areas: readonly Area[], size: Size, newId: () => string): Area[] {
  const panels = panelsOf(areas);
  const ys = [...new Set([0, size.height, ...panels.flatMap((panel) => [panel.y, panel.y + panel.h])])]
    .filter((y) => y >= 0 && y <= size.height)
    .sort((a, b) => a - b);
  let open: Array<{ x: number; y: number; w: number; h: number }> = [];
  const done: Array<{ x: number; y: number; w: number; h: number }> = [];
  for (let i = 0; i + 1 < ys.length; i++) {
    const top = ys[i]!;
    const bottom = ys[i + 1]!;
    const busy = panels
      .filter((panel) => panel.y < bottom && panel.y + panel.h > top)
      .map((panel): [number, number] => [panel.x, panel.x + panel.w])
      .sort((a, b) => a[0] - b[0]);
    const free: Array<[number, number]> = [];
    let x = 0;
    for (const [from, to] of busy) {
      if (from > x) free.push([x, from]);
      x = Math.max(x, to);
    }
    if (x < size.width) free.push([x, size.width]);
    const still = free.map(([from, to]) => {
      const same = open.find((rect) => rect.x === from && rect.x + rect.w === to);
      if (!same) return { x: from, w: to - from, y: top, h: bottom - top };
      same.h = bottom - same.y;
      return same;
    });
    done.push(...open.filter((rect) => !still.includes(rect)));
    open = still;
  }
  done.push(...open);
  return [...copy(panels), ...done.filter((rect) => rect.w > 0 && rect.h > 0).map((rect) => ({ id: newId(), group: null, ...rect }))];
}

// The edges of panels on the line `pos` across `axis`: a trailing edge ends its panel there, a leading one begins it.
function edgesAt(panels: readonly Area[], axis: Axis, pos: number): EdgeAt[] {
  const { place, size, along, length } = fieldsOf(axis);
  const edges: EdgeAt[] = [];
  for (const panel of panels) {
    const span = { start: panel[along], end: panel[along] + panel[length] };
    if (panel[place] + panel[size] === pos) edges.push({ id: panel.id, trailing: true, ...span });
    if (panel[place] === pos) edges.push({ id: panel.id, trailing: false, ...span });
  }
  return edges;
}

// Coincident endpoints extend a line. An overlapping span joins only when the sides face each other.
export function sharesBoundary(a: BoundarySpan, b: BoundarySpan): boolean {
  const start = Math.max(a.start, b.start);
  const end = Math.min(a.end, b.end);
  return start === end || (start < end && a.trailing !== b.trailing);
}

const positionsOf = (panels: readonly Area[], axis: Axis, size: Size, includeBorders = false): number[] => {
  const { place, size: length } = fieldsOf(axis);
  const extent = extentOf(axis, size);
  return [...new Set(panels.flatMap((panel) => [panel[place], panel[place] + panel[length]]))].filter((pos) =>
    includeBorders ? pos >= 0 && pos <= extent : pos > 0 && pos < extent,
  );
};

const grabOf = (axis: Axis, pos: number, edges: readonly EdgeAt[]): Grab => ({
  axis,
  pos,
  start: Math.min(...edges.map((edge) => edge.start)),
  end: Math.max(...edges.map((edge) => edge.end)),
  edges: edges.map(({ id, trailing }) => ({ id, trailing })),
});

// A plain drag takes the linked run. `through` follows the geometric line regardless of links.
export function linesOf(
  areas: readonly Area[],
  size: Size,
  { through = false, rigid = () => false, source, includeBorders = false }: {
    through?: boolean;
    rigid?: RigidFn;
    source?: SourceFn;
    includeBorders?: boolean;
  } = {},
): Grab[] {
  const panels = panelsOf(areas);
  const lines: Grab[] = [];
  for (const axis of ["x", "y"] as const) {
    for (const pos of positionsOf(panels, axis, size, includeBorders)) {
      const edges = edgesAt(panels, axis, pos);
      const root = edges.map((_, index) => index);
      const find = (index: number): number => (root[index] === index ? index : (root[index] = find(root[index]!)));
      for (let i = 0; i < edges.length; i++) {
        for (let j = i + 1; j < edges.length; j++) {
          const a = edges[i]!;
          const b = edges[j]!;
          const connected = source && !through ? source(a, axis) === source(b, axis) : sharesBoundary(a, b);
          if (connected) root[find(i)] = find(j);
        }
      }
      const groups = new Map<number, EdgeAt[]>();
      edges.forEach((edge, index) => {
        const key = find(index);
        const group = groups.get(key) ?? [];
        group.push(edge);
        groups.set(key, group);
      });
      for (const group of groups.values()) {
        if (group.some((edge) => {
          const panel = panels.find((item) => item.id === edge.id);
          return panel ? rigid(panel, axis) : false;
        })) continue;
        lines.push(grabOf(axis, pos, group));
      }
    }
  }
  return lines;
}

// What Ctrl takes: only the panels at the cursor — the one beside free space, or the two meeting there, which then
// part: of the two only the one going back moves. The stretch shown is where both are; shorter ones lie on top.
export function tearsOf(areas: readonly Area[], size: Size, { rigid = () => false }: { rigid?: RigidFn } = {}): Grab[] {
  const panels = panelsOf(areas);
  const tears = new Map<string, Grab>();
  for (const axis of ["x", "y"] as const) {
    for (const pos of positionsOf(panels, axis, size)) {
      const edges = edgesAt(panels, axis, pos);
      const marks = [...new Set(edges.flatMap((edge) => [edge.start, edge.end]))].sort((a, b) => a - b);
      for (let i = 0; i + 1 < marks.length; i++) {
        const startMark = marks[i]!;
        const endMark = marks[i + 1]!;
        const here = edges.filter((edge) => edge.start <= startMark && edge.end >= endMark);
        if (!here.length || here.some((edge) => {
          const panel = panels.find((item) => item.id === edge.id);
          return panel ? rigid(panel, axis) : false;
        })) continue;
        const tear: Grab = {
          axis,
          pos,
          start: Math.max(...here.map((edge) => edge.start)),
          end: Math.min(...here.map((edge) => edge.end)),
          edges: here.map(({ id, trailing }) => ({ id, trailing })),
          part: here.length === 2,
        };
        tears.set(`${axis}|${pos}|${tear.start}|${tear.end}`, tear);
      }
    }
  }
  return [...tears.values()].sort((a, b) => b.end - b.start - (a.end - a.start));
}

// The grab at a point of a line: `tear` the panels there, `through` the line across crosses, otherwise the glued edges.
export function grabAt(
  areas: readonly Area[],
  size: Size,
  axis: Axis,
  pos: number,
  at: number,
  mode: DragMode = "line",
  rigid?: RigidFn,
  source?: SourceFn,
): Grab | null {
  const list = mode === "tear" ? tearsOf(areas, size, { rigid }) : linesOf(areas, size, { through: mode === "through", rigid, source });
  const found = list.filter((grab) => grab.axis === axis && grab.pos === pos && at >= grab.start && at <= grab.end);
  return found.sort((a, b) => a.end - a.start - (b.end - b.start))[0] ?? null;
}

// A direct move of one edge takes its linked sides. Without a link model, take the facing edges within its span.
// Null on the border of the window.
export function edgeGrab(
  areas: readonly Area[],
  size: Size,
  id: string,
  axis: Axis,
  trailing: boolean,
  source?: SourceFn,
): Grab | null {
  const { place, size: length, along, length: across } = fieldsOf(axis);
  const panels = panelsOf(areas);
  const panel = panels.find((candidate) => candidate.id === id);
  if (!panel) return null;
  const pos = trailing ? panel[place] + panel[length] : panel[place];
  if (pos <= 0 || pos >= extentOf(axis, size)) return null;
  const [start, end] = [panel[along], panel[along] + panel[across]];
  const edges = edgesAt(panels, axis, pos);
  if (source) {
    const owner = source({ id, trailing }, axis);
    return grabOf(axis, pos, edges.filter((edge) => source(edge, axis) === owner));
  }
  const followers = edges.filter((edge) => edge.trailing !== trailing && edge.start >= start && edge.end <= end);
  return grabOf(axis, pos, [{ id, trailing, start, end }, ...followers]);
}

// Moves the grabbed edges by `delta` from `areas`, the state the drag began with, so the direction may change at any
// time. An edge going into free space goes freely; a growing panel pushes the panels in its way, and they give way
// down to their minimum. The walls are minimums, the window and rigid panels. `blocker` is the panel whose minimum
// stopped the move, `applied` how far it went. Returns the panels; `withEmpties` gives the empty places.
export function drag(
  areas: readonly Area[],
  grab: Grab,
  delta: number,
  minimum: MinimumFn,
  { size, rigid = () => false, push = true }: { size: Size; rigid?: RigidFn; push?: boolean },
): DragResult {
  const fields = fieldsOf(grab.axis);
  const { place, size: length } = fields;
  const panels = copy(panelsOf(areas));
  const byId = new Map(panels.map((panel) => [panel.id, panel]));
  const direction = Math.sign(delta);
  // Two panels parting: the one going back moves, the other stays where it was.
  const moving = grab.edges
    .map((edge) => ({ ...edge, panel: byId.get(edge.id) }))
    .filter((edge): edge is GrabEdge & { panel: Area } => Boolean(edge.panel && !(grab.part && edge.trailing === direction > 0)));
  if (!direction || !moving.length || moving.some((edge) => rigid(edge.panel, grab.axis))) {
    return { panels, applied: 0, blocker: null };
  }
  const grabbed = new Set(moving.map((edge) => edge.id));
  let room = Math.abs(delta);
  let blocker: Area | null = null;
  const cap = (value: number, panel: Area | null) => {
    if (value > room || (value === room && panel)) return;
    room = Math.max(0, value);
    blocker = panel;
  };
  const ahead: Array<{ panel: Area; gap: number }> = [];
  for (const edge of moving) {
    const { panel } = edge;
    if (edge.trailing !== direction > 0) {
      cap(panel[length] - minimum(panel, grab.axis), panel);
      continue;
    }
    cap(direction > 0 ? extentOf(grab.axis, size) - grab.pos : grab.pos, null);
    for (const other of panels) {
      if (grabbed.has(other.id) || overlap(other, panel, fields) <= 0) continue;
      const gap = direction > 0 ? other[place] - grab.pos : grab.pos - (other[place] + other[length]);
      if (gap < 0) continue;
      if (push) ahead.push({ panel: other, gap });
      const canPush = push && !rigid(other, grab.axis);
      cap(gap + (canPush ? other[length] - minimum(other, grab.axis) : 0), canPush ? other : null);
    }
  }
  const applied = direction * room;
  for (const { panel, trailing } of moving) {
    if (trailing) panel[length] += applied;
    else {
      panel[place] += applied;
      panel[length] -= applied;
    }
  }
  const pushes = new Map<Area, number>();
  for (const { panel, gap } of ahead) {
    if (room > gap) pushes.set(panel, Math.max(pushes.get(panel) ?? 0, room - gap));
  }
  for (const [panel, amount] of pushes) {
    panel[length] -= amount;
    if (direction > 0) panel[place] += amount;
  }
  return { panels, applied, blocker };
}

// The nearest facing edge, continuation, or window border on release. `from` is the line a piece was torn from.
export function snap(
  areas: readonly Area[],
  grab: Grab,
  applied: number,
  reach: number,
  { size, from, min = -Infinity, max = Infinity }: { size?: Size; from?: number; min?: number; max?: number } = {},
): number {
  const { place, size: length, along, length: across } = fieldsOf(grab.axis);
  const panels = panelsOf(areas);
  const moving = grab.edges.filter(({ trailing }) => !grab.part || trailing !== (applied > 0));
  const grabbed = new Set(grab.edges.map((edge) => edge.id));
  const positionOf = (panel: Area, trailing: boolean) => panel[place] + (trailing ? panel[length] : 0);
  const span = (panel: Area, trailing: boolean): BoundarySpan => ({ trailing, start: panel[along], end: panel[along] + panel[across] });
  const pos = grab.pos + applied;
  let best: number | null = null;
  const consider = (edge: number) => {
    const off = edge - pos;
    if (edge === from || edge < min || edge > max || Math.abs(off) > reach) return;
    if (grab.part && Math.sign(edge - grab.pos) !== Math.sign(applied)) return;
    if (best === null || Math.abs(off) < Math.abs(best)) best = off;
  };
  for (const { id, trailing } of moving) {
    const own = panels.find((panel) => panel.id === id);
    if (!own) continue;
    const ownSpan = span(own, trailing);
    for (const panel of panels) {
      if (grabbed.has(panel.id)) continue;
      for (const edge of [trailing, !trailing]) {
        if (sharesBoundary(ownSpan, span(panel, edge))) consider(positionOf(panel, edge));
      }
    }
    if (size) consider(trailing ? extentOf(grab.axis, size) : 0);
    if (best === 0) return 0;
  }
  return best ?? 0;
}

// Gives an area's place to neighbours that cover one of its sides exactly; a pinwheel's centre has none.
// `prefer` ({ axis, forward }) names the side to try first: the panel being dragged takes the place it pushed away.
export function removeArea(areas: readonly Area[], id: string, prefer?: { axis: Axis; forward: boolean }): Area[] | null {
  const gone = areas.find((area) => area.id === id);
  if (!gone) return null;
  const sides = ([["x", false], ["x", true], ["y", false], ["y", true]] as Array<[Axis, boolean]>).sort(([axis, forward]) =>
    prefer && axis === prefer.axis && forward === prefer.forward ? -1 : 0,
  );
  for (const [axis, forward] of sides) {
    const fields = fieldsOf(axis);
    const { place, size, along, length } = fields;
    const others = areas.filter(
      (area) =>
        area.id !== id &&
        (forward ? area[place] === gone[place] + gone[size] : area[place] + area[size] === gone[place]) &&
        overlap(area, gone, fields) > 0,
    );
    const inside = others.every((area) => area[along] >= gone[along] && area[along] + area[length] <= gone[along] + gone[length]);
    const covered = others.reduce((sum, area) => sum + area[length], 0) === gone[length];
    if (!others.length || !inside || !covered) continue;
    const next = copy(areas).filter((area) => area.id !== id);
    for (const area of next.filter((candidate) => others.some((other) => other.id === candidate.id))) {
      area[size] += gone[size];
      if (forward) area[place] -= gone[size];
    }
    return next;
  }
  return null;
}

// Cuts a new area off one side of an area.
export function splitArea(areas: readonly Area[], id: string, side: Side, amount: number, created: Omit<Area, "x" | "y" | "w" | "h">): Area[] {
  const next = copy(areas);
  const area = next.find((candidate) => candidate.id === id);
  if (!area) return next;
  const axis: Axis = side === "left" || side === "right" ? "x" : "y";
  const { place, size, along, length } = fieldsOf(axis);
  const atStart = side === "left" || side === "top";
  const cut = Math.min(amount, area[size]);
  next.push({
    ...created,
    [along]: area[along],
    [length]: area[length],
    [size]: cut,
    [place]: atStart ? area[place] : area[place] + area[size] - cut,
  } as Area);
  area[size] -= cut;
  if (atStart) area[place] += cut;
  return next;
}

// Follows a new window size from a remembered layout, so shrinking and growing back returns to it exactly.
// Folded strips keep their size, the rest shares what is left; then panels pressed below their minimum push out.
export function fitAreas(
  areas: readonly Area[],
  from: Size,
  to: Size,
  minimum: MinimumFn,
  rigid: RigidFn,
  source?: SourceFn,
): Area[] {
  const mapped = (axis: Axis, oldSize: number, newSize: number): Map<number, number> => {
    const { place, size } = fieldsOf(axis);
    const marks = [...new Set([0, oldSize, ...areas.flatMap((area) => [area[place], area[place] + area[size]])])].sort((a, b) => a - b);
    const spans = marks.slice(1).map((end, index) => {
      const start = marks[index]!;
      return {
        start,
        end,
        fixed: areas.some((area) => rigid(area, axis) && area[place] <= start && area[place] + area[size] >= end),
      };
    });
    const fixed = spans.reduce((sum, span) => sum + (span.fixed ? span.end - span.start : 0), 0);
    const ratio = (newSize - fixed) / Math.max(oldSize - fixed, 1);
    const result = new Map([[0, 0]]);
    let exact = 0;
    for (const span of spans) {
      exact += (span.end - span.start) * (span.fixed ? 1 : ratio);
      result.set(span.end, Math.round(exact));
    }
    return result;
  };
  const xs = mapped("x", from.width, to.width);
  const ys = mapped("y", from.height, to.height);
  let next = panelsOf(areas).map((area) => {
    const x = xs.get(area.x) ?? 0;
    const y = ys.get(area.y) ?? 0;
    return { ...area, x, y, w: (xs.get(area.x + area.w) ?? x) - x, h: (ys.get(area.y + area.h) ?? y) - y };
  });
  for (let pass = 0; pass < next.length * 2; pass++) {
    let changed = false;
    for (const axis of ["x", "y"] as const) {
      const { size } = fieldsOf(axis);
      for (const { id } of next) {
        const panel = next.find((candidate) => candidate.id === id);
        if (!panel) continue;
        const lack = minimum(panel, axis) - panel[size];
        if (lack <= 0 || rigid(panel, axis)) continue;
        for (const [trailing, delta] of [[true, lack], [false, -lack]] as const) {
          const grab = edgeGrab(next, to, id, axis, trailing, source);
          if (!grab) continue;
          const moved = drag(next, source ? grab : { ...grab, edges: [{ id, trailing }] }, delta, minimum, { size: to, rigid, push: !source });
          if (moved.applied) {
            next = moved.panels;
            changed = true;
            break;
          }
        }
      }
    }
    if (!changed) break;
  }
  return next;
}

// Follows a new window size; every shared coordinate moves as one, so areas keep meeting exactly.
export function scaleAreas(areas: readonly Area[], from: Size, to: Size): Area[] {
  const scaled = (value: number, a: number, b: number) => Math.round((value * b) / a);
  return areas.map((area) => {
    const x = scaled(area.x, from.width, to.width);
    const y = scaled(area.y, from.height, to.height);
    return {
      ...area,
      x,
      y,
      w: scaled(area.x + area.w, from.width, to.width) - x,
      h: scaled(area.y + area.h, from.height, to.height) - y,
    };
  });
}
