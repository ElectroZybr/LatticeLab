import { defineConfig } from "vite";
import vue from "@vitejs/plugin-vue";

export default defineConfig({
  base: "./",
  plugins: [vue()],
  build: { target: "es2022", rollupOptions: { input: ["index.html", "popout.html"] } },
});
