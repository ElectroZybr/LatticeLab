<script setup lang="ts">
import { Lock } from "lucide-vue-next";
import { computed, reactive, ref, watch } from "vue";
import type { LatticeValue, ParamRules } from "../../../packages/lattice-sdk/src/index.ts";
import FloatingPanel from "../../controls/FloatingPanel.vue";
import Select from "../../controls/Select.vue";
import { formatValue } from "../../controls/format.js";
import { dragSensitivity, dragStep, stepUnits } from "../../controls/numberScale.js";
import { useLocale } from "../../locale.js";
import { messageOf } from "../mirror.ts";
import { axes, isScalar, paramSliderStep } from "./input.ts";
import type { NumericEditorFields, NumericSettingsData } from "./types.ts";

const props = defineProps<{
  anchor: HTMLElement;
  title: string;
  type?: string;
  rules: ParamRules;
  value?: LatticeValue;
  settings: NumericSettingsData;
  fields: NumericEditorFields;
  save: (changes: Record<string, LatticeValue>) => Promise<void>;
  setRange?: (range: [number, number]) => Promise<void>;
  revert?: () => Promise<void>;
  revertTargets?: Record<string, LatticeValue>;
  lock?: () => Promise<unknown> | unknown;
}>();

const emit = defineEmits<{
  dismiss: [reason?: string];
}>();

const { t } = useLocale("wgui", "controls");
const scale = ref<string>(String(props.fields.scale?.value ?? "linear"));
const min = ref<string | number>(props.rules.min ?? "");
const max = ref<string | number>(props.rules.max ?? "");
const pending = ref(false);
const error = ref<string | null>(null);
const previewRevert = ref(false);
const bounded = computed(() => isScalar(props.type) && props.rules.min != null && props.rules.max != null);
const canUseLog = computed(() =>
  props.rules.min != null && props.rules.max != null && props.rules.min > 0 && props.rules.min < props.rules.max);
const drafts = reactive<{ step: string | null; sensitivity: string | null }>({ step: null, sensitivity: null });

function formatDisplay(rules: ParamRules, settings: NumericSettingsData) {
  const integer = props.type === "int";
  const step = bounded.value ? paramSliderStep(rules, settings, integer) : dragStep(settings, integer);
  const components = Array.isArray(props.value) ? (props.value as number[]) : [Number(props.value ?? 0)];
  const sensitivities = components.map((v) => dragSensitivity(v, settings, integer));
  const commonSensitivity = sensitivities.every((v) => v === sensitivities[0]) ? sensitivities[0] : null;
  return {
    step: formatValue(step, "float"),
    sensitivity: formatValue(commonSensitivity, "float"),
    axisSensitivity: commonSensitivity === null ? sensitivities.map((v) => formatValue(v, "float")) : [],
    canUseLog: rules.min != null && rules.max != null && rules.min > 0 && rules.min < rules.max,
  };
}

const displayed = computed(() => formatDisplay(props.rules, props.settings));
const previewing = computed(() => previewRevert.value && Boolean(props.revert) && Boolean(props.revertTargets));
const hasRevertRange = computed(() => Boolean(previewing.value && props.revertTargets && Object.hasOwn(props.revertTargets, "range")));
const hasRevertStep = computed(() => Boolean(previewing.value && props.revertTargets && Object.hasOwn(props.revertTargets, "step")));
const hasRevertScale = computed(() => Boolean(previewing.value && props.revertTargets && Object.hasOwn(props.revertTargets, "scale")));
const hasRevertSensitivity = computed(() => Boolean(previewing.value && props.revertTargets && Object.hasOwn(props.revertTargets, "sensitivity")));
const previewRange = computed<[number, number] | null>(() => {
  const raw = props.revertTargets?.range;
  return Array.isArray(raw) && raw.length === 2 ? [Number(raw[0]), Number(raw[1])] : null;
});
const previewDisplayed = computed(() => {
  const rules = previewRange.value
    ? { ...props.rules, min: previewRange.value[0], max: previewRange.value[1] }
    : props.rules;
  const stepTarget = Number(props.revertTargets?.step ?? 0);
  const sensTarget = Number(props.revertTargets?.sensitivity ?? 0);
  const settings: NumericSettingsData = {
    ...props.settings,
    ...(hasRevertStep.value ? { step: stepTarget, configuredStep: stepTarget } : {}),
    ...(hasRevertSensitivity.value ? { sensitivity: sensTarget } : {}),
  };
  return formatDisplay(rules, settings);
});

watch(() => Boolean(props.revert), (canRevert) => { if (!canRevert) previewRevert.value = false; });
watch([() => props.rules.min, () => props.rules.max], ([lower, upper]) => {
  min.value = lower ?? "";
  max.value = upper ?? "";
});
watch(() => props.fields.scale?.value, (value) => { scale.value = String(value ?? "linear"); });

async function apply(work: () => Promise<void>): Promise<void> {
  if (pending.value) return;
  pending.value = true;
  error.value = null;
  try {
    await work();
  } catch (failure) {
    error.value = messageOf(failure);
  } finally {
    pending.value = false;
  }
}

function saveRange(): Promise<void> {
  return apply(async () => {
    const from = Number(min.value), to = Number(max.value);
    if (min.value === "" || max.value === "" || !Number.isFinite(from) || !Number.isFinite(to) || from > to)
      throw { message: t("numeric.error.range_order") };
    if (props.type === "int" && (!Number.isSafeInteger(from) || !Number.isSafeInteger(to)))
      throw { message: t("numeric.error.int_bounds") };
    if ((from !== props.rules.min || to !== props.rules.max) && props.setRange) await props.setRange([from, to]);
  });
}

