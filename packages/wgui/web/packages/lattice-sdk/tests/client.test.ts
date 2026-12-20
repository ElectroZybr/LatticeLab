import assert from "node:assert/strict";
import { test } from "node:test";
import { LatticeClient } from "../src/index.ts";
import type { TreeSnapshot } from "../src/index.ts";

class MockSocket {
  sent: Array<Record<string, unknown>> = [];
  url: string;
  binaryType = "blob";
  onopen: (() => unknown) | null = null;
  onmessage: ((event: { data: string | ArrayBuffer }) => void) | null = null;
  onclose: (() => void) | null = null;

  constructor(url: string) {
    this.url = url;
    activeSocket = this;
    sockets.push(this);
  }

  send(raw: string): void {
    const req = JSON.parse(raw) as Record<string, unknown>;
    this.sent.push(req);
    queueMicrotask(() => {
      if (req.op === "hello") {
        this.receive({
          req: req.req,
          ok: true,
          result: { protocol: 2, snapshot },
        });
      } else if (req.op === "channelOpen") {
        this.receive({ req: req.req, ok: true, result: { channel: 19, supported: true } });
      } else if (req.op === "set" && req.value === "bad") {
        this.receive({ req: req.req, ok: false, error: { code: "Type", message: "Expected number" } });
      } else {
        this.receive({ req: req.req, ok: true, result: { op: req.op, id: req.id ?? null } });
      }
    });
  }

  close(): void {}

  receive(message: Record<string, unknown>): void {
    this.onmessage?.({ data: JSON.stringify(message) });
  }

  receiveBinary(buffer: ArrayBuffer): void {
    this.onmessage?.({ data: buffer });
  }
}

let activeSocket: MockSocket | null = null;
const sockets: MockSocket[] = [];
const snapshot: TreeSnapshot = {
  revision: 1,
  pending: [],
  nodes: [
    { id: 1, parent: null, depth: 0, name: "Root", type: "", status: "active" },
    { id: 2, parent: 1, depth: 1, name: "History", type: "History", status: "active" },
    { id: 3, parent: 2, depth: 2, name: "alpha", type: "Entry", status: "active" },
  ],
};

test("LatticeClient connects, resolves paths, and sends typed Lattice primitive RPCs", async () => {
  sockets.length = 0;
  activeSocket = null;
  (globalThis as unknown as { WebSocket: unknown }).WebSocket = MockSocket;

  const client = new LatticeClient();
  await assert.rejects(() => client.tree(), { code: "Offline" });

  client.connect("ws://127.0.0.1:9000", "tok");
  assert.ok(activeSocket);
  await activeSocket.onopen?.();

  assert.equal(client.getState().connected, true);
  assert.equal(client.getState().nodes.length, 3);
  assert.equal(client.pathOf(1), "/");
  assert.equal(client.pathOf(3), "/History:History/Entry:alpha");

  await client.node(2);
  await client.references(10);
  await client.set(10, 0.5, { gesture: "drag-1" });
  await client.reset(10);
  await client.setLock(10, true);
  await client.link(11, "/History/alpha/x", { gesture: "bind-1" });
  await client.unlink(11);
  await client.rows(2, 0, 16);
  await client.setCell(2, 1, "value", 42);
  await client.invoke(12, ["scene"]);
  await client.batch(
    [
      { op: "set", id: 10, value: 1 },
      { op: "invoke", id: 12, args: ["layout"] },
    ],
    { label: "Sync", gesture: "sync-1" },
  );

  const ops = activeSocket.sent.map((entry) => entry.op);
  assert.deepEqual(ops, [
    "hello",
    "node",
    "references",
    "set",
    "reset",
    "setLock",
    "link",
    "unlink",
    "rows",
    "setCell",
    "invoke",
    "batch",
  ]);
  const setReq = activeSocket.sent.find((entry) => entry.op === "set");
  assert.equal(setReq?.gesture, "drag-1");
  const invokeReq = activeSocket.sent.find((entry) => entry.op === "invoke");
  assert.deepEqual(invokeReq?.args, ["scene"]);
  const batchReq = activeSocket.sent.find((entry) => entry.op === "batch");
  assert.equal(batchReq?.label, "Sync");
  assert.equal(batchReq?.gesture, "sync-1");
});

