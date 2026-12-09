// Electron main process of Wgui: the local workspace pages under their own origin, no remote content.
const { app, BrowserWindow, clipboard, dialog, ipcMain, Menu, net, Notification, protocol, screen, session, sharedTexture } = require("electron");
const fs = require("fs");
const path = require("path");
const { pathToFileURL } = require("url");
const { encodeNativeImage } = require("./imageEncode.cjs");

// The built page in the application root; electron/ itself may be a link to the sources.
const dist = path.resolve(process.env.WGUI_WEB ?? path.join(__dirname, "..", "web", "dist"));
const origin = "wgui://app";
const popout = `${origin}/popout.html`;
const background = "#161618";
const reportDelayMs = 200;
const showTimeoutMs = 3000;
const title = "LatticeLab";
// Wayland gives an application no position; on KDE the runtime keeps it through KWin.
const positioned = process.env.XDG_SESSION_TYPE !== "wayland";

// The windows belong to LatticeLab, not to Electron: the app id and class match LatticeLab.desktop (StartupWMClass),
// so the task bar shows one entry with its icon.
app.setName(title);
app.setDesktopName?.(`${title}.desktop`);
app.commandLine.appendSwitch("class", title);

// A tab released outside the window opens one after the click has expired; setWindowOpenHandler still limits the address.
app.commandLine.appendSwitch("disable-popup-blocking");

// Debugging the page from outside (DevTools protocol, scripted checks): WGUI_DEBUG_PORT=9222, loopback only.
if (process.env.WGUI_DEBUG_PORT) {
  app.commandLine.appendSwitch("remote-debugging-port", process.env.WGUI_DEBUG_PORT);
  app.commandLine.appendSwitch("remote-debugging-address", "127.0.0.1");
}

// A real origin: Dockview moves panels only between windows of one origin, and file:// has none.
// codeCache: V8 keeps the compiled modules between runs and rebuilds them after an Electron update.
protocol.registerSchemesAsPrivileged([{ scheme: "wgui", privileges: { standard: true, secure: true, supportFetchAPI: true, codeCache: true } }]);

const webPreferences = {
  contextIsolation: true,
  nodeIntegration: false,
  sandbox: true,
  preload: path.join(__dirname, "preload.cjs"),
};

ipcMain.on("wgui-window", (event, command) => {
  const target = BrowserWindow.fromWebContents(event.sender);
  if (!target) return;
  if (command === "report") reportState(target);
  else if (command === "show") target.show();
  else if (command === "minimize") target.minimize();
  else if (command === "close") target.close();
  else if (command === "maximize") applyWindowGeometry(target, { state: target.isMaximized() ? "normal" : "maximized" });
});

// KWin tells the windows by this title.
ipcMain.on("wgui-window-name", (event, name) => BrowserWindow.fromWebContents(event.sender)?.setTitle(`${title} · ${name}`));

ipcMain.on("wgui-notify", (_, options) => {
  if (!Notification.isSupported?.()) return;
  const heading = String(options?.title ?? title);
  const body = String(options?.body ?? "");
  if (!heading && !body) return;
  const notification = new Notification({ title: heading, body, silent: Boolean(options?.silent) });
  notification.show();
});

let zoomFactor = 1;
const normalizeZoom = (value) => (typeof value === "number" && Number.isFinite(value) ? Math.min(2.5, Math.max(0.5, value)) : 1);
function applyZoom(target) {
  if (!target.isDestroyed()) target.webContents.setZoomFactor(zoomFactor);
}
ipcMain.on("wgui-window-zoom", (_, factor) => {
  zoomFactor = normalizeZoom(factor);
  for (const win of BrowserWindow.getAllWindows()) applyZoom(win);
});