function saveNumber(name: "step" | "sensitivity", input: HTMLInputElement): Promise<void> | undefined {
  const draft = drafts[name];
  if (draft === null) return;
  return apply(async () => {
    let next = Number(draft);
    if (input.validity.badInput || !Number.isFinite(next) || next < 0)
      throw { message: t("numeric.error.nonnegative") };
    if (draft !== "" && displayed.value[name] !== "" && next === Number(displayed.value[name])) {
      drafts[name] = null;
      return;
    }
    if (name === "step" && bounded.value) {
      if (next > 100) throw { message: t("numeric.error.step_percent") };
      const units = stepUnits(next, props.rules.min, props.rules.max);
      if (!Number.isFinite(units) || (next > 0 && units === 0))
        throw { message: t("numeric.error.step_precision") };
      next = units;
    }
    if (next !== (props.fields[name]?.value ?? 0)) await props.save({ [name]: next });
    if (drafts[name] === draft) drafts[name] = null;
  });
}

function revertSettings(): Promise<void> {
  return apply(async () => {
    if (props.revert) await props.revert();
    previewRevert.value = false;
    drafts.step = null;
    drafts.sensitivity = null;
  });
}

function saveScale(next: string | number): Promise<void> {
  const value = String(next);
  return apply(async () => {
    await props.save({ scale: value });
    scale.value = value;
  });
}
</script>

<template>
  <FloatingPanel :anchor="anchor" :title="title" position-key="numeric-settings" class="numeric-settings-popup"
    @dismiss="emit('dismiss', $event)">
    <template #header-actions>
      <button v-if="lock" class="param-lock wgui-ghost-btn" type="button" :disabled="pending"
        :title="t('param.lock')" :aria-label="t('param.lock')" @pointerdown.stop.prevent
        @click="lock()"><Lock :size="13" aria-hidden="true" /></button>
      <button v-if="revert" class="revert wgui-ghost-btn" type="button" :disabled="pending" :title="t('numeric.revert')"
        :aria-label="t('numeric.revert')" @pointerdown.stop.prevent
        @pointerenter="previewRevert = true" @pointerleave="previewRevert = false"
        @focus="previewRevert = true" @blur="previewRevert = false"
        @click="revertSettings">↺</button>
    </template>
    <div class="editor-settings" :aria-busy="pending">
      <template v-if="bounded">
        <label :class="{ 'revert-preview': hasRevertRange }" :title="setRange ? t('numeric.bounds_enter') : t('numeric.bounds_layout')">{{ t("numeric.min") }}
          <input :value="hasRevertRange && previewRange ? previewRange[0] : min" type="number" step="any"
            :readonly="!setRange" @input="min = ($event.target as HTMLInputElement).value" @keydown.enter.prevent="setRange && saveRange()" />
        </label>
        <label :class="{ 'revert-preview': hasRevertRange }" :title="setRange ? t('numeric.bounds_enter') : t('numeric.bounds_layout')">{{ t("numeric.max") }}
          <input :value="hasRevertRange && previewRange ? previewRange[1] : max" type="number" step="any"
            :readonly="!setRange" @input="max = ($event.target as HTMLInputElement).value" @keydown.enter.prevent="setRange && saveRange()" />
        </label>
      </template>
      <label :class="{ 'revert-preview': hasRevertStep }">{{ bounded ? t("numeric.step_percent") : t("numeric.step") }}
        <input :value="hasRevertStep ? previewDisplayed.step : (drafts.step ?? displayed.step)" type="number" min="0" :max="bounded ? 100 : undefined" step="any"
          @input="drafts.step = ($event.target as HTMLInputElement).value" @keydown.enter.prevent="saveNumber('step', $event.target as HTMLInputElement)"
          @blur="saveNumber('step', $event.target as HTMLInputElement)" />
      </label>
      <label v-if="bounded" :class="{ 'revert-preview': hasRevertScale }">{{ t("numeric.scale") }}
        <Select
          :model-value="hasRevertScale ? (previewDisplayed.canUseLog ? String(revertTargets?.scale ?? 'linear') : 'linear') : (canUseLog ? scale : 'linear')"
          :disabled="pending"
          :options="[
            { value: 'linear', label: t('numeric.scale.linear') },
            { value: 'log', label: t('numeric.scale.log'), disabled: !canUseLog },
          ]"
          @update:model-value="saveScale($event)"
        />
      </label>
      <label v-else :class="{ 'revert-preview': hasRevertSensitivity }" :title="t('numeric.sensitivity_title')">{{ t("numeric.sensitivity") }}
        <input :value="hasRevertSensitivity ? previewDisplayed.sensitivity : (drafts.sensitivity ?? displayed.sensitivity)" type="number" min="0" step="any"
          :placeholder="(hasRevertSensitivity ? previewDisplayed.axisSensitivity : displayed.axisSensitivity).length ? t('numeric.sensitivity_all_axes') : undefined"
          @input="drafts.sensitivity = ($event.target as HTMLInputElement).value" @keydown.enter.prevent="saveNumber('sensitivity', $event.target as HTMLInputElement)"
          @blur="saveNumber('sensitivity', $event.target as HTMLInputElement)" />
        <span v-if="(hasRevertSensitivity ? previewDisplayed.axisSensitivity : displayed.axisSensitivity).length" class="axis-sensitivity">
          <span v-for="(rate, index) in (hasRevertSensitivity ? previewDisplayed.axisSensitivity : displayed.axisSensitivity)" :key="axes[index]">{{ axes[index] }} {{ rate }}</span>
        </span>
      </label>
      <p v-if="error" class="error" role="alert">{{ error }}</p>
    </div>
  </FloatingPanel>
</template>
