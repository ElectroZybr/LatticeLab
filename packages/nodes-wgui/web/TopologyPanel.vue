<script>
import { Network } from "lucide-vue-next";

export const panel = {
  kind: "nodes-topology",
  group: "activity",
  title: "Topology",
  icon: Network,
};
</script>

<script setup>
import cytoscape from "cytoscape";
import fcose from "cytoscape-fcose";
import { computed, onBeforeUnmount, onMounted, ref, watch } from "vue";
import { client, Icon, revealPanel, themeVersion, useClient, useLocale } from "wgui";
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
} from "./graphModel.js";

let layoutRegistered = false;
if (!layoutRegistered) {
  const plugin = fcose?.default ?? fcose;
  if (plugin) cytoscape.use(plugin);
  layoutRegistered = true;
}

const props = defineProps({ panel: { type: String, required: true } });
const state = useClient();
const { t } = useLocale("nodes-wgui", "nodes-topology");

const rootEl = ref(null);
const themeProbeEl = ref(null);
const stageEl = ref(null);
const cyEl = ref(null);
const groupMode = ref("machines");
const gridEnabled = ref(true);
const gridStyle = ref({});
const collapsedNodes = ref([]);
const domains = ref([]);
const links = ref([]);
const hasLoaded = ref(false);
const hoverTip = ref(null);
const selectedDetail = ref(null);

const ThemeThrottleMs = 100;

let cy = null;
let resizeObserver = null;
let lastStructureKey = "";
let pendingFit = false;
let alive = true;
let appliedThemeKey = "";
let visible = false;
let themeDirty = false;
let themeFrame = 0;
let themeTimer = 0;
let lastThemeApply = -ThemeThrottleMs;

const nodesBranch = computed(() => state.value.nodes.find((n) => n.type === "Nodes" && !n.retiring) ?? null);
const topologyNode = computed(() => {
  const root = nodesBranch.value;
  if (!root) return null;
  return state.value.nodes.find((n) => n.parent === root.id && n.name === "topology" && !n.retiring) ?? null;
});
const domainsNode = computed(() => {
  const topo = topologyNode.value;
  if (!topo) return null;
  return state.value.nodes.find((n) => n.parent === topo.id && n.name === "domains" && !n.retiring) ?? null;
});
const linksNode = computed(() => {
  const topo = topologyNode.value;
  if (!topo) return null;
  return state.value.nodes.find((n) => n.parent === topo.id && n.name === "links" && !n.retiring) ?? null;
});

const emptyText = computed(() => {
  if (!nodesBranch.value) return t("empty.noNodes");
  if (!hasLoaded.value || !domains.value.length) return t("empty.waiting");
  return "";
});

function hasViewportSize() {
  return visible;
}

let colorProbeCtx = null;
const parsedColorCache = new Map();

function parseCssRgba(doc, raw, fallbackHex) {
  const value = (raw || "").trim();
  const cacheKey = `${value}\0${fallbackHex}`;
  const cached = parsedColorCache.get(cacheKey);
  if (cached) return cached;

  const rgbMatch = value.match(/^rgba?\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)(?:\s*,\s*([\d.]+)\s*)?\)$/);
  if (rgbMatch) {
    const parsed = {
      r: Number(rgbMatch[1]),
      g: Number(rgbMatch[2]),
      b: Number(rgbMatch[3]),
      a: rgbMatch[4] === undefined ? 1 : Number(rgbMatch[4]),
    };
    if (parsedColorCache.size >= 256) parsedColorCache.clear();
    parsedColorCache.set(cacheKey, parsed);
    return parsed;
  }

  if (!colorProbeCtx && doc) {
    const canvas = doc.createElement("canvas");
    canvas.width = 1;
    canvas.height = 1;
    colorProbeCtx = canvas.getContext("2d", { willReadFrequently: true });
  }
  let parsed = { r: 128, g: 128, b: 128, a: 1 };
  if (colorProbeCtx) {
    for (const candidate of [value, fallbackHex]) {
      if (!candidate) continue;
      colorProbeCtx.clearRect(0, 0, 1, 1);
      colorProbeCtx.fillStyle = "#000000";
      colorProbeCtx.fillStyle = candidate;
      colorProbeCtx.fillRect(0, 0, 1, 1);
      const [r, g, b, a] = colorProbeCtx.getImageData(0, 0, 1, 1).data;
      if (a > 0 || candidate === fallbackHex) {
        parsed = { r, g, b, a: a / 255 };
        break;
      }
    }
  }
  if (parsedColorCache.size >= 256) parsedColorCache.clear();
  parsedColorCache.set(cacheKey, parsed);
  return parsed;
}

