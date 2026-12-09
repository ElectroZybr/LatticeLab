// The keys and mouse of the page to the binds of the runtime: keys by W3C `code`, either side of a modifier by its
// `key`. Typing in a field stays there; the mouse counts only over a scene (`.scene`: the layer under a window or a
// scene panel). Plain DOM events: a browser works too.
import { client } from "./client.js";
import { isEditableElement } from "./controls/contextMenu.js";
import { hasRuntimeKeyBind, isMac } from "./controls/keybinds.js";
import { isFieldEditing, watchFieldEditing } from "./fieldEditing.js";

const modifiers = {
  Control: ["ControlLeft", "ControlRight"],
  Shift: ["ShiftLeft", "ShiftRight"],
  Alt: ["AltLeft", "AltRight"],
  Meta: ["MetaLeft", "MetaRight"],
};
const mouseButtons = ["MouseLeft", "MouseMiddle", "MouseRight"];
const WheelStep = 100;

const held = new Set();
let pending = null;

// Events of one task go together: a burst of moves is one message.
function change() {
  if (!pending) {
    pending = { buttons: {}, move: null, wheel: 0 };
    queueMicrotask(flush);
  }
  return pending;
}

function flush() {
  const { buttons, move, wheel } = pending;
  pending = null;
  const message = { buttons };
  if (move) message.move = move;
  if (wheel) message.wheel = wheel;
  client.request("input", message).catch(() => {});
}

function setButton(name, down) {
  if (down === held.has(name)) return;
  if (down) held.add(name);
  else held.delete(name);
  change().buttons[name] = down;
}

const overScene = (event) => event.target?.closest?.(".scene");

function isInputBlocked(event) {
  if (isEditableElement(event.target) || isFieldEditing(event.target)) return true;
  if (event.target?.closest?.("[data-wgui-titlebar-item], .titlebar-menu-list")) return true;
  if (event.target?.closest?.("select")) {
    const modified = event.ctrlKey || event.metaKey || event.altKey ||
      event.key === "Control" || event.key === "Meta" || event.key === "Alt";
    if (!modified) return true;
  }
  return false;
}

function key(event, down) {
  if (event.repeat || (down && isInputBlocked(event))) return;
  if (!down && !held.has(event.code)) return;
  if (down && hasRuntimeKeyBind(event, event.view)) event.preventDefault();
  setButton(event.code, down);
  for (const [name, sides] of Object.entries(modifiers))
    if (sides.includes(event.code)) setButton(name, sides.some((side) => held.has(side)));
  const modSides = isMac(event.view) ? modifiers.Meta : modifiers.Control;
  if (modSides.includes(event.code)) setButton("Mod", modSides.some((side) => held.has(side)));
}

function moved(event) {
  if (!overScene(event) && !mouseButtons.some((name) => held.has(name))) return;
  // Device pixels, as the frames of the scene: a drag moves what is under the cursor pixel for pixel on any screen.
  const scale = event.view?.devicePixelRatio || 1;
  const next = change();
  const [dx, dy] = next.move ?? [0, 0];
  next.move = [dx + event.movementX * scale, dy + event.movementY * scale, event.clientX * scale, event.clientY * scale];
}

function releaseAll() {
  for (const name of [...held]) setButton(name, false);
}

// The main window and every opened one: each has its own document and events.
export function watchInput(target) {
  watchFieldEditing(target);
  target.addEventListener("keydown", (event) => key(event, true));
  target.addEventListener("keyup", (event) => key(event, false));
  target.addEventListener("pointerdown", (event) => overScene(event) && mouseButtons[event.button] && setButton(mouseButtons[event.button], true));
  target.addEventListener("pointerup", (event) => mouseButtons[event.button] && setButton(mouseButtons[event.button], false));
  target.addEventListener("pointermove", moved);
  target.addEventListener("wheel", (event) => !event.defaultPrevented && overScene(event) && (change().wheel -= event.deltaY / WheelStep), { passive: true });
  target.addEventListener("blur", releaseAll);
}
