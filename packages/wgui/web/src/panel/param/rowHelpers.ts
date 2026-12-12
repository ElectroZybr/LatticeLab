import { computed, onBeforeUnmount, type ComputedRef, type Ref } from "vue";
import type { ExportDescriptor, ExportId, LatticeValue } from "../../../packages/lattice-sdk/src/index.ts";
import { client } from "../../client.js";
import { snapBoundaryAction } from "../../shell/workspaceActions.ts";
import { normalizeLinkPath, readClipboardText, useContextTarget, writeClipboardText } from "../../controls/contextMenu.js";
import { rowControlsOf } from "../../rowNavigation.js";
import { useWatchedParam } from "../exports.ts";
import { nodeIdOf, type NodeSource } from "../nodes.ts";
import { toParamError } from "./input.ts";
import type { NavigateTarget, ParamErrorInfo } from "./types.ts";

/** Resolves a live ExportDescriptor either from a direct `entry` prop or from `(node, name)`. */
export function useParamEntry(
  props: { entry?: ExportDescriptor; node?: NodeSource; name?: string },
): ComputedRef<ExportDescriptor | undefined> {
  const watched = useWatchedParam(
    () => (props.entry || !props.node ? null : nodeIdOf(props.node)),
    () => (props.entry ? undefined : props.name),
  );
  return computed(() => props.entry ?? watched.value);
}

interface BoundaryGesture {
  pointer: number;
  start: number;
  source: ExportId;
  gestureId: string;
  listeners: AbortController;
  last?: number;
}

export interface BoundaryDragOptions {
  id: () => ExportId | undefined;
  effectiveRange: () => [number, number] | undefined;
  value: () => LatticeValue | undefined;
  source: () => ExportId | undefined;
  onError: (error: ParamErrorInfo) => void;
}

export function useBoundaryDrag(options: BoundaryDragOptions) {
  let gesture: BoundaryGesture | null = null;
  let gestureSeq = 0;
  let editGesture: string | null = null;

  const nextGestureId = (): string => `g:${options.id() ?? 0}:${++gestureSeq}`;
  const startGesture = (): void => { if (!editGesture) editGesture = nextGestureId(); };
  const endGesture = (): void => { editGesture = null; };

  function endBoundaryDrag(event?: Event): void {
    const pointerEvent = event as PointerEvent | undefined;
    if (pointerEvent && pointerEvent.type !== "blur" && pointerEvent.pointerId !== gesture?.pointer) return;
    const ended = gesture;
    gesture = null;
    if (editGesture === ended?.gestureId) editGesture = null;
    ended?.listeners.abort();
    const exportId = options.id();
    if (pointerEvent?.type === "pointerup" && ended?.last !== undefined && exportId !== undefined) {
      void snapBoundaryAction(exportId, ended.source, ended.last, ended.gestureId).catch((failure) => {
        options.onError(toParamError(failure));
      });
    }
  }

  function beginBoundaryDrag(event: PointerEvent): void {
    const currentValue = options.value();
    const exportId = options.id();
    if (event.button !== 0 || !options.effectiveRange() || typeof currentValue !== "number" || !Number.isFinite(currentValue) || exportId === undefined) return;
    const target = event.target as HTMLElement | null;
    if (!target?.closest(".number-drag, .number-slider")) return;
    endBoundaryDrag();
    const view = target.ownerDocument.defaultView;
    if (!view) return;
    const listeners = new view.AbortController();
    const gestureId = editGesture ?? nextGestureId();
    editGesture = gestureId;
    gesture = {
      pointer: event.pointerId,
      start: currentValue,
      source: options.source() ?? exportId,
      gestureId,
      listeners,
    };
    for (const name of ["pointerup", "pointercancel", "lostpointercapture", "blur"]) {
      view.addEventListener(name, endBoundaryDrag, { signal: listeners.signal });
    }
  }

  function trackNativeValue(nativeNext: LatticeValue, source: ExportId | null): boolean {
    const exportId = options.id();
    if (!gesture || typeof nativeNext !== "number" || !Number.isFinite(nativeNext)) return true;
    if (gesture.source !== (source ?? exportId)) return false;
    gesture.last = nativeNext;
    return true;
  }

  onBeforeUnmount(() => {
    endBoundaryDrag();
    editGesture = null;
  });

  return {
    beginBoundaryDrag,
    startGesture,
    endGesture,
    trackNativeValue,
    activeStart: (): number | undefined => gesture?.start,
    activeGestureId: (): string | undefined => editGesture ?? gesture?.gestureId,
  };
}