function rgbaCss(c, alphaOverride = null) {
  const a = alphaOverride === null ? c.a : alphaOverride;
  return a >= 0.999 ? `rgb(${c.r}, ${c.g}, ${c.b})` : `rgba(${c.r}, ${c.g}, ${c.b}, ${Number(a.toFixed(3))})`;
}

function readTheme() {
  const el = themeProbeEl.value ?? rootEl.value;
  const doc = el?.ownerDocument;
  const view = doc?.defaultView;
  const style = el && view ? view.getComputedStyle(el) : null;
  const pick = (prop, fallback) => {
    const c = parseCssRgba(doc, style?.[prop] ?? "", fallback);
    return { ...c, css: rgbaCss(c) };
  };
  const bg = pick("backgroundColor", "#1b1b1f");
  const bgSecondary = pick("borderTopColor", "#141418");
  const text = pick("color", "#e6edf3");
  const textMuted = pick("borderRightColor", "#8b949e");
  const border = pick("borderBottomColor", "#30363d");
  const accent = pick("borderLeftColor", "#42b883");
  const ok = pick("outlineColor", "#28d08a");
  const warning = pick("textDecorationColor", "#ffff55");
  const danger = pick("caretColor", "#e35d5d");
  const mono = style?.getPropertyValue("--font-mono")?.trim() || "monospace";
  const sans = style?.getPropertyValue("--font-sans")?.trim() || "sans-serif";
  return { bg, bgSecondary, text, textMuted, border, accent, ok, warning, danger, mono, sans };
}

function svgDataUri(svg) {
  return `data:image/svg+xml,${encodeURIComponent(svg)}`;
}

function deviceIcon(kind, color) {
  if (kind === "cpu") {
    return svgDataUri(
      `<svg xmlns="http://www.w3.org/2000/svg" width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="${color}" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round">` +
        `<rect x="5" y="5" width="14" height="14" rx="2"/>` +
        `<rect x="9" y="9" width="6" height="6" rx="0.8"/>` +
        `<path d="M9 2v3M15 2v3M9 19v3M15 19v3M2 9h3M2 15h3M19 9h3M19 15h3"/>` +
      `</svg>`
    );
  }
  if (kind === "machine") {
    return svgDataUri(
      `<svg xmlns="http://www.w3.org/2000/svg" width="30" height="30" viewBox="0 0 24 24" fill="none" stroke="${color}" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round">` +
        `<rect x="3" y="4" width="18" height="7" rx="1.5"/>` +
        `<rect x="3" y="13" width="18" height="7" rx="1.5"/>` +
        `<circle cx="7" cy="7.5" r="0.8" fill="${color}"/>` +
        `<circle cx="7" cy="16.5" r="0.8" fill="${color}"/>` +
      `</svg>`
    );
  }
  return svgDataUri(
    `<svg xmlns="http://www.w3.org/2000/svg" width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="${color}" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round">` +
      `<path d="M3 5v14"/>` +
      `<rect x="3" y="7" width="18" height="10" rx="1.6"/>` +
      `<circle cx="9.2" cy="12" r="2.4"/>` +
      `<circle cx="16.2" cy="12" r="2.4"/>` +
      `<path d="M7 17v2.2h6V17"/>` +
    `</svg>`
  );
}

function buildDeviceIconRules(theme) {
  const statusPalette = [
    ["host", theme.accent.css],
    ["connecting", theme.warning.css],
    ["lost", theme.danger.css],
    ["failed", theme.danger.css],
    ["offline", theme.textMuted.css],
    ["left", theme.textMuted.css],
    ["remote", theme.textMuted.css],
  ];
  const rules = [
    {
      selector: 'node[role="device"][kind="cpu"]',
      style: { "background-image": deviceIcon("cpu", theme.text.css) },
    },
    {
      selector: 'node[role="device"][kind="gpu"]',
      style: { "background-image": deviceIcon("gpu", theme.text.css) },
    },
    {
      selector: 'node[role="machine-collapsed"]',
      style: { "background-image": deviceIcon("machine", theme.text.css) },
    },
  ];
  for (const [status, color] of statusPalette) {
    for (const kind of ["cpu", "gpu"]) {
      rules.push({
        selector: `node[role="device"][kind="${kind}"][status="${status}"]`,
        style: { "background-image": deviceIcon(kind, color) },
      });
    }
    rules.push({
      selector: `node[role="machine-collapsed"][status="${status}"]`,
      style: { "background-image": deviceIcon("machine", color) },
    });
  }
  rules.push(
    {
      selector: 'node[role="device"][kind="cpu"]:selected',
      style: { "background-image": deviceIcon("cpu", theme.accent.css) },
    },
    {
      selector: 'node[role="device"][kind="gpu"]:selected',
      style: { "background-image": deviceIcon("gpu", theme.accent.css) },
    },
    {
      selector: 'node[role="machine-collapsed"]:selected',
      style: { "background-image": deviceIcon("machine", theme.accent.css) },
    }
  );
  return rules;
}

