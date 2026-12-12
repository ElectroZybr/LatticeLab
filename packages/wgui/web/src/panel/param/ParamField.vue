<script setup lang="ts">
import { Lock, SlidersHorizontal, Unlink2, Unlock } from "lucide-vue-next";
import { computed, ref, watch } from "vue";
import type { ExportDescriptor, ExportId, LatticeValue, ParamRules } from "../../../packages/lattice-sdk/src/index.ts";
import { client } from "../../client.js";
import { formatValue } from "../../controls/format.js";
import { useLocale } from "../../locale.js";
import type { NodeSource } from "../nodes.ts";
import { useNumericEditor } from "./editors.ts";
import { isNumeric, toParamError } from "./input.ts";
import NumericSettings from "./NumericSettings.vue";
import ParamEditor from "./ParamEditor.vue";
import ParamReferences from "./ParamReferences.vue";
import { handleParamRowKeydown, useBoundaryDrag, useParamContextMenu, useParamEntry } from "./rowHelpers.ts";
import type { NavigateTarget, NumericSettingsData, ParamErrorInfo, ParamOverrides, UnitMetadata, UnitPick } from "./types.ts";
import UnitPicker from "./UnitPicker.vue";
import { convertRulesRange, fromDisplayValue, isConvertingUnit, resolveDisplayUnit, toDisplayValue } from "./units.ts";

const props = defineProps<{ entry?: ExportDescriptor; node?: NodeSource; name?: string; overrides?: ParamOverrides; tabStop?: boolean }>();
const emit = defineEmits<{ navigate: [target: NavigateTarget] }>();
const { t } = useLocale("wgui", "controls");
const LinkStates = new Set(["ready", "broken", "stale", "incompatible"]);

const rowEl = ref<HTMLElement | null>(null);
const settingsButton = ref<HTMLElement | null>(null);
const error = ref<ParamErrorInfo | null>(null);
const configuring = ref(false);
const previewRevert = ref(false);
const pickedUnit = ref<UnitPick | null>(null);

const entry = useParamEntry(props);
const value = computed(() => entry.value?.value);
const link = computed(() => entry.value?.link ?? null);
const through = computed(() => link.value?.through);
const unavailable = computed(() => Boolean(link.value && through.value?.state !== "ready"));
const hasReferences = computed(() => !link.value && (entry.value?.referenceCount ?? 0) > 0);
const linkTitle = computed(() => {
  if (!link.value) return "";
  const state = through.value?.state && LinkStates.has(through.value.state) ? through.value.state : "broken";
  return `${t(`param.link.${state}`)}\n${through.value?.path ?? link.value.name}`;
});
const rules = computed<ParamRules>(() => {
  const base = entry.value?.rules ?? {};
  return through.value?.choices ? { ...base, choices: through.value.choices } : base;
});
const editor = useNumericEditor(() => entry.value?.id, () => isNumeric(entry.value?.type) && !rules.value.choices);
const numericSettings = computed<NumericSettingsData>(() => {
  const settings = editor.settings.value;
  const screenPixels = Boolean(entry.value?.relativePointer) && (!settings || settings.relativeSensitivity !== false);
  return {
    ...settings,
    ...(screenPixels ? { sensitivity: 1, relativeSensitivity: false } : {}),
    configuredStep: typeof editor.entries.value.step?.value === "number" ? editor.entries.value.step.value : undefined,
  };
});

const nativeUnit = computed<UnitMetadata | null>(() => (entry.value?.unit as UnitMetadata | null) ?? null);
watch([() => entry.value?.id, () => editor.settings.value?.unit], () => { pickedUnit.value = null; });
watch([() => nativeUnit.value?.displayBase, () => nativeUnit.value?.displayPrefix], () => { if (!editor.settings.value?.unit) pickedUnit.value = null; });
const displaySelection = computed(() => resolveDisplayUnit(nativeUnit.value, editor.settings.value?.unit, pickedUnit.value));
const convertingUnit = computed(() => isConvertingUnit(nativeUnit.value, displaySelection.value));
const canPickUnit = computed(() => Boolean(nativeUnit.value?.units && (nativeUnit.value.units.length > 1 || (nativeUnit.value.units[0]?.families?.length ?? 0) > 0)));
const showUnknownUnit = computed(() => !nativeUnit.value && isNumeric(entry.value?.type) && !rules.value.choices);
const valueRules = computed(() => convertRulesRange(rules.value, entry.value?.effectiveRange, nativeUnit.value, displaySelection.value));
const editorType = computed(() => (convertingUnit.value && entry.value?.type === "int" ? "float" : entry.value?.type));
const fieldTitle = computed(() => {
  const current = entry.value;
  if (!current) return "";
  if (!current.effectiveRange) return `#${current.id} · ${current.type ?? ""}`;
  return t("param.allowed_range", { min: formatValue(valueRules.value.min, current.type), max: formatValue(valueRules.value.max, current.type) });
});
const locked = computed(() => Boolean(entry.value?.rules?.locked));
watch(locked, (isLocked) => { if (isLocked) configuring.value = false; });
watch(editor.available, (available) => { if (!available) configuring.value = false; });

