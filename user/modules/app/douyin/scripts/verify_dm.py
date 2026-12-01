# -*- coding: utf-8 -*-
"""F5（第六轮 P2-1/P2-3）私信最小闭环 + 站内转发 headless 回归。

覆盖：
  A. 登录 user01 后 #/profile/2 有「私信」入口；#/profile/1（自己）不显示；
     视频详情作者卡片同样有入口；未登录访问两处均不显示。
  B. 从主页点「私信」进入 #/messages?dm=2，输入「F5 测试私信」并发送，
     会话中出现该消息且输入框清空。
  C. user02 登录 → 消息页私信 tab，看到与 user01 的会话及 B 的消息；
     user01 再发一条唯一消息，user02 驻留列表 ≤5s 自动看到（4s 轮询）。
  D. 视频详情分享弹窗有「站内转发」；点击跳到作者私信会话，输入框预填
     「分享视频：<标题> <链接>」，可编辑并发送。
  E. 全程无 pageerror。

用法：python3 user/modules/app/douyin/scripts/verify_dm.py
前置：douyin --serve 运行在 127.0.0.1:30080（真树 data），账号 user01/user02/Passw0rd!。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import os
import sys
import time
import traceback
import urllib.request

from playwright.async_api import async_playwright
from playwright.async_api import TimeoutError as PlaywrightTimeoutError

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = os.environ.get("BASE", "http://127.0.0.1:30080")
PASSWORD = "Passw0rd!"
checks = []
js_errors = []
VIDEO_ID = 2
VIDEO_TITLE_PART = "年度最惊喜"
SHARE_PREFIX = "分享视频："


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


def on_pageerror(error):
    js_errors.append(str(error))
    print(f"JS-ERROR {error}")


def probe():
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=3) as response:
            return response.status
    except Exception:
        return 0


async def new_context(browser, xff):
    context = await browser.new_context(
        viewport={"width": 1280, "height": 900},
        extra_http_headers={"X-Forwarded-For": xff},
    )
    return context


async def login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=15000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function("() => location.hash.indexOf('/feed') >= 0", timeout=15000)
    await page.wait_for_timeout(300)


async def goto_page(page, hash_path, selector):
    await page.goto(BASE + "/" + hash_path, wait_until="domcontentloaded")
    await page.wait_for_selector(selector, timeout=20000)


async def dm_button_count(page, scope):
    return await page.locator(scope + ' [data-action="dm-open"]').count()


async def case_entry(browser):
    """A：入口只对登录且非自己的用户显示。"""
    context = await new_context(browser, "10.88.1.1")
    page = await context.new_page()
    page.on("pageerror", on_pageerror)
    try:
        await login(page, "user01")
        await goto_page(page, "#/profile/2", ".profile-actions")
        count = await dm_button_count(page, ".profile-actions")
        text = ""
        if count:
            text = (await page.locator('.profile-actions [data-action="dm-open"]').first.inner_text()).strip()
        check("A1 他人主页有「私信」按钮", count == 1 and "私信" in text,
              f"count={count} text={text!r}")

        await goto_page(page, "#/profile/1", ".profile-actions")
        own = await dm_button_count(page, ".profile-actions")
        check("A2 自己主页不显示「私信」按钮", own == 0, f"count={own}")

        await goto_page(page, f"#/video/{VIDEO_ID}", ".author-row")
        video_count = await dm_button_count(page, ".author-row")
        check("A3 视频作者卡片有「私信」按钮", video_count == 1, f"count={video_count}")
    finally:
        await context.close()


async def case_guest(browser):
    """A 补充：未登录不显示私信入口。"""
    context = await new_context(browser, "10.88.5.5")
    page = await context.new_page()
    page.on("pageerror", on_pageerror)
    try:
        await goto_page(page, "#/profile/2", ".profile-actions")
        profile_count = await dm_button_count(page, ".profile-actions")
        await goto_page(page, f"#/video/{VIDEO_ID}", ".author-row")
        video_count = await dm_button_count(page, ".author-row")
        check("A4 未登录主页/作者卡均不显示私信", profile_count == 0 and video_count == 0,
              f"profile={profile_count} video={video_count}")
    finally:
        await context.close()


async def send_dm(page, content):
    """发送并等到气泡数增加且最后一条命中 content（避免历史同文消息假阳性）。"""
    before = await page.locator("#dmList .dm-bubble").count()
    await page.fill("#dmInput", content)
    await page.click('#dmForm button[type="submit"]')
    await page.wait_for_function(
        "(args) => { const nodes = Array.from(document.querySelectorAll('#dmList .dm-bubble p'));"
        " if (nodes.length <= args.before) return false;"
        " return (nodes[nodes.length - 1].textContent || '').includes(args.text); }",
        arg={"before": before, "text": content}, timeout=10000)
    return before


async def case_send_and_receive(browser, user01_page):
    """B/C：发送后本会话可见；对方私信 tab ≤5s 看到新消息。"""
    await goto_page(user01_page, "#/profile/2", ".profile-actions")
    await user01_page.click('.profile-actions [data-action="dm-open"]')
    await user01_page.wait_for_selector("#dmForm", timeout=15000)
    await user01_page.wait_for_selector("#dmInput", timeout=10000)
    hash_now = await user01_page.evaluate("() => location.hash")
    check("B1 点私信进入会话路由", "dm=2" in hash_now and "#/messages" in hash_now, hash_now)
    peer = (await user01_page.locator(".page-head h1").first.inner_text()).strip()
    check("B2 会话页展示对方昵称", "背包客阿远" in peer, peer)

    before = await send_dm(user01_page, "F5 测试私信")
    after = await user01_page.locator("#dmList .dm-bubble").count()
    input_value = await user01_page.input_value("#dmInput")
    last_bubble = await user01_page.locator("#dmList .dm-bubble").last.inner_text()
    check("B3 发送后会话中出现「F5 测试私信」", "F5 测试私信" in last_bubble,
          last_bubble.replace("\n", " ")[:80])
    check("B4 发送后输入框清空且气泡数 +1", input_value == "" and after == before + 1,
          f"input={input_value!r} {before}->{after}")

    # user02 侧：登录后打开消息页私信 tab。
    ctx2 = await new_context(browser, "10.88.2.2")
    page2 = await ctx2.new_page()
    page2.on("pageerror", on_pageerror)
    try:
        await login(page2, "user02")
        await goto_page(page2, "#/messages", ".page-head")
        await page2.click('[data-action="msg-tab"][data-tab="dm"]')
        await page2.wait_for_selector("#dmThreads", timeout=15000)
        await page2.wait_for_function(
            "() => { const box = document.querySelector('#dmThreads');"
            " return box && box.innerText.includes('山野小食光'); }", timeout=8000)
        threads = (await page2.locator("#dmThreads").inner_text()).replace("\n", " ")
        check("C1 对方私信列表出现 user01 会话", "山野小食光" in threads, threads[:120])
        check("C2 对方能看到 B 的消息", "F5 测试私信" in threads, threads[:120])

        # 唯一消息验证 4s 轮询：user02 不刷新，user01 再发一条。
        unique = "F5 轮询 %d" % int(time.time())
        send_start = time.time()
        await send_dm(user01_page, unique)
        send_elapsed = time.time() - send_start
        # 从发送确认后开始计时，只衡量接收侧 4s 轮询延迟。
        t0 = time.time()
        got = False
        elapsed = 0.0
        try:
            await page2.wait_for_function(
                "(text) => { const box = document.querySelector('#dmThreads');"
                " return box && box.innerText.includes(text); }",
                arg=unique, timeout=5400, polling=100)
            got = True
            elapsed = time.time() - t0
        except PlaywrightTimeoutError:
            elapsed = time.time() - t0
        check("C3 对方驻留私信 tab ≤5s 看到新消息", got and elapsed <= 5.0,
              f"send={send_elapsed:.2f}s wait={elapsed:.2f}s text={unique!r}")
    finally:
        await ctx2.close()


async def case_forward(browser, user01_page):
    """D：站内转发跳到作者会话并预填分享文案。"""
    await goto_page(user01_page, f"#/video/{VIDEO_ID}", '[data-action="share"]')
    await user01_page.click('[data-action="share"]')
    await user01_page.wait_for_selector(".share-sheet", timeout=10000)
    forward = user01_page.locator('.share-sheet [data-share="dm"]')
    forward_count = await forward.count()
    forward_text = (await forward.first.inner_text()).strip() if forward_count else ""
    check("D1 分享弹窗有「站内转发」", forward_count == 1 and "站内转发" in forward_text,
          f"count={forward_count} text={forward_text!r}")
    if not forward_count:
        return

    await forward.click()
    await user01_page.wait_for_selector("#dmForm", timeout=15000)
    hash_now = await user01_page.evaluate("() => location.hash")
    value = await user01_page.input_value("#dmInput")
    ok_prefill = (SHARE_PREFIX in value and VIDEO_TITLE_PART in value
                  and "#/video/%d" % VIDEO_ID in value)
    check("D2 跳到作者私信会话", "dm=2" in hash_now, hash_now)
    check("D3 输入框预填分享文案（标题+链接）", ok_prefill, value[:140])

    marker = "（转发D4-%d）" % int(time.time())
    edited = value + marker
    await send_dm(user01_page, edited)
    last_bubble = await user01_page.locator("#dmList .dm-bubble").last.inner_text()
    check("D4 预填文案可编辑并发送", marker in last_bubble,
          last_bubble.replace("\n", " ")[-120:])


async def run():
    status = probe()
    if status != 200:
        print(f"FAIL 服务未就绪（{BASE}/healthz -> {status}）")
        return 2
    async with async_playwright() as p:
        browser = await p.chromium.launch(headless=True, args=["--no-sandbox"])
        ctx1 = await new_context(browser, "10.88.3.3")
        page1 = await ctx1.new_page()
        page1.on("pageerror", on_pageerror)
        try:
            try:
                await case_entry(browser)
            except Exception:
                check("A 用例执行", False, traceback.format_exc().strip().splitlines()[-1])
                traceback.print_exc()
            try:
                await case_guest(browser)
            except Exception:
                check("A4 用例执行", False, traceback.format_exc().strip().splitlines()[-1])
                traceback.print_exc()
            try:
                await login(page1, "user01")
                await case_send_and_receive(browser, page1)
            except Exception:
                check("B/C 用例执行", False, traceback.format_exc().strip().splitlines()[-1])
                traceback.print_exc()
            try:
                await case_forward(browser, page1)
            except Exception:
                check("D 用例执行", False, traceback.format_exc().strip().splitlines()[-1])
                traceback.print_exc()
        finally:
            await ctx1.close()
            await browser.close()

    check("E 无页面 JS 异常", not js_errors, "; ".join(js_errors[:3]))
    failures = sum(1 for _, ok, _ in checks if not ok)
    print(f"checks={len(checks)} failures={failures}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(run()))
