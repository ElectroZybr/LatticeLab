import assert from "node:assert/strict";
import { test } from "node:test";
import { effectScope, ref } from "vue";

interface SentMessage {
  req?: number;
  op?: string;
  id?: number;
  value?: unknown;
  args?: unknown[];
}

const snapshot = {
  revision: 1,
  pending: [],
  nodes: [
    { id: 1, parent: null, depth: 0, name: "Root", type: "", retiring: false },
    { id: 2, parent: 1, depth: 1, name: "Journal", type: "Journal", retiring: false },
    { id: 3, parent: 1, depth: 1, name: "old", type: "Journal", retiring: true },
    { id: 4, parent: 1, depth: 1, name: "alpha", type: "Channel", retiring: false },
    { id: 5, parent: 1, depth: 1, name: "beta", type: "Channel", retiring: false },
    { id: 6, parent: 4, depth: 2, name: "child", type: "Item", retiring: false },
    { id: 7, parent: 1, depth: 1, name: "", type: "Wgui", implementation: "Workspace", retiring: false },
  ],
  selected: 2,
};

let socket: MockSocket | null = null;

class MockSocket {
  sent: SentMessage[] = [];
  onopen: (() => Promise<void> | void) | null = null;
  onmessage: ((event: { data: string | ArrayBuffer }) => void) | null = null;
  onclose: (() => void) | null = null;

  constructor() {
    socket = this;
  }

  send(raw: string): void {
    const msg = JSON.parse(raw) as SentMessage;
    this.sent.push(msg);
    queueMicrotask(() => {
      if (msg.op === "hello") {
        this.receive({ req: msg.req, ok: true, result: { protocol: 2, snapshot } });
      } else if (msg.op === "node" && msg.id === 2) {
        this.receive({
          req: msg.req,
          ok: true,
          result: {
            id: 2,
            name: "Journal",
            type: "Journal",
            exports: [
              { id: 101, name: "limit", kind: "param", type: "int", value: 50, rules: { min: 1, max: 500 } },
              { id: 102, name: "clear", kind: "action", arguments: [] },
            ],
            tables: [{ id: 103, name: "entries", columns: [{ name: "level" }, { name: "ok" }] }],
          },
        });
      } else if (msg.op === "node" && msg.id === 6) {
        this.receive({
          req: msg.req,
          ok: true,
          result: {
            id: 6,
            name: "child",
            type: "Item",
            exports: [{ id: 201, name: "enabled", kind: "param", type: "bool", value: true }],
          },
        });
      } else if (msg.op === "node" && msg.id === 7) {
        this.receive({
          req: msg.req,
          ok: true,
          result: {
            id: 7,
            name: "",
            type: "Wgui",
            implementation: "Workspace",
            exports: [
              { id: 301, name: "selected", kind: "param", type: "int", value: 2 },
              { id: 302, name: "toggle_fold", kind: "action", arguments: [] },
              { id: 303, name: "snap_boundary", kind: "action", arguments: [] },
            ],
          },
        });
      } else if (msg.op === "set" && msg.id === 101 && msg.value === -1) {
        this.receive({ req: msg.req, ok: false, error: { code: "Range", message: "Out of range" } });
      } else if (msg.op === "invoke" && msg.id === 302) {
        this.receive({ req: msg.req, ok: true, result: [true] });
      } else if (msg.op === "invoke" && msg.id === 303) {
        this.receive({ req: msg.req, ok: true, result: [false] });
      } else if (msg.op === "invoke") {
        this.receive({ req: msg.req, ok: true, result: ["cleared"] });
      } else if (msg.op === "channelOpen") {
        this.receive({ req: msg.req, ok: true, result: { channel: 31, supported: true } });
      } else {
        this.receive({ req: msg.req, ok: true, result: {} });
      }
    });
  }

  receive(payload: Record<string, unknown>): void {
    this.onmessage?.({ data: JSON.stringify(payload) });
  }

  receiveBinary(buffer: ArrayBuffer): void {
    this.onmessage?.({ data: buffer });
  }
}

const g = globalThis as Record<string, unknown>;
g.location = { hash: "#url=ws%3A%2F%2F127.0.0.1&token=test" };
g.window = {};
g.WebSocket = MockSocket;

const { client } = await import("../src/client.js");
const { useChild, useNode, useNodes, useTree } = await import("../src/panel/nodes.ts");
const { useAction, useChildExports, useNodeExports, useParam } = await import("../src/panel/exports.ts");
const { usePanel, useSelection } = await import("../src/panel/panel.ts");
const { useTable } = await import("../src/panel/table.ts");
const { formatChartNumber, formatWithUnit, withAlpha } = await import("../src/panel/chart/format.ts");
const { resetWorkspaceActionCache, snapBoundaryAction, toggleFoldAction } = await import("../src/shell/workspaceActions.ts");

