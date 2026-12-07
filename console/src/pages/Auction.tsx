import { useEffect, useMemo, useState } from "react";
import { Dices, Play, Search, Send } from "lucide-react";
import { api, openrtb, type Explanation, type ExplainRow, type PodQuery, type Verdict } from "../lib/api";
import { useOnce } from "../lib/hooks";
import { bidToReach, fmt, metroName, METROS } from "../lib/format";
import { Badge, Card, Empty, Hint, PageHeader, Segmented } from "../components/ui";

type Ctx = { segments: string[] };

const list = (xs: string[]) => xs.map(fmt.label).join(", ");

function toWin(r: ExplainRow) {
  if (r.beat_value_cpm == null) return "";
  const need = bidToReach(r.bid_type, r.beat_value_cpm, r.response, r.pace);
  if (!need || r.bid_type === "fixed") return "";
  return ` To take this slot it needs a bid above ${fmt.usd(need.amount)} ${need.unit} (now ${fmt.usd(r.bid)}).`;
}

const VERDICT: Record<Verdict, { label: string; tone: "good" | "accent" | "warn" | "muted" | "bad" | "info" | "violet"; why: (r: ExplainRow, c: Ctx) => string }> = {
  won: { label: "won", tone: "good", why: (r) => `slot ${r.slot}, pays ${fmt.usd(r.price_cpm)} CPM against a value of ${fmt.usd(r.value_cpm)}` },
  not_in_best_pod: { label: "best in bucket", tone: "info", why: () => "best of its category and length, but a more valuable combination filled the break" },
  outranked: {
    label: "outranked",
    tone: "warn",
    why: (r) => `lost its category to ${r.beaten_by_advertiser ?? r.beaten_by ?? "a higher bid"}${r.beat_value_cpm != null ? ` (worth ${fmt.usd(r.beat_value_cpm)} CPM)` : ""}.${toWin(r)}`,
  },
  below_floor: { label: "below floor", tone: "muted", why: (r) => `worth ${fmt.usd(r.value_cpm)} CPM, under the price floor` },
  wrong_event: { label: "other event", tone: "muted", why: (r) => `sold only against ${r.event ? r.event.replace(/^evt-/, "").replace(/-/g, " ") : "another live event"}` },
  audience: {
    label: "audience",
    tone: "muted",
    why: (r, c) => `targets ${r.targets?.length ? list(r.targets) : "other segments"}; this viewer is in ${c.segments.length ? list(c.segments) : "no segments"}`,
  },
  market: { label: "market", tone: "muted", why: (r) => `targets ${r.markets?.length ? r.markets.map(metroName).join(", ") : "other markets"}` },
  budget: { label: "budget", tone: "bad", why: () => "today's budget is spent" },
  frequency_cap: { label: "freq cap", tone: "violet", why: () => "this household already hit the campaign's frequency cap" },
  creative_cooldown: { label: "cooldown", tone: "violet", why: () => "this creative ran for this household recently" },
  holdout: { label: "holdout", tone: "accent", why: () => "would have won, but this household is in the campaign's holdout group, kept unexposed to measure lift" },
  duration: { label: "length", tone: "muted", why: () => "its length is not allowed in this break" },
};

const BID_COLOR: Record<string, string> = { fixed: "var(--warn)", cpm: "var(--accent)", cpc: "var(--good)", cpa: "var(--violet)" };

const FILTERS: { value: string; label: string }[] = [
  { value: "contenders", label: "Contenders" },
  { value: "won", label: "Won" },
  { value: "filtered", label: "Filtered out" },
  { value: "all", label: "All" },
];

const randomHousehold = () => `hh-${Math.floor(100000 + Math.random() * 900000)}`;

