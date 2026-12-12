<script lang="ts">
import { Terminal as TerminalIcon } from "lucide-vue-next";

export const panel = { kind: "terminal", group: "activity", title: "Terminal", icon: TerminalIcon };
</script>

<script setup lang="ts">
import { FitAddon } from "@xterm/addon-fit";
import { Terminal } from "@xterm/xterm";
import { onBeforeUnmount, onMounted, ref, watch } from "vue";
import {
  effectiveBind,
  isMac,
  matchesExpression,
  openContextMenu,
  readClipboardText,
  useAction,
  useChild,
  useCssTheme,
  useLocale,
  usePanel,
  usePanelFocus,
  useParam,
  useTerminalStream,
  WebNavVerbs,
  writeClipboardText,
} from "wgui";
import { alignContent, attachWorkspace, copySelection, lookChanges, paste, terminalLook, type Clipboard } from "./terminal.ts";

// A PTY session under the panel node: it outlives the view, so moving the panel or reconnecting keeps the shell.
const Source = "Terminal-wgui::Pty";
const MinVisiblePx = 16;
const view = usePanel();
const { t } = useLocale("terminal-wgui", "terminal");
const rootRef = ref<HTMLElement | null>(null);
const hostRef = ref<HTMLElement | null>(null);
const exitCode = ref<number | null>(null);
const session = useChild(view.node, () => ({ name: `terminal-${view.id}`, type: "TerminalStreamAPI" }));
const configuredTitle = useParam<string>(session, "title");
const command = useParam<string>(session, "command");
const restart = useAction(session, "restart");
const look = useCssTheme(rootRef, terminalLook);
let term: Terminal | null = null;
let fit: FitAddon | null = null;
let observer: ResizeObserver | null = null;
let ownTitle = false; // the program set its title (OSC 0/2): the configured one no longer applies

const page = (): Window => rootRef.value?.ownerDocument.defaultView ?? window;
const clipboard: Clipboard = {
  read: () => readClipboardText(page()),
  write: (text) => writeClipboardText(text, page()),
};
const workspaceKey = (event: KeyboardEvent): boolean => WebNavVerbs.some((verb: string) =>
  verb !== "focus_search" && matchesExpression(event, effectiveBind(verb), { mac: isMac(page()) }));

function running(): void {
  exitCode.value = null;
  view.status = "running";
}

const stream = useTerminalStream({
  source: Source,
  onSnapshot: (bytes) => {
    running();
    term?.reset();
    term?.write(bytes);
  },
  onData: (bytes) => {
    running();
    term?.write(bytes);
  },
  onClosed: (code) => {
    exitCode.value = code;
    view.status = "exited";
  },
});

function fitToHost(): void {
  const host = hostRef.value;
  if (host && host.clientWidth >= MinVisiblePx && host.clientHeight >= MinVisiblePx) fit?.fit();
}

async function restartSession(): Promise<void> {
  if (!restart.ready) return;
  running();
  term?.reset();
  await restart.invoke().catch(() => {});
  term?.focus();
}

function showMenu(event: MouseEvent): void {
  openContextMenu(event, [
    { label: t("context.copy"), disabled: !term?.hasSelection(), action: () => term && copySelection(term, clipboard) },
    { label: t("context.paste"), action: () => term && void paste(term, clipboard) },
    { label: t("context.select_all"), action: () => term?.selectAll() },
    { label: t("context.clear"), action: () => term?.clear() },
    "separator",
    { label: t("context.restart"), disabled: !restart.ready, action: () => void restartSession() },
  ], { label: t("title") });
}

usePanelFocus(rootRef, {
  focus: () => {
    term?.focus();
    return term !== null;
  },
});

watch(() => configuredTitle.value || command.value, (title) => {
  if (!ownTitle && title) view.title = title;
}, { immediate: true });

watch(look, (next, previous) => {
  if (!term || !next) return;
  const changed = lookChanges(next, previous);
  if (changed.theme) term.options.theme = next.theme;
  if (!changed.font) return;
  Object.assign(term.options, { fontFamily: next.fontFamily, fontSize: next.fontSize });
  fitToHost();
});

onMounted(() => {
  const current = new Terminal({ cursorBlink: true, allowTransparency: true, scrollback: 5000, ...look.value });
  term = current;
  fit = new FitAddon();
  current.loadAddon(fit);
  current.open(hostRef.value!);
  current.onRender(() => alignContent(current));
  current.onResize(({ cols, rows }) => {
    alignContent(current);
    stream.resize(cols, rows);
  });
  current.onTitleChange((title) => {
    if (!title) return;
    ownTitle = true;
    view.title = title;
  });
  current.onData((data) => stream.write(data));
  attachWorkspace(current, clipboard, workspaceKey, isMac(page()));
  fitToHost();
  stream.open(current.cols, current.rows);
  // ResizeObserver runs before paint, so the grid fits in the same frame as the panel.
  observer = new ResizeObserver(fitToHost);
  observer.observe(hostRef.value!);
});

onBeforeUnmount(() => {
  view.title = null;
  view.status = null;
  observer?.disconnect();
  term?.dispose();
  term = null;
});
</script>

<template>
  <div ref="rootRef" class="terminal-panel" data-wgui-terminal @contextmenu="showMenu">
    <div ref="hostRef" class="terminal-host" @pointerdown="term?.focus()" />
    <div v-if="exitCode !== null" class="terminal-banner">
      <span>{{ t("closed.message", { code: exitCode }) }}</span>
      <button type="button" @click="restartSession">{{ t("closed.restart") }}</button>
    </div>
  </div>
</template>
