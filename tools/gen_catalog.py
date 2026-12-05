#!/usr/bin/env python3
"""Generate a synthetic but realistic-looking campaign catalog.

Brands are invented. Prices, caps and targeting follow rough CTV norms:
CPMs mostly $15 to $60 with a long tail for live sports, a share of
campaigns targeting audience segments or metros, and some deals sold only
against a specific live event.

    python3 tools/gen_catalog.py --campaigns 2000 --seed 7 > data/catalog.json
"""
import argparse
import json
import random

CATEGORIES = [
    "auto", "auto_dealer", "qsr", "casual_dining", "soft_drinks", "beer", "spirits", "snacks",
    "telecom", "wireless", "streaming", "insurance_auto", "insurance_life", "banking", "credit_cards",
    "investing", "pharma_rx", "otc_health", "retail_big_box", "retail_apparel", "home_improvement",
    "travel_air", "travel_hotel", "sports_betting", "gaming", "consumer_tech", "personal_care",
    "household", "pet", "movies", "tv_promos", "education", "real_estate", "energy", "delivery_apps",
    "fitness", "luxury", "toys", "political_issue", "government",
]

PREFIX = ["North", "Blue", "Summit", "Bright", "Iron", "Silver", "Harbor", "Prairie", "Cedar", "Atlas",
          "Granite", "Maple", "Copper", "Lumen", "Crescent", "Pioneer", "Rally", "Vista", "Echo", "Union"]
SUFFIX = {
    "auto": ["Motors", "Auto"], "auto_dealer": ["Auto Group", "Dealers"], "qsr": ["Burger", "Taco", "Chicken"],
    "casual_dining": ["Grill", "Kitchen"], "soft_drinks": ["Cola", "Soda"], "beer": ["Brewing", "Lager"],
    "spirits": ["Distillers"], "snacks": ["Snacks", "Chips"], "telecom": ["Telecom", "Fiber"],
    "wireless": ["Wireless", "Mobile"], "streaming": ["Stream", "Plus"], "insurance_auto": ["Auto Insurance"],
    "insurance_life": ["Life"], "banking": ["Bank", "Savings"], "credit_cards": ["Card"],
    "investing": ["Invest", "Capital"], "pharma_rx": ["Pharma", "Therapeutics"], "otc_health": ["Health"],
    "retail_big_box": ["Mart", "Stores"], "retail_apparel": ["Outfitters", "Apparel"],
    "home_improvement": ["Home", "Hardware"], "travel_air": ["Airlines", "Air"], "travel_hotel": ["Hotels", "Inns"],
    "sports_betting": ["Bet", "Sportsbook"], "gaming": ["Games"], "consumer_tech": ["Devices", "Labs"],
    "personal_care": ["Care", "Grooming"], "household": ["Clean", "Home Care"], "pet": ["Pet"],
    "movies": ["Pictures", "Studios"], "tv_promos": ["Network"], "education": ["University", "Learning"],
    "real_estate": ["Realty"], "energy": ["Energy", "Power"], "delivery_apps": ["Eats", "Delivery"],
    "fitness": ["Fitness", "Gym"], "luxury": ["Watches", "Couture"], "toys": ["Toys"],
    "political_issue": ["Coalition"], "government": ["Public Service"],
}

SEGMENTS = [
    "sports_fan", "nfl_fan", "nba_fan", "soccer_fan", "college_sports", "auto_intender", "new_mover",
    "parents_young_kids", "pet_owner", "frequent_traveler", "gamer", "foodie", "fitness_enthusiast",
    "home_owner", "renter", "hhi_100k_plus", "hhi_150k_plus", "age_18_34", "age_25_54", "age_55_plus",
    "cord_cutter", "spanish_language", "small_business_owner", "investor", "health_conscious",
    "luxury_shopper", "deal_seeker", "streaming_heavy", "news_junkie", "outdoor_enthusiast",
]

# Nielsen DMA codes for ten large US markets.
METROS = ["501", "803", "602", "504", "623", "807", "511", "618", "506", "524"]

LIVE_EVENTS = ["evt-nfl-sun-late", "evt-nba-final-g7", "evt-soccer-cup-final", "evt-college-bowl"]


