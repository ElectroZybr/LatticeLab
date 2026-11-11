// The palette of the application — params of `Theme/palette` (package Theme), shared with the console: every color
// becomes `--palette-<name>` on the root of every window, modules' own ones too, and the roles below also take their
// variables of style.css. Without the node the defaults of style.css stay.
import { client } from "./client.js";

const Roles = {
  bg: "--bg",
  light: "--text",
  acc: "--accent",
  a2: "--heading",
  a: "--name",
  ok: "--ok",
  wrn: "--warning",
  err: "--danger",
};

const colors = new Map(); // variable → color
const windows = new Set();
let palette = null; // node id
let unwatch = [];

const paint = (view) => {
  for (const [variable, color] of colors) view.document.documentElement.style.setProperty(variable, color);
};

// A window of the page shows the palette from now on; it leaves the set when it closes.
export function themeWindow(view) {
  windows.add(view);
  view.addEventListener("pagehide", () => windows.delete(view), { once: true });
  paint(view);
}

// A style is a text: "#rrggbb", maybe with flags ("#7aa2f7 bold"); only the color matters here.
function receive(variable, value) {
  const color = typeof value === "string" ? value.split(" ").find((token) => /^#[0-9a-f]{6}$/i.test(token)) : null;
  if (!color || colors.get(variable) === color) return;
  colors.set(variable, color);
  for (const view of windows) view.document.documentElement.style.setProperty(variable, color);
}

async function follow(id) {
  for (const stop of unwatch) stop();
  unwatch = [];
  palette = id;
  if (id === null) return;
  const node = await client.request("node", { id }).catch(() => null);
  if (!node || palette !== id) return;
  for (const entry of node.exports)
    if (entry.kind === "param")
      unwatch.push(
        client.watch(entry.id, (value) => {
          receive(`--palette-${entry.name}`, value);
          if (Roles[entry.name]) receive(Roles[entry.name], value);
        }),
      );
}

// The node is found anew when the tree changes: the package may come later or go.
client.subscribe(() => {
  const { nodes, connected } = client.getState();
  const parents = new Map(nodes.map((node) => [node.id, node]));
  const found = connected
    ? nodes.find((node) => node.name === "palette" && parents.get(node.parent)?.type === "Theme")
    : null;
  const id = found?.id ?? null;
  if (id !== palette) follow(id);
});
