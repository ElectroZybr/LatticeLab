export interface ChartSeriesSpec {
  label?: string;
  color?: string;
  fill?: boolean;
}

export type ChartData = readonly [ArrayLike<number>, ...ArrayLike<number>[]];

const TightSuffixUnits = new Set(["%", "°", "°C", "°F"]);

export function formatChartNumber(value: number): string {
  if (!Number.isFinite(value)) return "—";
  const abs = Math.abs(value);
  if (abs === 0) return "0";
  if (abs >= 1e6 || abs < 1e-3) return value.toExponential(2);
  const fixed = abs >= 100 ? value.toFixed(1) : abs >= 10 ? value.toFixed(2) : value.toFixed(3);
  return fixed.replace(/(\.\d*?[1-9])0+$|\.0+$/, "$1");
}

export function formatWithUnit(value: number, symbol?: string): string {
  const num = formatChartNumber(value);
  if (!symbol) return num;
  return TightSuffixUnits.has(symbol) ? `${num}${symbol}` : `${num} ${symbol}`;
}

export function withAlpha(color: string, alpha: number): string {
  const match = color.match(/^rgba?\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)/);
  if (!match) return color;
  const clamped = Math.max(0, Math.min(1, alpha));
  return clamped >= 0.999
    ? `rgb(${match[1]}, ${match[2]}, ${match[3]})`
    : `rgba(${match[1]}, ${match[2]}, ${match[3]}, ${Number(clamped.toFixed(3))})`;
}
