<script>
import { Terminal as TerminalIcon } from "lucide-vue-next";

export const panel = {
  kind: "terminal",
  group: "activity",
  title: "Terminal",
  icon: TerminalIcon,
};
</script>

<script setup>
import { computed, onBeforeUnmount, onMounted, ref, watch } from "vue";
import { Terminal } from "@xterm/xterm";
import { FitAddon } from "@xterm/addon-fit";
import {
  client,
  effectiveBind,
  isMac,
  matchesExpression,
  openContextMenu,
  paletteColors,
  setPanelStatus,
  setPanelTitle,
  themeVersion,
  useClient,
  useLocale,
  usePanelFocus,
  WebNavVerbs,
} from "wgui";
import { buildTerminalTheme } from "./terminalTheme.js";

const props = defineProps({ panel: { type: String, required: true } });

const state = useClient();
const { t } = useLocale("terminal-wgui", "terminal");

const rootRef = ref(null);
const hostRef = ref(null);
const closedInfo = ref(null);

const streamNode = computed(() =>
  state.value.nodes.find((node) => node.name === `terminal-${props.panel}` && node.type === "TerminalStreamAPI")?.id,
);

let term = null;
let fitAddon = null;
let stream = null;
let resizeObserver = null;
let customTitle = false;

function readTerminalTheme() {
  const doc = rootRef.value.ownerDocument;
  const { documentElement, defaultView } = doc;
  const styles = defaultView.getComputedStyle(documentElement);
  const selection = defaultView.getComputedStyle(documentElement, "::selection");
  let { backgroundColor } = selection;
  // xterm accepts alpha in rgba(), while Chromium serializes color-mix() as color(srgb ...).
  const canvas = doc.createElement("canvas");
  canvas.width = canvas.height = 1;
  const context = canvas.getContext("2d");
  if (context) {
    context.fillStyle = backgroundColor;
    context.fillRect(0, 0, 1, 1);
    const [red, green, blue, alpha] = context.getImageData(0, 0, 1, 1).data;
    backgroundColor = `rgba(${red}, ${green}, ${blue}, ${alpha / 255})`;
  }
  return buildTerminalTheme((name) => styles.getPropertyValue(name), { backgroundColor, color: selection.color });
}

function applyTheme() {
  if (!term || !rootRef.value) return;
  const next = readTerminalTheme();
  term.options.theme = next.theme;
  term.options.fontFamily = next.fontFamily;
  term.options.fontSize = next.fontSize;
  fitToHost();
}

function fitToHost() {
  const host = hostRef.value;
  if (!host || host.clientWidth < 16 || host.clientHeight < 16) return;
  fitAddon?.fit();
}

function hasContent(line, cell) {
  const columns = Math.min(term.cols, line?.length ?? 0);
  for (let column = 0; column < columns; ++column) {
    line.getCell(column, cell);
    if (cell.getCode() || !cell.isAttributeDefault()) return true;
  }
  return false;
}

function alignContent() {
  const buffer = term.buffer.active;
  let last = term.rows - 1;
  if (buffer.type === "normal" && buffer.viewportY === buffer.baseY) {
    const cell = buffer.getNullCell();
    while (last > buffer.cursorY && !hasContent(buffer.getLine(buffer.baseY + last), cell)) --last;
  }
  // Only move the rendered screen. The buffer and PTY retain all their rows.
  const offset = `${100 * (term.rows - 1 - last) / term.rows}%`;
  const { style } = term.element;
  if (style.getPropertyValue("--terminal-content-offset") !== offset)
    style.setProperty("--terminal-content-offset", offset);
}

function decodeBase64Bytes(text) {
  const binary = atob(text);
  const bytes = new Uint8Array(binary.length);
  for (let i = 0; i < binary.length; ++i) bytes[i] = binary.charCodeAt(i);
  return bytes;
}

function copySelection() {
  if (!term?.hasSelection()) return false;
  const text = term.getSelection();
  const view = rootRef.value?.ownerDocument?.defaultView ?? window;
  void view.navigator?.clipboard?.writeText?.(text).catch(() => {});
  return true;
}

async function pasteClipboard() {
  if (!term) return;
  const view = rootRef.value?.ownerDocument?.defaultView ?? window;
  try {
    const text = await view.navigator?.clipboard?.readText?.();
    if (text) term.paste(text);
  } catch {}
}

async function restartSession() {
  const id = streamNode.value;
  if (id === undefined) return;
  try {
    const description = await client.request("node", { id });
    const action = description?.exports?.find((entry) => entry.kind === "action" && entry.name === "restart");
    if (!action) return;
    closedInfo.value = null;
    setPanelStatus(props.panel, "running");
    term?.reset();
    await client.request("invoke", { id: action.id, args: [] });
    term?.focus();
  } catch {}
}

function handleContextMenu(event) {
  const hasSelection = Boolean(term?.hasSelection());
  openContextMenu(
    event,
    [
      { label: t("context.copy"), disabled: !hasSelection, action: copySelection },
      { label: t("context.paste"), action: () => void pasteClipboard() },
      { label: t("context.select_all"), action: () => term?.selectAll() },
      { label: t("context.clear"), action: () => term?.clear() },
      "separator",
      { label: t("context.restart"), disabled: streamNode.value === undefined, action: () => void restartSession() },
    ],
    { label: t("title") },
  );
}

