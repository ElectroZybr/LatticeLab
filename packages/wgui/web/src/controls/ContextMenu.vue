<script setup>
import { Check } from "lucide-vue-next";
import { computed, nextTick, ref, watch } from "vue";
import { useLocale } from "../locale.js";
import { boundaryMenuIndex, nextMenuIndex, normalizeMenuItems, placeMenu } from "./contextMenu.js";

defineOptions({ inheritAttrs: false });

const props = defineProps({
  x: { type: Number, required: true },
  y: { type: Number, required: true },
  items: { type: Array, required: true },
  target: { type: Object, default: null },
  label: { type: String, default: "" },
  minWidth: { type: Number, default: null },
  initialIndex: { type: Number, default: -1 },
  anchor: { type: Object, default: null },
});
const emit = defineEmits(["select", "dismiss"]);

const { t } = useLocale("wgui", "controls");
const menu = ref(null);
const position = ref(null);
const activeIndex = ref(-1);

const normalized = computed(() => normalizeMenuItems(props.items));
const hasChecks = computed(() => normalized.value.some((item) => !item.separator && item.checked !== undefined));
const hostDocument = computed(() => {
  if (props.target?.ownerDocument) return props.target.ownerDocument;
  if (props.target?.body) return props.target;
  return props.target?.document ?? document;
});
const owner = computed(() => props.target?.closest?.("[data-wgui-package]") ?? null);

function fit() {
  if (!menu.value) return;
  const doc = menu.value.ownerDocument;
  const rect = menu.value.getBoundingClientRect();
  const viewport = { width: doc.documentElement.clientWidth, height: doc.documentElement.clientHeight };
  const next = placeMenu(props.x, props.y, rect, viewport);
  if (next.left !== position.value?.left || next.top !== position.value?.top) position.value = next;
}

function activate(item) {
  if (!item || item.separator || item.disabled) return;
  emit("select", item);
  emit("dismiss", "select");
  item.action?.();
}

function handleOutside(event) {
  const path = event.composedPath();
  if (!menu.value || path.includes(menu.value)) return;
  if (props.anchor && path.includes(props.anchor)) return;
  emit("dismiss", "outside");
}

function handleKeys(event) {
  if (event.key === "Escape") {
    event.preventDefault();
    event.stopPropagation();
    emit("dismiss", "escape");
    return;
  }
  if (event.key === "Tab") {
    emit("dismiss", "tab");
    return;
  }
  if (event.key === "ArrowDown" || event.key === "ArrowUp") {
    event.preventDefault();
    event.stopPropagation();
    activeIndex.value = nextMenuIndex(normalized.value, activeIndex.value, event.key === "ArrowDown" ? 1 : -1);
    return;
  }
  if (event.key === "Home" || event.key === "End") {
    event.preventDefault();
    event.stopPropagation();
    activeIndex.value = boundaryMenuIndex(normalized.value, event.key === "End");
    return;
  }
  if ((event.key === "Enter" || event.key === " ") && activeIndex.value >= 0) {
    event.preventDefault();
    event.stopPropagation();
    activate(normalized.value[activeIndex.value]);
  }
}

watch([() => props.x, () => props.y, normalized, () => props.initialIndex], () => {
  const candidate = normalized.value[props.initialIndex];
  activeIndex.value = candidate && !candidate.separator && !candidate.disabled ? props.initialIndex : -1;
  position.value = null;
  void nextTick(fit);
}, { immediate: true });

watch(activeIndex, () => {
  menu.value?.querySelector?.(".wgui-context-menu-item.active")?.scrollIntoView?.({ block: "nearest" });
}, { flush: "post" });

watch([menu, hostDocument], ([element, doc], _, onCleanup) => {
  if (!element || !doc) return;
  const view = doc.defaultView;
  const dismissResize = () => emit("dismiss", "resize");
  const dismissBlur = () => emit("dismiss", "blur");
  view?.addEventListener("pointerdown", handleOutside, true);
  if (view && view !== window) window.addEventListener("pointerdown", handleOutside, true);
  view?.addEventListener("keydown", handleKeys, true);
  view?.addEventListener("blur", dismissBlur);
  view?.addEventListener("resize", dismissResize);
  const observer = view ? new view.ResizeObserver(fit) : null;
  observer?.observe(element, { box: "border-box" });
  void nextTick(fit);
  onCleanup(() => {
    observer?.disconnect();
    view?.removeEventListener("pointerdown", handleOutside, true);
    if (view && view !== window) window.removeEventListener("pointerdown", handleOutside, true);
    view?.removeEventListener("keydown", handleKeys, true);
    view?.removeEventListener("blur", dismissBlur);
    view?.removeEventListener("resize", dismissResize);
  });
}, { flush: "post" });
</script>

<template>
  <Teleport :to="hostDocument.body">
    <div
      ref="menu"
      v-bind="$attrs"
      class="wgui-context-menu"
      :data-wgui-package="owner?.dataset.wguiPackage"
      :data-wgui-panel="owner?.dataset.wguiPanel"
      role="menu"
      :aria-label="label || t('context_menu.aria')"
      :style="[
        position ? { left: `${position.left}px`, top: `${position.top}px` } : { left: `${x}px`, top: `${y}px`, visibility: 'hidden' },
        minWidth ? { minWidth: `${minWidth}px` } : null,
      ]"
      @mousedown.prevent
      @contextmenu.prevent.stop
    >
      <template v-for="(item, index) in normalized" :key="item.id ?? `${index}-${item.label ?? 'sep'}`">
        <div v-if="item.separator" class="wgui-context-menu-separator" role="separator" />
        <button
          v-else
          type="button"
          class="wgui-context-menu-item"
          :class="{ active: index === activeIndex, danger: item.danger }"
          role="menuitem"
          tabindex="-1"
          :disabled="item.disabled"
          :aria-disabled="item.disabled || undefined"
          @pointerenter="activeIndex = item.disabled ? -1 : index"
          @pointerleave="activeIndex === index && (activeIndex = -1)"
          @click="activate(item)"
        >
          <span v-if="hasChecks" class="wgui-context-menu-check" aria-hidden="true">
            <Check v-if="item.checked" :size="13" />
          </span>
          <span class="wgui-context-menu-label">{{ item.label }}</span>
          <span v-if="item.shortcut" class="wgui-context-menu-shortcut">{{ item.shortcut }}</span>
        </button>
      </template>
    </div>
  </Teleport>
</template>
