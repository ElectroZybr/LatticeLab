<script setup lang="ts">
import { ChevronDown, ChevronRight } from "lucide-vue-next";
import { computed, nextTick, onBeforeUnmount, ref, useId, watch } from "vue";
import MenuPopup from "../../TitleBarPopup.vue";
import type { UnitMetadata, UnitOption, UnitPick, UnitPrefix, UnitSelection } from "./types.ts";

interface MenuPopupHandle {
  el?: HTMLElement | null;
  submenu: string | null;
  focusSelected?: () => void;
}

const props = defineProps<{
  unit: UnitMetadata;
  selected: UnitSelection;
  label: string;
}>();

const emit = defineEmits<{
  select: [pick: UnitPick];
}>();

const id = useId();
const open = ref(false);
const trigger = ref<HTMLElement | null>(null);
const menu = ref<MenuPopupHandle | null>(null);
const subMenu = ref<MenuPopupHandle | null>(null);
const unitButtons = new Map<string, HTMLElement>();

const hostDocument = computed(() => trigger.value?.ownerDocument ?? document);
const owner = computed(() => trigger.value?.closest<HTMLElement>("[data-wgui-package]") ?? null);
const units = computed(() => props.unit.units ?? []);
const singleUnit = computed(() => (units.value.length === 1 ? units.value[0] ?? null : null));
const title = computed(() => {
  const base = `${props.selected.name} (${props.unit.quantity ?? ""})`;
  return props.unit.unknown ? `${base} — unknown unit` : base;
});

const subId = (symbol: string): string => `${id}-${symbol}`;
const activeSubUnit = computed<UnitOption | null>(() => {
  const active = menu.value?.submenu;
  return active ? units.value.find((u) => subId(u.symbol) === active && u.families?.length) ?? null : null;
});

function prefixGroups(unitObj: UnitOption): Array<{ family: string; items: UnitPrefix[] }> {
  const all = props.unit.prefixes ?? [];
  const groups: Array<{ family: string; items: UnitPrefix[] }> = [];
  for (const family of unitObj.families ?? []) {
    const items = all.filter((p) => p.family === family);
    if (items.length) groups.push({ family, items: [...items] });
  }
  if (groups.length) {
    const first = groups[0]!.items;
    const at = first.findIndex((p) => p.scale > 1);
    first.splice(at < 0 ? first.length : at, 0, { symbol: "", display: "", name: "", scale: 1 });
  }
  return groups;
}

function setUnitButton(symbol: string, el: unknown): void {
  if (el instanceof HTMLElement) unitButtons.set(symbol, el);
  else unitButtons.delete(symbol);
}

function close(restoreFocus = false): void {
  if (!open.value) return;
  open.value = false;
  if (restoreFocus) trigger.value?.focus({ preventScroll: true });
}

async function toggle(): Promise<void> {
  if (open.value) {
    close(true);
    return;
  }
  open.value = true;
  await nextTick();
  menu.value?.focusSelected?.();
}

async function openSubmenu(unitObj: UnitOption): Promise<void> {
  if (!menu.value || !unitObj.families?.length) return;
  menu.value.submenu = subId(unitObj.symbol);
  await nextTick();
  subMenu.value?.focusSelected?.();
}

function clearSubmenu(): void {
  if (menu.value) menu.value.submenu = null;
}

function closeSubmenu(): void {
  const sym = activeSubUnit.value?.symbol;
  clearSubmenu();
  if (sym) unitButtons.get(sym)?.focus({ preventScroll: true });
}

function pick(base: string, prefix = ""): void {
  emit("select", { base, prefix });
  close(true);
}

let cleanupOutside: (() => void) | null = null;
function detachOutside(): void {
  cleanupOutside?.();
  cleanupOutside = null;
}

watch(open, (isOpen) => {
  detachOutside();
  if (!isOpen) return;
  const view = hostDocument.value.defaultView;
  const onPointerDown = (event: PointerEvent) => {
    const path = event.composedPath();
    if (
      (trigger.value && path.includes(trigger.value)) ||
      (menu.value?.el && path.includes(menu.value.el)) ||
      (subMenu.value?.el && path.includes(subMenu.value.el))
    ) return;
    close(false);
  };
  const onBlur = () => close(false);
  view?.addEventListener("pointerdown", onPointerDown, true);
  view?.addEventListener("blur", onBlur);
  cleanupOutside = () => {
    view?.removeEventListener("pointerdown", onPointerDown, true);
    view?.removeEventListener("blur", onBlur);
  };
});

