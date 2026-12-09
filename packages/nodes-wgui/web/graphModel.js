// Pure topology graph transformation and tree resolution helpers for TopologyPanel.vue.

const utf8Decoder = new TextDecoder();

export function decodeBinaryTableRows(view, columns) {
  if (!(view instanceof DataView) || view.byteLength < 16 || !Array.isArray(columns)) return null;
  const rowCount = view.getUint32(8, true);
  const colCount = view.getUint32(12, true);
  if (colCount !== columns.length) return null;
  let cursor = (16 + colCount + 7) & ~7;
  if (cursor > view.byteLength) return null;

  const colTypes = new Uint8Array(colCount);
  for (let c = 0; c < colCount; ++c) colTypes[c] = view.getUint8(16 + c);

  const cols = new Array(colCount);
  for (let c = 0; c < colCount; ++c) {
    const kind = colTypes[c];
    switch (kind) {
      case 0: // Null
        cols[c] = new Array(rowCount).fill(null);
        break;
      case 1: { // F32
        const span = ((rowCount * 4) + 7) & ~7;
        if (cursor + span > view.byteLength) return null;
        const vals = new Array(rowCount);
        for (let r = 0; r < rowCount; ++r) vals[r] = view.getFloat32(cursor + r * 4, true);
        cols[c] = vals;
        cursor += span;
        break;
      }
      case 2: { // F64
        const span = rowCount * 8;
        if (cursor + span > view.byteLength) return null;
        const vals = new Array(rowCount);
        for (let r = 0; r < rowCount; ++r) vals[r] = view.getFloat64(cursor + r * 8, true);
        cols[c] = vals;
        cursor += span;
        break;
      }
      case 3: { // I32
        const span = ((rowCount * 4) + 7) & ~7;
        if (cursor + span > view.byteLength) return null;
        const vals = new Array(rowCount);
        for (let r = 0; r < rowCount; ++r) vals[r] = view.getInt32(cursor + r * 4, true);
        cols[c] = vals;
        cursor += span;
        break;
      }
      case 4: { // U32
        const span = ((rowCount * 4) + 7) & ~7;
        if (cursor + span > view.byteLength) return null;
        const vals = new Array(rowCount);
        for (let r = 0; r < rowCount; ++r) vals[r] = view.getUint32(cursor + r * 4, true);
        cols[c] = vals;
        cursor += span;
        break;
      }
      case 5: { // I64
        const span = rowCount * 8;
        if (cursor + span > view.byteLength) return null;
        const vals = new Array(rowCount);
        for (let r = 0; r < rowCount; ++r) vals[r] = Number(view.getBigInt64(cursor + r * 8, true));
        cols[c] = vals;
        cursor += span;
        break;
      }
      case 6: { // Bool
        const span = (rowCount + 7) & ~7;
        if (cursor + span > view.byteLength) return null;
        const vals = new Array(rowCount);
        for (let r = 0; r < rowCount; ++r) vals[r] = view.getUint8(cursor + r) !== 0;
        cols[c] = vals;
        cursor += span;
        break;
      }
      case 7: { // Rgba8
        const span = ((rowCount * 4) + 7) & ~7;
        if (cursor + span > view.byteLength) return null;
        const vals = new Array(rowCount);
        for (let r = 0; r < rowCount; ++r) {
          const base = cursor + r * 4;
          const hex = (n) => view.getUint8(base + n).toString(16).padStart(2, "0");
          const a = view.getUint8(base + 3);
          vals[r] = a === 255 ? `#${hex(0)}${hex(1)}${hex(2)}` : `#${hex(0)}${hex(1)}${hex(2)}${hex(3)}`;
        }
        cols[c] = vals;
        cursor += span;
        break;
      }
      case 8: { // Utf8
        const offsetsBytes = (rowCount + 1) * 4;
        if (cursor + offsetsBytes > view.byteLength) return null;
        const bytesStart = cursor + offsetsBytes;
        const totalBytes = view.getUint32(cursor + rowCount * 4, true);
        const span = (offsetsBytes + totalBytes + 7) & ~7;
        if (cursor + span > view.byteLength) return null;
        const vals = new Array(rowCount);
        for (let r = 0; r < rowCount; ++r) {
          const from = view.getUint32(cursor + r * 4, true);
          const to = view.getUint32(cursor + (r + 1) * 4, true);
          if (to < from || from > totalBytes || to > totalBytes) return null;
          vals[r] = utf8Decoder.decode(new Uint8Array(view.buffer, view.byteOffset + bytesStart + from, to - from));
        }
        cols[c] = vals;
        cursor += span;
        break;
      }
      default:
        return null;
    }
  }

  const rows = new Array(rowCount);
  for (let r = 0; r < rowCount; ++r) {
    const entry = {};
    for (let c = 0; c < colCount; ++c) entry[columns[c].name] = cols[c][r];
    rows[r] = entry;
  }
  return rows;
}

