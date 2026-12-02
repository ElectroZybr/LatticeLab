import { parseInput, sliderStep } from "wgui";

export const isNumeric = (type) => type === "int" || type === "float";
export const vectorSize = (type) => ({ vec2: 2, vec3: 3, vec4: 4 })[type] ?? 0;

export function parseParamInput(text, type) {
  return text.trimStart().startsWith("&") ? text.trim() : parseInput(text, type);
}

export function paramSliderStep(rules, settings, integer) {
  return sliderStep(rules.min, rules.max, settings?.configuredStep || settings?.step, integer);
}
