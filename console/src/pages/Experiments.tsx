import { api } from "../lib/api";
import { useOnce } from "../lib/hooks";
import { fmt } from "../lib/format";
import { Card, Empty, PageHeader } from "../components/ui";
import { LineChart } from "../components/LineChart";

type Sizing = {
  scale: number;
  tight_capacity: number;
  safety: { safety: number; paid_fill_pct: number; waste_pct: number }[];
  forecast: { method: string; lead_s: number; paid_fill_pct: number; waste_pct: number; live_calls: number }[];
  backtest: { lead_s: number; mape_pct: number; coverage_pct: number }[];
  capacity: { capacity: number; prefetch: boolean; paid_fill_pct: number; revenue_per_1k_pods: number; live_calls: number }[];
};

type AuctionFormat = {
  auctions_per_regime: number;
  seeds: number;
  regimes: Record<"vcg" | "first_naive" | "first_learned", {
    summary: { revenue: number; surplus: number; welfare: number; mean_shade: number; revenue_vs_vcg_pct: number; welfare_vs_vcg_pct: number };
    timeline: { epoch: number; revenue: number }[];
  }>;
};

const REGIME: Record<string, string> = {
  vcg: "VCG, truthful bidders",
  first_naive: "First price, bidders bid full value",
  first_learned: "First price, bidders learn to shade",
};

function smooth(xs: number[], k = 5) {
  return xs.map((_, i) => {
    const w = xs.slice(Math.max(0, i - k + 1), i + 1);
    return w.reduce((a, b) => a + b, 0) / w.length;
  });
}

function AuctionFormatCard() {
  const { data } = useOnce(() => api.static<AuctionFormat>("auction.json"));
  if (!data) return null;
  const r = data.regimes;
  const x = r.vcg.timeline.map((t) => (t.epoch * data.auctions_per_regime) / (r.vcg.timeline.length * 4) / 1000);
  return (
    <Card
      className="mt-4"
      title="Second price or first price?"
      subtitle={`${fmt.int(data.auctions_per_regime)} auctions per regime on the real engine, median of ${data.seeds} seeds`}
    >
      <div className="grid gap-6 lg:grid-cols-[1.2fr_1fr]">
        <LineChart
          ariaLabel="Revenue per break as bidders adapt under each auction format"
          x={x}
          xFormat={(v) => `${v.toFixed(0)}k`}
          yFormat={(v) => `$${v.toFixed(0)}`}
          series={[
            { key: "vcg", label: "VCG, truthful", color: "var(--accent)", values: smooth(r.vcg.timeline.map((t) => t.revenue)) },
            { key: "naive", label: "first price, full bids", color: "var(--muted)", values: smooth(r.first_naive.timeline.map((t) => t.revenue)), dashed: true },
            { key: "learned", label: "first price, learned shading", color: "var(--good)", values: smooth(r.first_learned.timeline.map((t) => t.revenue)) },
          ]}
        />
        <div>
          <table className="w-full text-sm">
            <thead className="text-xs text-faint">
              <tr className="border-b border-line"><th className="py-2 text-left font-medium">Regime</th><th className="py-2 text-right font-medium">Revenue vs VCG</th><th className="py-2 text-right font-medium">Value lost</th><th className="py-2 text-right font-medium">Avg shade</th></tr>
            </thead>
            <tbody>
              {(Object.keys(REGIME) as (keyof typeof r)[]).map((k) => (
                <tr key={k} className="border-b border-line/60">
                  <td className="py-2.5 pr-2 text-muted">{REGIME[k]}</td>
                  <td className="num py-2.5 text-right text-ink">{k === "vcg" ? "baseline" : `${r[k].summary.revenue_vs_vcg_pct > 0 ? "+" : ""}${fmt.pct(r[k].summary.revenue_vs_vcg_pct)}`}</td>
                  <td className="num py-2.5 text-right text-ink">{fmt.pct(-r[k].summary.welfare_vs_vcg_pct)}</td>
                  <td className="num py-2.5 text-right text-ink">{fmt.pct(r[k].summary.mean_shade * 100, 0)}</td>
                </tr>
              ))}
            </tbody>
          </table>
          <p className="mt-3 text-xs leading-relaxed text-muted">
            Under VCG, bidding true value is the best strategy. Under first price you pay your bid, so bidders who keep bidding full value hand
            the exchange about 80% more and keep nothing. When every campaign runs a simple bandit over how much to shade, they settle near
            half their value and revenue comes back to within a few percent of VCG, as auction theory predicts. The price is about 2% of total
            value: bidders shading by different amounts sometimes reorder who wins.
          </p>
        </div>
      </div>
    </Card>
  );
}

