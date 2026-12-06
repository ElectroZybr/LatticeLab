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
import { client, Icon, Select, setPanelTitle, themeVersion, useClient } from "wgui";

const StreamSource = "Telemetry-wgui::PlotStream";
const HeaderBytes = 64;

const props = defineProps({ panel: { type: String, required: true } });
const state = useClient();

const canvasRef = ref(null);
const wrapRef = ref(null);
const selectedId = ref("");
const paused = ref(false);
const adding = ref(false);
const newName = ref("tick_ms");
const newSource = ref("/Wgui/bridge/tick_ms");
const newMode = ref("periodic");
const addError = ref("");

const stats = ref({
  connected: false,
  count: 0,
  last: 0,
  min: 0,
  max: 0,
  avg: 0,
  rate: 0,
  dropped: 0,
});
const hover = ref(null);

let pointsX = new Float64Array(0);
let pointsY = new Float64Array(0);
let stream = null;
let resizeObserver = null;
let maxPoints = 512;
let rafId = 0;

const telemetryNode = computed(() =>
  state.value.nodes.find((n) => n.type === "Telemetry")
);

const channels = computed(() => {
  const root = telemetryNode.value;
  if (!root) return [];
  return state.value.nodes
    .filter((n) => n.parent === root.id && n.type === "Channel")
    .map((n) => ({ id: n.id, value: String(n.id), label: n.name || `#${n.id}` }));
});

