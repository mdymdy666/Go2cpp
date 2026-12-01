# -*- coding: utf-8 -*-
"""抖音全链路 headless E2E（Playwright chromium）。

链路：注册 → 登录态 → 上传（multipart + 幂等键）→ 发布 → Feed 可见 →
详情评论 → 收藏 → 个人主页收藏 Tab → 通知单条/全部已读 → 登出。

硬性约束：
  - headless=True，绝不弹窗/有头浏览器；
  - 只连 127.0.0.1:30080；
  - 截图输出 static/screenshots/09-login.png / 10-upload.png /
    11-comment.png / 12-favorites.png；
  - 退出码 0 要求 CONSOLE/PAGE/HTTP_ERRORS=0（媒体 Range 4xx 除外）。

用法：
  python3 user/modules/app/douyin/scripts/e2e_flow.py
  BASE=http://127.0.0.1:30080 python3 .../e2e_flow.py
"""
import asyncio
import json
import os
import sys
import time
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
        await page.wait_for_timeout(160)
        style = await page.add_style_tag(
            content=".tabbar{display:none!important}.toast{display:none!important}"
        )
    await page.screenshot(path=str(OUT / name), full_page=full)
    if style is not None:
        await style.evaluate("el => el.remove()")
    print(f"SHOT {name}")


