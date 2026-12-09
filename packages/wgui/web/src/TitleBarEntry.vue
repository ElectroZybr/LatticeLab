<script setup>
import { ChevronRight, Plus } from "lucide-vue-next";
import { computed, inject, nextTick, ref, toDisplayString, useId } from "vue";
import { client } from "./client.js";
import { effectiveBind, formatShortcut, isMac } from "./controls/keybinds.js";
import { hasIcon } from "./icons.js";
import Icon from "./Icon.vue";
import { translate, useLocale } from "./locale.js";
import { actionAvailable, resolveActionArgs } from "./titleBarActions.js";
import TitleBarPopup from "./TitleBarPopup.vue";

const props = defineProps({
  entry: Object,
  context: { type: Object, default: () => ({ ready: true }) },
  section: Boolean,
});
const emit = defineEmits(["done"]);
const { t } = useLocale("wgui", "shell");
const pending = ref(false);
const error = ref("");
const submenu = inject("titleBarSubmenu", ref(null));
const values = inject("titleBarValues", new Map());
const id = useId();
const trigger = ref(null);
const itemEl = ref(null);
const popup = ref(null);
const expanded = computed(() => submenu.value === id);
const isSeparator = computed(() => Boolean(props.entry?.separator || props.entry?.kind === "separator"));
const isGroup = computed(() => props.entry?.kind === "group" || (!props.entry?.kind && Array.isArray(props.entry?.items)));
const isCommand = computed(() => props.entry?.kind === "command" || (!isSeparator.value && !isGroup.value &&
  !["action", "choice", "toggle"].includes(props.entry?.kind)));
const isClientChoice = computed(() => props.entry?.kind === "choice" && props.entry?.export === undefined);
const exportId = computed(() => ["choice", "toggle"].includes(props.entry?.kind) && props.entry?.export !== undefined
  ? props.entry.export : undefined);
const current = computed(() => isClientChoice.value ? props.entry.currentValue : values.get(exportId.value)?.value);
const linked = computed(() => exportId.value !== undefined ? values.get(exportId.value)?.link?.through : undefined);
const choices = computed(() => linked.value?.choices ?? props.entry.choices);
const choiceValueOf = (option) => (option && typeof option === "object" && "value" in option ? option.value : option);
const choiceLabelOf = (option) => (option && typeof option === "object" && "label" in option ? option.label : choiceValueOf(option));
const title = computed(() => {
  const { label, locale, fallback, labelArgs } = props.entry ?? {};
  if (!label) return "";
  if (!locale) return label;
  const translated = translate(locale.toLowerCase(), label, labelArgs);
  return translated === label && fallback ? fallback : translated;
});
const shortcut = computed(() => {
  if (props.entry?.bind && props.entry?.showBind !== false) {
    const view = itemEl.value?.ownerDocument?.defaultView ?? trigger.value?.ownerDocument?.defaultView ?? globalThis.window;
    return formatShortcut(effectiveBind(props.entry.bind), { mac: isMac(view) }) || "";
  }
  return props.entry?.shortcut ?? "";
});
const choiceValue = computed(() => {
  if (props.entry?.kind !== "choice" || current.value == null) return null;
  const match = choices.value?.find((opt) => JSON.stringify(choiceValueOf(opt)) === JSON.stringify(current.value));
  return toDisplayString(match !== undefined ? choiceLabelOf(match) : current.value);
});
const addTitle = computed(() => t("menu.add-instance", { name: title.value }));
const hasEntryIcon = computed(() => hasIcon(props.entry?.icon));
const unavailable = computed(() => {
  if (isClientChoice.value) return Boolean(props.entry?.disabled);
  return !props.context.ready ||
    !actionAvailable(props.entry.enabledBy, values.get(props.entry.enabledBy)?.value) ||
    (exportId.value !== undefined && (current.value === undefined || (linked.value && linked.value.state !== "ready")));
});
const disabled = computed(() => unavailable.value || pending.value);

const selected = (choice) => JSON.stringify(choiceValueOf(choice)) === JSON.stringify(current.value);

async function open() {
  submenu.value = id;
  await nextTick();
  if (props.entry?.kind === "choice") popup.value?.focusSelected();
  else popup.value?.focusEdge();
}

function back() {
  trigger.value?.focus();
  submenu.value = null;
}

async function submit(request) {
  if (disabled.value) return;
  pending.value = true;
  error.value = "";
  try {
    await request();
  } catch (failure) {
    error.value = failure.message;
  } finally {
    pending.value = false;
  }
}

function invoke(command) {
  return submit(async () => {
    const merged = props.entry?.context ? { ...props.context, ...props.entry.context } : props.context;
    const resolved = resolveActionArgs(command.args, merged);
    const args = command.passWindow ? [...resolved, merged.windowName] : resolved;
    await client.request("invoke", { id: command.export, args });
    emit("done", command);
  });
}