const EditActions = new Set(["cut", "copy", "paste", "selectAll"]);
ipcMain.on("wgui-edit", (event, action) => {
  if (EditActions.has(action)) event.sender[action]();
});
ipcMain.handle("wgui-clipboard-read", () => clipboard.readText());
ipcMain.handle("wgui-clipboard-write", (_, text) => {
  clipboard.writeText(String(text ?? ""));
});

function onScreen(x, y, width) {
  return screen.getAllDisplays().some(({ workArea: area }) => x < area.x + area.width && x + width > area.x && y >= area.y && y < area.y + area.height);
}

const windowSync = new WeakMap();
const windowMode = (window) => window.isFullScreen() ? "fullscreen" : window.isMaximized() ? "maximized" : "normal";

function scheduleReport(window, settle = true) {
  const sync = windowSync.get(window);
  if (!settle && sync.timer) return;
  clearTimeout(sync.timer);
  sync.timer = setTimeout(() => {
    sync.timer = 0;
    reportState(window);
  }, reportDelayMs);
}

function waitForWindow(target, event, request, change, done) {
  const sync = windowSync.get(target);
  sync.pending = request;
  const resume = () => {
    clearTimeout(timer);
    target.removeListener(event, ready);
    const latest = sync.pending;
    sync.pending = null;
    if (!target.isDestroyed()) done(latest);
  };
  // The mode event can precede the compositor's final normal bounds.
  const ready = () => {
    clearTimeout(timer);
    timer = setTimeout(resume, reportDelayMs);
  };
  let timer = setTimeout(resume, 2 * reportDelayMs);
  target.once(event, ready);
  change();
}

function acknowledgeGeometry(target, { revision }) {
  if (Number.isSafeInteger(revision)) windowSync.get(target).revision = revision;
  scheduleReport(target);
}

function applyWindowGeometry(target, request) {
  const sync = windowSync.get(target);
  if (sync.pending) {
    sync.pending = { ...sync.pending, ...request };
    return;
  }
  const currentMode = windowMode(target);
  if (currentMode === "normal") {
    request = { ...sync.normalBounds, ...request };
    sync.normalBounds = {};
  }
  const { x, y, width, height, state, monitor } = request;
  const bounds = currentMode === "normal" ? target.getBounds() : target.getNormalBounds();
  const w = Number.isFinite(width) && width > 0 ? Math.round(width) : bounds.width;
  const h = Number.isFinite(height) && height > 0 ? Math.round(height) : bounds.height;
  const left = Number.isFinite(x) ? Math.round(x) : bounds.x;
  const top = Number.isFinite(y) ? Math.round(y) : bounds.y;
  const resize = w !== bounds.width || h !== bounds.height;
  const move = positioned && (left !== bounds.x || top !== bounds.y) && onScreen(left, top, w);
  const desiredMode = state ?? currentMode;
  request = { ...request, state: desiredMode };

  if (currentMode !== "normal") {
    if (desiredMode === currentMode) {
      if (Number.isFinite(width) && width > 0) sync.normalBounds.width = w;
      if (Number.isFinite(height) && height > 0) sync.normalBounds.height = h;
      if (positioned && (move || onScreen(left, top, w))) {
        if (Number.isFinite(x)) sync.normalBounds.x = left;
        if (Number.isFinite(y)) sync.normalBounds.y = top;
      }
      acknowledgeGeometry(target, request);
      return;
    }
    const full = currentMode === "fullscreen";
    waitForWindow(target, full ? "leave-full-screen" : "unmaximize", request,
      () => full ? target.setFullScreen(false) : target.unmaximize(), (latest) => {
        if (windowMode(target) !== currentMode) applyWindowGeometry(target, latest);
        else acknowledgeGeometry(target, latest);
      });
    return;
  }

  function setBounds() {
    if (resize) target.setSize(w, h);
    if (move) target.setPosition(left, top);
    if (positioned && (monitor === "primary" || monitor === "secondary")) {
      const primary = screen.getPrimaryDisplay();
      const display = monitor === "secondary" ? (screen.getAllDisplays().find(({ id }) => id !== primary.id) ?? primary) : primary;
      if (screen.getDisplayMatching(target.getBounds()).id !== display.id) {
        const [width, height] = target.getSize();
        const area = display.workArea;
        target.setPosition(area.x + Math.max(0, Math.round((area.width - width) / 2)), area.y + Math.max(0, Math.round((area.height - height) / 2)));
      }
    }
  }

  function setMode(latest) {
    if (latest !== request) return applyWindowGeometry(target, latest);
    if (desiredMode === "normal" || windowMode(target) === desiredMode) return acknowledgeGeometry(target, latest);
    // Keep the last live normal bounds even when the compositor restores an older rectangle.
    const { x, y, width, height } = target.getBounds();
    sync.normalBounds = { ...(positioned ? { x, y } : {}), width, height };
    const full = desiredMode === "fullscreen";
    waitForWindow(target, full ? "enter-full-screen" : "maximize", latest,
      () => full ? target.setFullScreen(true) : target.maximize(), (finished) => {
        if (finished !== latest) applyWindowGeometry(target, finished);
        else acknowledgeGeometry(target, finished);
      });
  }

  if (desiredMode !== "normal" && (resize || move))
    waitForWindow(target, resize ? "resize" : "move", request, setBounds, setMode);
  else {
    setBounds();
    setMode(request);
  }
}

