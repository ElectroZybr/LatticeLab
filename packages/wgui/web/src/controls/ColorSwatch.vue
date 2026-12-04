<script>
// Colors picked lately, shared by every picker of the page; kept in this browser only.
import { reactive } from "vue";
const RecentKey = "wgui.recentColors";
const recent = reactive(
  (() => {
    try {
      return JSON.parse(localStorage.getItem(RecentKey)) ?? [];
    } catch {
      return [];
    }
  })(),
);
function remember(hex) {
  const at = recent.indexOf(hex);
  if (at >= 0) recent.splice(at, 1);
  recent.unshift(hex);
  recent.splice(10);
  try {
    localStorage.setItem(RecentKey, JSON.stringify(recent));
  } catch {}
}
</script>

<script setup>
import { computed, onBeforeUnmount, ref } from "vue";
import ColorNumber from "./ColorNumber.vue";
import FloatingPanel from "./FloatingPanel.vue";
import { pickFromScreen, pixelAt, screenPicker, windowPicker } from "./eyedropper.js";
import { hexColor, hexToHsv, hsvToHex } from "./format.js";
import { useLocale } from "../locale.js";

const { t } = useLocale("wgui", "controls");

// A swatch of a color; a click opens a picker beside it, kept inside its window (the native one of Chromium opens
// past the window's edge): saturation and brightness, hue, was and is, HSB, RGB and hex, the eyedropper, the palette
// and recent colors. Moves commit at most once per frame, or on close if live updates are disabled.
const props = defineProps({ color: String, colors: { type: Array, default: () => [] }, live: { type: Boolean, default: true } });
const emit = defineEmits(["open", "pick", "cancel", "close"]);

const swatch = ref(null);
const open = ref(false);
const hsv = ref({ h: 0, s: 0, v: 0 });
const initial = ref("#000000");
const hexDraft = ref(null);
const palette = ref([]);
const sampling = ref(null); // the eyedropper over the window: { x, y, color } under the cursor

const hex = computed(() => hsvToHex(hsv.value));
const rgb = computed(() => [1, 3, 5].map((at) => parseInt(hex.value.slice(at, at + 2), 16)));

let pending = null;
let lastPicked = null;

function publish() {
  pending = null;
  if (hex.value === (lastPicked ?? initial.value)) return;
  lastPicked = hex.value;
  emit("pick", lastPicked);
}

function pick(next) {
  hsv.value = next;
  if (props.live && pending === null) pending = requestAnimationFrame(publish);
}
// A color from outside the square: gray keeps the hue it had, black the saturation too.
function pickHex(next) {
  const found = hexColor(next);
  if (!found) return;
  const to = hexToHsv(found);
  pick({ h: to.s && to.v ? to.h : hsv.value.h, s: to.v ? to.s : hsv.value.s, v: to.v });
}
function pickRgb(index, value) {
  const channels = [...rgb.value];
  channels[index] = value;
  pickHex(`#${channels.map((channel) => channel.toString(16).padStart(2, "0")).join("")}`);
}

