import assert from "node:assert/strict";
import { test } from "node:test";
import { lookChanges, terminalLook } from "../../../terminal-wgui/web/terminal.ts";

function toRgba(raw) {
  const value = raw.trim();
  if (!value) return "";
  if (value === "transparent") return "rgba(0, 0, 0, 0)";
  const hex = value.match(/^#([0-9a-f]{6})$/i);
  if (hex) {
    const n = Number.parseInt(hex[1], 16);
    return `rgba(${(n >> 16) & 255}, ${(n >> 8) & 255}, ${n & 255}, 1)`;
  }
  const rgba = value.match(/^rgba?\(\s*([\d.]+)\s*,\s*([\d.]+)\s*,\s*([\d.]+)(?:\s*,\s*([\d.]+))?\s*\)$/);
  if (rgba) return `rgba(${rgba[1]}, ${rgba[2]}, ${rgba[3]}, ${rgba[4] ?? 1})`;
  return value;
}

function makeCss(vars, selection) {
  return {
    variable: (name) => (vars[name] ?? "").trim(),
    color: (value) => toRgba(value),
    selection: { background: toRgba(selection.background), color: toRgba(selection.color) },
  };
}

test("terminalLook maps dark, light, and transparent Theme CSS variables to xterm options", () => {
  const dark = terminalLook(makeCss({
    "--bg": "#1e1e2e",
    "--text": "#cdd6f4",
    "--accent": "#89b4fa",
    "--heading": "#74c7ec",
    "--name": "#cba6f7",
    "--ok": "#a6e3a1",
    "--warning": "#f9e2af",
    "--danger": "#f38ba8",
    "--palette-mut": "#6c7086",
    "--font-mono": '"JetBrains Mono", monospace',
  }, { background: "rgba(116, 199, 236, 0.88)", color: "rgb(0, 0, 0)" }));
  assert.equal(dark.theme.background, toRgba("#1e1e2e"));
  assert.equal(dark.theme.foreground, toRgba("#cdd6f4"));
  assert.equal(dark.theme.cursor, toRgba("#89b4fa"));
  assert.equal(dark.theme.red, toRgba("#f38ba8"));
  assert.equal(dark.theme.green, toRgba("#a6e3a1"));
  assert.equal(dark.theme.selectionBackground, "rgba(116, 199, 236, 0.88)");
  assert.equal(dark.theme.selectionForeground, "rgba(0, 0, 0, 1)");
  assert.equal(dark.fontFamily, '"JetBrains Mono", monospace');

  const light = terminalLook(makeCss({
    "--bg": "#eff1f5",
    "--text": "#4c4f69",
    "--accent": "#1e66f5",
    "--danger": "#d20f39",
    "--ok": "#40a02b",
    "color-scheme": "light",
  }, { background: "rgba(7, 102, 120, 0.88)", color: "rgb(255, 255, 255)" }));
  assert.equal(light.theme.background, toRgba("#eff1f5"));
  assert.equal(light.theme.foreground, toRgba("#4c4f69"));
  assert.equal(light.theme.selectionBackground, "rgba(7, 102, 120, 0.88)");
  assert.equal(light.theme.selectionForeground, "rgba(255, 255, 255, 1)");
  assert.equal(light.theme.black, "#24292f");

  const transparent = terminalLook(makeCss({
    "--bg": "#eff1f5",
    "--text": "#4c4f69",
    "--terminal-bg": "transparent",
  }, { background: "rgba(7, 102, 120, 0.88)", color: "rgb(255, 255, 255)" }));
  assert.equal(transparent.theme.background, "rgba(0, 0, 0, 0)");
  assert.equal(transparent.theme.cursorAccent, toRgba("#eff1f5"));
  assert.equal(transparent.theme.black, "#24292f");

  const translucent = terminalLook(makeCss({
    "--bg": "#1e1e2e",
    "--text": "#cdd6f4",
    "--terminal-bg": "rgba(0, 0, 0, 0)",
  }, { background: "rgba(116, 199, 236, 0.88)", color: "rgb(0, 0, 0)" }));
  assert.equal(translucent.theme.background, "rgba(0, 0, 0, 0)");
  assert.equal(translucent.theme.cursorAccent, toRgba("#1e1e2e"));

  assert.deepEqual(lookChanges(dark, dark), { theme: false, font: false });
  assert.deepEqual(lookChanges(light, dark), { theme: true, font: true });
});
