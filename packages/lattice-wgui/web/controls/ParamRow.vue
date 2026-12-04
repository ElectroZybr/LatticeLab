<script setup>
import { SlidersHorizontal, Unlink2 } from "lucide-vue-next";
import { computed, onBeforeUnmount, ref, watch } from "vue";
import { client, formatValue, useLocale } from "wgui";
import NumericSettings from "./NumericSettings.vue";
import ParamEditor from "./ParamEditor.vue";
import ParamReferences from "./ParamReferences.vue";
import { isNumeric } from "./paramInput.js";
import { useNumericEditor } from "./editors.js";
import { overrides, revert, revertRange } from "../config.js";

const props = defineProps({ entry: Object, referenceTarget: Boolean });
const emit = defineEmits(["navigate"]);
const { t } = useLocale("lattice-wgui", "inspector");
const value = computed(() => props.entry.value);
const link = computed(() => props.entry.link ?? null);
const hasReferences = computed(() => !link.value && props.entry.referenceCount > 0);
const through = computed(() => link.value?.through);
const unavailable = computed(() => Boolean(link.value && through.value?.state !== "ready"));
const linkTitle = computed(() => {
  if (!link.value) return null;
  const state = through.value?.state ?? "broken";
  const status = t(`param.link.${state}`, null, t("param.link.broken", null, "Target unavailable, showing last value"));
  return `${status}\n${through.value?.path ?? link.value.name}`;
});
const error = ref(null);
const rules = computed(() => props.entry.rules);
const valueRules = computed(() => props.entry.effectiveRange
  ? { ...rules.value, min: props.entry.effectiveRange[0], max: props.entry.effectiveRange[1] }
  : rules.value);
const fieldTitle = computed(() => {
  const { id, type, effectiveRange } = props.entry;
  if (!effectiveRange) return `#${id} · ${type}`;
  const { min, max } = valueRules.value;
  return t("param.allowed_range", { min: formatValue(min, type), max: formatValue(max, type) }, "Allowed range {min}…{max}");
});
const canEditNumber = () => isNumeric(props.entry.type) && !props.entry.rules.choices;
const editor = useNumericEditor(() => props.entry.id, canEditNumber);
const numericSettings = computed(() => {
  const settings = editor.settings.value;
  const screenPixels = props.entry.relativePointer && (!settings || settings.relativeSensitivity);
  return {
    ...settings,
    ...(screenPixels ? { sensitivity: 1, relativeSensitivity: false } : {}),
    configuredStep: editor.entries.value.step?.value,
  };
});
const configuring = ref(false);
const settingsButton = ref(null);
const editedSettings = computed(() => Object.values(editor.entries.value).filter(({ id }) => overrides.params.has(id)));
const editedRange = computed(() => overrides.ranges.has(props.entry.id));
watch(editor.available, (available) => { if (!available) configuring.value = false; });

async function setRange(range) {
  const current = value.value;
  const next = Math.max(range[0], Math.min(range[1], current));
  const clamp = Number.isFinite(current) && next !== current;
  if (clamp && link.value) throw { message: t("param.error.linked_out_of_range", null, "Linked parameter value is outside the new bounds") };
  await client.request("set", { id: props.entry.id, value: { range, ...(clamp ? { value: next } : {}) } });
  await editor.refresh();
}

async function revertEditor() {
  if (editedRange.value) await revertRange(props.entry.id);
  for (const { id } of editedSettings.value) await revert(id);
  await editor.refresh(true);
}

function closeSettings(reason) {
  configuring.value = false;
  if (reason !== "outside") settingsButton.value?.focus({ preventScroll: true });
}

// The user's value differs from what the configuration gives: ↺ goes back to it.
const configured = computed(() =>
  overrides.params.has(props.entry.id) ? { value: overrides.params.get(props.entry.id) } : null,
);
const configuredText = computed(() => {
  const value = configured.value?.value;
  return typeof value === "string" && value.startsWith("&") ? value : formatValue(value, props.entry.type);
});

async function back() {
  try {
    await revert(props.entry.id);
    error.value = null;
  } catch (failure) {
    error.value = failure;
  }
}

async function write(op, fields = {}) {
  try {
    await client.request(op, { id: props.entry.id, ...fields });
    error.value = null;
    return true;
  } catch (failure) {
    error.value = failure;
    return false;
  }
}

let gesture = null;
let gestureSeq = 0;
let editGesture = null;
const nextGestureId = () => `g:${props.entry.id}:${++gestureSeq}`;
function startGesture() {
  if (!editGesture) editGesture = nextGestureId();
}
function endGesture() {
  editGesture = null;
}

