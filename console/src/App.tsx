import { useEffect, useState, type ComponentType } from "react";
import { Activity, Bot, Brain, FlaskConical, Gauge, Gavel, Github, Home, Menu, X, Zap } from "lucide-react";
import { api } from "./lib/api";
import { usePoll } from "./lib/hooks";
import { fmt } from "./lib/format";
import Overview from "./pages/Overview";
import Auction from "./pages/Auction";
import Storm from "./pages/Storm";
import Campaigns from "./pages/Campaigns";
import Landing from "./pages/Landing";
import Model from "./pages/Model";
import Experiments from "./pages/Experiments";
import Agent from "./pages/Agent";

type Route = { id: string; label: string; icon: ComponentType<{ className?: string }>; page: ComponentType; blurb: string };

const ROUTES: Route[] = [
  { id: "overview", label: "Overview", icon: Activity, page: Overview, blurb: "Live traffic and revenue" },
  { id: "auction", label: "Auction inspector", icon: Gavel, page: Auction, blurb: "Why each ad won or lost" },
  { id: "campaigns", label: "Campaigns", icon: Gauge, page: Campaigns, blurb: "Delivery, outcomes, pacing" },
  { id: "storm", label: "Break storm", icon: Zap, page: Storm, blurb: "Everyone hits the break at once" },
  { id: "model", label: "Response model", icon: Brain, page: Model, blurb: "Online learning, calibration" },
  { id: "experiments", label: "Experiments", icon: FlaskConical, page: Experiments, blurb: "Simulated games" },
  { id: "agent", label: "Agent ops", icon: Bot, page: Agent, blurb: "Approval-gated MCP" },
];

