<script lang="ts">
import { Package } from "lucide-vue-next";

export const panel = { kind: "packages", group: "navigation", title: "Packages", icon: Package };
</script>

<script setup lang="ts">
import { RefreshCw, RotateCcw, Search, X } from "lucide-vue-next";
import { computed, nextTick, ref, watch } from "vue";
import { Icon, useLocale, useRowNavigation, useTree } from "wgui";
import { dotClass, statusKind, usePackages, type PackageInfo } from "./packages.ts";

type StatusFilter = "all" | "active" | "disabled" | "error";

const tree = useTree();
const {
  state: packagesState, stagedPlan, configuredEnabled, isOverridden, rescanPackages,
  revertEnabled, selectPackage, statusLabel, stageToggle, discardStaged, applyStaged,
} = usePackages();
const { t } = useLocale("lattice-wgui", "packages");
const filter = ref("");
const statusFilter = ref<StatusFilter>("all");
const panelEl = ref<HTMLElement | null>(null);
const search = ref<HTMLInputElement | null>(null);
const clearButton = ref<HTMLElement | null>(null);
const rescanButton = ref<HTMLButtonElement | null>(null);
const filtersEl = ref<HTMLElement | null>(null);
const listEl = ref<HTMLElement | null>(null);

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
watch(() => counts.value.errors, (errors) => { if (!errors && statusFilter.value === "error") statusFilter.value = "all"; });

const filterTabs = computed(() => [
  { id: "all" as const, label: t("filter.all"), count: counts.value.all, title: undefined, cls: "" },
  { id: "active" as const, label: t("filter.active"), count: counts.value.active, title: undefined, cls: "" },
  { id: "disabled" as const, label: t("filter.disabled"), count: counts.value.disabled, title: t("filter.disabled_title"), cls: "" },
  ...(counts.value.errors ? [{ id: "error" as const, label: t("filter.errors"), count: counts.value.errors, title: undefined, cls: "has-errors" }] : []),
]);

const needle = computed(() => filter.value.trim().toLowerCase());
const visible = computed(() => {
  const q = needle.value;
  return packagesState.items.filter((pkg) => {
    const kind = statusKind(pkg.status);
    if (statusFilter.value !== "all" && kind !== statusFilter.value) return false;
    if (!q) return true;
    return `${pkg.id} ${pkg.name ?? ""} ${pkg.description ?? ""} ${pkg.author ?? ""} ${pkg.license ?? ""} ${pkg.status}`.toLowerCase().includes(q);
  });
});
const visibleIds = computed(() => visible.value.map((pkg) => pkg.id));

watch(() => packagesState.focusRequest, async (req) => {
  if (!req) return;
  if (!visible.value.some((pkg) => pkg.id === req.id)) { statusFilter.value = "all"; filter.value = ""; }
  await nextTick();
  listEl.value?.querySelector(`[data-pkg-id="${CSS.escape(req.id)}"]`)?.scrollIntoView({ block: "nearest" });
});

function clearSearch(): void { filter.value = ""; search.value?.focus(); }
function focusSearch(): boolean { if (!search.value) return false; search.value.focus({ preventScroll: true }); search.value.select(); return true; }
function focusActiveFilter(): boolean {
  const target = filtersEl.value?.querySelector<HTMLElement>("button.active") ?? filtersEl.value?.querySelector<HTMLElement>("button");
  if (!target) return false;
  target.focus({ preventScroll: true });
  return true;
}
const focusFirstRow = (): boolean => Boolean(visible.value[0] && nav.focusRow(visible.value[0].id));
const stopKey = (event: KeyboardEvent): void => { event.preventDefault(); event.stopPropagation(); };

const nav = useRowNavigation({
  panelRoot: panelEl, container: listEl, rowSelector: "[data-pkg-id]", ids: visibleIds,
  idOf: (el: HTMLElement) => el.dataset.pkgId,
  selectedId: computed(() => packagesState.selectedId),
  onExitTop: () => focusActiveFilter() || focusSearch(), onPanelSearch: focusSearch, fallbackFocus: focusSearch,
  onRowKeydown: (event: KeyboardEvent, { id, onRow }: { id: string; onRow: boolean }) => {
    if (!onRow) return false;
    const pkg = visible.value.find((entry) => entry.id === id);
    if (!pkg) return false;
    if (event.key === "Enter") { stopKey(event); selectPackage(pkg.id, { reveal: true }); return true; }
    if (event.key === " ") {
      stopKey(event);
      if (!packagesState.busy.has(pkg.id) && pkg.status !== "unloading") stageToggle(pkg, !(stagedPlan.value.effective.get(pkg.id) ?? pkg.enabled));
      return true;
    }
    return false;
  },
});

