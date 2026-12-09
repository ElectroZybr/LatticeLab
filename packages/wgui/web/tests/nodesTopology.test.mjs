import assert from "node:assert/strict";
import { test } from "node:test";
import {
  buildGraphElements,
  computeGridLayout,
  decodeBinaryTableRows,
  findTreeNodeId,
  formatBandwidth,
  formatLatency,
  GRID_STEP,
  parseTableRows,
  snapPositionsToGrid,
} from "../../../nodes-wgui/web/graphModel.js";

test("parseTableRows maps table columns and cells cleanly", () => {
  const rows = parseTableRows(
    [{ name: "id" }, { name: "kind" }, { name: "virtual" }],
    [["desk.cpu0", "cpu", false], ["sim.acc0", "gpu", true]],
  );
  assert.deepEqual(rows, [
    { id: "desk.cpu0", kind: "cpu", virtual: false },
    { id: "sim.acc0", kind: "gpu", virtual: true },
  ]);
});

test("formatBandwidth and formatLatency scale units cleanly", () => {
  assert.equal(formatBandwidth(0), "—");
  assert.equal(formatBandwidth(12), "12.0 GB/s");
  assert.equal(formatBandwidth(120), "120 GB/s");
  assert.equal(formatBandwidth(0.125), "125 MB/s");

  assert.equal(formatLatency(0), "—");
  assert.equal(formatLatency(4.5), "4.5 µs");
  assert.equal(formatLatency(400), "400 µs");
  assert.equal(formatLatency(1500), "1.50 ms");
});

const sampleDomains = [
  {
    id: "desk.cpu0",
    node: "desk",
    device: "cpu0",
    kind: "cpu",
    cluster: "rack-a",
    executors: "pool ×16 (cpu)",
    status: "host",
    tree_path: "/Nodes:Nodes/Node:desk/CpuDevice:cpu0",
    virtual: false,
  },
  {
    id: "desk.gpu0",
    node: "desk",
    device: "gpu0",
    kind: "gpu",
    cluster: "rack-a",
    executors: "compute",
    status: "up",
    tree_path: "/Nodes:Nodes/Node:desk/GpuDevice:gpu0",
    virtual: false,
  },
  {
    id: "laptop.cpu0",
    node: "laptop",
    device: "cpu0",
    kind: "cpu",
    cluster: "rack-b",
    executors: "pool ×8 (cpu)",
    status: "up",
    tree_path: "/Nodes:Nodes/Node:laptop",
    virtual: false,
  },
  {
    id: "cloud.gpu0",
    node: "cloud",
    device: "gpu0",
    kind: "gpu",
    cluster: "rack-b",
    executors: "compute",
    status: "remote",
    tree_path: "",
    virtual: true,
  },
];

const sampleLinks = [
  {
    from: "desk.cpu0",
    to: "desk.gpu0",
    transport: "pcie 3.0 x16",
    duplex: "independent",
    observed: "dependent",
    spec_gbps: 12,
    spec_us: 10,
    bench_gbps: 9.5,
    bench_us: 14,
    usable: true,
    resources: "",
  },
  {
    from: "desk.gpu0",
    to: "desk.cpu0",
    transport: "pcie 3.0 x16",
    duplex: "independent",
    observed: "dependent",
    spec_gbps: 12,
    spec_us: 10,
    bench_gbps: 0,
    bench_us: 0,
    usable: true,
    resources: "",
  },
  {
    from: "desk.cpu0",
    to: "laptop.cpu0",
    transport: "wifi",
    duplex: "dependent",
    observed: "",
    spec_gbps: 0.125,
    spec_us: 400,
    bench_gbps: 0.11,
    bench_us: 450,
    usable: true,
    resources: "desk/net:rx",
  },
  {
    from: "laptop.cpu0",
    to: "desk.cpu0",
    transport: "wifi",
    duplex: "dependent",
    observed: "",
    spec_gbps: 0.125,
    spec_us: 400,
    bench_gbps: 0.1,
    bench_us: 450,
    usable: true,
    resources: "desk/net:rx, laptop/net:rx",
  },
  {
    from: "laptop.cpu0",
    to: "cloud.gpu0",
    transport: "lan",
    duplex: "one-way",
    observed: "",
    spec_gbps: 1.0,
    spec_us: 200,
    bench_gbps: 0,
    bench_us: 0,
    usable: false,
    resources: "",
  },
];

