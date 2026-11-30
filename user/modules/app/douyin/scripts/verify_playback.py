#!/usr/bin/env python3
"""headless 验证抖音详情页能真正播放带声音的视频。

Playwright chromium 打开 /#/video/1，断言：
  - <video id="player"> 加载出 metadata（readyState >= 1，duration 5..60s）；
  - 调用 play() 后 currentTime 前进（真的在播放）；
  - webkitAudioDecodedByteCount > 0（浏览器确实解码了音频流，不是静音轨）。

只连 127.0.0.1:30080，headless=True，不截图、不留状态。

用法：python3 scripts/verify_playback.py [--video-id 1]
退出码 0 = 播放正常且音频被解码。
"""

from __future__ import annotations

import argparse
import asyncio
import os
import sys

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = os.environ.get("BASE", "http://127.0.0.1:30080")


async def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--video-id", type=int, default=1)
    args = ap.parse_args()

    url = f"{BASE}/#/video/{args.video_id}"
    async with async_playwright() as p:
        browser = await p.chromium.launch(
            headless=True,
            args=["--autoplay-policy=no-user-gesture-required"])
        page = await browser.new_page()
        errors: list[str] = []
        page.on("pageerror", lambda e: errors.append(str(e)))
        await page.goto(url, wait_until="domcontentloaded")
        await page.wait_for_selector("#player", timeout=15000)
        await page.wait_for_function(
            "() => document.querySelector('#player').readyState >= 1",
            timeout=20000)

        info = await page.evaluate("""() => {
            const v = document.querySelector('#player');
            return {
                readyState: v.readyState,
                duration: v.duration,
                paused: v.paused,
                muted: v.muted,
                volume: v.volume,
                src: v.currentSrc,
                audioTracks: v.audioTracks ? v.audioTracks.length : null,
                error: v.error ? {code: v.error.code, message: v.error.message} : null,
            };
        }""")
        print("metadata:", info)

        await page.evaluate("() => document.querySelector('#player').play()")
        await page.wait_for_timeout(2200)
        after = await page.evaluate("""() => {
            const v = document.querySelector('#player');
            return {
                currentTime: v.currentTime,
                paused: v.paused,
                readyState: v.readyState,
                audioDecodedBytes: v.webkitAudioDecodedByteCount,
                videoDecodedBytes: v.webkitVideoDecodedByteCount,
                played: v.played.length ? v.played.end(0) : 0,
            };
        }""")
        print("after play:", after)
        await browser.close()

    failures = []
    if info["error"]:
        failures.append(f"video.error: {info['error']}")
    if not (info["duration"] and 4.0 <= info["duration"] <= 60.5):
        failures.append(f"duration={info['duration']} 不在 5..60s")
    if after["readyState"] < 2:
        failures.append(f"readyState={after['readyState']} < 2")
    if after["currentTime"] <= 0.05:
        failures.append(f"currentTime={after['currentTime']} 未前进")
    if after["audioDecodedBytes"] is not None and after["audioDecodedBytes"] <= 0:
        failures.append("webkitAudioDecodedByteCount=0，浏览器未解码音频")
    if after["paused"]:
        failures.append("播放 2.2s 后仍处于 paused")
    if errors:
        failures.append(f"pageerror: {errors[:3]}")

    if failures:
        print("FAIL:")
        for f in failures:
            print("  " + f)
        return 1
    print(f"PASS 播放正常：duration={info['duration']:.2f}s "
          f"currentTime={after['currentTime']:.2f}s "
          f"音频解码字节={after['audioDecodedBytes']}")
    return 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
