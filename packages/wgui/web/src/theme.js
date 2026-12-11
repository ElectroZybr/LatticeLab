// The look of the application from the package Theme. Its palette, shared with the console: every color becomes
// `--palette-<name>` on the root of every window, modules' own ones too, and the roles below also take their variables
// of the standard stylesheet. The selected theme and snippets can override the standard appearance.
import { ref, shallowReactive } from "vue";
import { client } from "./client.js";
import { hexColor } from "./controls/format.js";
import { buildFontFaceCss, formatFontFamily } from "./fontCss.js";
import { clampZoomPercent, DefaultZoomPercent, stepZoomPercent, zoomFactorFromPercent } from "./zoom.js";

export const themeVersion = ref(0);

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
let fontRequest = 0;
let fontVersion = 0;
let fontFaceCss = "";
const typography = { fontUi: "", fontMono: "", fontSize: null };
let scalePercent = DefaultZoomPercent;
let scaleExportId = null;
const pendingStyles = new WeakMap();
const stylePrefix = `${location.origin}/styles/`;
const fontPrefix = `${location.origin}/fonts/`;
let followed = null; // the Theme node and its palette, `theme/palette` ids
let unwatch = [];

function applyFontFaces(view) {
  if (view.closed || !view.document?.head) return;
  let styleEl = view.document.head.querySelector("style[data-wgui-fonts]");
  if (!fontFaceCss) {
    styleEl?.remove();
    return;
  }
  if (!styleEl) {
    styleEl = view.document.createElement("style");
    styleEl.dataset.wguiFonts = "true";
    view.document.head.append(styleEl);
  }
  if (styleEl.textContent !== fontFaceCss) styleEl.textContent = fontFaceCss;
}

function applyTypography(view) {
  if (view.closed) return;
  applyFontFaces(view);
  const { style } = view.document.documentElement;
  if (typography.fontUi) style.setProperty("--font-ui", typography.fontUi);
  else style.removeProperty("--font-ui");
  if (typography.fontMono) style.setProperty("--font-mono", typography.fontMono);
  else style.removeProperty("--font-mono");
  if (typography.fontSize) style.setProperty("font-size", typography.fontSize);
  else style.removeProperty("font-size");
}

const paint = (view) => {
  for (const [variable, color] of colors) view.document.documentElement.style.setProperty(variable, color);
  applyTypography(view);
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

// The selected style file comes from `Theme/style/path`; snippets come from `Theme/snippets/paths`.
const chosen = { file: null, snippets: [] };
export async function loadStyles() {
  if (!window.wguiStyles) return;
  const current = ++request;
  const files = await window.wguiStyles.use({ file: chosen.file, snippets: chosen.snippets }).catch(() => null);
  if (current !== request || !files) return;
  sheets = files;
  ++version;
  await Promise.all([...windows].map(link));
  ++themeVersion.value;
}
window.wguiStyles?.onChange(() => loadStyles());

export async function loadConfigFonts() {
  if (!window.wguiFonts) return;
  const current = ++fontRequest;
  const fonts = await window.wguiFonts.list().catch(() => null);
  if (current !== fontRequest || !Array.isArray(fonts)) return;
  ++fontVersion;
  fontFaceCss = buildFontFaceCss(fonts, fontPrefix, fontVersion);
  for (const view of windows) applyFontFaces(view);
  ++themeVersion.value;
}
window.wguiFonts?.onChange(loadConfigFonts);
void loadConfigFonts();

function updateTypography() {
  for (const view of windows) applyTypography(view);
  ++themeVersion.value;
}

function applyZoom(percent) {
  scalePercent = clampZoomPercent(percent);
  globalThis.window?.wguiWindow?.setZoom?.(zoomFactorFromPercent(scalePercent));
  ++themeVersion.value;
}

export function getZoomFactor() {
  return zoomFactorFromPercent(scalePercent);
}

function setUiZoomPercent(next) {
  if (next === scalePercent) return true;
  applyZoom(next);
  if (scaleExportId !== null) client.request("set", { id: scaleExportId, value: next }).catch(() => {});
  return true;
}

export function stepUiZoom(direction) {
  if (!direction) return false;
  return setUiZoomPercent(stepZoomPercent(scalePercent, direction));
}

export function resetUiZoom() {
  return setUiZoomPercent(DefaultZoomPercent);
}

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
  ++themeVersion.value;
}

