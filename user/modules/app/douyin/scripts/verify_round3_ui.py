# -*- coding: utf-8 -*-
"""抖音第三轮 bug 的 headless UI 验证（Playwright chromium，无头、不抢焦点）。

覆盖：BUG-2 取关、BUG-6 审核后台越权、BUG-7 夜间设置页对比度、
BUG-8 断网错误页脱敏、BUG-1 上传→转码→发布→feed 闭环、通知主语。

用法：python3 user/modules/app/douyin/scripts/verify_round3_ui.py
前置：douyin --serve 运行在 127.0.0.1:30080；截图输出 static/screenshots/。
"""
import asyncio
import json
import os
import sys
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "static" / "screenshots"
VIDEO = ROOT / "data" / "media" / "videos" / "v001.mp4"
BASE = os.environ.get("BASE", "http://127.0.0.1:30080")

console_errors = []
page_errors = []
checks = []


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


async def shot(page, name, full=False):
    OUT.mkdir(parents=True, exist_ok=True)
    await page.screenshot(path=str(OUT / name), full_page=full)
    print("SHOT", name)


async def goto(page, hash_path, wait=900):
    await page.goto(BASE + "/" + hash_path, wait_until="domcontentloaded")
    await page.wait_for_timeout(wait)


async def login(page):
    await goto(page, "#/login")
    await page.fill("#authAccount", "user01")
    await page.fill("#authPassword", "Passw0rd!")
    await page.click("#authSubmit")
    await page.wait_for_timeout(1200)
    return await page.evaluate("location.hash")


async def contrast(page, selector):
    return await page.evaluate(
        """(selector) => {
          const el = document.querySelector(selector);
          if (!el) return null;
          const parse = (value) => (value.match(/[\\d.]+/g) || []).map(Number);
          const lum = (rgb) => {
            const c = rgb.slice(0, 3).map((v) => {
              v /= 255;
              return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4);
            });
            return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
          };
          let bg = 'rgba(0, 0, 0, 0)';
          let node = el;
          while (node && node !== document.documentElement) {
            const value = getComputedStyle(node).backgroundColor;
            if (value && value !== 'rgba(0, 0, 0, 0)' && value !== 'transparent') { bg = value; break; }
            node = node.parentElement;
          }
          const fg = getComputedStyle(el).color;
          const l1 = lum(parse(fg));
          const l2 = lum(parse(bg));
          const ratio = (Math.max(l1, l2) + 0.05) / (Math.min(l1, l2) + 0.05);
          return { fg, bg, ratio };
        }""",
        selector,
    )


