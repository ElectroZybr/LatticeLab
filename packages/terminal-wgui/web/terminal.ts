import type { ITheme, Terminal } from "@xterm/xterm";
import type { CssReader } from "wgui";

// How the terminal looks and behaves inside Wgui: colors from the theme, keys and clipboard of the workspace.

export interface TerminalLook {
  fontFamily: string;
  fontSize: number;
  theme: ITheme;
}

export interface Clipboard {
  read(): Promise<string>;
  write(text: string): Promise<unknown>;
}

const DefaultFont = '"Roboto Mono", "JetBrains Mono", "Fira Code", monospace';
const DefaultFontSize = 13;

function channels(color: string): number[] {
  return color.match(/[\d.]+/g)?.map(Number) ?? [];
}

function isLight(color: string): boolean {
  const [r = 0, g = 0, b = 0] = channels(color);
  return (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255 > 0.5;
}

function withAlpha(color: string, alpha: number): string {
  const [r = 230, g = 237, b = 243] = channels(color);
  return `rgba(${r}, ${g}, ${b}, ${alpha})`;
}

function fontSize(raw: string): number {
  const size = Number.parseFloat(raw);
  return Number.isFinite(size) && size >= 8 && size <= 48 ? size : DefaultFontSize;
}

/** xterm options from the Theme variables: the first set variable of each role, else a fallback. */
export function terminalLook(css: CssReader): TerminalLook {
  const pick = (names: string[], fallback: string): string =>
    css.color(names.map((name) => css.variable(name)).find(Boolean) ?? fallback);
  const bg = pick(["--bg", "--palette-bg"], "#1b1b1f");
  const light = isLight(bg) || css.variable("color-scheme") === "light";
  const fg = pick(["--text", "--palette-light"], light ? "#1f2328" : "#e6edf3");
  const accent = pick(["--accent", "--palette-acc"], "#42b883");
  const blue = pick(["--heading", "--palette-a2"], "#17a7cc");
  const magenta = pick(["--name", "--palette-a"], "#bb9af7");
  const green = pick(["--ok", "--palette-ok"], "#28d08a");
  const yellow = pick(["--warning", "--palette-wrn"], light ? "#b58900" : "#ffff55");
  const red = pick(["--danger", "--palette-err"], "#e35d5d");
  const muted = pick(["--palette-mut", "--palette-mut2"], light ? "#6e7781" : "#6e7681");
  const slider = withAlpha(fg, 0.23);
  return {
    fontFamily: css.variable("--font-mono") || DefaultFont,
    fontSize: fontSize(css.variable("--terminal-font-size") || css.variable("font-size")),
    theme: {
      background: pick(["--terminal-bg"], bg),
      foreground: fg,
      cursor: accent,
      cursorAccent: bg,
      selectionBackground: css.selection.background,
      selectionForeground: css.selection.color,
      scrollbarSliderBackground: slider,
      scrollbarSliderHoverBackground: slider,
      scrollbarSliderActiveBackground: slider,
      black: light ? "#24292f" : "#1b1b1f",
      red,
      green,
      yellow,
      blue,
      magenta,
      cyan: accent,
      white: light ? "#57606a" : "#d0d7de",
      brightBlack: muted,
      brightRed: red,
      brightGreen: green,
      brightYellow: yellow,
      brightBlue: blue,
      brightMagenta: magenta,
      brightCyan: accent,
      brightWhite: fg,
    },
  };
}

/** Whether the theme or the font changed between two looks. */
export function lookChanges(next: TerminalLook, previous: TerminalLook | null | undefined) {
  return {
    theme: JSON.stringify(next.theme) !== JSON.stringify(previous?.theme),
    font: next.fontFamily !== previous?.fontFamily || next.fontSize !== previous?.fontSize,
  };
}

function hasContent(term: Terminal, row: number): boolean {
  const buffer = term.buffer.active;
  const line = buffer.getLine(buffer.baseY + row);
  const cell = buffer.getNullCell();
  for (let column = 0; column < Math.min(term.cols, line?.length ?? 0); ++column) {
    line?.getCell(column, cell);
    if (cell.getCode() || !cell.isAttributeDefault()) return true;
  }
  return false;
}

/** Shifts the drawn screen so empty rows below the output stay on top; the buffer and PTY keep all their rows. */
export function alignContent(term: Terminal): void {
  const buffer = term.buffer.active;
  let last = term.rows - 1;
  if (buffer.type === "normal" && buffer.viewportY === buffer.baseY) {
    while (last > buffer.cursorY && !hasContent(term, last)) --last;
  }
  const offset = `${(100 * (term.rows - 1 - last)) / term.rows}%`;
  const style = term.element?.style;
  if (style && style.getPropertyValue("--terminal-content-offset") !== offset)
    style.setProperty("--terminal-content-offset", offset);
}

export function copySelection(term: Terminal, clipboard: Clipboard): boolean {
  if (!term.hasSelection()) return false;
  void clipboard.write(term.getSelection()).catch(() => {});
  return true;
}

export async function paste(term: Terminal, clipboard: Clipboard): Promise<void> {
  const text = await clipboard.read().catch(() => "");
  if (text) term.paste(text);
}

/**
 * Keys of the workspace navigation go to Wgui; copy and paste work as in a system terminal; OSC 52 lets the program
 * write to the clipboard.
 */
export function attachWorkspace(term: Terminal, clipboard: Clipboard, workspaceKey: (event: KeyboardEvent) => boolean,
  mac: boolean): void {
  term.parser.registerOscHandler(52, (data) => {
    const payload = data.slice(data.indexOf(";") + 1);
    if (!data.includes(";") || !payload || payload === "?") return false;
    let text: string;
    try {
      text = new TextDecoder().decode(Uint8Array.from(atob(payload), (c) => c.charCodeAt(0)));
    } catch {
      return false;
    }
    void clipboard.write(text).catch(() => {});
    return true;
  });
  term.attachCustomKeyEventHandler((event) => {
    if (event.type !== "keydown") return true;
    if (workspaceKey(event)) return false;
    const key = event.key.toLowerCase();
    const shifted = event.ctrlKey && event.shiftKey && !event.altKey && !event.metaKey;
    const plain = (mac ? event.metaKey && !event.ctrlKey : event.ctrlKey && !event.metaKey) && !event.shiftKey &&
      !event.altKey;
    if (key === "c" && (shifted || (plain && term.hasSelection()))) {
      copySelection(term, clipboard);
      if (plain) term.clearSelection();
      return false;
    }
    if (key !== "v" || !(shifted || plain)) return true;
    void paste(term, clipboard);
    return false;
  });
}
