<script>
import { Package } from "lucide-vue-next";

export const panel = { kind: "package", group: "details", title: "Package", icon: Package };
</script>

<script setup>
import { computed, ref } from "vue";
import { ArrowUpRight, RotateCcw } from "lucide-vue-next";
import { Icon, moveFocusWithin, useLocale, usePanelFocus } from "wgui";
import { inspectNode } from "./inspect.js";
import {
  configuredEnabled,
  dotClass,
  focusPackage,
  isOverridden,
  packageById,
  packagesState,
  revertEnabled,
  runWithDeps,
  statusLabel,
} from "./packages.js";

const { t } = useLocale("lattice-wgui", "package");
const panelEl = ref(null);
const PackageInteractiveSelector = "button:not(:disabled), a[href]";

function focusFirstControl() {
  const first = panelEl.value?.querySelector?.(PackageInteractiveSelector);
  if (!first) return false;
  first.focus({ preventScroll: true });
  return true;
}

usePanelFocus(panelEl, { focus: focusFirstControl });

const KeyDirections = {
  ArrowLeft: "left",
  ArrowRight: "right",
  ArrowUp: "up",
  ArrowDown: "down",
};

function onKeydown(event) {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  const direction = KeyDirections[event.key];
  if (!direction) return;
  if (moveFocusWithin(panelEl.value, event.target, direction, PackageInteractiveSelector)) {
    event.preventDefault();
    event.stopPropagation();
  }
}

const pkg = computed(() => packageById(packagesState.selectedId));
const nodeEntry = computed(() => (pkg.value ? packagesState.enabledParams.get(pkg.value.id) : null));
const actionError = computed(() => (pkg.value ? packagesState.itemErrors.get(pkg.value.id) : null));
const isBusy = computed(() => Boolean(pkg.value && (packagesState.busy.has(pkg.value.id) || pkg.value.status === "unloading")));
const overridden = computed(() => Boolean(pkg.value && isOverridden(pkg.value.id)));
const previewingRevert = computed(() =>
  Boolean(pkg.value && packagesState.previewRevertId === pkg.value.id && configuredEnabled(pkg.value.id) !== null));
const previewStatusLabel = computed(() =>
  statusLabel(configuredEnabled(pkg.value?.id) ? "loaded" : "disabled"));

const homepageUrl = computed(() => {
  const url = pkg.value?.homepage?.trim();
  return url && /^https?:\/\//i.test(url) ? url : null;
});

function depDotClass(id) {
  const target = packageById(id);
  return target ? dotClass(target.status) : "failed";
}

function depTitle(id) {
  const target = packageById(id);
  return target ? `${id}: ${statusLabel(target.status)}` : t("dep_missing", { id });
}
</script>

