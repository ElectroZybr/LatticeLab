// The look of the application from the package Theme. Its palette, shared with the console: every color becomes
// `--palette-<name>` on the root of every window, modules' own ones too, and the roles below also take their variables
// of the standard stylesheet. The selected theme and snippets can override the standard appearance.
import { shallowReactive } from "vue";
import { client } from "./client.js";
import { hexColor } from "./controls/format.js";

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

const colors = shallowReactive(new Map()); // variable → color

// The colors of the palette in its order, once each: swatches of the color picker.
export function paletteColors() {
  const seen = new Set();
  for (const [variable, color] of colors) if (variable.startsWith("--palette-")) seen.add(color);
  return [...seen];
}
const windows = new Set();
let sheets = [];
let request = 0;
let version = 0;
const pendingStyles = new WeakMap();
const stylePrefix = `${location.origin}/styles/`;
let followed = null; // the Theme node and its palette, `theme/palette` ids
let unwatch = [];

const paint = (view) => {
  for (const [variable, color] of colors) view.document.documentElement.style.setProperty(variable, color);
  link(view);
};

// A window of the page shows the palette and the stylesheets from now on; it leaves the set when it closes.
export function themeWindow(view) {
  windows.add(view);
  view.addEventListener("pagehide", () => windows.delete(view), { once: true });
  paint(view);
}

// Keep the current stylesheets until every new link has settled to avoid a flash during a theme change.
function link(view) {
  const pending = (pendingStyles.get(view) ?? Promise.resolve()).then(() => replaceStyles(view));
  pendingStyles.set(view, pending);
  return pending;
}

async function replaceStyles(view) {
  if (view.closed) return;
  const head = view.document.head;
  // Dockview copies links into a detached window without their custom attributes.
  const old = [...head.querySelectorAll("link[rel=stylesheet]")].filter((element) => element.href.startsWith(stylePrefix));
  const next = sheets.map((file) => new Promise((loaded) => {
    const element = view.document.createElement("link");
    element.rel = "stylesheet";
    element.href = `${stylePrefix}${file.split("/").map(encodeURIComponent).join("/")}?v=${version}`;
    element.onload = element.onerror = loaded;
    head.append(element);
  }));
  await Promise.all(next);
  old.forEach((element) => element.remove());
}

// The theme and the snippets by name; Electron finds their files (only it serves them).
const standardStyle = "standard";
const chosen = { style: standardStyle, snippets: new Map() }; // snippet → enabled, in the order of Theme's params
export async function loadStyles() {
  if (!window.wguiStyles) return;
  const current = ++request;
  const snippets = [...chosen.snippets].filter(([, enabled]) => enabled).map(([name]) => name);
  const files = await window.wguiStyles.use({ style: chosen.style, snippets }).catch(() => null);
  if (current !== request || !files) return;
  sheets = files;
  ++version;
  await Promise.all([...windows].map(link));
}
window.wguiStyles?.onChange(loadStyles);


// A light background asks for light native controls (scrollbars, pickers): `color-scheme` after its lightness.
function scheme(hex) {
  const [r, g, b] = [1, 3, 5].map((at) => parseInt(hex.slice(at, at + 2), 16) / 255);
  return 0.2126 * r + 0.7152 * g + 0.0722 * b > 0.5 ? "light" : "dark";
}

function receive(variable, value) {
  const found = hexColor(value); // a style: only its color matters here
  if (!found || colors.get(variable) === found) return;
  colors.set(variable, found);
  if (variable === "--bg") colors.set("color-scheme", scheme(found));
  for (const view of windows) {
    view.document.documentElement.style.setProperty(variable, found);
    if (variable === "--bg") view.document.documentElement.style.setProperty("color-scheme", colors.get("color-scheme"));
  }
}

async function watchExports(id, take) {
  const node = await client.request("node", { id }).catch(() => null);
  if (!node || followed === null) return;
  for (const entry of node.exports)
    if (entry.kind === "param") {
      const callback = take(entry);
      if (callback) unwatch.push(client.watch(entry.id, callback));
    }
}

// Theme: its params are `style`, a flag per snippet and the choice of the palette; the colors are params of its child
// `palette` (the section [Theme.palette] of the configuration).
async function follow(theme, palette, key) {
  for (const stop of unwatch) stop();
  unwatch = [];
  followed = key;
  chosen.style = standardStyle;
  chosen.snippets.clear();
  if (!theme) return loadStyles();
  await watchExports(theme.id, (entry) => {
    if (entry.name === "style")
      return (value) => {
        chosen.style = value;
        loadStyles();
      };
    if (typeof entry.value === "boolean")
      return (value) => {
        chosen.snippets.set(entry.name, value === true);
        loadStyles();
      };
    return null;
  });
  if (!palette) return;
  // Colors: a value that is no color is skipped.
  await watchExports(palette.id, (entry) =>
    typeof entry.value !== "string"
      ? null
      : (value) => {
          receive(`--palette-${entry.name}`, value);
          if (Roles[entry.name]) receive(Roles[entry.name], value);
        },
  );
}

// The node is found anew when the tree changes: the package may come later or go.
client.subscribe(() => {
  const { nodes, connected } = client.getState();
  const theme = connected ? nodes.find((node) => node.type === "Theme") : null;
  const palette = theme ? nodes.find((node) => node.parent === theme.id && node.name === "palette") : null;
  const key = theme ? `${theme.id}/${palette?.id ?? ""}` : null;
  if (key !== followed) follow(theme, palette, key);
});