export function parseTableRows(columns, rows) {
  if (!Array.isArray(columns) || !Array.isArray(rows)) return [];
  const names = columns.map((column) => column.name);
  return rows.map((cells) => {
    const entry = {};
    for (let i = 0; i < names.length; ++i) entry[names[i]] = cells?.[i];
    return entry;
  });
}

export function formatBandwidth(gbps) {
  if (!Number.isFinite(gbps) || gbps <= 0) return "—";
  if (gbps >= 1) return `${gbps >= 100 ? gbps.toFixed(0) : gbps.toFixed(1)} GB/s`;
  const mbps = gbps * 1000;
  return `${mbps >= 10 ? mbps.toFixed(0) : mbps.toFixed(1)} MB/s`;
}

export function formatLatency(us) {
  if (!Number.isFinite(us) || us <= 0) return "—";
  if (us >= 1000) {
    const ms = us / 1000;
    return `${ms >= 10 ? ms.toFixed(1) : ms.toFixed(2)} ms`;
  }
  return `${us >= 10 ? us.toFixed(0) : us.toFixed(1)} µs`;
}

function splitResources(text) {
  if (typeof text !== "string" || !text.trim()) return [];
  return text.split(",").map((part) => part.trim()).filter(Boolean);
}

function nodeOf(domainId) {
  const dot = typeof domainId === "string" ? domainId.indexOf(".") : -1;
  return dot === -1 ? "" : domainId.slice(0, dot);
}

function machinePathFromDevice(treePath, nodeName) {
  if (typeof treePath !== "string" || !treePath) return "";
  const marker = `/Node:${nodeName}`;
  const idx = treePath.indexOf(marker);
  if (idx !== -1) return treePath.slice(0, idx + marker.length);
  return "";
}

function pickNodeStatus(domains) {
  const statuses = domains.map((d) => d.status).filter(Boolean);
  for (const priority of ["lost", "failed", "connecting", "offline", "host", "up", "ready"]) {
    if (statuses.includes(priority)) return priority;
  }
  return statuses[0] || "";
}

function sideMetrics(row) {
  const specBw = Number(row.spec_gbps) || 0;
  const specLat = Number(row.spec_us) || 0;
  const benchBw = Number(row.bench_gbps) || 0;
  const benchLat = Number(row.bench_us) || 0;
  const hasBenchBw = benchBw > 0;
  const hasBenchLat = benchLat > 0;
  return {
    from: row.from,
    to: row.to,
    transport: row.transport || "",
    specBw,
    specLat,
    benchBw,
    benchLat,
    effectiveBw: hasBenchBw ? benchBw : specBw,
    effectiveLat: hasBenchLat ? benchLat : specLat,
    measured: hasBenchBw || hasBenchLat,
    contradicted: Boolean(row.observed && row.observed !== row.duplex),
    usable: row.usable !== false,
    resources: splitResources(row.resources),
  };
}

