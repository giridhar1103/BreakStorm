import { useEffect, useState, type ReactNode } from "react";
import { ArrowRight, Play, X, Brain, Check, Code2, Gauge, Gavel, Github, Globe, Layers, Linkedin, Megaphone, Radio, Sparkles, Users } from "lucide-react";
import { api, openrtb, type Explanation } from "../lib/api";
import { usePoll } from "../lib/hooks";
import { useCountUp } from "../lib/useCountUp";
import { fmt } from "../lib/format";

const VIEWERS = [
  { label: "Sports fan in New York", segments: ["sports_fan", "auto_intender"], metro: "501" },
  { label: "Young gamer in Los Angeles", segments: ["gamer", "age_18_34"], metro: "803" },
  { label: "Parent in Chicago", segments: ["parents_young_kids", "home_owner"], metro: "602" },
  { label: "Frequent traveler in San Francisco", segments: ["frequent_traveler", "hhi_150k_plus"], metro: "807" },
  { label: "Foodie in Dallas", segments: ["foodie", "deal_seeker"], metro: "623" },
];

const BUY_COLOR: Record<string, string> = { fixed: "#f2b84b", cpm: "#7484ff", cpc: "#3ccf91", cpa: "#a68bfa" };
const BUY_NAME: Record<string, string> = { fixed: "deal", cpm: "CPM", cpc: "per click", cpa: "per action" };

export default function Landing() {
  useEffect(() => {
    document.title = "BreakStorm: ads decisioning for live streaming";
  }, []);
  return (
    <div className="min-h-full overflow-x-hidden bg-bg">
      <TopNav />
      <Hero />
      <LiveNumbers />
      <HowItWorks />
      <StormStory />
      <BothSides />
      <Gallery />
      <Builder />
      <Footer />
    </div>
  );
}

function TopNav() {
  return (
    <header className="sticky top-0 z-40 border-b border-white/[0.06] bg-bg/70 backdrop-blur-xl">
      <div className="mx-auto flex h-14 max-w-6xl items-center gap-6 px-5">
        <a href="#/home" className="flex items-center gap-2">
          <span className="grid h-7 w-7 place-items-center rounded-lg bg-accent text-xs font-bold text-white shadow-[0_0_20px_-4px_var(--accent)]">B</span>
          <span className="text-sm font-semibold tracking-tight text-ink">BreakStorm</span>
        </a>
        <nav className="hidden items-center gap-5 text-[13px] text-muted md:flex">
          <a href="#how" onClick={(e) => scrollTo(e, "how")} className="hover:text-ink">How it works</a>
          <a href="#results" onClick={(e) => scrollTo(e, "results")} className="hover:text-ink">Results</a>
          <a href="#inside" onClick={(e) => scrollTo(e, "inside")} className="hover:text-ink">Inside the console</a>
          <a href="#builder" onClick={(e) => scrollTo(e, "builder")} className="hover:text-ink">Builder</a>
        </nav>
        <div className="ml-auto flex items-center gap-2">
          <a href="https://giriworks.com" className="hidden rounded-lg px-2.5 py-1.5 text-[13px] text-muted hover:text-ink sm:inline-flex">Portfolio</a>
          <a href="https://github.com/giridhar1103/BreakStorm" target="_blank" rel="noreferrer" aria-label="Source on GitHub" className="rounded-lg p-2 text-muted hover:text-ink"><Github className="h-4 w-4" /></a>
          <a href="#/overview" className="inline-flex items-center gap-1.5 rounded-lg bg-white px-3 py-1.5 text-[13px] font-medium text-bg hover:bg-white/90">Open console <ArrowRight className="h-3.5 w-3.5" /></a>
        </div>
      </div>
    </header>
  );
}

function scrollTo(e: React.MouseEvent, id: string) {
  e.preventDefault();
  document.getElementById(id)?.scrollIntoView({ behavior: "smooth", block: "start" });
}

