<script setup>
import { onBeforeUnmount, onMounted, provide, ref, watch } from "vue";
import { placeMenu } from "./controls/contextMenu.js";

const props = defineProps({
  anchor: { type: Object, default: null },
  x: { type: Number, default: null },
  y: { type: Number, default: null },
  minWidth: { type: Number, default: null },
  role: { type: String, default: "menu" },
  label: { type: String, default: "" },
  side: Boolean,
});
const emit = defineEmits(["back", "dismiss"]);
const popup = ref(null);
const submenu = ref(null);
provide("titleBarSubmenu", submenu);

let view;
let observer;
let hover;
let pointer;

function fit() {
  if (!popup.value) return;
  const viewport = popup.value.ownerDocument.documentElement;
  if (!props.anchor) {
    popup.value.style.maxHeight = `${Math.max(80, viewport.clientHeight - 8)}px`;
    const rect = popup.value.getBoundingClientRect();
    const { left, top } = placeMenu(props.x ?? 0, props.y ?? 0, rect, {
      width: viewport.clientWidth,
      height: viewport.clientHeight,
    });
    popup.value.style.left = `${left}px`;
    popup.value.style.top = `${top}px`;
    return;
  }
  if (!props.anchor.isConnected) return;
  const anchor = props.anchor.getBoundingClientRect();
  let left = anchor.left;
  let top = anchor.bottom;
  if (!props.side) {
    popup.value.style.maxHeight = "";
    const below = Math.max(0, viewport.clientHeight - anchor.bottom);
    const above = Math.max(0, anchor.top);
    const naturalHeight = popup.value.scrollHeight;
    if (below < naturalHeight && above > below) {
      popup.value.style.maxHeight = `${above}px`;
      top = anchor.top - Math.min(naturalHeight, above);
    } else {
      popup.value.style.maxHeight = `${below}px`;
    }
  }
  const { width, height } = popup.value.getBoundingClientRect();
  if (props.side) {
    const parent = props.anchor.closest(".titlebar-menu-list").getBoundingClientRect();
    if (anchor.bottom <= parent.top || anchor.top >= parent.bottom) {
      emit("dismiss");
      return;
    }
    const rightSpace = viewport.clientWidth - parent.right;
    const leftSpace = parent.left;
    left = rightSpace >= width || rightSpace >= leftSpace ? parent.right : parent.left - width;
    const style = popup.value.ownerDocument.defaultView.getComputedStyle(popup.value);
    top = anchor.top - (parseFloat(style.borderTopWidth) || 0) - (parseFloat(style.paddingTop) || 0);
  }
  popup.value.style.left = `${Math.max(0, Math.min(left, viewport.clientWidth - width))}px`;
  popup.value.style.top = `${Math.max(0, Math.min(top, viewport.clientHeight - height))}px`;
}

function rows() {
  return popup.value
    ? [...popup.value.querySelectorAll("button:not(:disabled)")].filter((row) =>
      row.closest(".titlebar-menu-list") === popup.value)
    : [];
}

function menuRows() {
  return [...Map.groupBy(rows(), (button) => button.closest(".titlebar-menu-action") ?? button).values()];
}

function focusButton(target) {
  if (!target) return false;
  target.focus({ preventScroll: true });
  target.scrollIntoView?.({ block: "nearest" });
  return true;
}

function focusEdge(direction = 1) {
  focusButton(menuRows().at(direction > 0 ? 0 : -1)?.[0]);
}

function focusIndex(index) {
  return focusButton(rows()[index]);
}

function focusSelected() {
  const buttons = rows();
  const current = buttons.find((button) => button.getAttribute("aria-pressed") === "true" || button.getAttribute("aria-checked") === "true");
  focusButton(current ?? buttons[0]);
}

function navigate(direction) {
  view.clearTimeout(hover);
  const items = menuRows();
  const active = popup.value.ownerDocument.activeElement;
  const index = items.findIndex((row) => row.includes(active));
  if (index === 0 && direction < 0) {
    emit("back");
    return;
  }
  const next = items[index < 0 ? (direction > 0 ? 0 : items.length - 1) : index + direction];
  if (!next) return;
  submenu.value = null;
  const column = items[index]?.indexOf(active) ?? 0;
  focusButton(next[column] ?? next[0]);
}

