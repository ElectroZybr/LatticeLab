function parseHex(value) {
  if (typeof value !== "string") return null;
  const trimmed = value.trim();
  if (!/^#[0-9a-fA-F]{6}$/.test(trimmed)) return null;
  return {
    hex: trimmed.toLowerCase(),
    r: parseInt(trimmed.slice(1, 3), 16),
    g: parseInt(trimmed.slice(3, 5), 16),
    b: parseInt(trimmed.slice(5, 7), 16),
  };
}

function isSimpleColor(value) {
  if (typeof value !== "string") return false;
  const trimmed = value.trim();
  return /^transparent$/i.test(trimmed) ||
    /^#(?:[0-9a-fA-F]{3}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/.test(trimmed) ||
    /^rgba?\(\s*\d+[\s,]+\d+[\s,]+\d+(?:[\s,/]+[\d.]+%?)?\s*\)$/.test(trimmed);
}

function pickColor(read, names, fallback) {
  for (const name of names) {
    const raw = read(name)?.trim();
    if (raw && isSimpleColor(raw)) return raw;
  }
  return fallback;
}

function withAlpha(color, alpha, fallback) {
  const parsed = parseHex(color);
  if (!parsed) return fallback;
  return `rgba(${parsed.r}, ${parsed.g}, ${parsed.b}, ${alpha})`;
}

function isLightColor(color) {
  const parsed = parseHex(color);
  if (!parsed) return false;
  return (0.2126 * parsed.r + 0.7152 * parsed.g + 0.0722 * parsed.b) / 255 > 0.5;
}

function parseFontSize(raw, fallback = 13) {
  const numeric = Number.parseFloat(raw);
  return Number.isFinite(numeric) && numeric >= 8 && numeric <= 48 ? numeric : fallback;
}

export function buildTerminalTheme(readProp, selection) {
  const read = typeof readProp === "function" ? readProp : (name) => readProp?.[name] ?? "";
  const bg = pickColor(read, ["--bg", "--palette-bg"], "#1b1b1f");
  const rawTerminalBg = pickColor(read, ["--terminal-bg"], bg);
  const terminalBg = /^transparent$/i.test(rawTerminalBg) ? "rgba(0, 0, 0, 0)" : rawTerminalBg;
  const light = isLightColor(bg) || read("color-scheme")?.trim() === "light";
  const fg = pickColor(read, ["--text", "--palette-light"], light ? "#1f2328" : "#e6edf3");
  const accent = pickColor(read, ["--accent", "--palette-acc"], "#42b883");
  const heading = pickColor(read, ["--heading", "--palette-a2"], "#17a7cc");
  const name = pickColor(read, ["--name", "--palette-a"], "#bb9af7");
  const ok = pickColor(read, ["--ok", "--palette-ok"], "#28d08a");
  const warning = pickColor(read, ["--warning", "--palette-wrn"], light ? "#b58900" : "#ffff55");
  const danger = pickColor(read, ["--danger", "--palette-err"], "#e35d5d");
  const muted = pickColor(read, ["--palette-mut", "--palette-mut2"], light ? "#6e7781" : "#6e7681");

  const fontRaw = read("--font-mono")?.trim();
  const fontFamily = fontRaw || '"Roboto Mono", "JetBrains Mono", "Fira Code", monospace';
  const fontSize = parseFontSize(read("--terminal-font-size") || read("font-size"), 13);

  return {
    fontFamily,
    fontSize,
    theme: {
      background: terminalBg,
      foreground: fg,
      cursor: accent,
      cursorAccent: bg,
      selectionBackground: selection.backgroundColor,
      selectionForeground: selection.color,
      scrollbarSliderBackground: withAlpha(fg, 0.23, "rgba(230, 237, 243, 0.23)"),
      scrollbarSliderHoverBackground: withAlpha(fg, 0.23, "rgba(230, 237, 243, 0.23)"),
      scrollbarSliderActiveBackground: withAlpha(fg, 0.23, "rgba(230, 237, 243, 0.23)"),
      black: light ? "#24292f" : "#1b1b1f",
      red: danger,
      green: ok,
      yellow: warning,
      blue: heading,
      magenta: name,
      cyan: accent,
      white: light ? "#57606a" : "#d0d7de",
      brightBlack: muted,
      brightRed: danger,
      brightGreen: ok,
      brightYellow: warning,
      brightBlue: heading,
      brightMagenta: name,
      brightCyan: accent,
      brightWhite: fg,
    },
  };
}
