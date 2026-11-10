// A window as rectangles covering it without gaps or overlaps; unlike a tree of splits this can hold a pinwheel.
// An area is { id, x, y, w, h, group }: `group` names what shows there, null is an empty place.
// `minimum(area, axis)` gives the smallest size of an area along x or y.
const fieldsOf = (axis) => (axis === "x" ? { place: "x", size: "w", along: "y", length: "h" } : { place: "y", size: "h", along: "x", length: "w" });
const copy = (areas) => areas.map((area) => ({ ...area }));
const overlap = (a, b, { along, length }) => Math.min(a[along] + a[length], b[along] + b[length]) - Math.max(a[along], b[along]);

// The lines area borders lie on. A line ends at a cross; `through` joins the pieces that meet there.
export function chainsOf(areas, { through = false } = {}) {
  const chains = [];
  for (const axis of ["x", "y"]) {
    const fields = fieldsOf(axis);
    const positions = new Set(areas.map((area) => area[fields.place]));
    for (const pos of positions) {
      const before = areas.filter((area) => area[fields.place] + area[fields.size] === pos);
      const after = areas.filter((area) => area[fields.place] === pos);
      if (before.length && after.length) chains.push(...connect(before, after, axis, pos, fields, through));
    }
  }
  return chains;
}

function connect(before, after, axis, pos, fields, through) {
  const { along, length } = fields;
  const parts = [];
  for (const area of before) {
    const touching = after.filter((other) => overlap(area, other, fields) > 0);
    if (!touching.length) continue;
    const joined = parts.filter((part) => part.after.some((other) => touching.includes(other)));
    const part = { before: [area, ...joined.flatMap((old) => old.before)], after: [...new Set([...touching, ...joined.flatMap((old) => old.after)])] };
    for (const old of joined) parts.splice(parts.indexOf(old), 1);
    parts.push(part);
  }
  const spans = parts.map((part) => {
    const all = [...part.before, ...part.after];
    return { ...part, axis, pos, start: Math.min(...all.map((area) => area[along])), end: Math.max(...all.map((area) => area[along] + area[length])) };
  }).sort((a, b) => a.start - b.start);
  if (!through) return spans;
  const merged = [];
  for (const span of spans) {
    const last = merged.at(-1);
    if (last && last.end === span.start) Object.assign(last, { before: [...last.before, ...span.before], after: [...last.after, ...span.after], end: span.end });
    else merged.push(span);
  }
  return merged;
}

export function chainAt(areas, axis, pos, at, options) {
  return chainsOf(areas, options).find((chain) => chain.axis === axis && chain.pos === pos && at >= chain.start && at <= chain.end) ?? null;
}

// Moves a line as far as the minimums let it; `applied` is how far it went. A `rigid` area holds its line in place.
export function moveChain(areas, axis, pos, at, delta, minimum, { through = false, rigid = () => false } = {}) {
  const next = copy(areas);
  const chain = chainAt(next, axis, pos, at, { through });
  if (!chain) return null;
  if ([...chain.before, ...chain.after].some((area) => rigid(area, axis))) return { areas: next, applied: 0 };
  const { place, size } = fieldsOf(axis);
  const lowest = Math.max(...chain.before.map((area) => minimum(area, axis) - area[size]));
  const highest = Math.min(...chain.after.map((area) => area[size] - minimum(area, axis)));
  const applied = Math.min(Math.max(delta, lowest), highest);
  for (const area of chain.before) area[size] += applied;
  for (const area of chain.after) {
    area[place] += applied;
    area[size] -= applied;
  }
  return { areas: next, applied };
}

// The edge of an area that can move alone: on its side of the line this area is the only one.
export function freeEdge(areas, id, axis, trailing) {
  const { place, size, along, length } = fieldsOf(axis);
  const area = areas.find((candidate) => candidate.id === id);
  const pos = trailing ? area[place] + area[size] : area[place];
  const at = area[along] + area[length] / 2;
  const chain = chainAt(areas, axis, pos, at);
  if (!chain) return null;
  const side = trailing ? chain.before : chain.after;
  return side.length === 1 && side[0].id === id ? { pos, at } : null;
}

// Moves the two lines that meet at a corner; the second is looked up beside where the first has just gone.
// `y.side` says which side of the vertical line the horizontal one lies on. Each line stops at its own minimums.
export function moveCorner(areas, x, y, dx, dy, minimum, rigid) {
  const options = { through: true, rigid };
  const first = moveChain(areas, "x", x.pos, x.at, dx, minimum, options);
  if (!first) return null;
  const second = moveChain(first.areas, "y", y.pos, x.pos + first.applied + y.side, dy, minimum, options);
  return (second ?? first).areas;
}

// How far a line has to go to stand exactly in line with a piece it meets end to end.
export function alignment(areas, chain, reach) {
  const others = chainsOf(areas).filter((other) => other.axis === chain.axis && other.pos !== chain.pos);
  const near = others.filter((other) => Math.abs(other.pos - chain.pos) <= reach && (other.end === chain.start || other.start === chain.end));
  return near.length ? near[0].pos - chain.pos : 0;
}