test("LatticeClient batches watches, delivers cached updates, and re-subscribes on reconnect", async () => {
  sockets.length = 0;
  activeSocket = null;
  (globalThis as unknown as { WebSocket: unknown }).WebSocket = MockSocket;

  const client = new LatticeClient({ url: "ws://127.0.0.1:9001", token: "secret" });
  await activeSocket!.onopen?.();

  const events: unknown[] = [];
  client.watch(10, (v, link, count) => events.push([10, v, link, count]));
  client.watch(11, (v, link, count) => events.push([11, v, link, count]));
  const stop12 = client.watch(12, () => {});
  stop12();
  await Promise.resolve();

  const watchReqs = activeSocket!.sent.filter((r) => r.op === "watch");
  assert.equal(watchReqs.length, 1);
  assert.deepEqual(watchReqs[0]?.ids, [10, 11]);

  activeSocket!.receive({
    event: "values",
    values: { 10: 2.5 },
    links: { 10: { name: "source", broken: false } },
    referenceCounts: { 10: 3 },
  });
  assert.deepEqual(events, [[10, 2.5, { name: "source", broken: false }, 3]]);

  client.watch(10, (v, link, count) => events.push(["cached", v, link, count]));
  assert.deepEqual(events[1], ["cached", 2.5, { name: "source", broken: false }, 3]);

  const prevSetTimeout = globalThis.setTimeout;
  let reconnect: (() => void) | null = null;
  (globalThis as unknown as { setTimeout: unknown }).setTimeout = (fn: () => void) => {
    reconnect = fn;
    return 1;
  };
  try {
    activeSocket!.onclose?.();
    assert.equal(client.getState().connected, false);
    reconnect?.();
    await activeSocket!.onopen?.();
    assert.equal(sockets.length, 2);
    const rewatches = activeSocket!.sent.filter((r) => r.op === "watch");
    assert.equal(rewatches.length, 1);
    assert.deepEqual(rewatches[0]?.ids, [10, 11]);
  } finally {
    globalThis.setTimeout = prevSetTimeout;
  }
});

test("LatticeClient handles binary data streams, dataAck, and server rejections", async () => {
  sockets.length = 0;
  activeSocket = null;
  (globalThis as unknown as { WebSocket: unknown }).WebSocket = MockSocket;

  const client = new LatticeClient({ url: "ws://127.0.0.1:9002", token: "tok" });
  await activeSocket!.onopen?.();

  const frames: Array<{ sequence: number; value: number }> = [];
  let closed = 0;
  const ds = client.dataStream({
    table: 42,
    params: { first: 0, count: 4 },
    hz: 60,
    onData: (view, sequence) => frames.push({ sequence, value: view.getFloat32(0, true) }),
    onClosed: () => {
      closed += 1;
    },
  });
  await Promise.resolve();
  await Promise.resolve();

  const buf = new ArrayBuffer(32);
  const hdr = new DataView(buf);
  hdr.setUint32(0, 19, true);
  hdr.setUint32(4, 4, true);
  hdr.setUint32(12, 1, true);
  hdr.setBigUint64(16, 7n, true);
  hdr.setFloat32(24, 1.75, true);
  activeSocket!.receiveBinary(buf);

  assert.deepEqual(frames, [{ sequence: 7, value: 1.75 }]);
  assert.ok(activeSocket!.sent.some((r) => r.op === "channelAck" && r.channel === 19));

  activeSocket!.receive({ event: "channelClosed", channel: 19 });
  assert.equal(closed, 1);
  ds.close();

  await assert.rejects(() => client.set(99, "bad"), { code: "Type", message: "Expected number" });
  client.disconnect();
  await assert.rejects(() => client.reset(99), { code: "Offline" });
});
