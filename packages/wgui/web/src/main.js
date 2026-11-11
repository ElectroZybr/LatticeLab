import { createApp } from "vue";
import "dockview-vue/dist/styles/dockview.css";
import "./style.css";
import App from "./App.vue";
import { themeWindow } from "./theme.js";

themeWindow(window);

createApp(App).mount("#root");
