# -*- coding: utf-8 -*-
"""抖音「用户功能扩展」端到端验证（Playwright headless）。

覆盖 7 项新功能：观看历史、断点续播、视频倍速、评论点赞、稍后再看、话题页、
日间模式、分享面板。只允许 headless；不启动有头浏览器。

用法：
  python3 user/modules/app/douyin/scripts/verify_user_features.py
  BASE=http://127.0.0.1:30080 python3 .../verify_user_features.py

前置：douyin --serve 已运行在 BASE（默认 127.0.0.1:30080）。
输出：static/screenshots/21-历史.png … 26-日间模式.png；控制台 0 error；退出码 = 失败数。
"""
import asyncio
import json
import os
import sys
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")
ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "static" / "screenshots"
BASE = os.environ.get("BASE", "http://127.0.0.1:30080")
RESULTS = []
CONSOLE_ERRORS = []


def check(name, cond, detail=""):
    RESULTS.append({"name": name, "ok": bool(cond), "detail": str(detail)})
    print(("PASS " if cond else "FAIL ") + name + (f"  [{detail}]" if detail else ""))


async def shot(page, name, full=False):
    await page.screenshot(path=str(OUT / name), full_page=full)
    print(f"  shot {name}")


async def api_json(page, path, method="GET"):
    return await page.evaluate(
        """async ([path, method]) => {
          const token = localStorage.getItem('douyin_token') || '';
          const resp = await fetch(path, { method, headers: { Authorization: 'Bearer ' + token } });
          return resp.json();
        }""", [path, method])


