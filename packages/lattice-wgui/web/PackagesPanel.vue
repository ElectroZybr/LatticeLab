<script>
import { Package } from "lucide-vue-next";

export const panel = { kind: "packages", group: "navigation", title: "Packages", icon: Package };
</script>

<script setup>
import { computed, nextTick, ref, watch } from "vue";
import { RefreshCw, RotateCcw, Search, X } from "lucide-vue-next";
import { useClient, useLocale } from "wgui";
import {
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
const search = ref(null);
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

function rowSubtitle(pkg) {
  const actionError = packagesState.itemErrors.get(pkg.id);
  if (actionError) return actionError.message;
  if (pkg.reason) return pkg.reason;
  if (pkg.pendingRestart) return t("pending_restart", null, "Applies after restart");
  if (pkg.description) return pkg.description;
  if (pkg.name && pkg.name !== pkg.id) return pkg.name;
  if (pkg.author) return pkg.author;
  return pkg.hasLibrary ? "" : t("data_only", null, "data only");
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
  if (pkg.pendingRestart) return t("pending_restart", null, "Applies after restart");
  return statusLabel(pkg.status);
}

function onRowKeydown(event, pkg, index) {
  const rows = visible.value;
  let next = null;
  if (event.key === "ArrowDown") next = rows[index + 1];
  else if (event.key === "ArrowUp") next = rows[index - 1];
  else if (event.key === "Home") next = rows[0];
  else if (event.key === "End") next = rows.at(-1);
  else if (event.key === "Enter") {
    event.preventDefault();
    selectPackage(pkg.id, { reveal: true });
    return;
  } else if (event.key === " ") {
    event.preventDefault();
    if (!packagesState.busy.has(pkg.id) && pkg.status !== "unloading") toggleEnabled(pkg, !pkg.enabled);
    return;
  } else return;
  event.preventDefault();
  if (!next) return;
  selectPackage(next.id, { reveal: true });
  listEl.value?.querySelector(`[data-pkg-id="${CSS.escape(next.id)}"]`)?.focus();
}
</script>

<template>
  <div class="packages-panel">
    <div class="packages-head">
      <div class="packages-toolbar">
        <div class="tree-search">
          <Search :size="13" aria-hidden="true" />
          <input
            ref="search"
            v-model="filter"
            class="filter"
            :aria-label="t('search.aria', null, 'Search packages')"
            :placeholder="t('search.placeholder', null, 'Package, author, description…')"
            @keydown.esc="clearSearch"
          />
          <button v-if="filter" type="button" :title="t('search.clear', null, 'Clear search')" :aria-label="t('search.clear', null, 'Clear search')" @click="clearSearch">
            <X :size="13" aria-hidden="true" />
          </button>
        </div>
        <button
          type="button"
          class="packages-rescan"
          :disabled="packagesState.scanning || packagesState.packagesNodeId === null"
          :title="t('rescan.title', null, 'Rescan package directories')"
          :aria-label="t('rescan.aria', null, 'Rescan packages')"
          @click="rescanPackages"
        >
          <RefreshCw :size="13" :class="{ spinning: packagesState.scanning }" aria-hidden="true" />
        </button>
      </div>

      <div class="packages-filters" role="tablist" :aria-label="t('filter.aria', null, 'Package status filter')">
        <button
          type="button"
          role="tab"
          :aria-selected="statusFilter === 'all'"
          :class="{ active: statusFilter === 'all' }"
          @click="statusFilter = 'all'"
        >
          {{ t("filter.all", null, "All") }} <span>{{ counts.all }}</span>
        </button>
        <button
          type="button"
          role="tab"
          :aria-selected="statusFilter === 'active'"
          :class="{ active: statusFilter === 'active' }"
          @click="statusFilter = 'active'"
        >
          {{ t("filter.active", null, "Active") }} <span>{{ counts.active }}</span>
        </button>
        <button
          type="button"
          role="tab"
          :aria-selected="statusFilter === 'disabled'"
          :title="t('filter.disabled_title', null, 'Disabled packages')"
          :class="{ active: statusFilter === 'disabled' }"
          @click="statusFilter = 'disabled'"
        >
          {{ t("filter.disabled", null, "Off") }} <span>{{ counts.disabled }}</span>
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
          {{ t("filter.errors", null, "Errors") }} <span>{{ counts.errors }}</span>
        </button>
      </div>
    </div>

    <p v-if="packagesState.panelError" class="hint error packages-notice">{{ packagesState.panelError }}</p>
    <p v-else-if="packagesState.packagesNodeId === null && state.connected" class="hint packages-notice">
      {{ t("missing_node", null, "Packages node not found in runtime") }}
    </p>
    <p v-else-if="packagesState.loading" class="hint packages-notice">{{ t("loading", null, "Loading…") }}</p>

    <div v-else ref="listEl" class="packages-list" role="listbox" :aria-label="t('list.aria', null, 'Package list')">
      <p v-if="!visible.length" class="hint packages-notice">{{ t("empty", null, "No matching packages") }}</p>
      <div
        v-for="(pkg, index) in visible"
        :key="pkg.id"
        role="option"
        tabindex="0"
        :data-pkg-id="pkg.id"
        :aria-selected="packagesState.selectedId === pkg.id"
        class="package-row"
        :class="[
          statusKind(pkg.status),
          { selected: packagesState.selectedId === pkg.id, errored: packagesState.itemErrors.has(pkg.id) },
        ]"
        @click="selectPackage(pkg.id)"
        @keydown="onRowKeydown($event, pkg, index)"
      >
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
            class="revert"
            :title="t('package.revert_title', null, 'Revert state from configuration')"
            :aria-label="t('package.revert_aria', null, 'Revert from configuration')"
            :disabled="packagesState.busy.has(pkg.id)"
            @click="revertEnabled(pkg)"
          >
            <RotateCcw :size="12" aria-hidden="true" />
          </button>
          <button
            type="button"
            role="switch"
            class="package-switch"
            :class="{ on: pkg.enabled, busy: packagesState.busy.has(pkg.id) || pkg.status === 'unloading' }"
            :aria-checked="pkg.enabled"
            :aria-label="pkg.enabled ? t('switch.disable', { id: pkg.id }, 'Disable package {id}') : t('switch.enable', { id: pkg.id }, 'Enable package {id}')"
            :disabled="packagesState.busy.has(pkg.id) || pkg.status === 'unloading'"
            @click="toggleEnabled(pkg, !pkg.enabled)"
          >
            <span class="package-switch-thumb" />
          </button>
        </div>
      </div>
    </div>
  </div>
</template>