ipcMain.on("wgui-window-restore", (event, geometry) => {
  const target = BrowserWindow.fromWebContents(event.sender);
  if (target) applyWindowGeometry(target, geometry);
});

// The size to return to: a maximized window still remembers its normal one.
function reportState(window) {
  if (window.isDestroyed()) return;
  const sync = windowSync.get(window);
  if (sync.pending) return;
  const state = windowMode(window);
  if (state === "normal" && Object.keys(sync.normalBounds).length) {
    applyWindowGeometry(window, {});
    return;
  }
  const { x, y, width, height } = state === "normal" ? window.getBounds() : { ...window.getNormalBounds(), ...sync.normalBounds };
  window.webContents.send("wgui-window-state", { ...(positioned ? { x, y } : {}), width, height, state, revision: sync.revision });
}

// Send periodic bounds while the user moves or resizes the window.
app.on("browser-window-created", (_, window) => {
  window.on("page-title-updated", (event) => event.preventDefault());
  applyZoom(window);
  window.webContents.on("dom-ready", () => applyZoom(window));
  window.webContents.on("did-finish-load", () => applyZoom(window));
  const sync = { revision: 0, timer: 0, pending: null, normalBounds: {} };
  windowSync.set(window, sync);
  for (const event of ["move", "resize"]) window.on(event, () => scheduleReport(window, false));
  for (const event of ["maximize", "unmaximize", "enter-full-screen", "leave-full-screen"])
    window.on(event, () => scheduleReport(window));
});

// Built modules of the packages with panels, by package name; the runtime reports them to the main page,
// relative to the application root.
const panelRoots = new Map();

ipcMain.handle("wgui-panels", (event, roots) => {
  if (event.senderFrame?.url.split("#")[0] !== `${origin}/index.html`) return;
  for (const [name, folder] of Object.entries(roots)) panelRoots.set(name, path.resolve(process.env.WGUI_ROOT ?? ".", folder));
});

// Wgui and panel styles, the selected theme override and snippets.
const root = path.resolve(process.env.WGUI_ROOT ?? ".");
const SnippetFolders = ["user/config/themes/snippets", "config/themes/snippets"];
const styleFolders = new Set();
const panelStyles = new Map();
let styleWatchers = [];

function selectedStyle(file) {
  if (typeof file !== "string" || !path.isAbsolute(file) || path.extname(file) !== ".css") return null;
  const directory = path.relative(root, path.dirname(file)).split(path.sep).join("/");
  return /^(?:(?:user\/)?config|packages\/[^/]+\/config)\/theme\/style$/.test(directory)
    ? path.normalize(file)
    : null;
}

