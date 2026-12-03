<script setup>
import { computed, reactive, ref, watch } from "vue";
import { dragSensitivity, dragStep, FloatingPanel, formatValue, stepUnits } from "wgui";
import { axes, isScalar, paramSliderStep } from "./paramInput.js";

const props = defineProps({
  anchor: Object, title: String, type: String, rules: Object, value: [Number, Array], settings: Object, fields: Object,
  save: Function, setRange: Function, revert: Function,
});
const emit = defineEmits(["dismiss"]);
const scale = ref(props.fields.scale?.value ?? "linear");
const min = ref(props.rules.min ?? "");
const max = ref(props.rules.max ?? "");
const pending = ref(false);
const error = ref(null);
const bounded = computed(() => isScalar(props.type) && props.rules.min != null && props.rules.max != null);
const canUseLog = computed(() => props.rules.min > 0 && props.rules.min < props.rules.max);
const drafts = reactive({ step: null, sensitivity: null });
const displayed = computed(() => {
  const integer = props.type === "int";
  const step = bounded.value ? paramSliderStep(props.rules, props.settings, integer) :
    dragStep(props.settings, integer);
  const components = Array.isArray(props.value) ? props.value : [props.value];
  const sensitivities = components.map((value) => dragSensitivity(value, props.settings, integer));
  const commonSensitivity = sensitivities.every((value) => value === sensitivities[0]) ? sensitivities[0] : null;
  return {
    step: formatValue(step, "float"),
    sensitivity: formatValue(commonSensitivity, "float"),
    axisSensitivity: commonSensitivity === null ? sensitivities.map((value) => formatValue(value, "float")) : [],
  };
});

watch([() => props.rules.min, () => props.rules.max], ([lower, upper]) => {
  min.value = lower ?? "";
  max.value = upper ?? "";
});
watch(() => props.fields.scale?.value, (value) => { scale.value = value ?? "linear"; });

async function apply(work) {
  if (pending.value) return;
  pending.value = true;
  error.value = null;
  try {
    await work();
  } catch (failure) {
    error.value = failure.message;
  } finally {
    pending.value = false;
  }
}

function saveRange() {
  return apply(async () => {
    const from = Number(min.value), to = Number(max.value);
    if (min.value === "" || max.value === "" || !Number.isFinite(from) || !Number.isFinite(to) || from > to)
      throw { message: "Укажите минимум и максимум в порядке возрастания" };
    if (props.type === "int" && (!Number.isSafeInteger(from) || !Number.isSafeInteger(to)))
      throw { message: "У целого параметра границы должны быть целыми" };
    if (from !== props.rules.min || to !== props.rules.max) await props.setRange([from, to]);
  });
}

function saveNumber(name, input) {
  const draft = drafts[name];
  if (draft === null) return;
  return apply(async () => {
    let next = Number(draft);
    if (input.validity.badInput || !Number.isFinite(next) || next < 0)
      throw { message: "Введите неотрицательное число" };
    if (draft !== "" && displayed.value[name] !== "" && next === Number(displayed.value[name])) {
      drafts[name] = null;
      return;
    }
    if (name === "step" && bounded.value) {
      if (next > 100) throw { message: "Шаг должен быть от 0 до 100 %" };
      const units = stepUnits(next, props.rules.min, props.rules.max);
      if (!Number.isFinite(units) || (next > 0 && units === 0))
        throw { message: "Этот шаг выходит за точность параметра" };
      next = units;
    }
    if (next !== (props.fields[name]?.value ?? 0)) await props.save({ [name]: next });
    if (drafts[name] === draft) drafts[name] = null;
  });
}

function revertSettings() {
  return apply(async () => {
    await props.revert();
    drafts.step = null;
    drafts.sensitivity = null;
  });
}

function saveScale(next) {
  return apply(async () => {
    await props.save({ scale: next });
    scale.value = next;
  });
}
</script>

<template>
  <FloatingPanel :anchor="anchor" :title="title" position-key="numeric-settings" class="numeric-settings-popup"
    @dismiss="emit('dismiss', $event)">
    <template #header-actions>
      <button v-if="revert" class="revert" type="button" :disabled="pending" title="Вернуть настройки редактора из конфига"
        aria-label="Вернуть настройки редактора из конфига" @pointerdown.stop.prevent @click="revertSettings">↺</button>
    </template>
    <div class="editor-settings" :aria-busy="pending">
      <template v-if="bounded">
        <label :title="setRange ? 'Применить границы по Enter' : 'Граница текущей раскладки'">Мин
          <input v-model.number="min" type="number" step="any" :readonly="!setRange" @keydown.enter.prevent="setRange && saveRange()" />
        </label>
        <label :title="setRange ? 'Применить границы по Enter' : 'Граница текущей раскладки'">Макс
          <input v-model.number="max" type="number" step="any" :readonly="!setRange" @keydown.enter.prevent="setRange && saveRange()" />
        </label>
      </template>
      <label>{{ bounded ? "Шаг, %" : "Шаг" }}
        <input :value="drafts.step ?? displayed.step" type="number" min="0" :max="bounded ? 100 : undefined" step="any"
          @input="drafts.step = $event.target.value" @keydown.enter.prevent="saveNumber('step', $event.target)"
          @blur="saveNumber('step', $event.target)" />
      </label>
      <label v-if="bounded">Шкала
        <select :value="canUseLog ? scale : 'linear'" :disabled="pending" @change="saveScale($event.target.value)">
          <option value="linear">Линейная</option>
          <option value="log" :disabled="!canUseLog">Логарифмическая</option>
        </select>
      </label>
      <label v-else title="Изменение значения за пиксель">Чувствительность
        <input :value="drafts.sensitivity ?? displayed.sensitivity" type="number" min="0" step="any"
          :placeholder="displayed.axisSensitivity.length ? 'Задать для всех осей' : undefined"
          @input="drafts.sensitivity = $event.target.value" @keydown.enter.prevent="saveNumber('sensitivity', $event.target)"
          @blur="saveNumber('sensitivity', $event.target)" />
        <span v-if="displayed.axisSensitivity.length" class="axis-sensitivity">
          <span v-for="(rate, index) in displayed.axisSensitivity" :key="axes[index]">{{ axes[index] }} {{ rate }}</span>
        </span>
      </label>
      <p v-if="error" class="error" role="alert">{{ error }}</p>
    </div>
  </FloatingPanel>
</template>
