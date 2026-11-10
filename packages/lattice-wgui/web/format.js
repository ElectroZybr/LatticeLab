export const isNumeric = (type) => type === "int" || type === "float";
export const vectorSize = (type) => ({ vec2: 2, vec3: 3, vec4: 4 })[type] ?? 0;

export function parseInput(text, type) {
  if (type === "string") return text;
  const number = Number(text);
  if (text.trim() === "" || !Number.isFinite(number) || (type === "int" && !Number.isInteger(number)))
    throw { message: "Некорректное число" };
  return number;
}

export function formatValue(value, type) {
  if (value === null || value === undefined) return "";
  if (isNumeric(type) && !Number.isInteger(value)) return String(+value.toPrecision(7));
  return String(value);
}
