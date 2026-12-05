// Reactive icon and custom image registry fed by the Wgui Bridge (`op: "icons"`), with layered file overrides and Lucide fallback.
import {
  ArrowUpRight,
  Box,
  ChevronRight,
  Columns2,
  Cpu,
  FileCode,
  FolderTree,
  Layers,
  LayoutGrid,
  Minus,
  Package,
  Palette,
  Plus,
  Redo2,
  RefreshCw,
  RotateCcw,
  RotateCw,
  Rows2,
  Search,
  Settings,
  SlidersHorizontal,
  Square,
  SquareTerminal,
  Terminal,
  Undo2,
  Wrench,
  X,
} from "lucide-vue-next";
import { markRaw, ref, shallowRef } from "vue";
import { client } from "./client.js";

const coreLucideIcons = new Map([
  ["arrow-up-right", ArrowUpRight],
  ["box", Box],
  ["chevron-right", ChevronRight],
  ["columns-2", Columns2],
  ["cpu", Cpu],
  ["file-code", FileCode],
  ["folder-tree", FolderTree],
  ["layers", Layers],
  ["layout-grid", LayoutGrid],
  ["minus", Minus],
  ["package", Package],
  ["palette", Palette],
  ["plus", Plus],
  ["redo-2", Redo2],
  ["refresh-cw", RefreshCw],
  ["rotate-ccw", RotateCcw],
  ["rotate-cw", RotateCw],
  ["rows-2", Rows2],
  ["search", Search],
  ["settings", Settings],
  ["sliders-horizontal", SlidersHorizontal],
  ["square", Square],
  ["square-terminal", SquareTerminal],
  ["terminal", Terminal],
  ["undo-2", Undo2],
  ["wrench", Wrench],
  ["x", X],
]);

const builtinAliases = new Map([
  ["undo", "undo-2"],
  ["redo", "redo-2"],
  ["cli", "square-terminal"],
  ["split-horizontal", "columns-2"],
  ["split-vertical", "rows-2"],
  ["minimize", "minus"],
  ["maximize", "square"],
  ["close", "x"],
]);

export const iconsRevision = ref(0);
export const iconsLoaded = ref(false);
const catalogEntries = shallowRef(new Map());
const lucideAll = shallowRef(null);

let lucidePromise = null;
let loadedRevision = -1;
let requestSeq = 0;

export function normalizeIconName(name) {
  if (typeof name !== "string") return "";
  return name
    .trim()
    .replaceAll("\\", "/")
    .replace(/^\/+|\/+$/g, "")
    .toLowerCase();
}

export function toPascalCase(name) {
  return String(name ?? "")
    .trim()
    .split(/[-_\s]+/)
    .filter(Boolean)
    .map((part) => part[0].toUpperCase() + part.slice(1).toLowerCase())
    .join("");
}

export function iconAssetUrl(relPath, revision = iconsRevision.value) {
  const origin = typeof globalThis.location?.origin === "string" && globalThis.location.origin !== "null"
    ? globalThis.location.origin
    : "";
  const encoded = String(relPath ?? "")
    .replaceAll("\\", "/")
    .split("/")
    .filter(Boolean)
    .map((segment) => encodeURIComponent(segment))
    .join("/");
  return `${origin}/icons/${encoded}?v=${revision}`;
}

export function applyIconsPayload(payload) {
  if (!payload || typeof payload !== "object") return;
  catalogEntries.value = new Map(Object.entries(payload.icons ?? {}));
  iconsRevision.value = payload.revision ?? 0;
  iconsLoaded.value = true;
}

export function ensureLucideAll() {
  if (lucideAll.value) return Promise.resolve(lucideAll.value);
  if (!lucidePromise) {
    lucidePromise = import("lucide-vue-next")
      .then((mod) => {
        lucideAll.value = markRaw(mod);
        return lucideAll.value;
      })
      .catch(() => null);
  }
  return lucidePromise;
}

function resolveLucide(name) {
  const normalized = normalizeIconName(name);
  if (!normalized || normalized.includes("/")) return null;
  const canonical = builtinAliases.get(normalized) ?? normalized;
  const core = coreLucideIcons.get(canonical);
  if (core) return { kind: "component", component: core };

  const table = lucideAll.value;
  if (!table) {
    void ensureLucideAll();
    return null;
  }
  const pascal = toPascalCase(canonical);
  if (!pascal || pascal === "Icons" || pascal === "CreateLucideIcon") return null;
  const component = table.icons?.[pascal] ?? table[pascal] ?? null;
  return typeof component === "function" ? { kind: "component", component } : null;
}

const ImageExtensions = [".color.svg", ".svg", ".png", ".webp", ".jpg", ".jpeg", ".gif", ".ico"];

function stripImageExtension(name) {
  for (const ext of ImageExtensions) {
    if (name.endsWith(ext) && name.length > ext.length) {
      return { key: name.slice(0, -ext.length), hasExtension: true };
    }
  }
  return { key: name, hasExtension: false };
}

export function resolveIcon(source) {
  if (!source) return null;
  if (typeof source === "object" || typeof source === "function") return { kind: "component", component: source };
  if (typeof source !== "string") return null;

  const normalized = normalizeIconName(source);
  if (!normalized) return null;
  if (normalized.startsWith("lucide:")) return resolveLucide(normalized.slice(7));

  const { key, hasExtension } = stripImageExtension(normalized);
  const entry = catalogEntries.value.get(key);
  if (entry?.kind === "mask" && entry.path) return { kind: "mask", url: iconAssetUrl(entry.path) };
  if (entry?.kind === "image" && entry.path) return { kind: "image", url: iconAssetUrl(entry.path) };

  if (hasExtension || normalized.includes("/")) return null;
  return resolveLucide(normalized);
}

export function hasIcon(source) {
  return Boolean(resolveIcon(source));
}

async function fetchIcons(revision) {
  const seq = ++requestSeq;
  try {
    const payload = await client.request("icons");
    if (seq !== requestSeq) return;
    loadedRevision = payload.revision ?? revision;
    applyIconsPayload(payload);
  } catch {
    if (seq === requestSeq) iconsLoaded.value = true;
  }
}

client.subscribe?.(() => {
  const { connected, iconsRevision: rev } = client.getState();
  if (!connected) {
    loadedRevision = -1;
    return;
  }
  if (rev !== loadedRevision) {
    loadedRevision = rev;
    void fetchIcons(rev);
  }
});
