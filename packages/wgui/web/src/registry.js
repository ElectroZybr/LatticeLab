// Panels come from packages: each panel is declared as a PanelView component, while a package's panels share one
// built web module (`panels.js`) so shared state survives across panels. Wgui has no panels of its own.
import { computed, h, markRaw, reactive, ref } from "vue";
import FrameView from "./FrameView.vue";
import { loadStyles } from "./theme.js";

export const panels = reactive({});
export const panelsLoaded = ref(false);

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

const loadedModules = new Map(); // packageName → [{ kind, ... }]

function packageOf(name) {
  const sep = name.indexOf("::");
  return sep === -1 ? name : name.slice(0, sep);
}

// `views` is [{ name, web, kind }]: each entry is a PanelView implementation; Electron serves each package's `web`
// folder under wgui://app/panels/<packageName>/.
export async function loadPanels(views) {
  const activeKinds = new Map(); // kind → packageName
  const modulesToLoad = new Map(); // packageName → web
  for (const { name, web, kind } of views) {
    if (!kind || !web) continue;
    const packageName = packageOf(name);
    activeKinds.set(kind, packageName);
    if (!loadedModules.has(packageName)) modulesToLoad.set(packageName, web);
  }

  let changed = false;
  for (const kind of Object.keys(panels)) {
    if (activeKinds.has(kind)) continue;
    delete panels[kind];
    changed = true;
  }

  if (modulesToLoad.size) {
    await window.wguiPanels?.allow(Object.fromEntries(modulesToLoad));
    for (const packageName of modulesToLoad.keys()) {
      const base = new URL(`panels/${encodeURIComponent(packageName)}`, location.href).href;
      try {
        const module = await import(/* @vite-ignore */ `${base}/panels.js`);
        loadedModules.set(packageName, Array.isArray(module.panels) ? module.panels : []);
      } catch (failure) {
        console.warn(`panels of ${packageName} were not loaded`, failure);
      }
    }
  }

  const found = [];
  for (const [kind, packageName] of activeKinds) {
    if (panels[kind]) continue;
    const entry = loadedModules.get(packageName)?.find((panel) => panel.kind === kind);
    if (!entry) {
      console.warn(`panel '${kind}' was not found in ${packageName}/panels.js`);
      continue;
    }
    found.push({ ...entry, packageName });
  }
  if (found.length) {
    for (const panel of found.sort((a, b) => a.title.localeCompare(b.title)))
      panels[panel.kind] = markRaw({ ...panel, view: panel.view ?? framesView(panel.frames) });
    changed = true;
  }

  if (changed || !panelsLoaded.value) await loadStyles();
  panelsLoaded.value = true;
}