function edgeSummaryLabel(there, back) {
  const bwA = formatBandwidth(there.effectiveBw);
  const latA = formatLatency(there.effectiveLat);
  if (!back) return `${bwA} · ${latA}`;
  const maxBw = Math.max(there.effectiveBw, back.effectiveBw);
  const bwDiff = maxBw > 0 && Math.abs(there.effectiveBw - back.effectiveBw) > 0.2 * maxBw;
  const bwText = bwDiff ? `${bwA} / ${formatBandwidth(back.effectiveBw)}` : bwA;
  const latAvg = (there.effectiveLat > 0 && back.effectiveLat > 0)
    ? (there.effectiveLat + back.effectiveLat) / 2
    : Math.max(there.effectiveLat, back.effectiveLat);
  return `${bwText} · ${formatLatency(latAvg)}`;
}

export function buildGraphElements({ domains = [], links = [], groupMode = "machines", collapsedNodes = [] }) {
  const collapsedSet = new Set(collapsedNodes);
  const byNode = new Map();
  const domainById = new Map();
  for (const domain of domains) {
    domainById.set(domain.id, domain);
    if (!byNode.has(domain.node)) byNode.set(domain.node, []);
    byNode.get(domain.node).push(domain);
  }

  const nodes = [];
  const clustersSeen = new Set();

  if (groupMode === "clusters") {
    for (const domain of domains) {
      if (!domain.cluster || clustersSeen.has(domain.cluster)) continue;
      clustersSeen.add(domain.cluster);
      const clusterDomains = domains.filter((d) => d.cluster === domain.cluster);
      nodes.push({
        data: {
          id: `group:cluster:${domain.cluster}`,
          label: domain.cluster,
          role: "cluster",
          cluster: domain.cluster,
          isVirtual: clusterDomains.length > 0 && clusterDomains.every((d) => Boolean(d.virtual)),
        },
      });
    }
  }

  for (const [nodeName, nodeDomains] of byNode.entries()) {
    const cluster = nodeDomains.find((d) => d.cluster)?.cluster || "";
    const machineParent = groupMode === "clusters" && cluster ? `group:cluster:${cluster}` : undefined;
    const machineStatus = pickNodeStatus(nodeDomains);
    const machineTreePath = nodeDomains.map((d) => machinePathFromDevice(d.tree_path, nodeName)).find(Boolean) || "";
    const isVirtual = nodeDomains.length > 0 && nodeDomains.every((d) => Boolean(d.virtual));

    if (groupMode !== "none") {
      const collapsed = collapsedSet.has(nodeName);
      nodes.push({
        data: {
          id: `group:node:${nodeName}`,
          ...(machineParent ? { parent: machineParent } : {}),
          label: collapsed ? `${nodeName} (${nodeDomains.length})` : nodeName,
          role: collapsed ? "machine-collapsed" : "machine",
          node: nodeName,
          cluster,
          deviceCount: nodeDomains.length,
          status: machineStatus,
          treePath: machineTreePath,
          isVirtual,
        },
      });
      if (collapsed) continue;
    }

    for (const domain of nodeDomains) {
      nodes.push({
        data: {
          id: domain.id,
          ...(groupMode !== "none" ? { parent: `group:node:${nodeName}` } : {}),
          label: domain.device || domain.id,
          fullId: domain.id,
          role: "device",
          node: domain.node,
          device: domain.device,
          kind: domain.kind || "gpu",
          cluster: domain.cluster || "",
          executors: domain.executors || "",
          status: domain.status || "",
          treePath: domain.tree_path || "",
          isVirtual: Boolean(domain.virtual),
        },
      });
    }
  }

  const validNodeIds = new Set(nodes.map((n) => n.data.id));

  const endpoint = (domainId) => {
    const domain = domainById.get(domainId);
    if (!domain) return null;
    if (groupMode !== "none" && collapsedSet.has(domain.node)) return `group:node:${domain.node}`;
    return domain.id;
  };

  const used = new Set();
  const seenEdgeIds = new Set();
  const edges = [];
  for (let i = 0; i < links.length; ++i) {
    if (used.has(i)) continue;
    used.add(i);
    const row = links[i];
    const source = endpoint(row.from);
    const target = endpoint(row.to);
    if (!source || !target || !validNodeIds.has(source) || !validNodeIds.has(target)) continue;

    let partnerIndex = -1;
    if (row.duplex !== "one-way") {
      for (let j = i + 1; j < links.length; ++j) {
        if (used.has(j)) continue;
        const cand = links[j];
        if (cand.from !== row.to || cand.to !== row.from || cand.duplex !== row.duplex) continue;
        if (cand.transport === row.transport || nodeOf(row.from) !== nodeOf(row.to)) {
          partnerIndex = j;
          break;
        }
      }
      if (partnerIndex !== -1) used.add(partnerIndex);
    }

    if (source === target) continue;

    const there = sideMetrics(row);
    const backRow = partnerIndex !== -1 ? links[partnerIndex] : null;
    const back = backRow ? sideMetrics(backRow) : null;
    const combinedResources = Array.from(new Set([...there.resources, ...(back ? back.resources : [])]));
    const transport = back && back.transport !== there.transport
      ? `${there.transport} / ${back.transport}`
      : there.transport;
    const duplex = row.duplex || "one-way";
    const baseId = `edge:${duplex}:${source}->${target}:${there.transport}`;
    let id = baseId;
    for (let suffix = 2; seenEdgeIds.has(id); ++suffix) id = `${baseId}#${suffix}`;
    seenEdgeIds.add(id);

    edges.push({
      data: {
        id,
        source,
        target,
        edgeKind: duplex === "dependent" ? "dependent" : (duplex === "one-way" ? "one-way" : "independent"),
        duplex,
        observed: row.observed || backRow?.observed || "",
        arrow: duplex === "dependent" ? "↔" : (duplex === "one-way" ? "→" : "⇄"),
        transport,
        measured: there.measured || Boolean(back?.measured),
        contradicted: there.contradicted || Boolean(back?.contradicted),
        usable: there.usable && (back ? back.usable : true),
        resources: combinedResources,
        label: edgeSummaryLabel(there, back),
        there,
        back,
      },
    });
  }

  return { nodes, edges };
}