usePanelFocus(rootRef, {
  focus: () => {
    if (!term) return false;
    term.focus();
    return true;
  },
});

watch([themeVersion, () => paletteColors()], () => {
  applyTheme();
});

watch(streamNode, async (id) => {
  if (id === undefined) return;
  try {
    const description = await client.request("node", { id });
    const paramValue = (name) => description?.exports?.find((entry) => entry.kind === "param" && entry.name === name)?.value;
    const configuredTitle = paramValue("title") || paramValue("command");
    if (!customTitle && configuredTitle) setPanelTitle(props.panel, configuredTitle);
  } catch {}
}, { immediate: true });

onMounted(() => {
  const initialTheme = readTerminalTheme();
  term = new Terminal({
    cursorBlink: true,
    allowProposedApi: false,
    allowTransparency: true,
    convertEol: false,
    scrollback: 5000,
    fontFamily: initialTheme.fontFamily,
    fontSize: initialTheme.fontSize,
    theme: initialTheme.theme,
  });
  fitAddon = new FitAddon();
  term.loadAddon(fitAddon);
  term.open(hostRef.value);
  term.onRender(alignContent);
  term.onResize(({ cols, rows }) => {
    alignContent();
    stream?.resize(cols, rows);
  });
  fitToHost();

  term.parser.registerOscHandler(52, (data) => {
    const sep = data.indexOf(";");
    if (sep === -1) return false;
    const payload = data.slice(sep + 1);
    if (!payload || payload === "?") return false;
    try {
      const text = new TextDecoder().decode(decodeBase64Bytes(payload));
      const view = rootRef.value?.ownerDocument?.defaultView ?? window;
      void view.navigator?.clipboard?.writeText?.(text).catch(() => {});
      return true;
    } catch {
      return false;
    }
  });

  term.attachCustomKeyEventHandler((event) => {
    if (event.type !== "keydown") return true;
    const view = event.view ?? rootRef.value?.ownerDocument?.defaultView ?? window;
    const mac = isMac(view);
    for (const verb of WebNavVerbs) {
      if (verb === "focus_search") continue;
      if (matchesExpression(event, effectiveBind(verb), { mac })) return false;
    }
    const lower = event.key?.toLowerCase?.() ?? "";
    const copyShift = event.ctrlKey && event.shiftKey && !event.altKey && !event.metaKey && lower === "c";
    const pasteShift = event.ctrlKey && event.shiftKey && !event.altKey && !event.metaKey && lower === "v";
    const copyPlain = (mac ? event.metaKey && !event.ctrlKey : event.ctrlKey && !event.metaKey) && !event.shiftKey && !event.altKey && lower === "c";
    const pastePlain = (mac ? event.metaKey && !event.ctrlKey : event.ctrlKey && !event.metaKey) && !event.shiftKey && !event.altKey && lower === "v";

    if (copyShift || (copyPlain && term.hasSelection())) {
      copySelection();
      if (copyPlain) term.clearSelection();
      return false;
    }
    if (pasteShift || pastePlain) {
      void pasteClipboard();
      return false;
    }
    return true;
  });

  term.onTitleChange((nextTitle) => {
    if (!nextTitle) return;
    customTitle = true;
    setPanelTitle(props.panel, nextTitle);
  });

  term.onData((data) => {
    stream?.write(data);
  });

  stream = client.stream(props.panel, {
    source: "Terminal-wgui::Pty",
    cols: term.cols,
    rows: term.rows,
    onSnapshot: (bytes) => {
      closedInfo.value = null;
      setPanelStatus(props.panel, "running");
      term?.reset();
      if (bytes.length) term?.write(bytes);
    },
    onData: (bytes) => {
      if (closedInfo.value) closedInfo.value = null;
      setPanelStatus(props.panel, "running");
      if (bytes.length) term?.write(bytes);
    },
    onClosed: (exitCode) => {
      closedInfo.value = { exitCode };
      setPanelStatus(props.panel, "exited");
    },
  });

  // ResizeObserver runs before paint, so fit the grid in the same frame as the panel.
  resizeObserver = new ResizeObserver(fitToHost);
  resizeObserver.observe(hostRef.value);
});

onBeforeUnmount(() => {
  setPanelTitle(props.panel, null);
  setPanelStatus(props.panel, null);
  resizeObserver?.disconnect();
  resizeObserver = null;
  stream?.close();
  stream = null;
  term?.dispose();
  term = null;
  fitAddon = null;
});
</script>

<template>
  <div ref="rootRef" class="terminal-panel" data-wgui-terminal @contextmenu="handleContextMenu">
    <div ref="hostRef" class="terminal-host" @pointerdown="term?.focus()" />
    <div v-if="closedInfo" class="terminal-banner">
      <span>{{ t("closed.message", { code: closedInfo.exitCode }) }}</span>
      <button type="button" @click="restartSession">{{ t("closed.restart") }}</button>
    </div>
  </div>
</template>
