import { shallowRef } from "vue";
import { client } from "./client.js";

const state = shallowRef(client.getState());
client.subscribe(() => (state.value = client.getState()));

export function useClient() {
  return state;
}
