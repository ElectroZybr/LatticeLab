// Electron main process of Wgui: one window with the local workspace page, no remote content.
const { app, BrowserWindow, Menu } = require("electron");
const path = require("path");

const page = path.join(__dirname, "..", "web", "dist", "index.html");

app.whenReady().then(() => {
  Menu.setApplicationMenu(null);
  const window = new BrowserWindow({
    width: 1200,
    height: 800,
    minWidth: 480,
    minHeight: 320,
    title: "LatticeLab — Wgui",
    backgroundColor: "#0b1020",
    webPreferences: { contextIsolation: true, nodeIntegration: false, sandbox: true },
  });
  window.webContents.setWindowOpenHandler(() => ({ action: "deny" }));
  window.webContents.on("will-navigate", (event) => event.preventDefault());
  window.loadFile(page);
});

app.on("window-all-closed", () => app.quit());
