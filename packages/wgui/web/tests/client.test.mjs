import assert from "node:assert/strict";
import { test } from "node:test";

let activePeer = null;
const sockets = [];
const textDecoder = new TextDecoder();

function binaryPacket(channel, a, b, kind, seq, payloadBytes) {
  const buf = new ArrayBuffer(24 + payloadBytes.byteLength);
  const hdr = new DataView(buf);
  hdr.setUint32(0, channel, true);
  hdr.setUint32(4, a, true);
  hdr.setUint32(8, b, true);
  hdr.setUint32(12, kind, true);
  hdr.setBigUint64(16, BigInt(seq), true);
  new Uint8Array(buf, 24).set(payloadBytes);
  return buf;
}

test("the client batches watches and delivers each value with its link and reference count", async () => {
  globalThis.location = { hash: "#url=ws%3A%2F%2F127.0.0.1&token=test" };
  globalThis.window = {};
  globalThis.WebSocket = class {
    sent = [];
    sentBinary = [];
    constructor() {
      activePeer = this;
      sockets.push(this);
    }
    send(message) {
      if (message instanceof ArrayBuffer) {
        this.sentBinary.push(message);
        return;
      }
      const request = JSON.parse(message);
      this.sent.push(request);
      if (request.op === "channelOpen" && request.kind === "terminal") {
        queueMicrotask(() =>
          this.receive({ req: request.req, ok: true, result: { channel: 7, supported: true } }),
        );
      } else if (request.op === "channelOpen" && request.kind === "data") {
        queueMicrotask(() =>
          this.receive({ req: request.req, ok: true, result: { channel: 19, supported: true } }),
        );
      } else {
        queueMicrotask(() => this.receive({ req: request.req, ok: true, result: {} }));
      }
    }
    receive(message) { this.onmessage({ data: JSON.stringify(message) }); }
    receiveBinary(buffer) { this.onmessage({ data: buffer }); }
  };

  const { client } = await import("../src/client.js");
  await activePeer.onopen();
  const updates = [];
  client.watch(10, (value, link, count) => updates.push([10, value, link, count]));
  client.watch(11, (value, link, count) => updates.push([11, value, link, count]));
  const cancel = client.watch(12, () => {});
  cancel();
  await Promise.resolve();

  const requests = activePeer.sent.filter(({ op }) => op === "watch");
  assert.equal(requests.length, 1);
  assert.deepEqual(requests[0].ids, [10, 11]);
  const link = { name: "right", broken: false };
  activePeer.receive({ event: "values", values: { 10: 0.6, 11: [100, 200] }, links: { 10: link, 11: null } });
  assert.deepEqual(updates, [[10, 0.6, link, undefined], [11, [100, 200], null, undefined]]);

  activePeer.receive({ event: "values", values: {}, referenceCounts: { 11: 2 } });
  client.watch(11, (value, link, count) => updates.push(["cached", value, link, count]));
  activePeer.receive({ event: "values", values: {}, referenceCounts: { 11: 0 } });
  assert.deepEqual(updates.slice(2), [
    [11, [100, 200], null, 2],
    ["cached", [100, 200], null, 2],
    [11, [100, 200], null, 0],
    ["cached", [100, 200], null, 0],
  ]);

  const revBefore = client.getState().revision;
  activePeer.receive({ event: "selection", selected: 42, selectedPath: "/Target" });
  assert.equal(client.getState().selected, 42);
  assert.equal(client.getState().selectedPath, "/Target");
  assert.equal(client.getState().revision, revBefore);
});

test("client.sdk.channel('terminal') sends raw binary I/O, decodes kind=2 snapshots/chunks, and re-opens on reconnect", async () => {
  const { client } = await import("../src/client.js");
  const events = [];
  const size = { cols: 100, rows: 30 };
  const handle = client.sdk.channel("terminal", {
    openParams: () => ({ panel: "term-1", source: "Terminal-wgui::Pty", ...size }),
    onBinary: ({ b, bytes }) => {
      if (b === 1) events.push(["snap", textDecoder.decode(bytes)]);
      else events.push(["data", textDecoder.decode(bytes)]);
    },
    onMeta: (message) => {
      if (message.closed) events.push(["closed", message.exitCode]);
    },
  });
  await Promise.resolve();
  await Promise.resolve();
  const openReq = activePeer.sent.find((r) => r.op === "channelOpen" && r.kind === "terminal");
  assert.equal(openReq.panel, "term-1");

  handle.write("pwd\n");
  Object.assign(size, { cols: 120, rows: 40 });
  handle.send(size);
  await Promise.resolve();
  assert.equal(activePeer.sentBinary.length, 1);
  const binHdr = new DataView(activePeer.sentBinary[0]);
  assert.equal(binHdr.getUint32(0, true), 7);
  assert.equal(textDecoder.decode(new Uint8Array(activePeer.sentBinary[0], 4)), "pwd\n");

  const resizeReq = activePeer.sent.find((r) => r.op === "channelSend" && r.channel === 7);
  assert.equal(resizeReq.cols, 120);
  assert.equal(resizeReq.rows, 40);

  activePeer.receiveBinary(binaryPacket(7, 4, 1, 2, 1, new TextEncoder().encode("snap")));
  activePeer.receiveBinary(binaryPacket(7, 4, 0, 2, 2, new TextEncoder().encode("out!")));
  activePeer.receive({ event: "channelMeta", channel: 7, closed: true, exitCode: 3 });
  assert.deepEqual(events, [["snap", "snap"], ["data", "out!"], ["closed", 3]]);

  const oldSetTimeout = globalThis.setTimeout;
  let reconnect = null;
  globalThis.setTimeout = (fn) => { reconnect = fn; };
  try {
    activePeer.onclose();
    assert.equal(client.getState().connected, false);
    reconnect();
    await activePeer.onopen();
    await Promise.resolve();
    await Promise.resolve();
    assert.equal(sockets.length, 2);
    assert.ok(activePeer.sent.some((r) => r.op === "channelOpen" && r.kind === "terminal" && r.panel === "term-1"));
  } finally {
    globalThis.setTimeout = oldSetTimeout;
  }

  handle.close();
  assert.ok(activePeer.sent.some((r) => r.op === "channelClose" && r.channel === 7));
});