type ModelMetrics = { auc: number; normalized_entropy: number; calibration_error: number; corr_with_truth: number; train_s?: number };
type Ranking = {
  train_rows: number;
  ab_auctions: number;
  candidates: number;
  offline: Record<"ftrl" | "dcn" | "ensemble" | "oracle", ModelMetrics>;
  ab: Record<"oracle" | "ftrl" | "ensemble" | "dcn" | "random", { pct_of_oracle: number; value_per_1k: number }>;
};

const MODEL: [keyof Ranking["ab"], string, string][] = [
  ["oracle", "Oracle (true rates)", "var(--faint)"],
  ["ftrl", "FTRL, production", "var(--accent)"],
  ["ensemble", "FTRL + DCN blend", "var(--warn)"],
  ["dcn", "DCN-v2 (PyTorch)", "var(--good)"],
  ["random", "Random choice", "var(--line)"],
];

function RankingCard() {
  const { data } = useOnce(() => api.static<Ranking>("ranking.json"));
  if (!data) return null;
  const o = data.offline;
  return (
    <Card
      className="mt-4"
      title="Linear or deep?"
      subtitle={`production FTRL against a DCN-v2 network, ${fmt.int(data.train_rows)} training impressions, offline A/B on ${fmt.int(data.ab_auctions)} auctions scored with true rates`}
    >
      <div className="grid gap-6 lg:grid-cols-[1fr_1.1fr]">
        <div className="space-y-2.5">
          {MODEL.map(([k, label, color]) => (
            <div key={k}>
              <div className="mb-1 flex justify-between text-xs">
                <span className="text-muted">{label}</span>
                <span className="num text-ink">{fmt.pct(data.ab[k].pct_of_oracle)}</span>
              </div>
              <div className="h-2 overflow-hidden rounded-full bg-line/40">
                <div className="h-full rounded-full" style={{ width: `${data.ab[k].pct_of_oracle}%`, background: color }} />
              </div>
            </div>
          ))}
          <div className="pt-1 text-[11px] text-faint">share of the oracle's auction value, same {data.candidates} bidders per auction for every model</div>
        </div>
        <div>
          <table className="w-full text-sm">
            <thead className="text-xs text-faint">
              <tr className="border-b border-line"><th className="py-2 text-left font-medium">Model</th><th className="py-2 text-right font-medium">AUC</th><th className="py-2 text-right font-medium">Norm. entropy</th><th className="py-2 text-right font-medium">Corr. w/ truth</th></tr>
            </thead>
            <tbody>
              {(["ftrl", "ensemble", "dcn", "oracle"] as const).map((k) => (
                <tr key={k} className="border-b border-line/60">
                  <td className="py-2.5 pr-2 text-muted">{MODEL.find((m) => m[0] === k)?.[1]}</td>
                  <td className="num py-2.5 text-right text-ink">{o[k].auc.toFixed(3)}</td>
                  <td className="num py-2.5 text-right text-ink">{o[k].normalized_entropy.toFixed(3)}</td>
                  <td className="num py-2.5 text-right text-ink">{o[k].corr_with_truth.toFixed(2)}</td>
                </tr>
              ))}
            </tbody>
          </table>
          <p className="mt-3 text-xs leading-relaxed text-muted">
            The crossed linear model won and trained {Math.round((o.dcn.train_s ?? 0) / Math.max(o.ftrl.train_s ?? 1, 0.01))} times faster. The simulated
            world is built from additive effects over the same crosses FTRL sees, and there are only about 10,000 positive outcomes to learn
            embeddings from; a bigger network overfit until early stopping reined it in. With unknown higher-order interactions and far more
            data the result would likely flip, which is why the deep model has to beat the baseline offline before it gets traffic.
          </p>
        </div>
      </div>
    </Card>
  );
}

