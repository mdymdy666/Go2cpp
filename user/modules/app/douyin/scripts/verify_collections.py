# -*- coding: utf-8 -*-
"""H48 视频合集最小可用验收（API + 页面渲染）。

覆盖：
  A. API：登录 user01 → 建 1 个合集（含标题/描述校验、未登录 401、敏感词 422）
     → 加入 2 个已发布视频 → GET 详情断言 2 条且按加入顺序、视频卡片字段齐全
     → 重复加入 added=false 且不重复 → 列表 video_count=2 且封面回退第一个视频封面
     → 删除/重新加入 → 非 owner 403、不存在视频 404、匿名可读他人合集。
  B. 页面（Playwright）：#/collections 渲染合集卡片（含 video_count）；点卡片进
     #/collection/:id 渲染视频网格且顺序与 API 一致、可点进播放页；视频详情页
     「加入合集」弹窗可点选（重复加入有明确提示）；本人主页有「合集」入口；
     游客在他人主页可见只读合集区（无「移出合集」按钮）；全程无 pageerror。

用法：
  BASE=http://127.0.0.1:30198 python3 user/modules/app/douyin/scripts/verify_collections.py
前置：douyin --serve 运行在该 BASE；账号 user01/user02 存在（Passw0rd!）。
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


def login(account):
    status, payload = api("/api/auth/login", "POST",
                          {"account": account, "password": PASSWORD})
    if status != 200 or not payload.get("token") or not payload.get("user"):
        raise RuntimeError("登录 %s 失败 status=%s payload=%s"
                           % (account, status, payload))
    return payload["token"], int(payload["user"]["id"])


def pick_videos():
    """选 2 个已发布且可播放的视频：优先有封面的，保证列表封面回退可断言。"""
    status, payload = api("/api/videos?limit=60")
    if status != 200:
        raise RuntimeError("GET /api/videos -> %s" % status)
    candidates = []
    for item in payload.get("items", []):
        if item.get("status") != "published":
            continue
        if not item.get("video") or int(item.get("duration_ms") or 0) < 5000:
            continue
        candidates.append(item)
    with_cover = [item for item in candidates if item.get("cover")]
    ordered = with_cover + [item for item in candidates if not item.get("cover")]
    if len(ordered) < 2:
        raise RuntimeError("可用 published 视频不足 2 个：%d" % len(ordered))
    return ordered[0], ordered[1]


def api_checks(token, uid):
    stamp = str(int(time.time()))
    status, payload = api("/api/collections?user_id=%d" % uid, token=token)
    base_count = len(payload.get("items") or [])
    check("GET 我的合集 200", status == 200, "status=%s" % status)
    check("合集列表含 items 数组", isinstance(payload.get("items"), list),
          repr(type(payload.get("items"))))

    status, payload = api("/api/collections")
    check("缺少 user_id 返回 400", status == 400, "status=%s" % status)

    status, payload = api("/api/collections", "POST", {"title": "未登录合集"})
    check("未登录创建合集 401", status == 401 and payload.get("error") == "unauthorized",
          "status=%s error=%s" % (status, payload.get("error")))

    status, payload = api("/api/collections", "POST", {"title": ""}, token)
    check("空标题 400 invalid_title",
          status == 400 and payload.get("error") == "invalid_title",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = api("/api/collections", "POST", {"title": "x" * 31}, token)
    check("标题超 30 字 400 invalid_title",
          status == 400 and payload.get("error") == "invalid_title",
          "status=%s" % status)
    status, payload = api("/api/collections", "POST", {"title": "赌博合集"}, token)
    check("标题含敏感词 422 sensitive_word",
          status == 422 and payload.get("error") == "sensitive_word",
          "status=%s error=%s" % (status, payload.get("error")))

    title = "合集验收" + stamp
    description = "H48 自动验收：有序收录，重复加入不重复。"
    status, payload = api("/api/collections", "POST",
                          {"title": title, "description": description}, token)
    check("创建合集 201", status == 201, "status=%s" % status)
    collection = payload.get("collection") or {}
    cid = int(collection.get("id") or 0)
    check("创建返回合集 id>0", cid > 0, "id=%s" % cid)
    check("创建回显 title/description",
          collection.get("title") == title
          and collection.get("description") == description,
          repr(collection.get("title")))
    check("新合集 video_count=0 且 cover 为空",
          int(collection.get("video_count") or 0) == 0
          and (collection.get("cover") or "") == "",
          "count=%s cover=%r" % (collection.get("video_count"),
                                 collection.get("cover")))

    status, payload = api("/api/collections?user_id=%d" % uid, token=token)
    items = payload.get("items") or []
    ids = [int(item.get("id") or 0) for item in items]
    check("列表含新合集且总数 +1",
          cid in ids and len(items) == base_count + 1,
          "base=%d now=%d" % (base_count, len(items)))
    check("列表按创建时间倒序（新合集在首位）", bool(ids) and ids[0] == cid,
          str(ids[:3]))

    v1, v2 = pick_videos()
    v1_id, v2_id = int(v1["id"]), int(v2["id"])

    status, payload = api("/api/collections/%d/videos" % cid, "POST",
                          {"video_id": v1_id}, token)
    check("加入视频1 200 且 added=true",
          status == 200 and payload.get("added") is True,
          "status=%s added=%s" % (status, payload.get("added")))
    check("加入视频1 后 video_count=1",
          int(payload.get("video_count") or -1) == 1,
          "count=%s" % payload.get("video_count"))
    status, payload = api("/api/collections/%d/videos" % cid, "POST",
                          {"video_id": v2_id}, token)
    check("加入视频2 200 且 added=true",
          status == 200 and payload.get("added") is True,
          "status=%s added=%s" % (status, payload.get("added")))
    check("加入视频2 后 video_count=2",
          int(payload.get("video_count") or -1) == 2,
          "count=%s" % payload.get("video_count"))

    status, payload = api("/api/collections/%d" % cid, token=token)
    detail = payload.get("collection") or {}
    videos = payload.get("videos") or []
    got_ids = [int(item.get("id") or 0) for item in videos]
    check("合集详情 200 且 count=2",
          status == 200 and int(payload.get("count") or 0) == 2,
          "status=%s count=%s" % (status, payload.get("count")))
    check("详情视频按加入顺序（position 升序）",
          got_ids == [v1_id, v2_id], str(got_ids))
    check("详情回显合集标题", detail.get("title") == title,
          repr(detail.get("title")))
    card_keys = ("id", "author_id", "author", "title", "cover", "video",
                 "duration_ms", "kind", "play_count", "like_count")
    missing = [key for key in card_keys if key not in (videos[0] if videos else {})]
    check("详情视频含卡片字段", not missing, str(missing))
    check("详情 is_owner=true", payload.get("is_owner") is True,
          repr(payload.get("is_owner")))
    check("详情 owner 为当前用户",
          int((payload.get("owner") or {}).get("id") or 0) == uid,
          repr((payload.get("owner") or {}).get("id")))

    status, payload = api("/api/collections/%d/videos" % cid, "POST",
                          {"video_id": v1_id}, token)
    check("重复加入 200 且 added=false",
          status == 200 and payload.get("added") is False,
          "status=%s added=%s" % (status, payload.get("added")))
    check("重复加入后 video_count 仍为 2",
          int(payload.get("video_count") or -1) == 2,
          "count=%s" % payload.get("video_count"))
    status, payload = api("/api/collections/%d" % cid, token=token)
    got_ids = [int(item.get("id") or 0) for item in (payload.get("videos") or [])]
    check("重复加入不产生重复项", got_ids == [v1_id, v2_id], str(got_ids))

    status, payload = api("/api/collections?user_id=%d" % uid, token=token)
    target = next((item for item in (payload.get("items") or [])
                   if int(item.get("id") or 0) == cid), {})
    check("列表 video_count=2", int(target.get("video_count") or -1) == 2,
          "count=%s" % target.get("video_count"))
    check("列表封面回退第一个视频封面",
          (target.get("cover") or "") == (v1.get("cover") or ""),
          "cover=%r v1_cover=%r" % (target.get("cover"), v1.get("cover")))

    status, payload = api("/api/collections?user_id=%d" % uid)
    anonymous_ids = [int(item.get("id") or 0)
                     for item in (payload.get("items") or [])]
    check("匿名能在他人合集列表看到该合集", cid in anonymous_ids,
          str(anonymous_ids[:3]))

    status, payload = api("/api/collections/%d/videos" % cid, "POST",
                          {"video_id": 99999999}, token)
    check("加入不存在的视频 404 video_not_found",
          status == 404 and payload.get("error") == "video_not_found",
          "status=%s error=%s" % (status, payload.get("error")))

    other_token, other_uid = login("user02")
    check("登录 user02", other_uid > 0 and other_uid != uid, "uid=%d" % other_uid)
    status, payload = api("/api/collections/%d/videos" % cid, "POST",
                          {"video_id": v1_id}, other_token)
    check("非 owner 加入 403 forbidden",
          status == 403 and payload.get("error") == "forbidden",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = api("/api/collections/%d/videos/%d" % (cid, v2_id),
                          "DELETE", None, other_token)
    check("非 owner 删除 403 forbidden",
          status == 403 and payload.get("error") == "forbidden",
          "status=%s" % status)

    status, payload = api("/api/collections/%d/videos/%d" % (cid, v2_id),
                          "DELETE", None, token)
    check("owner 删除视频 200 且 removed=true",
          status == 200 and payload.get("removed") is True,
          "status=%s removed=%s" % (status, payload.get("removed")))
    check("删除后 video_count=1",
          int(payload.get("video_count") or -1) == 1,
          "count=%s" % payload.get("video_count"))
    status, payload = api("/api/collections/%d/videos/%d" % (cid, v2_id),
                          "DELETE", None, token)
    check("重复删除 200 且 removed=false（幂等）",
          status == 200 and payload.get("removed") is False,
          "status=%s removed=%s" % (status, payload.get("removed")))

    status, payload = api("/api/collections/%d/videos" % cid, "POST",
                          {"video_id": v2_id}, token)
    check("删除后可重新加入 200 added=true",
          status == 200 and payload.get("added") is True,
          "status=%s added=%s" % (status, payload.get("added")))
    status, payload = api("/api/collections/%d" % cid, token=token)
    got_ids = [int(item.get("id") or 0) for item in (payload.get("videos") or [])]
    check("重新加入后顺序仍为 [视频1, 视频2]", got_ids == [v1_id, v2_id],
          str(got_ids))

    return {"cid": cid, "title": title, "v1": v1, "v2": v2}


async def browser_checks(token, uid, cid, title, v1, v2):
    v1_id, v2_id = int(v1["id"]), int(v2["id"])
    async with async_playwright() as playwright:
        browser = await playwright.chromium.launch()
        try:
            context = await browser.new_context(
                viewport={"width": 390, "height": 844})
            await context.add_init_script(
                "sessionStorage.setItem('douyin_token', %s)" % json.dumps(token))
            page = await context.new_page()
            page.on("pageerror", lambda error: page_errors.append(str(error)))

            await page.goto(BASE + "/#/collections", wait_until="domcontentloaded")
            await page.wait_for_selector(".collection-card", timeout=15000)
            cards = page.locator(".collection-card")
            check("页面渲染合集卡片", await cards.count() >= 1,
                  "count=%d" % (await cards.count()))
            card = page.locator(".collection-card", has_text=title)
            check("新合集卡片可见", await card.count() == 1,
                  "count=%d" % (await card.count()))
            meta = (await card.locator(".collection-meta").inner_text()).strip()
            check("卡片显示 video_count=2", meta == "2 个视频", meta)

            await card.click()
            await page.wait_for_function(
                "(cid) => location.hash === '#/collection/' + cid",
                arg=cid, timeout=10000)
            await page.wait_for_selector(".works-grid .work-card", timeout=15000)
            count = await page.locator(".works-grid .work-card").count()
            check("合集详情网格 2 个视频", count == 2, "count=%d" % count)
            titles = [text.strip() for text in
                      await page.locator(".works-grid .work-title").all_text_contents()]
            check("详情网格顺序与 API 一致",
                  titles == [v1.get("title"), v2.get("title")], str(titles))
            hrefs = await page.eval_on_selector_all(
                ".works-grid .work-card a.work",
                "els => els.map(el => el.getAttribute('href'))")
            check("详情网格可点进播放页",
                  hrefs == ["#/video/%d" % v1_id, "#/video/%d" % v2_id],
                  str(hrefs))

            await page.goto(BASE + "/#/video/%d" % v1_id,
                            wait_until="domcontentloaded")
            await page.wait_for_selector(".detail", timeout=15000)
            check("视频详情有「加入合集」按钮",
                  await page.locator("[data-action='collection-pick']").count() == 1)
            await page.click("[data-action='collection-pick']")
            await page.wait_for_selector("#collectionPickerModal", timeout=10000)
            rows = page.locator("#collectionPickerModal .collection-pick-row")
            check("加入合集弹窗列出我的合集", await rows.count() >= 1,
                  "count=%d" % (await rows.count()))
            row = page.locator("#collectionPickerModal .collection-pick-row",
                               has_text=title)
            check("弹窗含目标合集", await row.count() == 1)
            await row.click()
            await page.wait_for_selector("#collectionPickerModal",
                                         state="detached", timeout=10000)
            await page.wait_for_function(
                "() => (document.querySelector('#toast')?.textContent || '')"
                ".includes('合集')", timeout=5000)
            toast_text = await page.locator("#toast").inner_text()
            check("弹窗点选有明确反馈（重复加入提示）",
                  "已经在合集里" in toast_text, toast_text.strip())

            await page.goto(BASE + "/#/profile/%d" % uid,
                            wait_until="domcontentloaded")
            await page.wait_for_selector(".profile-head", timeout=15000)
            check("本人主页有「合集」入口",
                  await page.locator('a[href="#/collections"]').count() >= 1)

            guest = await browser.new_context(
                viewport={"width": 390, "height": 844})
            guest_page = await guest.new_page()
            guest_page.on("pageerror",
                          lambda error: page_errors.append(str(error)))
            await guest_page.goto(BASE + "/#/profile/%d" % uid,
                                  wait_until="domcontentloaded")
            await guest_page.wait_for_selector(".collection-block", timeout=15000)
            guest_card = guest_page.locator(
                ".collection-block .collection-card", has_text=title)
            check("游客在他人主页可见其合集列表",
                  await guest_card.count() == 1,
                  "count=%d" % (await guest_card.count()))
            check("他人主页合集只读（无移出按钮）",
                  await guest_page.locator(
                      ".collection-block [data-action='collection-remove']"
                  ).count() == 0)
            await guest.close()

            check("全程无 pageerror", len(page_errors) == 0,
                  "; ".join(page_errors[:2]))
            await context.close()
        finally:
            await browser.close()


def main():
    token, uid = login("user01")
    check("登录 user01", uid > 0, "uid=%d" % uid)
    data = api_checks(token, uid)
    asyncio.run(browser_checks(token, uid, data["cid"], data["title"],
                               data["v1"], data["v2"]))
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
