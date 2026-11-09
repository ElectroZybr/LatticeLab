// Electron main process of Wgui: the local workspace pages under their own origin, no remote content.
const { app, BrowserWindow, ipcMain, Menu, net, protocol } = require("electron");
const path = require("path");
const { pathToFileURL } = require("url");

const dist = path.join(__dirname, "..", "web", "dist");
const origin = "wgui://app";
const popout = `${origin}/popout.html`;
const background = "#161618";

// A tab released outside the window opens one after the click has expired; setWindowOpenHandler still limits the address.
app.commandLine.appendSwitch("disable-popup-blocking");

// A real origin: Dockview moves panels only between windows of one origin, and file:// has none.
protocol.registerSchemesAsPrivileged([{ scheme: "wgui", privileges: { standard: true, secure: true, supportFetchAPI: true } }]);

const webPreferences = {
  contextIsolation: true,
  nodeIntegration: false,
  sandbox: true,
  preload: path.join(__dirname, "preload.cjs"),
};

ipcMain.on("wgui-window", (event, command) => {
  const target = BrowserWindow.fromWebContents(event.sender);
  if (!target) return;
  if (command === "minimize") target.minimize();
  else if (command === "close") target.close();
  else if (target.isMaximized()) target.unmaximize();
  else target.maximize();
});

function serveFile(request) {
  const file = path.normalize(path.join(dist, decodeURIComponent(new URL(request.url).pathname)));
  if (!file.startsWith(dist + path.sep)) return new Response("Not found", { status: 404 });
  return net.fetch(pathToFileURL(file).toString());
}

app.whenReady().then(() => {
  protocol.handle("wgui", serveFile);
  Menu.setApplicationMenu(null);
  const window = new BrowserWindow({
    width: 1200,
    height: 800,
    minWidth: 480,
    minHeight: 320,
    title: "LatticeLab",
    frame: false,
    backgroundColor: background,
    webPreferences,
  });
  window.webContents.setWindowOpenHandler(({ url }) =>
    url === popout
      ? { action: "allow", overrideBrowserWindowOptions: { frame: false, backgroundColor: background, webPreferences } }
      : { action: "deny" },
  );
  window.webContents.on("will-navigate", (event) => event.preventDefault());
  const hash = `url=${encodeURIComponent(process.env.WGUI_URL ?? "")}&token=${encodeURIComponent(process.env.WGUI_TOKEN ?? "")}`;
  window.loadURL(`${origin}/index.html#${hash}`);
});

app.on("window-all-closed", () => app.quit());
