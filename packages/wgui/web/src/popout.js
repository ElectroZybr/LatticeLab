// Dockview lays out the grid of an opened window by window.innerHeight; the grid here sits under the title bar.
const fullHeight = Object.getOwnPropertyDescriptor(window, "innerHeight").get.bind(window);
const titlebar = () => {
  const style = getComputedStyle(document.body);
  return parseFloat(style.getPropertyValue("--window-header-height") || style.getPropertyValue("--titlebar-height")) || 0;
};
Object.defineProperty(window, "innerHeight", { configurable: true, get: () => fullHeight() - titlebar() });
