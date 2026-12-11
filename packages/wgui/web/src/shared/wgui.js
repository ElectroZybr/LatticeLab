// What panels of other packages use from the workspace: `import { client, useClient } from "wgui"`.
export { LatticeClient } from "../../packages/lattice-sdk/src/index.ts";
export { client } from "../client.js";
export { useClient } from "../useClient.js";
export { revealPanel, setPanelStatus, setPanelTitle } from "../registry.js";
export { default as ColorSwatch } from "../controls/ColorSwatch.vue";
export { default as ContextMenu } from "../controls/ContextMenu.vue";
export { activeContextMenu, closeContextMenu, normalizeLinkPath, openContextMenu, readClipboardText, registerContextMenu, useContextTarget, writeClipboardText } from "../controls/contextMenu.js";
export { effectiveBind, formatShortcut, isMac, matchesExpression, WebNavVerbs } from "../controls/keybinds.js";
export { default as FloatingPanel } from "../controls/FloatingPanel.vue";
export { default as NumberDrag } from "../controls/NumberDrag.vue";
export { default as NumberSlider } from "../controls/NumberSlider.vue";
export { default as Select } from "../controls/Select.vue";
export { default as MenuPopup } from "../TitleBarPopup.vue";
export { default as ValueInput } from "../controls/ValueInput.vue";
export { formatValue, hexColor, parseInput } from "../controls/format.js";
export { dragSensitivity, dragStep, sliderStep, stepPercent, stepUnits } from "../controls/numberScale.js";
export { paletteColors, themeVersion } from "../theme.js";
export { locale, locales, panelTitle, useLocale } from "../locale.js";
export { default as Icon } from "../Icon.vue";
export { hasIcon, iconsLoaded, iconsRevision, resolveIcon } from "../icons.js";
export { moveFocusWithin, usePanelFocus } from "../panelFocus.js";
export { rowControlsOf, stepRowControl, useRowNavigation } from "../rowNavigation.js";
export { saveFileDialog } from "../dialog.js";
export function notifySystem(options) {
  globalThis.window?.wguiNotify?.show?.(options);
}
// The frames of a source drawn on the GPU, with its settings over them.
export { default as FrameView } from "../FrameView.vue";
