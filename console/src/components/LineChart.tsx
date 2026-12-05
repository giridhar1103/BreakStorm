import { useId, useRef, useState, type KeyboardEvent, type PointerEvent } from "react";
import { niceMax, smoothPath } from "../lib/chart";

export type Series = { key: string; label: string; color: string; values: (number | null)[]; area?: boolean; dashed?: boolean };

type Props = {
  x: number[];
  series: Series[];
  height?: number;
  yMax?: number;
  yMin?: number;
  yFormat?: (v: number) => string;
  xFormat?: (v: number) => string;
  bands?: { from: number; to: number; label?: string }[];
  markers?: { at: number; label: string }[];
  diagonal?: boolean;  // y = x reference, for calibration plots
  ariaLabel: string;
};

const PAD = { top: 14, right: 14, bottom: 26, left: 46 };

// Multi-series SVG line chart with a crosshair readout. Arrow keys step the
// crosshair so the values are reachable without a mouse.
export function LineChart({
  x, series, height = 230, yMax, yMin = 0, yFormat = (v) => `${v}`, xFormat = (v) => `${v}`, bands = [], markers = [],
  diagonal = false, ariaLabel,
}: Props) {
  const ref = useRef<SVGSVGElement>(null);
  const gid = useId();
  const [hover, setHover] = useState<number | null>(null);
  const W = 720;
  const H = height;
  const innerW = W - PAD.left - PAD.right;
  const innerH = H - PAD.top - PAD.bottom;
  const all = series.flatMap((s) => s.values.filter((v): v is number => v != null));
  const top = yMax ?? niceMax(Math.max(...all, yMin + 1e-9));
  const x0 = x.length ? x[0] : 0;
  const x1 = x.length ? x[x.length - 1] : 1;
  const sx = (v: number) => PAD.left + ((v - x0) / (x1 - x0 || 1)) * innerW;
  const sy = (v: number) => PAD.top + innerH - ((v - yMin) / (top - yMin || 1)) * innerH;
  const ticks = [0, 0.25, 0.5, 0.75, 1].map((f) => yMin + f * (top - yMin));
  const xTicks = x.length > 1 ? [0, 0.25, 0.5, 0.75, 1].map((f) => x0 + f * (x1 - x0)) : [];

  const pick = (clientX: number) => {
    const r = ref.current?.getBoundingClientRect();
    if (!r || !x.length) return;
    const vx = x0 + (((clientX - r.left) / r.width) * W - PAD.left) / innerW * (x1 - x0);
    let best = 0;
    for (let i = 1; i < x.length; i++) if (Math.abs(x[i] - vx) < Math.abs(x[best] - vx)) best = i;
    setHover(best);
  };
  const onKey = (e: KeyboardEvent) => {
    if (!x.length) return;
    if (e.key === "ArrowRight") setHover((h) => Math.min(x.length - 1, (h ?? -1) + 1));
    if (e.key === "ArrowLeft") setHover((h) => Math.max(0, (h ?? x.length) - 1));
    if (e.key === "Escape") setHover(null);
  };

  return (
    <div className="relative">
      <svg
        ref={ref}
        role="img"
        aria-label={ariaLabel}
        tabIndex={0}
        viewBox={`0 0 ${W} ${H}`}
        className="w-full select-none outline-none"
        onPointerMove={(e: PointerEvent) => pick(e.clientX)}
        onPointerLeave={() => setHover(null)}
        onKeyDown={onKey}
      >
        <defs>
          {series.map((s, i) => (
            <linearGradient key={s.key} id={`${gid}-${i}`} x1="0" x2="0" y1="0" y2="1">
              <stop offset="0" stopColor={s.color} stopOpacity="0.22" />
              <stop offset="1" stopColor={s.color} stopOpacity="0" />
            </linearGradient>
          ))}
        </defs>
        {bands.map((b, i) => (
          <g key={i}>
            <rect x={sx(b.from)} y={PAD.top} width={Math.max(0, sx(b.to) - sx(b.from))} height={innerH} fill="var(--accent)" opacity="0.08" />
            {b.label && <text x={sx(b.from) + 6} y={PAD.top + 12} fontSize="10" fill="var(--muted)">{b.label}</text>}
          </g>
        ))}
        {ticks.map((t) => (
          <g key={t}>
            <line x1={PAD.left} x2={W - PAD.right} y1={sy(t)} y2={sy(t)} stroke="var(--line)" strokeDasharray={t === yMin ? "" : "3 4"} />
            <text x={PAD.left - 8} y={sy(t) + 3.5} textAnchor="end" fontSize="10" fill="var(--faint)" className="num">{yFormat(t)}</text>
          </g>
        ))}
        {xTicks.map((t, i) => (
          <text key={i} x={sx(t)} y={H - 8} textAnchor={i === 0 ? "start" : i === 4 ? "end" : "middle"} fontSize="10" fill="var(--faint)" className="num">
            {xFormat(t)}
          </text>
        ))}
        {markers.map((m, i) => (
          <g key={i}>
            <line x1={sx(m.at)} x2={sx(m.at)} y1={PAD.top} y2={PAD.top + innerH} stroke="var(--warn)" strokeDasharray="3 3" opacity="0.8" />
            <text x={sx(m.at) + 5} y={PAD.top + 24} fontSize="10" fill="var(--warn)">{m.label}</text>
          </g>
        ))}
        {diagonal && <line x1={sx(x0)} y1={sy(x0)} x2={sx(x1)} y2={sy(Math.min(x1, top))} stroke="var(--faint)" strokeDasharray="4 4" />}
        {series.map((s, i) => {
          const pts = s.values.map((v, k) => (v == null ? null : ([sx(x[k]), sy(Math.min(Math.max(v, yMin), top))] as [number, number]))).filter((p): p is [number, number] => p !== null);
          if (pts.length < 2) return null;
          const d = smoothPath(pts);
          return (
            <g key={s.key}>
              {s.area && <path d={`${d} L ${pts[pts.length - 1][0]} ${sy(yMin)} L ${pts[0][0]} ${sy(yMin)} Z`} fill={`url(#${gid}-${i})`} />}
              <path d={d} fill="none" stroke={s.color} strokeWidth="1.8" strokeDasharray={s.dashed ? "5 4" : ""} strokeLinecap="round" />
            </g>
          );
        })}
        {hover != null && x[hover] != null && (
          <g>
            <line x1={sx(x[hover])} x2={sx(x[hover])} y1={PAD.top} y2={PAD.top + innerH} stroke="var(--muted)" opacity="0.5" />
            {series.map((s) => {
              const v = s.values[hover];
              return v == null ? null : <circle key={s.key} cx={sx(x[hover])} cy={sy(Math.min(v, top))} r="3.2" fill={s.color} stroke="var(--panel)" strokeWidth="1.5" />;
            })}
          </g>
        )}
      </svg>
      {hover != null && x[hover] != null && (
        <div
          className="pointer-events-none absolute top-2 z-10 rounded-lg border border-line bg-raised/95 px-2.5 py-2 text-xs shadow-xl backdrop-blur"
          style={{ left: `${Math.min(78, Math.max(2, (sx(x[hover]) / W) * 100))}%` }}
        >
          <div className="num mb-1 text-faint">{xFormat(x[hover])}</div>
          {series.map((s) => (
            <div key={s.key} className="flex items-center gap-2">
              <span className="h-2 w-2 rounded-full" style={{ background: s.color }} />
              <span className="text-muted">{s.label}</span>
              <span className="num ml-auto pl-3 text-ink">{s.values[hover] == null ? "n/a" : yFormat(s.values[hover] as number)}</span>
            </div>
          ))}
        </div>
      )}
      <div className="mt-2 flex flex-wrap gap-4 text-xs text-muted">
        {series.map((s) => (
          <span key={s.key} className="inline-flex items-center gap-1.5">
            <span className="h-0.5 w-3 rounded" style={{ background: s.color }} />
            {s.label}
          </span>
        ))}
      </div>
    </div>
  );
}
