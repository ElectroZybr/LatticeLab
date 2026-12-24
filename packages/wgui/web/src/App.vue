<script setup>
import { computed, onMounted, onUnmounted, provide, ref, watch, watchEffect } from "vue";
import { floatingViews, loadViews, panels, panelsLoaded } from "./registry.js";
import PanelHost from "./PanelHost.vue";
import WindowFrame from "./WindowFrame.vue";
import WorkspaceStage from "./WorkspaceStage.vue";
import ContextMenu from "./controls/ContextMenu.vue";
import { activeContextMenu, closeContextMenu, openContextMenu, watchContextMenu } from "./controls/contextMenu.js";
import { syncRouterBinds, watchWebKeybinds } from "./controls/keybinds.js";
import { client } from "./client.js";
import { watchInput } from "./input.js";
import { useClient } from "./panel/mirror.ts";
import { collectBarWidgets } from "./titleBarActions.js";
import { localeLoaded, panelTitle, useLocale } from "./locale.js";
import { captureScreenshotRequest } from "./screenshot.js";
import { createWindowChrome } from "./shell/chrome.ts";
import { createTabDrag } from "./shell/tabDrag.ts";
import { createFocusHistory } from "./shell/focusHistory.ts";
import { createKeyboardNav } from "./shell/keyboardNav.ts";
import { createWorkspaceStore } from "./shell/workspaceStore.ts";
import { createWindowManager } from "./shell/windows.ts";
import { createLayoutPersist } from "./shell/layoutPersist.ts";
import { createLayoutSync } from "./shell/layoutSync.ts";
import { applyWindowCommand } from "./shell/types.ts";

const MainWindow = "main";
const MinimumWindowWidth = 420;
const MinimumWindowHeight = 320;
const state = useClient();
const ready = ref(false);
const dragging = ref(false);
const mainStageComponent = ref(null);
const mainStageEl = computed(() => mainStageComponent.value?.el ?? null);
const parkingEl = ref(null);
const mainWindow = window;
const layoutState = computed(() => state.value.layout);
const layoutSignature = computed(() => JSON.stringify(layoutState.value));
let composed = false;
let unloading = false;
let loadingViews = null;
const { t } = useLocale("wgui", "shell");
const { t: tControls } = useLocale("wgui", "controls");
const connection = computed(() => {
  if (state.value.errorCode === "NoAddress") return { online: false, text: t("connection.no_address") };
  if (state.value.error) return { online: false, text: state.value.error };
  if (!state.value.connected) return { online: false, text: t("connection.offline") };
  return { online: true, text: t("connection.online", { count: state.value.nodes.length }) };
});

const store = createWorkspaceStore({
  mainWindow: MainWindow, minWindowWidth: MinimumWindowWidth, minWindowHeight: MinimumWindowHeight, state, ready,
  isArranging: () => layoutSync.isArranging(), isClosingFromTree: () => layoutSync.isClosingFromTree(),
  stageForWindowName: (name) => windows.stageForWindowName(name), stageElementForWindow: (name) => windows.stageElementForWindow(name),
  requestFold: (op, fields) => layoutPersist.requestFold(op, fields), scheduleSave: (opts) => layoutPersist.scheduleSave(opts),
});
const { groups, openPanels, openPanelList, activeGroupId, groupHosts, groupEls, previewFolds, gaps } = store;
const mainStage = store.createStageBinding(MainWindow, () => mainStageEl.value);

const windows = createWindowManager({
  mainWindow: MainWindow, minWindowWidth: MinimumWindowWidth, minWindowHeight: MinimumWindowHeight,
  resizeWaitMs: 500, state, mainStage, mainStageEl, groups, openPanels, gaps,
  isComposed: () => composed, isArranging: () => layoutSync.isArranging(), isUnloading: () => unloading,
  createStageBinding: store.createStageBinding, closePanel: store.closePanel,
  watchDrags: (doc) => tabDrag.watchDrags(doc), handleNavVerb: (verb, view) => keyboardNav.handleNavVerb(verb, view),
  watchWindowFocus: (view) => focusHistory.watchWindowFocus(view), contextMenuOptions, tControls,
});
const { secondaryWindows, trackedWindows, stageForWindowName, viewForWindowName, nameOfWindow } = windows;

