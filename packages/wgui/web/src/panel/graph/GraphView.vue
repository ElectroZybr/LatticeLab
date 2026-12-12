<script setup lang="ts">
import cytoscape, { type CyCore, type CyElement, type CyEvent, type CyPosition } from "cytoscape";
import fcose from "cytoscape-fcose";
import { onBeforeUnmount, onMounted, ref, shallowRef, watch } from "vue";
import { useCssTheme, type CssReader } from "../css.ts";
import {
  baseGraphStylesheet, GRID_STEP, snapPositionsToGrid,
  type GraphEdgeInput, type GraphNodeInput, type GraphPoint, type GraphTheme, type GraphTooltip,
} from "./layout.ts";

let layoutRegistered = false;
if (!layoutRegistered) {
  const plugin = (fcose as { default?: unknown })?.default ?? fcose;
  if (plugin) cytoscape.use(plugin);
  layoutRegistered = true;
}

const props = withDefaults(defineProps<{
  nodes: GraphNodeInput[];
  edges: GraphEdgeInput[];
  structureKey: string;
  extraStyles?: (theme: GraphTheme) => Record<string, unknown>[];
  gridEnabled?: boolean;
  gridStep?: number;
  computeLayout?: (nodes: GraphNodeInput[], edges: GraphEdgeInput[], step: number) => Map<string, GraphPoint>;
  tooltip?: (target: { isEdge: boolean; data: Record<string, unknown> }) => GraphTooltip | null;
  edgeHighlight?: (data: Record<string, unknown>) => boolean;
  emptyText?: string;
}>(), { gridEnabled: true, gridStep: GRID_STEP });

const emit = defineEmits<{
  tapNode: [data: Record<string, unknown>];
  doubleTapNode: [data: Record<string, unknown>];
  tapEdge: [data: Record<string, unknown>];
  tapBackground: [];
}>();

const stageEl = ref<HTMLElement | null>(null);
const cyEl = ref<HTMLElement | null>(null);
const gridStyle = shallowRef<Record<string, string>>({});
const hoverTip = shallowRef<(GraphTooltip & { pos: CyPosition }) | null>(null);

let cy: CyCore | null = null;
let resizeObserver: ResizeObserver | null = null;
let lastStructureKey = "";
let pendingFit = false;
let visible = false;

function readGraphTheme(css: CssReader): GraphTheme {
  return {
    bg: css.color(css.variable("--bg")) || "rgb(27, 27, 31)",
    bgSecondary: css.color(css.variable("--bg-secondary")) || "rgb(20, 20, 24)",
    text: css.color(css.variable("--text")) || "rgb(230, 237, 243)",
    textMuted: css.color(css.variable("--text-muted")) || "rgb(139, 148, 158)",
    border: css.color(css.variable("--border")) || "rgb(48, 54, 61)",
    accent: css.color(css.variable("--accent")) || "rgb(66, 184, 131)",
    ok: css.color(css.variable("--ok")) || "rgb(40, 208, 138)",
    warning: css.color(css.variable("--warning")) || "rgb(255, 255, 85)",
    danger: css.color(css.variable("--danger")) || "rgb(227, 93, 93)",
    mono: css.variable("--font-mono") || "monospace",
    sans: css.variable("--font-sans") || "sans-serif",
  };
}

const theme = useCssTheme(stageEl, readGraphTheme);

function runBatch(fn: () => void): void {
  if (!cy) return;
  cy.startBatch();
  try { fn(); } finally { cy.endBatch(); }
}

function updateGridStyle(): void {
  if (!cy || !props.gridEnabled) return;
  let stepPx = props.gridStep * (cy.zoom() || 1);
  while (stepPx < 14) stepPx *= 2;
  const pan = cy.pan();
  gridStyle.value = {
    backgroundSize: `${stepPx.toFixed(2)}px ${stepPx.toFixed(2)}px`,
    backgroundPosition: `${(pan.x - stepPx / 2).toFixed(2)}px ${(pan.y - stepPx / 2).toFixed(2)}px`,
  };
}

