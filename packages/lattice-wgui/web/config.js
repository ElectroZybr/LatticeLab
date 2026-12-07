// The user's values against the configuration, from the package Serialization by agreement (no build dependency):
// its node (type `Serializer`) exports `changes`, `overrides`, `revert`, `revertRange`, `revertRow`, `saveVariant` and
// `saveConfig`.
import { reactive } from "vue";
import { client } from "wgui";

// params and ranges: export → what the configuration gives it; tables: node → (row → {column: value});
// sections: node → {path, count} of modified params; modified: node → aggregated count under the node;
// targets: node → variant/resource save targets. saved: grows with every config/variant saved here.
export const overrides = reactive({
  params: new Map(),
  ranges: new Map(),
  tables: new Map(),
  sections: new Map(),
  modified: new Map(),
  targets: new Map(),
  choices: new Set(),
  available: false,
  saved: 0,
});

let followed = null; // the Serializer node
let actions = {}; // name → export id
let unwatch = null;
let latest = 0;

async function refresh() {
  if (!actions.overrides) return;
  const request = ++latest;
  const [result] = await client.request("invoke", { id: actions.overrides, args: [] }).catch(() => [null]);
  if (request !== latest || !result) return;
  overrides.params = new Map(Object.entries(result.params ?? {}).map(([id, value]) => [Number(id), value]));
  overrides.ranges = new Map(Object.entries(result.ranges ?? {}).map(([id, range]) => [Number(id), range]));
  overrides.tables = new Map(Object.entries(result.tables ?? {}).map(([node, rows]) => [
    Number(node),
    new Map(Object.entries(rows ?? {}).map(([row, cols]) => [Number(row), cols])),
  ]));
  overrides.sections = new Map(Object.entries(result.sections ?? {}).map(([id, section]) => [Number(id), section]));
  overrides.modified = new Map(Object.entries(result.modified ?? {}).map(([id, count]) => [Number(id), count]));
  overrides.targets = new Map(Object.entries(result.targets ?? {}).map(([id, list]) => [Number(id), list]));
  overrides.choices = new Set((result.choices ?? []).map(Number));
}

async function follow(serializer) {
  const request = ++latest;
  unwatch?.();
  unwatch = null;
  actions = {};
  followed = serializer?.id ?? null;
  overrides.params = new Map();
  overrides.ranges = new Map();
  overrides.tables = new Map();
  overrides.sections = new Map();
  overrides.modified = new Map();
  overrides.targets = new Map();
  overrides.choices = new Set();
  overrides.available = false;
  if (!serializer) return;
  const node = await client.request("node", { id: serializer.id }).catch(() => null);
  if (!node || request !== latest) return;
  for (const entry of node.exports) actions[entry.name] = entry.id;
  if (!actions.overrides || !actions.revert || !actions.changes) return;
  overrides.available = true;
  unwatch = client.watch(actions.changes, refresh);
}

/// Back to what the configuration gives the param.
export async function revert(id) {
  await client.request("invoke", { id: actions.revert, args: [id] });
  await refresh();
}

export async function revertRange(id) {
  await client.request("invoke", { id: actions.revertRange, args: [id] });
  await refresh();
}

export async function revertRow(node, row) {
  await client.request("invoke", { id: actions.revertRow, args: [node, row] });
  await refresh();
}

/// The user's values of a section as a new variant of it, chosen.
export async function saveVariant(path, name) {
  await client.request("invoke", { id: actions.saveVariant, args: [path, name] });
  ++overrides.saved;
  await refresh();
}

/// Export any node subtree, full Root, or variant section to a chosen file path.
export async function saveConfig(nodeId, filePath, section = null) {
  const args = section ? [nodeId, filePath, section] : [nodeId, filePath];
  await client.request("invoke", { id: actions.saveConfig, args });
  ++overrides.saved;
  await refresh();
}

// The node is found anew when the tree changes: the package may come later or go.
function followRuntime() {
  const { nodes, connected } = client.getState();
  const serializer = connected ? nodes.find((node) => node.type === "Serializer" || node.type?.endsWith("::Serializer")) : null;
  if ((serializer?.id ?? null) !== followed) follow(serializer);
}
client.subscribe(followRuntime);
followRuntime();