function activateControl(event: KeyboardEvent, target: HTMLElement | null, mode: "click" | "focus"): boolean {
  if (!target) return false;
  event.preventDefault();
  if (mode === "click") target.click();
  else target.focus({ preventScroll: true });
  return true;
}

export function handleParamRowKeydown(event: KeyboardEvent): void {
  if (event.altKey || event.ctrlKey || event.metaKey) return;
  const row = event.currentTarget as HTMLElement | null;
  if (!row || event.target !== row) return;
  if (event.key === "Enter") {
    if (activateControl(event, row.querySelector<HTMLElement>('.value input[type="checkbox"]'), "click")) return;
    if (activateControl(event, row.querySelector<HTMLElement>(".value .wgui-select"), "click")) return;
    const textInput = row.querySelector<HTMLElement>('.value input[type="text"], .value input:not([type])');
    const controls = rowControlsOf(row) as HTMLElement[];
    const fallback = controls.find((el) => el.closest(".value")) ?? controls[0] ?? null;
    activateControl(event, textInput ?? fallback, "focus");
    return;
  }
  if (event.key !== " ") return;
  if (activateControl(event, row.querySelector<HTMLElement>('.value input[type="checkbox"]'), "click")) return;
  if (activateControl(event, row.querySelector<HTMLElement>(".value .wgui-select"), "click")) return;
  if (activateControl(event, row.querySelector<HTMLElement>('.value input[type="range"]'), "focus")) return;
  if (activateControl(event, row.querySelector<HTMLElement>(".value button.swatch"), "click")) return;
  activateControl(event, row.querySelector<HTMLElement>('.value input:not([type="hidden"])'), "focus");
}

export interface ParamContextOptions {
  rowEl: Ref<HTMLElement | null>;
  entry: ComputedRef<ExportDescriptor | undefined>;
  locked: ComputedRef<boolean>;
  commit: (next: LatticeValue) => Promise<boolean> | void;
  unlink: () => Promise<boolean> | void;
  navigate: (target: NavigateTarget) => void;
  onError: (error: ParamErrorInfo) => void;
  t: (key: string) => string;
}

export function useParamContextMenu(options: ParamContextOptions): void {
  async function pasteLink(view: Window | null): Promise<void> {
    let text: string;
    try { text = await readClipboardText(view); }
    catch { options.onError({ message: options.t("param.error.clipboard_unavailable") }); return; }
    const linkPath = normalizeLinkPath(text);
    if (!linkPath) { options.onError({ message: options.t("param.error.clipboard_not_path") }); return; }
    await options.commit(linkPath);
  }

  useContextTarget(options.rowEl, "param", ({ target }: { target?: HTMLElement | null }) => {
    const current = options.entry.value;
    if (!current || target?.closest?.(".floating-panel")) return null;
    const axis = target?.closest<HTMLElement>("[data-wgui-axis]")?.dataset?.wguiAxis ?? "";
    const exportPath = current.path ?? "";
    const axisPath = axis && exportPath ? `${exportPath}.${axis}` : "";
    const view = options.rowEl.value?.ownerDocument.defaultView ?? globalThis.window;
    const through = current.link?.through;
    return {
      exportPath, axis, axisPath, exportId: current.id, exportName: current.name,
      commands: {
        copy_axis_path: { hidden: !axisPath, labelArgs: { axis }, run: () => void writeClipboardText(axisPath, view) },
        copy_path: { hidden: !exportPath, showBind: !axisPath, run: () => void writeClipboardText(exportPath, view) },
        paste_link: { disabled: options.locked.value, run: () => void pasteLink(view) },
        go_to_source: { hidden: through?.node === undefined, run: () => options.navigate({ id: through!.source, node: through!.node! }) },
        unlink: { hidden: !current.link || options.locked.value, run: () => void options.unlink() },
      },
    };
  });
}