const configured = computed(() => (entry.value !== undefined && props.overrides?.params.has(entry.value.id) ? { value: props.overrides.params.get(entry.value.id) } : null));
const configuredText = computed(() => (typeof configured.value?.value === "string" && configured.value.value.startsWith("&") ? configured.value.value : formatValue(configured.value?.value, entry.value?.type)));
const previewing = computed(() => previewRevert.value && Boolean(configured.value));
const actualDisplayedValue = computed(() => toDisplayValue(value.value, nativeUnit.value, displaySelection.value));
const displayedValue = computed(() => {
  const raw = !previewing.value
    ? value.value
    : (typeof configured.value?.value === "string" && configured.value.value.startsWith("&") && entry.value?.type !== "string" ? value.value : configured.value?.value);
  return toDisplayValue(raw, nativeUnit.value, displaySelection.value);
});
const editedSettings = computed(() => Object.entries(editor.entries.value).filter(([k, f]) => k !== "unit" && props.overrides?.params.has(f.id)).map(([, f]) => f));
const editedRange = computed(() => Boolean(entry.value && props.overrides?.ranges.has(entry.value.id)));
const revertTargets = computed<Record<string, LatticeValue>>(() => {
  const targets: Record<string, LatticeValue> = {};
  if (entry.value && editedRange.value) targets.range = props.overrides!.ranges.get(entry.value.id) ?? null;
  for (const [k, field] of Object.entries(editor.entries.value)) {
    if (props.overrides?.params.has(field.id)) targets[k] = props.overrides.params.get(field.id) ?? null;
  }
  return targets;
});
watch([() => entry.value?.id, configured], () => { if (!configured.value) previewRevert.value = false; });

const boundary = useBoundaryDrag({
  id: () => entry.value?.id, effectiveRange: () => entry.value?.effectiveRange,
  value: () => value.value, source: () => through.value?.source, onError: (err) => { error.value = err; },
});

function selectUnit(pick: UnitPick): void {
  const baseInfo = nativeUnit.value;
  const isDefault = Boolean(baseInfo && pick.base === baseInfo.displayBase && pick.prefix === (baseInfo.displayPrefix ?? ""));
  pickedUnit.value = pick;
  if (editor.available.value) void editor.save({ unit: isDefault ? "" : `${pick.prefix}${pick.base}` }).catch(() => {});
}

async function runWrite(work: () => Promise<unknown>): Promise<boolean> {
  try {
    await work();
    error.value = null;
    return true;
  } catch (failure) {
    error.value = toParamError(failure);
    return false;
  }
}

const toggleLock = () => entry.value && runWrite(() => client.sdk.setLock(entry.value!.id, !locked.value));
const unlinkParam = () => entry.value && runWrite(() => client.sdk.unlink(entry.value!.id));
const back = () => entry.value && props.overrides && runWrite(async () => {
  await props.overrides!.revert(entry.value!.id);
  previewRevert.value = false;
});

async function setRange(range: [number, number]): Promise<void> {
  const current = entry.value;
  if (!current) return;
  const num = typeof value.value === "number" ? value.value : NaN;
  const next = Math.max(range[0], Math.min(range[1], num));
  const clamp = Number.isFinite(num) && next !== num;
  if (clamp && link.value) throw { message: t("param.error.linked_out_of_range") };
  await client.sdk.set(current.id, { range, ...(clamp ? { value: next } : {}) });
  await editor.refresh();
}

async function revertEditor(): Promise<void> {
  if (!entry.value || !props.overrides) return;
  if (editedRange.value) await props.overrides.revertRange(entry.value.id);
  for (const field of editedSettings.value) await props.overrides.revert(field.id);
  await editor.refresh(true);
}

function closeSettings(reason?: string): void {
  configuring.value = false;
  if (reason !== "outside") settingsButton.value?.focus({ preventScroll: true });
}

function commit(next: LatticeValue, initialSource?: ExportId | null): Promise<boolean> | void {
  const current = entry.value;
  if (!current) return;
  const source = through.value?.source ?? null;
  if (initialSource !== undefined && initialSource !== source) return;
  if (typeof next === "string" && next.startsWith("&")) {
    return runWrite(() => client.sdk.set(current.id, next));
  }
  if (unavailable.value) { error.value = { message: t("param.error.rebind_or_unlink") }; return; }
  const nativeNext = fromDisplayValue(next, current.type, nativeUnit.value, displaySelection.value);
  if (!boundary.trackNativeValue(nativeNext, source)) return;
  const gestureId = boundary.activeGestureId();
  const fields = { value: nativeNext, gestureStart: boundary.activeStart(), ...(gestureId ? { gesture: gestureId } : {}) };
  return runWrite(() => client.sdk.request("set", { id: current.id, ...(link.value ? { source } : {}), ...fields }));
}

useParamContextMenu({
  rowEl,
  entry,
  locked,
  commit,
  unlink: () => { void unlinkParam(); },
  navigate: (target) => emit("navigate", target),
  onError: (err) => { error.value = err; },
  t,
});
</script>