function Walkthrough({ onClose }: { onClose: () => void }) {
  useEffect(() => {
    const key = (e: KeyboardEvent) => e.key === "Escape" && onClose();
    window.addEventListener("keydown", key);
    return () => window.removeEventListener("keydown", key);
  }, [onClose]);
  return (
    <div className="fixed inset-0 z-50 flex items-center justify-center p-4" role="dialog" aria-modal="true" aria-label="Walkthrough video">
      <button aria-label="Close" className="absolute inset-0 bg-black/75" onClick={onClose} />
      <div className="relative w-full max-w-5xl overflow-hidden rounded-2xl border border-white/10 bg-black shadow-2xl">
        <button onClick={onClose} aria-label="Close video" className="absolute right-3 top-3 z-10 rounded-full bg-black/60 p-1.5 text-white/80 hover:text-white">
          <X className="h-5 w-5" />
        </button>
        <video src="walkthrough.mp4" poster="og.png" controls autoPlay playsInline className="aspect-video w-full" />
      </div>
    </div>
  );
}

function Hero() {
  const { data: state } = usePoll(api.state, 5000);
  const [video, setVideo] = useState(false);
  return (
    <section className="relative">
      {video && <Walkthrough onClose={() => setVideo(false)} />}
      <div aria-hidden className="grid-bg pointer-events-none absolute inset-0" />
      <div aria-hidden className="pointer-events-none absolute left-1/2 top-[-180px] h-[480px] w-[900px] -translate-x-1/2 rounded-full bg-accent/20 blur-[120px]" />
      <div className="relative mx-auto max-w-6xl px-5 pb-16 pt-16 text-center sm:pt-24">
        <div className="rise mx-auto inline-flex items-center gap-2 rounded-full border border-white/10 bg-white/[0.03] px-3 py-1 text-xs text-muted">
          <span className="relative flex h-2 w-2">
            <span className="absolute inline-flex h-full w-full animate-ping rounded-full bg-good opacity-60" />
            <span className="relative inline-flex h-2 w-2 rounded-full bg-good" />
          </span>
          Running live
          {state && state.pods >= 1000 && <span className="num text-ink">· {fmt.compact(state.pods)} ad breaks decided</span>}
        </div>
        <h1 className="rise mx-auto mt-6 max-w-4xl text-balance text-[40px] font-semibold leading-[1.05] tracking-[-0.03em] sm:text-6xl" style={{ animationDelay: "80ms" }}>
          <span className="text-gradient">Every viewer hits the ad break at once.</span>
          <br />
          <span className="text-faint">BreakStorm still fills it.</span>
        </h1>
        <p className="rise mx-auto mt-6 max-w-2xl text-pretty text-base leading-relaxed text-muted sm:text-lg" style={{ animationDelay: "160ms" }}>
          An ad server for live streaming that picks the right ads for each viewer, charges every advertiser a fair price and keeps
          their budgets on pace, in about eleven millionths of a second per break. Built in C++ and running below, for real.
        </p>
        <div className="rise mt-8 flex flex-wrap justify-center gap-3" style={{ animationDelay: "240ms" }}>
          <a href="#/overview" className="inline-flex items-center gap-2 rounded-xl bg-accent px-5 py-3 text-sm font-medium text-white shadow-[0_8px_30px_-8px_var(--accent)] hover:brightness-110">
            Open the live console <ArrowRight className="h-4 w-4" />
          </a>
          <a href="#/auction" className="inline-flex items-center gap-2 rounded-xl border border-white/10 bg-white/[0.03] px-5 py-3 text-sm text-ink hover:bg-white/[0.06]">
            Run an auction yourself
          </a>
          <button onClick={() => setVideo(true)} className="inline-flex items-center gap-2 rounded-xl border border-white/10 bg-white/[0.03] px-5 py-3 text-sm text-ink hover:bg-white/[0.06]">
            <Play className="h-4 w-4" /> Watch the 2 minute tour
          </button>
        </div>
        <div className="rise mt-14" style={{ animationDelay: "320ms" }}>
          <LiveBreak />
        </div>
      </div>
    </section>
  );
}

