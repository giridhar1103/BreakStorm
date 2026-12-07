import { useEffect, useMemo, useRef, useState } from "react";
import { Search, X } from "lucide-react";
import { api, type CampaignRow } from "../lib/api";
import { usePoll } from "../lib/hooks";
import { fmt, metroName } from "../lib/format";
import { Badge, Card, Empty, Hint, Kpi, PageHeader, Segmented, Sparkline } from "../components/ui";

type Filter = "all" | "fixed" | "cpm" | "cpc" | "cpa";
type Sort = "spend" | "impressions" | "rate" | "target" | "pace";

const BUYS: Record<string, string> = { fixed: "Fixed deal", cpm: "CPM auction", cpc: "Cost per click", cpa: "Target cost per action" };
const TONE: Record<string, "warn" | "accent" | "good" | "violet"> = { fixed: "warn", cpm: "accent", cpc: "good", cpa: "violet" };

// What the advertiser actually paid per unit they buy in, next to what they bid.
function achieved(c: CampaignRow) {
  if (c.bid_type === "cpc" || c.bid_type === "cpa") {
    if (c.responses === 0) return null;
    return { value: c.spent / c.responses, label: c.bid_type === "cpc" ? "per click" : "per action" };
  }
  if (c.impressions === 0) return null;
  return { value: (1000 * c.spent) / c.impressions, label: "CPM" };
}

function pacingStatus(c: CampaignRow, frac: number): { label: string; tone: "good" | "warn" | "info" | "muted" } {
  if (c.budget <= 0) return { label: "no budget cap", tone: "muted" };
  if (c.spent >= c.budget * 0.999) return { label: "budget spent", tone: "muted" };
  const target = c.budget * frac;
  if (target < 0.5) return { label: "starting", tone: "muted" };
  const ratio = c.spent / target;
  if (ratio > 1.2) return { label: "ahead of plan", tone: "warn" };
  if (ratio < 0.5) return { label: "behind plan", tone: "info" };
  return { label: "on plan", tone: "good" };
}