<template>
  <div v-if="entry" ref="rowEl" class="row wgui-field wgui-row" :data-export-id="entry.id" :tabindex="tabStop ? 0 : -1"
    :class="{ invalid: error, 'linked-param': link, 'broken-param': unavailable, 'locked-param': locked }"
    @keydown="handleParamRowKeydown">
    <div class="param-label">
      <button v-if="through?.node !== undefined" type="button" class="param-name param-source wgui-link-btn"
        data-focus-slot="source" :title="linkTitle" :aria-label="t('param.link.go_to', { name: entry.name })"
        @click="emit('navigate', { id: through.source, node: through.node })">{{ entry.name }}</button>
      <label v-else class="param-name" :title="fieldTitle">{{ entry.name }}</label>
      <ParamReferences v-if="hasReferences" :id="entry.id" :name="entry.name" :count="entry.referenceCount ?? 0"
        @navigate="emit('navigate', $event)" />
    </div>
    <div class="value" :class="{ 'revert-preview': previewing }" @pointerdown.capture="boundary.beginBoundaryDrag">
      <span class="param-action">
        <button v-if="link && !locked" type="button" class="revert unlink wgui-ghost-btn" data-focus-slot="revert"
          :title="`${t('param.unlink')}\n${linkTitle}`" :aria-label="t('param.unlink')" @click="unlinkParam">
          <Unlink2 :size="14" aria-hidden="true" />
        </button>
        <button v-else-if="overrides?.available && configured && !locked" type="button" class="revert wgui-ghost-btn"
          data-focus-slot="revert" :title="t('param.revert', { value: configuredText })" :aria-label="t('param.revert', { value: configuredText })"
          @pointerenter="previewRevert = true" @pointerleave="previewRevert = false"
          @focus="previewRevert = true" @blur="previewRevert = false" @click="back">↺</button>
      </span>
      <button v-if="locked" type="button" class="param-locked-value" data-focus-slot="value" :title="fieldTitle">
        {{ formatValue(displayedValue, editorType) }}
      </button>
      <ParamEditor v-else :key="`${through?.source ?? entry.id}:${displaySelection?.base ?? ''}:${displaySelection?.prefix ?? ''}`"
        :type="editorType" :rules="valueRules" :value="displayedValue" :slider-value="actualDisplayedValue" :settings="numericSettings"
        :commit-on-release="entry.commitOnRelease" :relative-pointer="entry.relativePointer" :link-title="linkTitle || undefined"
        :source="through?.source" :unavailable="unavailable" @commit="commit" @invalid="error = $event"
        @gesture-start="boundary.startGesture" @gesture-end="boundary.endGesture" />
      <UnitPicker v-if="canPickUnit && nativeUnit && displaySelection" :unit="nativeUnit" :selected="displaySelection"
        :label="`${entry.name} unit`" @select="selectUnit" />
      <button v-else-if="nativeUnit" type="button" class="param-unit-badge" data-focus-slot="unit"
        :title="nativeUnit.quantity ? `${nativeUnit.name} (${nativeUnit.quantity})` : nativeUnit.name">{{ nativeUnit.symbol }}</button>
      <button v-else-if="showUnknownUnit" type="button" class="param-unit-badge" data-focus-slot="unit" title="unknown unit">unknown</button>
      <button v-if="locked" type="button" class="param-lock active wgui-ghost-btn" data-focus-slot="settings"
        :title="t('param.unlock')" :aria-label="t('param.unlock')" aria-pressed="true" @click="toggleLock"><Lock :size="13" aria-hidden="true" /></button>
      <button v-else-if="editor.available.value" ref="settingsButton" type="button" class="number-settings wgui-ghost-btn"
        data-focus-slot="settings" :title="t('param.numeric_settings')" :aria-label="t('param.numeric_settings')"
        aria-haspopup="dialog" :aria-expanded="configuring" @click="configuring = !configuring"><SlidersHorizontal :size="14" aria-hidden="true" /></button>
      <button v-else type="button" class="param-lock wgui-ghost-btn" data-focus-slot="settings"
        :title="t('param.lock')" :aria-label="t('param.lock')" aria-pressed="false" @click="toggleLock"><Unlock :size="13" aria-hidden="true" /></button>
    </div>
    <NumericSettings v-if="configuring && settingsButton" :anchor="settingsButton" :title="`settings:${entry.name}`"
      :type="entry.type" :rules="valueRules" :value="value" :settings="numericSettings" :fields="editor.entries.value"
      :save="editor.save" :set-range="entry.effectiveRange ? undefined : setRange"
      :revert="editedRange || editedSettings.length ? revertEditor : undefined" :revert-targets="revertTargets"
      :lock="toggleLock" @dismiss="closeSettings" />
    <div v-if="error && error.code !== 'Range'" class="error">
      {{ error.message }}<template v-if="error.expected?.length"> · {{ t("param.expected", { list: error.expected.join(", ") }) }}</template>
    </div>
  </div>
</template>