function beginBoundaryDrag(event) {
  if (event.button !== 0 || !props.entry.effectiveRange || !Number.isFinite(value.value)) return;
  if (!event.target.closest(".number-drag, .number-slider")) return;
  endBoundaryDrag();
  const view = event.target.ownerDocument.defaultView;
  const listeners = new view.AbortController();
  const gestureId = editGesture ?? nextGestureId();
  editGesture = gestureId;
  gesture = {
    pointer: event.pointerId, start: value.value, source: through.value?.source ?? props.entry.id,
    gestureId, listeners,
  };
  for (const name of ["pointerup", "pointercancel", "lostpointercapture", "blur"])
    view.addEventListener(name, endBoundaryDrag, { signal: listeners.signal });
}

function endBoundaryDrag(event) {
  if (event && event.type !== "blur" && event.pointerId !== gesture?.pointer) return;
  const ended = gesture;
  gesture = null;
  if (editGesture === ended?.gestureId) editGesture = null;
  ended?.listeners.abort();
  if (event?.type === "pointerup" && ended?.last !== undefined) {
    // The editor flushes its final value before pointerup bubbles to the window.
    void client.request("snapBoundary", {
      id: props.entry.id, source: ended.source, value: ended.last,
      ...(ended.gestureId ? { gesture: ended.gestureId } : {}),
    }).catch((failure) => { error.value = failure; });
  }
}
onBeforeUnmount(() => {
  endBoundaryDrag();
  editGesture = null;
});

function commit(next, initialSource) {
  const source = through.value?.source ?? null;
  if (initialSource !== undefined && initialSource !== source) return;
  if (typeof next === "string" && next.startsWith("&")) {
    if (props.entry.effectiveRange) return write("rebindSide", { path: next.slice(1) });
    return write("set", { value: next });
  }
  if (unavailable.value) {
    error.value = { message: t("param.error.rebind_or_unlink", null, "Enter a new link path or unlink the parameter") };
    return;
  }
  if (gesture && Number.isFinite(next)) {
    if (gesture.source !== (source ?? props.entry.id)) return;
    gesture.last = next;
  }
  const gestureId = editGesture ?? gesture?.gestureId;
  const fields = { value: next, gestureStart: gesture?.start, ...(gestureId ? { gesture: gestureId } : {}) };
  if (!link.value) return write("set", fields);
  return write("setLinked", { source, ...fields });
}
</script>

<template>
  <div class="row wgui-field" :data-param-id="entry.id" :tabindex="referenceTarget ? -1 : undefined"
    :class="{ invalid: error, 'linked-param': link, 'broken-param': unavailable }">
    <div class="param-label">
      <label class="param-name" :title="fieldTitle">{{ entry.name }}</label>
      <ParamReferences v-if="hasReferences" :id="entry.id" :name="entry.name" :count="entry.referenceCount"
        @navigate="emit('navigate', $event)" />
    </div>
    <div class="value" @pointerdown.capture="beginBoundaryDrag">
      <span class="param-action">
        <button
          v-if="link"
          type="button"
          class="revert unlink"
          :title="`${t('param.unlink', null, 'Unlink and keep current value')}\n${linkTitle}`"
          :aria-label="t('param.unlink', null, 'Unlink and keep current value')"
          @click="write('unlink')"
        ><Unlink2 :size="14" aria-hidden="true" /></button>
        <button
          v-else-if="overrides.available && configured"
          type="button"
          class="revert"
          :title="t('param.revert', { value: configuredText }, 'Revert to config value: {value}')"
          @click="back"
        >
          ↺
        </button>
      </span>
      <ParamEditor :key="through?.source ?? entry.id" :type="entry.type" :rules="valueRules" :value="value" :settings="numericSettings"
        :commit-on-release="entry.commitOnRelease" :relative-pointer="entry.relativePointer"
        :link-title="linkTitle || undefined" :source="through?.source" :unavailable="unavailable"
        @commit="commit" @invalid="error = $event" @gesture-start="startGesture" @gesture-end="endGesture" />
      <button
        v-if="editor.available.value"
        ref="settingsButton"
        type="button"
        class="number-settings"
        :title="t('param.numeric_settings', null, 'Numeric editor settings')"
        :aria-label="t('param.numeric_settings', null, 'Numeric editor settings')"
        aria-haspopup="dialog"
        :aria-expanded="configuring"
        @click="configuring = !configuring"
      ><SlidersHorizontal :size="14" aria-hidden="true" /></button>
    </div>
    <NumericSettings
      v-if="configuring && settingsButton"
      :anchor="settingsButton"
      :title="`settings:${entry.name}`"
      :type="entry.type"
      :rules="valueRules"
      :value="value"
      :settings="numericSettings"
      :fields="editor.entries.value"
      :save="editor.save"
      :set-range="entry.effectiveRange ? undefined : setRange"
      :revert="editedRange || editedSettings.length ? revertEditor : undefined"
      @dismiss="closeSettings"
    />
    <div v-if="error && error.code !== 'Range'" class="error">
      {{ error.message }}<template v-if="error.expected?.length"> · {{ t("param.expected", { list: error.expected.join(", ") }, "expected: {list}") }}</template>
    </div>
  </div>
</template>