await socket?.onopen?.();
const flush = (): Promise<void> => new Promise((resolve) => setTimeout(resolve, 0));

test("useNode, useChild, and useNodes resolve matches, skip retiring, and report ambiguity", () => {
  const scope = effectScope();
  scope.run(() => {
    const missing = useNode({ type: "Missing" });
    assert.equal(missing.id, null);
    assert.equal(missing.error, null);

    const journal = useNode({ type: "Journal" });
    assert.equal(journal.id, 2);
    assert.equal(journal.error, null);

    const ambiguous = useNode({ type: "Channel" });
    assert.equal(ambiguous.id, null);
    assert.match(ambiguous.error ?? "", /^Ambiguous Channel: \/Channel:alpha, \/Channel:beta$/);

    const child = useChild(useNode({ type: "Channel", name: "alpha" }), { name: "child" });
    assert.equal(child.id, 6);
    assert.equal(child.error, null);

    assert.deepEqual(useNodes({ type: "Channel" }).value.map((n) => n.id), [4, 5]);
    assert.deepEqual(useNodes({}, { id: 4, error: null }).value.map((n) => n.id), [6]);
    assert.deepEqual(useNodes({}, missing).value, []);
  });
  scope.stop();
});

test("useParam, useAction, useTable, and usePanel follow runtime updates and enforce bounds", async () => {
  assert.throws(() => usePanel(), /usePanel\(\) is called outside of a panel/);

  const scope = effectScope();
  let param!: ReturnType<typeof useParam<number>>;
  let action!: ReturnType<typeof useAction>;
  let table!: ReturnType<typeof useTable>;

  scope.run(() => {
    const journal = useNode({ type: "Journal" });
    param = useParam<number>(journal, "limit");
    action = useAction(journal, "clear");
    table = useTable(journal, "entries", { first: 0, count: 10 });
  });

  assert.equal(action.ready, false);
  await assert.rejects(() => action.invoke(), /No action 'clear'/);

  await flush();
  assert.equal(param.value, 50);
  assert.deepEqual(param.rules, { min: 1, max: 500 });
  assert.equal(action.ready, true);

  socket?.receive({ event: "values", values: { 101: 75 } });
  assert.equal(param.value, 75);

  assert.equal(await param.set(-1), false);
  assert.equal(param.error, "Out of range");
  assert.equal(await param.set(120), true);
  assert.equal(param.error, null);
  assert.deepEqual(await action.invoke(), ["cleared"]);

  const utf8 = new TextEncoder().encode("warn");
  const payload = new Uint8Array(56); // header 32 (24 + 2 types + 6 pad) + utf8(8 offsets + 4 bytes = 12 -> 16) + bool(1 -> 8) = 56
  const view = new DataView(payload.buffer);
  [1, 0, 1, 2, 0, 2].forEach((v, i) => view.setUint32(i * 4, v, true));
  payload.set([8, 6], 24);
  view.setUint32(32, 0, true);
  view.setUint32(36, utf8.length, true);
  payload.set(utf8, 40);
  payload[48] = 1;
  const packet = new Uint8Array(24 + payload.byteLength);
  const hdr = new DataView(packet.buffer);
  hdr.setUint32(0, 31, true);
  hdr.setUint32(4, payload.byteLength, true);
  hdr.setUint32(12, 1, true);
  hdr.setBigUint64(16, 1n, true);
  packet.set(payload, 24);
  socket?.receiveBinary(packet.buffer);

  assert.equal(table.total, 1);
  assert.deepEqual(table.rows, [["warn", true]]);
  assert.deepEqual(table.records, [{ level: "warn", ok: true }]);

  assert.ok(client.getState().connected);
  scope.stop();
});

test("useTree, useNodeExports, and useChildExports expose mirror, watched exports, and child handles", async () => {
  const scope = effectScope();
  let tree!: ReturnType<typeof useTree>;
  let inspected!: ReturnType<typeof useNodeExports>;
  let children!: ReturnType<typeof useChildExports>;

  scope.run(() => {
    tree = useTree();
    inspected = useNodeExports(2);
    children = useChildExports(4, { type: "Item" }, "param", "enabled");
  });

  await flush();
  assert.equal(tree.connected, true);
  assert.equal(tree.pathOf(6), "/Channel:alpha/Item:child");
  await tree.choose(101, 42);

  assert.equal(inspected.node?.id, 2);
  assert.equal(inspected.entries.length, 2);
  socket?.receive({ event: "values", values: { 101: 99 } });
  assert.equal(inspected.entries.find((e) => e.id === 101)?.value, 99);

  const handle = children.value.get("child");
  assert.ok(handle);
  assert.equal(handle.nodeId, 6);
  assert.equal(handle.exportId, 201);
  await handle.set(false);
  scope.stop();
});