export const GRID_STEP = 32;

function naturalCompare(a, b) {
  return String(a ?? "").localeCompare(String(b ?? ""), undefined, { numeric: true });
}

function snapCoord(value, step = GRID_STEP) {
  return Math.round(value / step) * step || 0;
}

export function snapPositionsToGrid(entries, step = GRID_STEP, occupiedEntries = []) {
  const occupied = new Set();
  for (const fixed of occupiedEntries) {
    occupied.add(`${snapCoord(fixed.x, step)},${snapCoord(fixed.y, step)}`);
  }

  const placed = new Map();
  for (const entry of entries) {
    const baseGx = Math.round(entry.x / step) || 0;
    const baseGy = Math.round(entry.y / step) || 0;
    let bestGx = baseGx;
    let bestGy = baseGy;
    let found = !occupied.has(`${bestGx * step || 0},${bestGy * step || 0}`);

    for (let radius = 1; !found && radius <= 64; ++radius) {
      const candidates = [];
      for (let dx = -radius; dx <= radius; ++dx) {
        for (let dy = -radius; dy <= radius; ++dy) {
          if (Math.max(Math.abs(dx), Math.abs(dy)) !== radius) continue;
          candidates.push({ gx: baseGx + dx, gy: baseGy + dy, dist2: dx * dx + dy * dy });
        }
      }
      candidates.sort((lhs, rhs) => lhs.dist2 - rhs.dist2 || lhs.gy - rhs.gy || lhs.gx - rhs.gx);
      for (const cand of candidates) {
        const key = `${cand.gx * step || 0},${cand.gy * step || 0}`;
        if (!occupied.has(key)) {
          bestGx = cand.gx;
          bestGy = cand.gy;
          found = true;
          break;
        }
      }
    }

    const x = bestGx * step || 0;
    const y = bestGy * step || 0;
    occupied.add(`${x},${y}`);
    placed.set(entry.id, { x, y });
  }
  return placed;
}

