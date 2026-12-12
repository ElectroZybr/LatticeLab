// The typed surface of client.js that the TypeScript SDK uses.
import type { LatticeClient } from "../packages/lattice-sdk/src/index.ts";
import type { WorkspaceState } from "./panel/mirror.ts";

declare class Client {
  readonly sdk: LatticeClient;
  getState(): WorkspaceState;
  subscribe(listener: () => void): () => void;
}

export declare const client: Client;
