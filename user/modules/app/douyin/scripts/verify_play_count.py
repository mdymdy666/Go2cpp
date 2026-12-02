#!/usr/bin/env python3
"""F2 回归：详情页「真实播放」必须计入播放统计。

Playwright headless 流程：
  1. API 登录拿真实 token，注入 localStorage（等价用户已登录的浏览器）；
  2. 进入 /#/video/<id>，断言「只进入不播放」时统计不变（防止进入即计数）；
  3. 调 play() 播到 >=3s（且 >=10%），断言页面统计 +1、后端 /api/videos/<id> 也 +1；
  4. 断言整个过程无 JS 异常（app.js 语法/运行时错误会被抓到）。

用法：python3 scripts/verify_play_count.py [--video-id 92] [--use-real-db]
退出码 0 = 播放计数端到端生效；输出 checks=N failures=0。
默认自起隔离服务（端口 30102、DB 副本 /tmp/douyin-test-verify_play_count），
不写仓库 data/douyin.db；--use-real-db 才连 30080 真库且需二次确认。
"""

from __future__ import annotations

import argparse
import asyncio
import json
import os
import sys
import urllib.request

import _test_isolation as iso

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = os.environ.get("BASE", "")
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


async def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--video-id", type=int, default=0)
    ap.add_argument("--account", default="user01")
    ap.add_argument("--password", default="Passw0rd!")
    ap.add_argument("--use-real-db", action="store_true",
                    help="连 30080 真库（默认自起 /tmp 隔离副本，需二次确认）")
    args = ap.parse_args()
    global BASE
    service = iso.use_service("verify_play_count", 30102, args.use_real_db)
    if not BASE:
        BASE = service.base.rstrip("/")
    import atexit
    atexit.register(service.stop)
    print(f"INFO 测试服务 {BASE}")
    video_id = args.video_id
    if not video_id:
        # auto_pick_video: 默认取 feed 第一条 published，避免硬编码测试件被清理后失效。
        with urllib.request.urlopen(f"{BASE}/api/feed", timeout=8) as resp:
            feed = json.loads(resp.read())
        items = feed.get("items") or []
        video_id = int(items[0]["id"]) if items else 0
        if not video_id:
            print("FAIL 找不到可播放的视频")
            return 1
    url = f"{BASE}/#/video/{video_id}"

    async with async_playwright() as p:
        browser = await p.chromium.launch(
            headless=True,
            args=["--autoplay-policy=no-user-gesture-required"])
        context = await browser.new_context(
            viewport={"width": 390, "height": 844})
        page_errors: list[str] = []

        # 1) API 登录：拿 token 后注入 localStorage，避免 UI 登录页的选择器耦合。
        token = ""
        resp = await context.request.post(
            f"{BASE}/api/auth/login",
            data=json.dumps({"account": args.account, "password": args.password}),
            headers={"Content-Type": "application/json"})
        if resp.ok:
            token = str((await resp.json()).get("token") or "")
        check(bool(token), "登录成功（token 非空）", f"status={resp.status}")
        await context.add_init_script(
            "localStorage.setItem('douyin_token', %s);" % json.dumps(token))

        # 2) 清掉该用户在此视频上的断点进度，保证从 0 开始播放。
        if token:
            await context.request.delete(
                f"{BASE}/api/history/{video_id}",
                headers={"Authorization": f"Bearer {token}"})

        # 3) 后端基线。
        detail = await context.request.get(f"{BASE}/api/videos/{video_id}")
        before_api = int((await detail.json()).get("play_count") or 0)
        print(f"baseline: video={video_id} api_play_count={before_api}")

        page = await context.new_page()
        page.on("pageerror", lambda exc: page_errors.append(str(exc)))
        await page.goto(url, wait_until="domcontentloaded")
        await page.wait_for_selector("#player", timeout=15000)
        await page.wait_for_selector("[data-play-count]", timeout=15000)
        before_dom = int(await page.get_attribute("[data-play-count]", "data-raw") or 0)
        check(before_dom == before_api, "页面初始统计 == 后端值",
              f"dom={before_dom} api={before_api}")

        # 4) 只进入不播放：统计必须不变（防止「进入即计数」口径回退）。
        await page.wait_for_timeout(1500)
        idle_dom = int(await page.get_attribute("[data-play-count]", "data-raw") or 0)
        check(idle_dom == before_dom, "进入 1.5s 未播放时统计不变",
              f"idle={idle_dom} init={before_dom}")
        idle_detail = await context.request.get(f"{BASE}/api/videos/{video_id}")
        idle_api = int((await idle_detail.json()).get("play_count") or 0)
        check(idle_api == before_api, "进入 1.5s 未播放时后端不变",
              f"idle={idle_api} baseline={before_api}")

        # 5) 真播放到 >=3s，并等统计更新。
        await page.evaluate("() => document.querySelector('#player').play()")
        await page.wait_for_function(
            "() => { const v = document.querySelector('#player');"
            " return v.currentTime >= 5.2 || v.ended ||"
            " (v.duration && v.currentTime >= v.duration - 0.3); }",
            timeout=25000)
        played = await page.evaluate(
            "() => document.querySelector('#player').currentTime")
        duration = await page.evaluate(
            "() => document.querySelector('#player').duration || 0")
        check(played >= 3.0, "视频确实播放到 >=3s", f"currentTime={played:.2f}s")
        ratio = (played / duration) if duration else 1.0
        check(ratio >= 0.1 or played >= 5.0 or played >= duration - 0.5,
              "达到 10%（或播 >=5s / 播到结尾）",
              f"{played:.2f}/{duration:.2f}s")

        try:
            await page.wait_for_function(
                "(base) => Number(document.querySelector('[data-play-count]')"
                ".dataset.raw || 0) > base",
                arg=before_dom, timeout=10000)
        except Exception:  # noqa: BLE001 - 超时就是断言失败，下面统一记录
            pass
        after_dom = int(await page.get_attribute("[data-play-count]", "data-raw") or 0)
        check(after_dom >= before_dom + 1, "页面统计增加 >=1",
              f"before={before_dom} after={after_dom}")

        # 6) 后端真值：统计接口必须同步 +1（不是前端自增假象）。
        detail2 = await context.request.get(f"{BASE}/api/videos/{video_id}")
        after_api = int((await detail2.json()).get("play_count") or 0)
        check(after_api == before_api + 1, "后端 play_count 精确 +1",
              f"before={before_api} after={after_api}")

        # 7) 同一 SPA 会话再次进入同一视频：按会话一次，不能重复暴增。
        #    用 hash 路由切换而非 goto，确保不刷新页面（reportedPlays 保留）。
        await page.evaluate("() => { location.hash = '#/feed'; }")
        await page.wait_for_selector(".feed-grid", timeout=15000)
        await page.evaluate(
            "() => { location.hash = '#/video/%d'; }" % video_id)
        await page.wait_for_selector("#player", timeout=15000)
        await page.wait_for_timeout(1500)
        reenter_dom = int(
            await page.get_attribute("[data-play-count]", "data-raw") or 0)
        check(reenter_dom == after_dom, "同会话重进不重复计数（页面）",
              f"after={after_dom} reenter={reenter_dom}")
        detail3 = await context.request.get(f"{BASE}/api/videos/{video_id}")
        reenter_api = int((await detail3.json()).get("play_count") or 0)
        check(reenter_api == after_api, "同会话重进不重复计数（后端）",
              f"after={after_api} reenter={reenter_api}")

        # 8) 无 JS 异常（含 app.js 语法/运行错误）。
        check(not page_errors, "无页面 JS 异常", str(page_errors[:3]))

        await browser.close()

    service.stop()
    print(f"checks={CHECKS} failures={len(FAILURES)}")
    if FAILURES:
        for item in FAILURES:
            print(f"  - {item}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