test("buildGraphElements creates machine groups, merges dependent links, and marks anomalies", () => {
  const { nodes, edges } = buildGraphElements({
    domains: sampleDomains,
    links: sampleLinks,
    groupMode: "machines",
    collapsedNodes: [],
  });

  const ids = new Set(nodes.map((n) => n.data.id));
  assert.ok(ids.has("group:node:desk"));
  assert.ok(ids.has("group:node:laptop"));
  assert.ok(!ids.has("group:cluster:rack-a"));

  const deskGpu = nodes.find((n) => n.data.id === "desk.gpu0");
  assert.equal(deskGpu.data.parent, "group:node:desk");
  assert.equal(deskGpu.data.role, "device");

  const cloudGpu = nodes.find((n) => n.data.id === "cloud.gpu0");
  assert.equal(cloudGpu.data.isVirtual, true);

  // One merged independent PCIe edge + one merged dependent Wi-Fi edge + one one-way LAN edge = 3.
  assert.equal(edges.length, 3);
  const pcie = edges.find((e) => e.data.source === "desk.cpu0" && e.data.target === "desk.gpu0");
  assert.equal(pcie.data.edgeKind, "independent");
  assert.equal(pcie.data.arrow, "⇄");
  assert.equal(pcie.data.measured, true);
  assert.equal(pcie.data.contradicted, true);
  assert.ok(pcie.data.back);
  assert.equal(pcie.data.back.from, "desk.gpu0");

  const wifi = edges.find((e) => e.data.edgeKind === "dependent");
  assert.ok(wifi);
  assert.equal(wifi.data.arrow, "↔");
  assert.deepEqual(wifi.data.resources, ["desk/net:rx", "laptop/net:rx"]);

  const oneWay = edges.find((e) => e.data.edgeKind === "one-way");
  assert.equal(oneWay.data.usable, false);
  assert.equal(oneWay.data.measured, false);
});

test("buildGraphElements handles cluster hierarchy, flat mode, and machine collapsing", () => {
  const clustered = buildGraphElements({
    domains: sampleDomains,
    links: sampleLinks,
    groupMode: "clusters",
    collapsedNodes: [],
  });
  const rackA = clustered.nodes.find((n) => n.data.id === "group:cluster:rack-a");
  const deskGroup = clustered.nodes.find((n) => n.data.id === "group:node:desk");
  assert.ok(rackA);
  assert.equal(deskGroup.data.parent, "group:cluster:rack-a");

  const collapsed = buildGraphElements({
    domains: sampleDomains,
    links: sampleLinks,
    groupMode: "machines",
    collapsedNodes: ["desk"],
  });
  assert.equal(collapsed.nodes.find((n) => n.data.id === "desk.cpu0"), undefined);
  const deskCollapsed = collapsed.nodes.find((n) => n.data.id === "group:node:desk");
  assert.equal(deskCollapsed.data.role, "machine-collapsed");
  assert.equal(deskCollapsed.data.label, "desk (2)");
  // Internal desk.cpu0 <-> desk.gpu0 links are hidden; Wi-Fi redirects to group:node:desk.
  assert.equal(collapsed.edges.length, 2);
  const wifi = collapsed.edges.find((e) => e.data.edgeKind === "dependent");
  assert.equal(wifi.data.source, "group:node:desk");
  assert.equal(wifi.data.target, "laptop.cpu0");

  const flat = buildGraphElements({
    domains: sampleDomains,
    links: sampleLinks,
    groupMode: "none",
    collapsedNodes: ["desk"],
  });
  assert.equal(flat.nodes.length, 4);
  assert.equal(flat.nodes.every((n) => n.data.role === "device" && !n.data.parent), true);
});

test("findTreeNodeId resolves exact paths and fallback hierarchy", () => {
  const treeNodes = [
    { id: 1, parent: 0, depth: 0, type: "", name: "Root", retiring: false },
    { id: 2, parent: 1, depth: 1, type: "Nodes", name: "Nodes", retiring: false },
    { id: 3, parent: 2, depth: 2, type: "Node", name: "desk", retiring: false },
    { id: 4, parent: 3, depth: 3, type: "CpuDevice", name: "cpu0", retiring: false },
    { id: 5, parent: 2, depth: 2, type: "Node", name: "laptop", retiring: false },
  ];
  assert.equal(findTreeNodeId(treeNodes, "/Nodes:Nodes/Node:desk/CpuDevice:cpu0"), 4);
  assert.equal(findTreeNodeId(treeNodes, "/Nodes:Nodes/Node:laptop"), 5);
  assert.equal(findTreeNodeId(treeNodes, "", "desk", "cpu0"), 4);
  assert.equal(findTreeNodeId(treeNodes, "", "laptop", "cpu0"), 5);
  assert.equal(findTreeNodeId(treeNodes, "", "missing", "cpu0"), null);
});

