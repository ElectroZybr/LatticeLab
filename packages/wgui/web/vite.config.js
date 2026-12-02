import { fileURLToPath } from "node:url";
import { defineConfig, searchForWorkspaceRoot } from "vite";
import vue from "@vitejs/plugin-vue";

// The shared modules keep fixed names and every export: the import map of index.html points panel packages at them.
const shared = { vue: "src/shared/vue.js", wgui: "src/shared/wgui.js" };

export default defineConfig({
  base: "./",
  plugins: [vue()],
  server: {
    fs: { allow: [searchForWorkspaceRoot(process.cwd()), fileURLToPath(new URL("../config", import.meta.url))] },
  },
  build: {
    target: "es2022",
    // xmake builds into the application root; by hand the page lands in dist.
    outDir: process.env.WGUI_WEB_OUT ?? "dist",
    emptyOutDir: true,
    rollupOptions: {
      input: { index: "index.html", popout: "popout.html", ...shared },
      preserveEntrySignatures: "strict",
      output: { entryFileNames: (chunk) => (chunk.name in shared ? "shared/[name].js" : "assets/[name]-[hash].js") },
    },
  },
});
