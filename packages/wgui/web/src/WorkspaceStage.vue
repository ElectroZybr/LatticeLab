<script setup>
import { onBeforeUnmount, ref } from "vue";
import { computeDropZone, defaultEdge, sashKey } from "../packages/panes/src/index.ts";
import PanelHeaderBar from "./PanelHeaderBar.vue";
import PanelTab from "./PanelTab.vue";
import { panels } from "./registry.js";
import { useLocale } from "./locale.js";

const props = defineProps({
  stage: { type: Object, required: true },
  snapshot: { type: Object, required: true },
  groups: { type: Object, required: true },
  panelsMap: { type: Object, required: true },
  activeGroupId: { type: String, default: null },
  windowControls: { type: Object, default: null },
  emptyButtonText: { type: String, default: "" },
  emptyButtonDisabled: Boolean,
  getGroupZones: { type: Function, required: true },
  getHeaderContext: { type: Function, required: true },
  getPreviewFold: { type: Function, default: null },
  onHost: { type: Function, required: true },
  onGroupEl: { type: Function, required: true },
  onSelectGroup: { type: Function, required: true },
  onSelectPanel: { type: Function, required: true },
  onToggleGroup: { type: Function, required: true },
  onClosePanel: { type: Function, required: true },
  onStartDrag: { type: Function, required: true },
  onDropPanel: { type: Function, required: true },
  onEmptyAction: { type: Function, default: null },
});

const { t } = useLocale("wgui", "shell");
const stageEl = ref(null);
const dropOverlay = ref(null); // { groupId, zone }
const tabDrop = ref(null); // { groupId, panelId, after }
const ownHosts = new Map();
const ownGroups = new Map();

defineExpose({ el: stageEl });

function setHost(groupId, el) {
  const prev = ownHosts.get(groupId);
  if (el) {
    ownHosts.set(groupId, el);
    props.onHost(groupId, el, prev);
  } else if (prev) {
    ownHosts.delete(groupId);
    props.onHost(groupId, null, prev);
  }
}

function setGroupRef(groupId, el) {
  const prev = ownGroups.get(groupId);
  if (el) {
    ownGroups.set(groupId, el);
    props.onGroupEl(groupId, el, prev);
  } else if (prev) {
    ownGroups.delete(groupId);
    props.onGroupEl(groupId, null, prev);
  }
}

onBeforeUnmount(() => {
  for (const [id, prev] of ownHosts) props.onHost(id, null, prev);
  for (const [id, prev] of ownGroups) props.onGroupEl(id, null, prev);
  ownHosts.clear();
  ownGroups.clear();
});

function groupStyleInfo(area) {
  const model = props.groups.get(area.group);
  const preview = props.getPreviewFold?.(area.group);
  const tabs = preview?.tabs ?? model?.tabs ?? "standard";
  const edge = preview?.edge ?? model?.edge ?? defaultEdge(tabs);
  const collapsed = Boolean(area.collapsed || preview);
  return { model, tabs, edge, collapsed };
}

function slideMetaOf(groupId) {
  return props.snapshot.slidingMeta?.get(groupId) ?? null;
}

function startTabDrag(panelId, groupId, event) {
  event.stopPropagation();
  event.dataTransfer?.setData("text/plain", panelId);
  if (event.dataTransfer) event.dataTransfer.effectAllowed = "move";
  props.onStartDrag({ panelId, groupId }, event);
}

function onTabDragOver(groupId, panelId, event) {
  event.preventDefault();
  event.stopPropagation();
  const rect = event.currentTarget.getBoundingClientRect();
  const { edge } = groupStyleInfo({ group: groupId });
  const along = edge === "left" || edge === "right" ? (event.clientY - rect.top) / Math.max(rect.height, 1) : (event.clientX - rect.left) / Math.max(rect.width, 1);
  tabDrop.value = { groupId, panelId, after: along >= 0.5 };
  dropOverlay.value = null;
}