type Lift = {
  seeds: number;
  breaks_per_run: number;
  holdouts: { holdout: number; revenue_vs_none_pct: number; ghost_share_pct: number; campaigns_scored: number; detected: number;
    median_half_width: number | null; coverage_pct: number | null; pooled_truth: number; attribution_overcredit: number }[];
  example: { campaign: number; share: number; lo: number; hi: number; truth: number }[];
};

function LiftCard() {
  const { data } = useOnce(() => api.static<Lift>("lift.json"));
  if (!data) return null;
  const rows = data.holdouts.filter((r) => r.holdout > 0);
  const ex = [...data.example].sort((a, b) => a.truth - b.truth);
  const clip = (v: number) => Math.max(-0.5, Math.min(1, v));
  const y = (v: number) => 8 + (1 - (clip(v) + 0.5) / 1.5) * 144;
  const w = 460, step = (w - 30) / Math.max(1, ex.length);
  return (
    <Card
      className="mt-4"
      title="Did the ads cause the conversions?"
      subtitle={`ghost-ad holdouts on the real engine, ${fmt.int(data.breaks_per_run)} breaks per run, median of ${data.seeds} seeds`}
    >
      <div className="grid gap-6 lg:grid-cols-[1.1fr_1fr]">
        <div>
          <svg viewBox={`0 0 ${w} 165`} className="w-full" role="img" aria-label="Measured lift with 95% intervals against the true lift, per campaign">
            {[0, 0.5, 1].map((t) => (
              <g key={t}>
                <line x1={24} x2={w} y1={y(t)} y2={y(t)} stroke="var(--line)" strokeWidth={0.6} />
                <text x={0} y={y(t) + 3} fontSize={9} fill="var(--faint)">{t * 100}%</text>
              </g>
            ))}
            {ex.map((e, i) => {
              const x = 30 + i * step + step / 2;
              return (
                <g key={e.campaign}>
                  <line x1={x} x2={x} y1={y(e.hi)} y2={y(e.lo)} stroke="var(--accent)" strokeOpacity={0.35} strokeWidth={3} strokeLinecap="round" />
                  <circle cx={x} cy={y(e.share)} r={2.6} fill="var(--accent)" />
                  <line x1={x - 4} x2={x + 4} y1={y(e.truth)} y2={y(e.truth)} stroke="var(--ink)" strokeWidth={1.6} />
                </g>
              );
            })}
          </svg>
          <div className="mt-1 text-[11px] text-faint">each campaign at a 10% holdout: dot and bar are the estimate and its 95% interval, the dash is the hidden truth</div>
        </div>
        <div>
          <table className="w-full text-sm">
            <thead className="text-xs text-faint">
              <tr className="border-b border-line"><th className="py-2 text-left font-medium">Holdout</th><th className="py-2 text-right font-medium">Revenue</th><th className="py-2 text-right font-medium">± lift</th><th className="py-2 text-right font-medium">Holds truth</th></tr>
            </thead>
            <tbody>
              {rows.map((r) => (
                <tr key={r.holdout} className="border-b border-line/60">
                  <td className="num py-2.5 text-muted">{fmt.pct(r.holdout * 100, 0)}</td>
                  <td className="num py-2.5 text-right text-ink">{fmt.pct(r.revenue_vs_none_pct, 1)}</td>
                  <td className="num py-2.5 text-right text-ink">{r.median_half_width == null ? "n/a" : `${(r.median_half_width * 100).toFixed(0)} pts`}</td>
                  <td className="num py-2.5 text-right text-ink">{r.coverage_pct == null ? "n/a" : fmt.pct(r.coverage_pct, 0)}</td>
                </tr>
              ))}
            </tbody>
          </table>
          <p className="mt-3 text-xs leading-relaxed text-muted">
            Last-touch attribution would credit the ads with {data.holdouts[0].attribution_overcredit.toFixed(1)}x the conversions they actually
            cause: only {fmt.pct(data.holdouts[0].pooled_truth * 100, 0)} would not have happened anyway. A bigger holdout narrows the interval
            roughly with the square root of its size, and costs revenue because the runner-up is usually worth less than the spot it replaces.
          </p>
        </div>
      </div>
    </Card>
  );
}

type StormArm = { paid_fill_pct: number; revenue_per_1k_pods: number; live_calls: number; bundles_bought: number; bundles_unused: number };
type Pooling = {
  policies: { key: string; label: string; paid_fill_pct: number; waste_pct: number; revenue_vs_before_pct: number; live_calls: number }[];
  storm: Record<"live_only" | "prefetch" | "pooled" | "pooled_replan", StormArm>;
};

