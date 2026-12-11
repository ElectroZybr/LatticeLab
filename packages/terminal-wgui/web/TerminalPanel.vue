<script>
import { Terminal as TerminalIcon } from "lucide-vue-next";

export const panel = {
  kind: "terminal",
  group: "activity",
  title: "Terminal",
  icon: TerminalIcon,
};

const selectionColorCache = new Map();
let selectionProbeCtx = null;

function normalizeSelectionBg(doc, raw) {
  const value = (raw || "").trim();
  if (!value) return "rgba(0, 0, 0, 0)";
  if (/^rgba?\(\s*\d+\s*,\s*\d+\s*,\s*\d+(?:\s*,\s*[\d.]+\s*)?\)$|^#[0-9a-f]{3,8}$/i.test(value)) return value;
  const cached = selectionColorCache.get(value);
  if (cached) return cached;
  if (!selectionProbeCtx && doc) {
    const canvas = doc.createElement("canvas");
    canvas.width = canvas.height = 1;
    selectionProbeCtx = canvas.getContext("2d", { willReadFrequently: true });
  }
  let normalized = value;
  if (selectionProbeCtx) {
    selectionProbeCtx.clearRect(0, 0, 1, 1);
    selectionProbeCtx.fillStyle = value;
    selectionProbeCtx.fillRect(0, 0, 1, 1);
    const [red, green, blue, alpha] = selectionProbeCtx.getImageData(0, 0, 1, 1).data;
    normalized = `rgba(${red}, ${green}, ${blue}, ${alpha / 255})`;
  }
  if (selectionColorCache.size >= 256) selectionColorCache.clear();
  selectionColorCache.set(value, normalized);
  return normalized;
}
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

const ThemeThrottleMs = 100;

let term = null;
let fitAddon = null;
let stream = null;
let resizeObserver = null;
let customTitle = false;
let appliedThemeKey = "";
let appliedFontFamily = "";
let appliedFontSize = 0;
let visible = false;
let themeDirty = false;
let themeFrame = 0;
let themeTimer = 0;
let lastThemeApply = -ThemeThrottleMs;

function isVisible() {
  return visible;
}

function readTerminalTheme() {
  const doc = rootRef.value.ownerDocument;
  const { documentElement, defaultView } = doc;
  const styles = defaultView.getComputedStyle(documentElement);
  const selection = defaultView.getComputedStyle(documentElement, "::selection");
  // xterm accepts alpha in rgba(), while Chromium serializes color-mix() as color(srgb ...).
  const backgroundColor = normalizeSelectionBg(doc, selection.backgroundColor);
  return buildTerminalTheme((name) => styles.getPropertyValue(name), { backgroundColor, color: selection.color });
}

function applyTheme(fitOnFontChange = true) {
  themeFrame = 0;
  if (themeTimer) {
    const view = rootRef.value?.ownerDocument?.defaultView ?? window;
    (view.clearTimeout ?? clearTimeout)(themeTimer);
    themeTimer = 0;
  }
  if (!term || !rootRef.value) return;
  if (!visible) {
    themeDirty = true;
    return;
  }
  themeDirty = false;
  lastThemeApply = performance.now();
  const next = readTerminalTheme();
  const themeKey = JSON.stringify(next.theme);
  if (themeKey !== appliedThemeKey) {
    appliedThemeKey = themeKey;
    term.options.theme = next.theme;
  }
  let fontChanged = false;
  if (next.fontFamily !== appliedFontFamily) {
    appliedFontFamily = next.fontFamily;
    term.options.fontFamily = next.fontFamily;
    fontChanged = true;
  }
  if (next.fontSize !== appliedFontSize) {
    appliedFontSize = next.fontSize;
    term.options.fontSize = next.fontSize;
    fontChanged = true;
  }
  if (fontChanged && fitOnFontChange) fitToHost();
}

function scheduleTheme() {
  if (!visible) {
    themeDirty = true;
    return;
  }
  if (themeFrame || themeTimer) return;
  const view = rootRef.value?.ownerDocument?.defaultView ?? window;
  const elapsed = performance.now() - lastThemeApply;
  const queueFrame = () => {
    if (!themeFrame) themeFrame = (view.requestAnimationFrame ?? requestAnimationFrame)(() => applyTheme(true));
  };
  if (elapsed >= ThemeThrottleMs) {
    queueFrame();
  } else {
    themeTimer = (view.setTimeout ?? setTimeout)(() => {
      themeTimer = 0;
      queueFrame();
    }, ThemeThrottleMs - elapsed);
  }
}

function fitToHost() {
  if (!isVisible()) return;
  if (themeDirty) applyTheme(false);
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

watch(themeVersion, scheduleTheme);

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
  visible = Boolean(hostRef.value && hostRef.value.clientWidth >= 16 && hostRef.value.clientHeight >= 16);
  const initialTheme = readTerminalTheme();
  appliedThemeKey = JSON.stringify(initialTheme.theme);
  appliedFontFamily = initialTheme.fontFamily;
  appliedFontSize = initialTheme.fontSize;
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
  resizeObserver = new ResizeObserver((entries) => {
    const rect = entries.at(-1)?.contentRect;
    if (rect) visible = rect.width >= 16 && rect.height >= 16;
    fitToHost();
  });
  resizeObserver.observe(hostRef.value);
});

onBeforeUnmount(() => {
  const view = rootRef.value?.ownerDocument?.defaultView ?? window;
  if (themeFrame) {
    (view.cancelAnimationFrame ?? cancelAnimationFrame)(themeFrame);
    themeFrame = 0;
  }
  if (themeTimer) {
    (view.clearTimeout ?? clearTimeout)(themeTimer);
    themeTimer = 0;
  }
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
