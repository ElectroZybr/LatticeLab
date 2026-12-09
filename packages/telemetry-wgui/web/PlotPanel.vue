<script>
import { Activity } from "lucide-vue-next";

export const panel = {
  kind: "telemetry-plot",
  group: "activity",
  title: "Telemetry Plot",
  icon: Activity,
};
</script>

<script setup>
import { computed, onBeforeUnmount, onMounted, ref, watch } from "vue";
import { client, setPanelTitle, themeVersion, useClient } from "wgui";

const StreamSource = "Telemetry-wgui::PlotStream";
const HeaderBytes = 64;
const ScaleTauSec = 0.085;
const TightSuffixUnits = new Set(["%", "°", "°C", "°F"]);

const props = defineProps({ panel: { type: String, required: true } });
const state = useClient();

const canvasRef = ref(null);
const wrapRef = ref(null);
const selectedId = ref("");
const sampleCount = ref(0);
const hover = ref(null);
const unitsRevision = ref(0);
const unitState = ref({ nativeY: null, displayY: null, xSymbol: "" });

let pointsX = new Float64Array(0);
let pointsY = new Float64Array(0);
let pointer = null;
let animYMin = NaN;
let animYMax = NaN;
let lastFrameTime = 0;
let stream = null;
let resizeObserver = null;
let maxPoints = 512;
let rafId = 0;

function resetYScaleAnim() {
  animYMin = NaN;
  animYMax = NaN;
  lastFrameTime = 0;
}
let unwatchUnits = null;
let watchedUnitsNode = null;
let unitsRevGeneration = 0;
let channelMetaRequest = 0;

const telemetryNode = computed(() => state.value.nodes.find((n) => n.type === "Telemetry"));
const unitsNodeId = computed(
  () => state.value.nodes.find(({ type, retiring }) => type === "Units" && !retiring)?.id ?? null
);

const channels = computed(() => {
  const root = telemetryNode.value;
  if (!root) return [];
  return state.value.nodes
    .filter((n) => n.parent === root.id && n.type === "Channel")
    .map((n) => ({ id: n.id, value: String(n.id), label: n.name || `#${n.id}` }));
});

const selectedChannel = computed(() => channels.value.find((c) => c.value === selectedId.value) ?? null);
const yUnitSymbol = computed(() => unitState.value.displayY?.symbol ?? "");
const xUnitSymbol = computed(() => unitState.value.xSymbol);

const emptyMessage = computed(() => {
  if (sampleCount.value > 0) return "";
  return selectedChannel.value ? "Waiting for samples..." : "No telemetry channels yet";
});

const tooltipStyle = computed(() => {
  if (!hover.value) return {};
  const { px, py, padL, padT, w, h } = hover.value;
  const ty = Math.max(padT, Math.min(padT + h - 40, Math.round(py - 18)));
  const flipLeft = px > padL + w - 140;
  const tx = flipLeft
    ? `calc(${Math.round(px)}px - 100% - 10px)`
    : `${Math.min(padL + w - 10, Math.round(px) + 10)}px`;
  return { transform: `translate(${tx}, ${ty}px)` };
});

function stopUnitsWatch() {
  unwatchUnits?.();
  unwatchUnits = null;
  watchedUnitsNode = null;
}

watch(
  [() => state.value.connected, () => state.value.revision, unitsNodeId],
  async ([connected, , ownerId]) => {
    const gen = ++unitsRevGeneration;
    if (!connected || ownerId == null) {
      stopUnitsWatch();
      return;
    }
    if (watchedUnitsNode === ownerId && unwatchUnits) return;
    stopUnitsWatch();
    try {
      const { exports } = await client.request("node", { id: ownerId });
      if (gen !== unitsRevGeneration) return;
      const entry = exports.find(({ name, kind }) => name === "revision" && kind === "param");
      if (!entry) return;
      watchedUnitsNode = ownerId;
      unitsRevision.value = entry.value ?? 0;
      unwatchUnits = client.watch(entry.id, (value) => {
        unitsRevision.value = value ?? 0;
      });
    } catch {
      stopUnitsWatch();
    }
  },
  { immediate: true }
);