function LiveBreak() {
  const [i, setI] = useState(0);
  const [ex, setEx] = useState<Explanation | null>(null);
  const [failed, setFailed] = useState(false);
  const viewer = VIEWERS[i % VIEWERS.length];

  useEffect(() => {
    let alive = true;
    const run = async () => {
      if (document.visibilityState !== "visible") return;
      try {
        const v = VIEWERS[i % VIEWERS.length];
        const r = await api.explain(openrtb({ household: `hh-landing-${i % VIEWERS.length}`, segments: v.segments, metro: v.metro, pod_s: 120, live: false, floor: 0.3 }));
        if (alive) {
          setEx(r);
          setFailed(false);
        }
      } catch {
        if (alive) setFailed(true);
      }
    };
    run();
    const t = window.setTimeout(() => setI((n) => n + 1), 5200);
    return () => {
      alive = false;
      window.clearTimeout(t);
    };
  }, [i]);

  const winners = (ex?.rows ?? []).filter((r) => r.verdict === "won").sort((a, b) => (a.slot ?? 0) - (b.slot ?? 0));
  const pod = ex?.request.pod_s ?? 120;
  const considered = ex?.rows.length ?? 0;

  return (
    <div className="drift mx-auto max-w-4xl">
      <div className="overflow-hidden rounded-2xl border border-white/10 bg-panel/90 text-left shadow-[0_40px_120px_-40px_rgba(116,132,255,0.45)] backdrop-blur">
        <div className="flex items-center gap-2 border-b border-white/[0.06] px-4 py-2.5">
          <span className="h-2.5 w-2.5 rounded-full bg-white/10" />
          <span className="h-2.5 w-2.5 rounded-full bg-white/10" />
          <span className="h-2.5 w-2.5 rounded-full bg-white/10" />
          <span className="ml-3 text-xs text-faint">live auction · one commercial break</span>
          <span className="num ml-auto text-[11px] text-faint">{ex ? `decided in ${ex.explain_us} µs` : "connecting"}</span>
        </div>
        <div className="p-5 sm:p-6">
          <div className="flex flex-wrap items-center justify-between gap-3">
            <div className="flex items-center gap-3">
              <div className="grid h-9 w-9 place-items-center rounded-full bg-white/[0.06] text-muted"><Users className="h-4 w-4" /></div>
              <div>
                <div className="text-[11px] uppercase tracking-[0.1em] text-faint">Viewer</div>
                <div key={viewer.label} className="rise text-sm font-medium text-ink">{viewer.label}</div>
              </div>
            </div>
            <div className="flex flex-wrap gap-1.5">
              {viewer.segments.map((s) => <span key={s} className="rounded-md border border-white/10 px-2 py-0.5 text-[11px] text-muted">{fmt.label(s)}</span>)}
            </div>
          </div>

          <div className="mt-5 text-[11px] uppercase tracking-[0.1em] text-faint">The two-minute break</div>
          <div className="mt-2 flex h-16 overflow-hidden rounded-xl border border-white/10 bg-bg">
            {winners.length === 0 && <div className="shimmer h-full w-full" />}
            {winners.map((w, k) => (
              <div
                key={`${i}-${w.creative}`}
                className="slot-in flex min-w-0 flex-col justify-center border-r-2 border-panel px-2.5"
                style={{ width: `${(100 * w.duration) / pod}%`, background: `${BUY_COLOR[w.bid_type]}22`, boxShadow: `inset 0 3px 0 ${BUY_COLOR[w.bid_type]}`, animationDelay: `${k * 260}ms` }}
              >
                <span className="truncate text-[12px] font-medium text-ink">{w.advertiser}</span>
                <span className="num truncate text-[10px] text-muted">pays {fmt.usd(w.price_cpm)}</span>
              </div>
            ))}
          </div>
          <div className="mt-2 flex flex-wrap gap-x-4 gap-y-1 text-[11px] text-faint">
            {Object.entries(BUY_NAME).map(([k, v]) => (
              <span key={k} className="inline-flex items-center gap-1.5"><span className="h-2 w-2 rounded-sm" style={{ background: BUY_COLOR[k] }} />{v}</span>
            ))}
            <span className="ml-auto">prices are CPM, per thousand viewers</span>
          </div>

          <div className="mt-5 grid grid-cols-3 gap-3">
            <Stat label="Ads considered" value={considered ? fmt.int(considered) : "..."} sub={winners.length ? `${winners.length} chosen` : ""} />
            <Stat label="Worth to advertisers" value={ex ? fmt.usd(ex.decision.welfare_cpm) : "..."} sub="value of the chosen ads" />
            <Stat label="They pay" value={ex ? fmt.usd(ex.decision.revenue_cpm) : "..."} sub="second price, never their full bid" accent />
          </div>
          {failed && <p className="mt-3 text-xs text-warn">The live engine is busy; showing the last break.</p>}
        </div>
      </div>
      <p className="mt-3 text-xs text-faint">A real auction on the engine every few seconds, for a different sample viewer. Advertisers and viewers are simulated.</p>
    </div>
  );
}