function buildStylesheet(theme) {
  return [
    {
      selector: 'node[role="cluster"]',
      style: {
        shape: "round-rectangle",
        "background-color": rgbaCss(theme.bgSecondary, 0.25),
        "border-width": 1,
        "border-color": rgbaCss(theme.border, 0.55),
        "border-style": "solid",
        padding: 16,
        label: "",
      },
    },
    {
      selector: 'node[role="cluster"][?isVirtual]',
      style: {
        "border-style": "dashed",
      },
    },
    {
      selector: 'node[role="machine"]',
      style: {
        shape: "round-rectangle",
        "background-color": rgbaCss(theme.bgSecondary, 0.45),
        "border-width": 1,
        "border-color": rgbaCss(theme.border, 0.7),
        padding: 16,
        label: "",
      },
    },
    {
      selector: 'node[role="machine"][?isVirtual]',
      style: {
        "border-style": "dashed",
      },
    },
    {
      selector: 'node[role="machine"]:selected, node[role="cluster"]:selected',
      style: {
        "border-color": rgbaCss(theme.accent, 0.8),
      },
    },
    {
      selector: 'node[role="device"], node[role="machine-collapsed"]',
      style: {
        shape: "rectangle",
        width: 28,
        height: 28,
        "background-opacity": 0,
        "background-fit": "contain",
        "background-width": "26px",
        "background-height": "26px",
        "background-image-opacity": 1,
        "border-width": 0,
        "overlay-opacity": 0,
        label: "",
      },
    },
    {
      selector: 'node[role="machine-collapsed"]',
      style: {
        width: 30,
        height: 30,
        "background-width": "28px",
        "background-height": "28px",
      },
    },
    ...buildDeviceIconRules(theme),
    {
      selector: "edge",
      style: {
        width: 1,
        "curve-style": "straight",
        "source-distance-from-node": 4,
        "target-distance-from-node": 4,
        "line-color": rgbaCss(theme.textMuted, 0.55),
        "source-arrow-color": rgbaCss(theme.textMuted, 0.8),
        "target-arrow-color": rgbaCss(theme.textMuted, 0.8),
        "source-arrow-shape": "none",
        "target-arrow-shape": "vee",
        "arrow-scale": 0.65,
        "line-style": "solid",
        "overlay-opacity": 0,
        label: "",
      },
    },
    {
      selector: 'edge[edgeKind="independent"]',
      style: {
        "source-arrow-shape": "vee",
        "target-arrow-shape": "vee",
        "line-style": "solid",
      },
    },
    {
      selector: 'edge[edgeKind="dependent"]',
      style: {
        "source-arrow-shape": "vee",
        "target-arrow-shape": "vee",
        "line-style": "dashed",
        "line-dash-pattern": [5, 3],
      },
    },
    {
      selector: 'edge[edgeKind="one-way"]',
      style: {
        "source-arrow-shape": "none",
        "target-arrow-shape": "vee",
        "line-style": "solid",
      },
    },
    {
      selector: "edge[?measured]",
      style: {
        "line-color": rgbaCss(theme.text, 0.65),
        "source-arrow-color": rgbaCss(theme.text, 0.85),
        "target-arrow-color": rgbaCss(theme.text, 0.85),
      },
    },
    {
      selector: "edge[?contradicted], edge[^usable]",
      style: {
        "line-color": theme.danger.css,
        "source-arrow-color": theme.danger.css,
        "target-arrow-color": theme.danger.css,
      },
    },
    {
      selector: "edge.shared",
      style: {
        width: 1.5,
        "line-color": theme.warning.css,
        "source-arrow-color": theme.warning.css,
        "target-arrow-color": theme.warning.css,
      },
    },
    {
      selector: "edge:selected",
      style: {
        width: 1.6,
        "line-color": theme.accent.css,
        "source-arrow-color": theme.accent.css,
        "target-arrow-color": theme.accent.css,
      },
    },
  ];
}