const selectedChannel = computed(() =>
  channels.value.find((c) => c.value === selectedId.value) ?? null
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
    setPanelTitle(props.panel, ch ? `Plot: ${ch.label}` : "Telemetry Plot");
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

function formatNum(v) {
  if (!Number.isFinite(v)) return "—";
  const abs = Math.abs(v);
  if (abs === 0) return "0";
  if (abs >= 1e6 || abs < 1e-3) return v.toExponential(2);
  if (abs >= 100) return v.toFixed(1);
  if (abs >= 10) return v.toFixed(2);
  return v.toFixed(3);
}

function onBinaryFrame(view) {
  if (paused.value || view.byteLength < HeaderBytes) return;
  const count = view.getUint32(0, true);
  const flags = view.getUint32(4, true);
  const totalCount = Number(view.getBigUint64(8, true));
  const last = view.getFloat64(16, true);
  const min = view.getFloat64(24, true);
  const max = view.getFloat64(32, true);
  const avg = view.getFloat64(40, true);
  const rate = view.getFloat64(48, true);
  const dropped = Number(view.getBigUint64(56, true));

  stats.value = {
    connected: (flags & 1) !== 0,
    count: totalCount,
    last,
    min,
    max,
    avg,
    rate,
    dropped,
  };

  const expected = HeaderBytes + count * 16;
  if (count === 0 || view.byteLength < expected) {
    pointsX = new Float64Array(0);
    pointsY = new Float64Array(0);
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
  scheduleDraw();
}

function scheduleDraw() {
  if (rafId) return;
  rafId = requestAnimationFrame(() => {
    rafId = 0;
    draw();
  });
}

function cssVar(style, name, fallback) {
  return style.getPropertyValue(name).trim() || fallback;
}

function plotBounds(width, height) {
  const padL = 56;
  const padR = 12;
  const padT = 10;
  const padB = 24;
  return { padL, padR, padT, padB, w: Math.max(1, width - padL - padR), h: Math.max(1, height - padT - padB) };
}

function dataRange() {
  const n = pointsX.length;
  let xMin = pointsX[0];
  let xMax = pointsX[n - 1];
  let yMin = Infinity;
  let yMax = -Infinity;
  for (let i = 0; i < n; ++i) {
    const x = pointsX[i];
    const y = pointsY[i];
    if (x < xMin) xMin = x;
    if (x > xMax) xMax = x;
    if (y < yMin) yMin = y;
    if (y > yMax) yMax = y;
  }
  if (xMax === xMin) {
    xMin -= 0.5;
    xMax += 0.5;
  }
  if (yMax === yMin) {
    const pad = Math.abs(yMin) > 1e-6 ? Math.abs(yMin) * 0.1 : 1.0;
    yMin -= pad;
    yMax += pad;
  } else {
    const pad = (yMax - yMin) * 0.06;
    yMin -= pad;
    yMax += pad;
  }
  return { xMin, xMax, yMin, yMax };
}

function draw() {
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

  const style = getComputedStyle(wrap);
  const textColor = cssVar(style, "--text", "#d8dee9");
  const accent = cssVar(style, "--accent", "#4ade80");
  const muted = "rgba(148, 163, 184, 0.22)";

  ctx.clearRect(0, 0, width, height);
  const { padL, padT, w, h } = plotBounds(width, height);

  if (pointsX.length === 0) {
    ctx.fillStyle = textColor;
    ctx.globalAlpha = 0.55;
    ctx.font = "12px sans-serif";
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    const msg = selectedChannel.value ? "Waiting for samples..." : "No telemetry channels yet";
    ctx.fillText(msg, width / 2, height / 2);
    ctx.globalAlpha = 1;
    return;
  }

  const { xMin, xMax, yMin, yMax } = dataRange();
  const mapX = (x) => padL + ((x - xMin) / (xMax - xMin)) * w;
  const mapY = (y) => padT + h - ((y - yMin) / (yMax - yMin)) * h;

  // Grid & axes
  ctx.strokeStyle = muted;
  ctx.lineWidth = 1;
  ctx.font = "10px monospace";
  ctx.fillStyle = textColor;

  const yTicks = 4;
  ctx.textAlign = "right";
  ctx.textBaseline = "middle";
  for (let i = 0; i <= yTicks; ++i) {
    const frac = i / yTicks;
    const yVal = yMin + frac * (yMax - yMin);
    const py = Math.round(padT + h - frac * h) + 0.5;
    ctx.beginPath();
    ctx.moveTo(padL, py);
    ctx.lineTo(padL + w, py);
    ctx.stroke();
    ctx.globalAlpha = 0.7;
    ctx.fillText(formatNum(yVal), padL - 6, py);
    ctx.globalAlpha = 1;
  }

  const xTicks = Math.max(2, Math.min(6, Math.floor(w / 90)));
  ctx.textAlign = "center";
  ctx.textBaseline = "top";
  for (let i = 0; i <= xTicks; ++i) {
    const frac = i / xTicks;
    const xVal = xMin + frac * (xMax - xMin);
    const px = Math.round(padL + frac * w) + 0.5;
    ctx.beginPath();
    ctx.moveTo(px, padT);
    ctx.lineTo(px, padT + h);
    ctx.stroke();
    ctx.globalAlpha = 0.7;
    ctx.fillText(formatNum(xVal), px, padT + h + 5);
    ctx.globalAlpha = 1;
  }

  // Curve + subtle fill
  ctx.save();
  ctx.beginPath();
  ctx.rect(padL, padT, w, h);
  ctx.clip();

  ctx.beginPath();
  for (let i = 0; i < pointsX.length; ++i) {
    const px = mapX(pointsX[i]);
    const py = mapY(pointsY[i]);
    if (i === 0) ctx.moveTo(px, py);
    else ctx.lineTo(px, py);
  }
  ctx.strokeStyle = accent;
  ctx.lineWidth = 1.6;
  ctx.lineJoin = "round";
  ctx.stroke();

  if (pointsX.length >= 2) {
    ctx.lineTo(mapX(pointsX[pointsX.length - 1]), padT + h);
    ctx.lineTo(mapX(pointsX[0]), padT + h);
    ctx.closePath();
    ctx.fillStyle = accent;
    ctx.globalAlpha = 0.1;
    ctx.fill();
    ctx.globalAlpha = 1;
  }

  // Hover crosshair
  if (hover.value) {
    const { x, y } = hover.value;
    const px = mapX(x);
    const py = mapY(y);
    ctx.strokeStyle = textColor;
    ctx.globalAlpha = 0.35;
    ctx.setLineDash([3, 3]);
    ctx.beginPath();
    ctx.moveTo(px, padT);
    ctx.lineTo(px, padT + h);
    ctx.moveTo(padL, py);
    ctx.lineTo(padL + w, py);
    ctx.stroke();
    ctx.setLineDash([]);
    ctx.globalAlpha = 1;

    ctx.fillStyle = accent;
    ctx.beginPath();
    ctx.arc(px, py, 3.5, 0, Math.PI * 2);
    ctx.fill();
  }
  ctx.restore();
}

function onPointerMove(event) {
  const wrap = wrapRef.value;
  if (!wrap || pointsX.length === 0) {
    hover.value = null;
    return;
  }
  const rect = wrap.getBoundingClientRect();
  const mx = event.clientX - rect.left;
  const { padL, w } = plotBounds(rect.width, rect.height);
  if (mx < padL || mx > padL + w) {
    hover.value = null;
    scheduleDraw();
    return;
  }
  const { xMin, xMax } = dataRange();
  const targetX = xMin + ((mx - padL) / w) * (xMax - xMin);
  let best = 0;
  let bestDist = Infinity;
  for (let i = 0; i < pointsX.length; ++i) {
    const d = Math.abs(pointsX[i] - targetX);
    if (d < bestDist) {
      bestDist = d;
      best = i;
    }
  }
  hover.value = { x: pointsX[best], y: pointsY[best] };
  scheduleDraw();
}

function onPointerLeave() {
  if (!hover.value) return;
  hover.value = null;
  scheduleDraw();
}

async function clearChannel() {
  const ch = selectedChannel.value;
  if (!ch) return;
  const node = await client.request("node", { id: ch.id }).catch(() => null);
  const act = node?.exports.find((e) => e.kind === "action" && e.name === "clear");
  if (act) await client.request("call", { id: act.id, args: [] }).catch(() => {});
}

async function createChannel() {
  addError.value = "";
  const root = telemetryNode.value;
  if (!root) {
    addError.value = "Telemetry package is not running";
    return;
  }
  const name = newName.value.trim();
  const source = newSource.value.trim();
  if (!name || !source) {
    addError.value = "Name and source are required";
    return;
  }
  try {
    const node = await client.request("node", { id: root.id });
    const act = node.exports.find((e) => e.kind === "action" && e.name === "add");
    if (!act) throw new Error("Telemetry/add action not found");
    const reply = await client.request("call", { id: act.id, args: [name, source, newMode.value] });
    const createdId = reply?.output?.[0];
    if (createdId !== undefined) selectedId.value = String(createdId);
    adding.value = false;
  } catch (err) {
    addError.value = err?.message || String(err);
  }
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
      scheduleDraw();
    });
    resizeObserver.observe(wrapRef.value);
  }
  scheduleDraw();
});

