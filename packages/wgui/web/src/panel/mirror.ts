import { shallowRef, type ShallowRef } from "vue";
import type { LatticeState, NodeId } from "../../packages/lattice-sdk/src/index.ts";
import { client } from "../client.js";

export interface WorkspaceState extends LatticeState {
  selected: NodeId | null;
  selectedPath: string;
  [key: string]: unknown;
}

// The one read-only mirror of the runtime in the page: the shell and every panel read it, nobody keeps a copy.
const state: ShallowRef<WorkspaceState> = shallowRef(client.getState());
client.subscribe(() => {
  state.value = client.getState();
});

export const mirror: Readonly<ShallowRef<WorkspaceState>> = state;

/** The whole state for panels not yet moved to the SDK composables; new code reads nodes through `useNode`. */
export function useClient(): Readonly<ShallowRef<WorkspaceState>> {
  return state;
}

export function messageOf(failure: unknown): string {
  if (typeof failure === "object" && failure !== null && "message" in failure) return String(failure.message);
  return String(failure);
}