// Tears one area's border off the line. The area behind the movement grows over its own length, the areas it pushes
// shrink whole, and what they leave uncovered becomes empty places. When the area in front is the shorter one
// it just recedes: what lies behind cannot grow over part of its side, so the strip it leaves stays empty.
export function peel(areas, axis, pos, at, delta, minimum, newId, rigid = () => false) {
  const next = copy(areas);
  const fields = fieldsOf(axis);
  const { place, size, along, length } = fields;
  const forward = delta > 0;
  const rear = next.filter((area) => (forward ? area[place] + area[size] === pos : area[place] === pos));
  const front = next.filter((area) => (forward ? area[place] === pos : area[place] + area[size] === pos));
  const growing = rear.find((area) => at >= area[along] && at <= area[along] + area[length]);
  if (!growing) return null;
  const facing = front.find((area) => at >= area[along] && at <= area[along] + area[length]);
  // A shorter panel in front is pushed off alone; an empty place gives way like any other.
  const shorter = facing && facing.group !== null && facing[along] >= growing[along] && facing[along] + facing[length] <= growing[along] + growing[length] && facing[length] < growing[length];
  if (shorter) {
    const distance = Math.min(Math.abs(delta), facing[size] - minimum(facing, axis));
    if (distance <= 0 || rigid(facing, axis)) return null;
    next.push({ id: newId(), group: null, [place]: forward ? pos : pos - distance, [size]: distance, [along]: facing[along], [length]: facing[length] });
    facing[size] -= distance;
    if (forward) facing[place] += distance;
    return { areas: next, applied: forward ? distance : -distance };
  }
  const pushed = front.filter((area) => overlap(area, growing, fields) > 0);
  if (!pushed.length || [growing, ...pushed].some((area) => rigid(area, axis))) return null;
  const distance = Math.min(Math.abs(delta), ...pushed.map((area) => area[size] - minimum(area, axis)));
  if (distance <= 0) return null;
  const from = growing[along];
  const to = from + growing[length];
  const stripStart = forward ? pos : pos - distance;
  growing[size] += distance;
  if (!forward) growing[place] -= distance;
  for (const area of pushed) {
    for (const [start, stop] of [[area[along], Math.min(from, area[along] + area[length])], [Math.max(to, area[along]), area[along] + area[length]]]) {
      if (stop > start) next.push({ id: newId(), group: null, [place]: stripStart, [size]: distance, [along]: start, [length]: stop - start });
    }
    area[size] -= distance;
    if (forward) area[place] += distance;
  }
  return { areas: next, applied: forward ? distance : -distance };
}

// The single stretches of a line between the places where another border meets it.
export function piecesOf(chain) {
  const { along, length } = fieldsOf(chain.axis);
  const marks = new Set([chain.start, chain.end]);
  for (const area of [...chain.before, ...chain.after]) {
    for (const mark of [area[along], area[along] + area[length]]) if (mark > chain.start && mark < chain.end) marks.add(mark);
  }
  const sorted = [...marks].sort((a, b) => a - b);
  return sorted.slice(1).map((end, index) => ({ ...chain, start: sorted[index], end }));
}

// What tears off where the cursor is: the common edge of the panels on both sides there. An empty place bounds
// nothing — beside it the whole edge of the panel goes. Shorter stretches come last, so they lie on top.
export function tearPiecesOf(chain) {
  const { along, length } = fieldsOf(chain.axis);
  const spans = new Map();
  for (const piece of piecesOf(chain)) {
    const panels = [...chain.before, ...chain.after].filter((area) => area.group !== null && area[along] < piece.end && area[along] + area[length] > piece.start);
    if (!panels.length) continue;
    const start = Math.max(chain.start, ...panels.map((area) => area[along]));
    const end = Math.min(chain.end, ...panels.map((area) => area[along] + area[length]));
    spans.set(`${start}|${end}`, { ...chain, start, end });
  }
  return [...spans.values()].sort((a, b) => b.end - b.start - (a.end - a.start));
}

// Joins empty places that share a whole side, so tearing does not leave a mosaic of them.
export function mergeEmpties(areas) {
  const next = copy(areas);
  for (let merged = true; merged; ) {
    merged = false;
    for (const a of next.filter((area) => area.group === null)) {
      for (const axis of ["x", "y"]) {
        const { place, size, along, length } = fieldsOf(axis);
        const b = next.find((area) => area !== a && area.group === null && area[place] === a[place] + a[size] && area[along] === a[along] && area[length] === a[length]);
        if (!b) continue;
        a[size] += b[size];
        next.splice(next.indexOf(b), 1);
        merged = true;
        break;
      }
      if (merged) break;
    }
  }
  return next;
}