function stylesheets({ file, snippets = [] }) {
  const config = path.join(root, "packages", "wgui", "config");
  const defaults = [path.join(config, "style.css"), path.join(config, "theme", "style", "standard.css")];
  panelStyles.clear();
  for (const [name, web] of [...panelRoots].sort(([a], [b]) => a.localeCompare(b))) {
    const file = path.resolve(web, "../config/style.css");
    if (!file.startsWith(path.join(root, "packages") + path.sep) || defaults.includes(file)) continue;
    defaults.push(file);
    panelStyles.set(file, name);
  }
  const candidates = [...defaults];
  const style = selectedStyle(file);
  if (style && !candidates.includes(style)) candidates.push(style);
  const found = (folders, name) => {
    if (!/^[\w.-]+$/.test(name ?? "")) return;
    const choices = folders.map((folder) => path.join(root, folder, name + ".css"));
    candidates.push(...choices);
    return choices.find((file) => fs.existsSync(file));
  };
  const files = [...candidates.filter((file) => fs.existsSync(file)),
    ...snippets.map((name) => found(SnippetFolders, name))].filter(Boolean);
  return { files, candidates };
}

ipcMain.handle("wgui-styles", (event, request) => {
  if (event.senderFrame?.url.split("#")[0] !== `${origin}/index.html`) return [];
  const { files, candidates } = stylesheets(request ?? {});
  for (const watcher of styleWatchers) watcher.close();
  styleWatchers = [];
  styleFolders.clear();
  const watched = new Map(); // folder → names
  for (const file of files) styleFolders.add(path.dirname(file));
  for (const file of candidates) {
    const folder = path.dirname(file);
    watched.set(folder, [...(watched.get(folder) ?? []), path.basename(file)]);
  }
  // Folders, not files: an editor often writes a new file in place of the old one.
  let timer = null;
  for (const [folder, names] of watched)
    try {
      styleWatchers.push(
        fs.watch(folder, (_, name) => {
          if (!names.includes(name)) return;
          clearTimeout(timer);
          timer = setTimeout(() => !event.sender.isDestroyed() && event.sender.send("wgui-styles-changed"), 100);
        }),
      );
    } catch {}
  return files.map((file) => path.relative(root, file).split(path.sep).join("/"));
});

const IconContentTypes = new Map([
  [".svg", "image/svg+xml"],
  [".png", "image/png"],
  [".webp", "image/webp"],
  [".jpg", "image/jpeg"],
  [".jpeg", "image/jpeg"],
  [".gif", "image/gif"],
  [".ico", "image/x-icon"],
]);

const FontContentTypes = new Map([
  [".ttf", "font/ttf"],
  [".otf", "font/otf"],
  [".woff2", "font/woff2"],
  [".woff", "font/woff"],
]);

const FontFormats = new Map([
  [".ttf", "truetype"],
  [".otf", "opentype"],
  [".woff2", "woff2"],
  [".woff", "woff"],
]);

let fontWatchers = [];

function fontFolders() {
  const folders = [];
  const pkgsRoot = path.join(root, "packages");
  try {
    const dirs = fs.readdirSync(pkgsRoot, { withFileTypes: true })
      .filter((entry) => entry.isDirectory())
      .map((entry) => entry.name)
      .sort();
    for (const name of dirs) folders.push(path.join(pkgsRoot, name, "config", "theme", "fonts"));
  } catch {}
  folders.push(path.join(root, "config", "theme", "fonts"));
  folders.push(path.join(root, "user", "config", "theme", "fonts"));
  return folders;
}