function runCommand() {
  if (props.entry?.disabled || pending.value) return;
  const handler = typeof props.entry?.run === "function" ? props.entry.run : props.entry?.action;
  emit("done", props.entry);
  handler?.(props.entry?.context ? { ...props.context, ...props.entry.context } : props.context);
}

function apply(option) {
  const value = choiceValueOf(option);
  if (isClientChoice.value) {
    if (props.entry?.disabled || pending.value) return;
    emit("done", props.entry);
    props.entry.run?.(value);
    return;
  }
  return submit(() => {
    const source = linked.value?.source;
    let payload = value;
    if (source === undefined && typeof payload === "string" && payload.startsWith("&")) payload = `\\${payload}`;
    return client.request(source === undefined ? "set" : "setLinked", { id: props.entry.export, source, value: payload });
  });
}
</script>

<template>
  <div v-if="isSeparator" class="titlebar-menu-separator" role="separator" />
  <div v-else-if="isGroup && section && !entry.submenu" class="titlebar-menu-section" role="group" :aria-label="title || undefined">
    <TitleBarEntry v-for="(item, index) in entry.items" :key="item.id ?? `${index}-${item.label ?? 'sep'}`"
      :entry="item" :context="context" @done="emit('done', $event)" />
  </div>
  <template v-else-if="isGroup || entry.kind === 'choice'">
    <button ref="trigger" type="button" class="titlebar-submenu-trigger" :aria-expanded="expanded" :aria-controls="id"
      :disabled="Boolean(entry.disabled) || (!isGroup && !isClientChoice && !context.ready)" @click="open" @keydown.right.stop.prevent="open">
      <Icon v-if="hasEntryIcon" :name="entry.icon" :size="14" />
      <span class="titlebar-menu-item-label">{{ title }}</span>
      <span v-if="entry.kind === 'choice'" class="titlebar-choice-value" :title="choiceValue">{{ choiceValue }}</span>
      <ChevronRight :size="13" aria-hidden="true" />
    </button>
    <TitleBarPopup v-if="expanded" :id="id" ref="popup" :anchor="trigger" side @back="back" @dismiss="submenu = null">
      <template v-if="isGroup">
        <TitleBarEntry v-for="(item, index) in entry.items" :key="item.id ?? `${index}-${item.label ?? 'sep'}`"
          :entry="item" :context="context" @done="emit('done', $event)" />
      </template>
      <template v-else>
        <button v-for="choice in choices" :key="JSON.stringify(choiceValueOf(choice))" type="button" class="titlebar-menu-choice"
          :disabled="unavailable" :aria-disabled="pending || undefined" :aria-pressed="selected(choice)" @click="apply(choice)">
          <span>{{ choiceLabelOf(choice) }}</span>
        </button>
      </template>
      <div v-if="error" class="titlebar-menu-error" role="alert">{{ error }}</div>
    </TitleBarPopup>
  </template>
  <template v-else-if="isCommand">
    <button ref="itemEl" type="button" :class="{ danger: entry.tone === 'danger' || entry.danger }"
      :role="entry.checked === undefined ? 'menuitem' : 'menuitemcheckbox'"
      :aria-checked="entry.checked === undefined ? undefined : Boolean(entry.checked)"
      :aria-pressed="entry.checked === undefined ? undefined : Boolean(entry.checked)"
      :disabled="Boolean(entry.disabled) || pending" @click="runCommand">
      <Icon v-if="hasEntryIcon" :name="entry.icon" :size="14" />
      <span class="titlebar-menu-item-label">{{ title }}</span>
      <span v-if="shortcut" class="titlebar-menu-shortcut">{{ shortcut }}</span>
    </button>
  </template>
  <template v-else>
    <div v-if="entry.kind === 'action'" ref="itemEl" class="titlebar-menu-action">
      <button type="button" :class="{ danger: entry.tone === 'danger' }" :disabled="disabled" @click="invoke(entry)">
        <Icon v-if="hasEntryIcon" :name="entry.icon" :size="14" />
        <span class="titlebar-menu-item-label">{{ title }}</span>
        <span v-if="shortcut" class="titlebar-menu-shortcut">{{ shortcut }}</span>
      </button>
      <button v-if="entry.add" type="button" class="titlebar-menu-add" :disabled="disabled"
        :title="addTitle" :aria-label="addTitle" @click="invoke(entry.add)">
        <Plus :size="14" aria-hidden="true" />
      </button>
    </div>
    <button v-else ref="itemEl" type="button" role="switch" :aria-checked="Boolean(current)"
      :disabled="unavailable" :aria-disabled="pending || undefined" @click="apply(!current)">
      <Icon v-if="hasEntryIcon" :name="entry.icon" :size="14" />
      <span class="titlebar-menu-item-label">{{ title }}</span>
      <span v-if="shortcut" class="titlebar-menu-shortcut">{{ shortcut }}</span>
      <span class="wgui-switch" :class="{ on: Boolean(current) }" aria-hidden="true"><span class="wgui-switch-thumb" /></span>
    </button>
    <div v-if="error" class="titlebar-menu-error" role="alert">{{ error }}</div>
  </template>
</template>
