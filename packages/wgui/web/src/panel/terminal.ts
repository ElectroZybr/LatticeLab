import "./xterm.css";
import { onScopeDispose } from "vue";
import type { ChannelHandle } from "../../packages/lattice-sdk/src/index.ts";
import { client } from "../client.js";
import { usePanel } from "./panel.ts";

export interface TerminalStreamOptions {
  /** The implementation of TerminalStreamAPI that serves this panel (`<Package>::<Implementation>`). */
  source: string;
  /** The whole screen: on open and after reconnect. */
  onSnapshot(bytes: Uint8Array): void;
  onData(bytes: Uint8Array): void;
  onClosed(exitCode: number): void;
}

export interface TerminalStream {
  /** Opens the stream with the size of the view; again after a reconnect by itself. */
  open(cols: number, rows: number): void;
  write(data: string | Uint8Array): void;
  resize(cols: number, rows: number): void;
}

/** The byte stream of the terminal session under this panel; the view closes it, the session outlives the view. */
export function useTerminalStream(options: TerminalStreamOptions): TerminalStream {
  const panel = usePanel();
  const size = { cols: 0, rows: 0 };
  let channel: ChannelHandle | null = null;
  onScopeDispose(() => channel?.close());
  return {
    open(cols, rows) {
      Object.assign(size, { cols, rows });
      channel ??= client.sdk.channel("terminal", {
        openParams: () => ({ panel: panel.id, source: options.source, ...size }),
        onBinary: ({ b, bytes }) => (b === 1 ? options.onSnapshot(bytes) : options.onData(bytes)),
        onMeta: (message) => {
          if (message.closed) options.onClosed(Number(message.exitCode ?? 0));
        },
      });
    },
    write: (data) => channel?.write(data),
    resize(cols, rows) {
      Object.assign(size, { cols, rows });
      channel?.send({ cols, rows });
    },
  };
}