<template>
  <p v-if="!pkg" class="wgui-panel-empty">{{ t("empty_selection") }}</p>
  <div v-else :key="pkg.id" ref="panelEl" class="package-panel wgui-panel-content" @keydown="onKeydown">
    <header class="package-head">
      <Icon :name="`package/${pkg.id.toLowerCase()}`" fallback="package" :size="20" class="package-head-icon" />
      <div class="package-head-main">
        <div class="package-head-title">
          <b>{{ pkg.id }}</b>
          <span v-if="pkg.version" class="package-version">v{{ pkg.version }}</span>
          <span v-if="overridden" class="package-overridden" :class="{ 'revert-preview': previewingRevert }">
            {{ previewingRevert ? previewStatusLabel : t("overridden") }}
          </span>
        </div>
        <div v-if="pkg.name && pkg.name !== pkg.id" class="package-fullname">{{ pkg.name }}</div>
      </div>

      <div class="package-head-actions">
        <button
          v-if="overridden"
          type="button"
          class="package-icon-btn wgui-icon-btn revert"
          :title="t('package.revert_title')"
          :aria-label="t('package.revert_aria')"
          :disabled="isBusy"
          @pointerenter="packagesState.previewRevertId = pkg.id"
          @pointerleave="packagesState.previewRevertId = packagesState.previewRevertId === pkg.id ? null : packagesState.previewRevertId"
          @focus="packagesState.previewRevertId = pkg.id"
          @blur="packagesState.previewRevertId = packagesState.previewRevertId === pkg.id ? null : packagesState.previewRevertId"
          @click="revertEnabled(pkg)"
        >
          <RotateCcw :size="12" aria-hidden="true" />
        </button>
        <button
          v-if="nodeEntry"
          type="button"
          class="package-icon-btn wgui-icon-btn"
          :title="t('open_node')"
          :aria-label="t('open_node')"
          @click="inspectNode(nodeEntry.nodeId, undefined, panelEl?.ownerDocument.defaultView)"
        >
          <ArrowUpRight :size="13" aria-hidden="true" />
        </button>
      </div>
    </header>

    <p v-if="pkg.pendingRestart" class="package-warn">
      {{ t("pending_restart_detail") }}
    </p>

    <p v-if="pkg.reason" class="package-alert">{{ pkg.reason }}</p>

    <div v-if="actionError" class="package-alert">
      <span>{{ actionError.message }}</span>
      <div v-if="actionError.canCascade || actionError.canRecursive" class="package-alert-actions">
        <button v-if="actionError.canCascade" type="button" :disabled="isBusy" @click="runWithDeps(pkg, false)">
          {{ t("action.disable_cascade") }}
        </button>
        <button v-if="actionError.canRecursive" type="button" :disabled="isBusy" @click="runWithDeps(pkg, true)">
          {{ t("action.enable_recursive") }}
        </button>
      </div>
    </div>

    <p v-if="pkg.description" class="package-desc">{{ pkg.description }}</p>

    <dl class="package-tech">
      <template v-if="pkg.author">
        <dt>{{ t("field.author") }}</dt>
        <dd>{{ pkg.author }}</dd>
      </template>

      <template v-if="pkg.license">
        <dt>{{ t("field.license") }}</dt>
        <dd>{{ pkg.license }}</dd>
      </template>

      <template v-if="pkg.kernelApi">
        <dt>{{ t("field.kernel_api") }}</dt>
        <dd><code>{{ pkg.kernelApi }}</code></dd>
      </template>

      <dt>{{ t("field.dependencies") }}</dt>
      <dd v-if="!pkg.dependencies?.length" class="muted">—</dd>
      <dd v-else class="package-chips">
        <button
          v-for="dep in pkg.dependencies"
          :key="dep.id"
          type="button"
          class="package-chip wgui-chip"
          :title="depTitle(dep.id)"
          @click="focusPackage(dep.id)"
        >
          <span v-if="depDotClass(dep.id)" class="dot" :class="depDotClass(dep.id)" aria-hidden="true" />
          <span>{{ dep.id }}</span>
          <span v-if="dep.requirement" class="package-chip-req">{{ dep.requirement }}</span>
        </button>
      </dd>

      <dt>{{ t("field.dependents") }}</dt>
      <dd v-if="!pkg.requiredBy?.length" class="muted">—</dd>
      <dd v-else class="package-chips">
        <button
          v-for="depId in pkg.requiredBy"
          :key="depId"
          type="button"
          class="package-chip wgui-chip"
          :title="depTitle(depId)"
          @click="focusPackage(depId)"
        >
          <span v-if="depDotClass(depId)" class="dot" :class="depDotClass(depId)" aria-hidden="true" />
          <span>{{ depId }}</span>
        </button>
      </dd>

      <template v-if="pkg.instances?.length">
        <dt>{{ t("field.branches") }}</dt>
        <dd class="package-sublist">
          <button
            v-for="inst in pkg.instances"
            :key="inst.node"
            type="button"
            class="package-branch wgui-link-btn"
            :title="t('open_branch')"
            @click="inspectNode(inst.node, undefined, panelEl?.ownerDocument.defaultView)"
          >
            <span class="package-branch-path">{{ inst.path }}</span>
            <span v-if="inst.host" class="package-tag">host</span>
            <span class="muted">#{{ inst.node }}</span>
          </button>
        </dd>
      </template>

      <template v-if="pkg.implementations?.length">
        <dt>{{ t("field.components") }}</dt>
        <dd class="package-sublist">
          <div v-for="impl in pkg.implementations" :key="`${impl.api}:${impl.name}`" class="package-impl">
            <span class="impl-api">{{ impl.api }}</span><span class="muted">:</span><span>{{ impl.name }}</span>
          </div>
        </dd>
      </template>

      <template v-if="pkg.homepage">
        <dt>{{ t("field.homepage") }}</dt>
        <dd>
          <a v-if="homepageUrl" :href="homepageUrl" target="_blank" rel="noopener noreferrer" class="package-link">
            {{ pkg.homepage }}
          </a>
          <code v-else>{{ pkg.homepage }}</code>
        </dd>
      </template>

      <template v-if="pkg.path">
        <dt>{{ t("field.path") }}</dt>
        <dd><code :title="pkg.path">{{ pkg.path }}</code></dd>
      </template>
    </dl>
  </div>
</template>
