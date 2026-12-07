<script setup>
import { Lock, SlidersHorizontal, Unlink2, Unlock } from "lucide-vue-next";
import { computed, onBeforeUnmount, ref, watch } from "vue";
import { client, formatValue, normalizeLinkPath, readClipboardText, rowControlsOf, useContextTarget, useLocale, writeClipboardText } from "wgui";
import NumericSettings from "./NumericSettings.vue";
import ParamEditor from "./ParamEditor.vue";
import ParamReferences from "./ParamReferences.vue";
import UnitPicker from "./UnitPicker.vue";
import { isNumeric } from "./paramInput.js";
import { useNumericEditor } from "./editors.js";
import { overrides, revert, revertRange } from "../config.js";

const props = defineProps({ entry: Object, tabStop: Boolean });
const emit = defineEmits(["navigate"]);
const { t } = useLocale("lattice-wgui", "inspector");
const rowEl = ref(null);
const value = computed(() => props.entry.value);
const link = computed(() => props.entry.link ?? null);
const hasReferences = computed(() => !link.value && props.entry.referenceCount > 0);
const through = computed(() => link.value?.through);
const unavailable = computed(() => Boolean(link.value && through.value?.state !== "ready"));
const LinkStates = new Set(["ready", "broken", "stale", "incompatible"]);
const linkTitle = computed(() => {
  if (!link.value) return null;
  const state = LinkStates.has(through.value?.state) ? through.value.state : "broken";
  return `${t(`param.link.${state}`)}\n${through.value?.path ?? link.value.name}`;
});
const error = ref(null);
const rules = computed(() => through.value?.choices
  ? { ...props.entry.rules, choices: through.value.choices } : props.entry.rules);
const canEditNumber = () => isNumeric(props.entry.type) && !rules.value.choices;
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

function resolveUnitSelection(baseInfo, symbol) {
  if (!symbol || !baseInfo?.units?.length) return null;
  const units = baseInfo.units;
  const exact = units.find((u) => u.symbol === symbol || u.display === symbol);
  if (exact) return { base: exact.symbol, prefix: "" };
  const prefixes = baseInfo.prefixes ?? [];
  for (const u of units) {
    if (!u.families?.length) continue;
    const unitDisp = u.display || u.symbol;
    for (const p of prefixes) {
      if (!u.families.includes(p.family)) continue;
      const prefDisp = p.display || p.symbol;
      if (`${p.symbol}${u.symbol}` === symbol || `${prefDisp}${unitDisp}` === symbol)
        return { base: u.symbol, prefix: p.symbol };
    }
  }
  return null;
}

const nativeUnit = computed(() => props.entry.unit ?? null);
const pickedUnit = ref(null);
watch([() => props.entry.id, () => editor.settings.value?.unit], () => { pickedUnit.value = null; });
watch([() => nativeUnit.value?.displayBase, () => nativeUnit.value?.displayPrefix], () => {
  if (!editor.settings.value?.unit) pickedUnit.value = null;
});
const displaySelection = computed(() => {
  const baseInfo = nativeUnit.value;
  if (!baseInfo) return null;
  const units = baseInfo.units ?? [];
  if (!units.length) {
    return {
      base: baseInfo.symbol,
      prefix: "",
      symbol: baseInfo.symbol,
      name: baseInfo.name,
      scale: baseInfo.scale ?? 1,
      offset: baseInfo.offset ?? 0,
    };
  }
  const saved = resolveUnitSelection(baseInfo, editor.settings.value?.unit);
  const chosen = pickedUnit.value ?? saved;
  const targetBase = chosen?.base ?? baseInfo.displayBase;
  const unitObj = units.find((u) => u.symbol === targetBase) ?? units[0];
  const targetPrefix = chosen ? chosen.prefix : (unitObj.symbol === targetBase ? (baseInfo.displayPrefix ?? "") : "");
  const prefObj = targetPrefix
    ? (baseInfo.prefixes ?? []).find((p) => p.symbol === targetPrefix && unitObj.families?.includes(p.family))
    : null;
  const unitSym = unitObj.display || unitObj.symbol;
  return {
    base: unitObj.symbol,
    prefix: prefObj ? prefObj.symbol : "",
    symbol: prefObj ? `${prefObj.display || prefObj.symbol}${unitSym}` : unitSym,
    name: prefObj ? `${prefObj.name}${unitObj.name}` : unitObj.name,
    scale: prefObj ? unitObj.scale * prefObj.scale : unitObj.scale,
    offset: unitObj.offset ?? 0,
  };
});
const convertingUnit = computed(() => Boolean(
  nativeUnit.value && displaySelection.value &&
  (displaySelection.value.scale !== nativeUnit.value.scale || displaySelection.value.offset !== nativeUnit.value.offset),
));
const canPickUnit = computed(() => {
  const units = nativeUnit.value?.units;
  return Boolean(units && (units.length > 1 || units[0]?.families?.length > 0));
});
const showUnknownUnit = computed(() => !nativeUnit.value && isNumeric(props.entry.type) && !rules.value.choices);

