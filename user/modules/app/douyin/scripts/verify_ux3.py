#!/usr/bin/env python3
"""F3 验收：详情页返回 / 通知点击跳转 / 自己视频不显示关注。

三条用户可见路径（Playwright headless，真实浏览器 + 真实 API）：
  A 详情页：登录 user01 → #/feed → 点首卡进详情 → 断言 [data-action="back"]
    （aria-label 含「返回」）→ 点击 → hash 回到 #/feed；另验直接打开详情（无
    应用内历史）时回退到 #/feed。
  B 通知：登录 user02 → #/messages → 点未读「关注了你」→ 未读数 -1 且 hash 为
    #/profile/<数字>；再点未读「评论/赞」类 → hash 为 #/video/<数字>（并核对
    API 里的 video_id）；点无目标的 system 通知 → 只减未读、hash 不变。
  C 自己视频：登录 user01 → #/feed → 滚动找到 author 为 user01 的卡片 → 断言
    卡片内无 [data-action="follow"]，且他人卡片仍有关注按钮。

用法：python3 scripts/verify_ux3.py（服务需在 127.0.0.1:30080 运行）
退出码 0 = 全过；输出 checks=N failures=0。
"""

from __future__ import annotations

import asyncio
import json
import os
import random
import re
import sys

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = os.environ.get("BASE", "http://127.0.0.1:30080")
PASSWORD = "Passw0rd!"
CHECKS = 0
FAILURES: list[str] = []


def check(ok: bool, label: str, detail: str = "") -> bool:
    """记录一次断言；失败汇总到 FAILURES，最后统一输出。"""
    global CHECKS
    CHECKS += 1
    if ok:
        print(f"  ok   {label}")
    else:
        FAILURES.append(f"{label} ({detail})" if detail else label)
        print(f"  FAIL {label} {detail}")
    return ok


async def login(context, account: str) -> str:
    """API 登录并把 token 注入 localStorage（等价已登录浏览器）。

    登录限流是本机 5 次/分钟（auth.h login_limit_per_minute=5），反复验收会
    误伤；测试用独立 X-Forwarded-For 客户端键隔离，不改变被测业务逻辑。
    """
    resp = await context.request.post(
        f"{BASE}/api/auth/login",
        data=json.dumps({"account": account, "password": PASSWORD}),
        headers={
            "Content-Type": "application/json",
            "X-Forwarded-For": f"198.51.100.{random.randint(1, 254)}",
        })
    if not resp.ok:
        return ""
    token = str((await resp.json()).get("token") or "")
    await context.add_init_script(
        "localStorage.setItem('douyin_token', %s);" % json.dumps(token))
    return token


async def unread_count(context, token: str) -> int:
    resp = await context.request.get(
        f"{BASE}/api/notifications?limit=1",
        headers={"Authorization": f"Bearer {token}"})
    return int((await resp.json()).get("unread") or 0)


async def wait_hash(page, pattern: str, timeout: int = 8000) -> bool:
    try:
        await page.wait_for_function(
            "(p) => new RegExp(p).test(location.hash)", arg=pattern,
            timeout=timeout)
        return True
    except Exception:  # noqa: BLE001 - 超时即断言失败，由调用方记录
        return False


async def run_detail_back(browser) -> None:
    """A：详情页返回按钮。"""
    print("[A] 详情页返回")
    context = await browser.new_context(viewport={"width": 1280, "height": 860})
    token = await login(context, "user01")
    if not check(bool(token), "A1 user01 登录成功"):
        await context.close()
        return
    page = await context.new_page()
    errors: list[str] = []
    page.on("pageerror", lambda err: errors.append(str(err)))
    await page.goto(f"{BASE}/#/feed")
    await page.wait_for_selector(".video-card", timeout=15000)

    first_href = await page.get_attribute(".video-card .cover", "href") or ""
    await page.click(".video-card .cover")
    await page.wait_for_selector("#player", timeout=15000)
    hash_value = await page.evaluate("location.hash")
    check(bool(re.fullmatch(r"#/video/\d+", hash_value)),
          "A2 点首卡进入详情", hash_value)
    video_id = (int(hash_value.rsplit("/", 1)[-1])
                if re.fullmatch(r"#/video/\d+", hash_value) else 0)

    back = page.locator('[data-action="back"]')
    count = await back.count()
    check(count == 1, "A3 详情页存在返回按钮", f"count={count}")
    aria = (await back.get_attribute("aria-label")) if count else ""
    check("返回" in (aria or ""), "A4 返回按钮 aria-label 含「返回」", f"aria={aria}")

    if count:
        await back.click()
        ok = await wait_hash(page, r"^#/feed$")
        check(ok, "A5 点返回后 hash 回到 #/feed",
              await page.evaluate("location.hash"))
    else:
        check(False, "A5 点返回后 hash 回到 #/feed", "返回按钮不存在")

    # A6：直接打开详情页（无应用内跳转历史）→ 固定回 #/feed，不退出应用。
    direct = await context.new_page()
    await direct.goto(f"{BASE}/#/video/{video_id or 92}")
    await direct.wait_for_selector("#player", timeout=15000)
    back2 = direct.locator('[data-action="back"]')
    if await back2.count():
        await back2.click()
        ok = await wait_hash(direct, r"^#/feed$")
        check(ok, "A6 直接打开详情后返回落到 #/feed",
              await direct.evaluate("location.hash"))
    else:
        check(False, "A6 直接打开详情后返回落到 #/feed", "返回按钮不存在")
    check(not errors, "A7 无页面 JS 异常", str(errors[:2]))
    await context.close()