onBeforeUnmount(detachOutside);
</script>

<template>
  <button
    ref="trigger"
    type="button"
    class="param-unit"
    data-focus-slot="unit"
    aria-haspopup="menu"
    :aria-expanded="open"
    :aria-controls="open ? id : undefined"
    :aria-label="label"
    :title="title"
    @click="toggle"
    @keydown.enter.prevent.stop="toggle"
    @keydown.space.prevent.stop="toggle"
  >
    <span class="param-unit-label">{{ selected.symbol }}</span>
    <ChevronDown :size="11" class="param-unit-chevron" aria-hidden="true" />
  </button>
  <Teleport v-if="open" :to="hostDocument.body">
    <MenuPopup
      :id="id"
      ref="menu"
      class="unit-menu-list"
      :data-wgui-package="owner?.dataset.wguiPackage"
      :anchor="trigger ?? undefined"
      @back="close(true)"
      @dismiss="close(false)"
    >
      <template v-if="singleUnit">
        <div class="titlebar-menu-label">{{ singleUnit.name }}</div>
        <template v-for="(group, groupIndex) in prefixGroups(singleUnit)" :key="group.family">
          <div v-if="groupIndex > 0" class="unit-menu-sep" role="separator" />
          <button
            v-for="p in group.items"
            :key="p.symbol"
            type="button"
            class="titlebar-menu-choice"
            :aria-pressed="selected.prefix === p.symbol"
            @click="pick(singleUnit.symbol, p.symbol)"
          >
            <span>{{ p.display }}{{ singleUnit.display }}</span>
            <span v-if="p.name" class="unit-option-name">{{ p.name }}</span>
          </button>
        </template>
      </template>
      <template v-else>
        <template v-for="u in units" :key="u.symbol">
          <button
            v-if="u.families?.length"
            :ref="(el) => setUnitButton(u.symbol, el)"
            type="button"
            class="titlebar-submenu-trigger"
            :title="u.name"
            :aria-expanded="activeSubUnit?.symbol === u.symbol"
            :aria-controls="subId(u.symbol)"
            :aria-pressed="selected.base === u.symbol"
            @click="pick(u.symbol, '')"
            @keydown.right.stop.prevent="openSubmenu(u)"
          >
            <span>{{ u.display }}</span>
            <span v-if="selected.base === u.symbol && selected.prefix" class="titlebar-choice-value">{{ selected.symbol }}</span>
            <ChevronRight :size="13" aria-hidden="true" />
          </button>
          <button
            v-else
            type="button"
            class="titlebar-menu-choice"
            :title="u.name"
            :aria-pressed="selected.base === u.symbol"
            @click="pick(u.symbol, '')"
          >
            <span>{{ u.display }}</span>
          </button>
        </template>
        <MenuPopup
          v-if="activeSubUnit"
          :id="subId(activeSubUnit.symbol)"
          :key="activeSubUnit.symbol"
          ref="subMenu"
          class="unit-menu-list"
          :anchor="unitButtons.get(activeSubUnit.symbol)"
          side
          @back="closeSubmenu"
          @dismiss="clearSubmenu"
        >
          <template v-for="(group, groupIndex) in prefixGroups(activeSubUnit)" :key="group.family">
            <div v-if="groupIndex > 0" class="unit-menu-sep" role="separator" />
            <button
              v-for="p in group.items"
              :key="p.symbol"
              type="button"
              class="titlebar-menu-choice"
              :aria-pressed="selected.base === activeSubUnit.symbol && selected.prefix === p.symbol"
              @click="pick(activeSubUnit.symbol, p.symbol)"
            >
              <span>{{ p.display }}{{ activeSubUnit.display }}</span>
              <span v-if="p.name" class="unit-option-name">{{ p.name }}</span>
            </button>
          </template>
        </MenuPopup>
      </template>
    </MenuPopup>
  </Teleport>
</template>