function scanConfigFonts() {
  const byName = new Map();
  for (const folder of fontFolders()) {
    let entries;
    try {
      entries = fs.readdirSync(folder, { withFileTypes: true });
    } catch {
      continue;
    }
    for (const entry of entries) {
      if (!entry.isFile() && !entry.isSymbolicLink()) continue;
      const ext = path.extname(entry.name).toLowerCase();
      const format = FontFormats.get(ext);
      if (!format) continue;
      const file = path.join(folder, entry.name);
      try {
        if (!fs.statSync(file).isFile()) continue;
      } catch {
        continue;
      }
      const stem = path.basename(entry.name, path.extname(entry.name));
      if (!stem) continue;
      const rel = path.relative(root, file).split(path.sep).join("/");
      byName.set(stem, { name: stem, path: rel, format });
    }
  }
  return [...byName.values()].sort((a, b) => a.name.localeCompare(b.name));
}

ipcMain.handle("wgui-fonts", (event) => {
  if (event.senderFrame?.url.split("#")[0] !== `${origin}/index.html`) return [];
  for (const watcher of fontWatchers) watcher.close();
  fontWatchers = [];
  let timer = null;
  for (const folder of fontFolders()) {
    try {
      if (!fs.statSync(folder).isDirectory()) continue;
      fontWatchers.push(
        fs.watch(folder, () => {
          clearTimeout(timer);
          timer = setTimeout(() => !event.sender.isDestroyed() && event.sender.send("wgui-fonts-changed"), 100);
        }),
      );
    } catch {}
  }
  return scanConfigFonts();
});

function styleFile(parts) {
  const file = path.normalize(path.join(root, ...parts));
  return [...styleFolders].some((folder) => file.startsWith(folder + path.sep)) ? file : null;
}

function iconFile(parts) {
  if (!parts.length || parts.some((part) => !part || part === "." || part === ".." || part.includes("\\"))) return null;
  const file = path.normalize(path.join(root, ...parts));
  if (!file.startsWith(root + path.sep)) return null;
  const rel = path.relative(root, file).split(path.sep).join("/");
  if (!/^(?:(?:user\/)?config|packages\/[^/]+\/config)\/wgui\/icons\/.+$/.test(rel)) return null;
  if (!IconContentTypes.has(path.extname(file).toLowerCase())) return null;
  try {
    return fs.statSync(file).isFile() ? file : null;
  } catch {
    return null;
  }
}

function fontFile(parts) {
  if (!parts.length || parts.some((part) => !part || part === "." || part === ".." || part.includes("\\"))) return null;
  const file = path.normalize(path.join(root, ...parts));
  if (!file.startsWith(root + path.sep)) return null;
  const rel = path.relative(root, file).split(path.sep).join("/");
  if (!/^(?:(?:user\/)?config|packages\/[^/]+\/config)\/theme\/fonts\/.+$/.test(rel)) return null;
  if (!FontContentTypes.has(path.extname(file).toLowerCase())) return null;
  try {
    return fs.statSync(file).isFile() ? file : null;
  } catch {
    return null;
  }
}

function fileOf(pathname) {
  const [, top, name, ...rest] = pathname.split("/");
  if (top === "styles") return styleFile([name, ...rest]);
  if (top === "icons") return iconFile([name, ...rest].filter(Boolean));
  if (top === "fonts") return fontFile([name, ...rest].filter(Boolean));
  const root = top === "panels" ? panelRoots.get(name) : dist;
  if (!root) return null;
  const file = path.normalize(path.join(root, ...(top === "panels" ? rest : [top, name, ...rest].filter(Boolean))));
  return file.startsWith(root + path.sep) ? file : null;
}

