// Typed access to the BreakStorm HTTP API. Paths are relative so the console
// works under any prefix (it is served at /breakstorm/ in production).

export type State = {
  ts: number; pods: number; pod_seconds: number; paid_seconds: number; programmatic_seconds: number;
  house_seconds: number; slate_seconds: number; revenue_usd: number; needed_programmatic: number;
  cache_hits: number; live_calls: number; live_timeouts: number; live_failures: number; live_shed: number;
  prefetch_calls: number; prefetch_bundles: number; cache_bundles: number; need_rate: number;
  p50_ms: number; p99_ms: number; events: Record<string, { sstreams: number; cstreams: number }>;
};

export type SeriesPoint = {
  t: number; qps: number; fill: number; programmatic: number; rpm: number; responses_per_s: number;
  live_calls_per_s: number; prefetch_hits_per_s: number; p99_ms: number; auc: number;
};

export type ModelHealth = {
  algorithm: string; updates: number; logloss: number; auc: number; mean_pred: number; mean_label: number;
  nonzero_weights: number; window: number; simulated_outcomes: boolean;
  calibration: { pred: number; observed: number; count: number }[];
};

export type PacingRow = {
  campaign: string; advertiser: string; bid_type: string; budget: number; spent: number; target: number; pace: number;
};

export type Verdict =
  | "won" | "not_in_best_pod" | "outranked" | "below_floor" | "wrong_event" | "audience" | "market" | "budget"
  | "frequency_cap" | "creative_cooldown" | "duration" | "holdout";

export type ExplainRow = {
  campaign: string; advertiser: string; category: string; bid_type: string; bid: number; creative: string;
  duration: number; verdict: Verdict; value_cpm: number; price_cpm: number; response: number; pace: number;
  beaten_by?: string; beaten_by_advertiser?: string; beat_value_cpm?: number; slot?: number;
  targets?: string[]; markets?: number[]; event?: string;
};

export type CampaignRow = {
  id: string; advertiser: string; category: string; bid_type: "fixed" | "cpm" | "cpc" | "cpa"; bid: number;
  budget: number; spent: number; impressions: number; responses: number; pace: number; shade: number; surplus: number;
  cap: number; cap_window_s: number;
  lift: { exposed: number; exposed_conv: number; ghosts: number; ghost_conv: number; share?: number; lo?: number; hi?: number; true_share?: number };
  targets: string[]; markets: number[]; event: string;
};

export type Explanation = {
  pricing: "vcg" | "first_price"; explain_us: number;
  request: { pod_s: number; max_slots: number; metro: number; live: boolean; event: string; floor_cpm_per_s: number; segments: string[] };
  decision: { paid_s: number; revenue_cpm: number; welfare_cpm: number };
  funnel: Partial<Record<Verdict, number>>;
  rows: ExplainRow[];
};

export type Catalog = { version: string; advertisers: number; campaigns: number; creatives: number; categories: string[]; segments: string[] };

async function get<T>(path: string): Promise<T> {
  const r = await fetch(path, { cache: "no-store" });
  if (!r.ok) throw new Error(`${path}: ${r.status}`);
  return r.json() as Promise<T>;
}

async function post<T>(path: string, body: unknown): Promise<T> {
  const r = await fetch(path, { method: "POST", body: JSON.stringify(body) });
  const data = await r.json();
  if (!r.ok) throw new Error(data?.error ?? `${path}: ${r.status}`);
  return data as T;
}

export const api = {
  state: () => get<State>("v1/state"),
  series: () => get<{ points: SeriesPoint[] }>("v1/timeseries"),
  model: () => get<ModelHealth>("v1/model"),
  pacing: () => get<{ flight_s: number; flight_started: number; flights_completed: number; now: number; rows: PacingRow[] }>("v1/pacing"),
  catalog: () => get<Catalog>("v1/catalog"),
  campaigns: () => get<{ auction: "vcg" | "first_price"; bid_shading: boolean; holdout: number;
    lift: { incremental_conversions: number; attributed_conversions: number; share: number | null; true_share: number | null }; flight_s: number; flight_frac: number; campaigns: CampaignRow[] }>("v1/campaigns"),
  explain: (req: unknown) => post<Explanation>("v1/explain", req),
  static: <T,>(name: string) => get<T>(name),
};

export type PodQuery = {
  household: string; segments: string[]; metro: string; pod_s: number; live: boolean; floor: number;
};

export function openrtb(q: PodQuery) {
  return {
    id: `console-${Date.now()}`,
    imp: [{ id: "1", video: { podid: "console", poddur: q.pod_s, maxseq: 6, rqddurs: [15, 30], mincpmpersec: q.floor } }],
    user: { id: q.household, data: [{ segment: q.segments.map((id) => ({ id })) }] },
    device: { geo: { metro: q.metro } },
    app: { content: { id: q.live ? "evt-nfl-sun-late" : "", livestream: q.live ? 1 : 0 } },
  };
}