function applyThemeStyle() {
  themeFrame = 0;
  if (themeTimer) {
    const view = rootEl.value?.ownerDocument?.defaultView ?? window;
    (view.clearTimeout ?? clearTimeout)(themeTimer);
    themeTimer = 0;
  }
  if (!cy) return;
  if (!visible) {
    themeDirty = true;
    return;
  }
  themeDirty = false;
  lastThemeApply = performance.now();
  const theme = readTheme();
  const key = JSON.stringify(theme);
  if (key === appliedThemeKey) return;
  appliedThemeKey = key;
  cy.style(buildStylesheet(theme));
}

function scheduleThemeStyle() {
  if (!cy) return;
  if (!visible) {
    themeDirty = true;
    return;
  }
  if (themeFrame || themeTimer) return;
  const view = rootEl.value?.ownerDocument?.defaultView ?? window;
  const elapsed = performance.now() - lastThemeApply;
  const queueFrame = () => {
    if (!themeFrame) themeFrame = (view.requestAnimationFrame ?? requestAnimationFrame)(applyThemeStyle);
  };
  if (elapsed >= ThemeThrottleMs) {
    queueFrame();
  } else {
    themeTimer = (view.setTimeout ?? setTimeout)(() => {
      themeTimer = 0;
      queueFrame();
    }, ThemeThrottleMs - elapsed);
  }
}

function updateGridStyle() {
  if (!cy || !gridEnabled.value) return;
  const zoom = cy.zoom() || 1;
  let stepPx = GRID_STEP * zoom;
  while (stepPx < 14) stepPx *= 2;
  const pan = cy.pan();
  const offsetX = pan.x - stepPx / 2;
  const offsetY = pan.y - stepPx / 2;
  gridStyle.value = {
    backgroundSize: `${stepPx.toFixed(2)}px ${stepPx.toFixed(2)}px`,
    backgroundPosition: `${offsetX.toFixed(2)}px ${offsetY.toFixed(2)}px`,
  };
}

function toggleGrid() {
  gridEnabled.value = !gridEnabled.value;
  if (gridEnabled.value) updateGridStyle();
}

function runLayout() {
  if (!cy || cy.nodes().length === 0) return;
  cy.resize();
  const canFit = hasViewportSize() && cy.width() > 8 && cy.height() > 8;
  pendingFit = !canFit;

  const nodesData = cy.nodes().map((n) => ({ data: n.data() }));
  const edgesData = cy.edges().map((e) => ({ data: e.data() }));
  const positions = computeGridLayout(nodesData, edgesData, { groupMode: groupMode.value, step: GRID_STEP });

  if (positions.size > 0) {
    runBatch(() => {
      cy.nodes().forEach((n) => {
        if (n.isParent()) return;
        const pos = positions.get(n.id());
        if (pos) n.position(pos);
      });
    });
    if (canFit) fitGraph();
    else updateGridStyle();
    return;
  }

  cy.layout({
    name: "fcose",
    quality: "proof",
    animate: false,
    fit: canFit,
    padding: 24,
    idealEdgeLength: 96,
    nodeRepulsion: 5000,
    nestingFactor: 0.85,
    gravity: 0.25,
    packComponents: true,
  }).run();
  if (canFit && cy.zoom() > 1.35) {
    cy.zoom(1.35);
    cy.center();
  }
  updateGridStyle();
}

function fitGraph() {
  if (!cy || cy.elements().length === 0) return;
  cy.resize();
  if (!hasViewportSize() || cy.width() <= 8 || cy.height() <= 8) return;
  cy.fit(undefined, 28);
  if (cy.zoom() > 1.35) {
    cy.zoom(1.35);
    cy.center();
  }
  updateGridStyle();
}

function handleNodeFree(event) {
  if (!cy || !gridEnabled.value) return;
  const target = event.target;
  const movedNodes = target.isParent()
    ? target.descendants().filter((n) => !n.isParent())
    : target;
  const movedIds = new Set();
  const movedEntries = [];
  movedNodes.forEach((n) => {
    movedIds.add(n.id());
    const pos = n.position();
    movedEntries.push({ id: n.id(), x: pos.x, y: pos.y });
  });
  if (!movedEntries.length) return;

  const fixedEntries = [];
  cy.nodes().forEach((n) => {
    if (n.isParent() || movedIds.has(n.id())) return;
    const pos = n.position();
    fixedEntries.push({ id: n.id(), x: pos.x, y: pos.y });
  });

  const snapped = snapPositionsToGrid(movedEntries, GRID_STEP, fixedEntries);
  runBatch(() => {
    movedNodes.forEach((n) => {
      const pos = snapped.get(n.id());
      if (pos) n.position(pos);
    });
  });
}

