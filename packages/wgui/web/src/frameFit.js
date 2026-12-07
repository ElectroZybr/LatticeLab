export function computeFrameScale(canvasW, canvasH, frameW, frameH, contain) {
  if (!frameW || !frameH || !canvasW || !canvasH) return [1, 1];
  if (!contain) return [canvasW / frameW, canvasH / frameH];
  const fit = Math.min(canvasW / frameW, canvasH / frameH);
  return [canvasW / (frameW * fit), canvasH / (frameH * fit)];
}

export function mapPointerToFrame(localX, localY, canvasW, canvasH, frameW, frameH, contain) {
  if (!contain || !frameW || !frameH || !canvasW || !canvasH) return [localX, localY];
  const fit = Math.min(canvasW / frameW, canvasH / frameH);
  const ox = (canvasW - frameW * fit) * 0.5;
  const oy = (canvasH - frameH * fit) * 0.5;
  return [(localX - ox) / fit, (localY - oy) / fit];
}
