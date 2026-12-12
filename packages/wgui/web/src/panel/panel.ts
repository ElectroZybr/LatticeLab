import { computed, inject, provide, reactive, type InjectionKey } from "vue";
import type { NodeId } from "../../packages/lattice-sdk/src/index.ts";
import { useParam } from "./exports.ts";
import { mirror } from "./mirror.ts";
import { useNode, type NodeRef } from "./nodes.ts";

/** An open panel as the shell keeps it: lives while the panel is open, moves with it between windows. */
export interface PanelRecord {
  id: string;
  kind: string;
  group: string;
  /** Tab title the panel shows instead of the title of its kind; null — the kind's. */
  title: string | null;
  /** Tab status of the panel (`running`, `exited`, …); null — none. */
  status: string | null;
}

export interface PanelContext {
  readonly id: string;
  readonly kind: string;
  /** The `Panel` node of this panel in the tree: its parameters persist, its children live with the panel. */
  readonly node: NodeRef;
  title: string | null;
  status: string | null;
}

const PanelKey: InjectionKey<PanelContext> = Symbol("wgui.panel");

/** For the shell only: gives the view of `record` its context. */
export function providePanel(record: () => PanelRecord): void {
  const node = useNode(() => ({ type: "Panel", name: record().id }));
  provide(PanelKey, reactive({
    id: computed(() => record().id),
    kind: computed(() => record().kind),
    node,
    title: computed({ get: () => record().title, set: (title) => { record().title = title || null; } }),
    status: computed({ get: () => record().status, set: (status) => { record().status = status || null; } }),
  }));
}

/** The panel this component is drawn in; outside of a panel it is an error. */
export function usePanel(): PanelContext {
  const context = inject(PanelKey, null);
  if (!context) throw new Error("usePanel() is called outside of a panel");
  return context;
}

export interface Selection {
  readonly selected: NodeId | null;
  select(id: NodeId | null): void;
}

/** The node selected in the workspace, backed by the `Wgui/selected` parameter. */
export function useSelection(): Selection {
  const selectedParam = useParam<number>(useNode({ type: "Workspace" }), "selected");
  return reactive({
    selected: computed(() => mirror.value.selected),
    select: (id: NodeId | null) => { void selectedParam.set(id ?? -1); },
  });
}
