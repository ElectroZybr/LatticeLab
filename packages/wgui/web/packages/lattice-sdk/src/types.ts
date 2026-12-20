export type NodeId = number;
export type ExportId = number;
export type ChannelKind = "frame" | "data" | "terminal" | (string & {});

export type LatticeValue =
  | null
  | boolean
  | number
  | string
  | LatticeValue[]
  | { [key: string]: LatticeValue };

export interface ProtocolError {
  code: string;
  message: string;
  begin?: number;
  end?: number;
  expected?: string;
}

export interface TreeNode {
  id: NodeId;
  parent: NodeId | null;
  depth: number;
  name: string;
  type: string;
  implementation?: string;
  retiring?: boolean;
  status?: string | { state: string; detail: string };
  children?: NodeId[];
  [key: string]: unknown;
}

export interface PendingChoice {
  name: string;
  param: ExportId;
  options: LatticeValue[];
  [key: string]: unknown;
}

export interface TreeSnapshot {
  nodes: TreeNode[];
  pending: PendingChoice[];
  revision: number;
  [key: string]: unknown;
}

export interface LinkThrough {
  state: "ready" | "broken" | "stale" | "incompatible";
  path: string;
  source?: ExportId;
  node?: NodeId;
  choices?: LatticeValue[];
}

export interface LinkInfo {
  name: string;
  broken?: boolean;
  through?: LinkThrough;
}

export interface ParamRules {
  min?: number;
  max?: number;
  step?: number;
  scale?: string;
  unit?: string;
  choices?: LatticeValue[];
  locked?: boolean;
  [key: string]: unknown;
}

export interface ExportDescriptor {
  id: ExportId;
  name: string;
  path?: string;
  kind: "param" | "action" | "view";
  type?: string;
  value?: LatticeValue;
  locked?: boolean;
  linked?: boolean;
  link?: LinkInfo | null;
  referenceCount?: number;
  effectiveRange?: [number, number];
  rules?: ParamRules;
  unit?: unknown;
  commitOnRelease?: boolean;
  relativePointer?: boolean;
  args?: Array<{ name: string; type: string }>;
  arguments?: Array<{ name: string; type: string }>;
  [key: string]: unknown;
}

export interface TableColumnDescriptor {
  name: string;
  type?: string;
  unit?: string;
  readable?: boolean;
  editable?: boolean;
}

export interface TableDescriptor {
  id: ExportId;
  name: string;
  columns: TableColumnDescriptor[];
  canAddRow?: boolean;
  canRemoveRow?: boolean;
  actions?: ExportId[] | Record<string, ExportId>;
  locked?: boolean;
  setExport?: ExportId;
}

export interface NodeDescription {
  id: NodeId;
  name: string;
  type: string;
  path?: string;
  implementation?: string;
  status?: string;
  exports: ExportDescriptor[];
  tables?: TableDescriptor[];
  [key: string]: unknown;
}

export interface ReferenceEntry {
  id: ExportId;
  node: NodeId;
  name: string;
  path: string;
}

export interface TableWindow {
  total: number;
  rows: LatticeValue[][];
  types: string[];
}

export type BatchOp =
  | { op: "set"; id: ExportId; value: LatticeValue; gesture?: string }
  | { op: "reset"; id: ExportId }
  | { op: "setLock"; id: ExportId; locked: boolean }
  | { op: "link"; id: ExportId; target: string; gesture?: string }
  | { op: "unlink"; id: ExportId }
  | { op: "setCell"; id: ExportId; row: number; column: string; value: LatticeValue; gesture?: string }
  | { op: "invoke"; id: ExportId; args?: LatticeValue[] };

export type WatchCallback = (
  value: LatticeValue | undefined,
  link: LinkInfo | null | undefined,
  referenceCount: number | undefined,
) => void;

export interface ChannelBinaryPacket {
  channel: number;
  a: number;
  b: number;
  kind: number;
  sequence: number;
  view: DataView;
  bytes: Uint8Array;
}

export interface ChannelOptions {
  openParams?: Record<string, unknown> | (() => Record<string, unknown>);
  onOpen?: (reply: Record<string, unknown>, id: number) => void;
  onBinary?: (packet: ChannelBinaryPacket) => void;
  onMeta?: (message: Record<string, unknown>) => void;
  onUnsupported?: () => void;
  onClosed?: () => void;
}

export interface ChannelHandle {
  id: () => number;
  send: (fields: Record<string, unknown>) => void;
  write: (data: Uint8Array | ArrayBuffer | string) => void;
  ack: () => void;
  close: () => void;
}

export interface DataStreamOptions {
  table?: ExportId;
  panel?: string;
  source?: string;
  params?: Record<string, LatticeValue>;
  hz?: number;
  onData?: (view: DataView, sequence: number) => void;
  onUnsupported?: () => void;
  onClosed?: () => void;
}

export interface DataStreamHandle {
  configure: (params?: Record<string, LatticeValue>, hz?: number) => void;
  close: () => void;
}

export interface LatticeState {
  connected: boolean;
  nodes: TreeNode[];
  pending: PendingChoice[];
  revision: number;
  error: string | null;
  errorCode: string | null;
}

export interface LatticeClientOptions {
  url?: string | null;
  token?: string | null;
  protocol?: number;
  reconnectMs?: number;
  watchHz?: number;
  onSnapshot?: (snapshot: TreeSnapshot) => void;
  onEvent?: (message: Record<string, unknown>) => boolean | void;
  onOpen?: (snapshot: TreeSnapshot | undefined) => void | Promise<void>;
  onClose?: () => void;
  onError?: (error: ProtocolError) => void;
}
