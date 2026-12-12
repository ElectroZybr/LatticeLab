export function resolveScreenshotTarget({ target = "", windows = [], panels = [], mainWindow = "main" }) {
  const query = String(target ?? "").trim();
  if (!windows.length) throw new Error("No open Wgui window");

  if (!query) {
    const chosen = windows.find((win) => win.name === mainWindow) ?? windows[0];
    return { window: chosen.name, rect: null };
  }

  const directWindow = windows.find((win) => win.name === query);
  if (directWindow) return { window: directWindow.name, rect: null };

  let scopedWindow = null;
  let panelQuery = query;
  const colon = query.indexOf(":");
  if (colon !== -1) {
    const candidateWindow = query.slice(0, colon).trim();
    if (windows.some((win) => win.name === candidateWindow)) {
      scopedWindow = candidateWindow;
      panelQuery = query.slice(colon + 1).trim();
      if (!panelQuery) throw new Error(`Missing panel name in target '${query}'`);
    }
  }

  const candidates = scopedWindow ? panels.filter((panel) => panel.window === scopedWindow) : panels;
  let matched = candidates.find((panel) => panel.id === panelQuery) ?? null;
  if (!matched) {
    const byKind = candidates.filter((panel) => panel.kind === panelQuery);
    if (byKind.length === 1) matched = byKind[0];
    else if (byKind.length > 1) {
      throw new Error(`Ambiguous panel kind '${panelQuery}': ${byKind.map((panel) => panel.id).join(", ")}`);
    }
  }

  if (!matched) {
    const windowNames = windows.map((win) => win.name).join(", ");
    const panelNames = panels.length ? panels.map((panel) => `${panel.id} (${panel.kind})`).join(", ") : "none";
    throw new Error(`Unknown screenshot target '${query}'; windows: [${windowNames}], panels: [${panelNames}]`);
  }

  if (!matched.active || matched.collapsed || !matched.rect || matched.rect.width <= 0 || matched.rect.height <= 0) {
    throw new Error(`Panel '${matched.id}' is not visible`);
  }

  return { window: matched.window, rect: { ...matched.rect } };
}

export function resolveCaptureRect(baseRect, cropRect, viewport) {
  if (!baseRect && !cropRect) return null;
  if (!viewport || !Number.isFinite(viewport.width) || !Number.isFinite(viewport.height) || viewport.width <= 0 || viewport.height <= 0) {
    throw new Error("Target window has zero viewport size");
  }

  const ox = baseRect ? baseRect.x : 0;
  const oy = baseRect ? baseRect.y : 0;
  let raw;
  if (cropRect) {
    const { x, y, width, height } = cropRect;
    if (![x, y, width, height].every(Number.isFinite) || width <= 0 || height <= 0) {
      throw new Error("Screenshot rect must have finite x, y, width > 0, height > 0");
    }
    raw = { x: ox + x, y: oy + y, width, height };
  } else {
    raw = { ...baseRect };
  }

  const x1 = Math.max(0, Math.floor(raw.x));
  const y1 = Math.max(0, Math.floor(raw.y));
  const x2 = Math.min(Math.floor(viewport.width), Math.ceil(raw.x + raw.width));
  const y2 = Math.min(Math.floor(viewport.height), Math.ceil(raw.y + raw.height));
  if (x2 <= x1 || y2 <= y1) {
    throw new Error("Capture rectangle is outside window bounds");
  }

  return { x: x1, y: y1, width: x2 - x1, height: y2 - y1 };
}

export async function captureScreenshotRequest(message, ctx) {
  try {
    const windows = [{ name: ctx.mainWindow, width: window.innerWidth, height: window.innerHeight }];
    for (const [name, entry] of ctx.secondaryWindows) {
      if (!entry.view.closed) windows.push({ name, width: entry.view.innerWidth, height: entry.view.innerHeight });
    }
    const open = [];
    for (const panel of ctx.openPanels.values()) {
      const group = ctx.groups.get(panel.group);
      if (!group) continue;
      const active = group.activePanel === panel.id;
      const collapsed = ctx.isGroupCollapsed(group.id);
      let rect = null;
      if (active && !collapsed) {
        const groupEl = ctx.groupEls.get(group.id);
        const panelEl = groupEl?.querySelector?.(`.wgui-panel[data-wgui-panel-id="${CSS.escape(panel.id)}"]`);
        const contentRect = panelEl?.getBoundingClientRect?.();
        const groupRect = groupEl?.getBoundingClientRect?.();
        if (contentRect && contentRect.width > 0 && contentRect.height > 0 && groupRect && groupRect.width > 0 && groupRect.height > 0) {
          rect = { x: groupRect.left, y: groupRect.top, width: groupRect.width, height: groupRect.height };
        }
      }
      open.push({ id: panel.id, kind: panel.kind, window: group.window, active, collapsed, rect });
    }
    const resolved = resolveScreenshotTarget({ target: message.target ?? "", windows, panels: open, mainWindow: ctx.mainWindow });
    const winMeta = windows.find((entry) => entry.name === resolved.window);
    const captureRect = resolveCaptureRect(resolved.rect, message.rect ?? null, winMeta);
    const targetWindow = ctx.trackedWindows.get(resolved.window) ?? (resolved.window === ctx.mainWindow ? window : ctx.secondaryWindows.get(resolved.window)?.view);
    if (!targetWindow?.wguiCapture?.save) {
      throw new Error(`Window '${resolved.window}' does not support Electron screenshot capture`);
    }
    await new Promise((resolve) => (targetWindow.requestAnimationFrame ?? window.requestAnimationFrame)(resolve));
    const saved = await targetWindow.wguiCapture.save({ path: message.path, rect: captureRect });
    ctx.sendResult({ id: message.id, ok: true, path: saved.path, width: saved.width, height: saved.height });
  } catch (error) {
    ctx.sendResult({ id: message.id, ok: false, error: error?.message ?? String(error) });
  }
}
