// The last frame shown in a place of a page: a view that shows up in the same place — the next tab of a group —
// draws it until its own first frame comes. A tab switch then keeps the old picture and swaps to the new one at
// once, with nothing empty or older in between.
const Lifetime = 1000; // ms a left frame or a waiting view stays
const left = [];
const waiting = [];

const near = (a, b) => ["x", "y", "width", "height"].every((key) => Math.abs(a[key] - b[key]) <= 2);
const fresh = (entry) => performance.now() - entry.at < Lifetime;
// A shared frame no view took holds a GPU buffer of the runtime: closing it gives the buffer back.
const keepFresh = (list) => list.filter((entry) => fresh(entry) || void entry.frame?.video?.close());
const find = (list, place, view) => list.findIndex((entry) => fresh(entry) && entry.view === view && near(entry.place, place));

// A view leaves `place` of window `view` showing `frame` ({ width, height, pixels }).
export function leave(place, view, frame) {
  const at = find(waiting, place, view);
  if (at >= 0) return waiting.splice(at, 1)[0].accept(frame);
  left.splice(0, left.length, ...keepFresh(left), { place, view, frame, at: performance.now() });
}

// A view shows up in `place`: `accept(frame)` gets what was there, now or when the old view leaves. Returns a cancel.
export function meet(place, view, accept) {
  const at = find(left, place, view);
  if (at >= 0) {
    accept(left.splice(at, 1)[0].frame);
    return () => {};
  }
  const entry = { place, view, accept, at: performance.now() };
  waiting.splice(0, waiting.length, ...waiting.filter(fresh), entry);
  return () => waiting.includes(entry) && waiting.splice(waiting.indexOf(entry), 1);
}
