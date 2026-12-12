import { onBeforeUnmount, onMounted, shallowRef, watch, type Ref, type ShallowRef } from "vue";
import { themeVersion } from "../theme.js";

/** Values of the theme as the element sees them; colors always come back as `rgba(r, g, b, a)`. */
export interface CssReader {
  /** A custom property or property of the element's root, trimmed; "" when unset. */
  variable(name: string): string;
  /** Any CSS color (`color-mix()`, named, hex) in `rgba()`; "" for an empty value. */
  color(value: string): string;
  /** `::selection` of the document: background and text. */
  readonly selection: { background: string; color: string };
}

const ThrottleMs = 100;
const MinVisiblePx = 16;
const cache = new Map<string, string>();
const probes = new WeakMap<Document, CanvasRenderingContext2D | null>();

function probeOf(doc: Document): CanvasRenderingContext2D | null {
  let ctx = probes.get(doc);
  if (ctx === undefined) {
    const canvas = doc.createElement("canvas");
    canvas.width = canvas.height = 1;
    ctx = canvas.getContext("2d", { willReadFrequently: true });
    probes.set(doc, ctx);
  }
  return ctx;
}

// The canvas serializes any color the page accepts; Chromium keeps color-mix() as color(srgb …) in styles.
function rgba(doc: Document, value: string): string {
  if (!value) return "";
  const known = cache.get(value);
  if (known !== undefined) return known;
  const probe = probeOf(doc);
  if (!probe) return value;
  probe.clearRect(0, 0, 1, 1);
  probe.fillStyle = value;
  probe.fillRect(0, 0, 1, 1);
  const [r, g, b, a] = probe.getImageData(0, 0, 1, 1).data;
  const result = `rgba(${r}, ${g}, ${b}, ${(a ?? 255) / 255})`;
  if (cache.size >= 256) cache.clear();
  cache.set(value, result);
  return result;
}

function reader(element: HTMLElement): CssReader {
  const doc = element.ownerDocument;
  const view = doc.defaultView ?? window;
  const styles = view.getComputedStyle(doc.documentElement);
  const selection = view.getComputedStyle(doc.documentElement, "::selection");
  return {
    variable: (name) => styles.getPropertyValue(name).trim(),
    color: (value) => rgba(doc, value.trim()),
    selection: { background: rgba(doc, selection.backgroundColor), color: rgba(doc, selection.color) },
  };
}

/**
 * A value built from the theme: read on mount, then again when the theme changes — at most every 100 ms and not
 * while the element is hidden (a hidden tab reads it when it is shown).
 */
export function useCssTheme<T>(root: Ref<HTMLElement | null>, read: (css: CssReader) => T): Readonly<ShallowRef<T | null>> {
  const theme = shallowRef<T | null>(null);
  let visible = false;
  let dirty = false;
  let last = -ThrottleMs;
  let timer: ReturnType<typeof setTimeout> | 0 = 0;
  let observer: ResizeObserver | null = null;

  function refresh(): void {
    timer = 0;
    if (!root.value) return;
    if (!visible) {
      dirty = true;
      return;
    }
    dirty = false;
    last = performance.now();
    theme.value = read(reader(root.value));
  }

  function schedule(): void {
    if (!timer) timer = setTimeout(refresh, Math.max(0, ThrottleMs - (performance.now() - last)));
  }

  onMounted(() => {
    const element = root.value;
    if (!element) return;
    visible = element.clientWidth >= MinVisiblePx && element.clientHeight >= MinVisiblePx;
    theme.value = read(reader(element));
    observer = new ResizeObserver(([entry]) => {
      const box = entry?.contentRect;
      visible = Boolean(box && box.width >= MinVisiblePx && box.height >= MinVisiblePx);
      if (visible && dirty) refresh();
    });
    observer.observe(element);
  });
  watch(themeVersion, schedule);
  onBeforeUnmount(() => {
    if (timer) clearTimeout(timer);
    observer?.disconnect();
  });
  return theme;
}
