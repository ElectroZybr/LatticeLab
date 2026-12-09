import assert from "node:assert/strict";
import { test } from "node:test";
import { buildTerminalTheme } from "../../../terminal-wgui/web/terminalTheme.js";

test("buildTerminalTheme maps dark and light Theme CSS variables to xterm options", () => {
  const dark = buildTerminalTheme({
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
  }, { backgroundColor: "rgba(116, 199, 236, 0.88)", color: "rgb(0, 0, 0)" });
  assert.equal(dark.theme.background, "#1e1e2e");
  assert.equal(dark.theme.foreground, "#cdd6f4");
  assert.equal(dark.theme.cursor, "#89b4fa");
  assert.equal(dark.theme.red, "#f38ba8");
  assert.equal(dark.theme.green, "#a6e3a1");
  assert.equal(dark.theme.selectionBackground, "rgba(116, 199, 236, 0.88)");
  assert.equal(dark.theme.selectionForeground, "rgb(0, 0, 0)");
  assert.equal(dark.fontFamily, '"JetBrains Mono", monospace');

  const light = buildTerminalTheme({
    "--bg": "#eff1f5",
    "--text": "#4c4f69",
    "--accent": "#1e66f5",
    "--danger": "#d20f39",
    "--ok": "#40a02b",
    "color-scheme": "light",
  }, { backgroundColor: "rgba(7, 102, 120, 0.88)", color: "rgb(255, 255, 255)" });
  assert.equal(light.theme.background, "#eff1f5");
  assert.equal(light.theme.foreground, "#4c4f69");
  assert.equal(light.theme.selectionBackground, "rgba(7, 102, 120, 0.88)");
  assert.equal(light.theme.selectionForeground, "rgb(255, 255, 255)");
  assert.equal(light.theme.black, "#24292f");

  const transparent = buildTerminalTheme({
    "--bg": "#eff1f5",
    "--text": "#4c4f69",
    "--terminal-bg": "transparent",
  }, { backgroundColor: "rgba(7, 102, 120, 0.88)", color: "rgb(255, 255, 255)" });
  assert.equal(transparent.theme.background, "rgba(0, 0, 0, 0)");
  assert.equal(transparent.theme.cursorAccent, "#eff1f5");
  assert.equal(transparent.theme.black, "#24292f");

  const translucent = buildTerminalTheme({
    "--bg": "#1e1e2e",
    "--text": "#cdd6f4",
    "--terminal-bg": "rgba(0, 0, 0, 0)",
  }, { backgroundColor: "rgba(116, 199, 236, 0.88)", color: "rgb(0, 0, 0)" });
  assert.equal(translucent.theme.background, "rgba(0, 0, 0, 0)");
  assert.equal(translucent.theme.cursorAccent, "#1e1e2e");
});
