import assert from "node:assert/strict";
import { test } from "node:test";

let activePeer = null;
const sockets = [];

test("the client batches watches and delivers each value with its link and reference count", async () => {
  globalThis.location = { hash: "#url=ws%3A%2F%2F127.0.0.1&token=test" };
  globalThis.window = {};
  globalThis.WebSocket = class {
    sent = [];
    constructor() {
      activePeer = this;
      sockets.push(this);
    }
    send(message) {
      const request = JSON.parse(message);
      this.sent.push(request);
      if (request.op === "streamOpen") {
        queueMicrotask(() =>
          this.receive({
            req: request.req,
            ok: true,
            result: { stream: 7, snapshot: btoa("snap"), closed: false, exitCode: 0 },
          }),
        );
      } else if (request.op === "dataOpen") {
        queueMicrotask(() =>
          this.receive({
            req: request.req,
            ok: true,
            result: { stream: 19, supported: true },
          }),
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
});

test("client.stream frames base64 I/O, decodes streamData/streamClosed, and re-opens on reconnect", async () => {
  const { client } = await import("../src/client.js");
  const events = [];
  const handle = client.stream("term-1", {
    source: "Terminal-wgui::Pty",
    cols: 100,
    rows: 30,
    onSnapshot: (bytes) => events.push(["snap", new TextDecoder().decode(bytes)]),
    onData: (bytes) => events.push(["data", new TextDecoder().decode(bytes)]),
    onClosed: (code) => events.push(["closed", code]),
  });
  await Promise.resolve();
  await Promise.resolve();
  assert.equal(activePeer.sent.at(-1).op, "streamOpen");
  assert.deepEqual(events[0], ["snap", "snap"]);

  handle.write("pwd\n");
  handle.resize(120, 40);
  await Promise.resolve();
  await Promise.resolve();
  const writeReq = activePeer.sent.find((r) => r.op === "streamWrite");
  assert.equal(writeReq.data, btoa("pwd\n"));
  const resizeReq = activePeer.sent.find((r) => r.op === "streamResize");
  assert.equal(resizeReq.cols, 120);
  assert.equal(resizeReq.rows, 40);

  activePeer.receive({ event: "streamData", stream: 7, data: btoa("out!") });
  activePeer.receive({ event: "streamClosed", stream: 7, exitCode: 3 });
  assert.deepEqual(events.slice(1), [["data", "out!"], ["closed", 3]]);

  // Simulate disconnect and reconnect; active stream must re-open automatically.
  const oldSetTimeout = globalThis.setTimeout;
  let reconnect = null;
  globalThis.setTimeout = (fn) => { reconnect = fn; };
  try {
    activePeer.onclose();
    assert.equal(client.getState().connected, false);
    assert.equal(typeof reconnect, "function");
    reconnect();
    await activePeer.onopen();
    assert.equal(sockets.length, 2);
    assert.ok(activePeer.sent.some((r) => r.op === "streamOpen" && r.panel === "term-1"));
  } finally {
    globalThis.setTimeout = oldSetTimeout;
  }

  handle.close();
  assert.ok(activePeer.sent.some((r) => r.op === "streamClose" && r.panel === "term-1"));
});

test("client.dataStream dispatches binary data frames, sends dataAck, reconfigures, and re-opens on reconnect", async () => {
  const { client } = await import("../src/client.js");
  const received = [];
  let closed = 0;
  const ds = client.dataStream({
    node: 42,
    params: { first: 0, count: 4 },
    hz: 60,
    onData: (view, sequence) => received.push({ sequence, value: view.getFloat32(0, true) }),
    onClosed: () => { closed += 1; },
  });
  await Promise.resolve();
  await Promise.resolve();
  assert.ok(activePeer.sent.some((r) => r.op === "dataOpen" && r.node === 42));

  const buf = new ArrayBuffer(32);
  const hdr = new DataView(buf);
  hdr.setUint32(0, 19, true);
  hdr.setUint32(4, 4, true);
  hdr.setUint32(12, 1, true);
  hdr.setBigUint64(16, 5n, true);
  hdr.setFloat32(24, 3.25, true);
  activePeer.receiveBinary(buf);

  assert.deepEqual(received, [{ sequence: 5, value: 3.25 }]);
  assert.ok(activePeer.sent.some((r) => r.op === "dataAck" && r.stream === 19));

  ds.configure({ first: 10, count: 8 }, 30);
  await Promise.resolve();
  assert.ok(activePeer.sent.some((r) => r.op === "dataConfigure" && r.stream === 19 && r.params.first === 10 && r.hz === 30));

  const oldSetTimeout = globalThis.setTimeout;
  let reconnect = null;
  globalThis.setTimeout = (fn) => { reconnect = fn; };
  try {
    activePeer.onclose();
    reconnect();
    await activePeer.onopen();
    await Promise.resolve();
    await Promise.resolve();
    assert.ok(activePeer.sent.some((r) => r.op === "dataOpen" && r.node === 42));
  } finally {
    globalThis.setTimeout = oldSetTimeout;
  }

  activePeer.receive({ event: "dataClosed", stream: 19 });
  assert.equal(closed, 1);
  ds.close();
});
