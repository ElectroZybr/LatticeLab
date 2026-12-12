// Builds the panels of another package: WGUI_PANELS is its web folder with panels.ts (or legacy panels.js),
// WGUI_PANELS_OUT the output.
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { defineConfig } from "vite";
import vue from "@vitejs/plugin-vue";

const root = process.env.WGUI_PANELS;
const out = process.env.WGUI_PANELS_OUT;
if (!root || !out) throw new Error("WGUI_PANELS and WGUI_PANELS_OUT must name the web folder of a package and the output");
const here = path.dirname(fileURLToPath(import.meta.url));
const shared = ["vue", "wgui"];
const entry = ["panels.ts", "panels.js"].map((name) => path.join(root, name)).find((file) => fs.existsSync(file));
if (!entry) throw new Error(`${root} has no panels.ts`);

// A package keeps no node_modules of its own: other bare imports resolve from the ones of Wgui.
const fromWgui = {
  name: "wgui-modules",
  enforce: "pre",
  resolveId(id, importer) {
    if (!importer || shared.includes(id) || id.startsWith(".") || id.startsWith("\0") || path.isAbsolute(id)) return null;
    return this.resolve(id, path.join(here, "package.json"), { skipSelf: true });
  },
};

export default defineConfig({
  root,
  plugins: [fromWgui, vue()],
  build: {
    target: "es2022",
    outDir: out,
    emptyOutDir: true,
    lib: { entry, formats: ["es"], fileName: () => "panels.js" },
    rollupOptions: { external: shared },
  },
});
