#!/usr/bin/env python3
"""Does a deep ranking model beat the online FTRL model, and does it matter in the auction?

Logs are drawn from the simulated world, whose true response rates are known.
Two models learn from them:
  ftrl  the production model: FTRL-Proximal over hashed feature crosses, one online pass
  dcn   a DCN-v2 style network in PyTorch: field embeddings, two full-rank cross
        layers and an MLP, trained in mini-batches for three epochs

Offline metrics on held-out impressions: AUC, log loss, normalized entropy,
calibration error, and correlation with the true rates.

Then an offline A/B with ground truth: the same 20,000 auctions (one slot, a
random set of CPC and CPA bidders each time) are run with each model ranking
by bid x predicted response, and every choice is scored with the TRUE rate.
An oracle that knows the true rates is the ceiling, random choice the floor.

    cd python && ../venv/bin/python analysis/ranking_models.py
"""
import json
import math
import os
import sys
import time

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
import torch  # noqa: E402
from torch import nn  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.dirname(HERE))

from breakstorm import Catalog, FtrlModel, World  # noqa: E402

SEGMENTS = ["sports_fan", "nfl_fan", "auto_intender", "age_25_54", "hhi_100k_plus", "gamer", "streaming_heavy",
            "parents_young_kids", "frequent_traveler", "spanish_language", "foodie", "pet_owner", "deal_seeker",
            "age_18_34", "home_owner", "news_junkie"]
METROS = [501, 803, 602, 504, 623, 807, 511, 618, 506, 524]
N_TRAIN, N_TEST, N_AB, CANDIDATES = 400_000, 100_000, 20_000, 15
DIM = int(os.environ.get("DCN_DIM", "8"))
EPOCHS = int(os.environ.get("DCN_EPOCHS", "10"))  # upper bound; early stopping picks the best epoch
INK, MUTED, ACCENT, GREEN, WARN, LINE = "#0c111d", "#5f6675", "#4762d6", "#2e8b6a", "#c98a1b", "#d8d2c4"

torch.manual_seed(0)
torch.set_num_threads(2)


def sample_rows(rng, cat, world, n, creatives):
    seg_idx = {s: i for i, s in enumerate(SEGMENTS)}
    rows = []
    for _ in range(n):
        k = int(rng.integers(0, 4))
        segs = [str(s) for s in rng.choice(SEGMENTS, size=k, replace=False)] if k else []
        metro = int(rng.choice(METROS))
        daypart = int(rng.integers(0, 6))
        live = bool(rng.random() < 0.3)
        cmp, cr = creatives[int(rng.integers(0, len(creatives)))]
        exposures = int(rng.choice([0, 0, 0, 1, 1, 2, 3]))
        position = int(rng.integers(1, 7))
        p = world.response_rate(cat, segs, metro, daypart, live, cmp, cr, exposures, position)
        rows.append((segs, [seg_idx[s] for s in segs], metro, daypart, live, cmp, cr, exposures, position, p,
                     int(rng.random() < p)))
    return rows


def auc(y, p):
    order = np.argsort(p, kind="mergesort")
    ranks = np.empty(len(p))
    ranks[order] = np.arange(1, len(p) + 1)
    pos = y == 1
    n_pos, n_neg = pos.sum(), (~pos).sum()
    return float((ranks[pos].sum() - n_pos * (n_pos + 1) / 2) / (n_pos * n_neg))


def metrics(y, p, truth):
    p = np.clip(p, 1e-6, 1 - 1e-6)
    ll = float(-np.mean(y * np.log(p) + (1 - y) * np.log(1 - p)))
    base = y.mean()
    ent = -(base * math.log(base) + (1 - base) * math.log(1 - base))
    bins = np.minimum((p / 0.01).astype(int), 9)
    ece = sum(abs(p[bins == b].mean() - y[bins == b].mean()) * (bins == b).mean() for b in range(10) if (bins == b).any())
    return {"auc": auc(y, p), "logloss": ll, "normalized_entropy": ll / ent, "calibration_error": float(ece),
            "corr_with_truth": float(np.corrcoef(p, truth)[0, 1]), "mean_pred": float(p.mean()), "mean_label": float(base)}


