<script lang="ts">
import { Network } from "lucide-vue-next";

export const panel = { kind: "nodes-topology", group: "activity", title: "Topology", icon: Network };
</script>

<script setup lang="ts">
import { computed, ref, shallowRef, watch } from "vue";
import {
  computeTieredGridLayout, GraphView, Icon, useAction, useChild, useLocale, useNode, useSelection, useTable, useTree,
  type GraphEdgeInput, type GraphNodeInput, type GraphTooltip,
} from "wgui";
import {
  buildGraphElements, findTreeNodeId, formatBandwidth, formatLatency, topologyIconRules,
  type DomainRow, type GroupMode, type LinkRow, type TopologyEdgeData,
} from "./graphModel.ts";

type SelectedDetail = { kind: "edge"; data: TopologyEdgeData } | { kind: "device"; data: Record<string, unknown> };

const tree = useTree();
const selection = useSelection();
const showPanel = useAction(useNode({ type: "Workspace" }), "show_panel");
const { t } = useLocale("nodes-wgui", "nodes-topology");

const nodesBranch = useNode({ type: "Nodes" });
const topologyNode = useChild(nodesBranch, { name: "topology" });
const domainsNode = useChild(topologyNode, { name: "domains" });
const linksNode = useChild(topologyNode, { name: "links" });
const domainsTable = useTable(domainsNode, { first: 0, count: 4096, hz: 10 });
const linksTable = useTable(linksNode, { first: 0, count: 4096, hz: 10 });

const rootEl = ref<HTMLElement | null>(null);
const graphRef = ref<InstanceType<typeof GraphView> | null>(null);
const groupMode = ref<GroupMode>("machines");
const gridEnabled = ref(true);
const collapsedNodes = ref<string[]>([]);
const selectedDetail = shallowRef<SelectedDetail | null>(null);

const domains = computed(() => domainsTable.records as unknown as DomainRow[]);
const links = computed(() => linksTable.records as unknown as LinkRow[]);
const graph = computed(() => buildGraphElements({
  domains: domains.value, links: links.value, groupMode: groupMode.value, collapsedNodes: collapsedNodes.value,
}));
const structureKey = computed(() => {
  const nKey = graph.value.nodes.map((n) => `${n.data.id}@${n.data.parent ?? ""}:${n.data.role ?? ""}`).sort().join("|");
  const eKey = graph.value.edges.map((e) => `${e.data.source}->${e.data.target}`).sort().join("|");
  return `${groupMode.value}::${collapsedNodes.value.slice().sort().join(",")}::${nKey}::${eKey}`;
});
const emptyText = computed(() => {
  if (nodesBranch.id === null) return t("empty.noNodes");
  return domains.value.length ? "" : t("empty.waiting");
});

const highlightedResources = computed(() =>
  new Set(selectedDetail.value?.kind === "edge" ? selectedDetail.value.data.resources : []));
const edgeHighlight = computed(() => {
  const set = highlightedResources.value;
  return set.size === 0
    ? undefined
    : (data: Record<string, unknown>) => Array.isArray(data.resources) && data.resources.some((r) => set.has(String(r)));
});

watch(graph, ({ nodes, edges }) => {
  if (selectedDetail.value?.kind === "edge") {
    const match = edges.find((e) => e.data.id === selectedDetail.value!.data.id);
    selectedDetail.value = match ? { kind: "edge", data: match.data as unknown as TopologyEdgeData } : null;
  } else if (selectedDetail.value?.kind === "device") {
    const match = nodes.find((n) => n.data.id === selectedDetail.value!.data.id);
    selectedDetail.value = match ? { kind: "device", data: match.data } : null;
  }
});

const computeLayout = (nodes: GraphNodeInput[], edges: GraphEdgeInput[], step: number) =>
  computeTieredGridLayout(nodes, edges, {
    groupBy: (d) => String(d.node ?? d.id),
    clusterBy: (d) => String(d.cluster ?? ""),
    isHub: (d) => d.kind === "cpu",
    isVirtual: (d) => Boolean(d.isVirtual),
    sortKey: (d) => String(d.device ?? d.id),
    groupByCluster: groupMode.value === "clusters",
    step,
  });

function tooltipFor({ isEdge, data }: { isEdge: boolean; data: Record<string, unknown> }): GraphTooltip | null {
  if (isEdge) {
    const e = data as unknown as TopologyEdgeData;
    return { title: `${e.there.from} ${e.arrow} ${e.there.to}`, sub: `${e.transport} · ${e.label}` };
  }
  if (data.role === "cluster") return { title: String(data.cluster ?? "") };
  if (data.role === "machine" || data.role === "machine-collapsed") {
    return { title: String(data.node ?? ""), sub: `${data.deviceCount} · ${data.status || "—"}` };
  }
  return { title: String(data.fullId ?? ""), sub: [data.executors, data.status].filter(Boolean).join(" · ") };
}

function openInspector(treePath: string, nodeName: string, deviceName: string): void {
  const id = findTreeNodeId(tree.nodes, treePath, nodeName, deviceName);
  if (id === null) return;
  selection.select(id);
  void showPanel.invoke("inspector", "details", "").catch(() => {});
}

