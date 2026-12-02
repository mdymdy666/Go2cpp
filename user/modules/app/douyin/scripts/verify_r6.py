# -*- coding: utf-8 -*-
"""F4（第五轮 P3-1/P3-2）headless Playwright 回归。

覆盖：
  A. 搜索「橘猫日记」→ 用户 tab → 结果卡内 [data-action="follow"] 存在 → 点击变「已关注」
     且卡片粉丝数 +1 → 再点取关变「关注」且粉丝数回落（不误跳主页）。
  B. user01 评论 user02 的 #/video/2 → user02 停留在消息页，≤5s 内未读 +1 且列表出现
     一条评论前不存在的「评论了你的视频」通知（依赖消息页 4s 轮询）；复跑时用 R6_DB
     把旧通知时间前移到 300s 窗口外，验证「窗口外第二次互动重新通知」，再连发一次
     验证「300s 窗口内合并不新增」。
  C. 全程无页面 JS 未捕获异常（pageerror）。

用法：python3 user/modules/app/douyin/scripts/verify_r6.py
前置：douyin --serve 运行在 127.0.0.1:30080（数据副本），账号 user01/user02/Passw0rd!。
      BASE 指定服务地址；R6_DB 指定该副本的 douyin.db（用于把旧通知移出 300s 窗口）。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import os
import sqlite3
import sys
import time
import traceback
import urllib.parse
import urllib.request

from playwright.async_api import async_playwright
from playwright.async_api import TimeoutError as PlaywrightTimeoutError

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = os.environ.get("BASE", "http://127.0.0.1:30080")
DB_PATH = os.environ.get("R6_DB", "")
PASSWORD = "Passw0rd!"
checks = []
js_errors = []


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


async def login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=15000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function("() => location.hash.indexOf('/feed') >= 0", timeout=15000)
    await page.wait_for_timeout(400)


async def read_unread(page):
    """返回 (未读数, 原文)；页头 .count 文案为「未读 N」。"""
    text = (await page.locator(".page-head .count").first.inner_text()).strip()
    digits = "".join(ch for ch in text if ch.isdigit())
    return (int(digits) if digits else 0), text


async def notification_rows(page):
    """返回 [{id, text}]，text 已压缩空白。"""
    return await page.locator("#notifList .notif").evaluate_all(
        "els => els.map(e => ({id: String(e.dataset.id || ''),"
        " text: (e.innerText || '').replace(/\\s+/g, ' ').trim()}))")


async def case_a(browser):
    """P3-1：搜索结果用户卡内联关注按钮。"""
    context = await browser.new_context(
        viewport={"width": 1280, "height": 900},
        extra_http_headers={"X-Forwarded-For": "10.66.1.1"},
    )
    page = await context.new_page()
    page.on("pageerror", on_pageerror)
    try:
        await login(page, "user01")
        await page.goto(BASE + "/#/search?q=" + urllib.parse.quote("橘猫日记"))
        await page.wait_for_selector('[data-action="search-type"][data-type="user"]', timeout=15000)
        await page.click('[data-action="search-type"][data-type="user"]')
        try:
            await page.wait_for_selector(".result-card [data-action='follow']", timeout=15000)
        except PlaywrightTimeoutError:
            # 变异守卫：按钮缺失时结果卡仍在，只红 A2，不中断整个 A 用例。
            await page.wait_for_selector(".result-card", timeout=15000)

        card = page.locator(".result-card").first
        card_text = (await card.inner_text()).replace("\n", " ")
        check("A1 用户 tab 结果卡存在且命中橘猫日记", "橘猫日记" in card_text, card_text[:80])

        follow = page.locator(".result-card [data-action='follow']").first
        has_follow = (await follow.count()) == 1
        check("A2 结果卡内存在内联关注按钮", has_follow)
        if not has_follow:
            return
        initial = (await follow.inner_text()).strip()
        fans = page.locator(".result-card [data-follower-count]").first
        check("A3 结果卡展示粉丝数", (await fans.count()) == 1)
        if initial == "已关注":
            # 归一化到未关注初态，保证后续 +1/-1 可断言。
            await follow.click()
            await page.wait_for_selector(
                ".result-card [data-action='follow'][data-following='false']", timeout=8000)
            await page.wait_for_timeout(300)
        fans0 = int(await fans.get_attribute("data-raw") or 0)
        hash_before = await page.evaluate("() => location.hash")

        await follow.click()
        await page.wait_for_selector(
            ".result-card [data-action='follow'][data-following='true']", timeout=8000)
        text_followed = (await follow.inner_text()).strip()
        fans1 = int(await fans.get_attribute("data-raw") or 0)
        check("A4 点击后按钮变「已关注」", text_followed == "已关注", text_followed)
        check("A5 关注后粉丝数 +1", fans1 == fans0 + 1, f"{fans0} -> {fans1}")
        check("A6 点击按钮未误跳主页",
              (await page.evaluate("() => location.hash")) == hash_before,
              await page.evaluate("() => location.hash"))

        await follow.click()
        await page.wait_for_selector(
            ".result-card [data-action='follow'][data-following='false']", timeout=8000)
        text_off = (await follow.inner_text()).strip()
        fans2 = int(await fans.get_attribute("data-raw") or 0)
        check("A7 再次点击可取关并变回「关注」", text_off == "关注", text_off)
        check("A8 取关后粉丝数回落", fans2 == fans0, f"{fans1} -> {fans2}")

        # 需求补充：搜到自己不显示关注按钮。
        await page.goto(BASE + "/#/search?q=" + urllib.parse.quote("山野小食光"))
        await page.wait_for_selector('[data-action="search-type"][data-type="user"]', timeout=15000)
        await page.click('[data-action="search-type"][data-type="user"]')
        await page.wait_for_selector(".result-card", timeout=15000)
        self_cards = page.locator(".result-card").filter(has_text="山野小食光")
        self_count = await self_cards.count()
        self_follow = 0
        if self_count:
            self_follow = await self_cards.first.locator("[data-action='follow']").count()
        check("A9 搜到自己不显示关注按钮", self_count >= 1 and self_follow == 0,
              f"cards={self_count} follow={self_follow}")
    finally:
        await context.close()


async def case_guest(browser):
    """P3-1 补充：未登录时用户结果卡不渲染关注按钮。"""
    context = await browser.new_context(
        viewport={"width": 1280, "height": 900},
        extra_http_headers={"X-Forwarded-For": "10.66.4.4"},
    )
    page = await context.new_page()
    page.on("pageerror", on_pageerror)
    try:
        await page.goto(BASE + "/#/search?q=" + urllib.parse.quote("橘猫日记"))
        await page.wait_for_selector('[data-action="search-type"][data-type="user"]', timeout=15000)
        await page.click('[data-action="search-type"][data-type="user"]')
        await page.wait_for_selector(".result-card", timeout=15000)
        count = await page.locator(".result-card [data-action='follow']").count()
        check("D1 未登录结果卡不显示关注按钮", count == 0, f"count={count}")
    finally:
        await context.close()


def expire_comment_notifications(db_path):
    """把 user01→user02/video2 的评论通知时间前移 301s，制造「300s 去重窗口外」。

    r6 复跑时，上一次留下的通知若仍在窗口内，服务端会合并而不新增，
    消息页看不到新行；这里显式把旧通知挪出窗口，保证断言的是
    「窗口外第二次互动必须重新通知」，而不是依赖两次运行的间隔。
    """
    con = sqlite3.connect(str(db_path), timeout=10)
    try:
        con.execute("PRAGMA busy_timeout = 5000")
        cursor = con.execute(
            "UPDATE notifications SET created_at = strftime('%s','now') - 301 "
            "WHERE user_id = 2 AND type = 'comment' AND actor_id = 1 AND video_id = 2")
        con.commit()
        return cursor.rowcount
    finally:
        con.close()


async def wait_new_comment_notification(page, ids_before, unread_before, deadline_sec=5.4):
    """等消息页 ≤5.4s 出现评论前不存在的评论通知且未读 +1。

    返回 (ok, detail)；ok=True 表示「新行 + 未读 +1 + 文案对」三者同时成立。
    """
    deadline = time.time() + deadline_sec
    got = False
    detail = ""
    unread = unread_before
    while time.time() < deadline:
        unread, _ = await read_unread(page)
        rows = await notification_rows(page)
        new_rows = [row for row in rows if row["id"] not in ids_before]
        new_text = new_rows[0]["text"] if new_rows else ""
        detail = (f"unread={unread} new={new_text[:40]!r} "
                  f"new_count={len(new_rows)}")
        if unread == unread_before + 1 and new_rows and "评论了你的视频" in new_text:
            got = True
            break
        await page.wait_for_timeout(100)
    return got, detail


async def post_comment(page, content):
    """登录态 page 在 user02 的 #/video/2 发一条顶层评论，返回提交耗时（秒）。"""
    await page.goto(BASE + "/#/video/2")
    await page.wait_for_selector("#commentForm", timeout=20000)
    await page.wait_for_selector("#commentInput", timeout=10000)
    await page.fill("#commentInput", content)
    started = time.time()
    await page.click("#commentForm button[type='submit']")
    # 成功路径会清空输入框；超时也继续按时间窗断言，避免把网络慢误判成功能失败。
    try:
        await page.wait_for_function(
            "() => { const i = document.querySelector('#commentInput');"
            " return i && i.value.trim() === ''; }", timeout=8000)
    except PlaywrightTimeoutError:
        pass
    return time.time() - started