function fit(): void {
  if (!cy || cy.elements().length === 0) return;
  cy.resize();
  if (!visible || cy.width() <= 8 || cy.height() <= 8) return;
  cy.fit(undefined, 28);
  if (cy.zoom() > 1.35) { cy.zoom(1.35); cy.center(); }
  updateGridStyle();
}

function runLayout(): void {
  if (!cy || cy.nodes().length === 0) return;
  cy.resize();
  const canFit = visible && cy.width() > 8 && cy.height() > 8;
  pendingFit = !canFit;

  if (props.computeLayout) {
    const nodesData = cy.nodes().map((n) => ({ data: n.data() as GraphNodeInput["data"] }));
    const edgesData = cy.edges().map((e) => ({ data: e.data() as GraphEdgeInput["data"] }));
    const positions = props.computeLayout(nodesData, edgesData, props.gridStep);
    if (positions.size > 0) {
      runBatch(() => {
        cy!.nodes().forEach((n) => {
          if (n.isParent()) return;
          const pos = positions.get(n.id());
          if (pos) n.position(pos);
        });
      });
      if (canFit) fit(); else updateGridStyle();
      return;
    }
  }
  cy.layout({
    name: "fcose", quality: "proof", animate: false, fit: canFit, padding: 24,
    idealEdgeLength: 96, nodeRepulsion: 5000, nestingFactor: 0.85, gravity: 0.25, packComponents: true,
  }).run();
  if (canFit && cy.zoom() > 1.35) { cy.zoom(1.35); cy.center(); }
  updateGridStyle();
}

function handleNodeFree(event: CyEvent): void {
  if (!cy || !props.gridEnabled) return;
  const target = event.target as CyElement;
  const movedNodes = target.isParent() ? target.descendants().filter((n) => !n.isParent()) : [target];
  const movedIds = new Set<string>();
  const movedEntries: Array<{ id: string; x: number; y: number }> = [];
  movedNodes.forEach((n) => { movedIds.add(n.id()); const pos = n.position(); movedEntries.push({ id: n.id(), x: pos.x, y: pos.y }); });
  if (!movedEntries.length) return;
  const fixedEntries: Array<{ id: string; x: number; y: number }> = [];
  cy.nodes().forEach((n) => {
    if (n.isParent() || movedIds.has(n.id())) return;
    const pos = n.position();
    fixedEntries.push({ id: n.id(), x: pos.x, y: pos.y });
  });
  const snapped = snapPositionsToGrid(movedEntries, props.gridStep, fixedEntries);
  runBatch(() => { movedNodes.forEach((n) => { const pos = snapped.get(n.id()); if (pos) n.position(pos); }); });
}

function applyEdgeHighlights(): void {
  if (!cy) return;
  const matcher = props.edgeHighlight;
  cy.edges().forEach((edge) => { edge.toggleClass("shared", Boolean(matcher?.(edge.data()))); });
}

function syncGraph(forceLayout = false): void {
  if (!cy) return;
  const structureChanged = forceLayout || props.structureKey !== lastStructureKey;
  if (!structureChanged) {
    runBatch(() => {
      for (const node of props.nodes) { const el = cy!.getElementById(node.data.id); if (el.length) el.data(node.data); }
      for (const edge of props.edges) { const el = cy!.getElementById(edge.data.id); if (el.length) el.data(edge.data); else cy!.add(edge); }
      const nextEdgeIds = new Set(props.edges.map((e) => e.data.id));
      cy!.edges().forEach((edge) => { if (!nextEdgeIds.has(edge.id())) edge.remove(); });
    });
  } else {
    const saved = new Map<string, CyPosition>();
    if (!forceLayout) cy.nodes().forEach((n) => { if (!n.isParent()) saved.set(n.id(), { ...n.position() }); });
    const allSaved = !forceLayout && props.nodes.length > 0 &&
      props.nodes.every((n) => n.data.role === "cluster" || n.data.role === "machine" || saved.has(n.data.id));
    runBatch(() => {
      cy!.elements().remove();
      cy!.add([...props.nodes, ...props.edges]);
      if (allSaved) cy!.nodes().forEach((n) => { const pos = saved.get(n.id()); if (pos) n.position(pos); });
    });
    lastStructureKey = props.structureKey;
    if (!allSaved) runLayout();
  }
  applyEdgeHighlights();
}

