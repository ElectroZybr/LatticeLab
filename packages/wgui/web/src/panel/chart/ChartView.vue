<script setup lang="ts">
import uPlot from "uplot";
import "./uplot.css";
import { computed, onBeforeUnmount, onMounted, ref, shallowRef, watch } from "vue";
import { useCssTheme, type CssReader } from "../css.ts";
import { formatWithUnit, withAlpha, type ChartData, type ChartSeriesSpec } from "./format.ts";

interface ChartTheme {
  bg: string;
  border: string;
  secondaryText: string;
  mutedText: string;
  accent: string;
  mono: string;
}

interface ChartHover {
  x: number;
  y: number;
  left: number;
  top: number;
  flipLeft: boolean;
}

const props = defineProps<{
  data: ChartData;
  series?: ChartSeriesSpec[];
  xUnit?: string;
  yUnit?: string;
  emptyText?: string;
}>();

const emit = defineEmits<{ resize: [width: number, height: number] }>();

const wrapRef = ref<HTMLElement | null>(null);
const hostRef = ref<HTMLElement | null>(null);
const hover = shallowRef<ChartHover | null>(null);
const size = ref({ width: 0, height: 0 });

let plot: uPlot | null = null;
let observer: ResizeObserver | null = null;

function readChartTheme(css: CssReader): ChartTheme {
  return {
    bg: css.color(css.variable("--bg")) || "rgb(27, 27, 31)",
    border: css.color(css.variable("--border")) || "rgba(148, 163, 184, 0.16)",
    secondaryText: css.color(css.variable("--text-secondary")) || "rgba(230, 237, 243, 0.7)",
    mutedText: css.color(css.variable("--text-muted")) || "rgba(230, 237, 243, 0.45)",
    accent: css.color(css.variable("--accent")) || "rgb(66, 184, 131)",
    mono: css.variable("--font-mono") || "monospace",
  };
}

const theme = useCssTheme(wrapRef, readChartTheme);
const hasSamples = computed(() => (props.data[0]?.length ?? 0) > 0);

const tooltipStyle = computed(() => {
  const tip = hover.value;
  if (!tip) return {};
  const tx = tip.flipLeft ? `calc(${tip.left}px - 100% - 10px)` : `${tip.left + 10}px`;
  return { transform: `translate(${tx}, ${tip.top}px)` };
});

function alignedData(): uPlot.AlignedData {
  if (!hasSamples.value) return [[0], [null]];
  return props.data as unknown as uPlot.AlignedData;
}

function buildOptions(t: ChartTheme, width: number, height: number): uPlot.Options {
  const count = Math.max(1, props.data.length - 1);
  const specs = props.series ?? [];
  const ySeries: uPlot.Series[] = Array.from({ length: count }, (_, i) => {
    const spec = specs[i];
    const stroke = spec?.color || t.accent;
    return {
      label: spec?.label ?? "",
      stroke,
      width: 1.25,
      fill: spec?.fill === false ? undefined : withAlpha(stroke, 0.11),
      points: { show: false },
    };
  });

  const font = `10.5px ${t.mono}`;
  return {
    width,
    height,
    padding: [12, 12, 0, 8],
    legend: { show: false },
    cursor: {
      drag: { x: false, y: false },
      points: { size: 5, fill: t.accent, stroke: t.bg, width: 1 },
    },
    scales: {
      x: {
        time: false,
        range: (_u, min, max) => (min === max ? [min - 0.5, max + 0.5] : [min, max]),
      },
      y: {
        auto: true,
        range: (_u, min, max) => {
          if (!Number.isFinite(min) || !Number.isFinite(max)) return [0, 1];
          if (min === max) {
            const pad = Math.abs(min) > 1e-6 ? Math.abs(min) * 0.1 : 1;
            return [min - pad, max + pad];
          }
          return [min, max];
        },
      },
    },
    axes: [
      {
        stroke: t.mutedText,
        font,
        size: 24,
        gap: 6,
        grid: { show: false },
        ticks: { show: false },
        values: (_u, splits) => splits.map((v) => formatWithUnit(v, props.xUnit)),
      },
      {
        stroke: t.secondaryText,
        font,
        size: (_u, values) => {
          const longest = (values ?? []).reduce((max, s) => Math.max(max, s ? s.length : 0), 4);
          return Math.max(46, Math.min(110, longest * 7 + 16));
        },
        gap: 8,
        grid: { stroke: t.border, width: 1 },
        ticks: { show: false },
        values: (_u, splits) => splits.map((v) => formatWithUnit(v, props.yUnit)),
      },
    ],
    series: [{}, ...ySeries],
    hooks: {
      setCursor: [(u) => {
        const idx = u.cursor.idx;
        if (idx == null || !hasSamples.value) { hover.value = null; return; }
        const x = u.data[0]?.[idx];
        const y = u.data[1]?.[idx];
        if (typeof x !== "number" || typeof y !== "number" || !Number.isFinite(x) || !Number.isFinite(y)) {
          hover.value = null;
          return;
        }
        const padL = u.bbox.left / devicePixelRatio;
        const padT = u.bbox.top / devicePixelRatio;
        const w = u.bbox.width / devicePixelRatio;
        const h = u.bbox.height / devicePixelRatio;
        const px = padL + u.valToPos(x, "x");
        const py = padT + u.valToPos(y, "y");
        hover.value = {
          x,
          y,
          left: Math.round(px),
          top: Math.max(padT, Math.min(padT + h - 40, Math.round(py - 18))),
          flipLeft: px > padL + w - 140,
        };
      }],
    },
  };
}

function rebuild(): void {
  plot?.destroy();
  plot = null;
  hover.value = null;
  const host = hostRef.value;
  const t = theme.value;
  const { width, height } = size.value;
  if (!host || !t || width < 16 || height < 16) return;
  plot = new uPlot(buildOptions(t, width, height), alignedData(), host);
}

watch(() => props.data, () => {
  if (!plot) { rebuild(); return; }
  if (!hasSamples.value) hover.value = null;
  plot.setData(alignedData(), true);
});

watch([theme, () => props.xUnit, () => props.yUnit, () => props.series], rebuild);

onMounted(() => {
  const wrap = wrapRef.value;
  if (!wrap) return;
  const measure = (width: number, height: number): void => {
    const w = Math.floor(width);
    const h = Math.floor(height);
    if (w === size.value.width && h === size.value.height) return;
    size.value = { width: w, height: h };
    if (w >= 16 && h >= 16) {
      emit("resize", w, h);
      if (plot) plot.setSize({ width: w, height: h });
      else rebuild();
    }
  };
  const rect = wrap.getBoundingClientRect();
  measure(rect.width, rect.height);
  observer = new ResizeObserver((entries) => {
    const box = entries.at(-1)?.contentRect;
    if (box) measure(box.width, box.height);
  });
  observer.observe(wrap);
});

onBeforeUnmount(() => {
  observer?.disconnect();
  observer = null;
  plot?.destroy();
  plot = null;
});
</script>

<template>
  <div ref="wrapRef" class="wgui-chart">
    <div ref="hostRef" class="wgui-chart-host" :class="{ empty: !hasSamples }" />
    <div v-if="!hasSamples && emptyText" class="wgui-panel-empty">{{ emptyText }}</div>
    <div v-if="hover" class="wgui-chart-tooltip" :style="tooltipStyle">
      <span class="wgui-chart-tooltip-y">{{ formatWithUnit(hover.y, yUnit) }}</span>
      <span class="wgui-chart-tooltip-x">{{ formatWithUnit(hover.x, xUnit) }}</span>
    </div>
  </div>
</template>