const layoutPersist = createLayoutPersist({
  mainWindow: MainWindow, state, layoutSignature, groups, groupEls,
  defaultGroup: store.defaultGroup, allocPanelId: store.allocPanelId, allStages: windows.allStages,
  stageElementForWindow: windows.stageElementForWindow, viewForWindowName, dimensions: windows.dimensions,
  movingDivider: windows.movingDivider, isArranging: () => layoutSync.isArranging(),
  getAppliedLayout: () => layoutSync.getAppliedLayout(), getAppliedEdits: () => layoutSync.getAppliedEdits(),
  applySelectedLayout: () => layoutSync.applySelectedLayout(), applyTreeEdits: () => layoutSync.applyTreeEdits(),
});

const layoutSync = createLayoutSync({
  mainWindow: MainWindow, state, layoutSignature, ready, isComposed: () => composed,
  groups, openPanels, activeGroupId, previewFolds, gaps, mainStage,
  defaultGroup: store.defaultGroup, firstGroupIn: store.firstGroupIn, bumpNextId: store.bumpNextId,
  placePanelInModel: store.placePanelInModel, closePanel: store.closePanel,
  dimensions: windows.dimensions, movingDivider: windows.movingDivider,
  openSecondaryWindow: windows.openSecondaryWindow, closeLayoutPopouts: windows.closeLayoutPopouts,
  openRequestedWindows: windows.openRequestedWindows, ...layoutPersist,
});

const { groupZoneItems, groupHeaderContext, mainChrome, popoutChrome, tabWindowControls } = createWindowChrome({
  mainWindow: MainWindow, state, ready, panelsLoaded, connection, groups, openPanels,
  previewFolds, mainStage, secondaryWindows, stageForWindowName, nameOfWindow,
});

const tabDrag = createTabDrag({
  mainWindow: MainWindow, minWindowWidth: MinimumWindowWidth, minWindowHeight: MinimumWindowHeight,
  dragging, activeGroupId, groups, openPanels, groupEls, mainStage, secondaryWindows, viewForWindowName,
  isGroupCollapsed: store.isGroupCollapsed, allocateGroupName: store.allocateGroupName,
  placePanelInModel: store.placePanelInModel, closePanel: store.closePanel,
  openSecondaryWindow: windows.openSecondaryWindow, scheduleSave: layoutPersist.scheduleSave, t,
});
provide("resolveTabContext", tabDrag.resolveTabContext);

const focusHistory = createFocusHistory({
  state, groups, groupEls, activeGroupId, isGroupCollapsed: store.isGroupCollapsed,
  toggleGroupFold: store.toggleGroupFold, selectPanel: store.selectPanel, closePanel: store.closePanel,
});
const keyboardNav = createKeyboardNav({
  mainWindow: MainWindow, ready, groups, groupEls, activeGroupId,
  targetRecency: focusHistory.targetRecency, nameOfWindow, stageForWindowName,
  firstGroupIn: store.firstGroupIn, isGroupCollapsed: store.isGroupCollapsed, selectPanel: store.selectPanel,
});

function pickWindowPanel(event, windowName) {
  const anchor = event.currentTarget;
  const { left, bottom } = anchor.getBoundingClientRect();
  const items = Object.values(panels).map((panel) => ({ label: panelTitle(panel), action: () => store.open(panel.kind, { windowName }) }));
  openContextMenu({ x: left, y: bottom, target: anchor }, items, { anchor, label: t("window.open_panel") });
}

function contextMenuOptions(targetView = window) {
  return {
    contextMenus: state.value.contextMenus,
    baseContext: {
      windowName: nameOfWindow(targetView) ?? MainWindow,
      selected: state.value.selected,
      selectedPath: state.value.selectedPath ?? "",
      ready: ready.value && panelsLoaded.value && state.value.connected,
    },
  };
}

