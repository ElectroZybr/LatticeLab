// Inspector fields and floating editors share a focus-only state and an explicit edit state.
// Table cells enter editing through their own compact cell buttons.
import { isContextMenuOpen } from "./controls/contextMenu.js";

const selector = 'input[type="text"], input[type="number"], input:not([type]), textarea';
const states = new WeakMap();

function fieldOf(element) {
  return element?.matches?.(selector) && element.closest("[data-export-id], .floating-panel") ? element : null;
}

export function isFieldEditing(element) {
  const state = states.get(element);
  if (state) return state.original !== null;
  return Boolean(element?.matches?.(selector) && element.closest("[data-table-row]") && !element.readOnly);
}

function begin(field, state) {
  state.original = field.value;
  field.readOnly = false;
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
    if (!field || field.disabled || field.readOnly || states.has(field)) return;
    const state = { original: null };
    states.set(field, state);
    if (field === pointerField) begin(field, state);
    else field.readOnly = true;
  }, true);
  view.addEventListener("focusout", (event) => {
    const field = event.target;
    if (states.delete(field)) field.readOnly = false;
  }, true);

  view.addEventListener("keydown", (event) => {
    const field = event.target;
    const state = states.get(field);
    if (!state || event.isComposing || event.altKey || event.ctrlKey || event.metaKey || event.shiftKey) return;
    if ((event.key !== "Enter" && event.key !== "Escape") || isContextMenuOpen(view)) return;

    if (state.original === null) {
      if (event.key !== "Enter") return;
      event.preventDefault();
      event.stopImmediatePropagation();
      if (!event.repeat) {
        begin(field, state);
        field.select?.();
      }
      return;
    }
    if (event.repeat) {
      event.preventDefault();
      event.stopImmediatePropagation();
      return;
    }

    pointerField = null;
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
      if (doc.activeElement === field) {
        state.original = null;
        field.readOnly = true;
      } else if (doc.activeElement === doc.body) {
        field.focus({ preventScroll: true });
      }
    }, { once: true });
  }, true);
}
