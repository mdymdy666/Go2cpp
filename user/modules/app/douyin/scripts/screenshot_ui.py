# -*- coding: utf-8 -*-
"""抖音前端 headless 冒烟 + 截图（Playwright Python）。

约束（硬性）：
  - 只允许 headless=True；绝不启动有头浏览器、绝不 xdg-open；
  - 依赖：python3 -m pip install playwright && python3 -m playwright install chromium
用法：
  python3 user/modules/app/douyin/scripts/screenshot_ui.py
  BASE=http://127.0.0.1:30080 python3 .../screenshot_ui.py

前置：douyin --serve 已运行在 BASE（默认 127.0.0.1:30080）。
输出：static/screenshots/*.png；控制台打印断言与 0 error 统计。
"""
import asyncio
import os
import sys
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "static" / "screenshots"
VIDEO = ROOT / "data" / "media" / "videos" / "v001.mp4"
BASE = os.environ.get("BASE", "http://127.0.0.1:30080")

console_errors = []
page_errors = []
http_errors = []


async def shot(page, name, full=False):
    style = None
    if full:
        await page.evaluate("window.scrollTo(0, 0)")
        await page.wait_for_timeout(180)
        # 全页截图中隐藏 fixed 导航/浮层，避免被渲染到长图中部。
        style = await page.add_style_tag(content=".tabbar{display:none!important}.toast{display:none!important}")
    await page.screenshot(path=str(OUT / name), full_page=full)
    if style is not None:
        await style.evaluate("el => el.remove()")
    print(f"SHOT {name}")


async def main():
    OUT.mkdir(parents=True, exist_ok=True)
    async with async_playwright() as p:
        browser = await p.chromium.launch(headless=True, args=["--no-sandbox", "--hide-scrollbars"])
        context = await browser.new_context(viewport={"width": 390, "height": 844}, device_scale_factor=1)
        page = await context.new_page()
        page.on("console", lambda msg: console_errors.append(f"[{msg.type}] {msg.text}") if msg.type == "error" else None)
        page.on("pageerror", lambda exc: page_errors.append(str(exc)))
        page.on("response", lambda res: http_errors.append(f"{res.status} {res.url}") if res.status >= 400 else None)

        # 1) Feed + 无限滚动
        await page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
        await page.wait_for_selector(".video-card", timeout=15000)
        first = await page.locator(".video-card").count()
        await page.evaluate("window.scrollTo(0, document.body.scrollHeight)")
        await page.wait_for_timeout(1500)
        second = await page.locator(".video-card").count()
        print(f"FEED_CARDS {first} -> {second}")
        await page.evaluate("window.scrollTo(0, 0)")
        await page.wait_for_timeout(200)
        await shot(page, "01-feed-mobile.png")

        # 2) 视频详情 + 点赞
        await page.goto(BASE + "/#/video/1", wait_until="domcontentloaded")
        await page.wait_for_selector(".detail-title", timeout=15000)
        await page.wait_for_timeout(500)
        title = await page.locator(".detail-title").inner_text()
        comments = await page.locator(".comment").count()
        await page.click("[data-action='like']")
        await page.wait_for_timeout(600)
        like_class = await page.locator("[data-action='like']").get_attribute("class") or ""
        assert "liked" in like_class, like_class
        print(f"VIDEO_TITLE {title}")
        print(f"COMMENTS {comments} LIKE_CLASS {like_class}")
        await shot(page, "02-video-mobile.png", full=True)
        await page.evaluate("document.getElementById('toast')?.classList.remove('show')")

        # 3) 个人主页（粉丝数走 /api/users/:id/stats）
        await page.goto(BASE + "/#/profile/1", wait_until="domcontentloaded")
        await page.wait_for_selector(".profile-stats", timeout=15000)
        stats = await page.locator(".profile-stat").all_inner_texts()
        works = await page.locator(".work").count()
        print(f"PROFILE_STATS {stats} WORKS {works}")
        await shot(page, "03-profile-mobile.png", full=True)

        # 4) 搜索默认页 + 输入“猫”
        await page.goto(BASE + "/#/search", wait_until="domcontentloaded")
        await page.wait_for_selector("#searchInput", timeout=15000)
        await shot(page, "04-search-mobile.png")
        await page.fill("#searchInput", "猫")
        await page.wait_for_timeout(700)
        results = await page.locator(".result-card").count()
        assert results > 0, "搜索“猫”没有结果"
        print(f"SEARCH_RESULTS 猫 = {results}")
        await shot(page, "05-search-results-mobile.png", full=True)

        # 5) 消息页 + 未读红点
        await page.goto(BASE + "/#/messages", wait_until="domcontentloaded")
        await page.wait_for_selector(".notif, .state", timeout=15000)
        notifs = await page.locator(".notif").count()
        unread = await page.locator(".notif.unread").count()
        dot_hidden = await page.locator("#unreadDot").get_attribute("hidden")
        print(f"NOTIFS {notifs} UNREAD {unread} DOT_HIDDEN {dot_hidden}")
        await shot(page, "06-messages-mobile.png", full=True)

        # 6) 发布页：真实文件选择 + 表单校验（不会上传）
        await page.goto(BASE + "/#/publish", wait_until="domcontentloaded")
        await page.wait_for_selector("#publishForm", timeout=15000)
        await page.set_input_files("#fileInput", str(VIDEO))
        await page.fill("#titleInput", "周末 citywalk 记录")
        await page.locator("#tagPicker label").first.click()
        await page.wait_for_timeout(300)
        await page.click("#publishSubmit")
        await page.wait_for_timeout(400)
        notice = await page.locator("#publishNotice").inner_text()
        assert "校验通过" in notice, notice
        print(f"PUBLISH_NOTICE {notice}")
        await shot(page, "07-publish-mobile.png", full=True)

        # 7) 桌面端 Feed
        await page.set_viewport_size({"width": 1280, "height": 900})
        await page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
        await page.wait_for_selector(".video-card", timeout=15000)
        await page.wait_for_timeout(400)
        await shot(page, "08-feed-desktop.png")

        await browser.close()

    print(f"CONSOLE_ERRORS {len(console_errors)}")
    for item in console_errors[:5]:
        print("  ", item)
    print(f"PAGE_ERRORS {len(page_errors)}")
    for item in page_errors[:5]:
        print("  ", item)
    # 视频 4xx/5xx 可能来自浏览器编解码/取消 Range，不算页面失败。
    bad_http = [item for item in http_errors if "/media/videos/" not in item]
    print(f"HTTP_ERRORS {len(bad_http)}")
    for item in bad_http[:5]:
        print("  ", item)
    return 1 if (page_errors or bad_http) else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
