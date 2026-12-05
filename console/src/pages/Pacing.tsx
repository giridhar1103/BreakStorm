import { useEffect, useMemo, useRef, useState } from "react";
import { api, type PacingRow } from "../lib/api";
import { usePoll } from "../lib/hooks";
import { fmt } from "../lib/format";
import { Badge, Card, Empty, Kpi, PageHeader, Segmented, Sparkline } from "../components/ui";

type Sort = "behind" | "ahead" | "throttled" | "budget";

function status(r: PacingRow): { label: string; tone: "good" | "warn" | "bad" | "muted" | "info" } {
  if (r.spent >= r.budget * 0.999) return { label: "spent", tone: "muted" };
  if (r.target < 0.5) return { label: "starting", tone: "muted" };
  const ratio = r.spent / r.target;
  if (ratio > 1.2) return { label: "ahead", tone: "warn" };
  if (ratio < 0.5) return { label: "behind", tone: "info" };
  return { label: "on plan", tone: "good" };
}

export default function Pacing() {
  const { data } = usePoll(api.pacing, 3000);
  const history = useRef(new Map<string, number[]>());
  const [, force] = useState(0);
  const [sort, setSort] = useState<Sort>("throttled");

  useEffect(() => {
    if (!data) return;
    for (const r of data.rows) {
      const h = history.current.get(r.campaign) ?? [];
      h.push(r.spent);
      if (h.length > 60) h.shift();
      history.current.set(r.campaign, h);
    }
    force((n) => n + 1);
  }, [data]);

  const rows = useMemo(() => {
    const rs = (data?.rows ?? []).filter((r) => r.spent > 0 || r.target > 0.5);
    const key: Record<Sort, (r: PacingRow) => number> = {
      behind: (r) => r.spent / (r.target || 1),
      ahead: (r) => -(r.spent / (r.target || 1)),
      throttled: (r) => r.pace,
      budget: (r) => -r.budget,
    };
    return rs.slice().sort((a, b) => key[sort](a) - key[sort](b));
  }, [data, sort]);

  const all = data?.rows ?? [];
  const counts = all.reduce((acc, r) => ({ ...acc, [status(r).label]: (acc[status(r).label] ?? 0) + 1 }), {} as Record<string, number>);
  const throttled = all.filter((r) => r.pace < 0.9).length;
  const spent = all.reduce((a, r) => a + r.spent, 0);
  const budget = all.reduce((a, r) => a + r.budget, 0);

  return (
    <>
      <PageHeader
        title="Budget pacing"
        lead="Auction campaigns should spend their budget evenly across the flight, not in the first busy minutes. Every second the pacer compares the rate that would spend the rest of a budget evenly with the rate the campaign is actually spending at, and scales its bids up or down."
      />
      <div className="grid grid-cols-2 gap-3 lg:grid-cols-4">
        <Kpi label="On plan" value={fmt.int(counts["on plan"] ?? 0)} hint={`of ${all.length} paced campaigns`} tone="good" />
        <Kpi label="Throttled" value={fmt.int(throttled)} hint="bidding below 90% of their bid" tone="warn" />
        <Kpi label="Behind plan" value={fmt.int(counts["behind"] ?? 0)} hint="usually thin audiences" tone="info" />
        <Kpi label="Spent" value={fmt.usd(spent, 0)} hint={`of ${fmt.usd(budget, 0)} in budgets`} tone="violet" />
      </div>
      {data && data.flight_started > 0 && (
        <div className="mt-3 rounded-2xl border border-line bg-panel px-4 py-3">
          <div className="mb-1.5 flex flex-wrap justify-between gap-2 text-xs">
            <span className="text-muted">Flight progress <span className="text-faint">(daily budgets, with a day compressed to {Math.round(data.flight_s / 60)} minutes for the demo)</span></span>
            <span className="num text-ink">{Math.min(100, (100 * (data.now - data.flight_started)) / data.flight_s).toFixed(0)}% · {data.flights_completed} completed</span>
          </div>
          <div className="h-1.5 overflow-hidden rounded-full bg-white/[0.06]">
            <div className="h-full rounded-full bg-violet" style={{ width: `${Math.min(100, (100 * (data.now - data.flight_started)) / data.flight_s)}%` }} />
          </div>
        </div>
      )}
      <div className="mt-4 grid gap-4 xl:grid-cols-[1fr_340px]">
        <Card
          title="Campaigns"
          subtitle="bar: spend against budget; tick: where even delivery would be by now"
          right={<Segmented value={sort} onChange={setSort} options={[{ value: "throttled", label: "Throttled" }, { value: "ahead", label: "Ahead" }, { value: "behind", label: "Behind" }, { value: "budget", label: "Budget" }]} />}
        >
          {!data ? (
            <Empty>Loading</Empty>
          ) : rows.length === 0 ? (
            <Empty>No auction campaign has spent yet</Empty>
          ) : (
            <div className="max-h-[640px] overflow-auto">
              <table className="w-full text-left text-xs">
                <thead className="sticky top-0 bg-panel text-faint">
                  <tr className="border-b border-line">
                    <th className="py-2 pr-3 font-medium">Campaign</th>
                    <th className="w-[34%] py-2 pr-3 font-medium">Spend</th>
                    <th className="py-2 pr-3 text-right font-medium">Bid multiplier</th>
                    <th className="py-2 pr-3 font-medium">Recent spend</th>
                    <th className="py-2 pr-3 font-medium">Status</th>
                  </tr>
                </thead>
                <tbody>
                  {rows.map((r) => {
                    const s = status(r);
                    const h = history.current.get(r.campaign) ?? [];
                    return (
                      <tr key={r.campaign} className="border-b border-line/50">
                        <td className="py-2.5 pr-3">
                          <div className="text-ink">{r.advertiser}</div>
                          <div className="num text-[11px] text-faint">{r.campaign} · {r.bid_type.toUpperCase()}</div>
                        </td>
                        <td className="py-2.5 pr-3">
                          <div className="relative h-2 rounded-full bg-white/[0.06]">
                            <div className="absolute inset-y-0 left-0 rounded-full bg-accent" style={{ width: `${Math.min(100, (100 * r.spent) / r.budget)}%` }} />
                            <div className="absolute -top-1 h-4 w-0.5 rounded bg-ink/80" style={{ left: `${Math.min(100, (100 * r.target) / r.budget)}%` }} />
                          </div>
                          <div className="num mt-1 flex justify-between text-[11px] text-faint">
                            <span>{fmt.usd(r.spent)} spent</span>
                            <span>{fmt.usd(r.budget, 0)} budget</span>
                          </div>
                        </td>
                        <td className="num py-2.5 pr-3 text-right">
                          <span className={r.pace < 0.5 ? "text-warn" : r.pace < 0.9 ? "text-ink" : "text-muted"}>{(r.pace * 100).toFixed(0)}%</span>
                        </td>
                        <td className="py-2.5 pr-3">{h.length > 2 ? <Sparkline values={h} color="var(--accent)" w={90} h={26} /> : <span className="text-faint">collecting</span>}</td>
                        <td className="py-2.5 pr-3"><Badge tone={s.tone}>{s.label}</Badge></td>
                      </tr>
                    );
                  })}
                </tbody>
              </table>
            </div>
          )}
        </Card>
        <Card title="The controller">
          <div className="space-y-3 text-xs leading-relaxed text-muted">
            <p>Each second, for every auction campaign with a budget:</p>
            <pre className="num overflow-x-auto rounded-lg border border-line bg-bg p-3 text-[11px] leading-5 text-ink">{`wanted = budget left / time left
rate   = 0.7 * rate + 0.3 * spend this second
step   = sqrt(wanted / rate), kept to 0.8 .. 1.25
bid multiplier = clamp(multiplier * step, 0.02, 1)`}</pre>
            <p>The multiplier scales the campaign's value in the auction, so a throttled campaign still competes, just less often. Fixed-price deals are never paced.</p>
            <p>A first version adjusted on the gap between spend and an even line. It pushed every campaign to the floor in the first minute and had no way back once spend caught up. Controlling the rate fixed both.</p>
            <p>Recent autobidding benchmarks still find simple controllers like this hard to beat with learned pacers, and they are much easier to reason about during an incident.</p>
          </div>
        </Card>
      </div>
    </>
  );
}