function resolveDisplayUnit(baseInfo) {
  if (!baseInfo) return null;
  const units = baseInfo.units ?? [];
  if (!units.length) {
    return { symbol: baseInfo.symbol ?? "", scale: baseInfo.scale ?? 1, offset: baseInfo.offset ?? 0 };
  }
  const targetBase = baseInfo.displayBase;
  const unitObj = units.find((u) => u.symbol === targetBase) ?? units[0];
  const targetPrefix = unitObj.symbol === targetBase ? (baseInfo.displayPrefix ?? "") : "";
  const prefObj = targetPrefix
    ? (baseInfo.prefixes ?? []).find((p) => p.symbol === targetPrefix && unitObj.families?.includes(p.family))
    : null;
  const unitSym = unitObj.display || unitObj.symbol;
  return {
    symbol: prefObj ? `${prefObj.display || prefObj.symbol}${unitSym}` : unitSym,
    scale: prefObj ? unitObj.scale * prefObj.scale : unitObj.scale,
    offset: unitObj.offset ?? 0,
  };
}

watch(
  [selectedChannel, () => state.value.connected, () => state.value.revision, unitsRevision],
  async ([ch, connected]) => {
    const req = ++channelMetaRequest;
    if (!ch || !connected) {
      unitState.value = { nativeY: null, displayY: null, xSymbol: "" };
      resetYScaleAnim();
      updateHoverFromPointer();
      scheduleDraw();
      return;
    }
    try {
      const { exports } = await client.request("node", { id: ch.id });
      if (req !== channelMetaRequest) return;
      const nativeY = exports.find((e) => e.name === "last" && e.kind === "param")?.unit ?? null;
      const displayY = resolveDisplayUnit(nativeY);
      const xSource = exports.find((e) => e.name === "x_source" && e.kind === "param")?.value ?? "";
      const xScale = exports.find((e) => e.name === "x_scale" && e.kind === "param")?.value ?? "time";
      const xSymbol = !xSource && xScale === "time" ? "s" : "";
      unitState.value = { nativeY, displayY, xSymbol };
      resetYScaleAnim();
      updateHoverFromPointer();
      scheduleDraw();
    } catch {
      if (req === channelMetaRequest) {
        unitState.value = { nativeY: null, displayY: null, xSymbol: "" };
        resetYScaleAnim();
      }
    }
  },
  { immediate: true }
);

watch(
  channels,
  (list) => {
    if (!list.length) {
      selectedId.value = "";
      return;
    }
    if (!list.some((c) => c.value === selectedId.value)) {
      selectedId.value = list[0].value;
    }
  },
  { immediate: true }
);

watch(
  selectedChannel,
  (ch) => {
    resetYScaleAnim();
    setPanelTitle(props.panel, ch ? ch.label : "Telemetry Plot");
    updateStreamConfig();
  },
  { immediate: true }
);

watch(themeVersion, () => scheduleDraw());

function streamParams() {
  const ch = selectedChannel.value;
  return { channel: ch ? ch.id : -1, maxPoints };
}

function updateStreamConfig() {
  if (stream) stream.configure(streamParams(), 60);
}

function toDisplayY(v) {
  const { nativeY, displayY } = unitState.value;
  if (!nativeY || !displayY || !Number.isFinite(v)) return v;
  const fromScale = nativeY.scale ?? 1;
  const fromOffset = nativeY.offset ?? 0;
  if (fromScale === displayY.scale && fromOffset === displayY.offset) return v;
  return ((v * fromScale + fromOffset) - displayY.offset) / displayY.scale;
}

function formatNum(v) {
  if (!Number.isFinite(v)) return "—";
  const abs = Math.abs(v);
  if (abs === 0) return "0";
  if (abs >= 1e6 || abs < 1e-3) return v.toExponential(2);
  const fixed = abs >= 100 ? v.toFixed(1) : abs >= 10 ? v.toFixed(2) : v.toFixed(3);
  return fixed.replace(/(\.\d*?[1-9])0+$|\.0+$/, "$1");
}

