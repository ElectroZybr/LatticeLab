import type { LatticeValue, ParamRules } from "../../../packages/lattice-sdk/src/index.ts";
import { parseInput } from "../../controls/format.js";
import { sliderStep } from "../../controls/numberScale.js";
import { messageOf } from "../mirror.ts";
import type { NumericSettingsData, ParamErrorInfo } from "./types.ts";

const VectorSizes: Record<string, number> = { vec2: 2, vec3: 3, vec4: 4 };

export const axes = ["x", "y", "z", "w"] as const;
export const isScalar = (type: string | undefined): boolean => type === "int" || type === "float";
export const vectorSize = (type: string | undefined): number => (type ? VectorSizes[type] ?? 0 : 0);
export const isNumeric = (type: string | undefined): boolean => isScalar(type) || vectorSize(type) > 0;

export function parseParamInput(text: string, type: string): LatticeValue {
  return text.trimStart().startsWith("&") ? text.trim() : (parseInput(text, type) as LatticeValue);
}

export function paramSliderStep(
  rules: ParamRules | undefined,
  settings: NumericSettingsData | null | undefined,
  integer: boolean,
): number {
  return sliderStep(rules?.min, rules?.max, settings?.configuredStep || settings?.step, integer);
}

export function toParamError(failure: unknown): ParamErrorInfo {
  if (typeof failure === "object" && failure !== null) {
    const record = failure as { code?: unknown; message?: unknown; expected?: unknown };
    return {
      code: typeof record.code === "string" ? record.code : undefined,
      message: messageOf(failure),
      expected: Array.isArray(record.expected) ? record.expected.map(String) : undefined,
    };
  }
  return { message: String(failure) };
}