const ARM: [keyof Pooling["storm"], string][] = [
  ["live_only", "Live calls only"],
  ["prefetch", "Per cohort (before)"],
  ["pooled", "Pooled"],
  ["pooled_replan", "Pooled + re-plan"],
];

function PoolingCard() {
  const { data } = useOnce(() => api.static<Pooling>("pooling.json"));
  if (!data) return null;
  const st = data.storm;
  const maxWaste = Math.max(...data.policies.map((p) => p.waste_pct));
  return (
    <Card
      className="mt-4"
      title="Pool the buy, then look again"
      subtitle="untargeted pool for small cohorts and the safety margin, plus a second replay 5 seconds before the break"
    >
      <div className="grid gap-6 lg:grid-cols-[1fr_1.15fr]">
        <div>
          <div className="mb-2 text-[11px] uppercase tracking-[0.08em] text-faint">Whole-game simulation: bundles bought but unused</div>
          <div className="space-y-2">
            {data.policies.map((p) => (
              <div key={p.key}>
                <div className="mb-0.5 flex justify-between gap-2 text-xs">
                  <span className="truncate text-muted">{p.label}</span>
                  <span className="num shrink-0 text-ink">{fmt.pct(p.waste_pct)} <span className="text-faint">· rev {p.revenue_vs_before_pct > 0 ? "+" : ""}{fmt.pct(p.revenue_vs_before_pct)}</span></span>
                </div>
                <div className="h-1.5 overflow-hidden rounded-full bg-line/40">
                  <div className="h-full rounded-full" style={{ width: `${(p.waste_pct / maxWaste) * 100}%`, background: p.key.startsWith("per_cohort") ? "var(--muted)" : "var(--good)" }} />
                </div>
              </div>
            ))}
          </div>
          <div className="mt-2 text-[11px] text-faint">same 97.9% fill in every policy; bidders capped at 25k calls per second</div>
        </div>
        <div>
          <div className="mb-2 text-[11px] uppercase tracking-[0.08em] text-faint">HTTP break storm replay, real server</div>
          <table className="w-full text-sm">
            <thead className="text-xs text-faint">
              <tr className="border-b border-line"><th className="py-2 text-left font-medium"></th><th className="py-2 text-right font-medium">Fill</th><th className="py-2 text-right font-medium">Rev / 1k</th><th className="py-2 text-right font-medium">Live calls</th><th className="py-2 text-right font-medium">Unused</th></tr>
            </thead>
            <tbody>
              {ARM.map(([k, label]) => (
                <tr key={k} className={`border-b border-line/60 ${k === "pooled_replan" ? "text-good" : ""}`}>
                  <td className="py-2.5 pr-2 text-muted">{label}</td>
                  <td className="num py-2.5 text-right text-ink">{fmt.pct(st[k].paid_fill_pct)}</td>
                  <td className="num py-2.5 text-right text-ink">{fmt.usd(st[k].revenue_per_1k_pods)}</td>
                  <td className="num py-2.5 text-right text-ink">{fmt.int(st[k].live_calls)}</td>
                  <td className="num py-2.5 text-right text-ink">{st[k].bundles_bought ? fmt.pct((100 * st[k].bundles_unused) / st[k].bundles_bought) : "n/a"}</td>
                </tr>
              ))}
            </tbody>
          </table>
          <p className="mt-3 text-xs leading-relaxed text-muted">
            Splitting the buy across a hundred cohorts on a small replay sample left most waste in cohorts that never showed up. One shared
            untargeted pool absorbs that, at a slightly lower price. In the live replay viewers keep using up sponsor caps after the plan, so a
            second look 5 seconds out tops up exactly what is short: more of the break sold, no live calls, and higher revenue.
          </p>
        </div>
      </div>
    </Card>
  );
}

type ClusterArm = { arm: string; direct_spots: number; cap_violations: number; violation_pct: number; replication_lag_p50_ms: number; replication_lag_p99_ms: number };
type Cluster = { arms: ClusterArm[]; interval_sweep: { replicate_ms: number; violation_pct: number }[] };

const CLUSTER_ARM: Record<string, string> = { single: "One node", two_nosync: "Two nodes, nothing shared", two_sync: "Two nodes, exposures replicated" };

