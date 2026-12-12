import type { Ref } from "vue";
import { CanvasQuant, computeCanvasWindow, MaxFullCanvasWidth } from "./geometry.ts";
import { findScroller } from "./measure.ts";
import type { ColumnLayout } from "./types.ts";

const Overscan = 4;

export interface ViewportOptions {
  rowHeight: number;
  body: Ref<HTMLElement | null>;
  frame: Ref<HTMLElement | null>;
  onWindowChange: (knownHeight?: number, immediateDraw?: boolean) => void;
  onScrollClearHover: () => void;
  onHzMeasured: (hz: number) => void;
}

export function useTableViewport(opts: ViewportOptions) {
  let scroller: HTMLElement | null = null;
  let resize: ResizeObserver | null = null;
  let scrollRaf = 0;
  let hzProbeRaf = 0;
  let pendingHeight: number | undefined;
  let lastScrollerHeight = -1;
  let lastScrollerWidth = -1;
  let lastScrollTop = 0;
  let lastScrollLeft = 0;
  let bodyOffsetTop = -1;
  let alive = true;
  let displayHz = 60;
  let lastWrapX = 0, lastWrapY = 0, lastWrapH = -1, lastWrapW = "";

  function ensureOffset(): void {
    if (bodyOffsetTop >= 0 || !opts.body.value || !scroller) return;
    lastScrollTop = scroller.scrollTop;
    lastScrollLeft = scroller.scrollLeft;
    bodyOffsetTop = opts.body.value.getBoundingClientRect().top - scroller.getBoundingClientRect().top + lastScrollTop;
  }

  function measureRange(currentCount: number, knownHeight?: number): { start: number; count: number } | null {
    if (!opts.body.value || !scroller) return null;
    const scrollerHeight = knownHeight ?? scroller.clientHeight;
    ensureOffset();
    const first = Math.max(0, Math.floor(-(bodyOffsetTop - lastScrollTop) / opts.rowHeight));
    const needed = Math.max(1, Math.ceil(scrollerHeight / opts.rowHeight));
    const start = Math.max(0, first - Overscan);
    const desired = needed + 2 * Overscan;
    const count = (currentCount === 0 || currentCount < needed + Overscan || currentCount > needed + 3 * Overscan) ? desired : currentCount;
    return { start, count };
  }

  function scheduleScroll(knownHeight?: number): void {
    if (knownHeight !== undefined) pendingHeight = knownHeight;
    if (scrollRaf) return;
    scrollRaf = requestAnimationFrame(() => {
      scrollRaf = 0;
      const h = pendingHeight;
      pendingHeight = undefined;
      opts.onWindowChange(h, true);
    });
  }

  function onScrollerScroll(): void {
    if (!scroller) return;
    const nextTop = scroller.scrollTop;
    const nextLeft = scroller.scrollLeft;
    if (lastScrollTop === nextTop && lastScrollLeft === nextLeft) return;
    lastScrollTop = nextTop;
    lastScrollLeft = nextLeft;
    opts.onScrollClearHover();
    scheduleScroll();
  }

  function mount(): void {
    scroller = findScroller(opts.frame.value);
    lastScrollerHeight = scroller?.clientHeight ?? -1;
    lastScrollerWidth = scroller?.clientWidth ?? -1;
    lastScrollTop = scroller?.scrollTop ?? 0;
    lastScrollLeft = scroller?.scrollLeft ?? 0;
    scroller?.addEventListener("scroll", onScrollerScroll, { passive: true });
    const win = opts.body.value?.ownerDocument.defaultView ?? window;
    if (win.ResizeObserver && scroller) {
      resize = new win.ResizeObserver((entries) => {
        if (!scroller) return;
        const rect = entries[0]?.contentRect;
        const nextH = Math.round(rect?.height ?? scroller.clientHeight);
        const nextW = Math.round(rect?.width ?? scroller.clientWidth);
        if (nextW === lastScrollerWidth && nextH === lastScrollerHeight) return;
        lastScrollTop = scroller.scrollTop;
        lastScrollLeft = scroller.scrollLeft;
        if ((nextW !== lastScrollerWidth || bodyOffsetTop < 0) && opts.body.value) {
          bodyOffsetTop = opts.body.value.getBoundingClientRect().top - scroller.getBoundingClientRect().top + lastScrollTop;
        }
        lastScrollerWidth = nextW;
        lastScrollerHeight = nextH;
        scheduleScroll(nextH);
      });
      resize.observe(scroller);
    }
    const gaps: number[] = [];
    let prev = 0;
    const sampleHz = (now: number) => {
      hzProbeRaf = 0;
      if (!alive) return;
      if (prev) gaps.push(now - prev);
      prev = now;
      if (gaps.length < 15) { hzProbeRaf = win.requestAnimationFrame(sampleHz); return; }
      gaps.sort((a, b) => a - b);
      const median = gaps[gaps.length >> 1] ?? 0;
      if (median > 0) {
        const measured = Math.min(120, Math.max(15, Math.round(1000 / median)));
        if (Math.abs(measured - displayHz) > displayHz * 0.05) {
          displayHz = measured;
          opts.onHzMeasured(measured);
        }
      }
    };
    hzProbeRaf = win.requestAnimationFrame(sampleHz);
  }

  function unmount(): void {
    alive = false;
    scroller?.removeEventListener("scroll", onScrollerScroll);
    resize?.disconnect();
    if (scrollRaf) cancelAnimationFrame(scrollRaf);
    if (hzProbeRaf) (opts.body.value?.ownerDocument.defaultView ?? window).cancelAnimationFrame(hzProbeRaf);
  }

  function syncCanvasWrap(wrapEl: HTMLElement | null, total: number, layout: ColumnLayout, overscan: number) {
    if (!scroller) return null;
    ensureOffset();
    const scrollerH = lastScrollerHeight > 0 ? lastScrollerHeight : scroller.clientHeight;
    const scrollerW = lastScrollerWidth > 0 ? lastScrollerWidth : scroller.clientWidth;
    const win = computeCanvasWindow(total, opts.rowHeight, scrollerH, lastScrollTop, bodyOffsetTop, overscan, CanvasQuant);
    const fullMode = layout.totalWidth <= MaxFullCanvasWidth;
    const drawOffsetX = fullMode ? 0 : Math.max(0, Math.min(Math.max(0, layout.totalWidth - scrollerW), lastScrollLeft));
    if (wrapEl) {
      const nextW = fullMode ? "100%" : `${Math.ceil(Math.min(Math.max(1, layout.totalWidth - drawOffsetX), scrollerW + 64))}px`;
      if (lastWrapH !== win.wrapHeight) { lastWrapH = win.wrapHeight; wrapEl.style.height = `${win.wrapHeight}px`; }
      if (lastWrapW !== nextW) { lastWrapW = nextW; wrapEl.style.width = nextW; }
      if (lastWrapX !== drawOffsetX || lastWrapY !== win.canvasOffsetY) {
        lastWrapX = drawOffsetX; lastWrapY = win.canvasOffsetY;
        wrapEl.style.transform = (drawOffsetX || win.canvasOffsetY) ? `translate(${drawOffsetX}px, ${win.canvasOffsetY}px)` : "";
      }
    }
    return { ...win, drawOffsetX, scrollerW, scrollLeft: lastScrollLeft };
  }

  return {
    measureRange,
    mount,
    unmount,
    syncCanvasWrap,
    getHz: () => displayHz,
    invalidateOffset: () => { bodyOffsetTop = -1; },
    resetWrap: () => { lastWrapX = 0; lastWrapY = 0; lastWrapH = -1; lastWrapW = ""; bodyOffsetTop = -1; },
  };
}
