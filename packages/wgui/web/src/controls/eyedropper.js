// A color from the screen or from the windows of the page, "#rrggbb", or null when cancelled. Chromium's EyeDropper
// reaches the whole screen where it can (not on Wayland, where it cancels at once); otherwise Electron samples the
// asking window — the overlay of the picker gives the points (`pickInWindow`).
export const screenPicker = () =>
  "EyeDropper" in window && (window.wguiColor?.screen ?? true);
export const windowPicker = () => Boolean(window.wguiColor);

export async function pickFromScreen(view) {
  try {
    return (await new view.EyeDropper().open()).sRGBHex;
  } catch {
    return null;
  }
}

export const pixelAt = (x, y) => window.wguiColor.pixel(x, y).catch(() => null);
