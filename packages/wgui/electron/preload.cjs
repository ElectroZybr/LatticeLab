// The window has no system frame: the page draws its title bar and asks for these three actions.
const { contextBridge, ipcRenderer, sharedTexture } = require("electron");

contextBridge.exposeInMainWorld("wguiWindow", {
  minimize: () => ipcRenderer.send("wgui-window", "minimize"),
  maximize: () => ipcRenderer.send("wgui-window", "maximize"),
  close: () => ipcRenderer.send("wgui-window", "close"),
  show: () => ipcRenderer.send("wgui-window", "show"),
  restore: (state) => ipcRenderer.send("wgui-window-restore", state),
  setName: (name) => ipcRenderer.send("wgui-window-name", name),
  setZoom: (factor) => ipcRenderer.send("wgui-window-zoom", factor),
  onState: (callback) => {
    ipcRenderer.on("wgui-window-state", (_, state) => callback(state));
    ipcRenderer.send("wgui-window", "report");
  },
});

// Folders of the packages with panels that the page may load modules from.
contextBridge.exposeInMainWorld("wguiPanels", { allow: (roots) => ipcRenderer.invoke("wgui-panels", roots) });

// Frames in shared GPU buffers: the main process imports them, the page gets each as a VideoFrame and closes it when
// it no longer shows it — then the buffer goes back to the runtime.
let receiveFrame = null;
sharedTexture?.setSharedTextureReceiver(async ({ importedSharedTexture }, meta) => {
  const videoFrame = importedSharedTexture.getVideoFrame();
  try {
    if (receiveFrame) receiveFrame(videoFrame, meta);
    else videoFrame.close();
  } finally {
    importedSharedTexture.release();
  }
});
// Package styles, theme and snippets, served under /styles/. `use` returns the paths in cascade order.
contextBridge.exposeInMainWorld("wguiStyles", {
  use: (names) => ipcRenderer.invoke("wgui-styles", names),
  onChange: (callback) => ipcRenderer.on("wgui-styles-changed", () => callback()),
});
contextBridge.exposeInMainWorld("wguiFonts", {
  list: () => ipcRenderer.invoke("wgui-fonts"),
  onChange: (callback) => ipcRenderer.on("wgui-fonts-changed", () => callback()),
});
contextBridge.exposeInMainWorld("wguiFrames", {
  available: () => ipcRenderer.invoke("wgui-shared-frames"),
  onFrame: (callback) => (receiveFrame = callback),
});
// The eyedropper: a pixel of this window; `screen` — Chromium's EyeDropper reaches the screen (not on Wayland).
contextBridge.exposeInMainWorld("wguiColor", {
  pixel: (x, y) => ipcRenderer.invoke("wgui-pixel", { x, y }),
  screen: process.env.XDG_SESSION_TYPE !== "wayland",
});

contextBridge.exposeInMainWorld("wguiEdit", {
  cut: () => ipcRenderer.send("wgui-edit", "cut"),
  copy: () => ipcRenderer.send("wgui-edit", "copy"),
  paste: () => ipcRenderer.send("wgui-edit", "paste"),
  selectAll: () => ipcRenderer.send("wgui-edit", "selectAll"),
  readText: () => ipcRenderer.invoke("wgui-clipboard-read"),
  writeText: (text) => ipcRenderer.invoke("wgui-clipboard-write", text),
});

contextBridge.exposeInMainWorld("wguiDialog", {
  save: (options) => ipcRenderer.invoke("wgui-save-dialog", options),
});

contextBridge.exposeInMainWorld("wguiCapture", {
  save: (options) => ipcRenderer.invoke("wgui-capture", options),
});

contextBridge.exposeInMainWorld("wguiNotify", {
  show: (options) => ipcRenderer.send("wgui-notify", options),
});