test("client.dataStream dispatches binary data frames, sends channelAck, reconfigures, and re-opens on reconnect", async () => {
  const { client } = await import("../src/client.js");
  const received = [];
  let closed = 0;
  const ds = client.dataStream({
    table: 42,
    params: { first: 0, count: 4 },
    hz: 60,
    onData: (view, sequence) => received.push({ sequence, value: view.getFloat32(0, true) }),
    onClosed: () => { closed += 1; },
  });
  await Promise.resolve();
  await Promise.resolve();
  assert.ok(activePeer.sent.some((r) => r.op === "channelOpen" && r.kind === "data" && r.table === 42));

  const payload = new Uint8Array(4);
  new DataView(payload.buffer).setFloat32(0, 3.25, true);
  activePeer.receiveBinary(binaryPacket(19, 4, 0, 1, 5, payload));

  assert.deepEqual(received, [{ sequence: 5, value: 3.25 }]);
  assert.ok(activePeer.sent.some((r) => r.op === "channelAck" && r.channel === 19));

  ds.configure({ first: 10, count: 8 }, 30);
  await Promise.resolve();
  assert.ok(activePeer.sent.some((r) => r.op === "channelSend" && r.channel === 19 && r.params.first === 10 && r.hz === 30));

  const oldSetTimeout = globalThis.setTimeout;
  let reconnect = null;
  globalThis.setTimeout = (fn) => { reconnect = fn; };
  try {
    activePeer.onclose();
    reconnect();
    await activePeer.onopen();
    await Promise.resolve();
    await Promise.resolve();
    assert.ok(activePeer.sent.some((r) => r.op === "channelOpen" && r.kind === "data" && r.table === 42));
  } finally {
    globalThis.setTimeout = oldSetTimeout;
  }

  activePeer.receive({ event: "channelClosed", channel: 19 });
  assert.equal(closed, 1);
  ds.close();
});

test("LatticeClient runs onOpen before setting connected=true and opens reactive channels once", async () => {
  const { LatticeClient } = await import("../packages/lattice-sdk/src/index.ts");
  let peer = null;
  const PrevWebSocket = globalThis.WebSocket;
  globalThis.WebSocket = class {
    sent = [];
    constructor() { peer = this; }
    send(raw) {
      const req = JSON.parse(raw);
      this.sent.push(req);
      if (req.op === "hello") {
        queueMicrotask(() => this.onmessage({ data: JSON.stringify({ req: req.req, ok: true, result: { protocol: 2, snapshot: { nodes: [] } } }) }));
      } else {
        queueMicrotask(() => this.onmessage({ data: JSON.stringify({ req: req.req, ok: true, result: { channel: 1, supported: true } }) }));
      }
    }
  };
  try {
    let onOpenResolved = false;
    const sdk = new LatticeClient({
      protocol: 2,
      onOpen: async () => {
        await Promise.resolve();
        onOpenResolved = true;
      },
    });
    const openedDuringConnect = [];
    let reactiveHandle = null;
    sdk.subscribe(() => {
      if (sdk.getState().connected && !reactiveHandle) {
        openedDuringConnect.push(onOpenResolved);
        reactiveHandle = sdk.channel("frame", { openParams: () => ({ area: "main", shared: onOpenResolved }) });
      }
    });
    sdk.connect("ws://127.0.0.1", "tok");
    await peer.onopen();
    for (let i = 0; i < 4; ++i) await Promise.resolve();
    assert.deepEqual(openedDuringConnect, [true]);
    const opens = peer.sent.filter((m) => m.op === "channelOpen");
    assert.equal(opens.length, 1);
    assert.equal(opens[0].shared, true);
    reactiveHandle?.close();
  } finally {
    globalThis.WebSocket = PrevWebSocket;
  }
});