function Stat({ label, value, sub, accent = false }: { label: string; value: string; sub: string; accent?: boolean }) {
  return (
    <div className="rounded-xl border border-white/[0.06] bg-white/[0.02] px-3 py-2.5">
      <div className="text-[10px] uppercase tracking-[0.1em] text-faint">{label}</div>
      <div className={`num mt-1 text-lg font-semibold ${accent ? "text-good" : "text-ink"}`}>{value}</div>
      <div className="truncate text-[10px] text-faint">{sub}</div>
    </div>
  );
}

function LiveNumbers() {
  const { data: state } = usePoll(api.state, 5000);
  const { data: model } = usePoll(api.model, 10000);
  const breaks = useCountUp(state ? state.pods : null);
  const fill = useCountUp(state ? (100 * state.paid_seconds) / Math.max(1, state.pod_seconds) : null);
  const auc = useCountUp(model ? model.auc : null);
  const prefetch = useCountUp(state ? state.cache_hits : null);
  const items = [
    { v: fmt.int(breaks), l: "ad breaks decided since the last restart" },
    { v: fmt.pct(fill), l: "of break time sold to paying advertisers" },
    { v: model && model.window >= 2000 ? auc.toFixed(3) : "warming up", l: "AUC of the response model, learning live" },
    { v: fmt.int(prefetch), l: "breaks filled from demand bought ahead" },
  ];
  return (
    <section className="border-y border-white/[0.06] bg-panel/40">
      <div className="mx-auto grid max-w-6xl grid-cols-2 gap-y-8 px-5 py-10 md:grid-cols-4">
        {items.map((it) => (
          <div key={it.l} className="px-3 text-center md:border-l md:border-white/[0.06] md:first:border-l-0">
            <div className="num text-3xl font-semibold tracking-tight text-ink sm:text-4xl">{state ? it.v : "..."}</div>
            <div className="mx-auto mt-2 max-w-[200px] text-xs leading-relaxed text-muted">{it.l}</div>
          </div>
        ))}
      </div>
      <div className="pb-6 text-center text-[11px] text-faint">Live from the running engine</div>
    </section>
  );
}

function SectionHead({ eyebrow, title, text }: { eyebrow: string; title: ReactNode; text?: string }) {
  return (
    <div className="mx-auto max-w-2xl text-center">
      <div className="text-xs font-medium uppercase tracking-[0.14em] text-accent">{eyebrow}</div>
      <h2 className="mt-3 text-balance text-3xl font-semibold tracking-[-0.02em] text-ink sm:text-4xl">{title}</h2>
      {text && <p className="mt-4 text-base leading-relaxed text-muted">{text}</p>}
    </div>
  );
}

function HowItWorks() {
  return (
    <section id="how" className="mx-auto max-w-6xl scroll-mt-20 px-5 py-24">
      <SectionHead
        eyebrow="How it works"
        title="Four decisions, in microseconds, for every break"
        text="When a viewer reaches a commercial break, their player asks BreakStorm what to show. Here is what happens before it answers."
      />
      <div className="mt-14 grid gap-4 md:grid-cols-2">
        <Feature icon={<Brain className="h-4 w-4" />} step="1" title="Predict who will respond" text="For every eligible ad, a model estimates how likely this viewer is to click or act, from their interests, location, time of day and how often they have seen the ad already." tech="Online FTRL logistic regression, learning from every outcome" visual={<PredictVisual />} />
        <Feature icon={<Layers className="h-4 w-4" />} step="2" title="Choose the best set, with no clashes" text="It picks the most valuable combination of ads that fits the break exactly, and never puts two car brands or two banks side by side." tech="Exact knapsack solver, checked against brute force" visual={<ChooseVisual />} />
        <Feature icon={<Gavel className="h-4 w-4" />} step="3" title="Charge a fair price" text="Each winner pays what its place cost the advertisers it pushed out, not its full bid. Bidding honestly is the best strategy." tech="VCG second pricing, verified on randomized auctions" visual={<PriceVisual />} />
        <Feature icon={<Gauge className="h-4 w-4" />} step="4" title="Keep budgets on pace" text="Every second, each campaign's bids are nudged so its budget lasts the whole day instead of running out in the first busy minutes." tech="Spend-rate controller per campaign" visual={<PaceVisual />} />
      </div>
    </section>
  );
}

