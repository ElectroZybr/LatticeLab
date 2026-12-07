import { createApp } from "vue";
import "./vendor.css";
import App from "./App.vue";
import { loadStyles, themeWindow } from "./theme.js";
import { localeWindow } from "./locale.js";

async function start() {
  themeWindow(window);
  localeWindow(window);
  if (window.wguiStyles) await loadStyles();
  else {
    await import("../../config/style.css");
    await import("../../config/theme/style/standard.css");
  }
  createApp(App).mount("#root");
}

void start();
