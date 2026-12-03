import assert from "node:assert/strict";
import { test } from "node:test";

test("the client batches watches and delivers each value with its link and reference count", async () => {
  let peer;
  globalThis.location = { hash: "#url=ws%3A%2F%2F127.0.0.1&token=test" };
  globalThis.window = {};
  globalThis.WebSocket = class {
    sent = [];
    constructor() { peer = this; }
    send(message) {
      const request = JSON.parse(message);
      this.sent.push(request);
      queueMicrotask(() => this.receive({ req: request.req, ok: true, result: {} }));
    }
    receive(message) { this.onmessage({ data: JSON.stringify(message) }); }
  };

  const { client } = await import("../src/client.js");
  await peer.onopen();
  const updates = [];
  client.watch(10, (value, link, count) => updates.push([10, value, link, count]));
  client.watch(11, (value, link, count) => updates.push([11, value, link, count]));
  const cancel = client.watch(12, () => {});
  cancel();
  await Promise.resolve();

  const requests = peer.sent.filter(({ op }) => op === "watch");
  assert.equal(requests.length, 1);
  assert.deepEqual(requests[0].ids, [10, 11]);
  const link = { name: "right", broken: false };
  peer.receive({ event: "values", values: { 10: 0.6, 11: [100, 200] }, links: { 10: link, 11: null } });
  assert.deepEqual(updates, [[10, 0.6, link, undefined], [11, [100, 200], null, undefined]]);

  peer.receive({ event: "values", values: {}, referenceCounts: { 11: 2 } });
  client.watch(11, (value, link, count) => updates.push(["cached", value, link, count]));
  peer.receive({ event: "values", values: {}, referenceCounts: { 11: 0 } });
  assert.deepEqual(updates.slice(2), [
    [11, [100, 200], null, 2],
    ["cached", [100, 200], null, 2],
    [11, [100, 200], null, 0],
    ["cached", [100, 200], null, 0],
  ]);
});