const snapshotPanelViews = computed(() => state.value.panelViews);
const snapshotWindows = computed(() => state.value.windows);
const viewSignature = computed(() => {
  const panelViews = snapshotPanelViews.value;
  const savedWindows = snapshotWindows.value;
  if (!panelViews) return null;
  const { floatingViews: overlays = [], panelBars: bars = {}, groups: savedGroups = [], windowBar } = client.getState();
  const widgets = [
    ...savedWindows.flatMap(({ titleBar }) => collectBarWidgets(titleBar)),
    ...Object.values(bars).flatMap((bar) => collectBarWidgets(bar)),
    ...savedGroups.flatMap(({ titleBar }) => collectBarWidgets(titleBar)),
    ...collectBarWidgets(windowBar),
  ];
  return JSON.stringify([panelViews, widgets, overlays]);
});
watch(viewSignature, (signature) => {
  if (!signature) return;
  loadingViews = (loadingViews ?? Promise.resolve())
    .catch((failure) => console.warn("Workspace views were not loaded", failure))
    .then(() => loadViews(...JSON.parse(signature)));
}, { immediate: true });

let stageObserver = null;
watch([() => state.value.connected, panelsLoaded, localeLoaded], ([connected, loaded, localized]) => {
  if (!connected || !loaded || !localized || composed) return;
  composed = true;
  ready.value = true;
  windows.restoreMainWindow(state.value.windows.find((candidate) => candidate.name === MainWindow)).then(async () => {
    await layoutSync.arrange();
    if (mainStageEl.value) {
      stageObserver = new ResizeObserver(() => mainStage.resize());
      stageObserver.observe(mainStageEl.value);
    }
    windows.trackWindow(MainWindow, window);
    watchEffect(() => {
      for (const [name, win] of secondaryWindows) {
        win.view.document.body.classList.toggle("layered", gaps.has(name));
        win.view.document.body.classList.toggle("dragging", dragging.value);
        const mode = popoutChrome.value.get(name)?.className;
        win.view.document.body.classList.toggle("window-without-header", mode === "window-without-header");
        win.view.document.body.classList.toggle("window-with-compact-header", mode === "window-with-compact-header");
      }
    });
    window.wguiWindow?.show();
  });
}, { immediate: true });

const followCtrl = (event) => mainStage.controller.setTearing(event.ctrlKey);
const releaseCtrl = () => mainStage.controller.setTearing(false);
const markUnloading = () => (unloading = true);
let cleanups = [];

onMounted(() => {
  watchInput(window);
  const ac = new AbortController();
  window.addEventListener("keydown", followCtrl, { capture: true, signal: ac.signal });
  window.addEventListener("keyup", followCtrl, { capture: true, signal: ac.signal });
  window.addEventListener("blur", releaseCtrl, { signal: ac.signal });
  window.addEventListener("beforeunload", markUnloading, { capture: true, signal: ac.signal });
  cleanups = [
    () => ac.abort(),
    client.onWindowCommand((windowName, command) => applyWindowCommand(
      trackedWindows.get(windowName) ?? (windowName === MainWindow ? window : secondaryWindows.get(windowName)?.view),
      command,
    )),
    client.onScreenshot((message) => void captureScreenshotRequest(message, {
      mainWindow: MainWindow, secondaryWindows, openPanels, groups, groupEls, trackedWindows, isGroupCollapsed: store.isGroupCollapsed,
      sendResult: (payload) => client.request("screenshotResult", payload).catch(() => {}),
    })),
    syncRouterBinds(client),
    watchWebKeybinds(window, (verb) => keyboardNav.handleNavVerb(verb, window)),
    focusHistory.watchWindowFocus(window),
    watchContextMenu(window, tControls, () => contextMenuOptions(window)),
    tabDrag.watchDrags(document),
  ];
});

onUnmounted(() => {
  cleanups.forEach((fn) => fn?.());
  mainStage.stop();
  for (const name of [...secondaryWindows.keys()]) windows.closeSecondaryWindow(name);
  closeContextMenu();
  stageObserver?.disconnect();
});
</script>