export default function Auction() {
  const { data: catalog } = useOnce(api.catalog);
  const [q, setQ] = useState<PodQuery>({ household: randomHousehold(), segments: ["sports_fan", "auto_intender"], metro: "501", pod_s: 120, live: false, floor: 0.3 });
  const [ex, setEx] = useState<Explanation | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);
  const [served, setServed] = useState(0);
  const [filter, setFilter] = useState("contenders");
  const [search, setSearch] = useState("");

  const segOptions = useMemo(() => (catalog?.segments ?? []).slice().sort(), [catalog]);

  const run = async (query = q) => {
    setBusy(true);
    setError(null);
    try {
      setEx(await api.explain(openrtb(query)));
    } catch (e) {
      setError(e instanceof Error ? e.message : String(e));
    } finally {
      setBusy(false);
    }
  };

  const serve = async () => {
    setBusy(true);
    try {
      await fetch("v1/pod?format=json", { method: "POST", body: JSON.stringify(openrtb(q)) });
      setServed((n) => n + 1);
    } finally {
      setBusy(false);
    }
    await run();
  };

  useEffect(() => {
    run();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  const winners = (ex?.rows ?? []).filter((r) => r.verdict === "won").sort((a, b) => (a.slot ?? 0) - (b.slot ?? 0));
  const rows = (ex?.rows ?? []).filter((r) => {
    const filtered = !["won", "not_in_best_pod", "outranked", "below_floor"].includes(r.verdict);
    if (filter === "won" && r.verdict !== "won") return false;
    if (filter === "contenders" && filtered) return false;
    if (filter === "filtered" && !filtered) return false;
    if (search) {
      const s = search.toLowerCase();
      return [r.advertiser, r.campaign, r.category, r.creative].some((v) => v.toLowerCase().includes(s));
    }
    return true;
  });
  const discount = ex && ex.decision.welfare_cpm > 0 ? 1 - ex.decision.revenue_cpm / ex.decision.welfare_cpm : 0;
  const total = ex?.rows.length ?? 0;
  const contenders = (ex?.rows ?? []).filter((r) => ["won", "not_in_best_pod", "outranked"].includes(r.verdict)).length;
  const bucketBest = (ex?.rows ?? []).filter((r) => ["won", "not_in_best_pod"].includes(r.verdict)).length;

  return (
    <>
      <PageHeader
        title="Auction inspector"
        lead="Run one ad break and see every decision behind it: which creatives were filtered and why, how CPC and CPA bids were valued with the response model, which combination the exact solver picked, and what each winner pays under VCG. Runs are dry runs unless you serve the break."
      />
      <div className="grid gap-4 xl:grid-cols-[320px_1fr]">
        <Card title="Viewer and break" subtitle="an OpenRTB 2.6 pod request">
          <div className="space-y-4 text-sm">
            <label className="block">
              <span className="mb-1 block text-xs text-muted">Household</span>
              <div className="flex gap-2">
                <input value={q.household} onChange={(e) => setQ({ ...q, household: e.target.value })} className="num w-full rounded-lg border border-line bg-bg px-2.5 py-1.5 text-sm text-ink" />
                <button title="New household" onClick={() => { setQ({ ...q, household: randomHousehold() }); setServed(0); }} className="rounded-lg border border-line px-2 text-muted hover:text-ink">
                  <Dices className="h-4 w-4" />
                </button>
              </div>
            </label>
            <label className="block">
              <span className="mb-1 block text-xs text-muted">Market</span>
              <select value={q.metro} onChange={(e) => setQ({ ...q, metro: e.target.value })} className="w-full rounded-lg border border-line bg-bg px-2.5 py-1.5 text-sm text-ink">
                {METROS.map(([code, name]) => <option key={code} value={code}>{name}</option>)}
              </select>
            </label>
            <div>
              <span className="mb-1 block text-xs text-muted">Break length</span>
              <Segmented value={String(q.pod_s)} options={["60", "90", "120", "180"].map((v) => ({ value: v, label: `${v}s` }))} onChange={(v) => setQ({ ...q, pod_s: +v })} />
            </div>
            <div>
              <span className="mb-1 block text-xs text-muted">Content</span>
              <Segmented value={q.live ? "live" : "vod"} options={[{ value: "vod", label: "Other" }, { value: "live", label: "Live game" }]} onChange={(v) => setQ({ ...q, live: v === "live" })} />
              <p className="mt-1.5 text-[11px] leading-snug text-faint">Live game breaks are mostly sold to fixed-price event sponsors; other programming is a pure auction.</p>
            </div>
            <label className="block">
              <span className="mb-1 flex justify-between text-xs text-muted">
                <span>Price floor <Hint>Minimum CPM per second of ad. A 30 second spot at 0.30 must be worth at least $9 CPM. Under VCG, the floor is also the price when nobody competes.</Hint></span>
                <span className="num text-ink">${q.floor.toFixed(2)}/s</span>
              </span>
              <input type="range" min={0} max={1.5} step={0.05} value={q.floor} onChange={(e) => setQ({ ...q, floor: +e.target.value })} className="w-full accent-[var(--accent)]" />
            </label>
            <div>
              <span className="mb-1.5 block text-xs text-muted">Audience segments</span>
              <div className="flex flex-wrap gap-1.5">
                {segOptions.map((s) => {
                  const on = q.segments.includes(s);
                  return (
                    <button
                      key={s}
                      aria-pressed={on}
                      onClick={() => setQ({ ...q, segments: on ? q.segments.filter((x) => x !== s) : [...q.segments, s] })}
                      className={`rounded-md px-2 py-0.5 text-[11px] ring-1 ring-inset transition-colors ${on ? "bg-accent/15 text-accent ring-accent/40" : "text-muted ring-line hover:text-ink"}`}
                    >
                      {fmt.label(s)}
                    </button>
                  );
                })}
              </div>
            </div>
            <div className="flex gap-2 pt-1">
              <button disabled={busy} onClick={() => run()} className="inline-flex flex-1 items-center justify-center gap-1.5 rounded-lg bg-accent px-3 py-2 text-sm font-medium text-white hover:brightness-110 disabled:opacity-60">
                <Play className="h-4 w-4" /> Run auction
              </button>
              <button disabled={busy} onClick={serve} title="Serve this break for real: the household's caps and fatigue change for the next run" className="inline-flex items-center gap-1.5 rounded-lg border border-line px-3 py-2 text-sm text-muted hover:text-ink disabled:opacity-60">
                <Send className="h-4 w-4" /> Serve
              </button>
            </div>
            {served > 0 && <p className="text-xs text-muted">Served {served} break{served > 1 ? "s" : ""} to {q.household}. Sponsors capped at once an hour drop out, and fatigue lowers predicted response.</p>}
          </div>
        </Card>

        <div className="min-w-0 space-y-4">
          {error && <div className="rounded-xl border border-bad/40 bg-bad/10 p-3 text-sm text-bad">{error}</div>}
          {!ex ? (
            <Empty>Running the first auction</Empty>
          ) : (
            <>
              <div className="grid grid-cols-2 gap-3 md:grid-cols-4">
                <Stat label="Revenue (VCG)" value={`${fmt.usd(ex.decision.revenue_cpm)}`} hint="sum of CPM prices paid" />
                <Stat label="Value to advertisers" value={fmt.usd(ex.decision.welfare_cpm)} hint="sum of CPM values" />
                <Stat label="Second-price discount" value={fmt.pct(discount * 100)} hint="value kept by winners" />
                <Stat label="Paid / break" value={`${ex.decision.paid_s} / ${ex.request.pod_s}s`} hint={`decided in ${ex.explain_us} µs, full scan`} />
              </div>

              <Card title="The break" subtitle="ordered by price; colour shows how each ad buys">
                <div className="flex h-12 overflow-hidden rounded-xl border border-line bg-bg">
                  {winners.map((w) => (
                    <div
                      key={w.creative}
                      title={`${w.advertiser} · ${w.category} · ${w.duration}s`}
                      className="flex min-w-0 items-center justify-center border-r-2 border-panel px-1 text-[11px] font-medium text-white"
                      style={{ width: `${(100 * w.duration) / ex.request.pod_s}%`, background: BID_COLOR[w.bid_type] }}
                    >
                      <span className="truncate">{w.advertiser}</span>
                    </div>
                  ))}
                  {ex.request.pod_s - ex.decision.paid_s > 0 && (
                    <div className="flex items-center justify-center text-[11px] text-faint" style={{ width: `${(100 * (ex.request.pod_s - ex.decision.paid_s)) / ex.request.pod_s}%` }}>
                      open: programmatic or house
                    </div>
                  )}
                </div>
                <div className="mt-2 flex flex-wrap gap-4 text-xs text-muted">
                  {Object.entries(BID_COLOR).map(([k, c]) => (
                    <span key={k} className="inline-flex items-center gap-1.5"><span className="h-2 w-2 rounded-sm" style={{ background: c }} />{k === "fixed" ? "fixed deal" : k.toUpperCase()}</span>
                  ))}
                </div>
                <div className="mt-4 overflow-x-auto">
                  <table className="w-full text-left text-xs">
                    <thead className="text-faint">
                      <tr className="border-b border-line">
                        <th className="py-2 pr-3 font-medium">#</th>
                        <th className="py-2 pr-3 font-medium">Advertiser</th>
                        <th className="py-2 pr-3 font-medium">Buys by</th>
                        <th className="py-2 pr-3 text-right font-medium">Bid</th>
                        <th className="py-2 pr-3 text-right font-medium">Pred. response</th>
                        <th className="py-2 pr-3 text-right font-medium">Value CPM</th>
                        <th className="py-2 pr-3 text-right font-medium">Pays CPM</th>
                      </tr>
                    </thead>
                    <tbody>
                      {winners.map((w) => (
                        <tr key={w.creative} className="border-b border-line/60">
                          <td className="num py-2 pr-3 text-faint">{w.slot}</td>
                          <td className="py-2 pr-3"><div className="text-ink">{w.advertiser}</div><div className="text-[11px] text-faint">{fmt.label(w.category)} · {w.duration}s</div></td>
                          <td className="py-2 pr-3"><Badge tone={w.bid_type === "fixed" ? "warn" : w.bid_type === "cpc" ? "good" : w.bid_type === "cpa" ? "violet" : "accent"}>{w.bid_type}</Badge></td>
                          <td className="num py-2 pr-3 text-right text-muted">{w.bid_type === "cpc" ? `${fmt.usd(w.bid)}/click` : w.bid_type === "cpa" ? `${fmt.usd(w.bid)}/action` : `${fmt.usd(w.bid)} CPM`}</td>
                          <td className="num py-2 pr-3 text-right text-muted">{fmt.pct(w.response * 100, 2)}</td>
                          <td className="num py-2 pr-3 text-right text-ink">{fmt.usd(w.value_cpm)}</td>
                          <td className="num py-2 pr-3 text-right text-good">{fmt.usd(w.price_cpm)}</td>
                        </tr>
                      ))}
                    </tbody>
                  </table>
                </div>
              </Card>

              <Card title="Funnel" subtitle="every creative in the catalog, and where it stopped">
                <div className="space-y-2.5">
                  <FunnelBar label="Creatives considered" n={total} total={total} tone="faint" />
                  <FunnelBar label="Passed targeting, caps, budget and floor" n={contenders} total={total} tone="accent" />
                  <FunnelBar label="Best of their category and length" n={bucketBest} total={total} tone="info" />
                  <FunnelBar label="In the break" n={winners.length} total={total} tone="good" />
                </div>
                <div className="mt-4 flex flex-wrap gap-1.5">
                  {Object.entries(ex.funnel).sort((a, b) => (b[1] ?? 0) - (a[1] ?? 0)).map(([k, n]) => (
                    <Badge key={k} tone={VERDICT[k as Verdict]?.tone ?? "muted"} mono>{VERDICT[k as Verdict]?.label ?? k} {n}</Badge>
                  ))}
                </div>
              </Card>

              <Card
                title="Every candidate"
                subtitle={`${rows.length} shown`}
                right={
                  <div className="flex flex-wrap items-center gap-2">
                    <div className="relative">
                      <Search className="pointer-events-none absolute left-2 top-1.5 h-3.5 w-3.5 text-faint" />
                      <input placeholder="Search" value={search} onChange={(e) => setSearch(e.target.value)} className="w-36 rounded-lg border border-line bg-bg py-1 pl-7 pr-2 text-xs text-ink placeholder:text-faint" />
                    </div>
                    <Segmented value={filter} options={FILTERS} onChange={setFilter} />
                  </div>
                }
              >
                <div className="max-h-[520px] overflow-auto">
                  <table className="w-full text-left text-xs">
                    <thead className="sticky top-0 bg-panel text-faint">
                      <tr className="border-b border-line">
                        <th className="py-2 pr-3 font-medium">Advertiser</th>
                        <th className="py-2 pr-3 font-medium">Buys by</th>
                        <th className="py-2 pr-3 text-right font-medium">Pred. response</th>
                        <th className="py-2 pr-3 text-right font-medium">Pacing</th>
                        <th className="py-2 pr-3 text-right font-medium">Value CPM</th>
                        <th className="py-2 pr-3 font-medium">Outcome</th>
                      </tr>
                    </thead>
                    <tbody>
                      {rows.slice(0, 400).map((r) => (
                        <tr key={r.creative} className="border-b border-line/50 align-top">
                          <td className="py-2 pr-3"><div className="text-ink">{r.advertiser}</div><div className="num text-[11px] text-faint">{r.campaign} · {fmt.label(r.category)} · {r.duration}s</div></td>
                          <td className="py-2 pr-3 uppercase text-muted">{r.bid_type}</td>
                          <td className="num py-2 pr-3 text-right text-muted">{r.response ? fmt.pct(r.response * 100, 2) : ""}</td>
                          <td className="num py-2 pr-3 text-right text-muted">{r.bid_type === "fixed" ? "" : `${(r.pace * 100).toFixed(0)}%`}</td>
                          <td className="num py-2 pr-3 text-right text-ink">{r.value_cpm ? fmt.usd(r.value_cpm) : ""}</td>
                          <td className="py-2 pr-3"><Badge tone={VERDICT[r.verdict].tone}>{VERDICT[r.verdict].label}</Badge><div className="mt-1 max-w-[380px] text-[11px] leading-snug text-faint">{VERDICT[r.verdict].why(r, { segments: ex.request.segments })}</div></td>
                        </tr>
                      ))}
                    </tbody>
                  </table>
                  {rows.length > 400 && <p className="py-3 text-center text-xs text-faint">Showing the first 400. Search to narrow down.</p>}
                </div>
              </Card>
            </>
          )}
        </div>
      </div>
    </>
  );
}

function Stat({ label, value, hint }: { label: string; value: string; hint: string }) {
  return (
    <div className="rounded-2xl border border-line bg-panel px-4 py-3.5">
      <div className="text-[11px] font-medium uppercase tracking-[0.08em] text-faint">{label}</div>
      <div className="num mt-1.5 text-xl font-semibold text-ink">{value}</div>
      <div className="mt-1 text-xs text-muted">{hint}</div>
    </div>
  );
}

function FunnelBar({ label, n, total, tone }: { label: string; n: number; total: number; tone: string }) {
  return (
    <div className="grid grid-cols-[1fr_auto] items-center gap-x-3 gap-y-1 text-xs">
      <span className="text-muted">{label}</span>
      <span className="num text-ink">{fmt.int(n)}</span>
      <div className="col-span-2 h-2 overflow-hidden rounded-full bg-white/[0.05]">
        <div className="h-full rounded-full" style={{ width: `${Math.max(1.5, (100 * n) / (total || 1))}%`, background: `var(--${tone})` }} />
      </div>
    </div>
  );
}
