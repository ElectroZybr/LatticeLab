export function formatFontFamily(name, fallback) {
  if (typeof name !== "string") return "";
  const trimmed = name.trim();
  if (!trimmed) return "";
  if (trimmed.includes(",")) return trimmed;
  return `${JSON.stringify(trimmed)}, ${fallback}`;
}

export function buildFontFaceCss(fonts, prefix, version = 0) {
  if (!Array.isArray(fonts) || !fonts.length) return "";
  return fonts
    .filter((font) => font?.name && font?.path && font?.format)
    .map((font) => {
      const encoded = font.path.split("/").map(encodeURIComponent).join("/");
      return `@font-face {\n  font-family: ${JSON.stringify(font.name)};\n  src: url("${prefix}${encoded}?v=${version}") format("${font.format}");\n  font-display: swap;\n}`;
    })
    .join("\n");
}
