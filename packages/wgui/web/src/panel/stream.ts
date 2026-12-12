import { onScopeDispose, toValue, watch, type MaybeRefOrGetter } from "vue";
import type { LatticeValue } from "../../packages/lattice-sdk/src/index.ts";
import { client } from "../client.js";
import { usePanel } from "./panel.ts";

export interface PanelDataStreamOptions {
  /** DataStreamAPI implementation name (`<Package>::<Implementation>`). */
  source: string;
  params: MaybeRefOrGetter<Record<string, LatticeValue>>;
  hz?: MaybeRefOrGetter<number>;
  onData(view: DataView, sequence: number): void;
  onUnsupported?(): void;
  onClosed?(): void;
}

/** Panel-scoped binary `DataStreamAPI` channel; reconfigures reactively without closing and closes on dispose. */
export function useDataStream(options: PanelDataStreamOptions): void {
  const panel = usePanel();
  const currentParams = (): Record<string, LatticeValue> => toValue(options.params);
  const currentHz = (): number => toValue(options.hz) ?? 60;

  const stream = client.sdk.dataStream({
    panel: panel.id,
    source: options.source,
    params: currentParams(),
    hz: currentHz(),
    onData: options.onData,
    onUnsupported: options.onUnsupported,
    onClosed: options.onClosed,
  });

  watch(
    () => [JSON.stringify(currentParams()), currentHz()] as const,
    () => { stream.configure(currentParams(), currentHz()); },
  );

  onScopeDispose(() => { stream.close(); }, true);
}
