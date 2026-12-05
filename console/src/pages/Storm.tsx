import { api } from "../lib/api";
import { useOnce } from "../lib/hooks";
import { fmt } from "../lib/format";
import { Card, Empty, PageHeader } from "../components/ui";
import { LineChart } from "../components/LineChart";

type Point = { t: number; target: number; done: number; paid_pct: number; p99_ms: number; p50_ms: number; late: number; rev_per_1k: number };
type StormData = {
  storm_window: [number, number];
  announce_at: number;
  plan: { need_rate: number; bundles_planned: number; cohorts: number; window_s: number; streams: number };
  live_only: Point[];
  prefetch: Point[];
  median: Record<"live_only" | "prefetch", Record<string, number>>;
  runs: Record<"live_only" | "prefetch", { paid_fill_pct: number[]; late_pods: number[] }>;
  n_runs: number;
};

const STEPS = [
  ["Warning", "The live feed reports how many streams are watching (LEAP concurrent streams) and that a break starts in 12 seconds."],
  ["Forecast", "The server replays a sample of recent requests through direct-sold decisioning as of the break's start, without recording anything, to see how many breaks will come up short and for which audiences."],
  ["Buy ahead", "It buys bids in bulk, 20 breaks per call, spread evenly over the warning. Bulk calls cost the bidder far less than one call per viewer."],
  ["Serve", "When the rush arrives, most breaks are filled from the cache in about a millisecond. When the bid queue is already full, new live calls are skipped instead of piling on."],
];

export default function Storm() {
  const { data, error } = useOnce(() => api.static<StormData>("storm.json"));
  if (error) return <Empty>Could not load the experiment data</Empty>;
  if (!data) return <Empty>Loading</Empty>;
  const x = data.live_only.map((p) => p.t);
  const m = data.median;
  const bands = [{ from: data.storm_window[0], to: data.storm_window[1] + 1, label: "break" }];
  const markers = [{ at: data.announce_at, label: "warning" }];
  const rows: [string, string, string][] = [
    ["Paid share of break time", fmt.pct(m.live_only.paid_fill_pct), fmt.pct(m.prefetch.paid_fill_pct)],
    ["Revenue per 1,000 breaks", fmt.usd(m.live_only.revenue_per_1k_pods), fmt.usd(m.prefetch.revenue_per_1k_pods)],
    ["Breaks answered after 500 ms (slate)", fmt.int(m.live_only.late_pods), fmt.int(m.prefetch.late_pods)],
    ["Worst one-second p99", fmt.ms(m.live_only.worst_p99_ms), fmt.ms(m.prefetch.worst_p99_ms)],
    ["Live bid calls / timed out", `${fmt.int(m.live_only.live_calls)} / ${fmt.int(m.live_only.live_timeouts)}`, `${fmt.int(m.prefetch.live_calls)} / ${fmt.int(m.prefetch.live_timeouts)}`],
    ["Breaks served from prefetch", fmt.int(m.live_only.cache_hits), fmt.int(m.prefetch.cache_hits)],
  ];
  return (
    <>
      <PageHeader
        title="Break storm"
        lead="When a live game cuts to commercial, every viewer asks for an ad break within a few seconds. Bidders have finite capacity, so bidding live for every viewer turns into timeouts and unsold time. Same traffic, same bidder, run both ways over real HTTP: 400 breaks per second, then 2,500 per second for eight seconds, against a bidder that answers about 620 calls per second."
      />
      <div className="grid gap-4 xl:grid-cols-[1fr_380px]">
        <Card title={`During the break, median of ${data.n_runs} runs`}>
          <div className="overflow-x-auto">
            <table className="w-full text-sm">
              <thead className="text-xs text-faint">
                <tr className="border-b border-line">
                  <th className="py-2 text-left font-medium" />
                  <th className="py-2 text-right font-medium">Bid live only</th>
                  <th className="py-2 text-right font-medium">Prefetch</th>
                </tr>
              </thead>
              <tbody>
                {rows.map(([k, a, b]) => (
                  <tr key={k} className="border-b border-line/60">
                    <td className="py-2.5 text-muted">{k}</td>
                    <td className="num py-2.5 text-right text-ink">{a}</td>
                    <td className="num py-2.5 text-right font-medium text-good">{b}</td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
          <p className="mt-3 text-xs leading-relaxed text-faint">
            Paid share per run: live only {data.runs.live_only.paid_fill_pct.map((v) => fmt.pct(v)).join(", ")}; prefetch {data.runs.prefetch.paid_fill_pct.map((v) => fmt.pct(v)).join(", ")}.
            The lowest prefetch run had a 0.8 second stall of the whole shared VM mid-break. The charts show one run.
          </p>
        </Card>
        <Card title="How prefetch works">
          <ol className="space-y-3">
            {STEPS.map(([k, v], i) => (
              <li key={k} className="flex gap-3">
                <span className="num mt-0.5 grid h-5 w-5 shrink-0 place-items-center rounded-md bg-accent/15 text-[11px] text-accent">{i + 1}</span>
                <div><div className="text-sm font-medium text-ink">{k}</div><p className="mt-0.5 text-xs leading-relaxed text-muted">{v}</p></div>
              </li>
            ))}
          </ol>
          <div className="num mt-4 grid grid-cols-2 gap-2 border-t border-line pt-3 text-xs text-muted">
            <span>forecast need</span><span className="text-right text-ink">{fmt.pct(data.plan.need_rate * 100)}</span>
            <span>bundles planned</span><span className="text-right text-ink">{fmt.int(data.plan.bundles_planned)}</span>
            <span>audience cohorts</span><span className="text-right text-ink">{data.plan.cohorts}</span>
          </div>
        </Card>
      </div>
      <div className="mt-4 grid gap-4 lg:grid-cols-2">
        <Card title="Paid share of break time" subtitle="per second">
          <LineChart
            ariaLabel="Paid share of break time per second, live only against prefetch"
            x={x}
            yMax={100}
            yFormat={(v) => `${v.toFixed(0)}%`}
            xFormat={(v) => `${v.toFixed(0)}s`}
            bands={bands}
            markers={markers}
            series={[
              { key: "live", label: "bid live only", color: "var(--muted)", values: data.live_only.map((p) => p.paid_pct), dashed: true },
              { key: "pre", label: "prefetch", color: "var(--good)", values: data.prefetch.map((p) => p.paid_pct), area: true },
            ]}
          />
        </Card>
        <Card title="p99 response time" subtitle="per second, from when each request was due">
          <LineChart
            ariaLabel="p99 response time per second"
            x={x}
            yMax={1000}
            yFormat={(v) => `${v.toFixed(0)}`}
            xFormat={(v) => `${v.toFixed(0)}s`}
            bands={bands}
            markers={markers}
            series={[
              { key: "live", label: "bid live only, ms", color: "var(--muted)", values: data.live_only.map((p) => p.p99_ms), dashed: true },
              { key: "pre", label: "prefetch, ms", color: "var(--good)", values: data.prefetch.map((p) => p.p99_ms) },
            ]}
          />
        </Card>
      </div>
    </>
  );
}