function Feature({ icon, step, title, text, tech, visual }: { icon: ReactNode; step: string; title: string; text: string; tech: string; visual: ReactNode }) {
  return (
    <article className="group relative overflow-hidden rounded-3xl border border-white/[0.07] bg-gradient-to-b from-white/[0.03] to-transparent p-6 transition-colors hover:border-white/[0.14]">
      <div className="h-36 rounded-2xl border border-white/[0.06] bg-bg/70 p-4">{visual}</div>
      <div className="mt-5 flex items-center gap-2 text-xs text-faint">
        <span className="grid h-6 w-6 place-items-center rounded-md bg-accent/15 text-accent">{icon}</span>
        Step {step}
      </div>
      <h3 className="mt-2 text-lg font-semibold tracking-tight text-ink">{title}</h3>
      <p className="mt-2 text-sm leading-relaxed text-muted">{text}</p>
      <div className="mt-4 inline-flex items-center gap-1.5 rounded-md border border-white/[0.06] px-2 py-1 text-[11px] text-faint"><Code2 className="h-3 w-3" />{tech}</div>
    </article>
  );
}

function PredictVisual() {
  const rows = [["Maple Auto", 3.1], ["Vista Card", 2.2], ["Copper Snacks", 1.8], ["Union Stream", 1.1]] as const;
  return (
    <div className="flex h-full flex-col justify-center gap-2.5">
      {rows.map(([n, p]) => (
        <div key={n} className="grid grid-cols-[96px_1fr_44px] items-center gap-3 text-[11px]">
          <span className="truncate text-muted">{n}</span>
          <span className="h-2 overflow-hidden rounded-full bg-white/[0.06]"><span className="block h-full rounded-full bg-info" style={{ width: `${p * 28}%` }} /></span>
          <span className="num text-right text-ink">{p.toFixed(1)}%</span>
        </div>
      ))}
    </div>
  );
}

function ChooseVisual() {
  const spots = [["Maple Auto", 30, "#a68bfa"], ["Vista Card", 30, "#a68bfa"], ["Copper Snacks", 30, "#7484ff"], ["Union", 15, "#3ccf91"], ["Kitchen", 15, "#a68bfa"]] as const;
  return (
    <div className="flex h-full flex-col justify-center">
      <div className="flex h-10 overflow-hidden rounded-lg border border-white/10">
        {spots.map(([n, d, c]) => (
          <div key={n} className="flex items-center border-r-2 border-bg px-1.5 text-[10px] text-ink" style={{ width: `${(d / 120) * 100}%`, background: `${c}26`, boxShadow: `inset 0 2px 0 ${c}` }}>
            <span className="truncate">{n}</span>
          </div>
        ))}
      </div>
      <div className="mt-3 flex items-center gap-2 text-[11px] text-faint">
        <span className="rounded border border-bad/40 px-1.5 py-0.5 text-bad line-through decoration-bad/70">Atlas Motors</span>
        left out: Maple Auto already holds the car slot
      </div>
      <div className="num mt-2 text-[11px] text-good">120 of 120 seconds sold</div>
    </div>
  );
}

function PriceVisual() {
  // A real break from the engine: three winners worth very different amounts
  // all pay the value of the best ad that was left out.
  const rows = [["Maple Auto", 104, 29], ["Silver Distillers", 35, 29], ["North Stream", 32, 29]] as const;
  return (
    <div className="flex h-full flex-col justify-center gap-2.5">
      {rows.map(([n, value, pays]) => (
        <div key={n} className="text-[11px]">
          <div className="flex justify-between text-muted"><span>{n}</span><span className="num"><span className="text-faint">bid worth ${value}</span> · <span className="text-good">pays ${pays}</span></span></div>
          <div className="relative mt-1 h-1.5 rounded-full bg-white/[0.06]">
            <span className="absolute inset-y-0 left-0 rounded-full bg-white/15" style={{ width: `${value * 0.9}%` }} />
            <span className="absolute inset-y-0 left-0 rounded-full bg-good" style={{ width: `${pays * 0.9}%` }} />
          </div>
        </div>
      ))}
      <div className="text-[10px] text-faint">All three pay $29: what the best ad left out was worth.</div>
    </div>
  );
}