<template>
  <main class="workspace" :class="[mainChrome.className, { layered: gaps.has(MainWindow), dragging }]">
    <div ref="parkingEl" hidden aria-hidden="true" />
    <WindowFrame :target="mainWindow" :name="MainWindow" :title-bar="mainChrome.titleBar"
      :controls-in-tabs="Boolean(mainChrome.tabGroup)" :fallback-controls="Boolean(mainChrome.fallbackControls)"
      :ready="ready && panelsLoaded" :show-underlay="gaps.has(MainWindow)" :connection="connection" />
    <WorkspaceStage ref="mainStageComponent" :stage="mainStage.controller" :snapshot="mainStage.snapshot.value"
      :groups="groups" :panels-map="openPanels" :active-group-id="activeGroupId" :window-controls="tabWindowControls"
      :get-group-zones="groupZoneItems" :get-header-context="groupHeaderContext" :get-preview-fold="(id) => previewFolds.get(id)"
      :on-host="store.registerGroupHost" :on-group-el="store.registerGroupEl" :on-select-group="store.selectGroup" :on-select-panel="store.selectPanel"
      :on-toggle-group="store.toggleGroupFold" :on-close-panel="store.closePanel" :on-start-drag="tabDrag.startTabDrag" :on-drop-panel="tabDrag.handleDrop" />
    <Teleport v-for="panel in openPanelList" :key="panel.id" :to="groupHosts.get(panel.group) ?? parkingEl">
      <div v-show="groups.get(panel.group)?.activePanel === panel.id" tabindex="-1" class="wgui-panel"
        :data-active="groups.get(panel.group)?.activePanel === panel.id ? 'true' : 'false'"
        :data-wgui-package="panels[panel.kind].packageName" :data-wgui-panel="panel.kind" :data-wgui-panel-id="panel.id">
        <PanelHost :record="panel" :view="panels[panel.kind].view" />
      </div>
    </Teleport>
    <Teleport v-for="[name, win] in secondaryWindows" :key="name" :to="win.view.document.body">
      <WindowFrame :target="win.view" :name="name" :title-bar="popoutChrome.get(name)?.titleBar"
        :controls-in-tabs="Boolean(popoutChrome.get(name)?.tabGroup)" :fallback-controls="Boolean(popoutChrome.get(name)?.fallbackControls)"
        ready :show-underlay="gaps.has(name) && !windows.isEmptyRequestedWindow(name)" :connection="connection" />
      <WorkspaceStage :ref="(el) => (win.stageEl = el)" :stage="win.stage.controller" :snapshot="win.stage.snapshot.value"
        :groups="groups" :panels-map="openPanels" :active-group-id="activeGroupId" :window-controls="tabWindowControls"
        :empty-button-text="windows.isEmptyRequestedWindow(name) ? t('window.open_panel') : ''"
        :empty-button-disabled="!state.connected || !win.stage.controller.freePlace() || !Object.keys(panels).length"
        :get-group-zones="groupZoneItems" :get-header-context="groupHeaderContext" :get-preview-fold="(id) => previewFolds.get(id)"
        :on-host="store.registerGroupHost" :on-group-el="store.registerGroupEl" :on-select-group="store.selectGroup" :on-select-panel="store.selectPanel"
        :on-toggle-group="store.toggleGroupFold" :on-close-panel="store.closePanel" :on-start-drag="tabDrag.startTabDrag" :on-drop-panel="tabDrag.handleDrop"
        :on-empty-action="(e) => pickWindowPanel(e, name)" />
    </Teleport>
    <component v-for="(floating, kind) in floatingViews" :key="kind" :is="floating.view"
      :package-name="floating.packageName" :ready="ready && panelsLoaded && state.connected" />
    <ContextMenu v-if="activeContextMenu" :x="activeContextMenu.x" :y="activeContextMenu.y" :items="activeContextMenu.items"
      :target="activeContextMenu.target" :label="activeContextMenu.label" :min-width="activeContextMenu.minWidth"
      :initial-index="activeContextMenu.initialIndex" :anchor="activeContextMenu.anchor" :context="activeContextMenu.context"
      @dismiss="closeContextMenu($event)" />
  </main>
</template>