function ClusterCard() {
  const { data } = useOnce(() => api.static<Cluster>("cluster.json"));
  if (!data) return null;
  const max = Math.max(...data.arms.map((a) => a.violation_pct));
  const sync = data.arms.find((a) => a.arm === "two_sync");
  return (
    <Card
      className="mt-4"
      title="Two engines, one frequency cap"
      subtitle="two nodes behind an nginx round-robin balancer, 1,500 breaks a second from 20,000 households, every campaign capped at one per hour"
    >
      <div className="grid gap-6 lg:grid-cols-[1.1fr_1fr]">
        <div className="space-y-3">
          {data.arms.map((a) => (
            <div key={a.arm}>
              <div className="mb-1 flex justify-between text-xs">
                <span className="text-muted">{CLUSTER_ARM[a.arm] ?? a.arm}</span>
                <span className="num text-ink">{fmt.pct(a.violation_pct, 2)} <span className="text-faint">of {fmt.int(a.direct_spots)} spots broke a cap</span></span>
              </div>
              <div className="h-2 overflow-hidden rounded-full bg-line/40">
                <div className="h-full rounded-full" style={{ width: `${Math.max(0.6, (a.violation_pct / max) * 100)}%`, background: a.arm === "two_nosync" ? "var(--warn)" : "var(--good)" }} />
              </div>
            </div>
          ))}
          {sync && <div className="text-[11px] text-faint">replication lag {sync.replication_lag_p50_ms.toFixed(2)} ms median, {sync.replication_lag_p99_ms.toFixed(0)} ms p99</div>}
        </div>
        <div>
          <table className="w-full text-sm">
            <thead className="text-xs text-faint">
              <tr className="border-b border-line"><th className="py-2 text-left font-medium">Batch every</th><th className="py-2 text-right font-medium">Cap violations</th></tr>
            </thead>
            <tbody>
              {data.interval_sweep.map((r) => (
                <tr key={r.replicate_ms} className="border-b border-line/60">
                  <td className="num py-2 text-muted">{r.replicate_ms} ms</td>
                  <td className="num py-2 text-right text-ink">{fmt.pct(r.violation_pct, 2)}</td>
                </tr>
              ))}
            </tbody>
          </table>
          <p className="mt-3 text-xs leading-relaxed text-muted">
            Each node keeps household exposures in memory so a cap check is a lookup. Behind a balancer each node sees half the breaks, so
            without sharing nearly every household saw each sponsor twice. Nodes now post what they served to each other in small batches;
            what is left is the window before a batch lands, and a single node's own floor from keeping only the last 16 exposures per household.
          </p>
        </div>
      </div>
    </Card>
  );
}

const METHOD: Record<string, string> = { oracle: "perfect forecast", holt: "Holt's linear method", last: "latest report as is" };

