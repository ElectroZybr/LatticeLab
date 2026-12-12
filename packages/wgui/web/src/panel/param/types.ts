import type { ExportId, LatticeValue, NodeId } from "../../../packages/lattice-sdk/src/index.ts";

export interface UnitOption {
  symbol: string;
  display?: string;
  name: string;
  scale: number;
  offset?: number;
  families?: string[];
}

export interface UnitPrefix {
  symbol: string;
  display?: string;
  name: string;
  scale: number;
  family?: string;
}

export interface UnitMetadata {
  symbol: string;
  name: string;
  quantity?: string;
  scale?: number;
  offset?: number;
  unknown?: boolean;
  displayBase?: string;
  displayPrefix?: string;
  units?: UnitOption[];
  prefixes?: UnitPrefix[];
}

export interface UnitPick {
  base: string;
  prefix: string;
}

export interface UnitSelection extends UnitPick {
  symbol: string;
  name: string;
  scale: number;
  offset: number;
}

export interface NumericSettingsData {
  owner?: NodeId;
  step?: number;
  scale?: string;
  sensitivity?: number;
  relativeSensitivity?: boolean;
  unit?: string;
  configuredStep?: number;
}

export interface NumericFieldEntry {
  id: ExportId;
  value: LatticeValue;
}

export type NumericEditorFields = Record<string, NumericFieldEntry>;

export interface ParamOverrides {
  readonly available: boolean;
  readonly params: ReadonlyMap<ExportId, LatticeValue>;
  readonly ranges: ReadonlyMap<ExportId, [number, number]>;
  revert(id: ExportId): Promise<void>;
  revertRange(id: ExportId): Promise<void>;
}

export interface ParamErrorInfo {
  code?: string;
  message: string;
  expected?: string[];
}

export interface NavigateTarget {
  id?: ExportId;
  node: NodeId;
}
