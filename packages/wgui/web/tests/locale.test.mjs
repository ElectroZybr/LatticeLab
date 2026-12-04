import assert from "node:assert/strict";
import { test } from "node:test";

test("useLocale resolves view scope, package common scope, interpolation, plurals, and panelTitle", async () => {
  let peer;
  globalThis.location = { hash: "#url=ws%3A%2F%2F127.0.0.1&token=test" };
  globalThis.window = {};
  globalThis.WebSocket = class {
    sent = [];
    constructor() { peer = this; }
    send(message) {
      const request = JSON.parse(message);
      this.sent.push(request);
      const result = request.op === "locale"
        ? {
            locale: "ru",
            fallback: "en",
            revision: 2,
            locales: [{ code: "en", name: "English" }, { code: "ru", name: "Русский" }],
            messages: {
              "lattice-wgui.common.loading": "Загрузка…",
              "lattice-wgui.tree.title": "Дерево",
              "lattice-wgui.tree.pending": "Нужен выбор: {name}",
              "lattice-wgui.tree.items": { one: "{count} узел", few: "{count} узла", many: "{count} узлов", other: "{count} узлов" },
            },
          }
        : { snapshot: { nodes: [], pending: [], panels: [], panelSets: [], windows: [], locale: "ru", localeRevision: 2, revision: 1 } };
      queueMicrotask(() => this.receive({ req: request.req, ok: true, result }));
    }
    receive(message) { this.onmessage({ data: JSON.stringify(message) }); }
  };

  const { applyLocalePayload, locale, panelTitle, useLocale } = await import("../src/locale.js");
  await peer.onopen();
  await new Promise((resolve) => setTimeout(resolve, 10));

  assert.equal(locale.value, "ru");
  const { t } = useLocale("Lattice-wgui", "tree");
  assert.equal(t("title"), "Дерево");
  assert.equal(t("loading"), "Загрузка…");
  assert.equal(t("pending", { name: "integrator" }), "Нужен выбор: integrator");
  assert.equal(t("items", { count: 1 }), "1 узел");
  assert.equal(t("items", { count: 3 }), "3 узла");
  assert.equal(t("items", { count: 5 }), "5 узлов");
  assert.equal(t("missing"), "missing");
  assert.equal(panelTitle({ packageName: "Lattice-wgui", kind: "tree", title: "Tree" }), "Дерево");
  assert.equal(panelTitle({ packageName: "Lattice-wgui", kind: "unknown", title: "Ignored" }), "unknown");

  applyLocalePayload({
    locale: "en",
    revision: 3,
    locales: [{ code: "en", name: "English" }],
    messages: { "lattice-wgui.tree.title": "Tree" },
  });
  assert.equal(locale.value, "en");
  assert.equal(t("title"), "Tree");
  assert.equal(panelTitle({ packageName: "Lattice-wgui", kind: "tree", title: "Fallback" }), "Tree");
});
