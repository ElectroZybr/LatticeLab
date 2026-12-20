import { BinaryColumn, type ExportId, type LatticeValue } from "../../../packages/lattice-sdk/src/index.ts";

export interface TableColumn {
  name: string;
  type?: string;
  unit?: string;
  readable?: boolean;
  editable?: boolean;
}

export interface TableDescriptor {
  id: ExportId;
  name: string;
  columns: TableColumn[];
  canAddRow?: boolean;
  canRemoveRow?: boolean;
  actions?: ExportId[] | Record<string, ExportId>;
  locked?: boolean;
  setExport?: ExportId;
}

export interface TableOverrides {
  readonly available: boolean;
  readonly tables: ReadonlyMap<ExportId, ReadonlyMap<number, Record<string, LatticeValue>>>;
  revertRow(table: ExportId, row: number): Promise<void>;
}

export interface ColumnLayout {
  indexLeft: number;
  indexWidth: number;
  gutterPx: number;
  paddingInlinePx: number;
  colLefts: Float64Array;
  colRights: Float64Array;
  totalWidth: number;
}

export interface CanvasWindow {
  wrapHeight: number;
  canvasOffsetY: number;
  firstRow: number;
  lastRow: number;
}

export interface HitCell {
  row: number;
  col: number;
}

export interface CellCoord {
  row: number;
  col: number;
}

export interface TableError {
  row?: number;
  column?: number;
  message: string;
}

export interface TableTheme {
  fieldBg: string;
  fieldBorder: string;
  fieldText: string;
  fieldFont: string;
  fieldHeight: number;
  fieldRadius: number;
  textPadLeft: number;
  textPadRight: number;
  fieldBaselineOffset: number;
  indexBaselineOffset: number;
  readonlyBg: string;
  readonlyBorder: string;
  readonlyText: string;
  indexFont: string;
  indexColor: string;
  accent: string;
  hoverRowBg: string;
  danger: string;
  warning: string;
  bgSecondary: string;
  gutterPx: number;
  paddingInlinePx: number;
  headHeightPx: number;
  paddingBlockPx: number;
  maxCharWidth: number;
}

export interface TableFonts {
  fieldFont: string;
  labelFont: string;
  maxCharWidth: number;
}

export function uiTypeForBinary(kind: number): string | null {
  switch (kind) {
    case BinaryColumn.F32:
    case BinaryColumn.F64:
      return "float";
    case BinaryColumn.I32:
    case BinaryColumn.U32:
    case BinaryColumn.I64:
      return "int";
    case BinaryColumn.Bool:
      return "bool";
    case BinaryColumn.Rgba8:
    case BinaryColumn.Utf8:
      return "string";
    default:
      return null;
  }
}

export interface ActiveOverlay {
  row: number;
  col: number;
  column: TableColumn;
  type: string;
  left: number;
  width: number;
}
