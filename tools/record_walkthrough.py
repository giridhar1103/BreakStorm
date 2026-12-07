#!/usr/bin/env python3
"""Record a short captioned walkthrough of the live console.

Drives the public site in headless Chromium with Playwright, shows a caption
bar at each step, records 1280x720 video and converts it to H.264 MP4.

    venv/bin/python tools/record_walkthrough.py --url https://api.giriworks.com/breakstorm/ --out walkthrough.mp4
"""
import argparse
import glob
import os
import shutil
import subprocess
import tempfile

import imageio_ffmpeg
from playwright.sync_api import sync_playwright

CAPTION_JS = """
(text) => {
  let el = document.getElementById('wt-caption');
  if (!el) {
    el = document.createElement('div');
    el.id = 'wt-caption';
    el.style.cssText = 'position:fixed;left:50%;bottom:28px;transform:translateX(-50%);z-index:99999;' +
      'max-width:1040px;padding:12px 20px;border-radius:12px;background:rgba(8,10,16,0.88);' +
      'border:1px solid rgba(255,255,255,0.12);color:#f4f5f7;font:500 19px/1.4 Inter,system-ui,sans-serif;' +
      'text-align:center;box-shadow:0 10px 30px rgba(0,0,0,0.4);transition:opacity .25s';
    document.body.appendChild(el);
  }
  el.style.opacity = text ? '1' : '0';
  el.textContent = text;
}
"""

SCROLL_JS = """
(dy) => {
  const els = [...document.querySelectorAll('*')].filter(e => {
    const s = getComputedStyle(e);
    return (s.overflowY === 'auto' || s.overflowY === 'scroll') && e.scrollHeight > e.clientHeight + 40;
  });
  const target = els.sort((a, b) => b.clientHeight - a.clientHeight)[0];
  if (target && target.clientHeight > window.innerHeight * 0.5) target.scrollBy({top: dy, behavior: 'smooth'});
  else window.scrollBy({top: dy, behavior: 'smooth'});
}
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default="https://api.giriworks.com/breakstorm/")
    ap.add_argument("--out", default="walkthrough.mp4")
    args = ap.parse_args()
    base = args.url.rstrip("/") + "/"
    tmp = tempfile.mkdtemp(prefix="bs-video-")

    with sync_playwright() as p:
        browser = p.chromium.launch()
        ctx = browser.new_context(viewport={"width": 1280, "height": 720}, device_scale_factor=1,
                                  record_video_dir=tmp, record_video_size={"width": 1280, "height": 720})
        page = ctx.new_page()

        def cap(text, hold=0.0):
            page.evaluate(CAPTION_JS, text)
            if hold:
                page.wait_for_timeout(int(hold * 1000))

        def scroll(dy, hold=1.6):
            page.evaluate(SCROLL_JS, dy)
            page.wait_for_timeout(int(hold * 1000))

        def to_card(title, hold=1.4):
            page.evaluate("""(t) => {
              const el = [...document.querySelectorAll('h2,h3,div,span')].find(e => e.textContent.trim() === t);
              if (el) el.scrollIntoView({behavior: 'smooth', block: 'start'});
            }""", title)
            page.wait_for_timeout(int(hold * 1000))

        def go(route, wait=1.8):
            page.evaluate(f"() => {{ window.location.hash = '#/{route}'; }}")
            page.wait_for_timeout(int(wait * 1000))
            page.evaluate("() => { window.scrollTo(0, 0); document.querySelectorAll('main, [class*=overflow-y]').forEach(e => e.scrollTop = 0); }")

        page.goto(base + "#/home", wait_until="networkidle")
        page.wait_for_timeout(1500)
        cap("BreakStorm: a C++ ad server that fills commercial breaks during live sports.", 4)
        cap("The panel on the right is a real auction running on the live server right now.", 4)
        cap("When a whole audience hits a break at once, ad servers run out of bidder capacity.")
        scroll(650, 3.5)
        cap("BreakStorm buys ahead before the break, so the rush never has to wait on live bids.")
        scroll(650, 3.5)
        cap("Every number on this page comes from a test on the real engine.")
        scroll(700, 3.5)

        go("overview")
        cap("Overview: live traffic, fill, revenue and latency from the deployed service.", 4.5)
        cap("Every break is decided in about ten microseconds of engine time.")
        scroll(500, 3.5)

        go("auction", 2.5)
        cap("Auction: pick a viewer and see every ad that competed and why each one won or lost.", 3)
        try:
            page.get_by_role("button", name="Run").first.click(timeout=2500)
        except Exception:
            pass
        page.wait_for_timeout(1500)
        cap("Winners pay VCG second prices: the value their spot took from everyone else.")
        scroll(450, 4)

        go("campaigns", 2.5)
        cap("Campaigns: delivery, budget pacing and learned bidding for 145 advertisers.", 3.5)
        try:
            page.locator("tbody tr").first.click(timeout=2500)
            page.wait_for_timeout(1200)
            cap("Each campaign shows its own lift, measured with a 10% ghost-ad holdout.", 4)
            page.keyboard.press("Escape")
            page.get_by_label("Close details").click(timeout=1500)
        except Exception:
            pass
        page.wait_for_timeout(600)

        go("storm", 2.5)
        cap("Break storm: the same traffic replayed with and without buying ahead.", 4)
        cap("Buying ahead took paid fill during the break from 20% to 86%, with no late answers.")
        scroll(500, 4)

        go("experiments", 2.5)
        cap("Experiments: studies run through the same C++ code via Python bindings.", 3.5)
        cap("Pooling the buy and planning again 5 seconds out raised that to 92%, with no live calls.")
        to_card("Pool the buy, then look again", 4.5)
        cap("Second price against first price, with bidders that learn to shade their bids.")
        to_card("Second price or first price?", 4)
        cap("A PyTorch deep and cross network against the online model, scored on true outcomes.")
        to_card("Linear or deep?", 4)
        cap("Holdouts show last-touch attribution credits ads with 2.6 times what they cause.")
        to_card("Did the ads cause the conversions?", 4)
        cap("Two engines behind a load balancer keep frequency caps by sharing exposures.")
        to_card("Two engines, one frequency cap", 4)

        go("agent", 2.5)
        cap("Agent ops: an AI agent can propose changes over MCP, but a person must approve them.", 4.5)
        go("home", 1.5)
        cap("Built by Giridhar Achuthananda. Code and write-ups: github.com/giridhar1103/BreakStorm", 4.5)
        cap("", 0.6)

        video = page.video.path()
        ctx.close()
        browser.close()

    ffmpeg = imageio_ffmpeg.get_ffmpeg_exe()
    subprocess.run([ffmpeg, "-y", "-loglevel", "error", "-i", video, "-c:v", "libx264", "-preset", "slow", "-crf", "24",
                    "-pix_fmt", "yuv420p", "-movflags", "+faststart", args.out], check=True)
    shutil.rmtree(tmp, ignore_errors=True)
    print(args.out, os.path.getsize(args.out) // 1024, "KB")


if __name__ == "__main__":
    main()