async def main():
    async with async_playwright() as p:
        browser = await p.chromium.launch(headless=True, args=["--no-sandbox"])
        context = await browser.new_context(viewport={"width": 1440, "height": 900})
        page = await context.new_page()
        page.on("console", lambda msg: console_errors.append(msg.text)
                if msg.type == "error" else None)
        page.on("pageerror", lambda exc: page_errors.append(str(exc)))

        # 登录
        hash_after = await login(page)
        check("UI 登录 user01", "#/feed" in hash_after, hash_after)

        # ---- BUG-2 取消关注 ----
        await goto(page, "#/profile/2")
        button = page.locator('[data-action="follow"]').first
        await button.wait_for(state="visible", timeout=8000)
        before_text = (await button.inner_text()).strip()
        follower_before = await page.locator("[data-follower-count]").first.get_attribute("data-raw")
        if before_text == "已关注":
            await button.click()
            await page.wait_for_timeout(1000)
            after_text = (await button.inner_text()).strip()
            follower_after = await page.locator("[data-follower-count]").first.get_attribute("data-raw")
            toast = await page.locator("#toast").inner_text()
            ok = after_text == "关注" and int(follower_after) == int(follower_before) - 1
            check("BUG-2 点击已关注→取消关注", ok,
                  f"{before_text}->{after_text} fans {follower_before}->{follower_after} toast={toast}")
            await shot(page, "r3_unfollow_ok.png", full=True)
            # 恢复关注（不影响用户数据）
            await button.click()
            await page.wait_for_timeout(900)
            restored = (await button.inner_text()).strip()
            check("BUG-2 可再次关注", restored == "已关注", restored)
        else:
            check("BUG-2 点击已关注→取消关注", False, f"初始按钮={before_text}（预期已关注）")

        # ---- BUG-6 审核后台越权 ----
        await goto(page, "#/profile/1")
        admin_links = await page.locator('a[href="#/admin/review"]').count()
        check("BUG-6 普通用户无审核后台入口", admin_links == 0, f"links={admin_links}")
        await goto(page, "#/admin/review")
        body = await page.locator("body").inner_text()
        check("BUG-6 直达 #/admin/review 被拒", "无权限" in body or "没有管理员权限" in body,
              body[:80].replace("\n", " "))
        await shot(page, "r3_admin_denied.png", full=True)
        await goto(page, "#/admin")
        body2 = await page.locator("body").inner_text()
        check("BUG-6 直达 #/admin 被拒", "无权限" in body2 or "没有管理员权限" in body2,
              body2[:80].replace("\n", " "))

        # ---- BUG-7 夜间设置页对比度 ----
        await goto(page, "#/settings")
        await page.click('[data-action="theme"][data-theme="dark"]')
        await page.wait_for_timeout(500)
        ratios = []
        for index in range(4):
            value = await contrast(page, f"section:nth-of-type({index + 1}) h2")
            if value:
                ratios.append(value["ratio"])
        lowest = min(ratios) if ratios else 0
        check("BUG-7 夜间设置页标题对比度≥4.5", lowest >= 4.5,
              f"ratios={[round(r, 2) for r in ratios]}")
        await shot(page, "r3_dark_settings.png", full=True)
        # 恢复日间，避免影响后续截图
        await page.click('[data-action="theme"][data-theme="light"]')
        await page.wait_for_timeout(300)

        # ---- BUG-8 断网错误页脱敏 ----
        await goto(page, "#/feed")
        await context.set_offline(True)
        await goto(page, "#/video/1", wait=1500)
        body3 = await page.locator("body").inner_text()
        leaks = [token for token in ["127.0.0.1", "30080", "--serve", "Failed to fetch", "ffprobe"]
                 if token in body3]
        check("BUG-8 断网错误页不暴露内网信息", not leaks, f"leaks={leaks}")
        check("BUG-8 断网有可理解提示", "网络" in body3 or "暂时不可用" in body3,
              body3[:80].replace("\n", " "))
        await shot(page, "r3_offline.png", full=True)
        await context.set_offline(False)

        # ---- BUG-1 上传→转码→发布→feed（真实 1.7MB v001） ----
        await goto(page, "#/publish")
        title = "R3 UI 闭环 " + str(int(asyncio.get_event_loop().time()))[-5:]
        await page.set_input_files("#fileInput", str(VIDEO))
        await page.fill("#titleInput", title)
        await page.fill("#descInput", "第三轮 P0 闭环验证")
        await page.locator("#tagPicker input[type=checkbox]").first.check()
        await page.wait_for_timeout(300)
        await page.click("#publishSubmit")
        await page.wait_for_selector("#publishToFeed:not([disabled])", timeout=180000)
        notice = await page.locator("#publishNotice").inner_text()
        check("BUG-1 上传成功（202→草稿）", "上传成功" in notice, notice[:100])
        await shot(page, "r3_upload_ok.png", full=True)
        await page.click("#publishToFeed")
        await page.wait_for_timeout(1800)
        hash_after_publish = await page.evaluate("location.hash")
        body4 = await page.locator("body").inner_text()
        check("BUG-1 发布成功进入详情", "#/video/" in hash_after_publish, hash_after_publish)
        check("BUG-1 详情无 ffprobe 泄漏", "ffprobe" not in body4, "")
        await shot(page, "r3_published.png", full=True)
        await goto(page, "#/feed", wait=1400)
        feed_text = await page.locator("body").inner_text()
        check("BUG-1 新作品出现在 Feed", title in feed_text, title)
        await shot(page, "r3_feed_new.png", full=True)

        # ---- 通知主语（BUG-3/4/9/10 UI 侧） ----
        # 先通过 API 让 user03 关注 user02，确保「新粉丝」通知存在且最新。
        def api_login(account):
            request = urllib.request.Request(
                BASE + "/api/auth/login",
                data=json.dumps({"account": account, "password": "Passw0rd!"}).encode(),
                headers={"Content-Type": "application/json"}, method="POST")
            with urllib.request.urlopen(request, timeout=10) as response:
                return json.loads(response.read())["token"]

        token3 = api_login("user03")
        request = urllib.request.Request(
            BASE + "/api/users/3/follow?followee_id=2", method="POST",
            headers={"Authorization": "Bearer " + token3})
        urllib.request.urlopen(request, timeout=10).read()
        await goto(page, "#/messages", wait=1200)
        msg_text = await page.locator("body").inner_text()
        check("通知含点赞主语", "赞了你的作品" in msg_text and "背包客阿远" in msg_text, "")
        check("通知含回复", "回复了你的评论" in msg_text, "")
        await shot(page, "r3_messages.png", full=True)
        # 切到 user02 检查「新粉丝」通知（被关注者是 user02，user01 页面查不到）。
        # 只删 localStorage 不够：AUTH 还在内存里，改 hash 会被登录页弹回 feed。
        # 必须先 reload 文档，让 app.js 重新从 localStorage 初始化未登录态。
        await page.evaluate("localStorage.removeItem('douyin_token')")
        await page.reload(wait_until="domcontentloaded")
        await page.wait_for_timeout(600)
        await goto(page, "#/login")
        await page.fill("#authAccount", "user02")
        await page.fill("#authPassword", "Passw0rd!")
        await page.click("#authSubmit")
        await page.wait_for_timeout(1200)
        await goto(page, "#/messages", wait=1200)
        msg2_text = await page.locator("body").inner_text()
        check("通知含新粉丝", "关注了你" in msg2_text and "橘猫日记" in msg2_text, "")
        await shot(page, "r3_messages_u02.png", full=True)
        # 清理：user03 取消对 user02 的关注（通知保留，属于验证数据）。
        request = urllib.request.Request(
            BASE + "/api/users/3/follow?followee_id=2", method="DELETE",
            headers={"Authorization": "Bearer " + token3})
        urllib.request.urlopen(request, timeout=10).read()

        await browser.close()

    noise = [text for text in console_errors
             if "/media/" not in text and "favicon" not in text
             and "ERR_INTERNET_DISCONNECTED" not in text]
    print(f"\nCONSOLE_ERRORS={len(noise)} PAGE_ERRORS={len(page_errors)}")
    if noise:
        print("CONSOLE:", noise[:5])
    if page_errors:
        print("PAGE:", page_errors[:5])
    failed = [name for name, ok, _ in checks if not ok]
    print(f"SUMMARY total={len(checks)} passed={len(checks) - len(failed)} failed={len(failed)}")
    if failed:
        print("FAILED: " + ", ".join(failed))
        return 1
    if page_errors or noise:
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
