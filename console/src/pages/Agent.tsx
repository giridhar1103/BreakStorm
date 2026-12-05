import { ArrowRight, Bot, ShieldCheck, Terminal, UserCheck } from "lucide-react";
import { api } from "../lib/api";
import { useOnce } from "../lib/hooks";
import { Badge, Card, Empty, PageHeader } from "../components/ui";

type Step =
  | { actor: "agent"; kind: "list_tools"; tools: { name: string; read_only: boolean; destructive: boolean; description: string }[] }
  | { actor: "agent"; kind: "call"; tool: string; args: Record<string, unknown>; error: boolean; result: unknown; note: string }
  | { actor: "human"; kind: "cli"; command: string; output: string; note: string };

type Session = { recorded: string; transcript: Step[]; audit: { t: number; actor: string; action: string; [k: string]: unknown }[] };

const GUARANTEES = [
  "The MCP server has no approve tool. Approval is recorded only by the separate bsops command a person runs.",
  "Every proposal is checked against hard bounds and a maximum step per change before it can even be approved.",
  "Approvals expire after 15 minutes, and a change is refused if the live config moved after it was proposed.",
  "Break plans are always dry runs until an approved prefetch change is applied.",
  "Every tool call, proposal, approval and apply is appended to an audit log with who did it.",
];

function summarize(r: unknown): string {
  if (typeof r === "string") return r.replace(/^Error executing tool \w+: /, "");
  if (r && typeof r === "object") {
    const o = r as Record<string, unknown>;
    if ("change_id" in o && "status" in o) return `${o.change_id} is ${o.status}${o.approved_by ? `, approved by ${o.approved_by}` : ""}`;
    if ("bundles_planned" in o) return `dry run: ${Number(o.bundles_planned).toLocaleString()} bundles in ${o.calls} calls for ${Number(o.streams).toLocaleString()} streams, need ${(Number(o.need_rate) * 100).toFixed(0)}%`;
    if ("breaks_decided" in o) return `${Number(o.breaks_decided).toLocaleString()} breaks, ${o.paid_share_pct}% paid, ${o.programmatic_share_pct}% programmatic, p99 ${o.p99_ms} ms`;
    if ("version" in o && "prefetch_safety" in o) return `config v${o.version}: safety ${o.prefetch_safety}, bid deadline ${o.demand_timeout_ms} ms`;
    if ("result" in o && Array.isArray(o.result)) return `${o.result.length} most recent audit entries`;
  }
  return JSON.stringify(r).slice(0, 140);
}

