import assert from "node:assert/strict";
import { test } from "node:test";
import { cssLength } from "../src/cssLength.js";
import { buildFontFaceCss, formatFontFamily } from "../src/fontCss.js";
import { clampZoomPercent, stepZoomPercent, zoomFactorFromPercent } from "../src/zoom.js";

test("formatFontFamily returns empty for empty input, quotes single names, and passes stacks through", () => {
  assert.equal(formatFontFamily("", "system-ui, sans-serif"), "");
  assert.equal(formatFontFamily("   ", "system-ui, sans-serif"), "");
  assert.equal(formatFontFamily(null, "monospace"), "");
  assert.equal(formatFontFamily("Roboto Mono", "monospace"), '"Roboto Mono", monospace');
  assert.equal(formatFontFamily("  Fira Code ", "monospace"), '"Fira Code", monospace');
  assert.equal(formatFontFamily("Inter, Roboto, sans-serif", "system-ui"), "Inter, Roboto, sans-serif");
});

test("buildFontFaceCss generates escaped font-face rules with encoded URLs", () => {
  const css = buildFontFaceCss(
    [
      { name: "My Font", path: "config/theme/fonts/My Font.ttf", format: "truetype" },
      { name: "Mono", path: "user/config/theme/fonts/Mono.woff2", format: "woff2" },
    ],
    "wgui://app/fonts/",
    3,
  );
  assert.match(css, /font-family: "My Font";/);
  assert.match(css, /url\("wgui:\/\/app\/fonts\/config\/theme\/fonts\/My%20Font\.ttf\?v=3"\) format\("truetype"\)/);
  assert.match(css, /font-family: "Mono";/);
  assert.match(css, /url\("wgui:\/\/app\/fonts\/user\/config\/theme\/fonts\/Mono\.woff2\?v=3"\) format\("woff2"\)/);
  assert.equal(buildFontFaceCss([], "wgui://app/fonts/", 1), "");
});

test("zoom helpers clamp percent bounds, convert to Electron factor, and step along 10% grid", () => {
  assert.equal(clampZoomPercent(100), 100);
  assert.equal(clampZoomPercent(124.6), 125);
  assert.equal(clampZoomPercent(10), 50);
  assert.equal(clampZoomPercent(400), 250);
  assert.equal(clampZoomPercent(Number.NaN), 100);
  assert.equal(clampZoomPercent("125"), 100);

  assert.equal(zoomFactorFromPercent(125), 1.25);
  assert.equal(zoomFactorFromPercent(30), 0.5);

  assert.equal(stepZoomPercent(100, 1), 110);
  assert.equal(stepZoomPercent(100, -1), 90);
  assert.equal(stepZoomPercent(113, 1), 120);
  assert.equal(stepZoomPercent(113, -1), 110);
  assert.equal(stepZoomPercent(250, 1), 250);
  assert.equal(stepZoomPercent(50, -1), 50);
  assert.equal(stepZoomPercent(120, 0), 120);
});

test("cssLength resolves pixel literals directly, evaluates CSS math expressions via probe, and handles fallbacks", () => {
  let appended = 0;
  let removed = 0;
  const props = new Map([
    ["--dv-tabs-and-actions-container-height", "max(30px, calc(1rem + 17px))"],
    ["--titlebar-height", "28px"],
    ["--window-header-height", ""],
  ]);
  const doc = {
    createElement: (tag) => ({
      tag,
      style: {},
      remove() { ++removed; },
    }),
  };
  const view = {
    getComputedStyle: (target) => {
      if (target === element) return { getPropertyValue: (name) => props.get(name) ?? "" };
      return { height: target.style.height === "var(--dv-tabs-and-actions-container-height)" ? "30px" : "0px" };
    },
  };
  doc.defaultView = view;
  const element = {
    ownerDocument: doc,
    append() { ++appended; },
  };

  assert.equal(cssLength(element, "--window-header-height", "--titlebar-height"), 28);
  assert.equal(appended, 0);

  assert.equal(cssLength(element, "--dv-tabs-and-actions-container-height"), 30);
  assert.equal(appended, 1);
  assert.equal(removed, 1);

  assert.ok(Number.isNaN(cssLength(element, "--missing")));
  assert.ok(Number.isNaN(cssLength(null, "--titlebar-height")));
});