function selectUnit({ base, prefix }) {
  const baseInfo = nativeUnit.value;
  const isDefault = Boolean(baseInfo && base === baseInfo.displayBase && prefix === (baseInfo.displayPrefix ?? ""));
  pickedUnit.value = { base, prefix };
  if (editor.available.value) {
    void editor.save({ unit: isDefault ? "" : `${prefix}${base}` }).catch(() => {});
  }
}

function convertScalar(v, from, to) {
  if (typeof v !== "number" || !Number.isFinite(v) || !from || !to || (from.scale === to.scale && from.offset === to.offset)) return v;
  return ((v * from.scale + from.offset) - to.offset) / to.scale;
}
function toDisplay(v) {
  if (!convertingUnit.value) return v;
  if (Array.isArray(v)) return v.map((item) => convertScalar(item, nativeUnit.value, displaySelection.value));
  return convertScalar(v, nativeUnit.value, displaySelection.value);
}
function fromDisplay(v) {
  if (!convertingUnit.value) return v;
  const raw = Array.isArray(v)
    ? v.map((item) => convertScalar(item, displaySelection.value, nativeUnit.value))
    : convertScalar(v, displaySelection.value, nativeUnit.value);
  if (props.entry.type === "int" && typeof raw === "number") return Math.round(raw);
  return raw;
}

const valueRules = computed(() => {
  const base = props.entry.effectiveRange
    ? { ...rules.value, min: props.entry.effectiveRange[0], max: props.entry.effectiveRange[1] }
    : rules.value;
  if (!convertingUnit.value) return base;
  const next = { ...base };
  if (next.min != null) next.min = convertScalar(next.min, nativeUnit.value, displaySelection.value);
  if (next.max != null) next.max = convertScalar(next.max, nativeUnit.value, displaySelection.value);
  return next;
});
const editorType = computed(() => (convertingUnit.value && props.entry.type === "int" ? "float" : props.entry.type));
const fieldTitle = computed(() => {
  const { id, type, effectiveRange } = props.entry;
  if (!effectiveRange) return `#${id} · ${type}`;
  const { min, max } = valueRules.value;
  return t("param.allowed_range", { min: formatValue(min, type), max: formatValue(max, type) });
});
const locked = computed(() => Boolean(props.entry.rules?.locked));
watch(locked, (isLocked) => { if (isLocked) configuring.value = false; });
async function toggleLock() {
  try {
    await client.request("setLock", { id: props.entry.id, locked: !locked.value });
    error.value = null;
  } catch (failure) {
    error.value = failure;
  }
}

const configuring = ref(false);
const settingsButton = ref(null);
const editedSettings = computed(() =>
  Object.entries(editor.entries.value)
    .filter(([name, { id }]) => name !== "unit" && overrides.params.has(id))
    .map(([, entry]) => entry),
);
const editedRange = computed(() => overrides.ranges.has(props.entry.id));
watch(editor.available, (available) => { if (!available) configuring.value = false; });