// No HTTP cache: after a build or an update a cached index.html would load assets that are gone. V8 still keeps
// compiled code (codeCache), checked against the source.
async function serveFile(request) {
  let pathname;
  try {
    pathname = decodeURIComponent(new URL(request.url).pathname);
  } catch {
    return new Response("Not found", { status: 404 });
  }
  const file = fileOf(pathname);
  if (!file) return new Response("Not found", { status: 404 });
  const response = await net.fetch(pathToFileURL(file).toString());
  const headers = new Headers(response.headers);
  headers.set("Cache-Control", "no-store");
  if (pathname.startsWith("/icons/")) {
    const contentType = IconContentTypes.get(path.extname(file).toLowerCase());
    if (contentType) headers.set("Content-Type", contentType);
  } else if (pathname.startsWith("/fonts/")) {
    const contentType = FontContentTypes.get(path.extname(file).toLowerCase());
    if (contentType) headers.set("Content-Type", contentType);
  }
  const panel = panelStyles.get(file);
  if (panel && response.ok) {
    const css = await response.text();
    const scope = `[data-wgui-package=${JSON.stringify(panel)}]`;
    headers.delete("Content-Length");
    headers.set("Content-Type", "text/css; charset=utf-8");
    return new Response(`@layer wgui-panels {\n@scope (${scope}) {\n${css}\n}\n}`, { headers });
  }
  return new Response(response.body, { status: response.status, headers });
}

// Frames in shared GPU buffers (Linux): the runtime sends each with its dmabuf handle over its local socket
// (WGUI_HANDLES), this process imports it into sharedTexture and hands it to the page; when the page lets go of it,
// the buffer goes back to the runtime. Without the module or the socket frames come copied over the WebSocket.
let handles = null;
function shareFrames(window) {
  if (!process.env.WGUI_HANDLES || !sharedTexture) return;
  try {
    handles = require(path.join(dist, "..", "handles.node"));
  } catch {
    return;
  }
  const take = (frame) => {
    const back = () => {
      handles.closeHandle(frame.handle);
      handles.release(frame.stream, frame.buffer);
    };
    if (frame.handle < 0 || window.isDestroyed()) return back();
    const imported = sharedTexture.importSharedTexture({
      textureInfo: {
        pixelFormat: "bgra",
        codedSize: { width: frame.width, height: frame.height },
        handle: { nativePixmap: { planes: [{ stride: frame.stride, offset: frame.offset, size: frame.stride * frame.height, fd: frame.handle }], modifier: frame.modifier } },
      },
      allReferencesReleased: back,
    });
    const meta = { stream: frame.stream, number: frame.number, width: frame.width, height: frame.height };
    sharedTexture
      .sendSharedTexture({ frame: window.webContents.mainFrame, importedSharedTexture: imported }, meta)
      .catch(() => {})
      .finally(() => imported.release());
  };
  if (!handles.connect(process.env.WGUI_HANDLES, process.env.WGUI_TOKEN ?? "", take)) handles = null;
}
ipcMain.handle("wgui-shared-frames", () => Boolean(handles));

// The eyedropper over the windows of the page: the color of a point of the asking window, "#rrggbb". Chromium's own
// EyeDropper sees the whole screen, but cancels at once on Wayland. Bitmaps of Chromium are BGRA on desktops.
ipcMain.handle("wgui-pixel", async (event, { x, y }) => {
  const zoom = event.sender.getZoomFactor() || 1;
  const image = await event.sender.capturePage({ x: Math.floor(x * zoom), y: Math.floor(y * zoom), width: 1, height: 1 });
  if (image.isEmpty()) return null;
  const [b, g, r] = image.resize({ width: 1, height: 1 }).toBitmap();
  return `#${[r, g, b].map((channel) => channel.toString(16).padStart(2, "0")).join("")}`;
});

function ensureUserDir(dir) {
  const userRoot = path.join(root, "user");
  const rel = path.relative(userRoot, dir);
  if (rel.startsWith("..") || path.isAbsolute(rel)) return [];
  const created = [];
  let current = userRoot;
  const parts = rel ? rel.split(path.sep).filter(Boolean) : [];
  for (const part of ["", ...parts]) {
    if (part) current = path.join(current, part);
    if (!fs.existsSync(current)) {
      fs.mkdirSync(current);
      created.push(current);
    }
  }
  return created;
}