function highlightSharedResources(resources) {
  if (!cy) return;
  const set = new Set(Array.isArray(resources) ? resources : []);
  cy.edges().forEach((edge) => {
    const edgeResources = edge.data("resources") || [];
    const match = set.size > 0 && edgeResources.some((res) => set.has(res));
    edge.toggleClass("shared", match);
  });
}

function openInspectorFor(targetPath, nodeName, deviceName) {
  const id = findTreeNodeId(state.value.nodes, targetPath, nodeName, deviceName);
  if (id == null) return false;
  client.select(id);
  revealPanel("inspector", { target: rootEl.value, focus: false });
  return true;
}

function handleTapNode(event) {
  const data = event.target.data();
  hoverTip.value = null;
  highlightSharedResources([]);
  if (data.role === "device") {
    const targetNode = findTreeNodeId(state.value.nodes, data.treePath, data.node, data.device);
    if (targetNode != null) {
      client.select(targetNode);
      revealPanel("inspector", { target: rootEl.value, focus: false });
    }
    // Remote devices do not yet have their own tree node; keep their details visible locally too.
    if (!data.treePath || (data.node && !data.treePath.includes(data.device))) {
      selectedDetail.value = { kind: "device", data };
    } else {
      selectedDetail.value = null;
    }
    return;
  }
  if (data.role === "machine" || data.role === "machine-collapsed") {
    selectedDetail.value = null;
    openInspectorFor(data.treePath, data.node, "");
  }
}

function handleDoubleTapNode(event) {
  const data = event.target.data();
  if (data.role !== "machine" && data.role !== "machine-collapsed") return;
  const next = new Set(collapsedNodes.value);
  if (next.has(data.node)) next.delete(data.node);
  else next.add(data.node);
  collapsedNodes.value = Array.from(next);
  syncGraph({ forceLayout: true });
}

function handleTapEdge(event) {
  const data = event.target.data();
  hoverTip.value = null;
  selectedDetail.value = { kind: "edge", data };
  highlightSharedResources(data.resources);
}

function positionTooltip(renderedPosition) {
  const stage = stageEl.value;
  if (!stage || !renderedPosition) return { left: "0px", top: "0px" };
  const x = Math.max(8, Math.min(stage.clientWidth - 220, Math.round(renderedPosition.x + 12)));
  const y = Math.max(8, Math.min(stage.clientHeight - 64, Math.round(renderedPosition.y + 12)));
  return { left: `${x}px`, top: `${y}px` };
}

function ensureCytoscape() {
  if (cy || !cyEl.value) return;
  const initialTheme = readTheme();
  appliedThemeKey = JSON.stringify(initialTheme);
  cy = cytoscape({
    container: cyEl.value,
    elements: [],
    style: buildStylesheet(initialTheme),
    minZoom: 0.2,
    maxZoom: 3.5,
    wheelSensitivity: 0.25,
  });
  cy.on("tap", "node", handleTapNode);
  cy.on("dbltap", "node", handleDoubleTapNode);
  cy.on("free", "node", handleNodeFree);
  cy.on("pan zoom resize", updateGridStyle);
  cy.on("tap", "edge", handleTapEdge);
  cy.on("tap", (event) => {
    if (event.target !== cy) return;
    selectedDetail.value = null;
    highlightSharedResources([]);
  });
  cy.on("mouseover", "node, edge", (event) => {
    const data = event.target.data();
    const pos = event.renderedPosition || event.target.renderedMidpoint?.() || { x: 16, y: 16 };
    if (event.target.isEdge()) {
      hoverTip.value = {
        title: `${data.there.from} ${data.arrow} ${data.there.to}`,
        sub: `${data.transport} · ${data.label}`,
        pos,
      };
    } else if (data.role === "cluster") {
      hoverTip.value = { title: data.cluster, sub: "", pos };
    } else if (data.role === "machine" || data.role === "machine-collapsed") {
      hoverTip.value = { title: data.node, sub: `${data.deviceCount} · ${data.status || "—"}`, pos };
    } else {
      hoverTip.value = {
        title: data.fullId,
        sub: [data.executors, data.status].filter(Boolean).join(" · "),
        pos,
      };
    }
  });
  cy.on("mousemove", "node, edge", (event) => {
    if (!hoverTip.value || !event.renderedPosition) return;
    hoverTip.value = { ...hoverTip.value, pos: event.renderedPosition };
  });
  cy.on("mouseout", "node, edge", () => {
    hoverTip.value = null;
  });
}

