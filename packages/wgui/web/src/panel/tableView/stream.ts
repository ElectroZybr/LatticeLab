import { nextTick, ref, shallowRef, watch, type ComputedRef, type Ref } from "vue";
import {
  decodeTableColumns, readTableCell,
  type BinaryTableColumns, type DataStreamHandle, type ExportId, type LatticeValue,
} from "../../../packages/lattice-sdk/src/index.ts";
import { client } from "../../client.js";
import { messageOf } from "../mirror.ts";
import { uiTypeForBinary, type TableColumn, type TableDescriptor, type TableError, type TableOverrides } from "./types.ts";

const PollMs = 400;

export interface TableStreamOptions {
  tableId: ComputedRef<ExportId | null>;
  columns: ComputedRef<TableColumn[]>;
  tableDesc: ComputedRef<TableDescriptor | null>;
  overrides: () => TableOverrides | undefined;
  body: Ref<HTMLElement | null>;
  measureRange: (currentCount: number, knownHeight?: number) => { start: number; count: number } | null;
  invalidateOffset: () => void;
  getHz: () => number;
  growRows: (rows: LatticeValue[][]) => void;
  growBinary: (decoded: BinaryTableColumns) => void;
  scheduleDraw: () => void;
  drawNow: () => void;
  onNodeReset: () => void;
}