function formatWithUnit(v, symbol) {
  const num = formatNum(v);
  if (!symbol) return num;
  return TightSuffixUnits.has(symbol) ? `${num}${symbol}` : `${num} ${symbol}`;
}

function niceStep(span, targetTicks) {
  if (!(span > 0) || targetTicks < 1) return 1;
  const raw = span / targetTicks;
  const pow = Math.pow(10, Math.floor(Math.log10(raw)));
  const norm = raw / pow;
  if (norm <= 1.2) return pow;
  if (norm <= 2.2) return 2 * pow;
  if (norm <= 3.5) return 2.5 * pow;
  if (norm <= 7) return 5 * pow;
  return 10 * pow;
}

function niceTicks(min, max, targetTicks) {
  const span = max - min;
  if (!(span > 0)) return [];
  const step = niceStep(span, targetTicks);
  const start = Math.ceil(min / step) * step;
  const ticks = [];
  for (let v = start; v <= max - step * 1e-6; v += step) {
    if (v > min + step * 1e-6) ticks.push(Math.abs(v) < step * 1e-9 ? 0 : Number(v.toPrecision(10)));
  }
  return ticks;
}

function nearestIndex(xs, targetX) {
  let lo = 0;
  let hi = xs.length - 1;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (xs[mid] < targetX) lo = mid + 1;
    else hi = mid;
  }
  if (lo > 0 && Math.abs(xs[lo - 1] - targetX) < Math.abs(xs[lo] - targetX)) return lo - 1;
  return lo;
}

function visibleYTicks(min, max, step) {
  const start = Math.ceil((min - step * 1e-6) / step) * step;
  const ticks = [];
  for (let v = start; v <= max + step * 1e-6; v += step) {
    ticks.push(Math.abs(v) < step * 1e-9 ? 0 : Number(v.toPrecision(10)));
  }
  return ticks;
}

function computeYScale(plotH) {
  let rawYMin = Infinity;
  let rawYMax = -Infinity;
  for (let i = 0; i < pointsY.length; ++i) {
    const y = toDisplayY(pointsY[i]);
    if (y < rawYMin) rawYMin = y;
    if (y > rawYMax) rawYMax = y;
  }
  if (rawYMax === rawYMin) {
    const pad = Math.abs(rawYMin) > 1e-6 ? Math.abs(rawYMin) * 0.1 : 1.0;
    rawYMin -= pad;
    rawYMax += pad;
  }
  const intervals = Math.max(2, Math.min(5, Math.floor(plotH / 40)));
  const step = niceStep(rawYMax - rawYMin, intervals);
  const targetYMin = Math.floor(rawYMin / step) * step;
  let targetYMax = Math.ceil(rawYMax / step) * step;
  if (targetYMax <= targetYMin) targetYMax = targetYMin + step;

  return { targetYMin, targetYMax, step, targetTicks: visibleYTicks(targetYMin, targetYMax, step) };
}

function advanceYScale(targetYMin, targetYMax, now) {
  if (!Number.isFinite(animYMin) || !Number.isFinite(animYMax)) {
    animYMin = targetYMin;
    animYMax = targetYMax;
    lastFrameTime = 0;
    return false;
  }
  const eps = Math.max(1e-9, (targetYMax - targetYMin) * 1e-3);
  if (Math.abs(targetYMin - animYMin) <= eps && Math.abs(targetYMax - animYMax) <= eps) {
    animYMin = targetYMin;
    animYMax = targetYMax;
    lastFrameTime = 0;
    return false;
  }
  const dt = lastFrameTime > 0 ? Math.min(0.05, Math.max(0, (now - lastFrameTime) / 1000)) : 1 / 60;
  lastFrameTime = now;
  const alpha = 1 - Math.exp(-dt / ScaleTauSec);
  animYMin += (targetYMin - animYMin) * alpha;
  animYMax += (targetYMax - animYMax) * alpha;
  if (Math.abs(targetYMin - animYMin) <= eps && Math.abs(targetYMax - animYMax) <= eps) {
    animYMin = targetYMin;
    animYMax = targetYMax;
    lastFrameTime = 0;
    return false;
  }
  return true;
}

