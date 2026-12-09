// Panels come from packages: each panel is declared as a PanelView component, while a package's panels share one
// built web module (`panels.js`) so shared state survives across panels. Wgui has no panels of its own.
import { computed, h, markRaw, reactive, ref } from "vue";
import FrameView from "./FrameView.vue";
import { loadStyles } from "./theme.js";

export const panels = reactive({});
export const titleBarWidgets = reactive({});
export const floatingViews = reactive({});
export const panelsLoaded = ref(false);
export const panelTitles = reactive({});
export const panelStatuses = reactive({});

export function setPanelTitle(panelId, title) {
  if (!panelId) return;
  if (title) panelTitles[panelId] = title;
  else delete panelTitles[panelId];
}

export function setPanelStatus(panelId, status) {
  if (!panelId) return;
  if (status) panelStatuses[panelId] = status;
  else delete panelStatuses[panelId];
}

// The panel that shows through the empty places of a window.
export const underlay = computed(() => Object.values(panels).find((panel) => panel.underlay));

export const PanelMinimum = { width: 160, height: 100 };

let panelRevealer = null;
export function setPanelRevealer(handler) {
  panelRevealer = handler;
}
export function revealPanel(kind, options) {
  panelRevealer?.(kind, options);
}

// A panel of a package may be only `frames`: the implementation of FrameSourceAPI whose frames it shows.
function framesView(source) {
  return markRaw({ props: { panel: String }, setup: (props) => () => h(FrameView, { area: props.panel, panel: true, source }) });
}

const loadedModules = new Map();

function packageOf(name) {
  const sep = name.indexOf("::");
  return sep === -1 ? name : name.slice(0, sep);
}

// All kinds of views use the same web module and stylesheets.
export async function loadViews(panelViews, headerViews, overlayViews = []) {
  const modulesToLoad = new Map(); // packageName → web
  for (const { name, implementation, web, kind } of [...panelViews, ...headerViews, ...overlayViews]) {
    if (!kind || !web) continue;
    const packageName = packageOf(implementation ?? name);
    if (!loadedModules.has(packageName)) modulesToLoad.set(packageName, web);
  }

  if (modulesToLoad.size) {
    await window.wguiPanels?.allow(Object.fromEntries(modulesToLoad));
    for (const packageName of modulesToLoad.keys()) {
      const base = new URL(`panels/${encodeURIComponent(packageName)}`, location.href).href;
      try {
        loadedModules.set(packageName, await import(/* @vite-ignore */ `${base}/panels.js`));
      } catch (failure) {
        console.warn(`panels of ${packageName} were not loaded`, failure);
      }
    }
  }

  const panelsChanged = reconcile(panels, panelViews, "panels", ({ kind }) => kind);
  const headerChanged = reconcile(titleBarWidgets, headerViews, "titleBarWidgets", ({ id }) => String(id));
  const floatingChanged = reconcile(floatingViews, overlayViews, "floatingViews", ({ kind }) => kind);
  if (panelsChanged || headerChanged || floatingChanged || !panelsLoaded.value) await loadStyles();
  panelsLoaded.value = true;
}

function reconcile(registry, views, exported, keyOf) {
  const next = new Map();
  for (const view of views) {
    const { name, implementation = name, kind } = view;
    if (!kind || !view.web) continue;
    const packageName = packageOf(implementation);
    const key = keyOf(view);
    if (next.has(key)) continue;
    const entries = loadedModules.get(packageName)?.[exported];
    const entry = Array.isArray(entries) && entries.find((candidate) => candidate.kind === kind);
    if (!entry || (!entry.view && (exported !== "panels" || !entry.frames))) {
      console.warn(`'${implementation}' was not found in the ${exported} export of ${packageName}/panels.js`);
      continue;
    }
    next.set(key, { entry, packageName });
  }

  let changed = false;
  for (const key of Object.keys(registry)) {
    if (next.has(key)) continue;
    delete registry[key];
    changed = true;
  }
  const ordered = exported === "panels" ? [...next].sort(([, a], [, b]) =>
    (a.entry.title ?? a.entry.kind).localeCompare(b.entry.title ?? b.entry.kind)) : next;
  for (const [key, { entry, packageName }] of ordered) {
    if (registry[key]?.packageName === packageName && registry[key].kind === entry.kind) continue;
    registry[key] = markRaw({ ...entry, packageName, view: entry.view ?? framesView(entry.frames) });
    changed = true;
  }
  return changed;
}