test("useTable reconfigures live stream via channelSend without flashing rows and catches malformed frames", async () => {
  const scope = effectScope();
  const query = ref({ first: 0, count: 10, hz: 10 });
  let table!: ReturnType<typeof useTable>;

  socket!.sent = [];
  scope.run(() => {
    table = useTable(2, "entries", query);
  });
  await flush();

  const utf8 = new TextEncoder().encode("ok");
  const payload = new Uint8Array(56);
  const view = new DataView(payload.buffer);
  [1, 0, 1, 2, 0, 2].forEach((v, i) => view.setUint32(i * 4, v, true));
  payload.set([8, 6], 24);
  view.setUint32(32, 0, true);
  view.setUint32(36, utf8.length, true);
  payload.set(utf8, 40);
  payload[48] = 1;
  const packet = new Uint8Array(24 + payload.byteLength);
  const hdr = new DataView(packet.buffer);
  hdr.setUint32(0, 31, true);
  hdr.setUint32(4, payload.byteLength, true);
  hdr.setUint32(12, 1, true);
  hdr.setBigUint64(16, 2n, true);
  packet.set(payload, 24);
  socket?.receiveBinary(packet.buffer);

  assert.deepEqual(table.rows, [["ok", true]]);

  socket!.sent = [];
  query.value = { first: 5, count: 20, hz: 30 };
  await flush();
  assert.deepEqual(table.rows, [["ok", true]]);
  assert.equal(socket!.sent.filter((m) => m.op === "channelClose").length, 0);
  assert.equal(socket!.sent.filter((m) => m.op === "channelOpen").length, 0);
  assert.equal(socket!.sent.filter((m) => m.op === "channelSend").length, 1);

  const badPacket = new Uint8Array(24 + 8);
  const badHdr = new DataView(badPacket.buffer);
  badHdr.setUint32(0, 31, true);
  badHdr.setUint32(4, 8, true);
  badHdr.setUint32(12, 1, true);
  badHdr.setBigUint64(16, 3n, true);
  socket?.receiveBinary(badPacket.buffer);
  assert.match(table.error ?? "", /Truncated table header/);
  scope.stop();
});

test("useNodeExports and useParam share one node() request and one watch() subscription", async () => {
  const scope = effectScope();
  socket!.sent = [];
  scope.run(() => {
    useNodeExports(2);
    useParam<number>(2, "limit");
  });
  await flush();
  assert.equal(socket!.sent.filter((m) => m.op === "node" && m.id === 2).length, 1);
  assert.equal(socket!.sent.filter((m) => m.op === "watch").length, 1);
  scope.stop();
});

test("useSelection reads Wgui/selected from snapshot and writes via set without op=select", async () => {
  const scope = effectScope();
  let selection!: ReturnType<typeof useSelection>;
  scope.run(() => { selection = useSelection(); });
  await flush();
  assert.equal(selection.selected, 2);
  socket!.sent = [];
  selection.select(4);
  selection.select(null);
  await flush();
  assert.equal(socket!.sent.filter((m) => m.op === "select").length, 0);
  const sets = socket!.sent.filter((m) => m.op === "set" && m.id === 301).map((m) => m.value);
  assert.deepEqual(sets, [4, -1]);
  scope.stop();
});

test("chart formatting helpers format numbers, units, and rgba alpha", () => {
  assert.equal(formatChartNumber(NaN), "—");
  assert.equal(formatChartNumber(0), "0");
  assert.equal(formatChartNumber(12.345), "12.35");
  assert.equal(formatChartNumber(1.5e6), "1.50e+6");
  assert.equal(formatWithUnit(42, "%"), "42%");
  assert.equal(formatWithUnit(1.5, "ms"), "1.5 ms");
  assert.equal(withAlpha("rgba(66, 184, 131, 1)", 0.11), "rgba(66, 184, 131, 0.11)");
  assert.equal(withAlpha("rgb(10, 20, 30)", 1), "rgb(10, 20, 30)");
});

test("workspaceActions resolves Workspace exports once, invokes them, and unwraps emitted values", async () => {
  resetWorkspaceActionCache();
  socket!.sent = [];
  const folded = await toggleFoldAction("left", "right", 3, 1);
  const snapped = await snapBoundaryAction(41, 40, 0.5, "g:41:1");
  assert.equal(folded, true);
  assert.equal(snapped, false);
  assert.equal(socket!.sent.filter((m) => m.op === "node" && m.id === 7).length, 1);
  const invokes = socket!.sent.filter((m) => m.op === "invoke");
  assert.deepEqual(invokes.map((m) => ({ id: m.id, args: m.args })), [
    { id: 302, args: ["left", "right", 3, 1] },
    { id: 303, args: [41, 40, 0.5, "g:41:1"] },
  ]);
});
