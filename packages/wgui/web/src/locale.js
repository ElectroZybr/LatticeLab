// Reactive view localization fed by the Wgui Bridge (`op: "locale"`).
// Each view resolves keys in `<package>.<view>.<key>`, then `<package>.common.<key>`, otherwise returns the key.
import { ref, shallowRef } from "vue";
import { client } from "./client.js";

export const locale = ref("en");
export const locales = shallowRef([]);
export const localeLoaded = ref(false);
export const localeRevision = ref(0);
const messages = shallowRef(new Map());

let loadedRevision = -1;
let requestSeq = 0;
const windows = new Set();
const pluralizers = new Map();

function applyLang(view) {
  if (!view.closed) view.document.documentElement.lang = locale.value;
}

export function localeWindow(view) {
  windows.add(view);
  view.addEventListener("pagehide", () => windows.delete(view), { once: true });
  applyLang(view);
}

function pluralRule(code) {
  let rule = pluralizers.get(code);
  if (!rule) {
    try {
      rule = new Intl.PluralRules(code);
    } catch {
      rule = new Intl.PluralRules("en");
    }
    pluralizers.set(code, rule);
  }
  return rule;
}

export function formatMessage(template, vars, code = locale.value) {
  let text = template;
  if (text && typeof text === "object") {
    const count = Number(vars?.count);
    const category = Number.isFinite(count) ? pluralRule(code).select(count) : "other";
    text = text[category] ?? text.other ?? Object.values(text)[0] ?? "";
  }
  if (typeof text !== "string") return "";
  if (!vars) return text;
  return text.replace(/\{(\w+)\}/g, (match, name) => (vars[name] !== undefined && vars[name] !== null ? String(vars[name]) : match));
}

export function applyLocalePayload(payload) {
  if (!payload || typeof payload !== "object") return;
  locale.value = payload.locale || "en";
  locales.value = Array.isArray(payload.locales) ? payload.locales : [];
  messages.value = new Map(Object.entries(payload.messages ?? {}));
  localeRevision.value = payload.revision ?? 0;
  localeLoaded.value = true;
  for (const view of windows) applyLang(view);
}

export function translate(scope, key, vars) {
  const dict = messages.value;
  const full = scope ? `${scope}.${key}` : key;
  let template = dict.get(full);
  if (template === undefined && scope) {
    const dot = scope.indexOf(".");
    if (dot > 0) template = dict.get(`${scope.slice(0, dot)}.common.${key}`);
  }
  if (template === undefined) return key;
  return formatMessage(template, vars, locale.value);
}

export function useLocale(pkgOrScope, view) {
  const scope = view ? `${pkgOrScope.toLowerCase()}.${view}` : pkgOrScope.toLowerCase();
  return {
    locale,
    locales,
    t: (key, vars) => translate(scope, key, vars),
  };
}

export function panelTitle(panel) {
  if (!panel) return "";
  const pkg = panel.packageName?.toLowerCase();
  const scope = pkg ? `${pkg}.${panel.kind}` : panel.kind;
  const dict = messages.value;
  let template = dict.get(`${scope}.title`);
  if (template === undefined && pkg) template = dict.get(`${pkg}.common.title`);
  if (template === undefined) return panel.kind ?? "title";
  return formatMessage(template, null, locale.value);
}

async function fetchLocale(revision) {
  const seq = ++requestSeq;
  try {
    const payload = await client.request("locale");
    if (seq !== requestSeq) return;
    loadedRevision = payload.revision ?? revision;
    applyLocalePayload(payload);
  } catch {
    if (seq === requestSeq) localeLoaded.value = true;
  }
}

client.subscribe(() => {
  const { connected, localeRevision: rev } = client.getState();
  if (!connected) {
    loadedRevision = -1;
    return;
  }
  if (rev !== loadedRevision) {
    loadedRevision = rev;
    void fetchLocale(rev);
  }
});