export default function Agent() {
  const { data, error } = useOnce(() => api.static<Session>("agent.json"));
  const tools = data?.transcript.find((s) => s.kind === "list_tools") as Extract<Step, { kind: "list_tools" }> | undefined;
  const steps = (data?.transcript ?? []).filter((s) => s.kind !== "list_tools");

  return (
    <>
      <PageHeader
        title="Agent ops"
        lead="Ad platforms are opening their controls to AI agents over MCP and new standards like AdCP. BreakStorm ships an MCP server for running the engine with an agent in the loop, built so the agent can watch everything and propose changes, but never change production by itself. Below is a real recorded session against a running server."
      />
      <Card>
        <div className="grid items-center gap-3 md:grid-cols-[1fr_auto_1fr_auto_1fr_auto_1fr]">
          <FlowBox icon={<Bot className="h-4 w-4" />} title="Agent" text="Any MCP client: reads state, dry-runs plans, proposes changes" />
          <ArrowRight className="mx-auto hidden h-4 w-4 text-faint md:block" />
          <FlowBox icon={<ShieldCheck className="h-4 w-4" />} title="bsops MCP server" text="Bounds and step limits, pending changes, audit log" />
          <ArrowRight className="mx-auto hidden h-4 w-4 text-faint md:block" />
          <FlowBox icon={<UserCheck className="h-4 w-4" />} title="A person" text="Approves with the bsops command, outside the agent's reach" accent />
          <ArrowRight className="mx-auto hidden h-4 w-4 text-faint md:block" />
          <FlowBox icon={<Terminal className="h-4 w-4" />} title="BreakStorm" text="Admin API on localhost; the change goes live with a new config version" />
        </div>
      </Card>

      {error && <Empty>Could not load the recorded session</Empty>}
      {data && (
        <div className="mt-4 grid gap-4 xl:grid-cols-[1fr_360px]">
          <Card title="Recorded session" subtitle={`recorded ${data.recorded} against a live server`}>
            <ol className="relative space-y-3 border-l border-line pl-5">
              {steps.map((s, i) => (
                <li key={i} className="relative">
                  <span className={`absolute -left-[27px] top-1.5 grid h-3.5 w-3.5 place-items-center rounded-full ring-4 ring-panel ${s.actor === "human" ? "bg-warn" : s.kind === "call" && s.error ? "bg-bad" : "bg-accent"}`} />
                  {s.kind === "call" ? (
                    <div className="rounded-xl border border-line bg-bg/50 p-3">
                      <div className="flex flex-wrap items-center gap-2">
                        <Badge tone="accent">agent</Badge>
                        <code className="num break-all text-xs text-ink">{s.tool}({Object.keys(s.args).length ? JSON.stringify(s.args) : ""})</code>
                        {s.error ? <Badge tone="bad">refused</Badge> : <Badge tone="good">ok</Badge>}
                      </div>
                      {s.note && <p className="mt-1.5 text-xs text-muted">{s.note}</p>}
                      <p className={`mt-1.5 text-xs ${s.error ? "text-bad" : "text-ink"}`}>{summarize(s.result)}</p>
                      <details className="mt-1.5">
                        <summary className="cursor-pointer text-[11px] text-faint hover:text-muted">raw result</summary>
                        <pre className="num mt-1.5 max-h-56 overflow-auto rounded-lg border border-line bg-bg p-2.5 text-[11px] leading-5 text-muted">{typeof s.result === "string" ? s.result : JSON.stringify(s.result, null, 2)}</pre>
                      </details>
                    </div>
                  ) : s.kind === "cli" ? (
                    <div className="rounded-xl border border-warn/30 bg-warn/[0.06] p-3">
                      <div className="flex flex-wrap items-center gap-2">
                        <Badge tone="warn">person</Badge>
                        <code className="num break-all text-xs text-ink">$ {s.command}</code>
                      </div>
                      {s.note && <p className="mt-1.5 text-xs text-muted">{s.note}</p>}
                      <p className="num mt-1.5 break-all text-xs text-ink">{s.output}</p>
                    </div>
                  ) : null}
                </li>
              ))}
            </ol>
          </Card>
          <div className="space-y-4">
            <Card title="Tools the agent sees">
              <ul className="space-y-2.5">
                {(tools?.tools ?? []).map((t) => (
                  <li key={t.name} className="text-xs">
                    <div className="flex items-center gap-2">
                      <code className="num text-ink">{t.name}</code>
                      {t.read_only ? <Badge tone="muted">read only</Badge> : t.destructive ? <Badge tone="bad">changes production</Badge> : <Badge tone="info">proposes</Badge>}
                    </div>
                    <p className="mt-0.5 text-faint">{t.description}</p>
                  </li>
                ))}
              </ul>
            </Card>
            <Card title="What the design guarantees">
              <ul className="space-y-2.5 text-xs leading-relaxed text-muted">
                {GUARANTEES.map((g) => (
                  <li key={g} className="flex gap-2"><ShieldCheck className="mt-0.5 h-3.5 w-3.5 shrink-0 text-good" />{g}</li>
                ))}
              </ul>
            </Card>
            <Card title="Audit log" subtitle={`${data.audit.length} entries in this session`}>
              <ul className="num max-h-72 space-y-1 overflow-auto text-[11px]">
                {data.audit.filter((a) => a.action !== "tool").map((a, i) => (
                  <li key={i} className="flex gap-2">
                    <span className="w-10 shrink-0 text-right text-faint">{a.t.toFixed(1)}s</span>
                    <span className={a.actor.startsWith("human") ? "text-warn" : "text-accent"}>{a.actor}</span>
                    <span className="text-ink">{a.action}</span>
                    <span className="truncate text-faint">{String(a.change_id ?? "")}</span>
                  </li>
                ))}
              </ul>
            </Card>
          </div>
        </div>
      )}
    </>
  );
}

function FlowBox({ icon, title, text, accent = false }: { icon: React.ReactNode; title: string; text: string; accent?: boolean }) {
  return (
    <div className={`rounded-xl border p-3.5 ${accent ? "border-warn/40 bg-warn/[0.06]" : "border-line bg-bg/50"}`}>
      <div className={`flex items-center gap-2 text-sm font-medium ${accent ? "text-warn" : "text-ink"}`}>{icon}{title}</div>
      <p className="mt-1 text-xs leading-relaxed text-muted">{text}</p>
    </div>
  );
}