export default function Experiments() {
  const { data, error } = useOnce(() => api.static<Sizing>("sizing.json"));
  if (error) return <Empty>Could not load the experiment data</Empty>;
  if (!data) return <Empty>Loading</Empty>;
  const caps = [...new Set(data.capacity.map((r) => r.capacity))].sort((a, b) => a - b);
  const capOf = (pf: boolean) => caps.map((c) => data.capacity.find((r) => r.capacity === c && r.prefetch === pf)?.paid_fill_pct ?? null);

  return (
    <>
      <PageHeader
        title="Experiments"
        lead="The engine is also a Python module (pybind11, about 9 µs per decision), which makes it cheap to play whole simulated games on the real decision code: 14 breaks over 200 minutes, a peak near 2 million streams scaled down 1:800, frequency caps carrying over from break to break. Each number is the median of two games."
      />
      <div className="grid gap-4 lg:grid-cols-2">
        <Card title="Bidder capacity each approach needs" subtitle="paid share of break time; x is thousand calls per second, log scale">
          <LineChart
            ariaLabel="Paid fill against bidder capacity, live only and prefetch"
            x={caps.map((c) => Math.log10(c))}
            yMin={50}
            yMax={100}
            xFormat={(v) => `${Math.round(Math.pow(10, v) / 1000)}k`}
            yFormat={(v) => `${v.toFixed(0)}%`}
            series={[
              { key: "live", label: "bid live only", color: "var(--muted)", values: capOf(false), dashed: true },
              { key: "pre", label: "prefetch", color: "var(--good)", values: capOf(true) },
            ]}
          />
          <p className="mt-3 text-xs leading-relaxed text-muted">Prefetch reaches {fmt.pct(capOf(true)[0] ?? 0)} with {fmt.int(caps[0] / 1000)}k calls per second. Bidding live only needs about {fmt.int(caps[caps.length - 1] / 1000)}k to match it, roughly sixteen times more.</p>
        </Card>
        <Card title="How much to buy ahead" subtitle={`safety margin on the forecast, with bidders capped at ${fmt.int(data.tight_capacity / 1000)}k calls per second`}>
          <LineChart
            ariaLabel="Paid fill and unused bundles against the safety margin"
            x={data.safety.map((r) => r.safety)}
            yMax={100}
            xFormat={(v) => `${v.toFixed(1)}x`}
            yFormat={(v) => `${v.toFixed(0)}%`}
            series={[
              { key: "fill", label: "paid fill", color: "var(--good)", values: data.safety.map((r) => r.paid_fill_pct) },
              { key: "waste", label: "bundles unused", color: "var(--warn)", values: data.safety.map((r) => r.waste_pct), dashed: true },
            ]}
          />
          <p className="mt-3 text-xs leading-relaxed text-muted">Fill stops improving between 1.1x and 1.2x; past that each extra 0.1 only adds about four points of unused bundles. The server ships at 1.25x because in the live replay the share of short breaks kept rising between planning and the break.</p>
        </Card>
      </div>
      <PoolingCard />
      <AuctionFormatCard />
      <RankingCard />
      <LiftCard />
      <ClusterCard />
      <div className="mt-4 grid gap-4 lg:grid-cols-2">
        <Card title="Audience forecast backtest" subtitle="Holt's linear method on the concurrent-streams reports, 8 games">
          <table className="w-full text-sm">
            <thead className="text-xs text-faint">
              <tr className="border-b border-line"><th className="py-2 text-left font-medium">Lead time</th><th className="py-2 text-right font-medium">Mean abs. error</th><th className="py-2 text-right font-medium">90% band holds actual</th></tr>
            </thead>
            <tbody>
              {data.backtest.map((r) => (
                <tr key={r.lead_s} className="border-b border-line/60">
                  <td className="num py-2.5 text-muted">{r.lead_s >= 60 ? `${r.lead_s / 60} min` : `${r.lead_s} s`}</td>
                  <td className="num py-2.5 text-right text-ink">{fmt.pct(r.mape_pct)}</td>
                  <td className={`num py-2.5 text-right ${r.coverage_pct < 85 ? "text-warn" : "text-good"}`}>{fmt.pct(r.coverage_pct, 0)}</td>
                </tr>
              ))}
            </tbody>
          </table>
          <p className="mt-3 text-xs leading-relaxed text-muted">The interval is honest out to five minutes and too narrow at fifteen.</p>
        </Card>
        <Card title="Does the forecast method matter?" subtitle="buying ahead with each audience forecast">
          <table className="w-full text-sm">
            <thead className="text-xs text-faint">
              <tr className="border-b border-line"><th className="py-2 text-left font-medium">Forecast</th><th className="py-2 text-right font-medium">Lead</th><th className="py-2 text-right font-medium">Paid fill</th><th className="py-2 text-right font-medium">Unused</th></tr>
            </thead>
            <tbody>
              {data.forecast.map((r) => (
                <tr key={`${r.method}${r.lead_s}`} className="border-b border-line/60">
                  <td className="py-2.5 text-muted">{METHOD[r.method] ?? r.method}</td>
                  <td className="num py-2.5 text-right text-muted">{r.lead_s / 60} min</td>
                  <td className="num py-2.5 text-right text-ink">{fmt.pct(r.paid_fill_pct)}</td>
                  <td className="num py-2.5 text-right text-ink">{fmt.pct(r.waste_pct)}</td>
                </tr>
              ))}
            </tbody>
          </table>
          <p className="mt-3 text-xs leading-relaxed text-muted">Barely. A live audience moves a few percent over a few minutes; which breaks come up short, and for which audiences, is the bigger uncertainty. Most unused bundles come from splitting the buy by cohort.</p>
        </Card>
      </div>
    </>
  );
}