async function watchExports(id, key, take) {
  const node = await client.request("node", { id }).catch(() => null);
  if (!node || followed !== key) return;
  for (const entry of node.exports)
    if (entry.kind === "param") {
      const callback = take(entry);
      if (callback) unwatch.push(client.watch(entry.id, callback));
    }
}

// Typography lives on Theme, CSS paths on its `style` and `snippets` children, colors on `palette`.
async function follow(theme, palette, styleNode, snippetsNode, key) {
  for (const stop of unwatch) stop();
  unwatch = [];
  followed = key;
  scaleExportId = null;
  typography.fontUi = "";
  typography.fontMono = "";
  typography.fontSize = null;
  updateTypography();
  if (!theme) {
    chosen.file = null;
    chosen.snippets = [];
    if (scalePercent !== DefaultZoomPercent) applyZoom(DefaultZoomPercent);
    return loadStyles();
  }
  if (!styleNode) chosen.file = null;
  if (!snippetsNode) chosen.snippets = [];
  if (!styleNode || !snippetsNode) void loadStyles();
  await watchExports(theme.id, key, (entry) => {
    if (entry.name === "font" && typeof entry.value === "string")
      return (value) => {
        const next = formatFontFamily(value, "system-ui, sans-serif");
        if (next === typography.fontUi) return;
        typography.fontUi = next;
        updateTypography();
      };
    if (entry.name === "font_mono" && typeof entry.value === "string")
      return (value) => {
        const next = formatFontFamily(value, "monospace");
        if (next === typography.fontMono) return;
        typography.fontMono = next;
        updateTypography();
      };
    if (entry.name === "font_size" && typeof entry.value === "number")
      return (value) => {
        const next = typeof value === "number" && Number.isFinite(value) && value > 0 ? `${value}px` : null;
        if (next === typography.fontSize) return;
        typography.fontSize = next;
        updateTypography();
      };
    if (entry.name === "scale" && typeof entry.value === "number") {
      scaleExportId = entry.id;
      return (value) => {
        const next = clampZoomPercent(value);
        if (next !== scalePercent) applyZoom(next);
      };
    }
    return null;
  });
  if (styleNode) {
    await watchExports(styleNode.id, key, (entry) => {
      if (entry.name === "path" && typeof entry.value === "string")
        return (value) => {
          const next = typeof value === "string" && value ? value : null;
          if (next === chosen.file) return;
          chosen.file = next;
          void loadStyles();
        };
      return null;
    });
  }
  if (snippetsNode) {
    await watchExports(snippetsNode.id, key, (entry) => {
      if (entry.name === "paths" && Array.isArray(entry.value))
        return (value) => {
          const next = Array.isArray(value) ? value.filter((item) => typeof item === "string" && item) : [];
          if (next.length === chosen.snippets.length && next.every((item, i) => item === chosen.snippets[i])) return;
          chosen.snippets = next;
          void loadStyles();
        };
      return null;
    });
  }
  if (!palette) return;
  // Colors: a value that is no color is skipped.
  await watchExports(palette.id, key, (entry) =>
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
  const styleNode = theme ? nodes.find((node) => node.parent === theme.id && node.name === "style") : null;
  const snippetsNode = theme ? nodes.find((node) => node.parent === theme.id && node.name === "snippets") : null;
  const key = theme ? `${theme.id}/${palette?.id ?? ""}/${styleNode?.id ?? ""}/${snippetsNode?.id ?? ""}` : null;
  if (key !== followed) void follow(theme, palette, styleNode, snippetsNode, key);
});