def pick_durations(rng):
    roll = rng.random()
    if roll < 0.55:
        return [30]
    if roll < 0.80:
        return [15, 30]
    if roll < 0.92:
        return [15]
    if roll < 0.97:
        return [30, 60]
    return [60]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--campaigns", type=int, default=2000)
    ap.add_argument("--advertisers", type=int, default=320)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--cdn", default="https://cdn.breakstorm.local")
    ap.add_argument("--profile", choices=["network", "live"], default="network",
                    help="live: a few event sponsors plus targeted deals, no run-of-network")
    ap.add_argument("--event", default="evt-nfl-sun-late")
    ap.add_argument("--bids", choices=["fixed", "mixed"], default="fixed",
                    help="mixed: auction campaigns buy by CPM, CPC or target CPA, with budgets to pace")
    ap.add_argument("--categories", type=int, default=0, help="use only the first N categories (more competition)")
    ap.add_argument("--flight", type=int, default=3600, help="pacing horizon in seconds")
    args = ap.parse_args()
    global CATEGORIES
    if args.categories:
        CATEGORIES = CATEGORIES[:args.categories]
    rng = random.Random(args.seed)

    advertisers = []
    used = set()
    for i in range(args.advertisers):
        cat = CATEGORIES[i % len(CATEGORIES)] if i < len(CATEGORIES) * 2 else rng.choice(CATEGORIES)
        for _ in range(50):
            name = f"{rng.choice(PREFIX)} {rng.choice(SUFFIX[cat])}"
            if name not in used:
                break
        used.add(name)
        advertisers.append({"id": f"adv-{i:04d}", "name": name, "category": cat})

    campaigns = []
    if args.profile == "live":
        # Event sponsors: one per category, sold against this event only,
        # capped so a household sees each sponsor once an hour.
        present = {a["category"] for a in advertisers}
        sponsor_cats = [c for c in ["auto", "beer", "wireless", "sports_betting", "qsr", "insurance_auto"] if c in present]
        for k, cat in enumerate(sponsor_cats):
            adv = next(a for a in advertisers if a["category"] == cat)
            cid = f"cr-sp{k:02d}"
            campaigns.append({
                "id": f"sponsor-{k:02d}", "advertiser": adv["id"], "cpm": round(rng.uniform(55, 85), 2),
                "event": args.event, "freq_cap": {"max": 1, "window_s": 3600},
                "creatives": [{"id": cid, "duration": 30, "url": f"{args.cdn}/{cid}.mp4"}],
            })
    for i in range(args.campaigns):
        adv = advertisers[rng.randrange(len(advertisers))]
        cpm = round(min(140.0, rng.lognormvariate(3.4, 0.45)), 2)  # median around $30
        camp = {
            "id": f"cmp-{i:05d}",
            "advertiser": adv["id"],
            "cpm": cpm,
            "budget": round(rng.choice([0, 0, 5000, 20000, 75000, 250000]) * rng.uniform(0.6, 1.4), 2),
            "creatives": [],
        }
        if rng.random() < 0.85:
            camp["freq_cap"] = {"max": rng.choice([1, 2, 3, 4, 6]), "window_s": rng.choice([3600, 6 * 3600, 86400])}
        if args.profile == "live" or rng.random() < 0.45:
            camp["segments"] = rng.sample(SEGMENTS, rng.choice([1, 1, 2, 3]))
        if args.profile == "live":
            camp["freq_cap"] = {"max": 1, "window_s": 3600}
        if rng.random() < 0.20:
            camp["metros"] = rng.sample(METROS, rng.choice([1, 2, 3]))
        if args.profile == "network" and rng.random() < 0.06:
            camp["event"] = rng.choice(LIVE_EVENTS)
            camp["cpm"] = round(cpm * rng.uniform(1.6, 2.8), 2)  # live premium
        if args.bids == "mixed":
            roll = rng.random()
            if roll < 0.40:
                camp["bid_type"] = "cpm"
            elif roll < 0.75:
                camp["bid_type"] = "cpc"
                camp["cpc"] = round(rng.uniform(0.6, 3.5), 2)
                del camp["cpm"]
            else:
                camp["bid_type"] = "cpa"
                camp["cpa"] = round(rng.uniform(1.5, 6.0), 2)
                del camp["cpm"]
            camp["budget"] = round(rng.choice([80, 150, 300, 600, 1200]) * rng.uniform(0.7, 1.3), 2)
        for j, dur in enumerate(pick_durations(rng)):
            cid = f"cr-{i:05d}-{j}"
            camp["creatives"].append({"id": cid, "duration": dur, "url": f"{args.cdn}/{cid}.mp4"})
        if camp["budget"] == 0:
            del camp["budget"]
        campaigns.append(camp)

    house = [
        {"id": "promo-30a", "duration": 30, "url": f"{args.cdn}/promo-30a.mp4"},
        {"id": "promo-15a", "duration": 15, "url": f"{args.cdn}/promo-15a.mp4"},
        {"id": "promo-10a", "duration": 10, "url": f"{args.cdn}/promo-10a.mp4"},
        {"id": "psa-5a", "duration": 5, "url": f"{args.cdn}/psa-5a.mp4"},
    ]
    doc = {
        "version": f"synthetic-{args.profile}-{args.bids}-s{args.seed}-c{args.campaigns}",
        "policy": {"creative_cooldown_s": 1200, "max_pod_s": 300, "flight_s": args.flight, "response_cap": 0.1},
        "advertisers": advertisers,
        "campaigns": campaigns,
        "house": house,
    }
    json.dump(doc, __import__("sys").stdout, separators=(",", ":"))


if __name__ == "__main__":
    main()
