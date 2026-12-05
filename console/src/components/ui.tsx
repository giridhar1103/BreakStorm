import { useId, type ReactNode } from "react";
import { Info } from "lucide-react";
import { smoothPath } from "../lib/chart";

export function Card({ title, subtitle, right, children, className = "" }: {
  title?: ReactNode; subtitle?: ReactNode; right?: ReactNode; children: ReactNode; className?: string;
}) {
  return (
    <section className={`min-w-0 rounded-2xl border border-line bg-panel ${className}`}>
      {(title || right) && (
        <header className="flex flex-wrap items-start justify-between gap-x-4 gap-y-2 px-5 pt-4">
          <div>
            {title && <h2 className="text-[13px] font-semibold tracking-tight text-ink">{title}</h2>}
            {subtitle && <p className="mt-0.5 text-xs text-muted">{subtitle}</p>}
          </div>
          {right}
        </header>
      )}
      <div className="p-5 pt-3">{children}</div>
    </section>
  );
}

export function Kpi({ label, value, hint, spark, tone = "accent", help }: {
  label: string; value: ReactNode; hint?: ReactNode; spark?: number[]; tone?: "accent" | "good" | "warn" | "bad" | "info" | "violet"; help?: ReactNode;
}) {
  return (
    <div className="flex items-end justify-between gap-3 rounded-2xl border border-line bg-panel px-4 py-3.5">
      <div className="min-w-0">
        <div className="flex items-center gap-1.5 text-[11px] font-medium uppercase tracking-[0.08em] text-faint">
          <span className="truncate">{label}</span>
          {help && <Hint>{help}</Hint>}
        </div>
        <div className="num mt-1.5 text-[22px] font-semibold leading-none text-ink">{value}</div>
        {hint && <div className="mt-1.5 truncate text-xs text-muted">{hint}</div>}
      </div>
      {spark && spark.length > 1 && (
        <span className="hidden sm:block">
          <Sparkline values={spark} color={`var(--${tone})`} />
        </span>
      )}
    </div>
  );
}

export function Sparkline({ values, color, w = 84, h = 32 }: { values: number[]; color: string; w?: number; h?: number }) {
  const gid = useId();
  const min = Math.min(...values);
  const max = Math.max(...values);
  const pts = values.map((v, i) => [
    (i / (values.length - 1)) * (w - 4) + 2,
    h - 3 - ((v - min) / (max - min || 1)) * (h - 6),
  ]) as [number, number][];
  const d = smoothPath(pts);
  const last = pts[pts.length - 1];
  return (
    <svg aria-hidden="true" width={w} height={h} viewBox={`0 0 ${w} ${h}`} className="shrink-0 overflow-visible">
      <defs>
        <linearGradient id={gid} x1="0" x2="0" y1="0" y2="1">
          <stop offset="0" stopColor={color} stopOpacity="0.28" />
          <stop offset="1" stopColor={color} stopOpacity="0" />
        </linearGradient>
      </defs>
      <path d={`${d} L ${last[0]} ${h} L ${pts[0][0]} ${h} Z`} fill={`url(#${gid})`} />
      <path d={d} fill="none" stroke={color} strokeWidth="1.6" strokeLinecap="round" />
      <circle cx={last[0]} cy={last[1]} r="2.6" fill={color} stroke="var(--panel)" strokeWidth="1.5" />
    </svg>
  );
}

const TONES: Record<string, string> = {
  accent: "text-accent bg-accent/10 ring-accent/25",
  good: "text-good bg-good/10 ring-good/25",
  warn: "text-warn bg-warn/10 ring-warn/25",
  bad: "text-bad bg-bad/10 ring-bad/25",
  info: "text-info bg-info/10 ring-info/25",
  violet: "text-violet bg-violet/10 ring-violet/25",
  muted: "text-muted bg-white/[0.04] ring-white/10",
};

export function Badge({ children, tone = "muted", mono = false }: { children: ReactNode; tone?: keyof typeof TONES; mono?: boolean }) {
  return (
    <span className={`inline-flex items-center gap-1 whitespace-nowrap rounded-md px-1.5 py-0.5 text-[11px] font-medium ring-1 ring-inset ${TONES[tone]} ${mono ? "num" : ""}`}>
      {children}
    </span>
  );
}

export function Segmented<T extends string>({ value, options, onChange }: {
  value: T; options: { value: T; label: string }[]; onChange: (v: T) => void;
}) {
  return (
    <div role="radiogroup" className="inline-flex rounded-lg border border-line bg-bg p-0.5">
      {options.map((o) => (
        <button
          key={o.value}
          role="radio"
          aria-checked={value === o.value}
          onClick={() => onChange(o.value)}
          className={`rounded-md px-2.5 py-1 text-xs font-medium transition-colors ${value === o.value ? "bg-raised text-ink shadow-sm" : "text-muted hover:text-ink"}`}
        >
          {o.label}
        </button>
      ))}
    </div>
  );
}

export function Hint({ children }: { children: ReactNode }) {
  return (
    <span className="group relative inline-flex align-middle">
      <Info aria-hidden className="h-3.5 w-3.5 text-faint group-hover:text-muted" />
      <span role="tooltip" className="pointer-events-none absolute left-1/2 top-5 z-30 hidden w-56 max-w-[70vw] -translate-x-1/2 normal-case tracking-normal rounded-lg border border-line bg-raised p-2.5 text-xs font-normal leading-relaxed text-muted shadow-xl group-hover:block">
        {children}
      </span>
    </span>
  );
}

export function PageHeader({ title, lead, right }: { title: string; lead: ReactNode; right?: ReactNode }) {
  return (
    <div className="mb-6 flex flex-wrap items-end justify-between gap-4">
      <div className="max-w-3xl">
        <h1 className="text-[22px] font-semibold tracking-tight text-ink">{title}</h1>
        <p className="mt-1.5 text-sm leading-relaxed text-muted">{lead}</p>
      </div>
      {right}
    </div>
  );
}

export function Empty({ children }: { children: ReactNode }) {
  return <div className="flex h-40 items-center justify-center rounded-xl border border-dashed border-line text-sm text-faint">{children}</div>;
}

export function Meter({ value, max = 1, tone = "accent" }: { value: number; max?: number; tone?: string }) {
  const w = Math.max(0, Math.min(1, value / (max || 1))) * 100;
  return (
    <div className="h-1.5 w-full overflow-hidden rounded-full bg-white/[0.06]">
      <div className="h-full rounded-full" style={{ width: `${w}%`, background: `var(--${tone})` }} />
    </div>
  );
}