function encodeBinaryTable(colTypes, columnsData, rowCount) {
  const colCount = colTypes.length;
  const headerLen = (16 + colCount + 7) & ~7;
  const sections = [];
  const encoder = new TextEncoder();

  for (let c = 0; c < colCount; ++c) {
    const kind = colTypes[c];
    if (kind === 2) {
      const buf = new ArrayBuffer(rowCount * 8);
      const dv = new DataView(buf);
      for (let r = 0; r < rowCount; ++r) dv.setFloat64(r * 8, columnsData[c][r], true);
      sections.push(new Uint8Array(buf));
    } else if (kind === 6) {
      const len = (rowCount + 7) & ~7;
      const bytes = new Uint8Array(len);
      for (let r = 0; r < rowCount; ++r) bytes[r] = columnsData[c][r] ? 1 : 0;
      sections.push(bytes);
    } else if (kind === 8) {
      const encoded = columnsData[c].map((s) => encoder.encode(s));
      const offsetsBytes = (rowCount + 1) * 4;
      const totalBytes = encoded.reduce((sum, b) => sum + b.length, 0);
      const len = (offsetsBytes + totalBytes + 7) & ~7;
      const bytes = new Uint8Array(len);
      const dv = new DataView(bytes.buffer);
      let cursor = 0;
      dv.setUint32(0, 0, true);
      for (let r = 0; r < rowCount; ++r) {
        bytes.set(encoded[r], offsetsBytes + cursor);
        cursor += encoded[r].length;
        dv.setUint32((r + 1) * 4, cursor, true);
      }
      sections.push(bytes);
    }
  }

  const totalLen = headerLen + sections.reduce((sum, s) => sum + s.length, 0);
  const out = new Uint8Array(totalLen);
  const dv = new DataView(out.buffer);
  dv.setUint32(0, rowCount, true);
  dv.setUint32(4, 0, true);
  dv.setUint32(8, rowCount, true);
  dv.setUint32(12, colCount, true);
  for (let c = 0; c < colCount; ++c) out[16 + c] = colTypes[c];

  let offset = headerLen;
  for (const s of sections) {
    out.set(s, offset);
    offset += s.length;
  }
  return new DataView(out.buffer);
}

test("decodeBinaryTableRows decodes F64, Bool, Utf8 payloads including 0-row windows", () => {
  const columns = [{ name: "from" }, { name: "spec_gbps" }, { name: "usable" }];
  const view = encodeBinaryTable([8, 2, 6], [["desk.cpu0", "desk.gpu0"], [12.5, 9.25], [true, false]], 2);
  assert.deepEqual(decodeBinaryTableRows(view, columns), [
    { from: "desk.cpu0", spec_gbps: 12.5, usable: true },
    { from: "desk.gpu0", spec_gbps: 9.25, usable: false },
  ]);

  const emptyView = encodeBinaryTable([8, 2, 6], [[], [], []], 0);
  assert.deepEqual(decodeBinaryTableRows(emptyView, columns), []);
  assert.equal(decodeBinaryTableRows(view, [{ name: "from" }]), null);
});

test("buildGraphElements drops links whose endpoints are absent from domains", () => {
  assert.deepEqual(
    buildGraphElements({ domains: [], links: sampleLinks, groupMode: "machines", collapsedNodes: [] }),
    { nodes: [], edges: [] },
  );

  const partial = buildGraphElements({
    domains: sampleDomains.slice(0, 2),
    links: sampleLinks,
    groupMode: "machines",
    collapsedNodes: [],
  });
  assert.equal(partial.edges.length, 1);
  assert.equal(partial.edges[0].data.source, "desk.cpu0");
  assert.equal(partial.edges[0].data.target, "desk.gpu0");
});