class DCN(nn.Module):
    """DCN-v2 (Wang et al., 2021): explicit feature crosses plus a deep tower."""

    def __init__(self, cards, n_segments, dim=8, cross_layers=2, hidden=(64, 32)):
        super().__init__()
        self.embs = nn.ModuleList(nn.Embedding(c, dim) for c in cards)
        self.seg = nn.EmbeddingBag(n_segments + 1, dim, mode="mean", padding_idx=n_segments)
        width = dim * (len(cards) + 1)
        self.cross = nn.ModuleList(nn.Linear(width, width) for _ in range(cross_layers))
        layers, prev = [], width
        for h in hidden:
            layers += [nn.Linear(prev, h), nn.ReLU()]
            prev = h
        self.deep = nn.Sequential(*layers)
        self.out = nn.Linear(width + prev, 1)
        nn.init.constant_(self.out.bias, math.log(0.02 / 0.98))  # same prior as the online model

    def forward(self, fields, segs):
        x0 = torch.cat([e(fields[:, i]) for i, e in enumerate(self.embs)] + [self.seg(segs)], dim=1)
        x = x0
        for layer in self.cross:
            x = x0 * layer(x) + x  # x_{l+1} = x0 * (W x_l + b) + x_l
        return self.out(torch.cat([x, self.deep(x0)], dim=1)).squeeze(1)


def tensors(rows, n_seg, metro_idx, adv_of, cat_of, position_override=None):
    fields = torch.tensor([[r[5], r[6], adv_of[r[5]], cat_of[r[5]], metro_idx[r[2]], r[3], int(r[4]), min(r[7], 3),
                            (position_override or r[8]) - 1] for r in rows], dtype=torch.long)
    segs = torch.full((len(rows), 3), n_seg, dtype=torch.long)
    for i, r in enumerate(rows):
        for j, s in enumerate(r[1][:3]):
            segs[i, j] = s
    return fields, segs


