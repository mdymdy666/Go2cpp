# -*- coding: utf-8 -*-
"""L1 直播前端验证（headless）：开播 → 观看 → 弹幕 → 结束。

BASE 环境变量指定服务地址，默认 http://127.0.0.1:30080。
"""
import asyncio
import os
import sys

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = os.environ.get("BASE", "http://127.0.0.1:30080")
checks = []
errors = []


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


async def login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_timeout(700)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", "Passw0rd!")
    await page.click("#authSubmit")
    await page.wait_for_timeout(1200)


async def main():
    async with async_playwright() as p:
        browser = await p.chromium.launch(headless=True, args=["--no-sandbox"])
        ctx1 = await browser.new_context(viewport={"width": 1280, "height": 860})
        p1 = await ctx1.new_page()
        p1.on("pageerror", lambda e: errors.append(str(e)))
        p1.on("console", lambda m: errors.append(m.text)
              if m.type == "error" and "favicon" not in m.text and "/media/" not in m.text
              else None)
        await login(p1, "user01")
        await p1.goto(BASE + "/#/live", wait_until="domcontentloaded")
        await p1.wait_for_timeout(900)
        check("A1 直播列表页有开播按钮", await p1.locator('[data-action="live-start"]').count() == 1)
        await p1.fill("#liveTitle", "L1 前端验证直播")
        await p1.click('[data-action="live-start"]')
        await p1.wait_for_timeout(1600)
        hash_after = await p1.evaluate("location.hash")
        check("A2 开播后进入房间", "#/live/" in hash_after, hash_after)
        session_id = int(hash_after.rsplit("/", 1)[-1]) if "#/live/" in hash_after else 0
        body1 = await p1.locator("body").inner_text()
        check("A3 房间页显示直播中", "直播中" in body1)

        ctx2 = await browser.new_context(viewport={"width": 1280, "height": 860})
        p2 = await ctx2.new_page()
        p2.on("pageerror", lambda e: errors.append(str(e)))
        await login(p2, "user02")
        await p2.goto(BASE + f"/#/live/{session_id}", wait_until="domcontentloaded")
        await p2.wait_for_timeout(1200)
        paused = await p2.evaluate(
            "(() => { const v = document.querySelector('.live-video'); return v ? v.paused : null; })()")
        check("B1 占位视频自动播放", paused is False, f"paused={paused}")
        await p2.fill("#liveInput", "L1 测试弹幕")
        await p2.click('[data-action="live-send"]')
        await p2.wait_for_timeout(900)
        local = await p2.locator("#liveChat").inner_text()
        check("B2 发送后本地出现弹幕", "L1 测试弹幕" in local)

        seen = False
        for _ in range(10):
            await p1.wait_for_timeout(700)
            text = await p1.locator("#liveChat").inner_text()
            if "L1 测试弹幕" in text:
                seen = True
                break
        check("C1 对方 5s 内看到弹幕", seen)

        await p1.click('[data-action="live-end"]')
        await p1.wait_for_timeout(1300)
        body1b = await p1.locator("body").inner_text()
        check("D1 主播页显示已结束", "直播已结束" in body1b)

        await p2.reload(wait_until="domcontentloaded")
        await p2.wait_for_timeout(1100)
        body2 = await p2.locator("body").inner_text()
        check("D2 观众页显示已结束", "直播已结束" in body2)
        check("D3 结束后无输入框", await p2.locator("#liveInput").count() == 0)
        check("E 无页面 JS 异常", not errors, str(errors[:2]))
        await browser.close()

    failed = [name for name, ok, _ in checks if not ok]
    print(f"checks={len(checks)} failures={len(failed)}")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
