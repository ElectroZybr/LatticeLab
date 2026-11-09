// The window has no system frame: the page draws its title bar and asks for these three actions.
const { contextBridge, ipcRenderer } = require("electron");

contextBridge.exposeInMainWorld("wguiWindow", {
  minimize: () => ipcRenderer.send("wgui-window", "minimize"),
  maximize: () => ipcRenderer.send("wgui-window", "maximize"),
  close: () => ipcRenderer.send("wgui-window", "close"),
});
