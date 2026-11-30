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
import { computed, nextTick, onBeforeUnmount, ref } from "vue";
import ColorNumber from "./ColorNumber.vue";
import { pickFromScreen, pixelAt, screenPicker, windowPicker } from "./eyedropper.js";
import { hexColor, hexToHsv, hsvToHex } from "./format.js";
import { paletteColors } from "../theme.js";

// A swatch of a color; a click opens a picker beside it, kept inside its window (the native one of Chromium opens
// past the window's edge): saturation and brightness, hue, was and is, HSB, RGB and hex, the eyedropper, the palette
// and recent colors. Moves commit at most once per frame, or on close if live updates are disabled.
const props = defineProps({ color: String, live: { type: Boolean, default: true } });
const emit = defineEmits(["open", "pick", "cancel"]);

const swatch = ref(null);
const popup = ref(null);
const open = ref(false);
const body = ref(null); // of the swatch's window: the picker is not inside a floating group, which is fixed's frame
const place = ref({ left: 0, top: 0 });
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
function outside(event) {
  if (!popup.value?.contains(event.target) && !swatch.value?.contains(event.target)) close();
}
function keys(event) {
  if (event.key === "Escape") {
    event.stopPropagation();
    if (sampling.value) sampling.value = null;
    else close(false);
  } else if (event.key === "Enter" && event.target.tagName !== "INPUT") close();
}

async function toggle() {
  if (open.value) return close();
  initial.value = props.color;
  hsv.value = hexToHsv(props.color);
  lastPicked = null;
  hexDraft.value = null;
  palette.value = paletteColors();
  body.value = swatch.value.ownerDocument.body;
  open.value = true;
  emit("open");
  await nextTick();
  const window = view();
  const at = swatch.value.getBoundingClientRect();
  const size = popup.value.getBoundingClientRect();
  const margin = 4;
  const below = at.bottom + margin + size.height <= window.innerHeight;
  place.value = {
    left: Math.max(margin, Math.min(at.left, window.innerWidth - size.width - margin)),
    top: Math.max(margin, below ? at.bottom + margin : at.top - margin - size.height),
  };
  window.addEventListener("pointerdown", outside, true);
  window.addEventListener("keydown", keys, true);
}

// Closes keeping the color, or (`keep` false) going back to the one it opened with.
function close(keep = true) {
  if (open.value) {
    if (pending !== null) cancelAnimationFrame(pending);
    pending = null;
    if (keep) {
      publish();
      if (hex.value !== initial.value) remember(hex.value);
    } else if (lastPicked !== null) emit("cancel");
  }
  open.value = false;
  sampling.value = null;
  view()?.removeEventListener("pointerdown", outside, true);
  view()?.removeEventListener("keydown", keys, true);
}
onBeforeUnmount(() => close());

// Saturation across, brightness up the square; hue down the strip. The pointer is held while dragging.
function drag(event, at) {
  const area = event.currentTarget;
  const move = (e) => {
    const box = area.getBoundingClientRect();
    const clamp = (x) => Math.max(0, Math.min(1, x));
    pick(at(clamp((e.clientX - box.left) / box.width), clamp((e.clientY - box.top) / box.height)));
  };
  area.setPointerCapture(event.pointerId);
  area.onpointermove = move;
  area.onpointerup = () => (area.onpointermove = area.onpointerup = null);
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
  <button ref="swatch" class="swatch" :style="{ background: open ? hex : color }" :title="open ? hex : color" @click="toggle" />
  <Teleport v-if="open" :to="body">
    <div
      ref="popup"
      class="picker"
      :class="{ sampling }"
      :style="{ left: `${place.left}px`, top: `${place.top}px` }"
    >
      <div class="sv" :style="{ backgroundColor: `hsl(${hsv.h} 100% 50%)` }" @pointerdown="dragSv">
        <span class="knob" :style="{ left: `${hsv.s * 100}%`, top: `${(1 - hsv.v) * 100}%`, background: hex }" />
      </div>
      <div class="hue" @pointerdown="dragHue">
        <span class="mark" :style="{ top: `${(hsv.h / 360) * 100}%` }" />
      </div>
      <div class="side">
        <div class="compare">
          <span :style="{ background: hex }" title="Новый" />
          <span :style="{ background: initial }" title="Был — вернуть" @click="pickHex(initial)" />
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
            :title="screenPicker() ? 'Пипетка' : 'Пипетка: по окнам приложения'"
            @click="eyedropper"
          >
            <svg viewBox="0 0 16 16" width="14" height="14" fill="none" stroke="currentColor" stroke-width="1.4">
              <path d="M10.5 2.5l3 3-1.6 1.6-3-3zM9.3 4.7l2 2-6.3 6.3H3v-2z" stroke-linejoin="round" />
            </svg>
          </button>
        </div>
      </div>
      <div v-if="palette.length" class="swatches" title="Палитра">
        <button v-for="color in palette" :key="color" :style="{ background: color }" :title="color" @click="pickHex(color)" />
      </div>
      <div v-if="recent.length" class="swatches" title="Последние">
        <button v-for="color in recent" :key="color" :style="{ background: color }" :title="color" @click="pickHex(color)" />
      </div>
      <div v-if="sampling" class="eyedropper" @pointermove="sample" @pointerdown.stop="take">
        <span class="loupe" :style="{ left: `${sampling.x + 14}px`, top: `${sampling.y + 14}px`, background: sampling.color }" />
      </div>
    </div>
  </Teleport>
</template>
