<script>
import { Package } from "lucide-vue-next";

export const panel = { kind: "packages", group: "navigation", title: "Packages", icon: Package };
</script>

<script setup>
import { computed, nextTick, ref, watch } from "vue";
import { RefreshCw, RotateCcw, Search, X } from "lucide-vue-next";
import { Icon, useClient, useLocale, useRowNavigation } from "wgui";
import {
  configuredEnabled,
  dotClass,
  isOverridden,
  packagesState,
  rescanPackages,
  revertEnabled,
  selectPackage,
  statusKind,
  statusLabel,
  toggleEnabled,
} from "./packages.js";

const state = useClient();
const { t } = useLocale("lattice-wgui", "packages");
const filter = ref("");
const statusFilter = ref("all");
const panelEl = ref(null);
const search = ref(null);
const clearButton = ref(null);
const rescanButton = ref(null);
const filtersEl = ref(null);
const listEl = ref(null);

const counts = computed(() => {
  let active = 0, disabled = 0, errors = 0;
  for (const pkg of packagesState.items) {
    const kind = statusKind(pkg.status);
    if (kind === "active") ++active;
    else if (kind === "disabled") ++disabled;
    else if (kind === "error") ++errors;
  }
  return { all: packagesState.items.length, active, disabled, errors };
});

watch(() => counts.value.errors, (errors) => {
  if (!errors && statusFilter.value === "error") statusFilter.value = "all";
});

const needle = computed(() => filter.value.trim().toLowerCase());

const visible = computed(() => {
  const q = needle.value;
  return packagesState.items.filter((pkg) => {
    const kind = statusKind(pkg.status);
    if (statusFilter.value === "active" && kind !== "active") return false;
    if (statusFilter.value === "disabled" && kind !== "disabled") return false;
    if (statusFilter.value === "error" && kind !== "error") return false;
    if (!q) return true;
    const haystack = `${pkg.id} ${pkg.name} ${pkg.description} ${pkg.author} ${pkg.license} ${pkg.status}`.toLowerCase();
    return haystack.includes(q);
  });
});

watch(() => packagesState.focusRequest, async (req) => {
  if (!req) return;
  if (!visible.value.some((pkg) => pkg.id === req.id)) {
    statusFilter.value = "all";
    filter.value = "";
  }
  await nextTick();
  listEl.value?.querySelector(`[data-pkg-id="${CSS.escape(req.id)}"]`)?.scrollIntoView({ block: "nearest" });
});

function clearSearch() {
  filter.value = "";
  search.value?.focus();
}

const visibleIds = computed(() => visible.value.map((pkg) => pkg.id));

function focusSearch() {
  if (!search.value) return false;
  search.value.focus({ preventScroll: true });
  search.value.select?.();
  return true;
}

function focusActiveFilter() {
  const target = filtersEl.value?.querySelector?.("button.active") ?? filtersEl.value?.querySelector?.("button");
  if (!target) return false;
  target.focus({ preventScroll: true });
  return true;
}

const nav = useRowNavigation({
  panelRoot: panelEl,
  container: listEl,
  rowSelector: "[data-pkg-id]",
  ids: visibleIds,
  idOf: (el) => el.dataset.pkgId,
  selectedId: computed(() => packagesState.selectedId),
  onExitTop: () => focusActiveFilter() || focusSearch(),
  onPanelSearch: focusSearch,
  fallbackFocus: focusSearch,
  onRowKeydown: (event, { id, onRow }) => {
    if (!onRow) return false;
    const pkg = visible.value.find((entry) => entry.id === id);
    if (!pkg) return false;
    if (event.key === "Enter") {
      event.preventDefault();
      event.stopPropagation();
      selectPackage(pkg.id, { reveal: true, focus: true });
      return true;
    }
    if (event.key === " ") {
      event.preventDefault();
      event.stopPropagation();
      if (!packagesState.busy.has(pkg.id) && pkg.status !== "unloading") toggleEnabled(pkg, !pkg.enabled);
      return true;
    }
    return false;
  },
});

function focusRowByIndex(index) {
  const pkg = visible.value[index];
  return Boolean(pkg && nav.focusRow(pkg.id));
}

function onSearchKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "Escape") {
    event.preventDefault();
    event.stopPropagation();
    if (filter.value) filter.value = "";
    else nav.focusCurrent();
  } else if (event.key === "ArrowRight" &&
             search.value.selectionStart === search.value.value.length &&
             search.value.selectionEnd === search.value.value.length) {
    const next = clearButton.value ?? (!rescanButton.value?.disabled ? rescanButton.value : null);
    if (!next) return;
    event.preventDefault();
    event.stopPropagation();
    next.focus({ preventScroll: true });
  } else if (event.key === "ArrowDown") {
    event.preventDefault();
    event.stopPropagation();
    if (!focusActiveFilter()) focusRowByIndex(0);
  } else if (event.key === "Enter") {
    if (!visible.value.length) return;
    event.preventDefault();
    event.stopPropagation();
    focusRowByIndex(0);
  }
}

function onClearKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "ArrowLeft") {
    event.preventDefault();
    event.stopPropagation();
    focusSearch();
  } else if (event.key === "ArrowRight" && rescanButton.value && !rescanButton.value.disabled) {
    event.preventDefault();
    event.stopPropagation();
    rescanButton.value.focus({ preventScroll: true });
  } else if (event.key === "ArrowDown") {
    event.preventDefault();
    event.stopPropagation();
    if (!focusActiveFilter()) focusRowByIndex(0);
  }
}

function onRescanKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "ArrowLeft") {
    event.preventDefault();
    event.stopPropagation();
    if (clearButton.value) clearButton.value.focus({ preventScroll: true });
    else focusSearch();
  } else if (event.key === "ArrowDown") {
    event.preventDefault();
    event.stopPropagation();
    if (!focusActiveFilter()) focusRowByIndex(0);
  }
}

function onFiltersKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  const buttons = [...(filtersEl.value?.querySelectorAll("button") ?? [])];
  if (!buttons.length) return;
  const index = buttons.indexOf(event.target);
  if (event.key === "ArrowLeft" || event.key === "ArrowRight") {
    event.preventDefault();
    event.stopPropagation();
    const step = event.key === "ArrowRight" ? 1 : -1;
    const next = buttons[(Math.max(0, index) + step + buttons.length) % buttons.length];
    next.focus({ preventScroll: true });
  } else if (event.key === "ArrowUp") {
    event.preventDefault();
    event.stopPropagation();
    focusSearch();
  } else if (event.key === "ArrowDown") {
    event.preventDefault();
    event.stopPropagation();
    nav.focusCurrent();
  }
}

function rowSubtitle(pkg) {
  const actionError = packagesState.itemErrors.get(pkg.id);
  if (actionError) return actionError.message;
  if (pkg.reason) return pkg.reason;
  if (pkg.pendingRestart) return t("pending_restart");
  if (pkg.description) return pkg.description;
  if (pkg.name && pkg.name !== pkg.id) return pkg.name;
  if (pkg.author) return pkg.author;
  return pkg.hasLibrary ? "" : t("data_only");
}

function showStatusDot(pkg) {
  const kind = statusKind(pkg.status);
  return kind === "error" || kind === "busy" || pkg.pendingRestart || packagesState.itemErrors.has(pkg.id);
}

function rowDotClass(pkg) {
  if (packagesState.itemErrors.has(pkg.id)) return "failed";
  if (pkg.pendingRestart) return "connecting";
  return dotClass(pkg.status);
}

function rowDotTitle(pkg) {
  if (packagesState.itemErrors.has(pkg.id)) return packagesState.itemErrors.get(pkg.id).message;
  if (pkg.pendingRestart) return t("pending_restart");
  return statusLabel(pkg.status);
}

function previewingRevert(id) {
  return packagesState.previewRevertId === id && configuredEnabled(id) !== null;
}

function displayedEnabled(pkg) {
  return previewingRevert(pkg.id) ? configuredEnabled(pkg.id) : pkg.enabled;
}
</script>

