import { onBeforeUnmount, shallowRef, watch, type ShallowRef } from "vue";
import type { ExportId, LatticeValue, NodeId } from "../../../packages/lattice-sdk/src/index.ts";
import { client } from "../../client.js";
import { useLocale } from "../../locale.js";
import { mirror } from "../mirror.ts";
import type { NumericEditorFields, NumericSettingsData } from "./types.ts";

const Defaults: Record<string, LatticeValue> = { step: 0, scale: "linear", sensitivity: 0, unit: "" };

interface ProviderCache {
  id: NodeId;
  request: Promise<ExportId | undefined>;
}

let provider: ProviderCache | null = null;

async function resolver(): Promise<ExportId | undefined> {
  const state = mirror.value;
  const owner = state.connected ? state.nodes.find(({ type, retiring }) => type === "ParamSettings" && !retiring) : null;
  if (!owner) {
    provider = null;
    return undefined;
  }
  if (provider?.id !== owner.id) {
    const current: ProviderCache = {
      id: owner.id,
      request: client.sdk.node(owner.id).then(({ exports }) =>
        exports.find(({ name, kind }) => name === "resolve" && kind === "action")?.id),
    };
    provider = current;
    current.request.catch(() => {
      if (provider === current) provider = null;
    });
  }
  return provider.request;
}

async function resolveProfile(id: ExportId, create = false): Promise<NumericSettingsData | null> {
  const action = await resolver();
  if (action === undefined) return null;
  const [settings] = await client.sdk.invoke(action, [`#${id}`, create]);
  return (settings as NumericSettingsData | null) ?? null;
}

async function loadFields(owner: NodeId | undefined): Promise<NumericEditorFields> {
  if (owner === undefined) return {};
  const { exports } = await client.sdk.node(owner);
  return Object.fromEntries(
    exports
      .filter(({ name, kind }) => kind === "param" && Object.hasOwn(Defaults, name))
      .map(({ name, id, value }) => [name, { id, value: value ?? null }]),
  );
}

export interface NumericEditorHandle {
  settings: ShallowRef<NumericSettingsData | null>;
  available: ShallowRef<boolean>;
  entries: ShallowRef<NumericEditorFields>;
  save(changes: Record<string, LatticeValue>): Promise<void>;
  refresh(reloadFields?: boolean): Promise<void>;
}

export function useNumericEditor(id: () => ExportId | undefined, enabled: () => boolean): NumericEditorHandle {
  const { t } = useLocale("wgui", "controls");
  const settings = shallowRef<NumericSettingsData | null>(null);
  const available = shallowRef(false);
  const entries = shallowRef<NumericEditorFields>({});
  let generation = 0;
  let subscriptions: Array<() => void> = [];
  let owner: NodeId | undefined;

  function stop(): void {
    subscriptions.forEach((off) => off());
    subscriptions = [];
  }

  async function refresh(reloadFields = false): Promise<void> {
    const current = ++generation;
    try {
      const exportId = id();
      const next = enabled() && exportId !== undefined ? await resolveProfile(exportId) : null;
      if (current !== generation) return;
      if (next?.owner !== owner || reloadFields === true) {
        const found = await loadFields(next?.owner);
        if (current !== generation) return;
        stop();
        owner = next?.owner;
        entries.value = found;
        subscriptions = Object.entries(found).map(([name, entry]) => client.sdk.watch(entry.id, (value) => {
          if (JSON.stringify(value) === JSON.stringify(entries.value[name]?.value)) return;
          entries.value = { ...entries.value, [name]: { ...entry, value: value ?? null } };
          void refresh();
        }));
      }
      settings.value = next;
      available.value = next !== null;
    } catch {
      if (current === generation) {
        settings.value = null;
        available.value = false;
      }
    }
  }

  watch([id, enabled, () => mirror.value.connected, () => mirror.value.revision], () => { void refresh(); }, { immediate: true });
  onBeforeUnmount(() => {
    ++generation;
    stop();
  });

  async function save(changes: Record<string, LatticeValue>): Promise<void> {
    const exportId = id();
    if (exportId === undefined) throw { message: t("numeric.error.unavailable") };
    const edits = Object.entries(changes);
    const hasEdits = edits.some(([name, value]) => value !== Defaults[name]);
    if (!hasEdits && !Object.keys(entries.value).length) return;
    const profile = await resolveProfile(exportId, true);
    if (!profile?.owner) throw { message: t("numeric.error.unavailable") };
    const editable = await loadFields(profile.owner);
    for (const [name, value] of edits) {
      const field = editable[name];
      if (!field || field.value === value) continue;
      await client.sdk.set(field.id, value);
      if (owner === profile.owner) entries.value = { ...entries.value, [name]: { ...field, value } };
    }
    await refresh();
  }

  return { settings, available, entries, save, refresh };
}