// Gives an area's place to neighbours that cover one of its sides exactly; a pinwheel's centre has none.
// `prefer` ({ axis, forward }) names the side to try first: the panel being dragged takes the place it pushed away.
export function removeArea(areas, id, prefer) {
  const gone = areas.find((area) => area.id === id);
  const sides = [["x", false], ["x", true], ["y", false], ["y", true]].sort(([axis, forward]) => (prefer && axis === prefer.axis && forward === prefer.forward ? -1 : 0));
  for (const [axis, forward] of sides) {
    const fields = fieldsOf(axis);
    const { place, size, along, length } = fields;
    {
      const others = areas.filter((area) => area.id !== id && (forward ? area[place] === gone[place] + gone[size] : area[place] + area[size] === gone[place]) && overlap(area, gone, fields) > 0);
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
  }
  return null;
}

// Cuts a new area off one side of an area.
export function splitArea(areas, id, side, amount, created) {
  const next = copy(areas);
  const area = next.find((candidate) => candidate.id === id);
  const axis = side === "left" || side === "right" ? "x" : "y";
  const { place, size, along, length } = fieldsOf(axis);
  const atStart = side === "left" || side === "top";
  const cut = Math.min(amount, area[size]);
  next.push({ ...created, [along]: area[along], [length]: area[length], [size]: cut, [place]: atStart ? area[place] : area[place] + area[size] - cut });
  area[size] -= cut;
  if (atStart) area[place] += cut;
  return next;
}

// Opens an empty place along a whole line, each side giving half of it while it can.
export function openGap(areas, axis, pos, at, wanted, minimum, newId) {
  const next = copy(areas);
  const chain = chainAt(next, axis, pos, at);
  if (!chain) return null;
  const { place, size, along, length } = fieldsOf(axis);
  const room = (side) => Math.min(...side.map((area) => area[size] - minimum(area, axis)));
  const [roomBefore, roomAfter] = [room(chain.before), room(chain.after)];
  const total = Math.min(wanted, roomBefore + roomAfter);
  if (total <= 0) return null;
  const fromBefore = Math.max(Math.min(Math.floor(total / 2), roomBefore), total - roomAfter);
  const fromAfter = total - fromBefore;
  for (const area of chain.before) area[size] -= fromBefore;
  for (const area of chain.after) {
    area[place] += fromAfter;
    area[size] -= fromAfter;
  }
  next.push({ id: newId(), group: null, [place]: pos - fromBefore, [size]: total, [along]: chain.start, [length]: chain.end - chain.start });
  return next;
}

// Follows a new window size from a remembered layout, so shrinking and growing back returns to it exactly.
// Folded strips keep their size, the rest shares what is left; then areas pressed below their minimum push their lines out.
export function fitAreas(areas, from, to, minimum, rigid) {
  const mapped = (axis, oldSize, newSize) => {
    const { place, size } = fieldsOf(axis);
    const marks = [...new Set([0, oldSize, ...areas.flatMap((area) => [area[place], area[place] + area[size]])])].sort((a, b) => a - b);
    const spans = marks.slice(1).map((end, index) => ({ start: marks[index], end, fixed: areas.some((area) => rigid(area, axis) && area[place] <= marks[index] && area[place] + area[size] >= end) }));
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
  let next = areas.map((area) => {
    const x = xs.get(area.x);
    const y = ys.get(area.y);
    return { ...area, x, y, w: xs.get(area.x + area.w) - x, h: ys.get(area.y + area.h) - y };
  });
  for (let pass = 0; pass < areas.length * 2; pass++) {
    let changed = false;
    for (const axis of ["x", "y"]) {
      const { place, size, along, length } = fieldsOf(axis);
      for (const { id } of next) {
        const area = next.find((candidate) => candidate.id === id);
        const lack = minimum(area, axis) - area[size];
        if (lack <= 0 || rigid(area, axis)) continue;
        const at = area[along] + area[length] / 2;
        for (const [pos, delta] of [[area[place] + area[size], lack], [area[place], -lack]]) {
          const moved = moveChain(next, axis, pos, at, delta, minimum, { rigid });
          if (moved?.applied) {
            next = moved.areas;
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
export function scaleAreas(areas, from, to) {
  const scaled = (value, a, b) => Math.round((value * b) / a);
  return areas.map((area) => {
    const x = scaled(area.x, from.width, to.width);
    const y = scaled(area.y, from.height, to.height);
    return { ...area, x, y, w: scaled(area.x + area.w, from.width, to.width) - x, h: scaled(area.y + area.h, from.height, to.height) - y };
  });
}

export const isAreaText = (text) => text.startsWith("areas ");

export function encodeAreas(areas, width, height, describe) {
  return `areas ${width}x${height}|${areas.map((area) => `${area.x},${area.y},${area.w},${area.h},${area.group === null ? "" : describe(area)}`).join("|")}`;
}

export function decodeAreas(text) {
  const [head, ...parts] = text.slice("areas ".length).split("|");
  const [width, height] = head.split("x").map(Number);
  const areas = parts.map((part, index) => {
    const [x, y, w, h, ...rest] = part.split(",");
    return { id: `a${index + 1}`, x: +x, y: +y, w: +w, h: +h, content: rest.join(",") };
  });
  if (!width || !height || areas.some((area) => [area.x, area.y, area.w, area.h].some(Number.isNaN))) throw new Error(`Bad areas '${text}'`);
  return { width, height, areas };
}