function structureKeyOf(nodes, edges) {
  const nKey = nodes.map((n) => `${n.data.id}@${n.data.parent || ""}:${n.data.role}`).sort().join("|");
  const eKey = edges.map((e) => `${e.data.source}->${e.data.target}`).sort().join("|");
  return `${groupMode.value}::${collapsedNodes.value.slice().sort().join(",")}::${nKey}::${eKey}`;
}

function runBatch(fn) {
  if (!cy) return;
  cy.startBatch();
  try {
    fn();
  } finally {
    cy.endBatch();
  }
}

function syncGraph({ forceLayout = false } = {}) {
  if (!alive || !cyEl.value) return;
  ensureCytoscape();
  if (!cy) return;

  const { nodes, edges } = buildGraphElements({
    domains: domains.value,
    links: links.value,
    groupMode: groupMode.value,
    collapsedNodes: collapsedNodes.value,
  });

  const nextStructureKey = structureKeyOf(nodes, edges);
  const structureChanged = forceLayout || nextStructureKey !== lastStructureKey;

  if (!structureChanged) {
    runBatch(() => {
      for (const node of nodes) {
        const existing = cy.getElementById(node.data.id);
        if (existing.length) existing.data(node.data);
      }
      for (const edge of edges) {
        const existing = cy.getElementById(edge.data.id);
        if (existing.length) {
          existing.data(edge.data);
        } else {
          cy.add(edge);
        }
      }
      const nextEdgeIds = new Set(edges.map((e) => e.data.id));
      cy.edges().forEach((edge) => {
        if (!nextEdgeIds.has(edge.id())) edge.remove();
      });
    });
  } else {
    const savedPositions = new Map();
    if (!forceLayout) {
      cy.nodes().forEach((n) => {
        if (!n.isParent()) savedPositions.set(n.id(), { ...n.position() });
      });
    }
    const allHavePositions = !forceLayout && nodes.length > 0 &&
      nodes.every((n) => n.data.role === "cluster" || n.data.role === "machine" || savedPositions.has(n.data.id));

    runBatch(() => {
      cy.elements().remove();
      cy.add([...nodes, ...edges]);
      if (allHavePositions) {
        cy.nodes().forEach((n) => {
          const pos = savedPositions.get(n.id());
          if (pos) n.position(pos);
        });
      }
    });
    lastStructureKey = nextStructureKey;
    if (!allHavePositions) runLayout();
  }

  if (selectedDetail.value?.kind === "edge") {
    const currentId = selectedDetail.value.data.id;
    const match = edges.find((e) => e.data.id === currentId);
    if (match) {
      selectedDetail.value = { kind: "edge", data: match.data };
      highlightSharedResources(match.data.resources);
    } else {
      selectedDetail.value = null;
      highlightSharedResources([]);
    }
  } else if (selectedDetail.value?.kind === "device") {
    const match = nodes.find((n) => n.data.id === selectedDetail.value.data.id);
    selectedDetail.value = match ? { kind: "device", data: match.data } : null;
  }
}

function setGroupMode(mode) {
  if (groupMode.value === mode) return;
  groupMode.value = mode;
  syncGraph({ forceLayout: true });
}

function subscribeTableStream(nodeRef, targetRef, trackLoaded) {
  let stream = null;
  let columns = null;
  let pendingBuffer = null;
  let reqSeq = 0;

  const stop = () => {
    ++reqSeq;
    columns = null;
    pendingBuffer = null;
    if (stream) {
      stream.close();
      stream = null;
    }
  };

  const applyView = (view) => {
    if (!alive) return;
    if (!columns) {
      pendingBuffer = view.buffer.slice(view.byteOffset, view.byteOffset + view.byteLength);
      return;
    }
    const decoded = decodeBinaryTableRows(view, columns);
    if (!decoded) return;
    targetRef.value = decoded;
    if (trackLoaded) hasLoaded.value = true;
    syncGraph();
  };

  watch(
    [() => nodeRef.value?.id ?? null, () => state.value.connected],
    ([id, connected]) => {
      stop();
      if (id == null) {
        targetRef.value = [];
        if (trackLoaded) hasLoaded.value = false;
        syncGraph();
        return;
      }
      if (!connected) return;
      const seq = ++reqSeq;
      stream = client.dataStream({
        node: id,
        params: { first: 0, count: 4096 },
        hz: 10,
        onData: applyView,
        onUnsupported: async () => {
          if (!alive || seq !== reqSeq) return;
          try {
            const [info, rowsRes] = await Promise.all([
              columns ? Promise.resolve(null) : client.request("node", { id }),
              client.request("rows", { id, first: 0, count: 4096 }),
            ]);
            if (!alive || seq !== reqSeq) return;
            if (info) columns = info?.table?.columns ?? [];
            targetRef.value = parseTableRows(columns ?? [], rowsRes?.rows ?? []);
            if (trackLoaded) hasLoaded.value = true;
            syncGraph();
          } catch {
            // Node may be retiring; tree watcher will rebind.
          }
        },
      });
      client.request("node", { id })
        .then((info) => {
          if (!alive || seq !== reqSeq) return;
          columns = info?.table?.columns ?? [];
          if (pendingBuffer) {
            const buffer = pendingBuffer;
            pendingBuffer = null;
            applyView(new DataView(buffer));
          }
        })
        .catch(() => {});
    },
    { immediate: true }
  );

  return stop;
}