async function setRange(range) {
  const current = value.value;
  const next = Math.max(range[0], Math.min(range[1], current));
  const clamp = Number.isFinite(current) && next !== current;
  if (clamp && link.value) throw { message: t("param.error.linked_out_of_range") };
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
const previewRevert = ref(false);
const previewing = computed(() => previewRevert.value && Boolean(configured.value));
const actualDisplayedValue = computed(() => toDisplay(value.value));
const displayedValue = computed(() => {
  const raw = (() => {
    if (!previewing.value) return value.value;
    const target = configured.value.value;
    if (typeof target === "string" && target.startsWith("&") && props.entry.type !== "string") return value.value;
    return target;
  })();
  return toDisplay(raw);
});
const revertTargets = computed(() => {
  const targets = {};
  if (editedRange.value) targets.range = overrides.ranges.get(props.entry.id);
  for (const [name, field] of Object.entries(editor.entries.value)) {
    if (overrides.params.has(field.id)) targets[name] = overrides.params.get(field.id);
  }
  return targets;
});
watch(() => props.entry.id, () => { previewRevert.value = false; });
watch(configured, (found) => { if (!found) previewRevert.value = false; });

async function back() {
  try {
    await revert(props.entry.id);
    previewRevert.value = false;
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
    error.value = { message: t("param.error.rebind_or_unlink") };
    return;
  }
  const nativeNext = fromDisplay(next);
  if (gesture && Number.isFinite(nativeNext)) {
    if (gesture.source !== (source ?? props.entry.id)) return;
    gesture.last = nativeNext;
  }
  const gestureId = editGesture ?? gesture?.gestureId;
  const fields = { value: nativeNext, gestureStart: gesture?.start, ...(gestureId ? { gesture: gestureId } : {}) };
  if (!link.value) return write("set", fields);
  return write("setLinked", { source, ...fields });
}

async function pasteLink(view) {
  let text;
  try {
    text = await readClipboardText(view);
  } catch {
    error.value = { message: t("param.error.clipboard_unavailable") };
    return;
  }
  const linkPath = normalizeLinkPath(text);
  if (!linkPath) {
    error.value = { message: t("param.error.clipboard_not_path") };
    return;
  }
  await commit(linkPath);
}

useContextTarget(rowEl, "param", ({ target }) => {
  if (target?.closest?.(".floating-panel")) return null;
  const axis = target?.closest?.("[data-wgui-axis]")?.dataset?.wguiAxis ?? "";
  const exportPath = props.entry.path ?? "";
  const axisPath = axis && exportPath ? `${exportPath}.${axis}` : "";
  const view = rowEl.value?.ownerDocument?.defaultView ?? globalThis.window;
  return {
    exportPath,
    axis,
    axisPath,
    exportId: props.entry.id,
    exportName: props.entry.name,
    commands: {
      copy_axis_path: {
        hidden: !axisPath,
        labelArgs: { axis },
        run: () => void writeClipboardText(axisPath, view),
      },
      copy_path: {
        hidden: !exportPath,
        showBind: !axisPath,
        run: () => void writeClipboardText(exportPath, view),
      },
      paste_link: {
        disabled: locked.value,
        run: () => void pasteLink(view),
      },
      go_to_source: {
        hidden: through.value?.node === undefined,
        run: () => emit("navigate", { id: through.value.source, node: through.value.node }),
      },
      unlink: {
        hidden: !link.value || locked.value,
        run: () => void write("unlink"),
      },
    },
  };
});
function onRowKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  const row = event.currentTarget;
  if (event.target === row) {
    if (event.key === "Enter") {
      const checkbox = row.querySelector('.value input[type="checkbox"]');
      if (checkbox) {
        event.preventDefault();
        checkbox.click();
        return;
      }
      const select = row.querySelector(".value .wgui-select");
      if (select) {
        event.preventDefault();
        select.click();
        return;
      }
      const textInput = row.querySelector('.value input[type="text"], .value input:not([type])');
      const fallback = rowControlsOf(row).find((el) => el.closest(".value")) ?? rowControlsOf(row)[0];
      const control = textInput ?? fallback;
      if (control) {
        event.preventDefault();
        control.focus({ preventScroll: true });
      }
      return;
    }
    if (event.key === " ") {
      const checkbox = row.querySelector('.value input[type="checkbox"]');
      if (checkbox) {
        event.preventDefault();
        checkbox.click();
        return;
      }
      const select = row.querySelector(".value .wgui-select");
      if (select) {
        event.preventDefault();
        select.click();
        return;
      }
      const slider = row.querySelector('.value input[type="range"]');
      if (slider) {
        event.preventDefault();
        slider.focus({ preventScroll: true });
        return;
      }
      const swatch = row.querySelector(".value button.swatch");
      if (swatch) {
        event.preventDefault();
        swatch.click();
        return;
      }
      const input = row.querySelector('.value input:not([type="hidden"])');
      if (input) {
        event.preventDefault();
        input.focus({ preventScroll: true });
      }
    }
    return;
  }
}
</script>