function onTapNode(data: Record<string, unknown>): void {
  const treePath = String(data.treePath ?? ""), nodeName = String(data.node ?? ""), device = String(data.device ?? "");
  if (data.role === "device") {
    openInspector(treePath, nodeName, device);
    selectedDetail.value = !treePath || (nodeName && !treePath.includes(device)) ? { kind: "device", data } : null;
  } else if (data.role === "machine" || data.role === "machine-collapsed") {
    selectedDetail.value = null;
    openInspector(treePath, nodeName, "");
  }
}

function onDoubleTapNode(data: Record<string, unknown>): void {
  if (data.role !== "machine" && data.role !== "machine-collapsed") return;
  const name = String(data.node ?? "");
  const next = new Set(collapsedNodes.value);
  if (next.has(name)) next.delete(name); else next.add(name);
  collapsedNodes.value = Array.from(next);
}

function setGroupMode(mode: GroupMode): void {
  if (groupMode.value === mode) return;
  groupMode.value = mode;
}
</script>

<template>
  <div ref="rootEl" class="nodes-topology">
    <div class="nodes-topology-bar">
      <div class="nodes-topology-bar-group" role="group" :aria-label="t('group.aria')">
        <div class="wgui-segments">
          <button v-for="m in (['machines', 'clusters', 'none'] as const)" :key="m" type="button" class="wgui-segment"
            :class="{ active: groupMode === m }" @click="setGroupMode(m)">{{ t(`group.${m}`) }}</button>
        </div>
      </div>
      <div class="nodes-topology-bar-group">
        <button type="button" class="wgui-icon-btn" :class="{ active: gridEnabled }" :title="t('action.grid')"
          :aria-label="t('action.grid')" :aria-pressed="gridEnabled" @click="gridEnabled = !gridEnabled">
          <Icon name="layout-grid" :size="14" />
        </button>
        <button type="button" class="wgui-icon-btn" :title="t('action.layout')" :aria-label="t('action.layout')"
          @click="graphRef?.relayout()"><Icon name="refresh-cw" :size="14" /></button>
        <button type="button" class="wgui-icon-btn" :title="t('action.fit')" :aria-label="t('action.fit')"
          @click="graphRef?.fit()"><Icon name="maximize-2" :size="14" /></button>
      </div>
    </div>

    <GraphView ref="graphRef" :nodes="graph.nodes" :edges="graph.edges" :structure-key="structureKey"
      :extra-styles="topologyIconRules" :grid-enabled="gridEnabled" :compute-layout="computeLayout"
      :tooltip="tooltipFor" :edge-highlight="edgeHighlight" :empty-text="emptyText"
      @tap-node="onTapNode" @double-tap-node="onDoubleTapNode"
      @tap-edge="selectedDetail = { kind: 'edge', data: $event as unknown as TopologyEdgeData }"
      @tap-background="selectedDetail = null" />

    <div v-if="selectedDetail?.kind === 'edge'" class="nodes-topology-details">
      <div class="nodes-topology-details-head">
        <div class="nodes-topology-details-title">
          <span>{{ selectedDetail.data.there.from }} {{ selectedDetail.data.arrow }} {{ selectedDetail.data.there.to }}</span>
          <span class="nodes-topology-badge">{{ selectedDetail.data.transport }}</span>
          <span class="nodes-topology-badge" :class="{ danger: selectedDetail.data.contradicted || !selectedDetail.data.usable, ok: selectedDetail.data.measured && !selectedDetail.data.contradicted }">{{ t(`duplex.${selectedDetail.data.duplex}`) }}</span>
          <span v-if="selectedDetail.data.observed && selectedDetail.data.observed !== selectedDetail.data.duplex" class="nodes-topology-badge danger">{{ t("details.observed") }}: {{ selectedDetail.data.observed }}</span>
          <span v-if="!selectedDetail.data.usable" class="nodes-topology-badge danger">{{ t("details.unusable") }}</span>
        </div>
        <button type="button" class="wgui-icon-btn" :title="t('details.close')" @click="selectedDetail = null"><Icon name="x" :size="14" /></button>
      </div>
      <div class="nodes-topology-details-grid">
        <span class="muted">{{ t("details.direction") }}</span>
        <span>{{ selectedDetail.data.there.from }} → {{ selectedDetail.data.there.to }}</span>
        <span v-if="selectedDetail.data.back">{{ selectedDetail.data.back.from }} → {{ selectedDetail.data.back.to }}</span><span v-else />
        <span class="muted">{{ t("details.spec") }}</span>
        <span>{{ formatBandwidth(selectedDetail.data.there.specBw) }} · {{ formatLatency(selectedDetail.data.there.specLat) }}</span>
        <span v-if="selectedDetail.data.back">{{ formatBandwidth(selectedDetail.data.back.specBw) }} · {{ formatLatency(selectedDetail.data.back.specLat) }}</span><span v-else />
        <span class="muted">{{ t("details.bench") }}</span>
        <span>{{ formatBandwidth(selectedDetail.data.there.benchBw) }} · {{ formatLatency(selectedDetail.data.there.benchLat) }}</span>
        <span v-if="selectedDetail.data.back">{{ formatBandwidth(selectedDetail.data.back.benchBw) }} · {{ formatLatency(selectedDetail.data.back.benchLat) }}</span><span v-else />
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
        <button type="button" class="wgui-icon-btn" :title="t('details.close')" @click="selectedDetail = null"><Icon name="x" :size="14" /></button>
      </div>
      <div class="nodes-topology-resources"><span class="muted">{{ t("details.executors") }}:</span><span>{{ selectedDetail.data.executors || "—" }}</span></div>
    </div>
  </div>
</template>