function PaceVisual() {
  return (
    <svg viewBox="0 0 300 110" className="h-full w-full" role="img" aria-label="Spend following an even line through the day, against a budget that runs out early">
      <line x1="14" y1="98" x2="290" y2="14" stroke="rgba(255,255,255,0.16)" strokeDasharray="4 5" />
      <path d="M14 98 C 34 48, 54 20, 92 14 L 290 14" fill="none" stroke="var(--bad)" strokeWidth="1.6" strokeDasharray="3 4" opacity="0.75" />
      <path d="M14 98 C 60 86, 100 74, 150 58 S 240 28, 290 15" fill="none" stroke="var(--accent)" strokeWidth="2.4" strokeLinecap="round" />
      <circle cx="92" cy="14" r="3" fill="var(--bad)" />
      <text x="100" y="10" fontSize="9.5" fill="var(--bad)">without pacing: budget gone early</text>
      <text x="168" y="100" fontSize="9.5" fill="var(--muted)">with pacing: lasts the whole day</text>
    </svg>
  );
}

function StormStory() {
  return (
    <section id="results" className="scroll-mt-20 border-y border-white/[0.06] bg-panel/30">
      <div className="mx-auto grid max-w-6xl items-center gap-12 px-5 py-24 lg:grid-cols-2">
        <div>
          <div className="text-xs font-medium uppercase tracking-[0.14em] text-accent">The hard part</div>
          <h2 className="mt-3 text-balance text-3xl font-semibold tracking-[-0.02em] text-ink sm:text-4xl">The hardest eight seconds in TV advertising</h2>
          <p className="mt-4 text-base leading-relaxed text-muted">
            When a live game cuts to commercial, every viewer asks for ads at the same moment. The outside bidders who fill much of the
            break cannot answer that many requests in time, so viewers get filler or a blank screen and the broadcaster loses money.
          </p>
          <p className="mt-4 text-base leading-relaxed text-muted">
            BreakStorm listens for the live viewer count and the warning that a break is coming, works out what the break will need, and
            buys it in bulk before the rush.
          </p>
          <a href="#/storm" className="mt-6 inline-flex items-center gap-1.5 text-sm text-accent hover:underline">See the experiment <ArrowRight className="h-4 w-4" /></a>
        </div>
        <div className="rounded-3xl border border-white/[0.07] bg-bg/70 p-6 sm:p-8">
          <div className="text-xs text-faint">Share of the break sold, same traffic and bidders</div>
          <Bar label="Bidding live when the rush hits" value={20.2} tone="var(--faint)" />
          <Bar label="BreakStorm, buying ahead" value={86.4} tone="var(--good)" />
          <div className="mt-8 grid grid-cols-3 gap-3 border-t border-white/[0.06] pt-6">
            <Mini value="3.4x" label="revenue per break" />
            <Mini value="0" label="breaks left blank" />
            <Mini value="16x" label="less bidder capacity needed" />
          </div>
          <p className="mt-5 text-[11px] text-faint">Median of three runs over real HTTP; 2,500 breaks a second against a bidder that answers about 620.</p>
        </div>
      </div>
    </section>
  );
}

function Bar({ label, value, tone }: { label: string; value: number; tone: string }) {
  return (
    <div className="mt-6">
      <div className="flex items-baseline justify-between">
        <span className="text-sm text-muted">{label}</span>
        <span className="num text-2xl font-semibold" style={{ color: tone === "var(--good)" ? "var(--good)" : "var(--ink)" }}>{value}%</span>
      </div>
      <div className="mt-2 h-3 overflow-hidden rounded-full bg-white/[0.06]">
        <div className="h-full rounded-full" style={{ width: `${value}%`, background: tone }} />
      </div>
    </div>
  );
}