function computePlotFrame(width, height, ctx, theme, displayY = null) {
  const padT = 12;
  const padB = 22;
  const padR = 12;
  const marginL = 10;
  const labelGap = 8;
  const h = Math.max(1, height - padT - padB);

  let xMin = pointsX[0];
  let xMax = pointsX[pointsX.length - 1];
  for (let i = 0; i < pointsX.length; ++i) {
    if (pointsX[i] < xMin) xMin = pointsX[i];
    if (pointsX[i] > xMax) xMax = pointsX[i];
  }
  if (xMax === xMin) {
    xMin -= 0.5;
    xMax += 0.5;
  }

  const { targetYMin, targetYMax, step, targetTicks } = computeYScale(h);
  const yMin = displayY?.yMin ?? (Number.isFinite(animYMin) ? animYMin : targetYMin);
  const yMax = displayY?.yMax ?? (Number.isFinite(animYMax) ? animYMax : targetYMax);
  const yTicks = yMin === targetYMin && yMax === targetYMax ? targetTicks : visibleYTicks(yMin, yMax, step);

  let maxLabelWidth = 32;
  if (ctx) {
    ctx.font = `10.5px ${theme.mono}`;
    for (const tick of targetTicks) {
      maxLabelWidth = Math.max(maxLabelWidth, Math.ceil(ctx.measureText(formatWithUnit(tick, yUnitSymbol.value)).width));
    }
  }
  const padL = marginL + maxLabelWidth + labelGap;
  const w = Math.max(1, width - padL - padR);
  return {
    bounds: { width, height, padL, padR, padT, padB, labelGap, w, h },
    range: { xMin, xMax, yMin, yMax, yTicks, targetYMin, targetYMax },
  };
}

function readTheme(wrap) {
  const style = getComputedStyle(wrap);
  const get = (name, fallback) => style.getPropertyValue(name).trim() || fallback;
  return {
    bg: get("--bg", "#1b1b1f"),
    border: get("--border", "rgba(148, 163, 184, 0.16)"),
    secondaryText: get("--text-secondary", "rgba(230, 237, 243, 0.7)"),
    mutedText: get("--text-muted", "rgba(230, 237, 243, 0.45)"),
    accent: get("--accent", "#42b883"),
    mono: get("--font-mono", "monospace"),
  };
}

function drawGridAndLabels(ctx, bounds, range, theme) {
  const { padL, padT, labelGap, w, h } = bounds;
  const { xMin, xMax, yMin, yMax, yTicks } = range;
  const mapX = (x) => padL + ((x - xMin) / (xMax - xMin)) * w;
  const mapY = (y) => padT + h - ((y - yMin) / (yMax - yMin)) * h;

  ctx.font = `10.5px ${theme.mono}`;
  ctx.lineWidth = 1;
  ctx.textAlign = "right";
  ctx.textBaseline = "middle";
  for (const yVal of yTicks) {
    const py = Math.round(mapY(yVal)) + 0.5;
    if (py < padT - 1 || py > padT + h + 1) continue;
    ctx.strokeStyle = theme.border;
    ctx.beginPath();
    ctx.moveTo(padL, py);
    ctx.lineTo(padL + w, py);
    ctx.stroke();

    ctx.fillStyle = theme.secondaryText;
    ctx.fillText(formatWithUnit(yVal, yUnitSymbol.value), padL - labelGap, py);
  }

  const xCount = Math.max(2, Math.min(6, Math.floor(w / 110)));
  ctx.textAlign = "center";
  ctx.textBaseline = "top";
  ctx.fillStyle = theme.mutedText;
  for (const xVal of niceTicks(xMin, xMax, xCount)) {
    const px = mapX(xVal);
    if (px < padL + 24 || px > padL + w - 24) continue;
    ctx.fillText(formatWithUnit(xVal, xUnitSymbol.value), px, padT + h + 6);
  }
}

