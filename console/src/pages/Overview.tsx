import { useState } from "react";
import { ArrowRight, X } from "lucide-react";
import { api } from "../lib/api";
import { usePoll } from "../lib/hooks";
import { fmt } from "../lib/format";
import { Card, Empty, Hint, Kpi, Meter, PageHeader } from "../components/ui";
import { LineChart } from "../components/LineChart";

const clock = (t: number) => new Date(t * 1000).toLocaleTimeString("en-US", { hour12: false, minute: "2-digit", second: "2-digit" });

const PIPELINE = [
  { name: "Household", detail: "Exposure history from a fixed-memory sharded store: caps, cooldowns, fatigue." },
  { name: "Scan and score", detail: "Buckets pre-sorted by each bid's ceiling. CPC and CPA bids are valued with the online FTRL model; exact pruning stops early." },
  { name: "Exact pod", detail: "Multiple-choice knapsack DP: most valuable set within the break, one ad per competing category." },
  { name: "VCG prices", detail: "Each auction winner pays the value it displaces, found by solving the pod again without it." },
  { name: "Programmatic", detail: "Leftover time: prefetched bids bought ahead of the break, or a live call with a deadline." },
  { name: "VAST 4.2", detail: "Ordered, priced pod back to the player or stitcher. Outcomes feed the model and the pacer." },
];