function stylesheetFor(t: GraphTheme): Record<string, unknown>[] {
  return baseGraphStylesheet(t, props.extraStyles ? props.extraStyles(t) : []);
}

function positionTooltip(pos: CyPosition): Record<string, string> {
  const stage = stageEl.value;
  if (!stage) return { left: "0px", top: "0px" };
  return {
    left: `${Math.max(8, Math.min(stage.clientWidth - 220, Math.round(pos.x + 12)))}px`,
    top: `${Math.max(8, Math.min(stage.clientHeight - 64, Math.round(pos.y + 12)))}px`,
  };
}

function relayout(): void { syncGraph(true); }
defineExpose({ fit, relayout });

watch(theme, (t) => { if (cy && t) cy.style(stylesheetFor(t)); });
watch([() => props.nodes, () => props.edges, () => props.structureKey], () => syncGraph());
watch(() => props.edgeHighlight, applyEdgeHighlights);
watch(() => props.gridEnabled, (enabled) => { if (enabled) updateGridStyle(); });

onMounted(() => {
  if (!cyEl.value) return;
  visible = cyEl.value.clientWidth > 8 && cyEl.value.clientHeight > 8;
  cy = cytoscape({
    container: cyEl.value, elements: [], style: theme.value ? stylesheetFor(theme.value) : [],
    minZoom: 0.2, maxZoom: 3.5, wheelSensitivity: 0.25,
  });
  cy.on("tap", "node", (e) => { hoverTip.value = null; emit("tapNode", (e.target as CyElement).data()); });
  cy.on("dbltap", "node", (e) => emit("doubleTapNode", (e.target as CyElement).data()));
  cy.on("tap", "edge", (e) => { hoverTip.value = null; emit("tapEdge", (e.target as CyElement).data()); });
  cy.on("tap", (e) => { if (e.target === cy) emit("tapBackground"); });
  cy.on("free", "node", handleNodeFree);
  cy.on("pan zoom resize", updateGridStyle);
  cy.on("mouseover", "node, edge", (e) => {
    const el = e.target as CyElement;
    const tip = props.tooltip?.({ isEdge: el.isEdge(), data: el.data() });
    if (!tip) return;
    hoverTip.value = { ...tip, pos: e.renderedPosition ?? el.renderedMidpoint?.() ?? { x: 16, y: 16 } };
  });
  cy.on("mousemove", "node, edge", (e) => { if (hoverTip.value && e.renderedPosition) hoverTip.value = { ...hoverTip.value, pos: e.renderedPosition }; });
  cy.on("mouseout", "node, edge", () => { hoverTip.value = null; });

  resizeObserver = new ResizeObserver((entries) => {
    const rect = entries.at(-1)?.contentRect;
    if (rect) visible = rect.width > 8 && rect.height > 8;
    if (!cy) return;
    cy.resize();
    if (pendingFit && visible) { pendingFit = false; fit(); }
    else updateGridStyle();
  });
  resizeObserver.observe(cyEl.value);
  updateGridStyle();
  if (props.nodes.length || props.edges.length) syncGraph();
});

onBeforeUnmount(() => {
  resizeObserver?.disconnect(); resizeObserver = null;
  cy?.destroy(); cy = null;
});
</script>

<template>
  <div ref="stageEl" class="wgui-graph-stage">
    <div v-if="gridEnabled" class="wgui-graph-grid" :style="gridStyle" />
    <div ref="cyEl" class="wgui-graph-cy" />
    <div v-if="emptyText" class="wgui-graph-empty">{{ emptyText }}</div>
    <div v-if="hoverTip" class="wgui-graph-tooltip" :style="positionTooltip(hoverTip.pos)">
      <div class="wgui-graph-tooltip-title">{{ hoverTip.title }}</div>
      <div v-if="hoverTip.sub" class="wgui-graph-tooltip-sub">{{ hoverTip.sub }}</div>
    </div>
  </div>
</template>
