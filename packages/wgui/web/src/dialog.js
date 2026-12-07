export async function saveFileDialog(options = {}) {
  if (globalThis.window?.wguiDialog?.save) {
    return globalThis.window.wguiDialog.save(options);
  }
  const entered = globalThis.window?.prompt?.(options.title ?? "Save file", options.defaultPath ?? "");
  const trimmed = entered?.trim();
  return trimmed ? { canceled: false, filePath: trimmed } : { canceled: true, filePath: null };
}