async def run_notifications(browser) -> None:
    """B：通知点击按 type 跳转，同时保留标记已读。"""
    print("[B] 通知点击跳转")
    context = await browser.new_context(viewport={"width": 390, "height": 844})
    token = await login(context, "user02")
    if not check(bool(token), "B1 user02 登录成功"):
        await context.close()
        return
    page = await context.new_page()
    errors: list[str] = []
    page.on("pageerror", lambda err: errors.append(str(err)))
    await page.goto(f"{BASE}/#/messages")
    await page.wait_for_selector('[data-action="read-notification"]', timeout=15000)

    before = await unread_count(context, token)
    check(before >= 2, "B2 user02 存在未读通知", f"unread={before}")

    # --- 关注通知 → #/profile/<actor_id>，未读 -1 ---
    follow = page.locator('.notif.unread[data-action="read-notification"]').filter(
        has_text="关注了你").first
    if await follow.count() == 0:
        follow = page.locator('[data-action="read-notification"]').filter(
            has_text="关注了你").first
    has_follow = await follow.count() > 0
    check(has_follow, "B3 找到「关注了你」通知")
    if has_follow:
        was_unread = "unread" in ((await follow.get_attribute("class")) or "")
        await follow.click()
        ok = await wait_hash(page, r"^#/profile/\d+$")
        hash_value = await page.evaluate("location.hash")
        check(ok and bool(re.fullmatch(r"#/profile/\d+", hash_value)),
              "B4 关注通知跳到 #/profile/<数字>", hash_value)
        actor_id = (int(hash_value.rsplit("/", 1)[-1])
                    if re.fullmatch(r"#/profile/\d+", hash_value) else 0)
        check(actor_id > 0, "B5 profile id 为正整数", f"id={actor_id}")
        after = await unread_count(context, token)
        check((not was_unread) or after == before - 1,
              "B6 点通知后未读数 -1", f"{before}->{after}")

    # --- 互动通知 → #/video/<video_id>（以 API 的 video_id 为准） ---
    await page.evaluate("() => { location.hash = '#/messages'; }")
    await page.wait_for_selector('[data-action="read-notification"]', timeout=15000)
    payload = await (await context.request.get(
        f"{BASE}/api/notifications?limit=50",
        headers={"Authorization": f"Bearer {token}"})).json()
    by_id = {int(item["id"]): item for item in payload.get("items", [])}
    keywords = ("评论了你的视频", "赞了你的作品", "收藏了你的视频", "回复了你的评论")
    items = page.locator('[data-action="read-notification"]')
    target = None
    target_meta: dict = {}
    fallback = None
    total = await items.count()
    for index in range(total):
        node = items.nth(index)
        text = await node.inner_text()
        if not any(keyword in text for keyword in keywords):
            continue
        notification_id = int(await node.get_attribute("data-id") or 0)
        meta = by_id.get(notification_id) or {}
        if not (meta.get("video_id") and meta.get("type") in (
                "like", "comment", "reply", "favorite")):
            continue
        if "unread" in ((await node.get_attribute("class")) or ""):
            target, target_meta = node, meta
            break
        if fallback is None:
            fallback = (node, meta)
    if target is None and fallback is not None:
        target, target_meta = fallback
    check(target is not None, "B7 找到带 video_id 的互动通知",
          f"scanned={total}")
    if target is not None:
        was_unread = "unread" in ((await target.get_attribute("class")) or "")
        before2 = await unread_count(context, token)
        await target.click()
        ok = await wait_hash(page, r"^#/video/\d+$")
        hash_value = await page.evaluate("location.hash")
        expected = f"#/video/{int(target_meta['video_id'])}"
        check(ok and hash_value == expected,
              "B8 互动通知跳到对应 #/video/<数字>",
              f"hash={hash_value} expected={expected}")
        if was_unread:
            after2 = await unread_count(context, token)
            check(after2 == before2 - 1, "B9 互动通知未读数 -1",
                  f"{before2}->{after2}")

    # --- 无目标通知（system）→ 只标记已读，不跳转 ---
    await page.evaluate("() => { location.hash = '#/messages'; }")
    await page.wait_for_selector('[data-action="read-notification"]', timeout=15000)
    payload = await (await context.request.get(
        f"{BASE}/api/notifications?limit=50",
        headers={"Authorization": f"Bearer {token}"})).json()
    no_target = next(
        (item for item in payload.get("items", [])
         if not item.get("video_id") and not item.get("actor_id")
         and not item.get("is_read")), None)
    if no_target is None:
        # 未读 system 通知可能已被前次验收消费；退化为点一条已读的无目标通知，
        # 仍可验证「不跳转」，未读数则要求保持不变。
        no_target = next(
            (item for item in payload.get("items", [])
             if not item.get("video_id") and not item.get("actor_id")), None)
    if no_target is not None:
        before3 = await unread_count(context, token)
        was_unread3 = not no_target.get("is_read")
        node = page.locator(
            f'[data-action="read-notification"][data-id="{no_target["id"]}"]')
        await node.click()
        await page.wait_for_timeout(900)
        after3 = await unread_count(context, token)
        check((await page.evaluate("location.hash")) == "#/messages",
              "B10 无目标通知只标记已读、不跳转",
              await page.evaluate("location.hash"))
        check(after3 == before3 - (1 if was_unread3 else 0),
              "B11 无目标通知未读数按预期变化",
              f"{before3}->{after3} unread={was_unread3}")
    else:
        check(False, "B10 无目标通知只标记已读、不跳转", "dataset 无 system 通知")
        check(False, "B11 无目标通知未读数按预期变化", "dataset 无 system 通知")

    check(not errors, "B12 无页面 JS 异常", str(errors[:2]))
    await context.close()


