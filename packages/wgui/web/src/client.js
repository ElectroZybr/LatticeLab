import { LatticeClient } from "../packages/lattice-sdk/src/index.ts";

// One connection to the runtime, shared by every panel; state outside Vue survives moving a panel.
const Protocol = 2;
const ReconnectMs = 1000;
const WatchHz = 30;

function connectionFromLocation() {
  if (typeof location === "undefined") return { url: null, token: null };
  const parameters = new URLSearchParams(location.hash.slice(1));
  return { url: parameters.get("url"), token: parameters.get("token") };
}

class Client {
  #listeners = new Set();
  #windowCommandListeners = new Set();
  #screenshotListeners = new Set();
  #frameHandlers = new Map(); // channelId -> onFrame (for Electron shared VideoFrames)
  #sharedFrames = false; // Electron takes frames in shared GPU buffers (window.wguiFrames)
  #lastStream = 0; // the newest stream id a reply named
  // Shared frames come through Electron, not the socket, and may beat the reply that names their channel.
  #early = new Map();
  #wgui = {
    selected: null,
    selectedPath: "",
    panels: [],
    panelViews: null,
    floatingViews: [],
    panelBars: {},
    contextMenus: {},
    windowBar: null,
    windows: [],
    groups: [],
    layout: null,
    layoutEdits: 0,
    layoutStructureEdit: 0,
    styleFile: null,
    locale: "en",
    localeRevision: 0,
    iconsRevision: 0,
    binds: {},
    bindsRevision: 0,
    snapPx: 0,
  };

  sdk = null;
  state = null;

  constructor() {
    this.sdk = new LatticeClient({
      protocol: Protocol,
      reconnectMs: ReconnectMs,
      watchHz: WatchHz,
      onSnapshot: (snapshot) => this.#applyWguiSnapshot(snapshot),
      onEvent: (message) => this.#receiveEvent(message),
      onOpen: () => this.#onOpen(),
      onClose: () => this.#onClose(),
    });
    this.state = { ...this.sdk.getState(), ...this.#wgui };
    this.sdk.subscribe(() => this.#emit());

    // A shared frame arrives as a VideoFrame, owned by its view: it closes it when it no longer shows it.
    globalThis.window?.wguiFrames?.onFrame((video, { stream: id, number, width, height }) => {
      const frame = { width, height, number, video };
      const deliver = this.#frameHandlers.get(id);
      if (deliver) return deliver(frame);
      if (id <= this.#lastStream) return video.close();
      this.#early.get(id)?.video.close();
      this.#early.set(id, frame);
    });
    const { url, token } = connectionFromLocation();
    if (url && token) this.sdk.connect(url, token);
    else this.sdk.setError("No runtime address: launch the interface from LatticeLab", "NoAddress");
  }

  subscribe = (listener) => {
    this.#listeners.add(listener);
    return () => this.#listeners.delete(listener);
  };

  onWindowCommand = (listener) => {
    this.#windowCommandListeners.add(listener);
    return () => this.#windowCommandListeners.delete(listener);
  };

  onScreenshot = (listener) => {
    this.#screenshotListeners.add(listener);
    return () => this.#screenshotListeners.delete(listener);
  };

  getState = () => this.state;

  select(id) {
    this.#wgui = { ...this.#wgui, selected: id, selectedPath: this.sdk.pathOf(id) };
    this.#emit();
    if (this.state.connected) this.request("select", { id }).catch(() => {});
  }

  request(op, fields = {}) { return this.sdk.request(op, fields); }
  watch(id, callback) { return this.sdk.watch(id, callback); }
  dataStream(options = {}) { return this.sdk.dataStream(options); }

  frames(area, onFrame, { panel = false, source, onFit } = {}) {
    let channel = null;
    let channelId = 0;
    const params = { width: 0, height: 0, hz: 60 };
    return {
      open: (width, height, hz) => {
        Object.assign(params, { width, height, hz });
        if (!width || !height) return;
        if (channel) {
          channel.send({ width, height, hz, shared: this.#sharedFrames });
          return;
        }
        channel = this.sdk.channel("frame", {
          openParams: () => ({ area, panel, source, shared: this.#sharedFrames, ...params }),
          onOpen: (_, id) => {
            this.#lastStream = Math.max(this.#lastStream, id);
            if (channelId) this.#frameHandlers.delete(channelId);
            channelId = id;
            this.#frameHandlers.set(id, onFrame);
            for (const [early, frame] of this.#early) {
              if (early > this.#lastStream) continue;
              this.#early.delete(early);
              if (early === id) onFrame(frame);
              else frame.video.close();
            }
          },
          onBinary: ({ a: width, b: height, sequence: number, bytes: pixels }) =>
            onFrame({ width, height, number, pixels }),
          onMeta: (message) => {
            if ("contain" in message) onFit?.(Boolean(message.contain));
          },
        });
      },
      pointer: (x, y) => channel?.send({ x, y }),
      shown: () => channel?.ack(),
      close: () => {
        if (channelId) this.#frameHandlers.delete(channelId);
        channelId = 0;
        channel?.close();
        channel = null;
      },
    };
  }

  stream(panel, { source, cols = 80, rows = 24, onSnapshot, onData, onClosed } = {}) {
    const state = { cols, rows };
    const channel = this.sdk.channel("terminal", {
      openParams: () => ({ panel, source, ...state }),
      onBinary: ({ b, bytes }) => {
        if (b === 1) onSnapshot?.(bytes);
        else onData?.(bytes);
      },
      onMeta: (message) => {
        if (message.closed) onClosed?.(message.exitCode ?? 0);
      },
    });
    return {
      write: (data) => channel.write(data),
      resize: (nextCols, nextRows) => {
        state.cols = nextCols;
        state.rows = nextRows;
        channel.send({ cols: nextCols, rows: nextRows });
      },
      close: () => channel.close(),
    };
  }

  async #onOpen() {
    if (this.state.selected !== null) this.request("select", { id: this.state.selected }).catch(() => {});
    this.#frameHandlers.clear();
    this.#sharedFrames = Boolean(await globalThis.window?.wguiFrames?.available?.().catch(() => false));
  }

  #onClose() {
    for (const { video } of this.#early.values()) video.close();
    this.#early.clear();
    this.#frameHandlers.clear();
  }

  #applyWguiSnapshot(snapshot) {
    this.#wgui = {
      ...this.#wgui,
      panels: snapshot.panels,
      panelViews: snapshot.panelViews,
      floatingViews: snapshot.floatingViews ?? [],
      panelBars: snapshot.panelBars ?? {},
      contextMenus: snapshot.contextMenus ?? {},
      windowBar: snapshot.windowBar ?? null,
      selectedPath: snapshot.selectedPath ?? "",
      windows: snapshot.windows,
      groups: snapshot.groups ?? [],
      layout: snapshot.layout ?? null,
      layoutEdits: snapshot.layoutEdits ?? 0,
      layoutStructureEdit: snapshot.layoutStructureEdit ?? 0,
      styleFile: snapshot.styleFile ?? null,
      locale: snapshot.locale ?? "en",
      localeRevision: snapshot.localeRevision ?? 0,
      iconsRevision: snapshot.iconsRevision ?? 0,
      binds: snapshot.binds ?? {},
      bindsRevision: snapshot.bindsRevision ?? 0,
      snapPx: snapshot.snapPx ?? 0,
    };
  }

  #receiveEvent(message) {
    if (message.event === "windowCommand") {
      for (const listener of this.#windowCommandListeners) listener(message.window, message.command);
      return true;
    }
    if (message.event === "screenshot") {
      for (const listener of this.#screenshotListeners) listener(message);
      return true;
    }
    return false;
  }

  #emit() {
    this.state = { ...this.sdk.getState(), ...this.#wgui };
    for (const listener of this.#listeners) listener();
  }
}

export const client = new Client();
