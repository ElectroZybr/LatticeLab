import { roundGesture } from "./format.js";

const clamp = (value, min, max) => Math.max(min, Math.min(max, value));
const trackStep = (percent) => clamp(percent || 0.1, 100 / Number.MAX_SAFE_INTEGER, 100);

export function stepPercent(step, min, max) {
  if (!(step > 0) || !(max > min)) return 0;
  const span = max - min;
  const fraction = Number.isFinite(span) ? step / span : (step * 0.5) / (max * 0.5 - min * 0.5);
  return Math.min(100, fraction * 100);
}

export function stepUnits(percent, min, max) {
  const fraction = percent / 100;
  const span = max - min;
  return Number.isFinite(span) ? span * fraction : max * fraction - min * fraction;
}

export function sliderStep(min, max, settings, integer) {
  if (!(integer ? Math.ceil(min) < Math.floor(max) : min < max)) return 0;
  const units = settings?.configuredStep || settings?.step || (integer ? 1 : 0);
  return trackStep(stepPercent(units, min, max));
}

export function dragStep(settings, integer) {
  return settings?.step || (integer ? 1 : 0);
}

export function dragSensitivity(value, settings, integer) {
  const sensitivity = settings?.sensitivity ?? (integer ? 1 : 0.01);
  const relative = settings?.relativeSensitivity ?? (!integer && settings?.sensitivity == null);
  return relative ? sensitivity * (Math.abs(value) || 1) : sensitivity;
}

export function numberScale(min, max, percent, scale, integer) {
  if (integer) {
    min = Math.ceil(min);
    max = Math.floor(max);
  }
  if (!Number.isFinite(min) || !Number.isFinite(max) || min >= max) return null;
  const span = max - min;
  const logMin = Math.log(min);
  const logSpan = Math.log(max) - logMin;
  const logarithmic = scale === "log" && min > 0 && logSpan > 0;
  const step = trackStep(percent);
  const intervals = 100 / step;
  const last = Math.ceil(intervals);
  const resolution = logarithmic ? -Math.expm1(-logSpan * step / 100) : stepUnits(step, min, max);

  return {
    last,
    position(value) {
      if (value == null || value <= min) return 0;
      if (value >= max) return last;
      const linear = Number.isFinite(span) ? (value - min) / span :
        (value * 0.5 - min * 0.5) / (max * 0.5 - min * 0.5);
      const ratio = logarithmic ? (Math.log(value) - logMin) / logSpan : linear;
      const tick = ratio * intervals;
      if (tick > (intervals + last - 1) / 2) return last;
      return clamp(Math.round(tick), 0, last - 1);
    },
    value(position) {
      if (position <= 0) return min;
      if (position >= last) return max;
      const ratio = (position * step) / 100;
      const value = logarithmic ? Math.exp(logMin + ratio * logSpan) : min * (1 - ratio) + max * ratio;
      if (integer) return clamp(Math.round(value), min, max);
      const gap = logarithmic ? value * resolution : resolution;
      return clamp(roundGesture(value, Math.min(gap, value - min, max - value)), min, max);
    },
  };
}
