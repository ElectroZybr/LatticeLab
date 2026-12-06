import { onBeforeUnmount, ref, watch } from "vue";
import { client, useClient } from "wgui";

export function useUnitsRevision() {
  const state = useClient();
  const revision = ref(0);
  let unwatch = null;
  let watchedNode = null;
  let generation = 0;

  function stop() {
    unwatch?.();
    unwatch = null;
    watchedNode = null;
  }

  watch(
    () => [
      state.value.connected,
      state.value.revision,
      state.value.nodes.find(({ type, retiring }) => type === "Units" && !retiring)?.id ?? null,
    ],
    async ([connected, , ownerId]) => {
      const current = ++generation;
      if (!connected || ownerId == null) {
        stop();
        return;
      }
      if (watchedNode === ownerId && unwatch) return;
      stop();
      try {
        const { exports } = await client.request("node", { id: ownerId });
        if (current !== generation) return;
        const entry = exports.find(({ name, kind }) => name === "revision" && kind === "param");
        if (!entry) return;
        watchedNode = ownerId;
        revision.value = entry.value ?? 0;
        unwatch = client.watch(entry.id, (value) => {
          revision.value = value ?? 0;
        });
      } catch {
        stop();
      }
    },
    { immediate: true },
  );

  onBeforeUnmount(() => {
    ++generation;
    stop();
  });

  return revision;
}