export function useTableStream(opts: TableStreamOptions) {
  const total = ref(0);
  const start = ref(0);
  const count = ref(0);
  const hasData = ref(false);
  const colKinds = shallowRef<number[]>([]);
  const types = shallowRef<Array<string | null>>([]);
  const error = ref<TableError | null>(null);

  let timer: ReturnType<typeof setInterval> | null = null;
  let stream: DataStreamHandle | null = null;
  let streamSupported = true;
  let latest = 0;
  let inFlight = false;
  let pendingLoad = false;
  let loadedStart = -1;
  let loadedCount = -1;
  let configuredStart = -1;
  let configuredCount = -1;
  let alive = true;
  let latestBinary: BinaryTableColumns | null = null;
  let pendingBinary: DataView | null = null;
  let jsonRows = new Map<number, LatticeValue[]>();
  let binaryRaf = 0;

  function hasRowData(row: number): boolean {
    if (row < 0) return false;
    if (latestBinary && row >= latestBinary.first && row < latestBinary.first + latestBinary.count) return true;
    return jsonRows.has(row);
  }

  function readRawCell(row: number, column: number): LatticeValue | undefined {
    if (latestBinary && row >= latestBinary.first && row < latestBinary.first + latestBinary.count) {
      return readTableCell(latestBinary.columns[column], latestBinary.types[column], row - latestBinary.first);
    }
    return jsonRows.get(row)?.[column];
  }

  function updateRange(knownHeight?: number): void {
    const measured = opts.measureRange(count.value, knownHeight);
    if (!measured) return;
    start.value = measured.start;
    count.value = measured.count;
  }

  function configureStream(): void {
    if (!stream || !streamSupported) return;
    const first = start.value;
    const winCount = Math.max(count.value, 1);
    if (first === configuredStart && winCount === configuredCount) return;
    configuredStart = first;
    configuredCount = winCount;
    stream.configure({ first, count: winCount });
  }

  async function load(): Promise<void> {
    const id = opts.tableId.value;
    if (id === null) return;
    updateRange();
    const request = ++latest;
    const reqStart = start.value;
    const reqCount = Math.max(count.value, 1);
    inFlight = true;
    pendingLoad = false;
    try {
      const win = await client.sdk.rows(id, reqStart, reqCount);
      if (request !== latest) return;
      loadedStart = reqStart;
      loadedCount = count.value;
      const wasEmpty = total.value === 0;
      total.value = win.total;
      if (wasEmpty && total.value > 0) void nextTick(opts.invalidateOffset);
      if (win.types?.length) types.value = win.types;
      jsonRows = new Map(win.rows.map((row, index) => [reqStart + index, row]));
      hasData.value = true;
      opts.growRows(win.rows);
      opts.scheduleDraw();
    } catch (failure) {
      if (request === latest) error.value = { message: messageOf(failure) };
    } finally {
      if (request === latest) {
        inFlight = false;
        if (pendingLoad && alive && !streamSupported) { pendingLoad = false; requestLoad(true); }
      }
    }
  }

  function requestLoad(force = true, knownHeight?: number, immediateDraw = false): void {
    updateRange(knownHeight);
    if (immediateDraw) opts.drawNow();
    else opts.scheduleDraw();
    if (streamSupported) { configureStream(); return; }
    if (!force && start.value === loadedStart && count.value === loadedCount) return;
    if (inFlight) { pendingLoad = true; return; }
    void load();
  }

  function startFallbackPolling(): void {
    streamSupported = false;
    stream?.close();
    stream = null;
    latestBinary = null;
    pendingBinary = null;
    if (!timer && alive) timer = setInterval(() => {
      if (!streamSupported && !inFlight && opts.body.value?.checkVisibility()) requestLoad(true);
    }, PollMs);
    requestLoad(true);
  }

  function applyPendingBinary(): void {
    binaryRaf = 0;
    const view = pendingBinary;
    pendingBinary = null;
    if (!view || !alive) return;
    let decoded: BinaryTableColumns;
    try {
      decoded = decodeTableColumns(view);
    } catch (failure) {
      error.value = { message: messageOf(failure) };
      return;
    }
    latestBinary = decoded;
    const wasEmpty = total.value === 0;
    if (total.value !== decoded.total) total.value = decoded.total;
    if (wasEmpty && total.value > 0) void nextTick(opts.invalidateOffset);
    if (colKinds.value.length !== decoded.types.length) colKinds.value = Array.from(decoded.types);
    if (types.value.length !== decoded.types.length) types.value = Array.from(decoded.types, uiTypeForBinary);
    if (!hasData.value) hasData.value = true;
    opts.growBinary(decoded);
    opts.drawNow();
  }

  function openStream(): void {
    stream?.close();
    stream = null;
    if (timer) { clearInterval(timer); timer = null; }
    streamSupported = true;
    latestBinary = null;
    pendingBinary = null;
    const targetTable = opts.tableId.value;
    if (targetTable === null) return;
    updateRange();
    configuredStart = start.value;
    configuredCount = Math.max(count.value, 1);
    stream = client.sdk.dataStream({
      table: targetTable,
      params: { first: configuredStart, count: configuredCount },
      hz: opts.getHz(),
      onData: (view) => {
        if (!alive || opts.tableId.value !== targetTable) return;
        pendingBinary = view;
        if (!binaryRaf) binaryRaf = requestAnimationFrame(applyPendingBinary);
      },
      onUnsupported: () => { if (alive && opts.tableId.value === targetTable) startFallbackPolling(); },
      onClosed: () => { if (alive && opts.tableId.value === targetTable) startFallbackPolling(); },
    });
  }

  async function commit(row: number, column: number, value: LatticeValue, gesture?: string | null): Promise<void> {
    const id = opts.tableId.value;
    const colName = opts.columns.value[column]?.name;
    if (id === null || !colName) return;
    try {
      await client.sdk.setCell(id, row, colName, value, gesture ? { gesture } : undefined);
      error.value = null;
    } catch (failure) {
      error.value = { row, column, message: messageOf(failure) };
    }
    if (!streamSupported) await load();
    else opts.scheduleDraw();
  }

  async function toggleLock(): Promise<void> {
    const setExport = opts.tableDesc.value?.setExport;
    if (setExport === undefined) return;
    try { await client.sdk.setLock(setExport, !opts.tableDesc.value?.locked); }
    catch (failure) { error.value = { message: messageOf(failure) }; }
  }

  async function revert(row: number): Promise<void> {
    const id = opts.tableId.value;
    const ov = opts.overrides();
    if (id === null || !ov) return;
    try {
      await ov.revertRow(id, row);
      error.value = null;
      if (!streamSupported) await load();
      else opts.scheduleDraw();
    } catch (failure) {
      error.value = { row, column: 0, message: messageOf(failure) };
    }
  }

  watch(opts.tableId, () => {
    ++latest; inFlight = false; pendingLoad = false;
    loadedStart = loadedCount = configuredStart = configuredCount = -1;
    latestBinary = null; pendingBinary = null;
    if (binaryRaf) { cancelAnimationFrame(binaryRaf); binaryRaf = 0; }
    jsonRows = new Map(); hasData.value = false; colKinds.value = []; types.value = [];
    total.value = 0; error.value = null;
    opts.onNodeReset();
    openStream();
  });

  function stop(): void {
    alive = false; ++latest; inFlight = false; pendingLoad = false;
    stream?.close(); stream = null;
    if (timer) { clearInterval(timer); timer = null; }
    if (binaryRaf) cancelAnimationFrame(binaryRaf);
  }

  return {
    total, start, count, hasData, colKinds, types, error,
    hasRowData, readRawCell, commit, toggleLock, revert, openStream, requestLoad, stop,
    setHz: (hz: number) => { if (stream && streamSupported) stream.configure(undefined, hz); },
  };
}
