// The arrangement of a window as one line: "1200x769 v[h[tree-1@rail:320 hole:520] inspector-2:385]".
//   h[...] v[...]   a split into columns or rows    a+*b  a group of tabs, * marks the active one
//   :385            its size along the parent       @rail its tab style (rail, rail-right, segments, title, none)
//   ~1              the place an outside group returns to
export const HoleId = "background-hole";
const HoleText = "hole";
const orientations = { h: "HORIZONTAL", v: "VERTICAL" };
const letters = { HORIZONTAL: "h", VERTICAL: "v" };
const perpendicular = { h: "v", v: "h" };

const styleText = ({ tabs = "standard", side } = {}) =>
  tabs === "standard" ? "" : `@${tabs === "rail" && side === "right" ? "rail-right" : tabs}`;

function styleFrom(text) {
  if (text === "rail-right") return { tabs: "rail", side: "right" };
  return { tabs: text, side: text === "rail" ? "left" : undefined };
}

function groupText(data, styles) {
  if (!data.views.length) return `~${data.id}`;
  const names = data.views.map((view) => {
    const name = view === HoleId ? HoleText : view;
    return data.views.length > 1 && view === data.activeView ? `*${name}` : name;
  });
  return names.join("+") + styleText(styles[data.id]);
}

function nodeText(node, letter, styles) {
  const size = node.size === undefined ? "" : `:${Math.round(node.size)}`;
  if (node.type === "leaf") return groupText(node.data, styles) + size;
  const inner = node.data.map((child) => nodeText(child, perpendicular[letter], styles)).join(" ");
  return `${letter}[${inner}]${size}`;
}

// `grid` is Dockview's own { root, width, height, orientation }; `styles` maps a group id to { tabs, side }.
export function encodeGrid(grid, styles) {
  const letter = letters[grid.orientation];
  const inner = grid.root.data.map((child) => nodeText(child, perpendicular[letter], styles)).join(" ");
  return `${Math.round(grid.width)}x${Math.round(grid.height)} ${letter}[${inner}]`;
}

// One group of a floating or outside window, or a nested grid when it holds several.
export function encodeWindow(entry, styles) {
  if (entry.data) return `0x0 h[${groupText(entry.data, styles)}]`;
  return encodeGrid(entry.grid, styles);
}

function parseGroup(text, context) {
  const [body, sizeText] = text.split(":");
  const size = sizeText === undefined ? undefined : Number(sizeText);
  if (body.startsWith("~")) return { type: "leaf", size: size ?? 0, visible: false, data: { id: body.slice(1), views: [] } };
  const [namesText, style] = body.split("@");
  let id;
  do id = `g${context.next++}`;
  while (context.reserved.has(id));
  let activeView;
  const views = namesText.split("+").map((name) => {
    const active = name.startsWith("*");
    const plain = active ? name.slice(1) : name;
    const view = plain === HoleText ? HoleId : plain;
    if (active) activeView = view;
    return view;
  });
  if (!views.length || views.some((view) => !view)) throw new Error(`Bad group '${text}'`);
  if (style) context.styles[id] = styleFrom(style);
  return { type: "leaf", size, data: { id, views, activeView: activeView ?? views[0] } };
}

function parseNode(tokens, context) {
  const token = tokens.shift();
  if (token === undefined) throw new Error("The grid text ends too early");
  const split = token.match(/^([hv])\[$/);
  if (!split) return parseGroup(token, context);
  const data = [];
  while (tokens[0] !== "]" && !tokens[0]?.startsWith("]")) data.push(parseNode(tokens, context));
  const closing = tokens.shift();
  if (closing === undefined) throw new Error("Unclosed split");
  const size = closing.startsWith("]:") ? Number(closing.slice(2)) : undefined;
  return { type: "branch", letter: split[1], data, size };
}

function tokenize(text) {
  const tokens = [];
  for (const match of text.matchAll(/[hv]\[|\](?::\d+)?|[^\s[\]]+/g)) tokens.push(match[0]);
  return tokens;
}

// Returns Dockview's grid and the styles of the groups it names.
export function decodeGrid(text, context = { next: 0, styles: {} }) {
  const match = text.match(/^(\d+)x(\d+) (.+)$/s);
  if (!match) throw new Error(`Bad grid '${text}'`);
  // A return place keeps the id its outside group refers to; new ids must not take it.
  context.reserved ??= new Set();
  for (const place of text.matchAll(/~([^\s:\]]+)/g)) context.reserved.add(place[1]);
  const tokens = tokenize(match[3]);
  const root = parseNode(tokens, context);
  if (tokens.length || root.type !== "branch") throw new Error(`Bad grid '${text}'`);
  const { letter } = root;
  const strip = (node) => (node.type === "branch" ? { type: node.type, size: node.size, data: node.data.map(strip) } : node);
  return {
    grid: {
      root: { ...strip(root), size: letter === "h" ? Number(match[2]) : Number(match[1]) },
      width: Number(match[1]),
      height: Number(match[2]),
      orientation: orientations[letter],
    },
    styles: context.styles,
    views: collectViews(root),
  };
}

function collectViews(node) {
  return node.type === "leaf" ? node.data.views : node.data.flatMap(collectViews);
}

// A single group stands alone, several need a grid of their own.
export function decodeWindow(text, context) {
  const decoded = decodeGrid(text, context);
  const groups = decoded.grid.root.data;
  if (groups.length === 1 && groups[0].type === "leaf") return { ...decoded, data: groups[0].data, grid: undefined };
  return decoded;
}