export default function Overview() {
  const { data: series } = usePoll(api.series, 2000);
  const { data: state } = usePoll(api.state, 2000);
  const pts = series?.points ?? [];
  const last = pts[pts.length - 1];
  const window = (k: keyof (typeof pts)[number]) => pts.slice(-60).map((p) => p[k] as number);
  const avg = (k: keyof (typeof pts)[number], n = 15) => {
    const xs = pts.slice(-n).filter((p) => k === "qps" || p.qps > 0).map((p) => p[k] as number);
    return xs.length ? xs.reduce((a, b) => a + b, 0) / xs.length : 0;
  };
  const x = pts.map((p) => p.t);
  const totalQps = pts.reduce((a, p) => a + p.qps, 0);
  const prefetchShare = pts.length > 5 && totalQps > 0 ? (100 * pts.reduce((a, p) => a + p.prefetch_hits_per_s, 0)) / totalQps : null;
  const events = Object.entries(state?.events ?? {});

  return (
    <>
      <PageHeader
        title="Live overview"
        lead="A simulated live game runs against this engine around the clock. Viewers ask for ad breaks, each break is decided and priced in microseconds, the response model learns from what viewers do, and the pacer keeps every budget on plan."
      />

      <Intro />

      <div className="grid grid-cols-2 gap-3 md:grid-cols-3 2xl:grid-cols-6">
        <Kpi label="Breaks per sec" value={last ? fmt.num(avg("qps"), 0) : "..."} hint="15 s average" spark={window("qps")} help="Ad breaks requested by viewers each second. The spikes are the moments the game cuts to commercial." />
        <Kpi label="Paid fill" value={last ? fmt.pct(avg("fill")) : "..."} hint="break time sold" spark={window("fill")} tone="good" help="Share of break time filled with paid ads. The rest goes to house promos or, worst case, a slate." />
        <Kpi label="Revenue per 1k" value={last ? fmt.usd(avg("rpm")) : "..."} hint="breaks, USD" spark={window("rpm")} tone="violet" help="What advertisers paid per thousand ad breaks, at second-price (VCG) rates." />
        <Kpi label="p99 latency" value={last ? fmt.ms(last.p99_ms) : "..."} hint="slowest 1%" spark={window("p99_ms")} tone="warn" help="99% of breaks were answered faster than this, including any live bid call. Players give up after about 500 ms." />
        <Kpi label="Model AUC" value={last ? last.auc.toFixed(3) : "..."} hint="ranking quality" spark={window("auc")} tone="info" help="How well the response model ranks ads: 0.5 is a coin flip, 1.0 is perfect. Measured on the last 20,000 outcomes." />
        <Kpi label="From prefetch" value={prefetchShare != null ? fmt.pct(prefetchShare) : "..."} hint="of breaks, last 5 min" spark={window("prefetch_hits_per_s")} tone="accent" help="Breaks filled from demand bought before the break started. It spikes with each commercial break, when bidding live would time out." />
      </div>

      <div className="mt-4 grid gap-4 xl:grid-cols-3">
        <Card title="Breaks per second" subtitle="last five minutes" className="xl:col-span-2">
          {pts.length > 2 ? (
            <LineChart
              ariaLabel="Breaks per second over the last five minutes"
              x={x}
              xFormat={clock}
              yFormat={(v) => fmt.num(v, 0)}
              series={[{ key: "qps", label: "breaks per second", color: "var(--accent)", values: pts.map((p) => p.qps), area: true }]}
            />
          ) : (
            <Empty>Waiting for the first seconds of traffic</Empty>
          )}
        </Card>
        <Card title="Live events" subtitle="concurrent streams from the LEAP report">
          {events.length ? (
            <ul className="space-y-4">
              {events.map(([id, e]) => {
                const total = e.sstreams + e.cstreams;
                return (
                  <li key={id}>
                    <div className="flex items-baseline justify-between">
                      <span className="text-sm text-ink">{id.replace(/^evt-/, "").replace(/-/g, " ")}</span>
                      <span className="num text-sm text-ink">{fmt.compact(total)}</span>
                    </div>
                    <div className="mt-1.5 flex h-1.5 overflow-hidden rounded-full bg-white/[0.06]">
                      <div style={{ width: `${(100 * e.sstreams) / (total || 1)}%`, background: "var(--accent)" }} />
                      <div style={{ width: `${(100 * e.cstreams) / (total || 1)}%`, background: "var(--info)" }} />
                    </div>
                    <div className="num mt-1 flex justify-between text-[11px] text-faint">
                      <span>server side {fmt.compact(e.sstreams)}</span>
                      <span>client side {fmt.compact(e.cstreams)}</span>
                    </div>
                  </li>
                );
              })}
            </ul>
          ) : (
            <Empty>No concurrency report yet</Empty>
          )}
          {state && (
            <div className="mt-5 space-y-2 border-t border-line pt-4 text-xs">
              <Row label="Bundles waiting in the prefetch cache" value={fmt.int(state.cache_bundles)} />
              <Row label="Share of breaks that need programmatic" value={fmt.pct(state.need_rate * 100)} />
            </div>
          )}
        </Card>
      </div>

      <div className="mt-4 grid gap-4 lg:grid-cols-2">
        <Card title="Who filled the break" subtitle="paid share of break time, and the programmatic part of it">
          {pts.length > 2 ? (
            <LineChart
              ariaLabel="Paid and programmatic share of break time"
              x={x}
              xFormat={clock}
              yMax={100}
              yFormat={(v) => `${v.toFixed(0)}%`}
              series={[
                { key: "fill", label: "paid", color: "var(--good)", values: pts.map((p) => (p.qps > 0 ? p.fill : null)), area: true },
                { key: "prog", label: "programmatic", color: "var(--info)", values: pts.map((p) => (p.qps > 0 ? p.programmatic : null)) },
              ]}
            />
          ) : (
            <Empty>Waiting for traffic</Empty>
          )}
        </Card>
        <Card title="Revenue per 1,000 breaks" subtitle="VCG prices actually paid, USD">
          {pts.length > 2 ? (
            <LineChart
              ariaLabel="Revenue per thousand breaks"
              x={x}
              xFormat={clock}
              yFormat={(v) => `$${v.toFixed(0)}`}
              series={[{ key: "rpm", label: "revenue per 1k breaks", color: "var(--violet)", values: pts.map((p) => (p.qps > 0 ? p.rpm : null)), area: true }]}
            />
          ) : (
            <Empty>Waiting for traffic</Empty>
          )}
        </Card>
      </div>

      <Card
        className="mt-4"
        title={<span className="inline-flex items-center gap-2">How one break is decided <Hint>Every stage runs inside one request on one core, with no locks on the request path. The whole decision usually takes 10 to 25 microseconds.</Hint></span>}
        subtitle="in order, for every request"
      >
        <ol className="grid gap-3 md:grid-cols-3 xl:grid-cols-6">
          {PIPELINE.map((s, i) => (
            <li key={s.name} className="relative rounded-xl border border-line bg-bg/50 p-3.5">
              <div className="num text-[11px] text-faint">0{i + 1}</div>
              <div className="mt-1 flex items-center gap-1.5 text-sm font-medium text-ink">
                {s.name}
                {i < PIPELINE.length - 1 && <ArrowRight className="hidden h-3.5 w-3.5 text-faint xl:inline" />}
              </div>
              <p className="mt-1.5 text-xs leading-relaxed text-muted">{s.detail}</p>
            </li>
          ))}
        </ol>
      </Card>

      {state && (
        <div className="mt-4 grid gap-4 md:grid-cols-3">
          <Card title="Demand path">
            <div className="space-y-2 text-xs">
              <Row label="Live bid calls" value={fmt.int(state.live_calls)} />
              <Row label="Timed out" value={fmt.int(state.live_timeouts)} />
              <Row label="Shed before calling (queue full)" value={fmt.int(state.live_shed)} />
              <Row label="Served from prefetch" value={fmt.int(state.cache_hits)} />
            </div>
          </Card>
          <Card title="Break time, all time">
            <div className="space-y-3 text-xs">
              {(
                [
                  ["Paid", state.paid_seconds, "good"],
                  ["Programmatic (part of paid)", state.programmatic_seconds, "info"],
                  ["House promos", state.house_seconds, "warn"],
                  ["Slate", state.slate_seconds, "bad"],
                ] as const
              ).map(([k, v, tone]) => (
                <div key={k}>
                  <div className="mb-1 flex justify-between"><span className="text-muted">{k}</span><span className="num text-ink">{fmt.pct((100 * v) / (state.pod_seconds || 1))}</span></div>
                  <Meter value={v} max={state.pod_seconds} tone={tone} />
                </div>
              ))}
            </div>
          </Card>
          <Card title="Totals">
            <div className="space-y-2 text-xs">
              <Row label="Breaks decided" value={fmt.int(state.pods)} />
              <Row label="Revenue booked" value={fmt.usd(state.revenue_usd)} />
              <Row label="Median latency" value={fmt.ms(state.p50_ms)} />
              <Row label="Prefetch calls" value={fmt.int(state.prefetch_calls)} />
            </div>
          </Card>
        </div>
      )}
    </>
  );
}

