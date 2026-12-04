# -*- coding: utf-8 -*-
"""H46 创作者数据面板最小可用验收（API + 页面渲染）。

覆盖：
  A. API：登录 user01 → GET /api/users/me/stats；校验 summary 5 个计数、
     trend 恰 7 天（日期升序、最后一天为今天）、top_videos ≤5 且按播放降序，
     字段/类型/非负；总播放/总点赞与作品列表逐条求和一致；未登录 401。
  B. 页面：#/creator-stats 渲染 4 张数字卡 + 7 根趋势柱 + Top5 列表且可点进
     详情；未登录只给登录提示；本人主页有「数据中心」入口；全程无 pageerror。

用法：
  BASE=http://127.0.0.1:30198 python3 user/modules/app/douyin/scripts/verify_creator_stats.py
前置：douyin --serve 运行在该 BASE；账号 user01/Passw0rd! 存在。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import json
import os
import sys
import time
import traceback
import urllib.error
import urllib.request

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = os.environ.get("BASE", "http://127.0.0.1:30080").rstrip("/")
PASSWORD = "Passw0rd!"
checks = []
page_errors = []


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


def api(path, method="GET", body=None, token=""):
    data = None
    headers = {"Accept": "application/json"}
    if body is not None:
        data = json.dumps(body, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    if token:
        headers["Authorization"] = "Bearer " + token
    request = urllib.request.Request(BASE + path, data=data, headers=headers,
                                     method=method)
    try:
        with urllib.request.urlopen(request, timeout=10) as response:
            text = response.read().decode("utf-8", "replace")
            return response.status, (json.loads(text) if text else {})
    except urllib.error.HTTPError as error:
        text = error.read().decode("utf-8", "replace")
        try:
            payload = json.loads(text) if text else {}
        except json.JSONDecodeError:
            payload = {"raw": text}
        return error.code, payload


def is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def api_checks(token, uid):
    status, payload = api("/api/users/me/stats", token=token)
    check("GET /api/users/me/stats 返回 200", status == 200, str(status))
    summary = payload.get("summary") if isinstance(payload, dict) else None
    expected_keys = {"videos", "total_views", "total_likes", "followers", "following"}
    check("summary 含 5 个计数字段",
          isinstance(summary, dict) and expected_keys <= set(summary), repr(summary))
    for key in ("videos", "total_views", "total_likes", "followers", "following"):
        value = summary.get(key) if isinstance(summary, dict) else None
        check("summary.%s 为非负整数" % key, is_int(value) and value >= 0, repr(value))

    trend = payload.get("trend") if isinstance(payload, dict) else None
    check("trend 恰为 7 天",
          isinstance(trend, list) and len(trend) == 7,
          "len=%s" % (len(trend) if isinstance(trend, list) else trend))
    trend = trend if isinstance(trend, list) else []
    dates = [day.get("date") for day in trend if isinstance(day, dict)]
    date_ok = (len(dates) == 7 and
               all(isinstance(d, str) and len(d) == 10 and d[4] == "-" and d[7] == "-"
                   for d in dates) and
               all(dates[i] < dates[i + 1] for i in range(len(dates) - 1)))
    check("trend 日期为 YYYY-MM-DD 且升序", date_ok, str(dates))
    values_ok = all(
        isinstance(day, dict) and is_int(day.get("views")) and is_int(day.get("likes"))
        and day.get("views") >= 0 and day.get("likes") >= 0 for day in trend)
    check("trend.views/likes 为非负整数", values_ok)
    today = time.strftime("%Y-%m-%d")
    check("trend 最后一天为今天",
          len(trend) == 7 and trend[-1].get("date") == today,
          "last=%s today=%s" % (trend[-1].get("date") if trend else None, today))

    top = payload.get("top_videos") if isinstance(payload, dict) else None
    check("top_videos 为数组且不超过 5 条",
          isinstance(top, list) and len(top) <= 5, repr(type(top)))
    top = top if isinstance(top, list) else []
    fields_ok = all(
        isinstance(video, dict) and is_int(video.get("id")) and video.get("id") > 0
        and isinstance(video.get("title"), str) and isinstance(video.get("cover"), str)
        and is_int(video.get("view_count")) and video.get("view_count") >= 0
        and is_int(video.get("like_count")) and video.get("like_count") >= 0
        for video in top)
    check("top_videos 字段/类型齐全", fields_ok, str(top[:1]))
    sorted_ok = all(top[i].get("view_count", 0) >= top[i + 1].get("view_count", 0)
                    for i in range(len(top) - 1))
    check("top_videos 按播放量降序", sorted_ok)

    # 与主页作品列表交叉校验，防止 summary 与榜单口径漂移。
    status2, published = api("/api/users/%d/videos?limit=60" % uid)
    items = published.get("items", []) if isinstance(published, dict) else []
    check("summary.videos 与已发布作品数一致",
          status2 == 200 and isinstance(summary, dict) and summary.get("videos") == len(items),
          "summary=%s items=%d" % (summary.get("videos") if isinstance(summary, dict) else None,
                                   len(items)))
    total_views = sum(int(item.get("play_count") or 0) for item in items)
    total_likes = sum(int(item.get("like_count") or 0) for item in items)
    check("summary.total_views 与作品播放量之和一致",
          isinstance(summary, dict) and summary.get("total_views") == total_views,
          "summary=%s sum=%d" % (summary.get("total_views") if isinstance(summary, dict) else None,
                                 total_views))
    check("summary.total_likes 与作品点赞量之和一致",
          isinstance(summary, dict) and summary.get("total_likes") == total_likes,
          "summary=%s sum=%d" % (summary.get("total_likes") if isinstance(summary, dict) else None,
                                 total_likes))
    published_ids = {int(item.get("id") or 0) for item in items}
    top_ids = {int(video.get("id") or 0) for video in top}
    check("top_videos 均属于已发布作品", top_ids <= published_ids,
          "top=%s published=%s" % (sorted(top_ids), sorted(published_ids)))

    status3, _ = api("/api/users/me/stats")
    check("未登录 GET /api/users/me/stats 返回 401", status3 == 401, str(status3))
    return payload


async def browser_checks(token, uid, payload):
    async with async_playwright() as playwright:
        browser = await playwright.chromium.launch(headless=True)
        try:
            guest = await browser.new_context(viewport={"width": 390, "height": 844})
            page = await guest.new_page()
            page.on("pageerror", lambda error: page_errors.append(str(error)))
            await page.goto(BASE + "/#/creator-stats", wait_until="domcontentloaded")
            try:
                await page.wait_for_selector("text=登录后查看数据中心", timeout=10000)
                guest_prompt = True
            except Exception:
                guest_prompt = False
            check("未登录打开 #/creator-stats 显示登录提示", guest_prompt)
            check("未登录不渲染数据卡片",
                  await page.locator(".creator-stat").count() == 0)
            await guest.close()

            context = await browser.new_context(viewport={"width": 390, "height": 844})
            await context.add_init_script(
                "sessionStorage.setItem('douyin_token', %s)" % json.dumps(token))
            page = await context.new_page()
            page.on("pageerror", lambda error: page_errors.append(str(error)))
            await page.goto(BASE + "/#/creator-stats", wait_until="domcontentloaded")
            await page.wait_for_selector(".creator-cards", timeout=15000)

            cards = page.locator(".creator-stat")
            check("页面渲染 4 张数字卡", await cards.count() == 4,
                  "count=%d" % (await cards.count()))
            labels = [text.strip() for text in
                      await page.locator(".creator-stat span").all_text_contents()]
            check("数字卡为 播放/点赞/粉丝/作品",
                  labels[:4] == ["播放", "点赞", "粉丝", "作品"], str(labels))
            bars = page.locator(".trend-col")
            check("趋势图渲染 7 根柱", await bars.count() == 7,
                  "count=%d" % (await bars.count()))
            heights = await page.eval_on_selector_all(
                ".trend-fill", "els => els.map(el => el.style.height)")
            check("每根柱都有高度样式",
                  len(heights) == 7 and all(str(h).endswith("%") for h in heights),
                  str(heights))
            top_items = page.locator(".top-video-item")
            expected_top = len(payload.get("top_videos") or [])
            check("作品榜条数与 API top_videos 一致",
                  await top_items.count() == expected_top,
                  "page=%d api=%d" % (await top_items.count(), expected_top))
            hrefs = await page.eval_on_selector_all(
                ".top-video-item", "els => els.map(el => el.getAttribute('href'))")
            expected_hrefs = ["#/video/%d" % int(video["id"])
                              for video in (payload.get("top_videos") or [])]
            check("作品榜可点进视频详情", hrefs == expected_hrefs, str(hrefs))

            await page.goto(BASE + "/#/profile/%d" % uid, wait_until="domcontentloaded")
            await page.wait_for_selector(".profile-head", timeout=15000)
            try:
                await page.wait_for_selector('a[href="#/creator-stats"]', timeout=10000)
                entry_count = await page.locator('a[href="#/creator-stats"]').count()
            except Exception:
                entry_count = 0
            check("本人主页有「数据中心」入口", entry_count >= 1,
                  "count=%d" % entry_count)
            check("全程无 pageerror", len(page_errors) == 0, "; ".join(page_errors[:2]))
            await context.close()
        finally:
            await browser.close()


def main():
    status, payload = api("/api/auth/login", "POST",
                          {"account": "user01", "password": PASSWORD})
    if status != 200 or not payload.get("token") or not payload.get("user"):
        print("登录失败 status=%s payload=%s" % (status, payload))
        return 1
    token = payload["token"]
    uid = int(payload["user"]["id"])
    check("登录 user01", True, "uid=%d" % uid)
    stats = api_checks(token, uid)
    asyncio.run(browser_checks(token, uid, stats))
    return 0


if __name__ == "__main__":
    code = 1
    try:
        code = main()
    except Exception:
        traceback.print_exc()
        code = 1
    finally:
        total = len(checks)
        failures = sum(1 for _, ok, _ in checks if not ok)
        print("checks=%d failures=%d" % (total, failures))
        sys.stdout.flush()
    sys.exit(0 if code == 0 and all(ok for _, ok, _ in checks) else 1)
