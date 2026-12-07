// The scene of Graphics in the workspace: under the grid of a window, seen through its empty places, or in a panel
// with the camera of its viewport.
import ScenePanel, { panel as scene } from "./ScenePanel.vue";

export const panels = [{ ...scene, view: ScenePanel }];