const stopDomainsStream = subscribeTableStream(domainsNode, domains, true);
const stopLinksStream = subscribeTableStream(linksNode, links, false);

watch(themeVersion, scheduleThemeStyle);

onMounted(() => {
  visible = Boolean(cyEl.value && cyEl.value.clientWidth > 8 && cyEl.value.clientHeight > 8);
  ensureCytoscape();
  if (cyEl.value && typeof ResizeObserver !== "undefined") {
    resizeObserver = new ResizeObserver((entries) => {
      const rect = entries.at(-1)?.contentRect;
      if (rect) visible = rect.width > 8 && rect.height > 8;
      if (!cy) return;
      cy.resize();
      if (themeDirty && visible) applyThemeStyle();
      if (pendingFit && visible) {
        pendingFit = false;
        fitGraph();
      } else {
        updateGridStyle();
      }
    });
    resizeObserver.observe(cyEl.value);
  }
  updateGridStyle();
  if (domains.value.length || links.value.length) syncGraph();
});

onBeforeUnmount(() => {
  alive = false;
  const view = rootEl.value?.ownerDocument?.defaultView ?? window;
  if (themeFrame) {
    (view.cancelAnimationFrame ?? cancelAnimationFrame)(themeFrame);
    themeFrame = 0;
  }
  if (themeTimer) {
    (view.clearTimeout ?? clearTimeout)(themeTimer);
    themeTimer = 0;
  }
  stopDomainsStream();
  stopLinksStream();
  if (resizeObserver) {
    resizeObserver.disconnect();
    resizeObserver = null;
  }
  if (cy) {
    cy.destroy();
    cy = null;
  }
});
</script>