ipcMain.handle("wgui-save-dialog", async (event, options = {}) => {
  const win = BrowserWindow.fromWebContents(event.sender);
  const defaultPath = typeof options?.defaultPath === "string" && options.defaultPath
    ? (path.isAbsolute(options.defaultPath) ? options.defaultPath : path.resolve(root, options.defaultPath))
    : undefined;
  const filters = Array.isArray(options?.filters)
    ? options.filters
        .filter((f) => f && typeof f.name === "string" && Array.isArray(f.extensions) && f.extensions.length)
        .map((f) => ({ name: f.name, extensions: f.extensions.map((ext) => String(ext).replace(/^\./, "")) }))
    : undefined;
  const created = defaultPath ? ensureUserDir(path.dirname(defaultPath)) : [];
  try {
    const dialogOptions = {
      ...(typeof options?.title === "string" && options.title ? { title: options.title } : {}),
      ...(defaultPath ? { defaultPath } : {}),
      ...(filters?.length ? { filters } : {}),
    };
    const result = win ? await dialog.showSaveDialog(win, dialogOptions) : await dialog.showSaveDialog(dialogOptions);
    return { canceled: Boolean(result.canceled), filePath: result.filePath || null };
  } finally {
    for (const dir of created.reverse()) {
      try {
        fs.rmdirSync(dir);
      } catch {}
    }
  }
});

ipcMain.handle("wgui-capture", async (event, options = {}) => {
  if (typeof options?.path !== "string" || !options.path.trim()) {
    throw new Error("Screenshot path cannot be empty");
  }
  const filePath = path.isAbsolute(options.path) ? options.path : path.resolve(root, options.path);
  let captureRect;
  if (options.rect) {
    const { x, y, width, height } = options.rect;
    if (![x, y, width, height].every(Number.isFinite) || width <= 0 || height <= 0) {
      throw new Error("Screenshot rect must have finite numbers and positive width/height");
    }
    const zoom = event.sender.getZoomFactor() || 1;
    captureRect = {
      x: Math.round(x * zoom),
      y: Math.round(y * zoom),
      width: Math.max(1, Math.round(width * zoom)),
      height: Math.max(1, Math.round(height * zoom)),
    };
  }
  const image = captureRect ? await event.sender.capturePage(captureRect) : await event.sender.capturePage();
  const { buffer, width, height } = encodeNativeImage(image, filePath);
  fs.mkdirSync(path.dirname(filePath), { recursive: true });
  fs.writeFileSync(filePath, buffer);
  return { path: filePath, width, height };
});

app.whenReady().then(async () => {
  // Pages cached before no-store would still load assets of an older build.
  await session.defaultSession.clearCache();
  protocol.handle("wgui", serveFile);
  Menu.setApplicationMenu(null);
  const window = new BrowserWindow({
    width: 1200,
    height: 800,
    minWidth: 480,
    minHeight: 320,
    title,
    show: false,
    frame: false,
    backgroundColor: background,
    webPreferences,
  });
  window.webContents.setWindowOpenHandler(({ url }) =>
    url === popout
      ? { action: "allow", overrideBrowserWindowOptions: { title: `${title} — окно`, frame: false, backgroundColor: background, webPreferences } }
      : { action: "deny" },
  );
  window.webContents.on("will-navigate", (event) => event.preventDefault());
  shareFrames(window);
  const hash = `url=${encodeURIComponent(process.env.WGUI_URL ?? "")}&token=${encodeURIComponent(process.env.WGUI_TOKEN ?? "")}`;
  window.loadURL(`${origin}/index.html#${hash}`);
  // The page shows the window once the layout is built; without the runtime it never gets that far.
  setTimeout(() => window.isDestroyed() || window.show(), showTimeoutMs);
});

app.on("window-all-closed", () => app.quit());