function drawSeries(ctx, bounds, range, theme) {
  const { padL, padT, w, h } = bounds;
  const { xMin, xMax, yMin, yMax } = range;
  const mapX = (x) => padL + ((x - xMin) / (xMax - xMin)) * w;
  const mapY = (y) => padT + h - ((y - yMin) / (yMax - yMin)) * h;

  ctx.save();
  ctx.beginPath();
  ctx.rect(padL, padT - 1, w, h + 2);
  ctx.clip();

  ctx.beginPath();
  for (let i = 0; i < pointsX.length; ++i) {
    const px = mapX(pointsX[i]);
    const py = mapY(toDisplayY(pointsY[i]));
    if (i === 0) ctx.moveTo(px, py);
    else ctx.lineTo(px, py);
  }
  ctx.strokeStyle = theme.accent;
  ctx.lineWidth = 1.25;
  ctx.lineJoin = "round";
  ctx.lineCap = "butt";
  ctx.stroke();

  if (pointsX.length >= 2) {
    ctx.lineTo(mapX(pointsX[pointsX.length - 1]), padT + h);
    ctx.lineTo(mapX(pointsX[0]), padT + h);
    ctx.closePath();
    ctx.fillStyle = theme.accent;
    ctx.globalAlpha = 0.11;
    ctx.fill();
  }
  ctx.restore();
}

function drawHover(ctx, bounds, range, theme) {
  if (!hover.value) return;
  const { padL, padT, w, h } = bounds;
  const { xMin, xMax, yMin, yMax } = range;
  const px = padL + ((hover.value.x - xMin) / (xMax - xMin)) * w;
  const py = padT + h - ((hover.value.y - yMin) / (yMax - yMin)) * h;

  ctx.save();
  ctx.strokeStyle = theme.mutedText;
  ctx.globalAlpha = 0.45;
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.moveTo(Math.round(px) + 0.5, padT);
  ctx.lineTo(Math.round(px) + 0.5, padT + h);
  ctx.stroke();
  ctx.restore();

  ctx.fillStyle = theme.accent;
  ctx.strokeStyle = theme.bg;
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.arc(px, py, 2.5, 0, Math.PI * 2);
  ctx.fill();
  ctx.stroke();
}

function draw(now = performance.now()) {
  const canvas = canvasRef.value;
  const wrap = wrapRef.value;
  if (!canvas || !wrap) return;

  const rect = wrap.getBoundingClientRect();
  const width = Math.max(1, Math.floor(rect.width));
  const height = Math.max(1, Math.floor(rect.height));
  const dpr = window.devicePixelRatio || 1;
  if (canvas.width !== Math.floor(width * dpr) || canvas.height !== Math.floor(height * dpr)) {
    canvas.width = Math.floor(width * dpr);
    canvas.height = Math.floor(height * dpr);
  }

  const ctx = canvas.getContext("2d");
  if (!ctx) return;
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, width, height);

  if (pointsX.length === 0) return;

  const theme = readTheme(wrap);
  const initial = computePlotFrame(width, height, ctx, theme);
  const animating = advanceYScale(initial.range.targetYMin, initial.range.targetYMax, now);
  const { bounds, range } = computePlotFrame(width, height, ctx, theme, { yMin: animYMin, yMax: animYMax });
  if (animating && pointer) updateHoverFromPointer();
  drawGridAndLabels(ctx, bounds, range, theme);
  drawSeries(ctx, bounds, range, theme);
  drawHover(ctx, bounds, range, theme);
  if (animating) scheduleDraw();
}

function scheduleDraw() {
  if (rafId) return;
  rafId = requestAnimationFrame((ts) => {
    rafId = 0;
    draw(ts);
  });
}