<template>
  <div ref="rowEl" class="row wgui-field wgui-row" :data-export-id="entry.id" :tabindex="tabStop ? 0 : -1"
    :class="{ invalid: error, 'linked-param': link, 'broken-param': unavailable, 'locked-param': locked }"
    @keydown="onRowKeydown">
    <div class="param-label">
      <button v-if="through?.node !== undefined" type="button" class="param-name param-source wgui-link-btn"
        data-focus-slot="source" :title="linkTitle"
        :aria-label="t('param.link.go_to', { name: entry.name })"
        @click="emit('navigate', { id: through.source, node: through.node })">{{ entry.name }}</button>
      <label v-else class="param-name" :title="fieldTitle">{{ entry.name }}</label>
      <ParamReferences v-if="hasReferences" :id="entry.id" :name="entry.name" :count="entry.referenceCount"
        @navigate="emit('navigate', $event)" />
    </div>
    <div class="value" :class="{ 'revert-preview': previewing }" @pointerdown.capture="beginBoundaryDrag">
      <span class="param-action">
        <button
          v-if="link && !locked"
          type="button"
          class="revert unlink wgui-ghost-btn"
          data-focus-slot="revert"
          :title="`${t('param.unlink')}\n${linkTitle}`"
          :aria-label="t('param.unlink')"
          @click="write('unlink')"
        ><Unlink2 :size="14" aria-hidden="true" /></button>
        <button
          v-else-if="overrides.available && configured && !locked"
          type="button"
          class="revert wgui-ghost-btn"
          data-focus-slot="revert"
          :title="t('param.revert', { value: configuredText })"
          :aria-label="t('param.revert', { value: configuredText })"
          @pointerenter="previewRevert = true"
          @pointerleave="previewRevert = false"
          @focus="previewRevert = true"
          @blur="previewRevert = false"
          @click="back"
        >
          ↺
        </button>
      </span>
      <button
        v-if="locked"
        type="button"
        class="param-locked-value"
        data-focus-slot="value"
        :title="fieldTitle"
      >{{ formatValue(displayedValue, editorType) }}</button>
      <ParamEditor v-else :key="`${through?.source ?? entry.id}:${displaySelection?.base ?? ''}:${displaySelection?.prefix ?? ''}`" :type="editorType" :rules="valueRules" :value="displayedValue" :slider-value="actualDisplayedValue" :settings="numericSettings"
        :commit-on-release="entry.commitOnRelease" :relative-pointer="entry.relativePointer"
        :link-title="linkTitle || undefined" :source="through?.source" :unavailable="unavailable"
        @commit="commit" @invalid="error = $event" @gesture-start="startGesture" @gesture-end="endGesture" />
      <UnitPicker
        v-if="canPickUnit"
        :unit="nativeUnit"
        :selected="displaySelection"
        :label="`${entry.name} unit`"
        @select="selectUnit"
      />
      <button
        v-else-if="nativeUnit"
        type="button"
        class="param-unit-badge"
        data-focus-slot="unit"
        :title="nativeUnit.quantity ? `${nativeUnit.name} (${nativeUnit.quantity})` : nativeUnit.name"
      >{{ nativeUnit.symbol }}</button>
      <button
        v-else-if="showUnknownUnit"
        type="button"
        class="param-unit-badge"
        data-focus-slot="unit"
        title="unknown unit"
      >unknown</button>
      <button
        v-if="locked"
        type="button"
        class="param-lock active wgui-ghost-btn"
        data-focus-slot="settings"
        title="Unlock parameter"
        aria-label="Unlock parameter"
        aria-pressed="true"
        @click="toggleLock"
      ><Lock :size="13" aria-hidden="true" /></button>
      <button
        v-else-if="editor.available.value"
        ref="settingsButton"
        type="button"
        class="number-settings wgui-ghost-btn"
        data-focus-slot="settings"
        :title="t('param.numeric_settings')"
        :aria-label="t('param.numeric_settings')"
        aria-haspopup="dialog"
        :aria-expanded="configuring"
        @click="configuring = !configuring"
      ><SlidersHorizontal :size="14" aria-hidden="true" /></button>
      <button
        v-else
        type="button"
        class="param-lock wgui-ghost-btn"
        data-focus-slot="settings"
        title="Lock parameter"
        aria-label="Lock parameter"
        aria-pressed="false"
        @click="toggleLock"
      ><Unlock :size="13" aria-hidden="true" /></button>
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
      :revert-targets="revertTargets"
      :lock="toggleLock"
      @dismiss="closeSettings"
    />
    <div v-if="error && error.code !== 'Range'" class="error">
      {{ error.message }}<template v-if="error.expected?.length"> · {{ t("param.expected", { list: error.expected.join(", ") }) }}</template>
    </div>
  </div>
</template>