function layoutMachineBlock(leaves, adjacency, step) {
  if (leaves.length === 1) {
    return [{ id: leaves[0].data.id, x: 0, y: 0 }];
  }

  const cpus = leaves
    .filter((n) => n.data.kind === "cpu")
    .sort((a, b) => naturalCompare(a.data.device || a.data.id, b.data.device || b.data.id));
  const gpus = leaves
    .filter((n) => n.data.kind !== "cpu")
    .sort((a, b) => naturalCompare(a.data.device || a.data.id, b.data.device || b.data.id));

  if (cpus.length === 1 && gpus.length === 1) {
    return [
      { id: cpus[0].data.id, x: 0, y: 0 },
      { id: gpus[0].data.id, x: step * 3, y: 0 },
    ];
  }

  if (cpus.length > 0 && gpus.length > 0) {
    const buckets = new Map(cpus.map((cpu) => [cpu.data.id, []]));
    for (let i = 0; i < gpus.length; ++i) {
      const gpu = gpus[i];
      const neighbors = adjacency.get(gpu.data.id);
      const owner = cpus.find((cpu) => neighbors?.has(cpu.data.id)) ?? cpus[i % cpus.length];
      buckets.get(owner.data.id).push(gpu);
    }

    const items = [];
    const colPitch = step * 2;
    const rowPitch = step * 2;
    const gpuY = step * 3;
    const groupGap = step * 3;
    let xCursor = 0;

    for (const cpu of cpus) {
      const bucket = buckets.get(cpu.data.id) || [];
      if (!bucket.length) {
        items.push({ id: cpu.data.id, x: xCursor, y: 0 });
        xCursor += groupGap;
        continue;
      }
      const cols = Math.min(bucket.length, 4);
      for (let idx = 0; idx < bucket.length; ++idx) {
        const col = idx % cols;
        const row = Math.floor(idx / cols);
        items.push({
          id: bucket[idx].data.id,
          x: xCursor + col * colPitch,
          y: gpuY + row * rowPitch,
        });
      }
      const minX = xCursor;
      const maxX = xCursor + (cols - 1) * colPitch;
      items.push({ id: cpu.data.id, x: snapCoord((minX + maxX) / 2, step), y: 0 });
      xCursor = maxX + groupGap;
    }
    return items;
  }

  const ordered = [...cpus, ...gpus];
  const cols = Math.min(4, Math.max(1, Math.ceil(Math.sqrt(ordered.length))));
  const pitch = step * 3;
  return ordered.map((node, idx) => ({
    id: node.data.id,
    x: (idx % cols) * pitch,
    y: Math.floor(idx / cols) * pitch,
  }));
}