function updateHoverFromPointer() {
  const wrap = wrapRef.value;
  const canvas = canvasRef.value;
  if (!wrap || !pointer || pointsX.length === 0) {
    hover.value = null;
    return;
  }
  const rect = wrap.getBoundingClientRect();
  const width = Math.max(1, Math.floor(rect.width));
  const height = Math.max(1, Math.floor(rect.height));
  const theme = readTheme(wrap);
  const { bounds, range } = computePlotFrame(width, height, canvas?.getContext("2d") ?? null, theme);
  if (pointer.mx < bounds.padL || pointer.mx > bounds.padL + bounds.w) {
    hover.value = null;
    return;
  }
  const { xMin, xMax, yMin, yMax } = range;
  const targetX = xMin + ((pointer.mx - bounds.padL) / bounds.w) * (xMax - xMin);
  const idx = nearestIndex(pointsX, targetX);
  const x = pointsX[idx];
  const y = toDisplayY(pointsY[idx]);
  const px = bounds.padL + ((x - xMin) / (xMax - xMin)) * bounds.w;
  const py = bounds.padT + bounds.h - ((y - yMin) / (yMax - yMin)) * bounds.h;
  hover.value = { x, y, px, py, padL: bounds.padL, padT: bounds.padT, w: bounds.w, h: bounds.h };
}

function onBinaryFrame(view) {
  if (view.byteLength < HeaderBytes) return;
  const count = view.getUint32(0, true);
  const expected = HeaderBytes + count * 16;
  if (count === 0 || view.byteLength < expected) {
    pointsX = new Float64Array(0);
    pointsY = new Float64Array(0);
    sampleCount.value = 0;
    hover.value = null;
    resetYScaleAnim();
    scheduleDraw();
    return;
  }

  const nextX = new Float64Array(count);
  const nextY = new Float64Array(count);
  const yOffset = HeaderBytes + count * 8;
  for (let i = 0; i < count; ++i) {
    nextX[i] = view.getFloat64(HeaderBytes + i * 8, true);
    nextY[i] = view.getFloat64(yOffset + i * 8, true);
  }
  pointsX = nextX;
  pointsY = nextY;
  sampleCount.value = count;
  updateHoverFromPointer();
  scheduleDraw();
}

function onPointerMove(event) {
  const wrap = wrapRef.value;
  if (!wrap) return;
  const rect = wrap.getBoundingClientRect();
  pointer = { mx: event.clientX - rect.left, my: event.clientY - rect.top };
  updateHoverFromPointer();
  scheduleDraw();
}

function onPointerLeave() {
  pointer = null;
  if (!hover.value) return;
  hover.value = null;
  scheduleDraw();
}

onMounted(() => {
  stream = client.dataStream({
    panel: props.panel,
    source: StreamSource,
    params: streamParams(),
    hz: 60,
    onData: onBinaryFrame,
  });
  if (wrapRef.value) {
    resizeObserver = new ResizeObserver((entries) => {
      const width = entries[0]?.contentRect?.width ?? 400;
      const next = Math.max(128, Math.min(4096, Math.round(width * 2)));
      if (Math.abs(next - maxPoints) >= 64) {
        maxPoints = next;
        updateStreamConfig();
      }
      updateHoverFromPointer();
      scheduleDraw();
    });
    resizeObserver.observe(wrapRef.value);
  }
  scheduleDraw();
});

onBeforeUnmount(() => {
  if (rafId) cancelAnimationFrame(rafId);
  ++unitsRevGeneration;
  ++channelMetaRequest;
  stopUnitsWatch();
  resizeObserver?.disconnect();
  stream?.close();
  stream = null;
});
</script>

<template>
  <div
    ref="wrapRef"
    class="telemetry-plot"
    @pointermove="onPointerMove"
    @pointerleave="onPointerLeave"
  >
    <canvas ref="canvasRef" class="telemetry-canvas" />
    <div v-if="emptyMessage" class="wgui-panel-empty">{{ emptyMessage }}</div>
    <div v-if="hover" class="telemetry-tooltip" :style="tooltipStyle">
      <span class="telemetry-tooltip-y">{{ formatWithUnit(hover.y, yUnitSymbol) }}</span>
      <span class="telemetry-tooltip-x">{{ formatWithUnit(hover.x, xUnitSymbol) }}</span>
    </div>
  </div>
</template>
