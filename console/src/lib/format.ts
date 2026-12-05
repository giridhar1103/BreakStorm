export const fmt = {
  int: (v: number) => Math.round(v).toLocaleString("en-US"),
  num: (v: number, d = 1) => v.toLocaleString("en-US", { minimumFractionDigits: d, maximumFractionDigits: d }),
  pct: (v: number, d = 1) => `${v.toFixed(d)}%`,
  usd: (v: number, d = 2) => `$${v.toLocaleString("en-US", { minimumFractionDigits: d, maximumFractionDigits: d })}`,
  compact: (v: number) =>
    Math.abs(v) >= 1e6 ? `${(v / 1e6).toFixed(1)}M` : Math.abs(v) >= 1e4 ? `${(v / 1e3).toFixed(1)}k` : fmt.int(v),
  ms: (v: number) => (v >= 100 ? `${v.toFixed(0)} ms` : `${v.toFixed(1)} ms`),
  label: (s: string) => s.replace(/_/g, " "),
};

export const METROS: [string, string][] = [
  ["501", "New York"], ["803", "Los Angeles"], ["602", "Chicago"], ["504", "Philadelphia"], ["623", "Dallas"],
  ["807", "San Francisco"], ["511", "Washington"], ["618", "Houston"], ["506", "Boston"], ["524", "Atlanta"],
];
