import { parseInput, sliderStep } from "wgui";

export const isScalar = (type) => type === "int" || type === "float";
export const vectorSize = (type) => ({ vec2: 2, vec3: 3, vec4: 4 })[type] ?? 0;
export const isNumeric = (type) => isScalar(type) || vectorSize(type) > 0;
export const axes = ["x", "y", "z", "w"];

export function parseParamInput(text, type) {
  return text.trimStart().startsWith("&") ? text.trim() : parseInput(text, type);
}

export function paramSliderStep(rules, settings, integer) {
  return sliderStep(rules.min, rules.max, settings?.configuredStep || settings?.step, integer);
}