function onTabDrop(groupId, panelId, event) {
  event.preventDefault();
  event.stopPropagation();
  const after = tabDrop.value?.panelId === panelId ? tabDrop.value.after : false;
  tabDrop.value = null;
  dropOverlay.value = null;
  props.onDropPanel({ stage: props.stage, targetGroupId: groupId, targetPanelId: panelId, after, zone: "tab" });
}

function onHeaderDragOver(groupId, event) {
  event.preventDefault();
  event.stopPropagation();
  tabDrop.value = { groupId, panelId: null, after: true };
  dropOverlay.value = null;
}

function onHeaderDrop(groupId, event) {
  event.preventDefault();
  event.stopPropagation();
  tabDrop.value = null;
  dropOverlay.value = null;
  props.onDropPanel({ stage: props.stage, targetGroupId: groupId, targetPanelId: null, after: true, zone: "tab" });
}

function onContentDragOver(groupId, event) {
  event.preventDefault();
  event.stopPropagation();
  tabDrop.value = null;
  const zone = computeDropZone(event.currentTarget.getBoundingClientRect(), event.clientX, event.clientY);
  dropOverlay.value = { groupId, zone };
}

function onContentDrop(groupId, event) {
  event.preventDefault();
  event.stopPropagation();
  const zone = dropOverlay.value?.groupId === groupId ? dropOverlay.value.zone : "center";
  dropOverlay.value = null;
  tabDrop.value = null;
  props.onDropPanel({ stage: props.stage, targetGroupId: groupId, zone });
}

function clearDragHints() {
  dropOverlay.value = null;
  tabDrop.value = null;
}
</script>

