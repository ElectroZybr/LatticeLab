// Panels come from packages: each set the runtime reports is a module that exports `panels`; Wgui has none of its own.
import { computed, h, markRaw, reactive, ref } from "vue";
import FrameView from "./FrameView.vue";
import { loadStyles } from "./theme.js";

export const panels = reactive({});
export const panelsLoaded = ref(false);

// The panel that shows through the empty places of a window.
export const underlay = computed(() => Object.values(panels).find((panel) => panel.underlay));

export const PanelMinimum = { width: 160, height: 100 };

// A panel of a package may be only `frames`: the implementation of FrameSourceAPI whose frames it shows.
function framesView(source) {
  return markRaw({ props: { panel: String }, setup: (props) => () => h(FrameView, { area: props.panel, panel: true, source }) });
}

// `sets` is [{ name, web }]: Electron serves only the folders named here, under wgui://app/panels/<name>/.
export async function loadPanels(sets) {
  await window.wguiPanels?.allow(Object.fromEntries(sets.map(({ name, web }) => [name, web])));
  const found = [];
  for (const { name } of sets) {
    const base = new URL(`panels/${encodeURIComponent(name)}`, location.href).href;
    try {
      const module = await import(/* @vite-ignore */ `${base}/panels.js`);
      found.push(...module.panels.map((panel) => ({ ...panel, packageName: name })));
    } catch (failure) {
      console.warn(`panels of ${name} were not loaded`, failure);
    }
  }
  for (const panel of found.sort((a, b) => a.title.localeCompare(b.title))) {
    if (panels[panel.kind]) console.warn(`panel ${panel.kind} is declared twice`);
    else panels[panel.kind] = markRaw({ ...panel, view: panel.view ?? framesView(panel.frames) });
  }
  await loadStyles();
  panelsLoaded.value = true;
}
