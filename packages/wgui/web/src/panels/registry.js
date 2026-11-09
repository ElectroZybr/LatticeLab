// Every panel describes itself in its own file: a `panel` export next to the component adds it to the interface.
const modules = import.meta.glob("./*.vue", { eager: true });

export const panels = Object.fromEntries(
  Object.values(modules)
    .filter((module) => module.panel)
    .sort((a, b) => a.panel.title.localeCompare(b.panel.title))
    .map((module) => [module.panel.kind, { ...module.panel, view: module.default }]),
);

// The panel that shows through the empty places of a window.
export const underlay = Object.values(panels).find((panel) => panel.underlay);

export const PanelMinimum = { width: 160, height: 100 };
