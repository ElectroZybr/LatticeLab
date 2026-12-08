// Inspector fields, floating editors and title bar widgets share a focus-only state and an explicit edit state.
// Table cells enter editing through their own compact cell buttons.
import { isContextMenuOpen } from "./controls/contextMenu.js";

const textSelector = 'input[type="text"], input[type="number"], input[type="search"], input:not([type]), textarea';
const selector = `${textSelector}, input[type="range"]`;
const rangeNavKeys = new Set(["ArrowLeft", "ArrowRight", "ArrowUp", "ArrowDown", "Home", "End", "PageUp", "PageDown"]);
const states = new WeakMap();

function fieldOf(element) {
  return element?.matches?.(selector) && element.closest("[data-export-id], .floating-panel, [data-wgui-titlebar-item]") ? element : null;
}

export function isFieldEditing(element) {
  const state = states.get(element);
  if (state) return state.original !== null;
  return Boolean(element?.matches?.(textSelector) && element.closest("[data-table-row]") && !element.readOnly);
}

function begin(field, state) {
  state.original = field.value;
  if (state.range) field.dataset.editing = "true";
  else field.readOnly = false;
}

function finishState(field, state) {
  state.original = null;
  if (state.range) delete field.dataset.editing;
  else field.readOnly = true;
}

export function watchFieldEditing(view) {
  let pointerField = null;

  view.addEventListener("pointerdown", (event) => {
    pointerField = event.button === 0 ? fieldOf(event.target) : null;
    const state = states.get(pointerField);
    if (state?.original === null) begin(pointerField, state);
  }, true);
  function releasePointer() { pointerField = null; }
  view.addEventListener("pointerup", releasePointer, true);
  view.addEventListener("pointercancel", releasePointer, true);

  view.addEventListener("focusin", (event) => {
    const field = fieldOf(event.target);
    if (!field || field.disabled || states.has(field)) return;
    const range = field.type === "range";
    if (!range && field.readOnly) return;
    const state = { original: null, range };
    states.set(field, state);
    if (field === pointerField) begin(field, state);
    else if (!range) field.readOnly = true;
  }, true);
  view.addEventListener("focusout", (event) => {
    const field = event.target;
    const state = states.get(field);
    if (!state) return;
    states.delete(field);
    if (state.range) delete field.dataset.editing;
    else field.readOnly = false;
  }, true);

  view.addEventListener("keydown", (event) => {
    const field = event.target;
    const state = states.get(field);
    if (!state || event.isComposing || event.altKey || event.ctrlKey || event.metaKey || event.shiftKey) return;
    if (isContextMenuOpen(view)) return;

    if (state.original === null) {
      const enterKey = state.range ? (event.key === "Enter" || event.key === " ") : event.key === "Enter";
      if (!enterKey) return;
      event.preventDefault();
      event.stopImmediatePropagation();
      if (!event.repeat) {
        begin(field, state);
        if (!state.range) field.select?.();
      }
      return;
    }
    if (event.key !== "Enter" && event.key !== "Escape") return;
    if (event.repeat) {
      event.preventDefault();
      event.stopImmediatePropagation();
      return;
    }

    pointerField = null;
    if (state.range) {
      event.preventDefault();
      event.stopImmediatePropagation();
      if (event.key === "Escape" && field.value !== state.original) {
        field.value = state.original;
        field.dispatchEvent(new view.Event("input", { bubbles: true }));
        field.dispatchEvent(new view.Event("change", { bubbles: true }));
      } else if (event.key === "Enter") {
        field.dispatchEvent(new view.Event("change", { bubbles: true }));
      }
      finishState(field, state);
      return;
    }

    if (event.key === "Escape" && field.value !== state.original) {
      field.value = state.original;
      field.dispatchEvent(new view.Event("input", { bubbles: true }));
    }
    // Let the field's own Enter/Escape handler run first. It owns parsing, saving and any validation error.
    field.addEventListener("keydown", (finish) => {
      finish.preventDefault();
      finish.stopPropagation();
      if (!field.isConnected) return;
      const doc = field.ownerDocument;
      if (doc.activeElement === field) finishState(field, state);
      else if (doc.activeElement === doc.body) field.focus({ preventScroll: true });
    }, { once: true });
  }, true);

  view.addEventListener("keydown", (event) => {
    const state = states.get(event.target);
    if (state?.range && state.original === null && rangeNavKeys.has(event.key)) event.preventDefault();
  });
}