function useRoute() {
  const ALIASES: Record<string, string> = { pacing: "campaigns", about: "home", "": "home" };
  const read = () => {
    const r = window.location.hash.replace(/^#\/?/, "").split("?")[0];
    return ALIASES[r] ?? r;
  };
  const [route, setRoute] = useState(read);
  useEffect(() => {
    const on = () => setRoute(read());
    window.addEventListener("hashchange", on);
    return () => window.removeEventListener("hashchange", on);
  }, []);
  return route;
}

export default function App() {
  const route = useRoute();
  const [drawer, setDrawer] = useState(false);
  const isHome = route === "home" || !ROUTES.some((r) => r.id === route);
  const current = ROUTES.find((r) => r.id === route) ?? ROUTES[0];
  const Page = current.page;
  useEffect(() => {
    if (!isHome) document.title = `${current.label} · BreakStorm`;
    setDrawer(false);
    window.scrollTo(0, 0);
  }, [current, isHome]);

  const nav = (
    <nav className="flex h-full flex-col">
      <a href="#/home" className="flex items-center gap-2.5 px-4 pb-5 pt-5">
        <span className="grid h-8 w-8 place-items-center rounded-lg bg-accent text-sm font-bold text-white shadow-[0_0_24px_-4px_var(--accent)]">B</span>
        <span>
          <span className="block text-sm font-semibold tracking-tight">BreakStorm</span>
          <span className="block text-[11px] text-faint">ads decisioning</span>
        </span>
      </a>
      <ul className="space-y-0.5 px-2">
        <li>
          <a href="#/home" className="group flex items-center gap-3 rounded-lg px-2.5 py-2 text-[13px] text-muted transition-colors hover:bg-white/[0.03] hover:text-ink">
            <Home className="h-4 w-4 shrink-0 text-faint group-hover:text-muted" />
            <span className="min-w-0">
              <span className="block truncate font-medium">Home</span>
              <span className="block truncate text-[11px] text-faint">What it is, who built it</span>
            </span>
          </a>
        </li>
        <li aria-hidden className="mx-2.5 my-2 border-t border-line" />
        {ROUTES.map((r) => {
          const active = r.id === current.id;
          const Icon = r.icon;
          return (
            <li key={r.id}>
              <a
                href={`#/${r.id}`}
                aria-current={active ? "page" : undefined}
                className={`group flex items-center gap-3 rounded-lg px-2.5 py-2 text-[13px] transition-colors ${active ? "bg-raised text-ink" : "text-muted hover:bg-white/[0.03] hover:text-ink"}`}
              >
                <Icon className={`h-4 w-4 shrink-0 ${active ? "text-accent" : "text-faint group-hover:text-muted"}`} />
                <span className="min-w-0">
                  <span className="block truncate font-medium">{r.label}</span>
                  <span className="block truncate text-[11px] text-faint">{r.blurb}</span>
                </span>
              </a>
            </li>
          );
        })}
      </ul>
      <div className="mt-auto space-y-3 p-3">
        <LiveStatus />
        <a href="#/home" className="block rounded-lg px-2.5 text-[11px] leading-relaxed text-faint hover:text-muted">
          Built by <span className="text-muted">Giridhar Achuthananda</span>
        </a>
        <a href="https://github.com/giridhar1103/BreakStorm" target="_blank" rel="noreferrer" className="flex items-center gap-2 rounded-lg px-2.5 py-2 text-xs text-muted hover:bg-white/[0.03] hover:text-ink">
          <Github className="h-4 w-4" /> Source on GitHub
        </a>
      </div>
    </nav>
  );

  if (isHome) return <Landing />;

  return (
    <div className="min-h-full">
      <aside className="fixed inset-y-0 left-0 z-20 hidden w-64 border-r border-line bg-panel/60 backdrop-blur lg:block">{nav}</aside>
      {drawer && (
        <div className="fixed inset-0 z-40 lg:hidden">
          <button aria-label="Close menu" className="absolute inset-0 bg-black/60" onClick={() => setDrawer(false)} />
          <aside className="absolute inset-y-0 left-0 w-72 border-r border-line bg-panel">{nav}</aside>
        </div>
      )}
      <div className="lg:pl-64">
        <header className="sticky top-0 z-10 flex h-12 items-center gap-3 border-b border-line bg-bg/80 px-4 backdrop-blur lg:px-8">
          <button className="rounded-md p-1.5 text-muted hover:text-ink lg:hidden" aria-label="Open menu" onClick={() => setDrawer(true)}>
            {drawer ? <X className="h-5 w-5" /> : <Menu className="h-5 w-5" />}
          </button>
          <div className="text-xs text-faint">
            BreakStorm <span className="px-1.5">/</span> <span className="text-muted">{current.label}</span>
          </div>
          <div className="ml-auto hidden items-center gap-2 text-[11px] text-faint sm:flex">
            <span className="rounded-md border border-line px-2 py-0.5">Live demo · synthetic data, simulated outcomes</span>
          </div>
        </header>
        <main className="mx-auto max-w-[1280px] px-4 py-7 lg:px-8">
          <Page />
        </main>
      </div>
    </div>
  );
}

function LiveStatus() {
  const { data, error } = usePoll(api.state, 3000);
  const { data: series } = usePoll(api.series, 5000);
  const qps = series?.points.length ? series.points[series.points.length - 1].qps : 0;
  const ok = !!data && !error;
  return (
    <div className="rounded-xl border border-line bg-bg/60 p-3">
      <div className="flex items-center gap-2 text-xs">
        <span className="relative flex h-2 w-2">
          {ok && <span className="absolute inline-flex h-full w-full animate-ping rounded-full bg-good opacity-60" />}
          <span className={`relative inline-flex h-2 w-2 rounded-full ${ok ? "bg-good" : "bg-bad"}`} />
        </span>
        <span className="font-medium text-ink">{ok ? "Engine live" : "Engine unreachable"}</span>
      </div>
      {ok && (
        <div className="num mt-2 grid grid-cols-2 gap-y-1 text-[11px] text-muted">
          <span>breaks/s</span><span className="text-right text-ink">{fmt.num(qps, 1)}</span>
          <span>decided</span><span className="text-right text-ink">{fmt.compact(data.pods)}</span>
        </div>
      )}
    </div>
  );
}
