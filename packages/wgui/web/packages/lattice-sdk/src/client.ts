import type {
  BatchOp,
  ChannelBinaryPacket,
  ChannelHandle,
  ChannelKind,
  ChannelOptions,
  DataStreamHandle,
  DataStreamOptions,
  ExportId,
  LatticeClientOptions,
  LatticeState,
  LatticeValue,
  LinkInfo,
  NodeDescription,
  NodeId,
  ProtocolError,
  ReferenceEntry,
  TableWindow,
  TreeNode,
  TreeSnapshot,
  WatchCallback,
} from "./types.ts";

interface PendingRequest {
  resolve: (result: unknown) => void;
  reject: (error: ProtocolError) => void;
}

interface WatchEntry {
  callbacks: Set<WatchCallback>;
  value: LatticeValue | undefined;
  link: LinkInfo | null | undefined;
  referenceCount: number | undefined;
}

interface ChannelEntry {
  kind: ChannelKind;
  options: ChannelOptions;
  id: number;
  closed: boolean;
}

const DefaultProtocol = 2;
const DefaultReconnectMs = 1000;
const DefaultWatchHz = 30;
const BinaryHeaderSize = 24;
const utf8Encoder = new TextEncoder();

export class LatticeClient {
  #socket: WebSocket | null = null;
  #url: string | null = null;
  #token: string | null = null;
  #protocol: number;
  #reconnectMs: number;
  #watchHz: number;
  #reconnectTimer: ReturnType<typeof setTimeout> | null = null;
  #closedManually = false;
  #nextRequest = 1;
  #requests = new Map<number, PendingRequest>();
  #watchers = new Map<ExportId, WatchEntry>();
  #pendingWatches: Set<ExportId> | null = null;
  #listeners = new Set<() => void>();
  #channels = new Set<ChannelEntry>();
  #channelIds = new Map<number, ChannelEntry>();
  #options: LatticeClientOptions;

  state: LatticeState = {
    connected: false,
    nodes: [],
    pending: [],
    revision: 0,
    error: null,
    errorCode: null,
  };

  constructor(options: LatticeClientOptions = {}) {
    this.#options = options;
    this.#protocol = options.protocol ?? DefaultProtocol;
    this.#reconnectMs = options.reconnectMs ?? DefaultReconnectMs;
    this.#watchHz = options.watchHz ?? DefaultWatchHz;
    if (options.url && options.token) this.connect(options.url, options.token);
  }

  connect(url: string, token: string): void {
    this.#clearReconnect();
    this.#url = url;
    this.#token = token;
    this.#closedManually = false;
    this.#open();
  }

  disconnect(): void {
    this.#closedManually = true;
    this.#clearReconnect();
    const socket = this.#socket;
    this.#socket = null;
    if (socket) {
      socket.onclose = null;
      socket.close();
    }
    this.#rejectAllRequests("Connection closed");
    this.#resetChannels();
    this.#update({ connected: false });
  }

  subscribe = (listener: () => void): (() => void) => {
    this.#listeners.add(listener);
    return () => {
      this.#listeners.delete(listener);
    };
  };

  getState = (): LatticeState => this.state;

  pathOf(id: NodeId | null | undefined): string {
    if (id === null || id === undefined) return "";
    const byId = new Map<NodeId, TreeNode>(this.state.nodes.map((item) => [item.id, item]));
    const parts: string[] = [];
    for (let cur = byId.get(id); cur && cur.depth > 0; cur = cur.parent !== null ? byId.get(cur.parent) : undefined) {
      parts.push(cur.type ? (cur.name ? `${cur.type}:${cur.name}` : cur.type) : cur.name);
    }
    return parts.length ? `/${parts.reverse().join("/")}` : "/";
  }

  request<T = unknown>(op: string, fields: Record<string, unknown> = {}): Promise<T> {
    if (!this.state.connected) return Promise.reject<T>({ code: "Offline", message: "Not connected to runtime" });
    return this.#send<T>(op, fields);
  }