function Mini({ value, label }: { value: string; label: string }) {
  return (
    <div>
      <div className="num text-xl font-semibold text-ink">{value}</div>
      <div className="mt-1 text-[11px] leading-snug text-muted">{label}</div>
    </div>
  );
}

function BothSides() {
  return (
    <section className="mx-auto max-w-6xl px-5 py-24">
      <SectionHead eyebrow="Two ways to look at it" title="Clear for advertisers, deep for engineers" />
      <div className="mt-14 grid gap-4 lg:grid-cols-2">
        <Side
          icon={<Megaphone className="h-4 w-4" />}
          title="If you buy ads"
          items={[
            "See every campaign's impressions, response rate and what it really paid per click or action",
            "Find out exactly why an ad lost a viewer, and what bid would have won",
            "Budgets spread across the whole day instead of burning out early",
            "Competing brands never share a break",
          ]}
          links={[["Campaign results", "#/campaigns"], ["Why ads win or lose", "#/auction"]]}
        />
        <Side
          icon={<Code2 className="h-4 w-4" />}
          title="If you build ad systems"
          items={[
            "C++20 with no outside libraries: epoll server, async bid client, lock-free metrics",
            "Exact allocation and VCG prices, tested against brute force; pruned scan proven equal to a full scan",
            "Online FTRL model with position debiasing; calibration and normalized entropy tracked live",
            "Python bindings for simulation, an MCP server for AI agents, CI with sanitizers",
          ]}
          links={[["Read the code", "https://github.com/giridhar1103/BreakStorm"], ["Model health", "#/model"]]}
        />
      </div>
    </section>
  );
}

function Side({ icon, title, items, links }: { icon: ReactNode; title: string; items: string[]; links: [string, string][] }) {
  return (
    <div className="rounded-3xl border border-white/[0.07] bg-gradient-to-b from-white/[0.03] to-transparent p-7">
      <div className="flex items-center gap-2">
        <span className="grid h-8 w-8 place-items-center rounded-lg bg-accent/15 text-accent">{icon}</span>
        <h3 className="text-lg font-semibold tracking-tight text-ink">{title}</h3>
      </div>
      <ul className="mt-5 space-y-3">
        {items.map((it) => (
          <li key={it} className="flex gap-3 text-sm leading-relaxed text-muted"><Check className="mt-0.5 h-4 w-4 shrink-0 text-good" />{it}</li>
        ))}
      </ul>
      <div className="mt-6 flex flex-wrap gap-2">
        {links.map(([l, h]) => (
          <a key={l} href={h} target={h.startsWith("http") ? "_blank" : undefined} rel="noreferrer" className="inline-flex items-center gap-1.5 rounded-lg border border-white/10 px-3 py-1.5 text-xs text-ink hover:bg-white/[0.05]">
            {l} <ArrowRight className="h-3 w-3" />
          </a>
        ))}
      </div>
    </div>
  );
}

function Gallery() {
  const shots = [
    { src: "shot-auction.webp", title: "Auction inspector", text: "One break, every ad's fate, and the price each winner pays.", href: "#/auction" },
    { src: "shot-campaigns.webp", title: "Campaigns", text: "Delivery, response rate and price paid against the bid.", href: "#/campaigns" },
    { src: "shot-model.webp", title: "Response model", text: "Ranking quality and calibration, updated as outcomes arrive.", href: "#/model" },
  ];
  return (
    <section id="inside" className="scroll-mt-20 border-t border-white/[0.06] bg-panel/30">
      <div className="mx-auto max-w-6xl px-5 py-24">
        <SectionHead eyebrow="Inside the console" title="Everything is live and clickable" text="Seven pages served by the engine itself. These are screenshots; the real thing is one click away." />
        <div className="mt-14 grid gap-5 md:grid-cols-3">
          {shots.map((s) => (
            <a key={s.src} href={s.href} className="group overflow-hidden rounded-2xl border border-white/[0.07] bg-bg transition-colors hover:border-accent/40">
              <div className="aspect-[16/10] overflow-hidden border-b border-white/[0.06]">
                <img src={s.src} alt={`${s.title} screenshot`} loading="lazy" className="h-full w-full object-cover object-left-top transition-transform duration-500 group-hover:scale-[1.03]" />
              </div>
              <div className="p-4">
                <div className="flex items-center justify-between text-sm font-medium text-ink">{s.title}<ArrowRight className="h-4 w-4 text-faint transition-transform group-hover:translate-x-0.5 group-hover:text-accent" /></div>
                <p className="mt-1 text-xs leading-relaxed text-muted">{s.text}</p>
              </div>
            </a>
          ))}
        </div>
      </div>
    </section>
  );
}

