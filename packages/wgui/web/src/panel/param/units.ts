import type { LatticeValue, ParamRules } from "../../../packages/lattice-sdk/src/index.ts";
import type { UnitMetadata, UnitPick, UnitSelection } from "./types.ts";

interface ScaleOffset {
  scale?: number;
  offset?: number;
}

export function resolveUnitSelection(baseInfo: UnitMetadata | null | undefined, symbol: string | undefined): UnitPick | null {
  if (!symbol || !baseInfo?.units?.length) return null;
  const exact = baseInfo.units.find((u) => u.symbol === symbol || u.display === symbol);
  if (exact) return { base: exact.symbol, prefix: "" };
  const prefixes = baseInfo.prefixes ?? [];
  for (const unit of baseInfo.units) {
    if (!unit.families?.length) continue;
    const unitDisp = unit.display || unit.symbol;
    for (const prefix of prefixes) {
      if (!prefix.family || !unit.families.includes(prefix.family)) continue;
      const prefDisp = prefix.display || prefix.symbol;
      if (`${prefix.symbol}${unit.symbol}` === symbol || `${prefDisp}${unitDisp}` === symbol) {
        return { base: unit.symbol, prefix: prefix.symbol };
      }
    }
  }
  return null;
}

export function resolveDisplayUnit(
  baseInfo: UnitMetadata | null | undefined,
  savedSymbol: string | undefined,
  picked: UnitPick | null,
): UnitSelection | null {
  if (!baseInfo) return null;
  const units = baseInfo.units ?? [];
  if (!units.length) {
    return {
      base: baseInfo.symbol,
      prefix: "",
      symbol: baseInfo.symbol,
      name: baseInfo.name,
      scale: baseInfo.scale ?? 1,
      offset: baseInfo.offset ?? 0,
    };
  }
  const chosen = picked ?? resolveUnitSelection(baseInfo, savedSymbol);
  const targetBase = chosen?.base ?? baseInfo.displayBase;
  const unitObj = units.find((u) => u.symbol === targetBase) ?? units[0]!;
  const targetPrefix = chosen
    ? chosen.prefix
    : (unitObj.symbol === targetBase ? (baseInfo.displayPrefix ?? "") : "");
  const prefObj = targetPrefix
    ? (baseInfo.prefixes ?? []).find((p) => p.symbol === targetPrefix && p.family && unitObj.families?.includes(p.family))
    : null;
  const unitSym = unitObj.display || unitObj.symbol;
  return {
    base: unitObj.symbol,
    prefix: prefObj ? prefObj.symbol : "",
    symbol: prefObj ? `${prefObj.display || prefObj.symbol}${unitSym}` : unitSym,
    name: prefObj ? `${prefObj.name}${unitObj.name}` : unitObj.name,
    scale: prefObj ? unitObj.scale * prefObj.scale : unitObj.scale,
    offset: unitObj.offset ?? 0,
  };
}

export function isConvertingUnit(
  nativeUnit: UnitMetadata | null | undefined,
  display: UnitSelection | null | undefined,
): boolean {
  if (!nativeUnit || !display) return false;
  return display.scale !== (nativeUnit.scale ?? 1) || display.offset !== (nativeUnit.offset ?? 0);
}

export function convertScalar(value: number, from: ScaleOffset, to: ScaleOffset): number {
  const fromScale = from.scale ?? 1;
  const fromOffset = from.offset ?? 0;
  const toScale = to.scale ?? 1;
  const toOffset = to.offset ?? 0;
  if (!Number.isFinite(value) || (fromScale === toScale && fromOffset === toOffset)) return value;
  return ((value * fromScale + fromOffset) - toOffset) / toScale;
}

export function toDisplayValue(
  value: LatticeValue | undefined,
  nativeUnit: UnitMetadata | null | undefined,
  display: UnitSelection | null | undefined,
): LatticeValue | undefined {
  if (!isConvertingUnit(nativeUnit, display) || !nativeUnit || !display) return value;
  if (Array.isArray(value)) {
    return value.map((item) => (typeof item === "number" ? convertScalar(item, nativeUnit, display) : item));
  }
  return typeof value === "number" ? convertScalar(value, nativeUnit, display) : value;
}

export function fromDisplayValue(
  value: LatticeValue,
  type: string | undefined,
  nativeUnit: UnitMetadata | null | undefined,
  display: UnitSelection | null | undefined,
): LatticeValue {
  if (!isConvertingUnit(nativeUnit, display) || !nativeUnit || !display) return value;
  const raw = Array.isArray(value)
    ? value.map((item) => (typeof item === "number" ? convertScalar(item, display, nativeUnit) : item))
    : typeof value === "number" ? convertScalar(value, display, nativeUnit) : value;
  if (type === "int" && typeof raw === "number") return Math.round(raw);
  return raw;
}

export function convertRulesRange(
  rules: ParamRules,
  effectiveRange: [number, number] | undefined,
  nativeUnit: UnitMetadata | null | undefined,
  display: UnitSelection | null | undefined,
): ParamRules {
  const base = effectiveRange ? { ...rules, min: effectiveRange[0], max: effectiveRange[1] } : rules;
  if (!isConvertingUnit(nativeUnit, display) || !nativeUnit || !display) return base;
  const next = { ...base };
  if (next.min != null) next.min = convertScalar(next.min, nativeUnit, display);
  if (next.max != null) next.max = convertScalar(next.max, nativeUnit, display);
  return next;
}
