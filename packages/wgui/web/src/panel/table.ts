import { computed, reactive, ref, shallowRef, toValue, watch, type MaybeRefOrGetter } from "vue";
import { decodeTableWindow, type DataStreamHandle, type LatticeValue } from "../../packages/lattice-sdk/src/index.ts";
import { client } from "../client.js";
import { messageOf, mirror } from "./mirror.ts";
import { useDescription } from "./exports.ts";
import { nodeIdOf, type NodeSource } from "./nodes.ts";

export interface TableQuery {
  first: number;
  count: number;
  /** Highest rate of updates; the runtime sends a window only when the table changed. */
  hz?: number;
}

export interface Table {
  readonly columns: string[];
  /** Rows of the window in table order, cells in column order. */
  readonly rows: LatticeValue[][];
  /** The same rows keyed by column name. */
  readonly records: Record<string, LatticeValue>[];
  readonly total: number;
  readonly error: string | null;
}

const DefaultHz = 10;

/** A window of a named `Lattice::Table` export of a node, streamed while the component lives. */
export function useTable(node: NodeSource, name: string, query: MaybeRefOrGetter<TableQuery>): Table {
  const description = useDescription(node);
  const descriptor = computed(() => description.value?.tables?.find((t) => t.name === name) ?? null);
  const columns = computed(() => descriptor.value?.columns.map((column) => column.name) ?? []);
  const rows = shallowRef<LatticeValue[][]>([]);
  const total = ref(0);
  const error = ref<string | null>(null);
  let activeStream: DataStreamHandle | null = null;

  watch([() => descriptor.value?.id ?? null, () => mirror.value.connected], ([tableId, connected], _, onCleanup) => {
    rows.value = [];
    total.value = 0;
    error.value = null;
    if (tableId === null || !connected) return;
    const { first, count, hz = DefaultHz } = toValue(query);
    const stream = client.sdk.dataStream({
      table: tableId,
      params: { first, count },
      hz,
      onData: (view) => {
        try {
          const window = decodeTableWindow(view);
          rows.value = window.rows;
          total.value = window.total;
          error.value = null;
        } catch (failure) {
          error.value = messageOf(failure);
        }
      },
      onUnsupported: () => {
        const owner = nodeIdOf(node);
        error.value = `${owner !== null ? client.sdk.pathOf(owner) : ""}/${name} does not stream table windows`;
      },
    });
    activeStream = stream;
    onCleanup(() => {
      if (activeStream === stream) activeStream = null;
      stream.close();
    });
  }, { immediate: true });

  watch(
    [() => toValue(query).first, () => toValue(query).count, () => toValue(query).hz ?? DefaultHz],
    ([first, count, hz]) => { activeStream?.configure({ first, count }, hz); },
  );

  const records = computed(() => rows.value.map((row) =>
    Object.fromEntries(columns.value.map((name, index) => [name, row[index] ?? null]))));
  return reactive({ columns, rows, records, total, error });
}