  tree(): Promise<TreeSnapshot> { return this.request<TreeSnapshot>("tree"); }
  node(id: NodeId): Promise<NodeDescription> { return this.request<NodeDescription>("node", { id }); }
  references(id: ExportId): Promise<ReferenceEntry[]> { return this.request<ReferenceEntry[]>("references", { id }); }
  set(id: ExportId, value: LatticeValue, options?: { gesture?: string }): Promise<null> {
    return this.request<null>("set", options?.gesture ? { id, value, gesture: options.gesture } : { id, value });
  }
  reset(id: ExportId): Promise<null> { return this.request<null>("reset", { id }); }
  setLock(id: ExportId, locked: boolean): Promise<null> { return this.request<null>("setLock", { id, locked }); }
  link(id: ExportId, target: string, options?: { gesture?: string }): Promise<null> {
    return this.request<null>("link", options?.gesture ? { id, target, gesture: options.gesture } : { id, target });
  }
  unlink(id: ExportId): Promise<null> { return this.request<null>("unlink", { id }); }
  rows(id: ExportId, first: number, count: number): Promise<TableWindow> {
    return this.request<TableWindow>("rows", { id, first, count });
  }
  setCell(id: ExportId, row: number, column: string, value: LatticeValue, options?: { gesture?: string }): Promise<null> {
    return this.request<null>("setCell", options?.gesture ? { id, row, column, value, gesture: options.gesture } : { id, row, column, value });
  }
  invoke(id: ExportId, args: LatticeValue[] = []): Promise<LatticeValue[]> {
    return this.request<LatticeValue[]>("invoke", { id, args });
  }
  batch(ops: BatchOp[], options?: { label?: string; kind?: string; gesture?: string }): Promise<unknown[]> {
    const payload: Record<string, unknown> = { ops };
    if (options?.label) payload.label = options.label;
    if (options?.kind) payload.kind = options.kind;
    if (options?.gesture) payload.gesture = options.gesture;
    return this.request<unknown[]>("batch", payload);
  }

