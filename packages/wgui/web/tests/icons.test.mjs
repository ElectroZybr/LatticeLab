import assert from "node:assert/strict";
import { test } from "node:test";
import {
  applyIconsPayload,
  hasIcon,
  iconAssetUrl,
  iconsLoaded,
  iconsRevision,
  normalizeIconName,
  resolveIcon,
  toPascalCase,
} from "../src/icons.js";

test("normalizeIconName and toPascalCase normalize separators and casing", () => {
  assert.equal(normalizeIconName("  /Package\\CLI/ "), "package/cli");
  assert.equal(toPascalCase("square-terminal"), "SquareTerminal");
  assert.equal(toPascalCase("undo-2"), "Undo2");
  assert.equal(toPascalCase("folder_tree"), "FolderTree");
});

test("iconAssetUrl encodes path segments and includes revision", () => {
  assert.equal(
    iconAssetUrl("packages/cli-wgui/config/wgui/icons/my icon.svg", 7),
    "/icons/packages/cli-wgui/config/wgui/icons/my%20icon.svg?v=7",
  );
});

test("resolveIcon resolves direct paths (with/without extension), masks, images, and Lucide icons", async () => {
  applyIconsPayload({
    revision: 4,
    icons: {
      "close": { kind: "mask", path: "user/config/wgui/icons/close.svg" },
      "package/lattice-wgui": { kind: "image", path: "config/wgui/icons/package/lattice-wgui.png" },
      "brand/logo": { kind: "image", path: "config/wgui/icons/brand/logo.color.svg" },
    },
  });

  assert.equal(iconsLoaded.value, true);
  assert.equal(iconsRevision.value, 4);

  // Builtin sync Lucide and aliases
  assert.equal(resolveIcon("cli")?.kind, "component");
  assert.equal(resolveIcon("undo")?.kind, "component");
  assert.equal(resolveIcon("split-horizontal")?.kind, "component");
  assert.equal(resolveIcon("lucide:folder-tree")?.kind, "component");

  // Direct Vue component passthrough
  const customComp = () => null;
  assert.deepEqual(resolveIcon(customComp), { kind: "component", component: customComp });

  // Catalog mask and image overrides resolved both by bare key and filename path
  assert.deepEqual(resolveIcon("close"), {
    kind: "mask",
    url: "/icons/user/config/wgui/icons/close.svg?v=4",
  });
  assert.deepEqual(resolveIcon("close.svg"), {
    kind: "mask",
    url: "/icons/user/config/wgui/icons/close.svg?v=4",
  });
  assert.deepEqual(resolveIcon("package/lattice-wgui"), {
    kind: "image",
    url: "/icons/config/wgui/icons/package/lattice-wgui.png?v=4",
  });
  assert.deepEqual(resolveIcon("Package\\Lattice-Wgui.png"), {
    kind: "image",
    url: "/icons/config/wgui/icons/package/lattice-wgui.png?v=4",
  });
  assert.deepEqual(resolveIcon("brand/logo.color.svg"), {
    kind: "image",
    url: "/icons/config/wgui/icons/brand/logo.color.svg?v=4",
  });

  // Missing asset path or unknown namespaced slot stays null
  assert.equal(resolveIcon("missing.png"), null);
  assert.equal(hasIcon("missing.png"), false);
  assert.equal(resolveIcon("package/nonexistent"), null);

  // Non-core Lucide icon triggers lazy chunk load and resolves once ready
  const before = resolveIcon("rocket");
  if (!before) {
    await new Promise((resolve) => setTimeout(resolve, 50));
  }
  const after = resolveIcon("rocket");
  assert.equal(after?.kind, "component");
});