export default function Campaigns() {
  const { data } = usePoll(api.campaigns, 3000);
  const history = useRef(new Map<string, number[]>());
  const [, force] = useState(0);
  const [filter, setFilter] = useState<Filter>("all");
  const [sort, setSort] = useState<Sort>("spend");
  const [search, setSearch] = useState("");
  const [open, setOpen] = useState<string | null>(null);

  useEffect(() => {
    if (!data) return;
    for (const c of data.campaigns) {
      const h = history.current.get(c.id) ?? [];
      if (!h.length || h[h.length - 1] !== c.spent || h.length < 2) h.push(c.spent);
      if (h.length > 80) h.shift();
      history.current.set(c.id, h);
    }
    force((n) => n + 1);
  }, [data]);

  const all = data?.campaigns ?? [];
  const frac = data?.flight_frac ?? 0;
  const rows = useMemo(() => {
    const s = search.toLowerCase();
    const rs = all.filter((c) => (filter === "all" || c.bid_type === filter) && (!s || `${c.advertiser} ${c.id} ${c.category}`.toLowerCase().includes(s)));
    const key: Record<Sort, (c: CampaignRow) => number> = {
      spend: (c) => -c.spent,
      impressions: (c) => -c.impressions,
      rate: (c) => -(c.impressions ? c.responses / c.impressions : 0),
      target: (c) => {
        const a = achieved(c);
        return a && (c.bid_type === "cpc" || c.bid_type === "cpa") ? a.value / c.bid : 9;
      },
      pace: (c) => (c.bid_type === "fixed" ? 9 : c.pace),
    };
    return rs.slice().sort((a, b) => key[sort](a) - key[sort](b));
  }, [all, filter, sort, search]);

  const delivering = all.filter((c) => c.impressions > 0).length;
  const impressions = all.reduce((a, c) => a + c.impressions, 0);
  const responses = all.reduce((a, c) => a + c.responses, 0);
  const perf = all.filter((c) => (c.bid_type === "cpc" || c.bid_type === "cpa") && c.responses >= 5);
  const underTarget = perf.filter((c) => (achieved(c)?.value ?? Infinity) <= c.bid).length;
  const selected = all.find((c) => c.id === open) ?? null;

  return (
    <>
      <PageHeader
        title="Campaigns"
        lead="What each advertiser gets today: where their ads ran, how often viewers responded, what they paid against what they bid, and whether their budget is on pace to last the day. Click a campaign for its targeting and outcomes."
      />
      <div className="grid grid-cols-2 gap-3 lg:grid-cols-4">
        <Kpi label="Delivering" value={fmt.int(delivering)} hint={`of ${all.length} campaigns`} tone="accent" />
        <Kpi label="Impressions today" value={fmt.compact(impressions)} hint="ads that ran" tone="info" />
        <Kpi label="Responses" value={fmt.compact(responses)} hint={impressions ? `${fmt.pct((100 * responses) / impressions, 2)} of impressions` : "clicks and actions"} tone="good" />
        <Kpi label="At or under target" value={perf.length ? `${underTarget} / ${perf.length}` : "..."} hint="CPC and CPA campaigns" tone="violet" />
      </div>

      {data && (
        <div className="mt-3 flex flex-wrap items-center gap-2 text-xs text-muted">
          <span>Auction:</span>
          <Badge tone={data.auction === "vcg" ? "accent" : "warn"}>{data.auction === "vcg" ? "second price (VCG)" : "first price"}</Badge>
          {data.auction === "first_price" && <Badge tone={data.bid_shading ? "good" : "muted"}>{data.bid_shading ? "bidders learn to shade" : "bidders bid full value"}</Badge>}
          <Hint>Under VCG every winner pays the value it displaced, so bidding true value is best. Under first price a winner pays its own bid; when shading is on, each campaign runs a small bandit that learns what share of its value to bid. The format can be switched while serving, through an approved change in Agent ops.</Hint>
        </div>
      )}

      {data && data.holdout > 0 && (
        <div className="mt-3 grid gap-3 rounded-2xl border border-line bg-panel px-4 py-3 sm:grid-cols-[auto_1fr] sm:items-center">
          <div>
            <div className="text-[11px] uppercase tracking-[0.08em] text-faint">Caused by the ads</div>
            <div className="num text-2xl text-ink">{data.lift.share == null ? "measuring" : fmt.pct(data.lift.share * 100, 0)}</div>
          </div>
          <p className="text-xs leading-relaxed text-muted">
            {fmt.pct(data.holdout * 100, 0)} of households are held out of each campaign. When one would have seen an ad, the engine
            serves the runner-up and logs a ghost, so conversions among people who saw the ad can be compared with people who would have.
            {data.lift.share != null && data.lift.attributed_conversions > 0 && (
              <> Of {fmt.int(data.lift.attributed_conversions)} conversions that last-touch attribution would credit to ads, about{" "}
                <span className="num text-ink">{fmt.int(Math.max(0, data.lift.incremental_conversions))}</span> happened because of them.</>
            )}
            {data.lift.true_share != null && <> The simulation's hidden true share is <span className="num text-ink">{fmt.pct(data.lift.true_share * 100, 0)}</span>.</>}
          </p>
        </div>
      )}

      <div className="mt-3 rounded-2xl border border-line bg-panel px-4 py-3">
        <div className="mb-1.5 flex flex-wrap justify-between gap-2 text-xs">
          <span className="text-muted">Today <span className="text-faint">(a day is compressed to {Math.round((data?.flight_s ?? 3600) / 60)} minutes in this demo; budgets reset when it ends)</span></span>
          <span className="num text-ink">{(frac * 100).toFixed(0)}% through the day</span>
        </div>
        <div className="h-1.5 overflow-hidden rounded-full bg-white/[0.06]"><div className="h-full rounded-full bg-violet" style={{ width: `${frac * 100}%` }} /></div>
      </div>

      <Card
        className="mt-4"
        title="All campaigns"
        subtitle={`${rows.length} shown`}
        right={
          <div className="flex flex-wrap items-center gap-2">
            <div className="relative">
              <Search className="pointer-events-none absolute left-2 top-1.5 h-3.5 w-3.5 text-faint" />
              <input aria-label="Search campaigns" placeholder="Advertiser or category" value={search} onChange={(e) => setSearch(e.target.value)} className="w-44 rounded-lg border border-line bg-bg py-1 pl-7 pr-2 text-xs text-ink placeholder:text-faint" />
            </div>
            <Segmented value={filter} onChange={setFilter} options={[{ value: "all", label: "All" }, { value: "fixed", label: "Fixed" }, { value: "cpm", label: "CPM" }, { value: "cpc", label: "CPC" }, { value: "cpa", label: "CPA" }]} />
            <label className="flex items-center gap-1.5 text-xs text-muted">
              Sort
              <select value={sort} onChange={(e) => setSort(e.target.value as Sort)} className="rounded-lg border border-line bg-bg px-2 py-1 text-xs text-ink">
                <option value="spend">Spend</option>
                <option value="impressions">Impressions</option>
                <option value="rate">Response rate</option>
                <option value="target">Best against target</option>
                <option value="pace">Most throttled</option>
              </select>
            </label>
          </div>
        }
      >
        {!data ? (
          <Empty>Loading</Empty>
        ) : (
          <div className="max-h-[680px] overflow-auto">
            <table className="w-full min-w-[860px] text-left text-xs">
              <thead className="sticky top-0 z-[1] bg-panel text-faint">
                <tr className="border-b border-line">
                  <th className="py-2 pr-3 font-medium">Campaign</th>
                  <th className="py-2 pr-3 font-medium">Buys by</th>
                  <th className="py-2 pr-3 text-right font-medium">Impressions</th>
                  <th className="py-2 pr-3 text-right font-medium">Response rate</th>
                  <th className="py-2 pr-3 text-right font-medium">Paid <Hint>What the advertiser actually paid per unit they buy in: per click for CPC, per action for CPA, per thousand impressions otherwise. Under second-price rules this sits at or below the bid.</Hint></th>
                  <th className="w-[22%] py-2 pr-3 font-medium">Budget today</th>
                  <th className="py-2 pr-3 font-medium">Pacing</th>
                </tr>
              </thead>
              <tbody>
                {rows.map((c) => {
                  const a = achieved(c);
                  const st = pacingStatus(c, frac);
                  const target = c.budget * frac;
                  return (
                    <tr key={c.id} onClick={() => setOpen(c.id)} className="cursor-pointer border-b border-line/50 hover:bg-white/[0.02]">
                      <td className="py-2.5 pr-3">
                        <button className="text-left" onClick={(e) => { e.stopPropagation(); setOpen(c.id); }}>
                          <div className="text-ink hover:text-accent">{c.advertiser}</div>
                          <div className="num text-[11px] text-faint">{c.id} · {fmt.label(c.category)}</div>
                        </button>
                      </td>
                      <td className="py-2.5 pr-3"><Badge tone={TONE[c.bid_type]}>{c.bid_type.toUpperCase()}</Badge> <span className="num ml-1 text-muted">{fmt.usd(c.bid)}</span></td>
                      <td className="num py-2.5 pr-3 text-right text-ink">{fmt.int(c.impressions)}</td>
                      <td className="num py-2.5 pr-3 text-right text-muted">{c.impressions ? fmt.pct((100 * c.responses) / c.impressions, 2) : ""}</td>
                      <td className="num py-2.5 pr-3 text-right">
                        {a ? <span className={c.bid_type !== "fixed" && a.value <= c.bid ? "text-good" : "text-ink"}>{fmt.usd(a.value)}</span> : <span className="text-faint">n/a</span>}
                        {a && <div className="text-[10px] text-faint">{a.label}</div>}
                      </td>
                      <td className="py-2.5 pr-3">
                        {c.budget > 0 ? (
                          <>
                            <div className="relative h-2 rounded-full bg-white/[0.06]">
                              <div className="absolute inset-y-0 left-0 rounded-full bg-accent" style={{ width: `${Math.min(100, (100 * c.spent) / c.budget)}%` }} />
                              <div className="absolute -top-1 h-4 w-0.5 rounded bg-ink/80" style={{ left: `${Math.min(100, (100 * target) / c.budget)}%` }} title="where even delivery would be by now" />
                            </div>
                            <div className="num mt-1 flex justify-between text-[10px] text-faint"><span>{fmt.usd(c.spent)}</span><span>{fmt.usd(c.budget, 0)}</span></div>
                          </>
                        ) : (
                          <span className="num text-faint">{fmt.usd(c.spent)} spent, uncapped</span>
                        )}
                      </td>
                      <td className="py-2.5 pr-3">
                        <Badge tone={st.tone}>{st.label}</Badge>
                        {c.bid_type !== "fixed" && c.budget > 0 && <div className="num mt-1 text-[10px] text-faint">bidding at {(c.pace * 100).toFixed(0)}%</div>}
                        {c.bid_type !== "fixed" && data?.auction === "first_price" && c.shade < 1 && <div className="num text-[10px] text-warn">shading to {(c.shade * 100).toFixed(0)}% of value</div>}
                      </td>
                    </tr>
                  );
                })}
              </tbody>
            </table>
          </div>
        )}
      </Card>

      <Card className="mt-4" title="How pacing works">
        <div className="grid gap-4 text-xs leading-relaxed text-muted md:grid-cols-2">
          <div className="space-y-2">
            <p>Every second, for each auction campaign with a budget, the pacer compares the rate that would spend the rest of the budget evenly over the rest of the day with the rate the campaign is actually spending at, and scales its bids by the square root of that ratio, at most 25% up or 20% down per step.</p>
            <p>A throttled campaign still competes, just less often. Fixed-price deals are never paced.</p>
          </div>
          <pre className="num overflow-x-auto rounded-lg border border-line bg-bg p-3 text-[11px] leading-5 text-ink">{`wanted = budget left / time left
rate   = 0.7 * rate + 0.3 * spend this second
step   = sqrt(wanted / rate), kept to 0.8 .. 1.25
bid multiplier = clamp(multiplier * step, 0.02, 1)`}</pre>
        </div>
      </Card>

      {selected && <Drawer c={selected} frac={frac} spend={history.current.get(selected.id) ?? []} onClose={() => setOpen(null)} />}
    </>
  );
}

function Drawer({ c, frac, spend, onClose }: { c: CampaignRow; frac: number; spend: number[]; onClose: () => void }) {
  useEffect(() => {
    const on = (e: KeyboardEvent) => e.key === "Escape" && onClose();
    window.addEventListener("keydown", on);
    return () => window.removeEventListener("keydown", on);
  }, [onClose]);
  const a = achieved(c);
  const st = pacingStatus(c, frac);
  const perf = c.bid_type === "cpc" || c.bid_type === "cpa";
  return (
    <div className="fixed inset-0 z-50" role="dialog" aria-modal="true" aria-label={`${c.advertiser} campaign details`}>
      <button aria-label="Close" className="absolute inset-0 bg-black/60" onClick={onClose} />
      <aside className="absolute inset-y-0 right-0 w-full max-w-md overflow-y-auto border-l border-line bg-panel p-6 shadow-2xl">
        <div className="flex items-start justify-between gap-4">
          <div>
            <div className="text-[11px] uppercase tracking-[0.08em] text-faint">{fmt.label(c.category)}</div>
            <h2 className="mt-1 text-lg font-semibold text-ink">{c.advertiser}</h2>
            <div className="num text-xs text-faint">{c.id}</div>
          </div>
          <button onClick={onClose} className="rounded-md p-1 text-muted hover:text-ink" aria-label="Close details"><X className="h-5 w-5" /></button>
        </div>

        <div className="mt-5 grid grid-cols-2 gap-3">
          <Box label="Buys by" value={BUYS[c.bid_type]} />
          <Box label={perf ? (c.bid_type === "cpc" ? "Bid per click" : "Target per action") : "CPM"} value={fmt.usd(c.bid)} />
          <Box label="Impressions" value={fmt.int(c.impressions)} />
          <Box label="Response rate" value={c.impressions ? fmt.pct((100 * c.responses) / c.impressions, 2) : "n/a"} />
          <Box label={a ? `Paid ${a.label}` : "Paid"} value={a ? fmt.usd(a.value) : "n/a"} accent={!!a && perf && a.value <= c.bid} />
          <Box label="Spent today" value={c.budget > 0 ? `${fmt.usd(c.spent)} of ${fmt.usd(c.budget, 0)}` : fmt.usd(c.spent)} />
        </div>

        {perf && a && (
          <div className="mt-4 rounded-xl border border-line bg-bg/60 p-3 text-xs leading-relaxed text-muted">
            {a.value <= c.bid ? (
              <>Paying <span className="num text-good">{fmt.usd(a.value)}</span> {a.label} against a {c.bid_type === "cpa" ? "target" : "bid"} of <span className="num text-ink">{fmt.usd(c.bid)}</span>: second-price rules mean winners pay what the next best ad was worth, not their whole bid.</>
            ) : (
              <>Paying <span className="num text-warn">{fmt.usd(a.value)}</span> {a.label}, above the <span className="num text-ink">{fmt.usd(c.bid)}</span> {c.bid_type === "cpa" ? "target" : "bid"}. With few responses so far this is noisy; it also happens when the model overestimates this audience.</>
            )}
          </div>
        )}

        <div className="mt-5">
          <div className="mb-2 flex items-center justify-between text-xs">
            <span className="text-muted">Pacing</span>
            <Badge tone={st.tone}>{st.label}</Badge>
          </div>
          {c.bid_type !== "fixed" && c.budget > 0 ? (
            <p className="text-xs text-muted">Bidding at <span className="num text-ink">{(c.pace * 100).toFixed(0)}%</span> of its full bid so the budget lasts the day.</p>
          ) : (
            <p className="text-xs text-muted">{c.bid_type === "fixed" ? "Fixed deals deliver at their agreed price and are not paced." : "No budget cap."}</p>
          )}
          {spend.length > 2 && <div className="mt-3"><Sparkline values={spend} color="var(--accent)" w={360} h={48} /></div>}
          <div className="mt-1 text-[10px] text-faint">spend while this page has been open</div>
        </div>

        {c.bid_type !== "fixed" && c.shade < 1 && (
          <div className="mt-4 rounded-xl border border-warn/30 bg-warn/[0.06] p-3 text-xs leading-relaxed text-muted">
            First-price auction: this campaign has learned to bid <span className="num text-ink">{(c.shade * 100).toFixed(0)}%</span> of its value, keeping <span className="num text-good">{fmt.usd(c.surplus)}</span> of value today that a full bid would have handed over.
          </div>
        )}

        {c.lift.ghosts > 0 && (
          <div className="mt-4 rounded-xl border border-line p-3 text-xs leading-relaxed text-muted">
            <div className="mb-2 text-[11px] uppercase tracking-[0.08em] text-faint">Incrementality (holdout)</div>
            <div className="num mb-2 grid grid-cols-2 gap-2">
              <div>saw the ad: <span className="text-ink">{fmt.int(c.lift.exposed_conv)}</span> / {fmt.int(c.lift.exposed)} converted</div>
              <div>held out: <span className="text-ink">{fmt.int(c.lift.ghost_conv)}</span> / {fmt.int(c.lift.ghosts)} converted</div>
            </div>
            {c.lift.share != null && c.lift.lo != null && c.lift.hi != null ? (
              <>
                <div className="relative mb-1 h-2 rounded-full bg-line/40">
                  <div className="absolute h-full rounded-full bg-accent/40" style={{ left: `${Math.max(0, c.lift.lo) * 100}%`, width: `${(Math.min(1, c.lift.hi) - Math.max(0, c.lift.lo)) * 100}%` }} />
                  <div className="absolute top-[-2px] h-3 w-0.5 bg-accent" style={{ left: `${Math.min(1, Math.max(0, c.lift.share)) * 100}%` }} />
                  {c.lift.true_share != null && <div className="absolute top-[-3px] h-3.5 w-0.5 bg-ink" style={{ left: `${c.lift.true_share * 100}%` }} title="true share" />}
                </div>
                <p>
                  About <span className="num text-ink">{fmt.pct(c.lift.share * 100, 0)}</span> of this campaign's conversions are caused by the ad
                  (95% interval {fmt.pct(Math.max(-1, c.lift.lo) * 100, 0)} to {fmt.pct(c.lift.hi * 100, 0)}
                  {c.lift.true_share != null && <>, true value in the simulation {fmt.pct(c.lift.true_share * 100, 0)}</>}).
                </p>
              </>
            ) : (
              <p>Not enough conversions in the holdout yet for an estimate.</p>
            )}
          </div>
        )}

        <div className="mt-6 space-y-3 text-xs">
          <div className="text-[11px] uppercase tracking-[0.08em] text-faint">Targeting</div>
          <Line label="Audience">{c.targets.length ? c.targets.map((t) => <Badge key={t}>{fmt.label(t)}</Badge>) : <span className="text-muted">everyone</span>}</Line>
          <Line label="Markets">{c.markets.length ? <span className="text-ink">{c.markets.map(metroName).join(", ")}</span> : <span className="text-muted">national</span>}</Line>
          <Line label="Live event">{c.event ? <span className="text-ink">{c.event.replace(/^evt-/, "").replace(/-/g, " ")} only</span> : <span className="text-muted">any programming</span>}</Line>
          <Line label="Frequency cap">{c.cap ? <span className="text-ink">{c.cap} per household every {c.cap_window_s >= 3600 ? `${c.cap_window_s / 3600} h` : `${c.cap_window_s / 60} min`}</span> : <span className="text-muted">none</span>}</Line>
        </div>
        <a href="#/auction" onClick={onClose} className="mt-6 inline-flex rounded-lg border border-line px-3 py-1.5 text-xs text-muted hover:text-ink">See how it competes in the auction inspector</a>
      </aside>
    </div>
  );
}

function Box({ label, value, accent = false }: { label: string; value: string; accent?: boolean }) {
  return (
    <div className="rounded-xl border border-line bg-bg/50 px-3 py-2.5">
      <div className="text-[10px] uppercase tracking-[0.08em] text-faint">{label}</div>
      <div className={`num mt-1 text-sm ${accent ? "text-good" : "text-ink"}`}>{value}</div>
    </div>
  );
}

function Line({ label, children }: { label: string; children: React.ReactNode }) {
  return (
    <div className="flex gap-3">
      <span className="w-24 shrink-0 text-muted">{label}</span>
      <span className="flex flex-wrap gap-1">{children}</span>
    </div>
  );
}