  watch(id: ExportId, callback: WatchCallback): () => void {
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

  channel(kind: ChannelKind, options: ChannelOptions = {}): ChannelHandle {
    const entry: ChannelEntry = { kind, options, id: 0, closed: false };
    this.#channels.add(entry);
    if (this.state.connected) this.#openChannel(entry);
    return {
      id: () => entry.id,
      send: (fields) => {
        if (!entry.closed && entry.id && this.state.connected) {
          this.#send("channelSend", { channel: entry.id, ...fields }).catch(() => {});
        }
      },
      write: (data) => {
        if (entry.closed || !entry.id || !this.state.connected || !this.#socket) return;
        const payload = typeof data === "string"
          ? utf8Encoder.encode(data)
          : data instanceof Uint8Array ? data : new Uint8Array(data);
        const packet = new Uint8Array(4 + payload.byteLength);
        new DataView(packet.buffer).setUint32(0, entry.id, true);
        packet.set(payload, 4);
        this.#socket.send(packet.buffer);
      },
      ack: () => {
        if (!entry.closed && entry.id && this.state.connected) {
          this.#send("channelAck", { channel: entry.id }).catch(() => {});
        }
      },
      close: () => {
        if (entry.closed) return;
        entry.closed = true;
        this.#channels.delete(entry);
        const id = entry.id;
        entry.id = 0;
        if (id) this.#channelIds.delete(id);
        if (this.state.connected && id) this.#send("channelClose", { channel: id }).catch(() => {});
      },
    };
  }

  dataStream({ table, panel, source, params = {}, hz = 60, onData, onUnsupported, onClosed }: DataStreamOptions = {}): DataStreamHandle {
    let curParams = params;
    let curHz = hz;
    let dirty = false;
    const handle = this.channel("data", {
      openParams: () => {
        dirty = false;
        return table !== undefined ? { table, params: curParams, hz: curHz } : { panel, ...(source ? { source } : {}), params: curParams, hz: curHz };
      },
      onOpen: () => {
        if (!dirty) return;
        dirty = false;
        handle.send({ params: curParams, hz: curHz });
      },
      onBinary: ({ view, sequence }) => {
        handle.ack();
        onData?.(view, sequence);
      },
      onUnsupported,
      onClosed,
    });
    return {
      configure: (nextParams, nextHz) => {
        if (nextParams !== undefined) curParams = nextParams;
        if (nextHz !== undefined) curHz = nextHz;
        if (handle.id()) handle.send({ params: curParams, hz: curHz });
        else dirty = true;
      },
      close: () => handle.close(),
    };
  }

  setError(error: string | null, errorCode: string | null = null): void {
    this.#update({ error, errorCode });
  }

  #watchTogether(id: ExportId): void {
    if (this.#pendingWatches) {
      this.#pendingWatches.add(id);
      return;
    }
    this.#pendingWatches = new Set([id]);
    queueMicrotask(() => {
      if (!this.#pendingWatches) return;
      const ids = [...this.#pendingWatches].filter((item) => this.#watchers.has(item));
      this.#pendingWatches = null;
      if (this.state.connected && ids.length) this.#send("watch", { ids, hz: this.#watchHz }).catch(() => {});
    });
  }

  #openChannel(entry: ChannelEntry): void {
    if (!this.state.connected || entry.closed || !this.#channels.has(entry)) return;
    const raw = entry.options.openParams;
    const params = typeof raw === "function" ? raw() : raw ?? {};
    this.#send<Record<string, unknown>>("channelOpen", { kind: entry.kind, ...params })
      .then((reply) => {
        const id = typeof reply?.channel === "number" ? reply.channel : 0;
        if (entry.closed || !this.#channels.has(entry)) {
          if (id && this.state.connected) this.#send("channelClose", { channel: id }).catch(() => {});
          return;
        }
        if (reply?.supported === false || !id) {
          entry.id = 0;
          entry.options.onUnsupported?.();
          return;
        }
        if (entry.id) this.#channelIds.delete(entry.id);
        entry.id = id;
        this.#channelIds.set(id, entry);
        entry.options.onOpen?.(reply, id);
      })
      .catch(() => {
        if (!entry.closed) entry.options.onUnsupported?.();
      });
  }

  #receiveBinary(buffer: ArrayBuffer): void {
    if (buffer.byteLength < BinaryHeaderSize) return;
    const header = new DataView(buffer, 0, BinaryHeaderSize);
    const id = header.getUint32(0, true);
    const entry = this.#channelIds.get(id);
    if (!entry) return;
    const a = header.getUint32(4, true);
    const b = header.getUint32(8, true);
    const kind = header.getUint32(12, true);
    const sequence = Number(header.getBigUint64(16, true));
    const payloadLength = Math.max(0, buffer.byteLength - BinaryHeaderSize);
    const length = kind === 0 ? payloadLength : Math.min(a, payloadLength);
    const packet: ChannelBinaryPacket = {
      channel: id,
      a,
      b,
      kind,
      sequence,
      view: new DataView(buffer, BinaryHeaderSize, length),
      bytes: new Uint8Array(buffer, BinaryHeaderSize, length),
    };
    entry.options.onBinary?.(packet);
  }

  #update(fields: Partial<LatticeState>): void {
    this.state = { ...this.state, ...fields };
    for (const listener of this.#listeners) listener();
  }

  #send<T = unknown>(op: string, fields: Record<string, unknown> = {}): Promise<T> {
    if (!this.#socket) return Promise.reject<T>({ code: "Offline", message: "Not connected to runtime" });
    const req = this.#nextRequest++;
    this.#socket.send(JSON.stringify({ req, op, ...fields }));
    return new Promise<T>((resolve, reject) => {
      this.#requests.set(req, { resolve: resolve as (result: unknown) => void, reject });
    });
  }

  #open(): void {
    if (!this.#url || !this.#token) return;
    const socket = new WebSocket(`${this.#url}/?token=${encodeURIComponent(this.#token)}`);
    this.#socket = socket;
    socket.binaryType = "arraybuffer";
    socket.onopen = () => this.#hello();
    socket.onmessage = (event: MessageEvent) => {
      if (typeof event.data === "string") this.#receive(JSON.parse(event.data) as Record<string, unknown>);
      else if (event.data instanceof ArrayBuffer) this.#receiveBinary(event.data);
    };
    socket.onclose = () => this.#closed();
  }

  async #hello(): Promise<void> {
    try {
      const reply = await this.#send<{ protocol: number; snapshot?: TreeSnapshot }>("hello", { protocol: this.#protocol });
      if (reply?.snapshot?.nodes) this.#applySnapshot(reply.snapshot);
      await this.#options.onOpen?.(reply?.snapshot);
      const existingChannels = [...this.#channels];
      this.#channelIds.clear();
      this.#update({ connected: true, error: null, errorCode: null });
      for (const entry of existingChannels) {
        if (!entry.closed && this.#channels.has(entry)) {
          entry.id = 0;
          this.#openChannel(entry);
        }
      }
      const ids = [...this.#watchers.keys()];
      if (ids.length) await this.#send("watch", { ids, hz: this.#watchHz });
    } catch (error) {
      const protocolError = error as ProtocolError;
      this.#update({ error: protocolError?.message ?? String(error), errorCode: protocolError?.code ?? null });
      this.#options.onError?.(protocolError);
    }
  }

  #rejectAllRequests(message: string): void {
    for (const { reject } of this.#requests.values()) reject({ code: "Offline", message });
    this.#requests.clear();
  }

  #resetChannels(): void {
    for (const entry of this.#channels) entry.id = 0;
    this.#channelIds.clear();
  }

  #clearReconnect(): void {
    if (this.#reconnectTimer !== null) {
      clearTimeout(this.#reconnectTimer);
      this.#reconnectTimer = null;
    }
  }

  #closed(): void {
    this.#rejectAllRequests("Connection to runtime lost");
    this.#resetChannels();
    this.#update({ connected: false });
    this.#options.onClose?.();
    if (!this.#closedManually && this.#url && this.#token) {
      this.#reconnectTimer = setTimeout(() => this.#open(), this.#reconnectMs);
    }
  }

  #applySnapshot(snapshot: TreeSnapshot): void {
    if (!snapshot?.nodes) return;
    this.#options.onSnapshot?.(snapshot);
    this.#update({ nodes: snapshot.nodes, pending: snapshot.pending ?? [], revision: snapshot.revision ?? 0 });
  }

  #receive(message: Record<string, unknown>): void {
    if (message.event === "tree") return this.#applySnapshot(message.snapshot as TreeSnapshot);
    if (message.event === "values") {
      return this.#applyValues(
        (message.values as Record<string, LatticeValue> | undefined) ?? {},
        (message.links as Record<string, LinkInfo | null> | undefined) ?? {},
        (message.referenceCounts as Record<string, number> | undefined) ?? {},
      );
    }
    if (message.event === "channelMeta" || message.event === "channelClosed") {
      const id = message.channel;
      const entry = typeof id === "number" ? this.#channelIds.get(id) : undefined;
      if (!entry) return;
      if (message.event === "channelMeta") {
        entry.options.onMeta?.(message);
      } else {
        this.#channelIds.delete(id as number);
        entry.id = 0;
        entry.options.onClosed?.();
      }
      return;
    }
    if (typeof message.event === "string" && this.#options.onEvent?.(message)) return;
    const req = message.req;
    if (typeof req !== "number") return;
    const pending = this.#requests.get(req);
    if (!pending) return;
    this.#requests.delete(req);
    if (message.ok) pending.resolve(message.result);
    else pending.reject(message.error as ProtocolError);
  }

  #applyValues(
    values: Record<string, LatticeValue>,
    links: Record<string, LinkInfo | null>,
    referenceCounts: Record<string, number>,
  ): void {
    const touched = new Set<WatchEntry>();
    for (const [id, value] of Object.entries(values)) {
      const entry = this.#watchers.get(Number(id));
      if (entry) { entry.value = value; touched.add(entry); }
    }
    for (const [id, link] of Object.entries(links)) {
      const entry = this.#watchers.get(Number(id));
      if (entry) { entry.link = link; touched.add(entry); }
    }
    for (const [id, count] of Object.entries(referenceCounts)) {
      const entry = this.#watchers.get(Number(id));
      if (entry) { entry.referenceCount = count; touched.add(entry); }
    }
    for (const entry of touched) {
      for (const callback of entry.callbacks) callback(entry.value, entry.link, entry.referenceCount);
    }
  }
}
