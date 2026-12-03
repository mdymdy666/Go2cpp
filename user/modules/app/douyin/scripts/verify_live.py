# -*- coding: utf-8 -*-
"""L1 直播前端验证（headless）：开播 → 观看 → 弹幕 → 结束。

BASE 环境变量指定服务地址，默认 http://127.0.0.1:30080。
"""
import asyncio
import os
import sys
import time

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = os.environ.get("BASE", "http://127.0.0.1:30080")
checks = []
errors = []


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


async def wait_until(page, expression, timeout_s=5.0, interval_ms=200):
    """轮询 JS 表达式直到为真；超时返回 False（不抛异常，便于 check 计失败）。"""
    start = time.monotonic()
    while True:
        try:
            if await page.evaluate(expression):
                return True
        except Exception:
            pass  # 导航中执行上下文可能被销毁，下一轮重试
        if time.monotonic() - start >= timeout_s:
            return False
        await page.wait_for_timeout(interval_ms)


async def wait_video_start(page, timeout_s=8.0, interval_ms=200):
    """轮询等待占位视频真正起播：paused=false 且 currentTime>0 或 readyState>=2。

    取代原先「固定等 1.2s 再采样」：冷负载下起播约 2.4s，固定等待必然误判。
    返回 (ok, elapsed_s, state)；超时也返回，由调用方 check 计失败。
    """
    start = time.monotonic()
    state = None
    while True:
        try:
            state = await page.evaluate(
                "(() => { const v = document.querySelector('.live-video');"
                " return v ? {paused: v.paused, rs: v.readyState,"
                " currentTime: v.currentTime} : null; })()")
        except Exception:
            state = None
        if state and state["paused"] is False and (
                state["currentTime"] > 0 or state["rs"] >= 2):
            return True, time.monotonic() - start, state
        if time.monotonic() - start >= timeout_s:
            return False, time.monotonic() - start, state
        await page.wait_for_timeout(interval_ms)


async def login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=5000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", "Passw0rd!")
    await page.click("#authSubmit")
    # 登录成功以 token 落盘为准（后续 goto 新页面仍保持登录态）。
    await wait_until(page, "!!localStorage.getItem('douyin_token')", timeout_s=6.0)


async def main():
    async with async_playwright() as p:
        # 新语义（2026-12-03）：开播不请求摄像头，B1 的画面来自主播手动
        # 点「摄像头开播」；headless 环境用 fake 设备模拟真实摄像头。
        browser = await p.chromium.launch(
            headless=True,
            args=["--no-sandbox",
                  "--use-fake-device-for-media-stream",
                  "--use-fake-ui-for-media-stream"])
        ctx1 = await browser.new_context(viewport={"width": 1280, "height": 860})
        p1 = await ctx1.new_page()
        p1.on("pageerror", lambda e: errors.append(str(e)))
        p1.on("console", lambda m: errors.append(m.text)
              if m.type == "error" and "favicon" not in m.text and "/media/" not in m.text
              else None)
        await login(p1, "user01")
        await p1.goto(BASE + "/#/live", wait_until="domcontentloaded")
        await wait_until(
            p1, "!!document.querySelector('[data-action=\"live-start\"]')",
            timeout_s=5.0)
        check("A1 直播列表页有开播按钮", await p1.locator('[data-action="live-start"]').count() == 1)
        await p1.fill("#liveTitle", "L1 前端验证直播")
        await p1.click('[data-action="live-start"]')
        await wait_until(p1, "location.hash.includes('#/live/')", timeout_s=8.0)
        hash_after = await p1.evaluate("location.hash")
        check("A2 开播后进入房间", "#/live/" in hash_after, hash_after)
        session_id = int(hash_after.rsplit("/", 1)[-1]) if "#/live/" in hash_after else 0
        await wait_until(p1, "document.body.innerText.includes('直播中')", timeout_s=5.0)
        body1 = await p1.locator("body").inner_text()
        check("A3 房间页显示直播中", "直播中" in body1)

        # 新语义：开播只建房进房，不自动采集/推流；主播需手动点「摄像头开播」。
        # 这里先手动推流，再让观众进房，B1 才有画面可播。
        try:
            await p1.wait_for_selector("#liveCameraBtn", timeout=5000)
            await p1.click("#liveCameraBtn")
            await p1.wait_for_function(
                "() => { const s = document.querySelector('#liveState');"
                " return s && s.textContent.includes('摄像头推流中'); }",
                timeout=20000)
        except Exception as exc:  # noqa: BLE001 - 失败由 B1 兜底断言
            print("A4 手动摄像头开播失败:", exc)
        await p1.wait_for_timeout(2500)

        ctx2 = await browser.new_context(viewport={"width": 1280, "height": 860})
        p2 = await ctx2.new_page()
        p2.on("pageerror", lambda e: errors.append(str(e)))
        await login(p2, "user02")
        await p2.goto(BASE + f"/#/live/{session_id}", wait_until="domcontentloaded")
        started, elapsed, vstate = await wait_video_start(p2, timeout_s=8.0)
        if vstate is None:
            detail = f"elapsed={elapsed:.1f}s video=missing"
        else:
            detail = (f"elapsed={elapsed:.1f}s paused={vstate['paused']} "
                      f"rs={vstate['rs']} currentTime={vstate['currentTime']:.2f}")
        check("B1 占位视频自动播放", started, detail)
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
        await wait_until(p2, "document.body.innerText.includes('直播已结束')",
                         timeout_s=5.0)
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