test("snapPositionsToGrid snaps coordinates to GRID_STEP and avoids collisions", () => {
  const placed = snapPositionsToGrid(
    [
      { id: "a", x: 17, y: -14 },
      { id: "b", x: 18, y: -12 },
    ],
    GRID_STEP,
    [{ id: "fixed", x: 32, y: 0 }],
  );
  const posA = placed.get("a");
  const posB = placed.get("b");
  assert.equal(Math.abs(posA.x % GRID_STEP), 0);
  assert.equal(Math.abs(posA.y % GRID_STEP), 0);
  assert.equal(Math.abs(posB.x % GRID_STEP), 0);
  assert.equal(Math.abs(posB.y % GRID_STEP), 0);
  assert.notDeepEqual(posA, { x: 32, y: 0 });
  assert.notDeepEqual(posA, posB);
});

test("computeGridLayout aligns 2-CPU + 4-GPU machine cleanly on grid without overlaps", () => {
  const serverDomains = [
    { id: "srv.cpu0", node: "srv", device: "cpu0", kind: "cpu", cluster: "", executors: "pool", status: "up", tree_path: "", virtual: true },
    { id: "srv.cpu1", node: "srv", device: "cpu1", kind: "cpu", cluster: "", executors: "pool", status: "up", tree_path: "", virtual: true },
    { id: "srv.gpu0", node: "srv", device: "gpu0", kind: "gpu", cluster: "", executors: "compute", status: "up", tree_path: "", virtual: true },
    { id: "srv.gpu1", node: "srv", device: "gpu1", kind: "gpu", cluster: "", executors: "compute", status: "up", tree_path: "", virtual: true },
    { id: "srv.gpu2", node: "srv", device: "gpu2", kind: "gpu", cluster: "", executors: "compute", status: "up", tree_path: "", virtual: true },
    { id: "srv.gpu3", node: "srv", device: "gpu3", kind: "gpu", cluster: "", executors: "compute", status: "up", tree_path: "", virtual: true },
  ];
  const serverLinks = [
    { from: "srv.cpu0", to: "srv.cpu1", transport: "numa", duplex: "independent", spec_gbps: 40, spec_us: 1, bench_gbps: 0, bench_us: 0, usable: true },
    { from: "srv.cpu0", to: "srv.gpu0", transport: "pcie", duplex: "independent", spec_gbps: 25, spec_us: 8, bench_gbps: 0, bench_us: 0, usable: true },
    { from: "srv.cpu0", to: "srv.gpu1", transport: "pcie", duplex: "independent", spec_gbps: 25, spec_us: 8, bench_gbps: 0, bench_us: 0, usable: true },
    { from: "srv.cpu1", to: "srv.gpu2", transport: "pcie", duplex: "independent", spec_gbps: 25, spec_us: 8, bench_gbps: 0, bench_us: 0, usable: true },
    { from: "srv.cpu1", to: "srv.gpu3", transport: "pcie", duplex: "independent", spec_gbps: 25, spec_us: 8, bench_gbps: 0, bench_us: 0, usable: true },
  ];

  const { nodes, edges } = buildGraphElements({
    domains: serverDomains,
    links: serverLinks,
    groupMode: "machines",
    collapsedNodes: [],
  });
  const layout = computeGridLayout(nodes, edges, { groupMode: "machines", step: GRID_STEP });
  assert.equal(layout.size, 6);

  const seenCoords = new Set();
  for (const pos of layout.values()) {
    assert.equal(Math.abs(pos.x % GRID_STEP), 0);
    assert.equal(Math.abs(pos.y % GRID_STEP), 0);
    const key = `${pos.x},${pos.y}`;
    assert.equal(seenCoords.has(key), false, `duplicate grid coordinate ${key}`);
    seenCoords.add(key);
  }

  const cpu0 = layout.get("srv.cpu0");
  const cpu1 = layout.get("srv.cpu1");
  const gpu0 = layout.get("srv.gpu0");
  const gpu1 = layout.get("srv.gpu1");
  const gpu2 = layout.get("srv.gpu2");
  const gpu3 = layout.get("srv.gpu3");

  assert.equal(cpu0.y, cpu1.y);
  assert.ok(cpu0.y < gpu0.y);
  assert.equal(cpu0.x, (gpu0.x + gpu1.x) / 2);
  assert.equal(cpu1.x, (gpu2.x + gpu3.x) / 2);
});

