<script setup>
import { ChevronRight, Plus } from "lucide-vue-next";
import { computed, inject, nextTick, ref, toDisplayString, useId } from "vue";
import { client } from "./client.js";
import { hasIcon } from "./icons.js";
import Icon from "./Icon.vue";
import { translate, useLocale } from "./locale.js";
import { actionAvailable, resolveActionArgs } from "./titleBarActions.js";
import TitleBarPopup from "./TitleBarPopup.vue";

const props = defineProps({ entry: Object, context: Object, section: Boolean });
const emit = defineEmits(["done"]);
const { t } = useLocale("wgui", "shell");
const pending = ref(false);
const error = ref("");
const submenu = inject("titleBarSubmenu");
const values = inject("titleBarValues");
const id = useId();
const trigger = ref(null);
const popup = ref(null);
const expanded = computed(() => submenu.value === id);
const exportId = computed(() => ["choice", "toggle"].includes(props.entry.kind) ? props.entry.export : undefined);
const current = computed(() => values.get(exportId.value)?.value);
const linked = computed(() => values.get(exportId.value)?.link?.through);
const choices = computed(() => linked.value?.choices ?? props.entry.choices);
const title = computed(() => {
  const { label, locale, fallback } = props.entry;
  if (!locale) return label;
  const translated = translate(locale.toLowerCase(), label);
  return translated === label && fallback ? fallback : translated;
});
const choiceValue = computed(() => props.entry.kind === "choice" && current.value != null
  ? toDisplayString(current.value) : null);
const addTitle = computed(() => t("menu.add-instance", { name: title.value }));
const hasEntryIcon = computed(() => hasIcon(props.entry.icon));
const unavailable = computed(() => !props.context.ready ||
  !actionAvailable(props.entry.enabledBy, values.get(props.entry.enabledBy)?.value) ||
  (exportId.value !== undefined && (current.value === undefined || (linked.value && linked.value.state !== "ready"))));
const disabled = computed(() => unavailable.value || pending.value);

const selected = (choice) => JSON.stringify(choice) === JSON.stringify(current.value);

async function open() {
  submenu.value = id;
  await nextTick();
  popup.value?.focusEdge();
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
    const resolved = resolveActionArgs(command.args, props.context);
    const args = command.passWindow ? [...resolved, props.context.windowName] : resolved;
    await client.request("invoke", { id: command.export, args });
    emit("done");
  });
}

function apply(value) {
  return submit(() => {
    const source = linked.value?.source;
    if (source === undefined && typeof value === "string" && value.startsWith("&")) value = `\\${value}`;
    return client.request(source === undefined ? "set" : "setLinked", { id: props.entry.export, source, value });
  });
}
</script>

<template>
  <div v-if="entry.kind === 'group' && section && !entry.submenu" class="titlebar-menu-section">
    <div class="titlebar-menu-label">{{ title }}</div>
    <TitleBarEntry v-for="item in entry.items" :key="item.id" :entry="item" :context="context"
      @done="emit('done')" />
  </div>
  <template v-else-if="entry.kind === 'group' || entry.kind === 'choice'">
    <button ref="trigger" type="button" class="titlebar-submenu-trigger" :aria-expanded="expanded" :aria-controls="id"
      :disabled="!context.ready" @click="open" @keydown.right.stop.prevent="open">
      <span>{{ title }}</span>
      <span v-if="entry.kind === 'choice'" class="titlebar-choice-value" :title="choiceValue">{{ choiceValue }}</span>
      <ChevronRight :size="13" aria-hidden="true" />
    </button>
    <TitleBarPopup v-if="expanded" :id="id" ref="popup" :anchor="trigger" side @back="back" @dismiss="submenu = null">
      <template v-if="entry.kind === 'group'">
        <TitleBarEntry v-for="item in entry.items" :key="item.id" :entry="item" :context="context"
          @done="emit('done')" />
      </template>
      <template v-else>
        <button v-for="choice in choices" :key="JSON.stringify(choice)" type="button" class="titlebar-menu-choice"
          :disabled="unavailable" :aria-disabled="pending || undefined" :aria-pressed="selected(choice)" @click="apply(choice)">
          <span>{{ choice }}</span>
        </button>
      </template>
      <div v-if="error" class="titlebar-menu-error" role="alert">{{ error }}</div>
    </TitleBarPopup>
  </template>
  <template v-else>
    <div v-if="entry.kind === 'action'" class="titlebar-menu-action">
      <button type="button" :disabled="disabled" @click="invoke(entry)">
        <Icon v-if="hasEntryIcon" :name="entry.icon" :size="14" />
        {{ title }}
      </button>
      <button v-if="entry.add" type="button" class="titlebar-menu-add" :disabled="disabled"
        :title="addTitle" :aria-label="addTitle" @click="invoke(entry.add)">
        <Plus :size="14" aria-hidden="true" />
      </button>
    </div>
    <button v-else type="button" role="switch" :aria-checked="Boolean(current)" :disabled="disabled" @click="apply(!current)">
      <span>{{ title }}</span>
      <span class="wgui-switch" :class="{ on: Boolean(current) }" aria-hidden="true"><span class="wgui-switch-thumb" /></span>
    </button>
    <div v-if="error" class="titlebar-menu-error" role="alert">{{ error }}</div>
  </template>
</template>