async def case_b(browser):
    """P3-2：二次互动。300s 窗口内合并、窗口外重新通知。"""
    ctx2 = await browser.new_context(
        viewport={"width": 1280, "height": 900},
        extra_http_headers={"X-Forwarded-For": "10.66.2.2"},
    )
    ctx1 = await browser.new_context(
        viewport={"width": 1280, "height": 900},
        extra_http_headers={"X-Forwarded-For": "10.66.3.3"},
    )
    page2 = await ctx2.new_page()
    page1 = await ctx1.new_page()
    page1.on("pageerror", on_pageerror)
    page2.on("pageerror", on_pageerror)
    try:
        await login(page2, "user02")
        await page2.goto(BASE + "/#/messages")
        await page2.wait_for_selector(".page-head .count", timeout=15000)
        await page2.wait_for_selector("#notifList .notif", timeout=15000)
        before, before_text = await read_unread(page2)
        rows_before = await notification_rows(page2)
        ids_before = {row["id"] for row in rows_before}
        print(f"INFO user02 初始 {before_text!r}, 通知 {len(rows_before)} 条")

        await login(page1, "user01")
        # 第一轮：把历史评论通知挪出窗口 → 本次评论必须产生新通知。
        if DB_PATH:
            moved = expire_comment_notifications(DB_PATH)
            print(f"INFO 第一轮前：{moved} 条历史评论通知已移出 300s 窗口")
        else:
            print("WARN 未设置 R6_DB，无法把历史通知移出窗口；B1/B2 可能受上次运行影响")
        t0 = time.time()
        await post_comment(page1, "R6-B1 评论 " + str(int(time.time())))
        got1, detail1 = await wait_new_comment_notification(page2, ids_before, before)
        elapsed1 = time.time() - t0
        unread1, _ = await read_unread(page2)
        check("B1 窗口外评论 ≤5s 未读 +1", got1 and unread1 == before + 1,
              f"before={before} after={unread1} {detail1}")
        check("B2 窗口外评论 ≤5s 出现新评论通知", got1 and elapsed1 <= 5.0,
              f"elapsed={elapsed1:.2f}s {detail1}")
        if not got1:
            return
        ids_after1 = {row["id"] for row in await notification_rows(page2)}
        unread_before2, _ = await read_unread(page2)

        # 第二轮：把第一轮通知也挪出窗口 → 第二次互动必须再次产生新通知。
        if DB_PATH:
            moved = expire_comment_notifications(DB_PATH)
            print(f"INFO 第二轮前：{moved} 条评论通知已移出 300s 窗口")
        t0 = time.time()
        await post_comment(page1, "R6-B2 评论 " + str(int(time.time())) + "2")
        got2, detail2 = await wait_new_comment_notification(
            page2, ids_after1, unread_before2)
        elapsed2 = time.time() - t0
        unread2, _ = await read_unread(page2)
        check("B3 第二次互动（窗口外）新增通知且未读 +1",
              got2 and unread2 == unread_before2 + 1,
              f"before={unread_before2} after={unread2} {detail2}")
        check("B4 第二次互动（窗口外）≤5s 出现新行", got2 and elapsed2 <= 5.0,
              f"elapsed={elapsed2:.2f}s {detail2}")
        if not got2:
            return
        rows_after2 = await notification_rows(page2)
        ids_after2 = {row["id"] for row in rows_after2}

        # 第三轮：不挪时间 → 300s 窗口内合并，不得新增通知行。
        await post_comment(page1, "R6-B3 评论 " + str(int(time.time())) + "3")
        await page2.wait_for_timeout(4500)  # 跨过消息页 4s 轮询
        rows_after3 = await notification_rows(page2)
        ids_after3 = {row["id"] for row in rows_after3}
        unread3, _ = await read_unread(page2)
        check("B5 300s 窗口内重复评论合并不新增通知",
              ids_after3 == ids_after2 and len(rows_after3) == len(rows_after2),
              f"ids={len(ids_after2)}->{len(ids_after3)} "
              f"rows={len(rows_after2)}->{len(rows_after3)} unread={unread3}")
    finally:
        await ctx1.close()
        await ctx2.close()


async def run():
    status = probe()
    if status != 200:
        print(f"FAIL 服务未就绪（{BASE}/healthz -> {status}）")
        return 2
    async with async_playwright() as p:
        browser = await p.chromium.launch(headless=True, args=["--no-sandbox"])
        try:
            try:
                await case_a(browser)
            except Exception:
                check("A 用例执行", False, traceback.format_exc().strip().splitlines()[-1])
                traceback.print_exc()
            try:
                await case_guest(browser)
            except Exception:
                check("D 用例执行", False, traceback.format_exc().strip().splitlines()[-1])
                traceback.print_exc()
            try:
                await case_b(browser)
            except Exception:
                check("B 用例执行", False, traceback.format_exc().strip().splitlines()[-1])
                traceback.print_exc()
        finally:
            await browser.close()

    check("C 无页面 JS 异常", not js_errors, "; ".join(js_errors[:3]))
    failures = sum(1 for _, ok, _ in checks if not ok)
    print(f"checks={len(checks)} failures={failures}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(run()))
