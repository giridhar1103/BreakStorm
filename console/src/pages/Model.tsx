import { api } from "../lib/api";
import { usePoll } from "../lib/hooks";
import { fmt } from "../lib/format";
import { Card, Empty, Hint, Kpi, PageHeader } from "../components/ui";
import { LineChart } from "../components/LineChart";

const FEATURES: [string, string][] = [
  ["Identity", "creative, campaign, advertiser, category"],
  ["Audience x category", "each of the viewer's segments crossed with the ad's category"],
  ["Market x category", "Nielsen market crossed with category"],
  ["Daypart x category", "four-hour block crossed with category"],
  ["Live x category", "whether the content is a live event"],
  ["Fatigue", "how often this household already saw the campaign"],
  ["Position", "slot in the break, used in training only"],
];

const clock = (t: number) => new Date(t * 1000).toLocaleTimeString("en-US", { hour12: false, minute: "2-digit", second: "2-digit" });

// Entropy of a Bernoulli(p): the log loss of always predicting the average rate.
const entropy = (p: number) => (p <= 0 || p >= 1 ? 0 : -(p * Math.log(p) + (1 - p) * Math.log(1 - p)));

export default function Model() {
  const { data: m } = usePoll(api.model, 4000);
  const { data: series } = usePoll(api.series, 5000);
  const pts = series?.points ?? [];
  const ne = m && m.mean_label > 0 ? m.logloss / entropy(m.mean_label) : 0;
  const cal = (m?.calibration ?? []).filter((c) => c.count >= 30);
  const calMax = Math.max(0.1, ...cal.map((c) => Math.max(c.pred, c.observed)));

  return (
    <>
      <PageHeader
        title="Response model"
        lead="CPC and CPA bids are only worth something through the chance that a viewer responds. That chance comes from an online logistic regression trained with FTRL-Proximal over hashed feature crosses, updated in the serving loop each time an outcome comes back. Outcomes here come from a simulated world whose true response rates the model never sees."
      />
      {!m ? (
        <Empty>Loading</Empty>
      ) : (
        <>
          <div className="grid grid-cols-2 gap-3 md:grid-cols-3 xl:grid-cols-5">
            <Kpi label="AUC" value={m.window >= 2000 ? m.auc.toFixed(3) : "warming up"} hint="ranking quality, last 20k outcomes" spark={pts.slice(-60).map((p) => p.auc)} tone="info" />
            <Kpi label="Normalized entropy" value={ne ? ne.toFixed(3) : "n/a"} hint="log loss vs always guessing the average" tone="violet" />
            <Kpi label="Predicted vs observed" value={`${fmt.pct(m.mean_pred * 100, 2)} / ${fmt.pct(m.mean_label * 100, 2)}`} hint="mean response rate" tone="good" />
            <Kpi label="Updates" value={fmt.compact(m.updates)} hint="outcomes learned from" tone="accent" />
            <Kpi label="Non-zero weights" value={fmt.compact(m.nonzero_weights)} hint="of 1,048,576; L1 keeps it sparse" tone="warn" />
          </div>
          <div className="mt-4 grid gap-4 lg:grid-cols-2">
            <Card
              title={<span className="inline-flex items-center gap-2">Calibration <Hint>Breaks are grouped by predicted response rate. A calibrated model sits on the dashed diagonal: of the ads it gave 3%, about 3% got a response. Bids are priced off these numbers, so calibration matters as much as ranking. The top bucket gathers everything above 9%, where regularization makes the model a little shy.</Hint></span>}
              subtitle="observed response rate against predicted, by bucket"
            >
              {cal.length > 1 ? (
                <LineChart
                  ariaLabel="Calibration of predicted against observed response rates"
                  x={cal.map((c) => c.pred)}
                  yMax={calMax}
                  diagonal
                  yFormat={(v) => `${(v * 100).toFixed(1)}%`}
                  xFormat={(v) => `${(v * 100).toFixed(1)}%`}
                  series={[{ key: "obs", label: "observed", color: "var(--good)", values: cal.map((c) => c.observed) }]}
                />
              ) : (
                <Empty>Waiting for outcomes</Empty>
              )}
            </Card>
            <Card title="AUC over time" subtitle="last five minutes">
              {pts.length > 2 ? (
                <LineChart
                  ariaLabel="Model AUC over time"
                  x={pts.map((p) => p.t)}
                  yMin={0.5}
                  yMax={1}
                  xFormat={clock}
                  yFormat={(v) => v.toFixed(2)}
                  series={[{ key: "auc", label: "AUC", color: "var(--info)", values: pts.map((p) => p.auc), area: true }]}
                />
              ) : (
                <Empty>Waiting for traffic</Empty>
              )}
            </Card>
          </div>
          <div className="mt-4 grid gap-4 lg:grid-cols-[1fr_1fr]">
            <Card title="Features">
              <ul className="divide-y divide-line/60 text-sm">
                {FEATURES.map(([k, v]) => (
                  <li key={k} className="flex gap-4 py-2.5">
                    <span className="w-40 shrink-0 text-ink">{k}</span>
                    <span className="text-muted">{v}</span>
                  </li>
                ))}
              </ul>
              <p className="mt-3 text-xs leading-relaxed text-faint">All features are hashed into one table of 2^20 weights, so new advertisers and crosses need no schema change.</p>
            </Card>
            <Card title="Design notes">
              <div className="space-y-3 text-xs leading-relaxed text-muted">
                <p><span className="text-ink">Position bias.</span> Ads later in a break get fewer responses whatever their quality. The model trains on the position each ad actually ran in and is always asked as if for slot 1, so ranking compares ads on equal terms.</p>
                <p><span className="text-ink">Cold start.</span> An untrained logistic model says 50%, which would make every CPC bid look 25 times too valuable. The model starts from a prior of 2% instead.</p>
                <p><span className="text-ink">Lock-free updates.</span> Worker threads read and update weights without locks (Hogwild style). A rare lost update costs a little accuracy and no latency.</p>
                <p><span className="text-ink">Exact pruning.</span> Predictions are capped at 10% when valuing bids, so each campaign has a known ceiling and the scan can stop early without changing the result.</p>
              </div>
            </Card>
          </div>
        </>
      )}
    </>
  );
}