<template>
  <div ref="rootEl" class="nodes-topology">
    <span
      ref="themeProbeEl"
      aria-hidden="true"
      style="display:none;background-color:var(--bg);border-top-color:var(--bg-secondary);color:var(--text);border-right-color:var(--text-muted);border-bottom-color:var(--border);border-left-color:var(--accent);outline-color:var(--ok);text-decoration-color:var(--warning);caret-color:var(--danger)"
    />
    <div class="nodes-topology-bar">
      <div class="nodes-topology-bar-group" role="group" :aria-label="t('group.aria')">
        <div class="wgui-segments">
          <button
            type="button"
            class="wgui-segment"
            :class="{ active: groupMode === 'machines' }"
            @click="setGroupMode('machines')"
          >
            {{ t("group.machines") }}
          </button>
          <button
            type="button"
            class="wgui-segment"
            :class="{ active: groupMode === 'clusters' }"
            @click="setGroupMode('clusters')"
          >
            {{ t("group.clusters") }}
          </button>
          <button
            type="button"
            class="wgui-segment"
            :class="{ active: groupMode === 'none' }"
            @click="setGroupMode('none')"
          >
            {{ t("group.none") }}
          </button>
        </div>
      </div>

      <div class="nodes-topology-bar-group">
        <button
          type="button"
          class="wgui-icon-btn"
          :class="{ active: gridEnabled }"
          :title="t('action.grid')"
          :aria-label="t('action.grid')"
          :aria-pressed="gridEnabled"
          @click="toggleGrid"
        >
          <Icon name="layout-grid" :size="14" />
        </button>
        <button
          type="button"
          class="wgui-icon-btn"
          :title="t('action.layout')"
          :aria-label="t('action.layout')"
          @click="syncGraph({ forceLayout: true })"
        >
          <Icon name="refresh-cw" :size="14" />
        </button>
        <button
          type="button"
          class="wgui-icon-btn"
          :title="t('action.fit')"
          :aria-label="t('action.fit')"
          @click="fitGraph"
        >
          <Icon name="maximize-2" :size="14" />
        </button>
      </div>
    </div>

    <div ref="stageEl" class="nodes-topology-stage">
      <div v-if="gridEnabled" class="nodes-topology-grid" :style="gridStyle" />
      <div ref="cyEl" class="nodes-topology-cy" />
      <div v-if="emptyText" class="nodes-topology-empty">{{ emptyText }}</div>
      <div v-if="hoverTip" class="nodes-topology-tooltip" :style="positionTooltip(hoverTip.pos)">
        <div class="nodes-topology-tooltip-title">{{ hoverTip.title }}</div>
        <div v-if="hoverTip.sub" class="nodes-topology-tooltip-sub">{{ hoverTip.sub }}</div>
      </div>
    </div>

    <div v-if="selectedDetail?.kind === 'edge'" class="nodes-topology-details">
      <div class="nodes-topology-details-head">
        <div class="nodes-topology-details-title">
          <span>{{ selectedDetail.data.there.from }} {{ selectedDetail.data.arrow }} {{ selectedDetail.data.there.to }}</span>
          <span class="nodes-topology-badge">{{ selectedDetail.data.transport }}</span>
          <span
            class="nodes-topology-badge"
            :class="{ danger: selectedDetail.data.contradicted || !selectedDetail.data.usable, ok: selectedDetail.data.measured && !selectedDetail.data.contradicted }"
          >
            {{ t(`duplex.${selectedDetail.data.duplex}`) }}
          </span>
          <span v-if="selectedDetail.data.observed && selectedDetail.data.observed !== selectedDetail.data.duplex" class="nodes-topology-badge danger">
            {{ t("details.observed") }}: {{ selectedDetail.data.observed }}
          </span>
          <span v-if="!selectedDetail.data.usable" class="nodes-topology-badge danger">
            {{ t("details.unusable") }}
          </span>
        </div>
        <button type="button" class="wgui-icon-btn" :title="t('details.close')" @click="selectedDetail = null; highlightSharedResources([])">
          <Icon name="x" :size="14" />
        </button>
      </div>

      <div class="nodes-topology-details-grid">
        <span class="muted">{{ t("details.direction") }}</span>
        <span>{{ selectedDetail.data.there.from }} → {{ selectedDetail.data.there.to }}</span>
        <span v-if="selectedDetail.data.back">{{ selectedDetail.data.back.from }} → {{ selectedDetail.data.back.to }}</span>
        <span v-else />

        <span class="muted">{{ t("details.spec") }}</span>
        <span>{{ formatBandwidth(selectedDetail.data.there.specBw) }} · {{ formatLatency(selectedDetail.data.there.specLat) }}</span>
        <span v-if="selectedDetail.data.back">{{ formatBandwidth(selectedDetail.data.back.specBw) }} · {{ formatLatency(selectedDetail.data.back.specLat) }}</span>
        <span v-else />

        <span class="muted">{{ t("details.bench") }}</span>
        <span>{{ formatBandwidth(selectedDetail.data.there.benchBw) }} · {{ formatLatency(selectedDetail.data.there.benchLat) }}</span>
        <span v-if="selectedDetail.data.back">{{ formatBandwidth(selectedDetail.data.back.benchBw) }} · {{ formatLatency(selectedDetail.data.back.benchLat) }}</span>
        <span v-else />
      </div>

      <div v-if="selectedDetail.data.resources.length" class="nodes-topology-resources">
        <span class="muted">{{ t("details.resources") }}:</span>
        <span v-for="res in selectedDetail.data.resources" :key="res" class="nodes-topology-badge">{{ res }}</span>
      </div>
    </div>

    <div v-else-if="selectedDetail?.kind === 'device'" class="nodes-topology-details">
      <div class="nodes-topology-details-head">
        <div class="nodes-topology-details-title">
          <span>{{ selectedDetail.data.fullId }}</span>
          <span class="nodes-topology-badge">{{ selectedDetail.data.kind }}</span>
          <span v-if="selectedDetail.data.status" class="nodes-topology-badge">{{ selectedDetail.data.status }}</span>
          <span v-if="selectedDetail.data.isVirtual" class="nodes-topology-badge">{{ t("details.virtual") }}</span>
        </div>
        <button type="button" class="wgui-icon-btn" :title="t('details.close')" @click="selectedDetail = null">
          <Icon name="x" :size="14" />
        </button>
      </div>
      <div class="nodes-topology-resources">
        <span class="muted">{{ t("details.executors") }}:</span>
        <span>{{ selectedDetail.data.executors || "—" }}</span>
      </div>
    </div>
  </div>
</template>