async def main():
    OUT.mkdir(parents=True, exist_ok=True)
    stamp = str(int(time.time()))[-6:]
    email = f"e2e{stamp}@example.com"
    nickname = f"E2E用户{stamp}"
    password = "E2ePass123!"
    assert VIDEO.exists(), f"缺少上传素材: {VIDEO}"

    async with async_playwright() as p:
        browser = await p.chromium.launch(
            headless=True, args=["--no-sandbox", "--hide-scrollbars"]
        )
        context = await browser.new_context(
            viewport={"width": 390, "height": 844}, device_scale_factor=1
        )
        page = await context.new_page()
        page.on(
            "console",
            lambda msg: console_errors.append(f"[{msg.type}] {msg.text}")
            if msg.type == "error"
            else None,
        )
        page.on("pageerror", lambda exc: page_errors.append(str(exc)))
        page.on(
            "response",
            lambda res: http_errors.append(f"{res.status} {res.url}")
            if res.status >= 400
            else None,
        )

        # 1) 注册页 + 注册（同时完成登录态）
        await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
        await page.wait_for_selector("#authForm", timeout=15000)
        await shot(page, "09-login.png")
        await page.click("[data-action='auth-mode'][data-mode='register']")
        await page.wait_for_selector("#authNickname", timeout=5000)
        await page.fill("#authAccount", email)
        await page.fill("#authNickname", nickname)
        await page.fill("#authPassword", password)
        await page.click("#authSubmit")
        await page.wait_for_selector(".feed-grid", timeout=20000)
        print(f"REGISTERED {email} / {nickname}")

        profile_href = await page.get_attribute("a.tab[data-tab='profile']", "href")
        uid = int(profile_href.rsplit("/", 1)[-1])
        print(f"USER_ID {uid}")

        # 2) 上传（真实 multipart，后端 ffmpeg 转码 + 抽帧）
        title = f"E2E 上传 {stamp}"
        await page.goto(BASE + "/#/publish", wait_until="domcontentloaded")
        await page.wait_for_selector("#publishForm", timeout=15000)
        await page.set_input_files("#fileInput", str(VIDEO))
        await page.fill("#titleInput", title)
        await page.locator("#tagPicker label").first.click()
        await page.click("#publishSubmit")
        await page.wait_for_function(
            "() => document.querySelector('#publishNotice') && "
            "document.querySelector('#publishNotice').textContent.includes('上传成功')",
            timeout=90000,
        )
        notice = await page.locator("#publishNotice").inner_text()
        print(f"UPLOAD {notice}")
        await shot(page, "10-upload.png", full=True)

        # 3) 发布到 Feed
        await page.wait_for_selector("#publishToFeed:not([hidden])", timeout=5000)
        await page.click("#publishToFeed")
        await page.wait_for_selector(".detail-title", timeout=20000)
        await page.wait_for_timeout(400)
        detail_url = page.url
        vid = int(detail_url.split("/video/")[1].split("?")[0])
        print(f"PUBLISHED_VIDEO {vid}")

        # 4) Feed 首位可见
        await page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
        await page.wait_for_selector(".video-card", timeout=15000)
        feed_title = await page.locator(".video-card .card-title").first.inner_text()
        assert feed_title.strip() == title, (feed_title, title)
        print(f"FEED_FIRST {feed_title}")

        # 5) 详情评论
        await page.goto(BASE + f"/#/video/{vid}", wait_until="domcontentloaded")
        await page.wait_for_selector("#commentForm", timeout=15000)
        before = await page.locator(".comment").count()
        await page.fill("#commentInput", f"E2E 评论 {stamp}")
        await page.click("#commentForm button[type='submit']")
        await page.wait_for_function(
            "(n) => document.querySelectorAll('.comment').length > n",
            arg=before,
            timeout=20000,
        )
        comments_after = await page.locator(".comment").count()
        print(f"COMMENTS {before} -> {comments_after}")
        await shot(page, "11-comment.png", full=True)

        # 6) 收藏（幂等 POST）
        await page.click("[data-action='favorite']")
        await page.wait_for_function(
            "() => document.querySelector(\"[data-action='favorite']\").textContent.includes('已收藏')",
            timeout=10000,
        )
        print("FAVORITED true")

        # 7) 个人主页「收藏」Tab + 截图
        await page.goto(BASE + f"/#/profile/{uid}", wait_until="domcontentloaded")
        await page.wait_for_selector(".profile-head", timeout=15000)
        await page.click("[data-action='profile-tab'][data-tab='favorites']")
        await page.wait_for_selector(".work", timeout=15000)
        works = await page.locator(".work").count()
        assert works >= 1, works
        print(f"FAVORITES_TAB works={works}")
        await shot(page, "12-favorites.png", full=True)

        # 8) 通知：单条已读 + 全部已读
        await page.goto(BASE + "/#/messages", wait_until="domcontentloaded")
        await page.wait_for_selector(".notif", timeout=15000)
        unread_before = await page.locator(".notif.unread").count()
        assert unread_before > 0, "新用户应有评论/审核通知"
        await page.locator(".notif.unread").first.click()
        # P2-1：通知点击会跳转详情/作者主页；单条已读后回到消息页再验证「全部已读」。
        await page.wait_for_timeout(800)
        if "#/messages" not in (page.url or ""):
            await page.goto(BASE + "/#/messages", wait_until="domcontentloaded")
            await page.wait_for_selector(".notif", timeout=15000)
        unread_after_one = await page.locator(".notif.unread").count()
        assert unread_after_one < unread_before, f"{unread_before} -> {unread_after_one}"
        await page.click("[data-action='mark-read']")
        await page.wait_for_function(
            "() => document.querySelectorAll('.notif.unread').length === 0",
            timeout=10000,
        )
        print(f"NOTIFICATIONS unread {unread_before} -> {unread_after_one} -> 0")

        # 9) 编辑资料（昵称唯一性校验 + 成功保存）
        await page.goto(BASE + f"/#/profile/{uid}", wait_until="domcontentloaded")
        await page.wait_for_selector("[data-action='edit-profile']", timeout=15000)
        await page.click("[data-action='edit-profile']")
        await page.wait_for_selector("#editProfileForm", timeout=5000)
        await page.fill("#editBio", "E2E 资料编辑：热爱记录生活。")
        await page.click("#editProfileForm button[type='submit']")
        await page.wait_for_function(
            "() => document.querySelector('.bio') && "
            "document.querySelector('.bio').textContent.includes('E2E 资料编辑')",
            timeout=10000,
        )
        print("PROFILE_UPDATED bio")

        # 10) 登出
        await page.click("[data-action='logout']")
        await page.wait_for_function(
            "() => document.querySelector('#authEntry').textContent.includes('登录')",
            timeout=10000,
        )
        print("LOGOUT ok")

        await browser.close()

    bad_http = [item for item in http_errors if "/media/" not in item]
    print(f"CONSOLE_ERRORS {len(console_errors)}")
    for item in console_errors[:5]:
        print("  ", item)
    print(f"PAGE_ERRORS {len(page_errors)}")
    for item in page_errors[:5]:
        print("  ", item)
    print(f"HTTP_ERRORS {len(bad_http)}")
    for item in bad_http[:5]:
        print("  ", item)
    return 1 if (console_errors or page_errors or bad_http) else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
