import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { test } from "node:test";
import { auditFile, checkRepo } from "../scripts/check-panels.mjs";

test("auditFile allows compliant vue, script, and css files", () => {
  const vue = `<script setup lang="ts">\nimport { FrameView, useParam } from "wgui";\n</script>\n<template><FrameView /></template>\n`;
  const css = `:scope .panel {\n  color: var(--text);\n  background: color-mix(in srgb, var(--bg) 90%, transparent);\n}\n`;
  assert.deepEqual(auditFile("packages/demo-wgui/web/Panel.vue", vue).errors, []);
  assert.deepEqual(auditFile("packages/demo-wgui/config/style.css", css).errors, []);
});

test("auditFile rejects line bloat, raw client calls, canvas2d, getComputedStyle, and hex css", () => {
  const longVue = `${"<div />\n".repeat(201)}`;
  assert.match(auditFile("packages/demo-wgui/web/Big.vue", longVue).errors[0], /lines=201 exceeds limit 200/);

  const rawVue = `<script setup lang="ts">\nclient.request("node", { id: 1 });\nclient.watch(1, () => {});\n</script>\n`;
  assert.match(auditFile("packages/demo-wgui/web/Raw.vue", rawVue).errors[0], /rawClient=2 exceeds limit 0/);

  const canvasJs = `const ctx = canvas.getContext("2d");\nconst s = getComputedStyle(el);\n`;
  const canvasAudit = auditFile("packages/demo-wgui/web/draw.ts", canvasJs);
  assert.equal(canvasAudit.errors.length, 2);
  assert.match(canvasAudit.errors[0], /canvas2d=1/);
  assert.match(canvasAudit.errors[1], /computedStyle=1/);

  const badCss = `:scope .a { color: #ff00aa; }\n`;
  assert.match(auditFile("packages/demo-wgui/config/style.css", badCss).errors[0], /hexColor=1 exceeds limit 0/);
});

test("auditFile rejects legacy client imports and JavaScript", () => {
  const legacy = `<script setup>\nimport { client, useClient } from "wgui";\n</script>\n`;
  const errors = auditFile("packages/demo-wgui/web/Old.vue", legacy).errors;
  assert.equal(errors.length, 2);
  assert.match(errors[0], /legacyClient=1 exceeds limit 0/);
  assert.match(errors[1], /javascript=1 exceeds limit 0/);
  assert.match(auditFile("packages/demo-wgui/web/panels.js", "export const panels = [];\n").errors[0], /javascript=1/);
});

test("checkRepo enforces ratchet ceilings on legacy files and notices shrinkage", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "wgui-gate-"));
  try {
    const pkgWeb = path.join(tmp, "packages", "legacy-wgui", "web");
    fs.mkdirSync(pkgWeb, { recursive: true });
    const file = path.join(pkgWeb, "Old.vue");
    fs.writeFileSync(file, `${"<div />\n".repeat(220)}`);

    const ratchet = { "packages/legacy-wgui/web/Old.vue": { lines: 220 } };
    const passRes = checkRepo({ rootDir: tmp, ratchet });
    assert.deepEqual(passRes.errors, []);
    assert.deepEqual(passRes.shrinkHints, []);

    fs.writeFileSync(file, `${"<div />\n".repeat(221)}`);
    const failRes = checkRepo({ rootDir: tmp, ratchet });
    assert.match(failRes.errors[0], /lines=221 exceeds limit 220/);

    fs.writeFileSync(file, `${"<div />\n".repeat(180)}`);
    const shrinkRes = checkRepo({ rootDir: tmp, ratchet });
    assert.deepEqual(shrinkRes.errors, []);
    assert.deepEqual(shrinkRes.shrinkHints, ["packages/legacy-wgui/web/Old.vue"]);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("auditFile and checkRepo enforce <= 250 lines and TS-only for packages/wgui/web/src/panel/", () => {
  const okSdk = `const ctx = canvas.getContext("2d");\nconst s = getComputedStyle(el);\n${"export const x = 1;\n".repeat(240)}`;
  assert.deepEqual(auditFile("packages/wgui/web/src/panel/demo.ts", okSdk).errors, []);

  const tooLong = `${"export const x = 1;\n".repeat(251)}`;
  assert.match(auditFile("packages/wgui/web/src/panel/big.ts", tooLong).errors[0], /lines=251 exceeds limit 250/);
  assert.match(auditFile("packages/wgui/web/src/panel/old.js", "export const x = 1;\n").errors[0], /javascript=1 exceeds limit 0/);

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "wgui-sdk-gate-"));
  try {
    const sdkDir = path.join(tmp, "packages", "wgui", "web", "src", "panel");
    fs.mkdirSync(sdkDir, { recursive: true });
    fs.writeFileSync(path.join(sdkDir, "Huge.vue"), `<script setup lang="ts">\n</script>\n${"<div />\n".repeat(250)}`);
    const res = checkRepo({ rootDir: tmp, ratchet: {} });
    assert.match(res.errors[0], /packages\/wgui\/web\/src\/panel\/Huge\.vue: lines=252 exceeds limit 250/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
