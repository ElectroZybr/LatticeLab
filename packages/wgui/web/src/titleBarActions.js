import { Redo2, Undo2 } from "lucide-vue-next";

export const titleBarActionIcons = new Map([["undo", Undo2], ["redo", Redo2]]);

export function actionAvailable(enabledBy, value) {
  return enabledBy === undefined || value === true || (typeof value === "number" && value > 0);
}
