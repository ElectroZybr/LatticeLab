// One connection to the runtime, shared by every panel; state outside React survives moving a panel.
const Protocol = 2;
const ReconnectMs = 1000;
const WatchHz = 30;
const utf8Encoder = new TextEncoder();

function encodeBase64(bytes) {
  const data = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let binary = "";
  for (let i = 0; i < data.length; i += 0x8000)
    binary += String.fromCharCode(...data.subarray(i, i + 0x8000));
  return btoa(binary);
}

function decodeBase64(text) {
  if (!text) return new Uint8Array(0);
  const binary = atob(text);
  const bytes = new Uint8Array(binary.length);
  for (let i = 0; i < binary.length; ++i) bytes[i] = binary.charCodeAt(i);
  return bytes;
}

function connectionFromLocation() {
  if (typeof location === "undefined") return { url: null, token: null };
  const parameters = new URLSearchParams(location.hash.slice(1));
  return { url: parameters.get("url"), token: parameters.get("token") };
}

class Client {
  #socket = null;
  #nextRequest = 1;
  #requests = new Map();
  #watchers = new Map();
  #pendingWatches = null;
  #listeners = new Set();
  #windowCommandListeners = new Set();
  #screenshotListeners = new Set();
  #streams = new Map(); // area → { area, width, height, hz, onFrame, id }
  #streamIds = new Map();
  #terminalStreams = new Map(); // panel → { panel, source, cols, rows, onSnapshot, onData, onClosed, id, opened }
  #terminalStreamIds = new Map();
  #dataStreams = new Set(); // { node, panel, source, params, hz, onData, onUnsupported, onClosed, id, closed }
  #dataStreamIds = new Map();
  #connection = connectionFromLocation();
  #sharedFrames = false; // Electron takes frames in shared GPU buffers (window.wguiFrames)
  #lastStream = 0; // the newest stream id a reply named
  // Shared frames come through Electron, not the socket, and may beat the reply that names their stream: the last one
  // of each newer stream waits for it — the first frame of a reopened view is not lost.
  #early = new Map();

  state = { connected: false, nodes: [], pending: [], revision: 0, selected: null, selectedPath: "", error: null, errorCode: null, panels: [], panelViews: null, floatingViews: [], panelBars: {}, contextMenus: {}, windowBar: null, windows: [], groups: [], layout: null, layoutEdits: 0, layoutStructureEdit: 0, styleFile: null, locale: "en", localeRevision: 0, iconsRevision: 0, binds: {}, bindsRevision: 0, snapPx: 0 };

