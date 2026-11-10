// One connection to the runtime, shared by every panel; state outside React survives moving a panel.
const Protocol = 1;
const ReconnectMs = 1000;
const WatchHz = 5;

function connectionFromLocation() {
  const parameters = new URLSearchParams(location.hash.slice(1));
  return { url: parameters.get("url"), token: parameters.get("token") };
}

class Client {
  #socket = null;
  #nextRequest = 1;
  #requests = new Map();
  #watchers = new Map();
  #listeners = new Set();
  #connection = connectionFromLocation();

  state = { connected: false, nodes: [], pending: [], revision: 0, selected: null, error: null, composition: null, panels: [], panelSets: null, windows: [] };

  constructor() {
    if (this.#connection.url && this.#connection.token) this.#open();
    else this.#update({ error: "Нет адреса runtime: запустите интерфейс из LatticeLab" });
  }

  subscribe = (listener) => {
    this.#listeners.add(listener);
    return () => this.#listeners.delete(listener);
  };

  getState = () => this.state;

  select(id) {
    this.#update({ selected: id });
  }

  request(op, fields = {}) {
    if (!this.state.connected) return Promise.reject({ code: "Offline", message: "Нет связи с runtime" });
    return this.#send(op, fields);
  }

  // One subscription per export however many panels show it.
  watch(id, callback) {
    let entry = this.#watchers.get(id);
    if (!entry) {
      entry = { callbacks: new Set(), value: undefined };
      this.#watchers.set(id, entry);
      if (this.state.connected) this.#send("watch", { ids: [id], hz: WatchHz }).catch(() => {});
    }
    entry.callbacks.add(callback);
    if (entry.value !== undefined) callback(entry.value);
    return () => {
      entry.callbacks.delete(callback);
      if (entry.callbacks.size) return;
      this.#watchers.delete(id);
      if (this.state.connected) this.#send("unwatch", { ids: [id] }).catch(() => {});
    };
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
    socket.onopen = () => this.#hello();
    socket.onmessage = (event) => this.#receive(JSON.parse(event.data));
    socket.onclose = () => this.#closed();
  }

  async #hello() {
    try {
      const reply = await this.#send("hello", { protocol: Protocol });
      this.#update({ connected: true, error: null, composition: reply.composition });
      this.#applySnapshot(reply.snapshot);
      const ids = [...this.#watchers.keys()];
      if (ids.length) await this.#send("watch", { ids, hz: WatchHz });
    } catch (error) {
      this.#update({ error: error.message });
    }
  }

  #closed() {
    for (const { reject } of this.#requests.values()) reject({ code: "Offline", message: "Связь с runtime потеряна" });
    this.#requests.clear();
    this.#update({ connected: false });
    setTimeout(() => this.#open(), ReconnectMs);
  }

  #applySnapshot(snapshot) {
    if (snapshot?.nodes) this.#update({ nodes: snapshot.nodes, pending: snapshot.pending, panels: snapshot.panels, panelSets: snapshot.panelSets, windows: snapshot.windows, revision: snapshot.revision });
  }

  #receive(message) {
    if (message.event === "tree") return this.#applySnapshot(message.snapshot);
    if (message.event === "values") return this.#applyValues(message.values);
    const pending = this.#requests.get(message.req);
    if (!pending) return;
    this.#requests.delete(message.req);
    if (message.ok) pending.resolve(message.result);
    else pending.reject(message.error);
  }

  #applyValues(values) {
    for (const [id, value] of Object.entries(values)) {
      const entry = this.#watchers.get(Number(id));
      if (!entry) continue;
      entry.value = value;
      for (const callback of entry.callbacks) callback(value);
    }
  }
}

export const client = new Client();