<template>
  <div ref="panelEl" class="packages-panel">
    <div class="packages-head">
      <div class="packages-toolbar">
        <div class="tree-search">
          <Search :size="13" aria-hidden="true" />
          <input
            ref="search"
            v-model="filter"
            class="filter"
            :aria-label="t('search.aria')"
            :placeholder="t('search.placeholder')"
            @keydown="onSearchKeydown"
          />
          <button v-if="filter" ref="clearButton" type="button" :title="t('search.clear')" :aria-label="t('search.clear')" @click="clearSearch" @keydown="onClearKeydown">
            <X :size="13" aria-hidden="true" />
          </button>
        </div>
        <button
          ref="rescanButton"
          type="button"
          class="packages-rescan wgui-icon-btn"
          :disabled="packagesState.scanning || packagesState.packagesNodeId === null"
          :title="t('rescan.title')"
          :aria-label="t('rescan.aria')"
          @click="rescanPackages"
          @keydown="onRescanKeydown"
        >
          <RefreshCw :size="13" :class="{ spinning: packagesState.scanning }" aria-hidden="true" />
        </button>
      </div>

      <div ref="filtersEl" class="packages-filters wgui-segments" role="tablist" :aria-label="t('filter.aria')" @keydown="onFiltersKeydown">
        <button
          type="button"
          role="tab"
          :aria-selected="statusFilter === 'all'"
          :class="{ active: statusFilter === 'all' }"
          @click="statusFilter = 'all'"
        >
          {{ t("filter.all") }} <span>{{ counts.all }}</span>
        </button>
        <button
          type="button"
          role="tab"
          :aria-selected="statusFilter === 'active'"
          :class="{ active: statusFilter === 'active' }"
          @click="statusFilter = 'active'"
        >
          {{ t("filter.active") }} <span>{{ counts.active }}</span>
        </button>
        <button
          type="button"
          role="tab"
          :aria-selected="statusFilter === 'disabled'"
          :title="t('filter.disabled_title')"
          :class="{ active: statusFilter === 'disabled' }"
          @click="statusFilter = 'disabled'"
        >
          {{ t("filter.disabled") }} <span>{{ counts.disabled }}</span>
        </button>
        <button
          v-if="counts.errors"
          type="button"
          role="tab"
          :aria-selected="statusFilter === 'error'"
          class="has-errors"
          :class="{ active: statusFilter === 'error' }"
          @click="statusFilter = 'error'"
        >
          {{ t("filter.errors") }} <span>{{ counts.errors }}</span>
        </button>
      </div>
    </div>

    <p v-if="packagesState.panelError" class="hint error packages-notice">{{ packagesState.panelError }}</p>
    <p v-else-if="packagesState.packagesNodeId === null && state.connected" class="hint packages-notice">
      {{ t("missing_node") }}
    </p>
    <p v-else-if="packagesState.loading" class="hint packages-notice">{{ t("loading") }}</p>

    <div v-else ref="listEl" class="packages-list" role="listbox" :aria-label="t('list.aria')" @pointerdown="nav.onPointerDown" @focusin="nav.onFocusIn" @keydown="nav.onKeydown">
      <p v-if="!visible.length" class="hint packages-notice">{{ t("empty") }}</p>
      <div
        v-for="pkg in visible"
        :key="pkg.id"
        role="option"
        :tabindex="pkg.id === nav.tabStop.value ? 0 : -1"
        :data-pkg-id="pkg.id"
        :aria-selected="packagesState.selectedId === pkg.id"
        class="package-row wgui-row"
        :class="[
          statusKind(pkg.status),
          { selected: packagesState.selectedId === pkg.id, errored: packagesState.itemErrors.has(pkg.id) },
        ]"
        @click="selectPackage(pkg.id)"
      >
        <Icon :name="`package/${pkg.id.toLowerCase()}`" fallback="package" :size="15" class="package-row-icon" />
        <div class="package-row-main">
          <div class="package-row-top">
            <span
              v-if="showStatusDot(pkg)"
              class="dot"
              :class="rowDotClass(pkg)"
              :title="rowDotTitle(pkg)"
            />
            <span class="package-row-id">{{ pkg.id }}</span>
            <span v-if="pkg.version" class="package-row-version">{{ pkg.version }}</span>
          </div>
          <div
            v-if="rowSubtitle(pkg)"
            class="package-row-sub"
            :class="{
              error: Boolean(packagesState.itemErrors.get(pkg.id) || pkg.reason),
              pending: Boolean(pkg.pendingRestart && !packagesState.itemErrors.get(pkg.id) && !pkg.reason),
            }"
          >
            {{ rowSubtitle(pkg) }}
          </div>
        </div>

        <div class="package-row-controls" @click.stop>
          <button
            v-if="isOverridden(pkg.id)"
            type="button"
            class="revert wgui-ghost-btn"
            data-focus-slot="revert"
            :title="t('package.revert_title')"
            :aria-label="t('package.revert_aria')"
            :disabled="packagesState.busy.has(pkg.id)"
            @pointerenter="packagesState.previewRevertId = pkg.id"
            @pointerleave="packagesState.previewRevertId = packagesState.previewRevertId === pkg.id ? null : packagesState.previewRevertId"
            @focus="packagesState.previewRevertId = pkg.id"
            @blur="packagesState.previewRevertId = packagesState.previewRevertId === pkg.id ? null : packagesState.previewRevertId"
            @click="revertEnabled(pkg)"
          >
            <RotateCcw :size="12" aria-hidden="true" />
          </button>
          <button
            type="button"
            role="switch"
            class="package-switch wgui-switch"
            data-focus-slot="switch"
            :class="{ on: displayedEnabled(pkg), 'revert-preview': previewingRevert(pkg.id), busy: packagesState.busy.has(pkg.id) || pkg.status === 'unloading' }"
            :aria-checked="pkg.enabled"
            :aria-label="pkg.enabled ? t('switch.disable', { id: pkg.id }) : t('switch.enable', { id: pkg.id })"
            :disabled="packagesState.busy.has(pkg.id) || pkg.status === 'unloading'"
            @click="toggleEnabled(pkg, !pkg.enabled)"
          >
            <span class="package-switch-thumb wgui-switch-thumb" />
          </button>
        </div>
      </div>
    </div>
  </div>
</template>