export function computeGridLayout(nodes, edges = [], { groupMode = "machines", step = GRID_STEP } = {}) {
  const leaves = nodes.filter((n) => n.data.role === "device" || n.data.role === "machine-collapsed");
  if (!leaves.length) return new Map();

  const leafIds = new Set(leaves.map((n) => n.data.id));
  const adjacency = new Map();
  for (const edge of edges) {
    const src = edge.data?.source;
    const dst = edge.data?.target;
    if (!leafIds.has(src) || !leafIds.has(dst)) continue;
    if (!adjacency.has(src)) adjacency.set(src, new Set());
    if (!adjacency.has(dst)) adjacency.set(dst, new Set());
    adjacency.get(src).add(dst);
    adjacency.get(dst).add(src);
  }

  const byMachine = new Map();
  for (const leaf of leaves) {
    const machine = leaf.data.node || leaf.data.id;
    if (!byMachine.has(machine)) byMachine.set(machine, []);
    byMachine.get(machine).push(leaf);
  }

  const machines = Array.from(byMachine.entries()).map(([name, machineLeaves]) => ({
    name,
    cluster: machineLeaves.find((n) => n.data.cluster)?.data.cluster || "",
    isVirtual: machineLeaves.every((n) => Boolean(n.data.isVirtual)),
    leaves: machineLeaves,
  }));

  machines.sort((a, b) => {
    if (a.isVirtual !== b.isVirtual) return a.isVirtual ? 1 : -1;
    if (groupMode === "clusters") {
      const clusterCmp = naturalCompare(a.cluster, b.cluster);
      if (clusterCmp !== 0) return clusterCmp;
    }
    return naturalCompare(a.name, b.name);
  });

  const blocks = machines.map((machine) => {
    const raw = layoutMachineBlock(machine.leaves, adjacency, step);
    let minX = Infinity;
    let minY = Infinity;
    let maxX = -Infinity;
    let maxY = -Infinity;
    for (const item of raw) {
      if (item.x < minX) minX = item.x;
      if (item.y < minY) minY = item.y;
      if (item.x > maxX) maxX = item.x;
      if (item.y > maxY) maxY = item.y;
    }
    const items = raw.map((item) => ({ id: item.id, x: item.x - minX, y: item.y - minY }));
    return {
      ...machine,
      width: maxX - minX,
      height: maxY - minY,
      items,
    };
  });

  const groups = [];
  if (groupMode === "clusters") {
    for (const block of blocks) {
      const last = groups.at(-1);
      if (last && last.cluster === block.cluster && last.blocks.length < 3) {
        last.blocks.push(block);
      } else {
        groups.push({ cluster: block.cluster, blocks: [block] });
      }
    }
  } else {
    for (let i = 0; i < blocks.length; i += 3) {
      groups.push({ cluster: "", blocks: blocks.slice(i, i + 3) });
    }
  }

  const blockGap = step * 4;
  const rowGap = groupMode === "clusters" ? step * 5 : step * 4;
  const allEntries = [];
  let yCursor = 0;

  for (const row of groups) {
    let xCursor = 0;
    let rowHeight = 0;
    for (const block of row.blocks) {
      for (const item of block.items) {
        allEntries.push({ id: item.id, x: xCursor + item.x, y: yCursor + item.y });
      }
      xCursor += block.width + blockGap;
      rowHeight = Math.max(rowHeight, block.height);
    }
    yCursor += rowHeight + rowGap;
  }

  return snapPositionsToGrid(allEntries, step);
}

export function findTreeNodeId(treeNodes, targetPath, fallbackNodeName = "", fallbackDeviceName = "") {
  if (!Array.isArray(treeNodes) || !treeNodes.length) return null;
  const byId = new Map(treeNodes.map((node) => [node.id, node]));

  const pathOf = (id) => {
    const parts = [];
    for (let node = byId.get(id); node && node.depth > 0; node = byId.get(node.parent)) {
      const segment = node.type ? (node.name ? `${node.type}:${node.name}` : node.type) : node.name;
      parts.push(segment);
    }
    return parts.length ? `/${parts.reverse().join("/")}` : "/";
  };

  if (targetPath) {
    for (const node of treeNodes) {
      if (pathOf(node.id) === targetPath) return node.id;
    }
  }

  if (fallbackNodeName) {
    const nodesRoot = treeNodes.find((n) => n.type === "Nodes" && !n.retiring);
    if (nodesRoot) {
      const machineNode = treeNodes.find(
        (n) => n.parent === nodesRoot.id && n.type === "Node" && n.name === fallbackNodeName && !n.retiring
      );
      if (machineNode) {
        if (fallbackDeviceName) {
          const deviceNode = treeNodes.find(
            (n) => n.parent === machineNode.id && n.name === fallbackDeviceName && !n.retiring
          );
          if (deviceNode) return deviceNode.id;
        }
        return machineNode.id;
      }
    }
  }
  return null;
}
