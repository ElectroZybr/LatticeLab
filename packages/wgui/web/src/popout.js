// Dockview lays out the grid of an opened window by window.innerHeight; the grid here sits under the title bar.
const fullHeight = Object.getOwnPropertyDescriptor(window, "innerHeight").get.bind(window);
const titlebar = () => parseFloat(getComputedStyle(document.documentElement).getPropertyValue("--titlebar-height")) || 0;
Object.defineProperty(window, "innerHeight", { configurable: true, get: () => fullHeight() - titlebar() });