def main():
    rng = np.random.default_rng(42)
    cat = Catalog.from_file(os.path.join(ROOT, "data/catalog_demo.json"))
    world = World(cat, 7)
    camps = cat.campaigns
    creatives = [(c["index"], cr) for c in camps for cr in c["creatives"]]
    adv_of = {c["index"]: c["advertiser"] for c in camps}
    cat_of = {c["index"]: c["category_index"] for c in camps}
    metro_idx = {m: i for i, m in enumerate(METROS)}
    n_seg = len(SEGMENTS)

    t0 = time.time()
    train = sample_rows(rng, cat, world, N_TRAIN, creatives)
    test = sample_rows(rng, cat, world, N_TEST, creatives)
    print(f"logs: {len(train):,} train, {len(test):,} test in {time.time() - t0:.0f}s")

    # FTRL: one online pass, exactly as it learns in production.
    ftrl = FtrlModel(cat)
    t0 = time.time()
    for r in train:
        ftrl.update(r[0], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[10])
    ftrl_train_s = time.time() - t0
    y = np.array([r[10] for r in test])
    truth = np.array([r[9] for r in test])
    t0 = time.time()
    p_ftrl = np.array([ftrl.predict(r[0], r[2], r[3], r[4], r[5], r[6], r[7], r[8]) for r in test])
    ftrl_us = (time.time() - t0) / len(test) * 1e6

    # DCN-v2: mini-batch training.
    cards = [len(camps), max(cr for _, cr in creatives) + 1, max(adv_of.values()) + 1, max(cat_of.values()) + 1,
             len(METROS), 6, 2, 4, 6]
    net = DCN(cards, n_seg, dim=DIM)
    # Last 10% of the training logs is a validation set for early stopping: with
    # about 10,000 positives a bigger or longer-trained network simply memorizes them.
    n_val = len(train) // 10
    f_all, s_all = tensors(train, n_seg, metro_idx, adv_of, cat_of)
    y_all = torch.tensor([r[10] for r in train], dtype=torch.float32)
    f_tr, s_tr, y_tr = f_all[:-n_val], s_all[:-n_val], y_all[:-n_val]
    f_va, s_va, y_va = f_all[-n_val:], s_all[-n_val:], y_all[-n_val:]
    opt = torch.optim.Adam(net.parameters(), lr=1e-3, weight_decay=1e-5)
    lossf = nn.BCEWithLogitsLoss()
    best, best_state, best_epoch, val_curve = float("inf"), None, 0, []
    t0 = time.time()
    for epoch in range(EPOCHS):
        net.train()
        perm = torch.randperm(len(y_tr))
        for i in range(0, len(y_tr), 2048):
            idx = perm[i:i + 2048]
            opt.zero_grad()
            loss = lossf(net(f_tr[idx], s_tr[idx]), y_tr[idx])
            loss.backward()
            opt.step()
        net.eval()
        with torch.no_grad():
            v = float(lossf(net(f_va, s_va), y_va))
        val_curve.append(v)
        if v < best - 1e-5:
            best, best_epoch = v, epoch + 1
            best_state = {k: t.clone() for k, t in net.state_dict().items()}
        elif epoch + 1 - best_epoch >= 2:
            break  # two epochs without improvement
    net.load_state_dict(best_state)
    dcn_train_s = time.time() - t0
    net.eval()
    f_te, s_te = tensors(test, n_seg, metro_idx, adv_of, cat_of)
    with torch.no_grad():
        t0 = time.time()
        p_dcn = torch.sigmoid(net(f_te, s_te)).numpy()
        dcn_us = (time.time() - t0) / len(test) * 1e6

    # A common production compromise: average the two models in logit space.
    logit = lambda p: np.log(np.clip(p, 1e-6, 1 - 1e-6) / (1 - np.clip(p, 1e-6, 1 - 1e-6)))
    blend = lambda a, b: 1 / (1 + np.exp(-(logit(a) + logit(b)) / 2))
    p_ens = blend(p_ftrl, p_dcn)
    offline = {"ftrl": metrics(y, p_ftrl, truth), "dcn": metrics(y, p_dcn, truth), "ensemble": metrics(y, p_ens, truth),
               "oracle": metrics(y, truth, truth)}
    offline["ftrl"].update(train_s=ftrl_train_s, predict_us=ftrl_us, params=None)
    offline["dcn"].update(train_s=dcn_train_s, predict_us=dcn_us, params=sum(p.numel() for p in net.parameters()))

    # Offline A/B with ground truth: one slot, CPC and CPA bidders, rank by bid x prediction at slot 1.
    perf = [c for c in camps if c["bid_type"] in ("cpc", "cpa")]
    ab = {k: {"value": 0.0, "responses": 0.0} for k in ("oracle", "ftrl", "ensemble", "dcn", "random")}
    reqs = []
    for _ in range(N_AB):
        k = int(rng.integers(0, 4))
        segs = [str(s) for s in rng.choice(SEGMENTS, size=k, replace=False)] if k else []
        metro, daypart, live = int(rng.choice(METROS)), int(rng.integers(0, 6)), bool(rng.random() < 0.3)
        picks = rng.choice(len(perf), size=CANDIDATES, replace=False)
        cands = [(perf[i]["index"], perf[i]["creatives"][0], perf[i]["bid"]) for i in picks]
        reqs.append((segs, metro, daypart, live, cands))
    rows_ab = [(r[0], [SEGMENTS.index(s) for s in r[0]], r[1], r[2], r[3], cmp, cr, 0, 1, 0.0, 0) for r in reqs for cmp, cr, _ in r[4]]
    f_ab, s_ab = tensors(rows_ab, n_seg, metro_idx, adv_of, cat_of, position_override=1)
    with torch.no_grad():
        dcn_ab = torch.sigmoid(net(f_ab, s_ab)).numpy().reshape(N_AB, CANDIDATES)
    for q, (segs, metro, daypart, live, cands) in enumerate(reqs):
        true_p = np.array([world.response_rate(cat, segs, metro, daypart, live, cmp, cr, 0, 1) for cmp, cr, _ in cands])
        bids = np.array([b for _, _, b in cands])
        ftrl_p = np.array([ftrl.predict(segs, metro, daypart, live, cmp, cr, 0, 1) for cmp, cr, _ in cands])
        choice = {"oracle": int(np.argmax(bids * true_p)), "dcn": int(np.argmax(bids * dcn_ab[q])),
                  "ftrl": int(np.argmax(bids * ftrl_p)), "ensemble": int(np.argmax(bids * blend(ftrl_p, dcn_ab[q]))),
                  "random": int(rng.integers(0, CANDIDATES))}
        for k, i in choice.items():
            ab[k]["value"] += bids[i] * true_p[i]
            ab[k]["responses"] += true_p[i]
    for k in ab:
        ab[k]["value_per_1k"] = 1000 * ab[k]["value"] / N_AB
        ab[k]["responses_per_1k"] = 1000 * ab[k]["responses"] / N_AB
        ab[k]["pct_of_oracle"] = 100 * ab[k]["value"] / ab["oracle"]["value"]

    out = {"train_rows": N_TRAIN, "test_rows": N_TEST, "ab_auctions": N_AB, "candidates": CANDIDATES,
           "dcn": {"embedding_dim": DIM, "max_epochs": EPOCHS, "best_epoch": best_epoch, "val_logloss": val_curve},
           "offline": offline, "ab": ab}
    json.dump(out, open(os.path.join(ROOT, "docs/ranking_models.json"), "w"), indent=1, default=float)
    json.dump(out, open(os.path.join(ROOT, "console/public/ranking.json"), "w"), default=float)

    # Calibration figure.
    fig, ax = plt.subplots(figsize=(5.4, 3.6))
    for name, p, color in (("FTRL", p_ftrl, ACCENT), ("DCN-v2", p_dcn, GREEN), ("ensemble", p_ens, WARN)):
        bins = np.minimum((p / 0.01).astype(int), 11)
        xs = [p[bins == b].mean() for b in range(12) if (bins == b).sum() > 200]
        ys = [y[bins == b].mean() for b in range(12) if (bins == b).sum() > 200]
        ax.plot(xs, ys, marker="o", ms=3, color=color, label=name)
    ax.plot([0, 0.12], [0, 0.12], color=MUTED, linestyle="--", linewidth=1, label="perfect")
    ax.set_title("Calibration on held-out impressions", loc="left", fontsize=11, color=INK)
    ax.set_xlabel("predicted response rate", color=MUTED)
    ax.set_ylabel("observed", color=MUTED)
    ax.grid(color=LINE, linewidth=0.6)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    ax.legend(frameon=False, fontsize=8.5)
    fig.tight_layout()
    fig.savefig(os.path.join(ROOT, "docs/figures/ranking_calibration.png"), dpi=150)
    plt.close(fig)

    for k, m in offline.items():
        print(f"{k:7s} AUC {m['auc']:.4f}  logloss {m['logloss']:.4f}  NE {m['normalized_entropy']:.4f}  "
              f"ECE {m['calibration_error']:.4f}  corr {m['corr_with_truth']:.3f}")
    print(f"dcn early stopping: best epoch {best_epoch}, validation log loss by epoch {[round(v, 5) for v in val_curve]}")
    print(f"ftrl train {ftrl_train_s:.1f}s ({ftrl_us:.1f} us/predict); dcn train {dcn_train_s:.0f}s "
          f"({dcn_us:.2f} us/predict batched, {offline['dcn']['params']:,} params)")
    for k, v in ab.items():
        print(f"A/B {k:7s} value per 1k auctions {v['value_per_1k']:8.2f}  responses per 1k {v['responses_per_1k']:6.2f}  "
              f"{v['pct_of_oracle']:5.1f}% of oracle")


if __name__ == "__main__":
    main()