onBeforeUnmount(() => {
  if (rafId) cancelAnimationFrame(rafId);
  resizeObserver?.disconnect();
  stream?.close();
  stream = null;
});
</script>

<template>
  <div class="telemetry-plot">
    <div class="wgui-panel-toolbar telemetry-toolbar">
      <span class="telemetry-dot" :class="{ ok: stats.connected }" :title="stats.connected ? 'Connected' : 'Waiting'" />
      <Select
        v-model="selectedId"
        class="telemetry-select"
        :options="channels"
        placeholder="Select channel"
        aria-label="Telemetry channel"
      />
      <button class="wgui-icon-btn" type="button" :title="adding ? 'Cancel' : 'Add channel'" @click="adding = !adding">
        <Icon :name="adding ? 'x' : 'plus'" :size="14" />
      </button>
      <button class="wgui-icon-btn" type="button" :title="paused ? 'Resume' : 'Pause'" @click="paused = !paused">
        <Icon :name="paused ? 'play' : 'pause'" :size="14" />
      </button>
      <button class="wgui-icon-btn" type="button" title="Clear series" :disabled="!selectedChannel" @click="clearChannel">
        <Icon name="trash-2" :size="14" />
      </button>
    </div>

    <form v-if="adding" class="telemetry-add" @submit.prevent="createChannel">
      <input v-model="newName" type="text" placeholder="name (e.g. fps)" />
      <input v-model="newSource" type="text" placeholder="/Wgui/bridge/tick_ms" />
      <select v-model="newMode">
        <option value="periodic">periodic</option>
        <option value="on_change">on_change</option>
        <option value="step">step</option>
      </select>
      <button class="wgui-ghost-btn" type="submit">Add</button>
      <span v-if="addError" class="error">{{ addError }}</span>
    </form>

    <div class="telemetry-stats">
      <span>last <b>{{ formatNum(stats.last) }}</b></span>
      <span>min <b>{{ formatNum(stats.min) }}</b></span>
      <span>max <b>{{ formatNum(stats.max) }}</b></span>
      <span>avg <b>{{ formatNum(stats.avg) }}</b></span>
      <span>rate <b>{{ formatNum(stats.rate) }}</b></span>
      <span>n <b>{{ stats.count }}</b></span>
      <span v-if="stats.dropped > 0" class="telemetry-dropped">dropped <b>{{ stats.dropped }}</b></span>
      <span v-if="hover" class="telemetry-hover">({{ formatNum(hover.x) }}, {{ formatNum(hover.y) }})</span>
    </div>

    <div
      ref="wrapRef"
      class="telemetry-canvas-wrap"
      @pointermove="onPointerMove"
      @pointerleave="onPointerLeave"
    >
      <canvas ref="canvasRef" class="telemetry-canvas" />
    </div>
  </div>
</template>