function onSearchKeydown(event: KeyboardEvent): void {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "Escape") { stopKey(event); if (filter.value) filter.value = ""; else nav.focusCurrent(); }
  else if (event.key === "ArrowRight" && search.value && search.value.selectionStart === search.value.value.length && search.value.selectionEnd === search.value.value.length) {
    const next = clearButton.value ?? (!rescanButton.value?.disabled ? rescanButton.value : null);
    if (next) { stopKey(event); next.focus({ preventScroll: true }); }
  } else if (event.key === "ArrowDown") { stopKey(event); if (!focusActiveFilter()) focusFirstRow(); }
  else if (event.key === "Enter" && visible.value.length) { stopKey(event); focusFirstRow(); }
}

function onToolbarBtnKeydown(event: KeyboardEvent, isClear: boolean): void {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  if (event.key === "ArrowLeft") { stopKey(event); if (!isClear && clearButton.value) clearButton.value.focus({ preventScroll: true }); else focusSearch(); }
  else if (isClear && event.key === "ArrowRight" && rescanButton.value && !rescanButton.value.disabled) { stopKey(event); rescanButton.value.focus({ preventScroll: true }); }
  else if (event.key === "ArrowDown") { stopKey(event); if (!focusActiveFilter()) focusFirstRow(); }
}

function onFiltersKeydown(event: KeyboardEvent): void {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  const buttons = [...(filtersEl.value?.querySelectorAll<HTMLElement>("button") ?? [])];
  if (!buttons.length) return;
  const index = buttons.indexOf(event.target as HTMLElement);
  if (event.key === "ArrowLeft" || event.key === "ArrowRight") {
    stopKey(event);
    buttons[(Math.max(0, index) + (event.key === "ArrowRight" ? 1 : -1) + buttons.length) % buttons.length]!.focus({ preventScroll: true });
  } else if (event.key === "ArrowUp") { stopKey(event); focusSearch(); }
  else if (event.key === "ArrowDown") { stopKey(event); nav.focusCurrent(); }
}

const rowSubtitle = (pkg: PackageInfo): string =>
  packagesState.itemErrors.get(pkg.id) || pkg.reason || (pkg.pendingRestart ? t("pending_restart") : "") ||
  pkg.description || (pkg.name && pkg.name !== pkg.id ? pkg.name : "") || pkg.author || (pkg.hasLibrary ? "" : t("data_only"));
const showStatusDot = (pkg: PackageInfo): boolean => { const k = statusKind(pkg.status); return k === "error" || k === "busy" || Boolean(pkg.pendingRestart) || packagesState.itemErrors.has(pkg.id); };
const rowDotClass = (pkg: PackageInfo): string => (packagesState.itemErrors.has(pkg.id) ? "failed" : pkg.pendingRestart ? "connecting" : dotClass(pkg.status));
const rowDotTitle = (pkg: PackageInfo): string => packagesState.itemErrors.get(pkg.id) ?? (pkg.pendingRestart ? t("pending_restart") : statusLabel(pkg.status));
const previewingRevert = (id: string): boolean => packagesState.previewRevertId === id && configuredEnabled(id) !== null;
const isStaged = (pkg: PackageInfo): boolean => (stagedPlan.value.effective.get(pkg.id) ?? pkg.enabled) !== pkg.enabled;
const displayedEnabled = (pkg: PackageInfo): boolean => (previewingRevert(pkg.id) ? Boolean(configuredEnabled(pkg.id)) : (stagedPlan.value.effective.get(pkg.id) ?? pkg.enabled));
const hasPending = computed(() => stagedPlan.value.toEnable.length > 0 || stagedPlan.value.toDisable.length > 0);
</script>