  constructor() {
    // A shared frame arrives as a VideoFrame, owned by its stream's view: it closes it when it no longer shows it.
    globalThis.window?.wguiFrames?.onFrame((video, { stream: id, number, width, height }) => {
      const frame = { width, height, number, video };
      const stream = this.#streamIds.get(id);
      if (stream) return stream.onFrame(frame);
      if (id <= this.#lastStream) return video.close();
      this.#early.get(id)?.video.close();
      this.#early.set(id, frame);
    });
    if (this.#connection.url && this.#connection.token) this.#open();
    else this.#update({ error: "No runtime address: launch the interface from LatticeLab", errorCode: "NoAddress" });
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

  #pathOf(id) {
    if (id === null || id === undefined) return "";
    const byId = new Map(this.state.nodes.map((node) => [node.id, node]));
    const parts = [];
    for (let node = byId.get(id); node && node.depth > 0; node = byId.get(node.parent)) {
      const type = node.type;
      const name = node.name;
      parts.push(type ? (name ? `${type}:${name}` : type) : name);
    }
    return parts.length ? `/${parts.reverse().join("/")}` : "/";
  }

  select(id) {
    this.#update({ selected: id, selectedPath: this.#pathOf(id) });
    if (this.state.connected) this.#send("select", { id }).catch(() => {});
  }

  request(op, fields = {}) {
    if (!this.state.connected) return Promise.reject({ code: "Offline", message: "Not connected to runtime" });
    return this.#send(op, fields);
  }

  // One subscription per export however many panels show it. The callback receives the value, its outgoing link
  // (null when it has none), and the reference count when reported by the runtime.
  watch(id, callback) {
    let entry = this.#watchers.get(id);
    if (!entry) {
      entry = { callbacks: new Set(), value: undefined, link: undefined, referenceCount: undefined };
      this.#watchers.set(id, entry);
      if (this.state.connected) this.#watchTogether(id);
    }
    entry.callbacks.add(callback);
    if (entry.value !== undefined) callback(entry.value, entry.link, entry.referenceCount);
    return () => {
      entry.callbacks.delete(callback);
      if (entry.callbacks.size) return;
      this.#watchers.delete(id);
      if (this.state.connected) this.#send("unwatch", { ids: [id] }).catch(() => {});
    };
  }

  #watchTogether(id) {
    if (this.#pendingWatches) {
      this.#pendingWatches.add(id);
      return;
    }
    this.#pendingWatches = new Set([id]);
    queueMicrotask(() => {
      const ids = [...this.#pendingWatches].filter((id) => this.#watchers.has(id));
      this.#pendingWatches = null;
      if (this.state.connected && ids.length) this.#send("watch", { ids, hz: WatchHz }).catch(() => {});
    });
  }

  // Frames of an area — the layer under a window or a panel, by its name — pushed by the runtime every tick of its
  // frame loop: rows of BGRA8 to `onFrame({ width, height, number, pixels })`. `shown()` after each one drawn on the
  // screen: a page two frames behind gets none until it catches up. `hz` — the rate of the screen, the tick of the loop.
  // `panel` — the area is a panel: its source goes with the panel's node; `source` — the implementation of
  // FrameSourceAPI that draws it, the first of the catalog without it. In Electron with shared frames a frame may come
  // as `video` (a VideoFrame in the GPU buffer it was drawn into) instead of pixels: the receiver closes it.
  frames(area, onFrame, { panel = false, source, onFit } = {}) {
    const stream = { area, panel, source, width: 0, height: 0, hz: 60, onFrame, onFit, contain: false, id: 0 };
    this.#streams.set(area, stream);
    const send = (op, fields = {}) => stream.id && this.state.connected && this.#send(op, { area, ...fields }).catch(() => {});
    return {
      open: (width, height, hz) => {
        Object.assign(stream, { width, height, hz });
        this.#openFrames(stream);
      },
      pointer: (x, y) => send("pointer", { x, y }),
      shown: () => send("shown"),
      close: () => {
        send("stopFrames");
        this.#streams.delete(area);
        this.#streamIds.delete(stream.id);
      },
    };
  }

  #openFrames(stream) {
    if (!this.state.connected || !stream.width || !stream.height) return;
    const { area, panel, source, width, height, hz } = stream;
    this.#send("frames", { area, panel, source, shared: this.#sharedFrames, width, height, hz })
      .then(({ stream: id }) => {
        this.#lastStream = Math.max(this.#lastStream, id);
        const current = this.#streams.get(area) === stream;
        if (current) {
          this.#streamIds.delete(stream.id);
          stream.id = id;
          this.#streamIds.set(id, stream);
        }
        for (const [early, frame] of this.#early) {
          if (early > this.#lastStream) continue;
          this.#early.delete(early);
          if (current && early === id) stream.onFrame(frame);
          else frame.video.close();
        }
      })
      .catch(() => {});
  }

  // Bidirectional byte stream for a panel (e.g. PTY terminal). Survives tab moves and reconnects; closed when the
  // panel itself is removed or `close()` is called.
  stream(panel, { source, cols = 80, rows = 24, onSnapshot, onData, onClosed } = {}) {
    const entry = { panel, source, cols, rows, onSnapshot, onData, onClosed, id: 0, opened: false };
    this.#terminalStreams.set(panel, entry);
    if (this.state.connected) this.#openTerminalStream(entry);
    return {
      write: (data) => {
        if (this.#terminalStreams.get(panel) !== entry || !this.state.connected || !entry.opened) return;
        const payload = encodeBase64(typeof data === "string" ? utf8Encoder.encode(data) : data);
        this.#send("streamWrite", { panel, data: payload }).catch(() => {});
      },
      resize: (nextCols, nextRows) => {
        entry.cols = nextCols;
        entry.rows = nextRows;
        if (this.#terminalStreams.get(panel) === entry && this.state.connected && entry.opened)
          this.#send("streamResize", { panel, cols: nextCols, rows: nextRows }).catch(() => {});
      },
      close: () => {
        if (this.#terminalStreams.get(panel) !== entry) return;
        this.#terminalStreams.delete(panel);
        if (entry.id) this.#terminalStreamIds.delete(entry.id);
        if (this.state.connected && entry.opened) this.#send("streamClose", { panel }).catch(() => {});
        entry.opened = false;
        entry.id = 0;
      },
    };
  }

  #openTerminalStream(entry) {
    if (!this.state.connected || this.#terminalStreams.get(entry.panel) !== entry) return;
    entry.opened = true;
    const { panel, source, cols, rows } = entry;
    this.#send("streamOpen", { panel, source, cols, rows })
      .then((reply) => {
        if (this.#terminalStreams.get(panel) !== entry) return;
        if (entry.id) this.#terminalStreamIds.delete(entry.id);
        entry.id = reply.stream;
        this.#terminalStreamIds.set(reply.stream, entry);
        entry.onSnapshot?.(decodeBase64(reply.snapshot));
        if (reply.closed) entry.onClosed?.(reply.exitCode ?? 0);
      })
      .catch(() => {});
  }

  // Unidirectional binary data stream (live tables, plots, telemetry): calls `onData(DataView, sequence)`.
  dataStream({ node, panel, source, params = {}, hz = 60, onData, onUnsupported, onClosed } = {}) {
    const entry = { node, panel, source, params, hz, onData, onUnsupported, onClosed, id: 0, closed: false };
    this.#dataStreams.add(entry);
    if (this.state.connected) this.#openDataStream(entry);
    return {
      configure: (nextParams, nextHz) => {
        if (entry.closed) return;
        if (nextParams !== undefined) entry.params = nextParams;
        if (nextHz !== undefined) entry.hz = nextHz;
        if (this.state.connected && entry.id) {
          this.#send("dataConfigure", { stream: entry.id, params: entry.params, hz: entry.hz }).catch(() => {});
        }
      },
      close: () => {
        if (entry.closed) return;
        entry.closed = true;
        this.#dataStreams.delete(entry);
        const id = entry.id;
        entry.id = 0;
        if (id) this.#dataStreamIds.delete(id);
        if (this.state.connected && id) this.#send("dataClose", { stream: id }).catch(() => {});
      },
    };
  }

  #openDataStream(entry) {
    if (!this.state.connected || entry.closed || !this.#dataStreams.has(entry)) return;
    const payload = { params: entry.params, hz: entry.hz };
    if (entry.node !== undefined) payload.node = entry.node;
    else {
      payload.panel = entry.panel;
      if (entry.source) payload.source = entry.source;
    }
    this.#send("dataOpen", payload)
      .then((reply) => {
        if (entry.closed || !this.#dataStreams.has(entry)) {
          if (reply?.stream && this.state.connected) this.#send("dataClose", { stream: reply.stream }).catch(() => {});
          return;
        }
        if (!reply?.supported || !reply?.stream) {
          entry.id = 0;
          entry.onUnsupported?.();
          return;
        }
        if (entry.id) this.#dataStreamIds.delete(entry.id);
        entry.id = reply.stream;
        this.#dataStreamIds.set(reply.stream, entry);
      })
      .catch(() => {
        if (!entry.closed) entry.onUnsupported?.();
      });
  }

  // u32 stream, a, b, kind (0 = frame, 1 = data); u64 number/sequence; then payload (8-byte aligned).
  #receiveBinary(buffer) {
    const header = new DataView(buffer, 0, 24);
    const kind = header.getUint32(12, true);
    if (kind === 1) {
      const id = header.getUint32(0, true);
      const stream = this.#dataStreamIds.get(id);
      if (!stream) return;
      const size = header.getUint32(4, true);
      const sequence = Number(header.getBigUint64(16, true));
      if (this.state.connected) this.#send("dataAck", { stream: id }).catch(() => {});
      stream.onData?.(new DataView(buffer, 24, size), sequence);
      return;
    }
    const stream = this.#streamIds.get(header.getUint32(0, true));
    stream?.onFrame({
      width: header.getUint32(4, true),
      height: header.getUint32(8, true),
      number: Number(header.getBigUint64(16, true)),
      pixels: new Uint8Array(buffer, 24),
    });
  }

  #update(fields) {
    this.state = { ...this.state, ...fields };
    for (const listener of this.#listeners) listener();
  }

  #send(op, fields) {
    const req = this.#nextRequest++;
    this.#socket.send(JSON.stringify({ req, op, ...fields }));
    return new Promise((resolve, reject) => this.#requests.set(req, { resolve, reject }));
  }

  #open() {
    const { url, token } = this.#connection;
    const socket = new WebSocket(`${url}/?token=${encodeURIComponent(token)}`);
    this.#socket = socket;
    socket.binaryType = "arraybuffer";
    socket.onopen = () => this.#hello();
    socket.onmessage = (event) =>
      typeof event.data === "string" ? this.#receive(JSON.parse(event.data)) : this.#receiveBinary(event.data);
    socket.onclose = () => this.#closed();
  }

  async #hello() {
    try {
      const reply = await this.#send("hello", { protocol: Protocol });
      this.#update({ connected: true, error: null, errorCode: null });
      this.#applySnapshot(reply.snapshot);
      if (this.state.selected !== null) this.#send("select", { id: this.state.selected }).catch(() => {});
      const ids = [...this.#watchers.keys()];
      if (ids.length) await this.#send("watch", { ids, hz: WatchHz });
      this.#sharedFrames = Boolean(await window.wguiFrames?.available().catch(() => false));
      this.#streamIds.clear();
      for (const stream of this.#streams.values()) {
        stream.id = 0;
        this.#openFrames(stream);
      }
      this.#terminalStreamIds.clear();
      for (const entry of this.#terminalStreams.values()) {
        entry.id = 0;
        entry.opened = false;
        this.#openTerminalStream(entry);
      }
      this.#dataStreamIds.clear();
      for (const entry of this.#dataStreams) {
        entry.id = 0;
        this.#openDataStream(entry);
      }
    } catch (error) {
      this.#update({ error: error.message });
    }
  }

  #closed() {
    for (const { reject } of this.#requests.values()) reject({ code: "Offline", message: "Connection to runtime lost" });
    this.#requests.clear();
    for (const { video } of this.#early.values()) video.close();
    this.#early.clear();
    for (const entry of this.#terminalStreams.values()) {
      entry.id = 0;
      entry.opened = false;
    }
    this.#terminalStreamIds.clear();
    for (const entry of this.#dataStreams) entry.id = 0;
    this.#dataStreamIds.clear();
    this.#update({ connected: false });
    setTimeout(() => this.#open(), ReconnectMs);
  }

  #applySnapshot(snapshot) {
    if (snapshot?.nodes) this.#update({ nodes: snapshot.nodes, pending: snapshot.pending, panels: snapshot.panels, panelViews: snapshot.panelViews, floatingViews: snapshot.floatingViews ?? [], panelBars: snapshot.panelBars ?? {}, contextMenus: snapshot.contextMenus ?? {}, windowBar: snapshot.windowBar ?? null, selectedPath: snapshot.selectedPath ?? "", windows: snapshot.windows, groups: snapshot.groups ?? [], layout: snapshot.layout ?? null, layoutEdits: snapshot.layoutEdits ?? 0, layoutStructureEdit: snapshot.layoutStructureEdit ?? 0, styleFile: snapshot.styleFile ?? null, locale: snapshot.locale ?? "en", localeRevision: snapshot.localeRevision ?? 0, iconsRevision: snapshot.iconsRevision ?? 0, binds: snapshot.binds ?? {}, bindsRevision: snapshot.bindsRevision ?? 0, revision: snapshot.revision, snapPx: snapshot.snapPx ?? 0 });
  }

  #receive(message) {
    if (message.event === "tree") return this.#applySnapshot(message.snapshot);
    if (message.event === "values") return this.#applyValues(message.values, message.links ?? {}, message.referenceCounts ?? {});
    if (message.event === "windowCommand") {
      for (const listener of this.#windowCommandListeners) listener(message.window, message.command);
      return;
    }
    if (message.event === "screenshot") {
      for (const listener of this.#screenshotListeners) listener(message);
      return;
    }
    if (message.event === "frameFit") {
      const stream = this.#streamIds.get(message.stream);
      if (stream) {
        stream.contain = Boolean(message.contain);
        stream.onFit?.(stream.contain);
      }
      return;
    }
    if (message.event === "streamData") {
      const entry = this.#terminalStreamIds.get(message.stream);
      entry?.onData?.(decodeBase64(message.data));
      return;
    }
    if (message.event === "streamClosed") {
      const entry = this.#terminalStreamIds.get(message.stream);
      entry?.onClosed?.(message.exitCode ?? 0);
      return;
    }
    if (message.event === "dataClosed") {
      const entry = this.#dataStreamIds.get(message.stream);
      if (!entry) return;
      this.#dataStreamIds.delete(message.stream);
      entry.id = 0;
      entry.onClosed?.();
      return;
    }
    const pending = this.#requests.get(message.req);
    if (!pending) return;
    this.#requests.delete(message.req);
    if (message.ok) pending.resolve(message.result);
    else pending.reject(message.error);
  }

  #applyValues(values, links, referenceCounts) {
    const touched = new Set();
    for (const [id, value] of Object.entries(values)) {
      const entry = this.#watchers.get(Number(id));
      if (!entry) continue;
      entry.value = value;
      touched.add(entry);
    }
    for (const [id, link] of Object.entries(links)) {
      const entry = this.#watchers.get(Number(id));
      if (!entry) continue;
      entry.link = link;
      touched.add(entry);
    }
    for (const [id, count] of Object.entries(referenceCounts)) {
      const entry = this.#watchers.get(Number(id));
      if (!entry) continue;
      entry.referenceCount = count;
      touched.add(entry);
    }
    for (const entry of touched)
      for (const callback of entry.callbacks) callback(entry.value, entry.link, entry.referenceCount);
  }
}

export const client = new Client();