function Builder() {
  const stack = ["C++20", "epoll", "FTRL", "VCG", "OpenRTB 2.6", "VAST 4.2", "React", "TypeScript", "Python", "pybind11", "MCP", "GitHub Actions"];
  return (
    <section id="builder" className="mx-auto max-w-6xl scroll-mt-20 px-5 py-24">
      <div className="relative overflow-hidden rounded-3xl border border-white/[0.08] bg-gradient-to-br from-accent/[0.12] via-transparent to-transparent p-8 sm:p-12">
        <div aria-hidden className="pointer-events-none absolute -right-20 -top-20 h-64 w-64 rounded-full bg-accent/20 blur-3xl" />
        <div className="relative grid gap-10 lg:grid-cols-[1.3fr_1fr]">
          <div>
            <div className="text-xs font-medium uppercase tracking-[0.14em] text-accent">Who built it</div>
            <h2 className="mt-3 text-3xl font-semibold tracking-[-0.02em] text-ink">Giridhar Achuthananda</h2>
            <p className="mt-4 max-w-xl text-base leading-relaxed text-muted">
              I designed, built and run BreakStorm end to end: the C++ engine, the response model, the auction, the console and the
              deployment. I am looking for software engineering roles on ad platforms and data systems.
            </p>
            <div className="mt-6 flex flex-wrap gap-2">
              <Ext href="https://giriworks.com" icon={<Globe className="h-4 w-4" />}>Portfolio</Ext>
              <Ext href="https://github.com/giridhar1103" icon={<Github className="h-4 w-4" />}>GitHub</Ext>
              <Ext href="https://www.linkedin.com/in/giri11" icon={<Linkedin className="h-4 w-4" />}>LinkedIn</Ext>
            </div>
          </div>
          <div>
            <div className="text-[11px] uppercase tracking-[0.12em] text-faint">Built with</div>
            <div className="mt-3 flex flex-wrap gap-2">
              {stack.map((s) => <span key={s} className="rounded-lg border border-white/10 bg-white/[0.03] px-2.5 py-1 text-xs text-muted">{s}</span>)}
            </div>
            <div className="mt-8 flex flex-wrap gap-3">
              <a href="#/overview" className="inline-flex items-center gap-2 rounded-xl bg-accent px-5 py-3 text-sm font-medium text-white hover:brightness-110">
                <Radio className="h-4 w-4" /> Open the live console
              </a>
              <a href="#/agent" className="inline-flex items-center gap-2 rounded-xl border border-white/10 px-5 py-3 text-sm text-ink hover:bg-white/[0.05]">
                <Sparkles className="h-4 w-4" /> AI agent demo
              </a>
            </div>
          </div>
        </div>
      </div>
    </section>
  );
}

function Ext({ href, icon, children }: { href: string; icon: ReactNode; children: ReactNode }) {
  return (
    <a href={href} target="_blank" rel="noreferrer" className="inline-flex items-center gap-2 rounded-xl border border-white/10 bg-white/[0.03] px-4 py-2 text-sm text-ink hover:bg-white/[0.07]">
      {icon}{children}
    </a>
  );
}

function Footer() {
  return (
    <footer className="border-t border-white/[0.06]">
      <div className="mx-auto flex max-w-6xl flex-wrap items-center gap-4 px-5 py-8 text-xs text-faint">
        <span>BreakStorm · a portfolio project by Giridhar Achuthananda</span>
        <span className="hidden sm:inline">·</span>
        <span>All advertisers, prices and viewers are simulated.</span>
        <a href="https://github.com/giridhar1103/BreakStorm" target="_blank" rel="noreferrer" className="ml-auto hover:text-muted">Source on GitHub</a>
      </div>
    </footer>
  );
}
