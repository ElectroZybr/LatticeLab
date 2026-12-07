import test from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { resolveCaptureRect, resolveScreenshotTarget } from "../src/screenshot.js";

const require = createRequire(import.meta.url);
const { encodeBmp, encodeTga, encodeNativeImage } = require("../../electron/imageEncode.cjs");

const sampleWindows = [
  { name: "main", width: 1200, height: 800 },
  { name: "popout-1", width: 600, height: 400 },
];

const samplePanels = [
  { id: "tree-1", kind: "tree", window: "main", active: true, collapsed: false, rect: { x: 0, y: 32, width: 300, height: 400 } },
  { id: "inspector-1", kind: "inspector", window: "main", active: true, collapsed: false, rect: { x: 0, y: 432, width: 300, height: 368 } },
  { id: "packages-1", kind: "packages", window: "main", active: false, collapsed: false, rect: null },
  { id: "collapsed-1", kind: "telemetry", window: "main", active: true, collapsed: true, rect: null },
  { id: "terminal-1", kind: "terminal", window: "popout-1", active: true, collapsed: false, rect: { x: 0, y: 32, width: 600, height: 368 } },
  { id: "terminal-2", kind: "terminal", window: "main", active: true, collapsed: false, rect: { x: 300, y: 600, width: 900, height: 200 } },
];

test("resolveScreenshotTarget picks main/named windows, panel ids, unique kinds, and scoped targets", () => {
  assert.deepEqual(resolveScreenshotTarget({ target: "", windows: sampleWindows, panels: samplePanels }), { window: "main", rect: null });
  assert.deepEqual(resolveScreenshotTarget({ target: "popout-1", windows: sampleWindows, panels: samplePanels }), { window: "popout-1", rect: null });
  assert.deepEqual(resolveScreenshotTarget({ target: "inspector", windows: sampleWindows, panels: samplePanels }), {
    window: "main",
    rect: { x: 0, y: 432, width: 300, height: 368 },
  });
  assert.deepEqual(resolveScreenshotTarget({ target: "tree-1", windows: sampleWindows, panels: samplePanels }), {
    window: "main",
    rect: { x: 0, y: 32, width: 300, height: 400 },
  });
  assert.deepEqual(resolveScreenshotTarget({ target: "popout-1:terminal", windows: sampleWindows, panels: samplePanels }), {
    window: "popout-1",
    rect: { x: 0, y: 32, width: 600, height: 368 },
  });
});

test("resolveScreenshotTarget rejects ambiguous, hidden, and unknown targets", () => {
  assert.throws(
    () => resolveScreenshotTarget({ target: "terminal", windows: sampleWindows, panels: samplePanels }),
    /Ambiguous panel kind 'terminal': terminal-1, terminal-2/,
  );
  assert.throws(
    () => resolveScreenshotTarget({ target: "packages-1", windows: sampleWindows, panels: samplePanels }),
    /Panel 'packages-1' is not visible/,
  );
  assert.throws(
    () => resolveScreenshotTarget({ target: "collapsed-1", windows: sampleWindows, panels: samplePanels }),
    /Panel 'collapsed-1' is not visible/,
  );
  assert.throws(
    () => resolveScreenshotTarget({ target: "missing", windows: sampleWindows, panels: samplePanels }),
    /Unknown screenshot target 'missing'/,
  );
});

test("resolveCaptureRect composes offsets, crops, clamps, and rejects out-of-bounds", () => {
  const viewport = { width: 1200, height: 800 };
  assert.equal(resolveCaptureRect(null, null, viewport), null);
  assert.deepEqual(
    resolveCaptureRect({ x: 100, y: 50, width: 400, height: 300 }, null, viewport),
    { x: 100, y: 50, width: 400, height: 300 },
  );
  assert.deepEqual(
    resolveCaptureRect({ x: 100, y: 50, width: 400, height: 300 }, { x: 10, y: 20, width: 150, height: 80 }, viewport),
    { x: 110, y: 70, width: 150, height: 80 },
  );
  assert.deepEqual(
    resolveCaptureRect(null, { x: -20, y: 750, width: 200, height: 100 }, viewport),
    { x: 0, y: 750, width: 180, height: 50 },
  );
  assert.throws(
    () => resolveCaptureRect(null, { x: 1300, y: 0, width: 50, height: 50 }, viewport),
    /outside window bounds/,
  );
});

test("encodeBmp and encodeTga produce valid BGRA image headers and scanline order", () => {
  // 2x2 BGRA: row 0 = blue, green; row 1 = red, white
  const bgra = Buffer.from([
    255, 0, 0, 255, 0, 255, 0, 255,
    0, 0, 255, 255, 255, 255, 255, 255,
  ]);

  const bmp = encodeBmp(bgra, 2, 2);
  assert.equal(bmp.toString("ascii", 0, 2), "BM");
  assert.equal(bmp.readUInt32LE(2), 54 + 16);
  assert.equal(bmp.readInt32LE(18), 2);
  assert.equal(bmp.readInt32LE(22), 2);
  // BMP stores bottom row first (row 1 = red pixel first).
  assert.deepEqual([...bmp.subarray(54, 58)], [0, 0, 255, 255]);
  assert.deepEqual([...bmp.subarray(62, 66)], [255, 0, 0, 255]);

  const tga = encodeTga(bgra, 2, 2);
  assert.equal(tga[2], 2);
  assert.equal(tga.readUInt16LE(12), 2);
  assert.equal(tga.readUInt16LE(14), 2);
  assert.equal(tga[16], 32);
  assert.equal(tga[17], 0x28);
  // TGA with top-left origin keeps row 0 first.
  assert.deepEqual([...tga.subarray(18, 22)], [255, 0, 0, 255]);

  const fakeImage = {
    isEmpty: () => false,
    getSize: () => ({ width: 2, height: 2 }),
    toPNG: () => Buffer.from("png-data"),
    toJPEG: (q) => Buffer.from(`jpg-${q}`),
    toBitmap: () => bgra,
  };
  assert.equal(encodeNativeImage(fakeImage, "/tmp/shot.png").buffer.toString(), "png-data");
  assert.equal(encodeNativeImage(fakeImage, "/tmp/shot.JPEG", 85).buffer.toString(), "jpg-85");
  assert.equal(encodeNativeImage(fakeImage, "/tmp/shot.bmp").buffer.toString("ascii", 0, 2), "BM");
  assert.equal(encodeNativeImage(fakeImage, "/tmp/shot.tga").buffer[2], 2);
  assert.throws(() => encodeNativeImage(fakeImage, "/tmp/shot.gif"), /Unsupported image extension/);
});
