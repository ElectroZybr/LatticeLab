export const DefaultZoomPercent = 100;
export const MinZoomPercent = 50;
export const MaxZoomPercent = 250;
export const ZoomStepPercent = 10;

export function clampZoomPercent(value) {
  if (typeof value !== "number" || !Number.isFinite(value)) return DefaultZoomPercent;
  return Math.min(MaxZoomPercent, Math.max(MinZoomPercent, Math.round(value)));
}

export function zoomFactorFromPercent(percent) {
  return clampZoomPercent(percent) / 100;
}

export function stepZoomPercent(current, direction) {
  const cur = clampZoomPercent(current);
  if (direction > 0) return clampZoomPercent(Math.floor(cur / ZoomStepPercent) * ZoomStepPercent + ZoomStepPercent);
  if (direction < 0) return clampZoomPercent(Math.ceil(cur / ZoomStepPercent) * ZoomStepPercent - ZoomStepPercent);
  return cur;
}
