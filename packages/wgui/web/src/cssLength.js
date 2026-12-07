const PixelLiteral = /^-?(?:\d+\.?\d*|\.\d+)px$/i;

export function cssLength(element, ...variables) {
  const doc = element?.ownerDocument;
  const view = doc?.defaultView;
  if (!view) return Number.NaN;
  const computed = view.getComputedStyle(element);
  let matched = null;
  for (const variable of variables) {
    const raw = computed.getPropertyValue(variable).trim();
    if (!raw) continue;
    if (PixelLiteral.test(raw)) return Number.parseFloat(raw);
    matched = variable;
    break;
  }
  if (!matched) return Number.NaN;
  const probe = doc.createElement("div");
  probe.style.cssText = "position:absolute;visibility:hidden;pointer-events:none;border:0;padding:0;margin:0;width:0;";
  probe.style.height = `var(${matched})`;
  element.append(probe);
  try {
    return Number.parseFloat(view.getComputedStyle(probe).height);
  } finally {
    probe.remove();
  }
}
