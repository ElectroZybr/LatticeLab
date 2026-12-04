import { onBeforeUnmount, shallowRef, watch } from "vue";
import { client, useClient, useLocale } from "wgui";

const { t } = useLocale("lattice-wgui", "inspector");

const defaults = { step: 0, scale: "linear", sensitivity: 0 };
let provider;

async function resolver() {
  const state = client.getState();
  const owner = state.connected && state.nodes.find(({ type, retiring }) => type === "ParamSettings" && !retiring);
  if (!owner) {
    provider = null;
    return null;
  }
  if (provider?.id !== owner.id) {
    const current = {
      id: owner.id,
      request: client.request("node", { id: owner.id }).then(({ exports }) =>
        exports.find(({ name, kind }) => name === "resolve" && kind === "action")?.id),
    };
    provider = current;
    current.request.catch(() => { if (provider === current) provider = null; });
  }
  return provider.request;
}

async function resolve(id, create = false) {
  const action = await resolver();
  if (action == null) return null;
  const [settings] = await client.request("invoke", { id: action, args: [`#${id}`, create] });
  return settings;
}

async function fields(owner) {
  if (owner == null) return {};
  const { exports } = await client.request("node", { id: owner });
  return Object.fromEntries(exports.filter(({ name, kind }) => kind === "param" && Object.hasOwn(defaults, name))
    .map(({ name, id, value }) => [name, { id, value }]));
}

export function useNumericEditor(id, enabled) {
  const state = useClient();
  const settings = shallowRef(null);
  const available = shallowRef(false);
  const entries = shallowRef({});
  let generation = 0;
  let subscriptions = [];
  let owner;

  function stop() {
    subscriptions.forEach((off) => off());
    subscriptions = [];
  }

  async function refresh(reloadFields = false) {
    const current = ++generation;
    try {
      const next = enabled() ? await resolve(id()) : null;
      if (current !== generation) return;
      if (next?.owner !== owner || reloadFields === true) {
        const found = await fields(next?.owner);
        if (current !== generation) return;
        stop();
        owner = next?.owner;
        entries.value = found;
        subscriptions = Object.entries(found).map(([name, entry]) => client.watch(entry.id, (value) => {
          if (JSON.stringify(value) === JSON.stringify(entries.value[name]?.value)) return;
          entries.value = { ...entries.value, [name]: { ...entry, value } };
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

  watch([id, enabled, () => state.value.connected, () => state.value.revision], refresh, { immediate: true });
  onBeforeUnmount(() => {
    ++generation;
    stop();
  });

  async function save(changes) {
    const edits = Object.entries(changes);
    const hasEdits = edits.some(([name, value]) => value !== defaults[name]);
    if (!hasEdits && !Object.keys(entries.value).length) return;
    const profile = await resolve(id(), true);
    if (!profile?.owner) throw { message: t("numeric.error.unavailable", null, "Editor settings are unavailable") };
    const editable = await fields(profile.owner);
    for (const [name, value] of edits) {
      const field = editable[name];
      if (!field || field.value === value) continue;
      await client.request("set", { id: field.id, value });
      if (owner === profile.owner) entries.value = { ...entries.value, [name]: { ...field, value } };
    }
    await refresh();
  }

  return { settings, available, entries, save, refresh };
}