async def run_own_card(browser) -> None:
    """C：feed 中自己的视频卡片不渲染关注按钮。"""
    print("[C] 自己的视频卡片")
    context = await browser.new_context(viewport={"width": 1280, "height": 860})
    token = await login(context, "user01")
    if not token:
        check(False, "C0 user01 登录成功")
        await context.close()
        return
    me = await (await context.request.get(
        f"{BASE}/api/auth/me",
        headers={"Authorization": f"Bearer {token}"})).json()
    nickname = str(me.get("nickname") or "")
    check(bool(nickname), "C1 取得 user01 昵称", nickname)
    page = await context.new_page()
    errors: list[str] = []
    page.on("pageerror", lambda err: errors.append(str(err)))
    await page.goto(f"{BASE}/#/feed")
    await page.wait_for_selector(".video-card", timeout=15000)

    own_index = -1
    cards = 0
    for attempt in range(12):
        cards = await page.locator(".video-card").count()
        own_index = await page.evaluate(
            """(name) => [...document.querySelectorAll('.video-card')]
                 .findIndex((card) => ((card.querySelector('.author > span:last-child')
                   || {}).textContent || '').trim() === name)""",
            nickname)
        if own_index >= 0:
            break
        await page.evaluate("window.scrollTo(0, document.body.scrollHeight)")
        await page.wait_for_timeout(700)
    check(own_index >= 0, "C2 feed 中找到 user01 自己的卡片",
          f"rounds={attempt + 1} cards={cards}")

    if own_index >= 0:
        card = page.locator(".video-card").nth(own_index)
        await card.scroll_into_view_if_needed()
        follow_in_own = await card.locator('[data-action="follow"]').count()
        check(follow_in_own == 0, "C3 自己视频卡片无关注按钮",
              f"count={follow_in_own}")
        others = await page.evaluate(
            """(name) => [...document.querySelectorAll('.video-card')]
                 .filter((card) => ((card.querySelector('.author > span:last-child')
                   || {}).textContent || '').trim() !== name
                   && card.querySelector('[data-action="follow"]')).length""",
            nickname)
        check(others > 0, "C4 他人卡片仍保留关注按钮", f"count={others}")
    else:
        check(False, "C3 自己视频卡片无关注按钮", "未找到自己的卡片")
        check(False, "C4 他人卡片仍保留关注按钮", "未找到自己的卡片")
    check(not errors, "C5 无页面 JS 异常", str(errors[:2]))
    await context.close()


async def run_api_contract(browser) -> None:
    """D：通知 JSON 契约（后端只加字段，不改语义）。"""
    print("[D] 通知 API 契约")
    context = await browser.new_context(viewport={"width": 800, "height": 600})
    token = await login(context, "user02")
    if not token:
        check(False, "D0 user02 登录成功")
        await context.close()
        return
    payload = await (await context.request.get(
        f"{BASE}/api/notifications?limit=50",
        headers={"Authorization": f"Bearer {token}"})).json()
    items = payload.get("items", [])
    check(bool(items), "D1 通知列表非空", f"count={len(items)}")
    check(all("video_id" in item and "actor_id" in item for item in items),
          "D2 每条通知都含 video_id/actor_id 字段")
    check(any(item.get("video_id") for item in items),
          "D3 存在带 video_id 的互动通知")
    check(any(item.get("actor_id") for item in items),
          "D4 存在带 actor_id 的关注通知")
    follow = next((item for item in items if item.get("type") == "follow"), {})
    check(bool(follow.get("actor_id")), "D5 关注通知 actor_id 非空",
          json.dumps(follow, ensure_ascii=False))
    await context.close()


async def main() -> int:
    async with async_playwright() as playwright:
        browser = await playwright.chromium.launch(headless=True)
        try:
            await run_detail_back(browser)
            await run_notifications(browser)
            await run_own_card(browser)
            await run_api_contract(browser)
        finally:
            await browser.close()

    print(f"checks={CHECKS} failures={len(FAILURES)}")
    if FAILURES:
        for item in FAILURES:
            print(f"  - {item}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
