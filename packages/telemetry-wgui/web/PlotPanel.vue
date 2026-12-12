<script lang="ts">
import { Activity } from "lucide-vue-next";

export const panel = {
  kind: "telemetry-plot",
  group: "activity",
  title: "Telemetry Plot",
  icon: Activity,
};
</script>

<script setup lang="ts">
import { computed, ref, shallowRef, watch } from "vue";
import {
  ChartView, convertScalar, resolveDisplayUnit, useDataStream,
  useNode, useNodeExports, useNodes, usePanel, useParam,
  type ChartData, type NodeId, type UnitMetadata,
} from "wgui";

const StreamSource = "Telemetry-wgui::PlotStream";
const HeaderBytes = 64;
const EmptyData: ChartData = [new Float64Array(0), new Float64Array(0)];

const panelView = usePanel();
const telemetry = useNode({ type: "Telemetry" });
const channelNodes = useNodes({ type: "Channel" }, telemetry);
const unitsRevision = useParam<number>(useNode({ type: "Units" }), "revision");

const selectedId = ref<NodeId | null>(null);
const maxPoints = ref(512);
const rawX = shallowRef(new Float64Array(0));
const rawY = shallowRef(new Float64Array(0));

const channels = computed(() =>
  channelNodes.value.map((n) => ({ id: n.id, label: n.name || `#${n.id}` })));
const selectedChannel = computed(() => channels.value.find((c) => c.id === selectedId.value) ?? null);
const channelExports = useNodeExports(() => selectedChannel.value?.id ?? null, () => unitsRevision.value ?? 0);

const nativeY = computed<UnitMetadata | null>(() =>
  (channelExports.entries.find((e) => e.name === "last" && e.kind === "param")?.unit as UnitMetadata | null) ?? null);
const displayY = computed(() => resolveDisplayUnit(nativeY.value, undefined, null));
const yUnit = computed(() => displayY.value?.symbol ?? "");
const xUnit = computed(() => {
  const xSource = channelExports.entries.find((e) => e.name === "x_source" && e.kind === "param")?.value ?? "";
  const xScale = channelExports.entries.find((e) => e.name === "x_scale" && e.kind === "param")?.value ?? "time";
  return !xSource && xScale === "time" ? "s" : "";
});

const chartData = computed<ChartData>(() => {
  const xs = rawX.value;
  const ys = rawY.value;
  if (!xs.length) return EmptyData;
  const from = nativeY.value;
  const to = displayY.value;
  if (!from || !to || ((from.scale ?? 1) === to.scale && (from.offset ?? 0) === to.offset)) {
    return [xs, ys];
  }
  const converted = new Float64Array(ys.length);
  for (let i = 0; i < ys.length; ++i) converted[i] = convertScalar(ys[i]!, from, to);
  return [xs, converted];
});

const emptyMessage = computed(() => {
  if (rawX.value.length > 0) return "";
  return selectedChannel.value ? "Waiting for samples..." : "No telemetry channels yet";
});

watch(channels, (list) => {
  if (!list.length) { selectedId.value = null; return; }
  if (!list.some((c) => c.id === selectedId.value)) selectedId.value = list[0]!.id;
}, { immediate: true });

watch(selectedChannel, (ch) => {
  panelView.title = ch ? ch.label : "Telemetry Plot";
}, { immediate: true });

function onBinaryFrame(view: DataView): void {
  if (view.byteLength < HeaderBytes) return;
  const count = view.getUint32(0, true);
  if (count === 0 || view.byteLength < HeaderBytes + count * 16) {
    rawX.value = new Float64Array(0);
    rawY.value = new Float64Array(0);
    return;
  }
  const nextX = new Float64Array(count);
  const nextY = new Float64Array(count);
  const yOffset = HeaderBytes + count * 8;
  for (let i = 0; i < count; ++i) {
    nextX[i] = view.getFloat64(HeaderBytes + i * 8, true);
    nextY[i] = view.getFloat64(yOffset + i * 8, true);
  }
  rawX.value = nextX;
  rawY.value = nextY;
}

useDataStream({
  source: StreamSource,
  params: () => ({ channel: selectedChannel.value?.id ?? -1, maxPoints: maxPoints.value }),
  hz: 60,
  onData: onBinaryFrame,
});

function onResize(width: number): void {
  const next = Math.max(128, Math.min(4096, Math.round(width * 2)));
  if (Math.abs(next - maxPoints.value) >= 64) maxPoints.value = next;
}
</script>

<template>
  <ChartView
    class="telemetry-plot"
    :data="chartData"
    :x-unit="xUnit"
    :y-unit="yUnit"
    :empty-text="emptyMessage"
    @resize="onResize"
  />
</template>
