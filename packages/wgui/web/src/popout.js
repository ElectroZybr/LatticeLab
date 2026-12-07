import { cssLength } from "./cssLength.js";

// Dockview lays out the grid of an opened window by window.innerHeight; the grid here sits under the title bar.
const fullHeight = Object.getOwnPropertyDescriptor(window, "innerHeight").get.bind(window);
const titlebar = () => cssLength(document.body, "--window-header-height", "--titlebar-height") || 0;
Object.defineProperty(window, "innerHeight", { configurable: true, get: () => fullHeight() - titlebar() });
