import assert from "node:assert/strict";
import { test } from "node:test";
import { findControlForSlot, rowControlsOf, slotOfControl, stepRowControl } from "../src/rowNavigation.js";

function makeEl({
  tag = "BUTTON",
  type = "",
  cls = [],
  dataset = {},
  disabled = false,
  tabindex = null,
  value = "",
  children = [],
} = {}) {
  const classes = new Set(cls);
  const el = {
    tagName: tag,
    type,
    dataset,
    disabled,
    value,
    selectionStart: 0,
    selectionEnd: value.length,
    isConnected: true,
    offsetParent: {},
    focused: 0,
    selected: 0,
    getAttribute: (name) => (name === "tabindex" ? tabindex : null),
    focus() {
      this.focused += 1;
    },
    select() {
      this.selected += 1;
    },
    scrollIntoView() {},
    matches(selector) {
      return selector.split(",").map((s) => s.trim()).some((part) => {
        if (part === 'input[type="range"]') return tag === "INPUT" && type === "range";
        if (part === 'input[type="checkbox"]') return tag === "INPUT" && type === "checkbox";
        if (part === 'input[type="text"]') return tag === "INPUT" && type === "text";
        if (part === 'input[type="number"]') return tag === "INPUT" && type === "number";
        if (part === "input:not([type])") return tag === "INPUT" && !type;
        if (part === ".wgui-select") return classes.has("wgui-select");
        if (part === "select") return tag === "SELECT";
        return false;
      });
    },
    querySelectorAll() {
      return children;
    },
  };
  return el;
}

test("rowControlsOf filters hidden, disabled, and negative-tabindex elements", () => {
  const visibleBtn = makeEl({ dataset: { focusSlot: "revert" } });
  const hiddenBtn = makeEl({ dataset: { focusSlot: "twisty" }, tabindex: "-1" });
  const disabledBtn = makeEl({ disabled: true });
  const offscreenInput = makeEl({ tag: "INPUT", type: "text" });
  offscreenInput.offsetParent = null;
  const textInput = makeEl({ tag: "INPUT", type: "text", value: "42" });

  const row = makeEl({ tag: "DIV", children: [visibleBtn, hiddenBtn, disabledBtn, offscreenInput, textInput] });
  assert.deepEqual(rowControlsOf(row), [visibleBtn, textInput]);
});

test("slotOfControl and findControlForSlot preserve named slots, select, checkbox, range, and vector index", () => {
  const revertA = makeEl({ dataset: { focusSlot: "revert" } });
  const textX = makeEl({ tag: "INPUT", type: "text", value: "1" });
  const textY = makeEl({ tag: "INPUT", type: "text", value: "2" });
  const textZ = makeEl({ tag: "INPUT", type: "text", value: "3" });
  const settingsA = makeEl({ dataset: { focusSlot: "settings" } });
  const rowA = makeEl({ tag: "DIV", children: [revertA, textX, textY, textZ, settingsA] });

  assert.deepEqual(slotOfControl(rowA, rowA), { kind: "row" });
  assert.deepEqual(slotOfControl(rowA, revertA), { kind: "slot", name: "revert" });
  assert.deepEqual(slotOfControl(rowA, textY), { kind: "text", index: 1 });
  assert.deepEqual(slotOfControl(rowA, textZ), { kind: "text", index: 2 });

  const revertB = makeEl({ dataset: { focusSlot: "revert" } });
  const sliderB = makeEl({ tag: "INPUT", type: "range" });
  const scalarB = makeEl({ tag: "INPUT", type: "text", value: "10" });
  const rowB = makeEl({ tag: "DIV", children: [revertB, sliderB, scalarB] });

  assert.equal(findControlForSlot(rowB, slotOfControl(rowA, revertA)), revertB);
  // Vector Z (index 2) clamps cleanly to scalar text input (index 0) on scalar row.
  assert.equal(findControlForSlot(rowB, slotOfControl(rowA, textZ)), scalarB);
  assert.equal(findControlForSlot(rowB, slotOfControl(rowA, settingsA)), null);

  const selectC = makeEl({ tag: "BUTTON", cls: ["wgui-select"] });
  const checkC = makeEl({ tag: "INPUT", type: "checkbox" });
  const rowC = makeEl({ tag: "DIV", children: [selectC, checkC] });
  assert.deepEqual(slotOfControl(rowC, selectC), { kind: "select" });
  assert.deepEqual(slotOfControl(rowC, checkC), { kind: "checkbox" });
  assert.equal(findControlForSlot(rowC, { kind: "select" }), selectC);
  assert.equal(findControlForSlot(rowC, { kind: "checkbox" }), checkC);
  assert.equal(findControlForSlot(rowB, { kind: "range" }), sliderB);
});

test("stepRowControl steps between row and controls while respecting caret boundaries and sliders", () => {
  const revert = makeEl({ dataset: { focusSlot: "revert" } });
  const slider = makeEl({ tag: "INPUT", type: "range" });
  const input = makeEl({ tag: "INPUT", type: "text", value: "abc" });
  const row = makeEl({ tag: "DIV", children: [revert, slider, input] });

  assert.equal(stepRowControl(row, row, "right"), true);
  assert.equal(revert.focused, 1);

  assert.equal(stepRowControl(row, revert, "left"), true);
  assert.equal(row.focused, 1);

  assert.equal(stepRowControl(row, slider, "right"), true);
  assert.equal(input.focused, 1);

  // Caret in middle stays inside input on ArrowLeft/ArrowRight.
  input.selectionStart = 1;
  input.selectionEnd = 1;
  assert.equal(stepRowControl(row, input, "left"), false);
  assert.equal(stepRowControl(row, input, "right"), false);

  // Caret at start exits left onto slider.
  input.selectionStart = 0;
  input.selectionEnd = 0;
  assert.equal(stepRowControl(row, input, "left"), true);
  assert.equal(slider.focused, 1);
});