function editHex(event) {
  hexDraft.value = event.target.value;
  const color = hexDraft.value.trim().replace(/^(?!#)/, "#");
  if (/^#[0-9a-f]{6}$/i.test(color)) pickHex(color);
}

const view = () => swatch.value?.ownerDocument.defaultView;
function dismiss(reason) {
  if (reason === "escape" && sampling.value) {
    sampling.value = null;
    return;
  }
  close(reason !== "escape");
  if (reason !== "outside") swatch.value?.focus({ preventScroll: true });
}

function toggle() {
  if (open.value) return close();
  initial.value = props.color;
  hsv.value = hexToHsv(props.color);
  lastPicked = null;
  hexDraft.value = null;
  palette.value = props.colors;
  open.value = true;
  emit("open");
}

// Closes keeping the color, or (`keep` false) going back to the one it opened with.
function close(keep = true) {
  const wasOpen = open.value;
  if (wasOpen) {
    if (pending !== null) cancelAnimationFrame(pending);
    pending = null;
    if (keep) {
      publish();
      if (hex.value !== initial.value) remember(hex.value);
    } else if (lastPicked !== null) emit("cancel");
  }
  open.value = false;
  sampling.value = null;
  if (wasOpen) emit("close");
}
onBeforeUnmount(() => close());

// Saturation across, brightness up the square; hue down the strip. The pointer is held while dragging.
function drag(event, at) {
  const area = event.currentTarget;
  const box = area.getBoundingClientRect();
  const { pointerId } = event;
  const move = (e) => {
    if (e.pointerId !== pointerId) return;
    const clamp = (x) => Math.max(0, Math.min(1, x));
    pick(at(clamp((e.clientX - box.left) / box.width), clamp((e.clientY - box.top) / box.height)));
  };
  area.setPointerCapture(event.pointerId);
  area.onpointermove = move;
  area.onlostpointercapture = (e) => {
    if (e.pointerId !== pointerId) return;
    area.onpointermove = area.onlostpointercapture = null;
  };
  move(event);
}
const dragSv = (event) => drag(event, (x, y) => ({ ...hsv.value, s: x, v: 1 - y }));
const dragHue = (event) => drag(event, (_, y) => ({ ...hsv.value, h: y * 360 }));

async function eyedropper() {
  if (screenPicker()) {
    const found = await pickFromScreen(view());
    if (found) pickHex(found);
  } else sampling.value = { x: -100, y: -100, color: hex.value };
}
// Over the window: the color under the cursor follows it, one request at a time; a click takes it.
let asking = false;
async function sample(event) {
  const at = { x: event.clientX, y: event.clientY };
  sampling.value = { ...sampling.value, ...at };
  if (asking) return;
  asking = true;
  const color = await pixelAt(at.x, at.y);
  asking = false;
  if (color && sampling.value) sampling.value = { ...sampling.value, color };
}
async function take(event) {
  const color = await pixelAt(event.clientX, event.clientY);
  sampling.value = null;
  if (color) pickHex(color);
}
</script>

<template>
  <button ref="swatch" class="swatch" :style="{ background: open ? hex : color }" :title="open ? hex : color"
    aria-haspopup="dialog" :aria-expanded="open" @click="toggle" />
  <FloatingPanel v-if="open" :anchor="swatch" :title="t('color.palette', null, 'Palette')" position-key="palette" class="picker" :class="{ sampling }"
    @dismiss="dismiss" @keydown.enter.self.prevent="dismiss('close')">
      <div class="sv" :style="{ backgroundColor: `hsl(${hsv.h} 100% 50%)` }" @pointerdown="dragSv">
        <span class="knob" :style="{ left: `${hsv.s * 100}%`, top: `${(1 - hsv.v) * 100}%`, background: hex }" />
      </div>
      <div class="hue" @pointerdown="dragHue">
        <span class="mark" :style="{ top: `${(hsv.h / 360) * 100}%` }" />
      </div>
      <div class="side">
        <div class="compare">
          <span :style="{ background: hex }" :title="t('color.new', null, 'New')" />
          <span :style="{ background: initial }" :title="t('color.revert', null, 'Previous — click to revert')" @click="pickHex(initial)" />
        </div>
        <div class="channels">
          <ColorNumber label="H" :value="hsv.h" :max="360" @change="pick({ ...hsv, h: $event })" />
          <ColorNumber label="R" :value="rgb[0]" :max="255" @change="pickRgb(0, $event)" />
          <ColorNumber label="S" :value="hsv.s * 100" :max="100" @change="pick({ ...hsv, s: $event / 100 })" />
          <ColorNumber label="G" :value="rgb[1]" :max="255" @change="pickRgb(1, $event)" />
          <ColorNumber label="B" :value="hsv.v * 100" :max="100" @change="pick({ ...hsv, v: $event / 100 })" />
          <ColorNumber label="B" :value="rgb[2]" :max="255" @change="pickRgb(2, $event)" />
        </div>
        <div class="hex">
          <input
            type="text"
            :value="hexDraft ?? hex"
            spellcheck="false"
            @input="editHex"
            @blur="hexDraft = null"
            @keydown.enter="$event.target.blur()"
          />
          <button
            v-if="screenPicker() || windowPicker()"
            class="dropper"
            :title="screenPicker() ? t('color.eyedropper', null, 'Eyedropper') : t('color.eyedropper_app', null, 'Eyedropper: app windows')"
            @click="eyedropper"
          >
            <svg viewBox="0 0 16 16" width="14" height="14" fill="none" stroke="currentColor" stroke-width="1.4">
              <path d="M10.5 2.5l3 3-1.6 1.6-3-3zM9.3 4.7l2 2-6.3 6.3H3v-2z" stroke-linejoin="round" />
            </svg>
          </button>
        </div>
      </div>
      <div v-if="palette.length" class="swatches" :title="t('color.palette', null, 'Palette')">
        <button v-for="color in palette" :key="color" :style="{ background: color }" :title="color" @click="pickHex(color)" />
      </div>
      <div v-if="recent.length" class="swatches" :title="t('color.recent', null, 'Recent')">
        <button v-for="color in recent" :key="color" :style="{ background: color }" :title="color" @click="pickHex(color)" />
      </div>
      <div v-if="sampling" class="eyedropper" @pointermove="sample" @pointerdown.stop="take">
        <span class="loupe" :style="{ left: `${sampling.x + 14}px`, top: `${sampling.y + 14}px`, background: sampling.color }" />
      </div>
  </FloatingPanel>
</template>
