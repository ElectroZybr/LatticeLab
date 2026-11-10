// The window has no system frame: the page draws its title bar and asks for these three actions.
const { contextBridge, ipcRenderer } = require("electron");

contextBridge.exposeInMainWorld("wguiWindow", {
  minimize: () => ipcRenderer.send("wgui-window", "minimize"),
  maximize: () => ipcRenderer.send("wgui-window", "maximize"),
  close: () => ipcRenderer.send("wgui-window", "close"),
  show: () => ipcRenderer.send("wgui-window", "show"),
  restore: (state) => ipcRenderer.send("wgui-window-restore", state),
  setName: (name) => ipcRenderer.send("wgui-window-name", name),
  onState: (callback) => {
    ipcRenderer.on("wgui-window-state", (_, state) => callback(state));
    ipcRenderer.send("wgui-window", "report");
  },
});

// Folders of the packages with panels that the page may load modules from.
contextBridge.exposeInMainWorld("wguiPanels", { allow: (roots) => ipcRenderer.invoke("wgui-panels", roots) });