<template>
  <section ref="stageEl" class="stage" @dragleave.self="clearDragHints" @drop="clearDragHints">
    <template v-for="area in snapshot.visibleAreas" :key="area.group ?? area.id">
      <div
        v-if="area.group !== null && groups.get(area.group)"
        :ref="(el) => setGroupRef(area.group, el)"
        class="area-group"
        :class="[
          `tabs-${groupStyleInfo(area).tabs}`,
          `tabs-edge-${groupStyleInfo(area).edge}`,
          {
            'active-group': activeGroupId === area.group,
            collapsed: groupStyleInfo(area).collapsed,
            sliding: snapshot.sliding.has(area.group),
            'slide-x': slideMetaOf(area.group)?.axis === 'x',
            'slide-y': slideMetaOf(area.group)?.axis === 'y',
            'slide-trailing': Boolean(slideMetaOf(area.group)?.trailing),
          },
        ]"
        :data-group-id="area.group"
        :style="{
          left: `${area.x}px`,
          top: `${area.y}px`,
          width: `${area.w}px`,
          height: `${area.h}px`,
          '--slide-size': slideMetaOf(area.group) ? `${slideMetaOf(area.group).contentSize}px` : undefined,
        }"
        @pointerdown.capture="onSelectGroup(area.group)"
      >
        <div
          v-show="groupStyleInfo(area).tabs !== 'none'"
          class="area-group-header"
          @dragover="onHeaderDragOver(area.group, $event)"
          @drop="onHeaderDrop(area.group, $event)"
        >
          <PanelHeaderBar
            v-if="getGroupZones(area.group, 'left').length"
            :items="getGroupZones(area.group, 'left')"
            :context="getHeaderContext(area.group)"
          />
          <div class="area-tabs" role="tablist">
            <div
              v-for="panelId in groups.get(area.group).panels"
              :key="panelId"
              class="area-tab"
              :class="{
                'active-tab': groups.get(area.group).activePanel === panelId,
                'drop-before': tabDrop?.groupId === area.group && tabDrop?.panelId === panelId && !tabDrop.after,
                'drop-after': tabDrop?.groupId === area.group && tabDrop?.panelId === panelId && tabDrop.after,
              }"
              draggable="true"
              @dragstart="startTabDrag(panelId, area.group, $event)"
              @dragover="onTabDragOver(area.group, panelId, $event)"
              @dragleave="tabDrop = null"
              @drop="onTabDrop(area.group, panelId, $event)"
            >
              <PanelTab
                v-if="panelsMap.get(panelId)"
                :panel-id="panelId"
                :kind="panelsMap.get(panelId).kind"
                :title="panelsMap.get(panelId).title"
                :status="panelsMap.get(panelId).status"
                :group-id="area.group"
                :active="groups.get(area.group).activePanel === panelId"
                :icon="panels[panelsMap.get(panelId).kind]?.icon"
                @select="onSelectPanel(area.group, panelId)"
                @toggle="onToggleGroup(area.group, $event)"
                @close="onClosePanel(panelId)"
              />
            </div>
          </div>
          <div
            class="area-tabs-void"
            :class="{ 'drop-end': tabDrop?.groupId === area.group && tabDrop?.panelId === null }"
            @dragover="onHeaderDragOver(area.group, $event)"
            @drop="onHeaderDrop(area.group, $event)"
          />
          <PanelHeaderBar
            v-if="getGroupZones(area.group, 'center').length"
            :items="getGroupZones(area.group, 'center')"
            :context="getHeaderContext(area.group)"
          />
          <PanelHeaderBar
            :items="getGroupZones(area.group, 'right')"
            :context="getHeaderContext(area.group)"
            :window-controls="windowControls?.get(area.group) ?? null"
          />
        </div>
        <div
          :ref="(el) => setHost(area.group, el)"
          class="area-group-content"
          @dragover="onContentDragOver(area.group, $event)"
          @dragleave="dropOverlay?.groupId === area.group && (dropOverlay = null)"
          @drop="onContentDrop(area.group, $event)"
        >
          <div
            v-if="dropOverlay?.groupId === area.group"
            class="area-drop-overlay"
            :class="`zone-${dropOverlay.zone}`"
          />
        </div>
      </div>
    </template>

    <div class="area-layer" :class="{ resizing: snapshot.held }">
      <div
        v-for="(empty, index) in snapshot.empties"
        :key="index"
        class="area-empty"
        :class="{ over: snapshot.hovered === empty.id }"
        :style="{ left: `${empty.x}px`, top: `${empty.y}px`, width: `${empty.w}px`, height: `${empty.h}px` }"
        @dragover.prevent="stage.setHovered(empty.id)"
        @dragleave="stage.setHovered(null)"
        @drop.prevent="stage.setHovered(null); onDropPanel({ stage, emptyId: empty.id, zone: 'empty' })"
      />
      <div
        v-for="line in snapshot.dividers"
        :key="sashKey(line)"
        class="area-divider"
        :class="line.axis"
        :style="line.axis === 'x' ? { left: `${line.pos}px`, top: `${line.start}px`, height: `${line.end - line.start}px` } : { top: `${line.pos}px`, left: `${line.start}px`, width: `${line.end - line.start}px` }"
      />
      <div
        v-for="chain in snapshot.sashes"
        :key="sashKey(chain)"
        class="area-sash"
        :class="[chain.axis, { held: stage.isHeld(chain) }]"
        :style="chain.axis === 'x' ? { left: `${chain.pos - 2}px`, top: `${chain.start}px`, height: `${chain.end - chain.start}px` } : { top: `${chain.pos - 2}px`, left: `${chain.start}px`, width: `${chain.end - chain.start}px` }"
        :title="t('area.sash_title')"
        @pointerdown="stageEl && stage.startSash(chain, $event, stageEl)"
      />
      <div
        v-for="corner in snapshot.corners"
        :key="`${sashKey(corner.x)}@${sashKey(corner.y)}`"
        class="area-corner"
        :title="t('area.corner_title')"
        :style="{ left: `${corner.x.pos - 5}px`, top: `${corner.y.pos - 5}px` }"
        @pointerdown="stageEl && stage.startCorner(corner, $event, stageEl)"
      />
    </div>

    <button
      v-if="emptyButtonText"
      type="button"
      class="empty-window-open-panel"
      :disabled="emptyButtonDisabled"
      @click="onEmptyAction?.($event)"
    >
      {{ emptyButtonText }}
    </button>
  </section>
</template>