<template>
  <div ref="panelEl" class="packages-panel">
    <div class="packages-head">
      <div class="packages-toolbar">
        <div class="tree-search">
          <Search :size="13" aria-hidden="true" />
          <input ref="search" v-model="filter" class="filter" :aria-label="t('search.aria')" :placeholder="t('search.placeholder')" @keydown="onSearchKeydown" />
          <button v-if="filter" ref="clearButton" type="button" :title="t('search.clear')" :aria-label="t('search.clear')" @click="clearSearch" @keydown="onToolbarBtnKeydown($event, true)"><X :size="13" aria-hidden="true" /></button>
        </div>
        <button ref="rescanButton" type="button" class="packages-rescan wgui-icon-btn" :disabled="packagesState.scanning || packagesState.packagesNodeId === null" :title="t('rescan.title')" :aria-label="t('rescan.aria')" @click="rescanPackages" @keydown="onToolbarBtnKeydown($event, false)"><RefreshCw :size="13" :class="{ spinning: packagesState.scanning }" aria-hidden="true" /></button>
      </div>
      <div ref="filtersEl" class="packages-filters wgui-segments" role="tablist" :aria-label="t('filter.aria')" @keydown="onFiltersKeydown">
        <button v-for="tab in filterTabs" :key="tab.id" type="button" role="tab" :title="tab.title" :aria-selected="statusFilter === tab.id" :class="[tab.cls, { active: statusFilter === tab.id }]" @click="statusFilter = tab.id">{{ tab.label }} <span>{{ tab.count }}</span></button>
      </div>
      <div v-if="hasPending" class="packages-staged-bar">
        <span>+{{ stagedPlan.toEnable.length }} / −{{ stagedPlan.toDisable.length }}<template v-if="stagedPlan.needsRestart"> · {{ t("restart_tag") }}</template></span>
        <div class="packages-staged-acts"><button type="button" class="apply" :disabled="packagesState.applying" @click="applyStaged">{{ t("apply") }}</button><button type="button" :disabled="packagesState.applying" @click="discardStaged">{{ t("cancel") }}</button></div>
      </div>
    </div>
    <p v-if="packagesState.panelError" class="wgui-panel-empty error">{{ packagesState.panelError }}</p>
    <p v-else-if="packagesState.packagesNodeId === null && tree.connected" class="wgui-panel-empty">{{ t("missing_node") }}</p>
    <p v-else-if="packagesState.loading" class="wgui-panel-empty">{{ t("loading") }}</p>
    <div v-else ref="listEl" class="packages-list" role="listbox" :aria-label="t('list.aria')" @pointerdown="nav.onPointerDown" @focusin="nav.onFocusIn" @keydown="nav.onKeydown">
      <p v-if="!visible.length" class="wgui-panel-empty">{{ t("empty") }}</p>
      <div v-for="pkg in visible" :key="pkg.id" role="option" :tabindex="pkg.id === nav.tabStop.value ? 0 : -1" :data-pkg-id="pkg.id"
        :aria-selected="packagesState.selectedId === pkg.id" class="package-row wgui-row"
        :class="[statusKind(pkg.status), { selected: packagesState.selectedId === pkg.id, errored: packagesState.itemErrors.has(pkg.id), staged: isStaged(pkg) }]" @click="selectPackage(pkg.id)">
        <Icon :name="`package/${pkg.id.toLowerCase()}`" fallback="package" :size="15" class="package-row-icon" />
        <div class="package-row-main">
          <div class="package-row-top">
            <span v-if="showStatusDot(pkg)" class="dot" :class="rowDotClass(pkg)" :title="rowDotTitle(pkg)" />
            <span class="package-row-id">{{ pkg.id }}</span>
            <span v-if="pkg.version" class="package-row-version">{{ pkg.version }}</span>
          </div>
          <div v-if="rowSubtitle(pkg)" class="package-row-sub"
            :class="{ error: Boolean(packagesState.itemErrors.get(pkg.id) || pkg.reason), pending: Boolean(pkg.pendingRestart && !packagesState.itemErrors.get(pkg.id) && !pkg.reason) }">
            {{ rowSubtitle(pkg) }}
          </div>
        </div>
        <div class="package-row-controls" @click.stop>
          <button v-if="isOverridden(pkg.id)" type="button" class="revert wgui-ghost-btn" data-focus-slot="revert" :title="t('package.revert_title')"
            :aria-label="t('package.revert_aria')" :disabled="packagesState.busy.has(pkg.id)"
            @pointerenter="packagesState.previewRevertId = pkg.id" @pointerleave="packagesState.previewRevertId = packagesState.previewRevertId === pkg.id ? null : packagesState.previewRevertId"
            @focus="packagesState.previewRevertId = pkg.id" @blur="packagesState.previewRevertId = packagesState.previewRevertId === pkg.id ? null : packagesState.previewRevertId"
            @click="revertEnabled(pkg)"><RotateCcw :size="12" aria-hidden="true" /></button>
          <button type="button" role="switch" class="package-switch wgui-switch" data-focus-slot="switch"
            :class="{ on: displayedEnabled(pkg), 'revert-preview': previewingRevert(pkg.id), busy: packagesState.busy.has(pkg.id) || pkg.status === 'unloading' }"
            :aria-checked="displayedEnabled(pkg)" :aria-label="displayedEnabled(pkg) ? t('switch.disable', { id: pkg.id }) : t('switch.enable', { id: pkg.id })"
            :disabled="packagesState.busy.has(pkg.id) || packagesState.applying || pkg.status === 'unloading'" @click="stageToggle(pkg, !(stagedPlan.effective.get(pkg.id) ?? pkg.enabled))">
            <span class="package-switch-thumb wgui-switch-thumb" />
          </button>
        </div>
      </div>
    </div>
  </div>
</template>
