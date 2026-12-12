import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const StrictDefaults = {
  vue: { lines: 200, canvas2d: 0, computedStyle: 0, rawClient: 0, legacyClient: 0, javascript: 0 },
  script: { lines: 200, canvas2d: 0, computedStyle: 0, rawClient: 0, legacyClient: 0, javascript: 0 },
  css: { lines: 80, hexColor: 0 },
  sdk: { lines: 250, javascript: 0 },
};

const Patterns = {
  canvas2d: /\.getContext\(\s*["']2d["']\s*\)/g,
  computedStyle: /\bgetComputedStyle\s*\(/g,
  rawClient: /\bclient\.(?:request|watch)\s*\(/g,
  // `client` and `useClient` stay in `wgui` only for panels not yet on the SDK composables.
  legacyClient: /\bimport\s*\{[^}]*\b(?:client|useClient)\b[^}]*\}\s*from\s*["']wgui["']/g,
  scriptTag: /<script\b[^>]*>/g,
  hexColor: /#(?:[0-9a-fA-F]{3,4}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})\b/g,
};

function countLines(text) {
  if (!text) return 0;
  return text.split("\n").length - (text.endsWith("\n") ? 1 : 0);
}

function countMatches(text, regex) {
  const hits = text.match(regex);
  return hits ? hits.length : 0;
}

function classifyFile(relPath) {
  const normalized = relPath.replace(/\\/g, "/");
  if (normalized.startsWith("packages/wgui/web/src/panel/") &&
      (normalized.endsWith(".vue") || normalized.endsWith(".js") || normalized.endsWith(".ts"))) {
    return "sdk";
  }
  if (normalized.endsWith("/config/style.css")) return "css";
  if (normalized.endsWith(".vue")) return "vue";
  if (normalized.endsWith(".js") || normalized.endsWith(".ts")) return "script";
  return null;
}

export function measureFile(relPath, content) {
  const kind = classifyFile(relPath);
  if (!kind) return null;
  const metrics = { lines: countLines(content) };
  if (kind === "css") {
    metrics.hexColor = countMatches(content, Patterns.hexColor);
    return { kind, metrics };
  }
  const isVue = relPath.endsWith(".vue");
  const javascript = isVue
    ? (content.match(Patterns.scriptTag) ?? []).filter((tag) => !/\blang=["']ts["']/.test(tag)).length
    : Number(relPath.endsWith(".js"));
  if (kind === "sdk") {
    metrics.javascript = javascript;
    return { kind, metrics };
  }
  metrics.canvas2d = countMatches(content, Patterns.canvas2d);
  metrics.computedStyle = countMatches(content, Patterns.computedStyle);
  metrics.rawClient = countMatches(content, Patterns.rawClient);
  metrics.legacyClient = countMatches(content, Patterns.legacyClient);
  metrics.javascript = javascript;
  return { kind, metrics };
}

function walkFiles(dir, out = []) {
  if (!fs.existsSync(dir)) return out;
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    if (entry.name === "node_modules" || entry.name === "dist") continue;
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) walkFiles(full, out);
    else if (entry.isFile()) out.push(full);
  }
  return out;
}

export function collectPackageFiles(pkgDir) {
  const files = [];
  for (const full of walkFiles(path.join(pkgDir, "web"))) {
    if (full.endsWith(".vue") || full.endsWith(".js") || full.endsWith(".ts")) files.push(full);
  }
  const styleFile = path.join(pkgDir, "config", "style.css");
  if (fs.existsSync(styleFile)) files.push(styleFile);
  return files.sort();
}

export function auditFile(relPath, content, ratchetEntry = {}) {
  const measured = measureFile(relPath, content);
  if (!measured) return { errors: [], shrinkable: false, exceeding: {} };
  const defaults = StrictDefaults[measured.kind];
  const errors = [];
  const exceeding = {};
  let shrinkable = false;

  for (const [metric, value] of Object.entries(measured.metrics)) {
    const strict = defaults[metric];
    const ceiling = Math.max(strict, ratchetEntry[metric] ?? 0);
    if (value > ceiling) {
      errors.push(`${relPath}: ${metric}=${value} exceeds limit ${ceiling} (rule=${strict})`);
    }
    if (value > strict) exceeding[metric] = value;
    if (ratchetEntry[metric] != null && value < ratchetEntry[metric]) shrinkable = true;
  }
  return { errors, shrinkable, exceeding };
}

export function checkRepo({ rootDir, pkgDirs = null, ratchet = {} }) {
  const packagesDir = path.join(rootDir, "packages");
  const targets = pkgDirs ?? (fs.existsSync(packagesDir)
    ? fs.readdirSync(packagesDir, { withFileTypes: true })
        .filter((d) => d.isDirectory() && d.name.endsWith("-wgui"))
        .map((d) => path.join(packagesDir, d.name))
        .sort()
    : []);

  const errors = [];
  const nextRatchet = {};
  const shrinkHints = [];

  const files = [];
  for (const pkgDir of targets) files.push(...collectPackageFiles(pkgDir));
  if (pkgDirs === null) {
    const sdkDir = path.join(rootDir, "packages", "wgui", "web", "src", "panel");
    for (const full of walkFiles(sdkDir).sort()) {
      if (full.endsWith(".vue") || full.endsWith(".js") || full.endsWith(".ts")) files.push(full);
    }
  }

  for (const fullPath of files) {
    const rel = path.relative(rootDir, fullPath).replace(/\\/g, "/");
    const content = fs.readFileSync(fullPath, "utf8");
    const res = auditFile(rel, content, ratchet[rel] ?? {});
    errors.push(...res.errors);
    if (Object.keys(res.exceeding).length > 0) nextRatchet[rel] = res.exceeding;
    if (res.shrinkable) shrinkHints.push(rel);
  }
  return { errors, nextRatchet, shrinkHints };
}

function resolveCliTargets(args, rootDir) {
  if (args.includes("--env")) {
    const panelsDir = process.env.WGUI_PANELS;
    if (!panelsDir) throw new Error("WGUI_PANELS must be set when using --env");
    const abs = path.isAbsolute(panelsDir)
      ? panelsDir
      : fs.existsSync(panelsDir)
        ? path.resolve(panelsDir)
        : path.resolve(rootDir, panelsDir);
    return [path.basename(abs) === "web" ? path.dirname(abs) : abs];
  }
  const pkgIdx = args.indexOf("--pkg");
  if (pkgIdx >= 0 && args[pkgIdx + 1]) return [path.resolve(rootDir, args[pkgIdx + 1])];
  return null;
}

function main() {
  const args = process.argv.slice(2);
  const scriptDir = path.dirname(fileURLToPath(import.meta.url));
  const defaultRoot = path.resolve(scriptDir, "../../../..");
  const rootIdx = args.indexOf("--root");
  const rootDir = rootIdx >= 0 && args[rootIdx + 1] ? path.resolve(args[rootIdx + 1]) : defaultRoot;
  const ratchetPath = path.join(scriptDir, "panel-ratchet.json");
  const ratchet = fs.existsSync(ratchetPath) ? JSON.parse(fs.readFileSync(ratchetPath, "utf8")) : {};

  const pkgDirs = resolveCliTargets(args, rootDir);
  const { errors, nextRatchet, shrinkHints } = checkRepo({ rootDir, pkgDirs, ratchet });

  if (args.includes("--write-ratchet")) {
    fs.writeFileSync(ratchetPath, `${JSON.stringify(nextRatchet, null, 2)}\n`);
    console.log(`Updated ${path.relative(rootDir, ratchetPath)} (${Object.keys(nextRatchet).length} legacy files)`);
    return;
  }
  if (shrinkHints.length > 0) {
    console.log(`check-panels: ${shrinkHints.length} file(s) dropped below ratchet ceiling.`);
  }
  if (errors.length > 0) {
    for (const err of errors) console.error(`ERROR: ${err}`);
    process.exitCode = 1;
    return;
  }
  console.log(`check-panels: ok (${pkgDirs ? pkgDirs.length : "all *-wgui"} packages)`);
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main();
}
