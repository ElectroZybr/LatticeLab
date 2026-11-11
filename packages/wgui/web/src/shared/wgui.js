// What panels of other packages use from the workspace: `import { client, useClient } from "wgui"`.
export { client } from "../client.js";
export { useClient } from "../useClient.js";
// Editors of a parameter by its type and rules, as the inspector shows them.
export { default as ParamRow } from "../controls/ParamRow.vue";
export { default as ParamEditor } from "../controls/ParamEditor.vue";
export { formatValue, parseInput } from "../controls/format.js";
// The user's values against the configuration (Serialization, by agreement): ↺ and variants made of them.
export { overrides, revert, saveVariant } from "../config.js";
// The frames of a source drawn on the GPU, with its settings over them.
export { default as FrameView } from "../FrameView.vue";
