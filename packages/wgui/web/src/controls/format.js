import { translate } from "../locale.js";

export function parseInput(text, type) {
  if (type === "string") return text;
  const number = Number(text);
  if (text.trim() === "" || !Number.isFinite(number) || (type === "int" && !Number.isInteger(number)))
    throw { message: translate("wgui.controls", "number.invalid") };
  return number;
}

const MaxNumberChars = 14;

function formatScientific(value) {
  for (let digits = 6; digits >= 0; --digits) {
    const text = value.toExponential(digits).replace(/\.?0+e/, "e");
    if (text.length <= MaxNumberChars) return text;
  }
  return value.toExponential(0);
}

export function formatValue(value, type) {
  if (value === null || value === undefined) return "";
  if ((type === "int" || type === "float") && typeof value === "number" && Number.isFinite(value)) {
    const plain = Number.isInteger(value) ? String(value) : String(+value.toPrecision(7));
    return plain.length > MaxNumberChars ? formatScientific(value) : plain;
  }
  return String(value);
}

export function roundGesture(value, resolution) {
  if (!value || !Number.isFinite(value) || !(resolution > 0) || !Number.isFinite(resolution)) return value;
  // Keep one decimal place beyond the size of a step so rounding cannot erase a small gesture.
  const digits = Math.floor(Math.log10(Math.abs(value))) - Math.floor(Math.log10(resolution)) + 2;
  const rounded = Number(value.toPrecision(Math.max(1, Math.min(17, digits))));
  return Number.isFinite(rounded) ? rounded : value;
}

// The color of a param written as text: "#rrggbb", maybe followed by the flags of a style ("#7aa2f7 bold"); null
// for any other value. Lowercase, as the picker gives it.
export function hexColor(value) {
  const found = typeof value === "string" && /^(#[0-9a-f]{6})(\s|$)/i.exec(value);
  return found ? found[1].toLowerCase() : null;
}

// "#rrggbb" ↔ hue 0..360, saturation and value 0..1: what the picker moves.
export function hexToHsv(hex) {
  const [r, g, b] = [1, 3, 5].map((at) => parseInt(hex.slice(at, at + 2), 16) / 255);
  const max = Math.max(r, g, b), delta = max - Math.min(r, g, b);
  const h = !delta ? 0 : max === r ? ((g - b) / delta + 6) % 6 : max === g ? (b - r) / delta + 2 : (r - g) / delta + 4;
  return { h: h * 60, s: max ? delta / max : 0, v: max };
}

export function hsvToHex({ h, s, v }) {
  const channel = (n) => {
    const k = (n + h / 60) % 6;
    return Math.round(255 * (v - v * s * Math.max(0, Math.min(k, 4 - k, 1))));
  };
  return `#${[5, 3, 1].map((n) => channel(n).toString(16).padStart(2, "0")).join("")}`;
}