function navigateAcross(direction) {
  const active = popup.value.ownerDocument.activeElement;
  const row = menuRows().find((items) => items.includes(active));
  if (row && focusButton(row[row.indexOf(active) + direction])) return;
  if (direction < 0 && props.side) emit("back");
}

function movingTowardSubmenu(event) {
  if (!pointer || submenu.value === null) return false;
  const opened = popup.value.ownerDocument.getElementById(submenu.value);
  if (!opened) return false;
  const bounds = opened.getBoundingClientRect();
  const { clientX: x, clientY: y } = event;
  if (x >= bounds.left && x <= bounds.right) return false;
  const edge = x < bounds.left ? bounds.left : bounds.right;
  const dx = x - pointer.x;
  if ((edge - x) * dx <= 0) return false;
  const crossingY = y + (y - pointer.y) * (edge - x) / dx;
  return crossingY >= bounds.top && crossingY <= bounds.bottom;
}

function point(event) {
  if (event.pointerType !== "mouse") return;
  if (event.target.closest(".titlebar-menu-list") !== popup.value) {
    pointer = undefined;
    view.clearTimeout(hover);
    return;
  }
  const row = event.target.closest("button");
  if (row?.contains(event.relatedTarget)) return;
  const next = row && !row.disabled ? row.getAttribute("aria-controls") : null;
  view.clearTimeout(hover);
  if (next === submenu.value) return;
  // Only defer switching when the pointer is crossing a row on its way into the open submenu.
  if (movingTowardSubmenu(event)) hover = view.setTimeout(() => { submenu.value = next; }, 140);
  else submenu.value = next;
}

function trackPointer(event) {
  if (event.pointerType === "mouse" && event.target.closest(".titlebar-menu-list") === popup.value)
    pointer = { x: event.clientX, y: event.clientY };
}

function leave(event) {
  const menu = popup.value;
  const anchor = props.anchor;
  if (!menu || menu.contains(event.relatedTarget) || anchor?.contains(event.relatedTarget)) return;
  pointer = undefined;
  view.clearTimeout(hover);
  const doc = menu.ownerDocument;
  if (!anchor || event.pointerType !== "mouse" || doc.documentElement.dataset.inputMode === "keyboard") return;
  if (menu.contains(doc.activeElement)) anchor.focus({ preventScroll: true });
  emit("dismiss");
}

onMounted(() => {
  view = popup.value.ownerDocument.defaultView;
  popup.value.showPopover();
  fit();
  view.addEventListener("resize", fit);
  view.addEventListener("scroll", fit, true);
  observer = new view.ResizeObserver(fit);
  observer.observe(popup.value, { box: "border-box" });
  if (props.anchor) observer.observe(props.anchor, { box: "border-box" });
});

watch([() => props.x, () => props.y, () => props.anchor, () => props.minWidth], () => {
  submenu.value = null;
  fit();
}, { flush: "post" });

watch(() => props.side ? null : props.anchor, (anchor, _, cleanup) => {
  if (!anchor) return;
  anchor.addEventListener("pointerleave", leave);
  cleanup(() => anchor.removeEventListener("pointerleave", leave));
}, { immediate: true });

onBeforeUnmount(() => {
  view.clearTimeout(hover);
  view.removeEventListener("resize", fit);
  view.removeEventListener("scroll", fit, true);
  observer.disconnect();
});

defineExpose({ focusEdge, focusIndex, focusSelected, rows, fit, submenu, el: popup });
</script>

<template>
  <div ref="popup" class="titlebar-menu-list" popover="manual" :role="role" :aria-label="label || undefined"
    :style="minWidth ? { minWidth: `${minWidth}px` } : null"
    @pointerover="point" @pointermove="trackPointer" @pointerleave="leave" @keydown.down.stop.prevent="navigate(1)"
    @keydown.up.stop.prevent="navigate(-1)" @keydown.home.stop.prevent="focusEdge(1)"
    @keydown.end.stop.prevent="focusEdge(-1)" @keydown.right.stop.prevent="navigateAcross(1)"
    @keydown.left.stop.prevent="navigateAcross(-1)"
    @keydown.esc.stop.prevent="emit('back')" @keydown.tab="emit('back')">
    <slot />
  </div>
</template>