function Intro() {
  const [hidden, setHidden] = useState(() => localStorage.getItem("bs-intro-hidden") === "1");
  if (hidden) return null;
  return (
    <div className="relative mb-5 overflow-hidden rounded-2xl border border-accent/30 bg-accent/[0.06] p-5 pr-12">
      <button
        aria-label="Hide introduction"
        onClick={() => { localStorage.setItem("bs-intro-hidden", "1"); setHidden(true); }}
        className="absolute right-3 top-3 rounded-md p-1 text-muted hover:text-ink"
      >
        <X className="h-4 w-4" />
      </button>
      <div className="text-[11px] font-medium uppercase tracking-[0.1em] text-accent">New here?</div>
      <p className="mt-1.5 max-w-3xl text-sm leading-relaxed text-ink">
        BreakStorm decides which ads play in every commercial break of a live stream, in about 11 microseconds each: it predicts
        who will respond, picks the best set of ads, charges fair second prices and keeps budgets on pace. Everything on this page
        is the real engine running against a simulated live game. Built by Giridhar Achuthananda.
      </p>
      <div className="mt-3 flex flex-wrap gap-2 text-xs">
        <a href="#/auction" className="rounded-lg bg-accent px-3 py-1.5 font-medium text-white hover:brightness-110">Run an auction</a>
        <a href="#/campaigns" className="rounded-lg border border-line bg-panel px-3 py-1.5 text-muted hover:text-ink">See campaign results</a>
        <a href="#/home" className="rounded-lg border border-line bg-panel px-3 py-1.5 text-muted hover:text-ink">About the project</a>
      </div>
    </div>
  );
}

function Row({ label, value }: { label: string; value: string }) {
  return (
    <div className="flex items-baseline justify-between gap-4">
      <span className="text-muted">{label}</span>
      <span className="num text-ink">{value}</span>
    </div>
  );
}