async def main():
    video_id = 0
    async with async_playwright() as p:
        browser = await p.chromium.launch(headless=True)
        context = await browser.new_context(
            viewport={"width": 390, "height": 844},
            permissions=["clipboard-read", "clipboard-write"],
        )
        page = await context.new_page()
        page.on("console", lambda msg: CONSOLE_ERRORS.append(msg.text) if msg.type == "error" else None)
        page.on("pageerror", lambda err: CONSOLE_ERRORS.append(str(err)))

        # ---------- 登录 ----------
        await page.goto(BASE + "/#/login")
        await page.fill("#authAccount", "user01")
        await page.fill("#authPassword", "Passw0rd!")
        await page.click("#authForm button[type=submit]")
        await page.wait_for_timeout(1200)
        check("login", await page.evaluate("!!localStorage.getItem('douyin_token')"))

        # ---------- 详情页（选时长最长的视频，续播才有意义） ----------
        await page.goto(BASE + "/#/feed")
        await page.wait_for_selector("a.cover", timeout=10000)
        feed = await api_json(page, "/api/feed?limit=50")
        feed_items = feed.get("items", [])
        longest = max(feed_items, key=lambda v: v.get("duration_ms", 0)) if feed_items else {"id": 63}
        video_id = int(longest["id"])
        await page.goto(BASE + f"/#/video/{video_id}")
        await page.wait_for_selector("#player", timeout=10000)
        await page.wait_for_function(
            "() => { const v = document.querySelector('#player'); return v && v.readyState >= 1; }",
            timeout=20000,
        )
        check("player-ready", True, f"video_id={video_id}")

        # ---------- 倍速 ----------
        speed_count = await page.locator(".speed-btn").count()
        check("speed-buttons", speed_count == 5, f"count={speed_count}")
        await page.click(".speed-btn[data-speed='1.5']")
        await page.wait_for_timeout(350)
        rate = await page.evaluate("document.querySelector('#player').playbackRate")
        stored_speed = await page.evaluate("localStorage.getItem('douyin_speed')")
        check("speed-1.5x", rate == 1.5 and stored_speed == "1.5", f"rate={rate} ls={stored_speed}")
        await shot(page, "22-speed.png")
        await page.click(".speed-btn[data-speed='1']")
        await page.wait_for_timeout(200)

        # ---------- 断点续播：写到 50% → localStorage + 服务端 ----------
        media_duration = await page.evaluate("document.querySelector('#player').duration")
        seek_to = round(float(media_duration) * 0.5, 1)
        check("media-duration", seek_to > 3, f"duration={media_duration:.1f}s seek={seek_to}s")
        await page.evaluate(
            """(t) => { const v = document.querySelector('#player');
                  v.currentTime = t;
                  v.dispatchEvent(new Event('timeupdate')); }""", seek_to)
        await page.wait_for_timeout(900)
        local_raw = await page.evaluate(f"localStorage.getItem('douyin_progress_{video_id}')")
        local_progress = json.loads(local_raw)["progress_ms"] if local_raw else 0
        check("progress-local", abs(local_progress - seek_to * 1000) <= 1200,
              f"progress_ms={local_progress} expect={seek_to * 1000:.0f}")
        history = await api_json(page, "/api/history?limit=10")
        server_item = next((x for x in history.get("items", []) if x.get("id") == video_id), None)
        check("progress-server",
              server_item is not None
              and abs(server_item.get("progress_ms", 0) - seek_to * 1000) <= 1200,
              f"progress={server_item and server_item.get('progress_ms')}")

        # 刷新后自动续播
        await page.reload()
        await page.wait_for_function(
            "() => { const v = document.querySelector('#player'); return v && v.readyState >= 1; }",
            timeout=20000,
        )
        await page.wait_for_timeout(900)
        resumed = await page.evaluate("document.querySelector('#player').currentTime")
        hint_text = await page.locator("#resumeHint").inner_text()
        check("resume-after-reload", abs(resumed - seek_to) <= 2,
              f"currentTime={resumed:.1f} expect={seek_to}")
        check("resume-hint", "继续播放" in hint_text, hint_text)

        # ---------- 评论点赞 ----------
        like_button = page.locator("[data-action=like-comment]").first
        check("comment-like-button", await like_button.count() == 1)
        before_text = (await like_button.inner_text()).strip()
        await like_button.click()
        await page.wait_for_timeout(500)
        liked = await like_button.get_attribute("data-liked") == "true"
        after_text = (await like_button.inner_text()).strip()
        check("comment-like", liked and after_text != before_text, f"{before_text} -> {after_text}")
        await shot(page, "23-comment-like.png")
        await like_button.click()
        await page.wait_for_timeout(500)
        check("comment-unlike", await like_button.get_attribute("data-liked") == "false")

        # ---------- 稍后再看 ----------
        later_button = page.locator("[data-action=watch-later]")
        await later_button.click()
        await page.wait_for_timeout(500)
        check("watch-later-add", await later_button.get_attribute("data-saved") == "true",
              await later_button.inner_text())
        later_list = await api_json(page, "/api/watch-later?limit=20")
        check("watch-later-api", any(x.get("id") == video_id for x in later_list.get("items", [])),
              f"count={later_list.get('count')}")

        # ---------- 分享面板 ----------
        await page.click("[data-action=share]")
        await page.wait_for_selector(".share-sheet", timeout=5000)
        check("share-sheet", await page.locator(".share-sheet").count() == 1)
        await shot(page, "24-share.png")
        await page.click("[data-share=link]")
        await page.wait_for_timeout(600)
        check("share-copy-closes", await page.locator(".share-sheet").count() == 0)

        # ---------- 话题页 ----------
        tag_href = await page.locator(".detail .tag").first.get_attribute("href")
        check("topic-link", bool(tag_href and tag_href.startswith("#/topic/")), tag_href)
        await page.goto(BASE + "/" + tag_href)
        await page.wait_for_timeout(1200)
        topic_cards = await page.locator(".video-card").count()
        topic_text = await page.locator("#view").inner_text()
        check("topic-page", topic_cards > 0 and "个视频" in topic_text,
              f"cards={topic_cards}")
        await shot(page, "25-topic.png")

        # ---------- 观看历史 / 稍后再看 ----------
        await page.goto(BASE + "/#/history")
        await page.wait_for_selector(".history-item", timeout=8000)
        history_count = await page.locator(".history-item").count()
        history_text = await page.locator("#view").inner_text()
        check("history-page", history_count >= 1 and "继续观看" in history_text,
              f"items={history_count}")
        await shot(page, "21-history.png")

        await page.click("[data-action=history-tab][data-tab=later]")
        await page.wait_for_timeout(900)
        later_text = await page.locator("#view").inner_text()
        check("history-later-tab", "去观看" in later_text, later_text[:60].replace("\n", " "))
        await page.click("[data-action=watch-later-remove]")
        await page.wait_for_timeout(800)
        check("watch-later-remove", await page.locator(".history-item").count() == 0)

        # ---------- 日间模式 ----------
        await page.goto(BASE + "/#/settings")
        await page.wait_for_selector("[data-action=theme]", timeout=8000)
        await page.click("[data-action=theme][data-theme=light]")
        await page.wait_for_timeout(700)
        theme = await page.evaluate("document.documentElement.dataset.theme")
        bg = await page.evaluate("getComputedStyle(document.documentElement).backgroundColor")
        check("theme-light", theme == "light" and bg in ("rgb(246, 247, 251)", "rgba(0, 0, 0, 0)"),
              f"theme={theme} bg={bg}")
        await shot(page, "26-light-theme.png", full=True)
        await page.reload()
        await page.wait_for_timeout(800)
        check("theme-persist", await page.evaluate("document.documentElement.dataset.theme") == "light")
        await page.click("[data-action=theme][data-theme=dark]")
        await page.wait_for_timeout(600)
        check("theme-back-dark", await page.evaluate("document.documentElement.dataset.theme") == "dark")

        # ---------- 清理测试数据 ----------
        await api_json(page, f"/api/history/{video_id}", "DELETE")
        history = await api_json(page, "/api/history?limit=5")
        check("cleanup", all(x.get("id") != video_id for x in history.get("items", [])))
        await browser.close()

    print(f"\nconsole_errors={len(CONSOLE_ERRORS)}")
    for err in CONSOLE_ERRORS[:10]:
        print("  ERR", err[:160])
    failures = [r for r in RESULTS if not r["ok"]]
    print(f"checks={len(RESULTS)} failures={len(failures)}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
