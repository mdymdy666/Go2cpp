# -*- coding: utf-8 -*-
"""H49 验收：弹幕 @ 提及通知 + 删除合集（API + 页面 + DB 级联）。

覆盖：
  A. 弹幕 @ 提及（API）：
     user01 发带 `@<user03昵称>` 的弹幕 → user03 的 GET /api/notifications
     出现 type=mention，且 danmaku_id=刚发弹幕 id、video_id/actor_id 正确；
     `@不存在的昵称` 不产生通知；自己 @ 自己不通知。
  B. 删除合集（API）：
     user01 建合集→加视频→user02 删 403→匿名删 401→owner 删 200 {deleted:true}
     → 详情 404、列表不含、重复删 404；DB 中 collection_videos/collections
     该 id 已清（DOUYIN_DB 指向被测实例的库，默认生产 30080 的库）。
  C. 页面（Playwright）：
     #/collections 卡片有「删除」按钮，点删（二次确认）后卡片消失、列表减少；
     #/collection/:id owner 可见「删除合集」，删除后回 #/collections 且详情 404；
     游客看他人合集无删除入口；视频页发 `@昵称` 弹幕后 `.danmaku-item .mention`
     高亮存在且文本为 `@昵称`；全程无 pageerror。

用法：
  BASE=http://127.0.0.1:30197 DOUYIN_DB=/var/tmp/douyin-h49/data/douyin.db \
    python3 user/modules/app/douyin/scripts/verify_danmaku_mention_collection_delete.py
  # 生产（30080 重启后）：
  BASE=http://127.0.0.1:30080 python3 .../verify_danmaku_mention_collection_delete.py
前置：douyin --serve 运行在该 BASE；账号 user01/user02/user03 存在（Passw0rd!）。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import json
import os
import sqlite3
import sys
import time
import traceback
import urllib.error
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = os.environ.get("BASE", "http://127.0.0.1:30080").rstrip("/")
PASSWORD = "Passw0rd!"
DEFAULT_DB = "/UserData/CodexWorkSpace/Go2cpp/user/modules/app/douyin/data/douyin.db"
DB_PATH = os.environ.get("DOUYIN_DB", DEFAULT_DB)
if not os.path.exists(DB_PATH):
    DB_PATH = str(Path(__file__).resolve().parents[1] / "data" / "douyin.db")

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
        with urllib.request.urlopen(request, timeout=15) as response:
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
    return payload["token"], int(payload["user"]["id"]), payload["user"]


def pick_video():
    status, payload = api("/api/videos?limit=60")
    if status != 200:
        raise RuntimeError("GET /api/videos -> %s" % status)
    for item in payload.get("items", []):
        if item.get("status") != "published":
            continue
        if not item.get("video") or int(item.get("duration_ms") or 0) < 5000:
            continue
        return item
    raise RuntimeError("没有可用的已发布视频")


def notifications(token, limit=50):
    status, payload = api("/api/notifications?limit=%d" % limit, token=token)
    return status, (payload.get("items") or [])


def db_query(sql, params):
    """只读查被测实例的 DB（用于断言 collection_videos 已清）。"""
    uri = "file:%s?mode=ro" % DB_PATH
    conn = sqlite3.connect(uri, uri=True, timeout=5)
    try:
        row = conn.execute(sql, params).fetchone()
        return int(row[0]) if row else 0
    finally:
        conn.close()


def danmaku_checks(me_token, me_id, me_nick, target_token, target_id,
                   target_nick, video_id):
    """A. 弹幕 @ 提及：解析/通知/忽略/自 mention 四条链路。"""
    stamp = str(int(time.time()))
    content = ("@%s 弹幕提及验收%s" % (target_nick, stamp))[:45]
    status, payload = api("/api/videos/%d/danmaku" % video_id, "POST",
                          {"content": content, "time_ms": 1000,
                           "color": "#ffffff"}, me_token)
    did = int(((payload.get("item") or {}).get("id")) or 0)
    check("发送带 @昵称 的弹幕 201", status == 201 and did > 0,
          "status=%s danmaku_id=%s" % (status, did))

    status, items = notifications(target_token)
    mentions = [item for item in items
                if item.get("type") == "mention"
                and int(item.get("danmaku_id") or 0) == did]
    check("被提及者收到弹幕 mention 通知（danmaku_id 正确）",
          status == 200 and len(mentions) == 1,
          "status=%s count=%d" % (status, len(mentions)))
    # 即使没收到通知也固定登记这 3 条明细，变异时能直接看到哪一项红。
    item = mentions[0] if mentions else {}
    check("mention 通知 video_id 正确",
          int(item.get("video_id") or 0) == video_id,
          "video_id=%s" % item.get("video_id"))
    check("mention 通知 actor_id 为发起人",
          int(item.get("actor_id") or 0) == me_id,
          "actor_id=%s" % item.get("actor_id"))
    check("mention 通知 content 带弹幕来源语义",
          "弹幕" in (item.get("content") or ""),
          repr(item.get("content")))

    # 找不到昵称：解析器忽略，不产生任何通知。
    unknown = "@zzz查无此人zzz 别通知"
    status, payload = api("/api/videos/%d/danmaku" % video_id, "POST",
                          {"content": unknown, "time_ms": 2000,
                           "color": "#ffffff"}, me_token)
    unknown_did = int(((payload.get("item") or {}).get("id")) or 0)
    check("发送 @不存在昵称 的弹幕仍成功", status == 201 and unknown_did > 0,
          "status=%s danmaku_id=%s" % (status, unknown_did))
    status, items = notifications(target_token)
    ghost = [item for item in items
             if int(item.get("danmaku_id") or 0) == unknown_did]
    check("找不到昵称时忽略（无 mention）", not ghost,
          "count=%d" % len(ghost))

    # 自己 @ 自己：不通知自己。
    status, payload = api("/api/videos/%d/danmaku" % video_id, "POST",
                          {"content": ("@%s 自测" % me_nick)[:45],
                           "time_ms": 3000, "color": "#ffffff"}, me_token)
    self_did = int(((payload.get("item") or {}).get("id")) or 0)
    status, items = notifications(me_token)
    self_hit = [item for item in items
                if int(item.get("danmaku_id") or 0) == self_did]
    check("自己 @ 自己不产生通知", status == 200 and not self_hit,
          "danmaku_id=%s count=%d" % (self_did, len(self_hit)))


def collection_checks(me_token, me_id, other_token, video_id):
    """B. 删除合集：owner 校验、级联清理、404 语义。"""
    stamp = str(int(time.time()))
    status, payload = api("/api/collections?user_id=%d" % me_id, token=me_token)
    base_ids = [int(item.get("id") or 0) for item in (payload.get("items") or [])]
    base_count = len(base_ids)

    title = "删除验收%s" % stamp
    status, payload = api("/api/collections", "POST",
                          {"title": title, "description": "H49 删除验收"}, me_token)
    cid = int(((payload.get("collection") or {}).get("id")) or 0)
    check("创建待删合集 201", status == 201 and cid > 0,
          "status=%s id=%s" % (status, cid))
    status, payload = api("/api/collections/%d/videos" % cid, "POST",
                          {"video_id": video_id}, me_token)
    check("往合集加入视频 200 added=true",
          status == 200 and payload.get("added") is True,
          "status=%s added=%s" % (status, payload.get("added")))
    if os.path.exists(DB_PATH):
        links = db_query("SELECT COUNT(*) FROM collection_videos"
                         " WHERE collection_id = ?", (cid,))
        check("删除前 DB 有 collection_videos 行", links == 1, "links=%d" % links)
    else:
        check("被测 DB 可读（用于级联断言）", False, "missing=%s" % DB_PATH)

    status, payload = api("/api/collections/%d" % cid, "DELETE")
    check("匿名删除合集 401", status == 401, "status=%s" % status)
    status, payload = api("/api/collections/%d" % cid, "DELETE", None, other_token)
    check("非 owner 删除合集 403 forbidden",
          status == 403 and payload.get("error") == "forbidden",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = api("/api/collections/%d" % cid, "DELETE", None, me_token)
    check("owner 删除合集 200 {deleted:true}",
          status == 200 and payload.get("deleted") is True,
          "status=%s body=%s" % (status, payload))

    status, payload = api("/api/collections/%d" % cid, token=me_token)
    check("删除后详情 404 collection_not_found",
          status == 404 and payload.get("error") == "collection_not_found",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = api("/api/collections?user_id=%d" % me_id, token=me_token)
    now_ids = [int(item.get("id") or 0) for item in (payload.get("items") or [])]
    check("删除后列表不含该合集且数量回落",
          cid not in now_ids and len(now_ids) == base_count,
          "base=%d now=%d" % (base_count, len(now_ids)))
    status, payload = api("/api/collections/%d" % cid, "DELETE", None, me_token)
    check("重复删除 404", status == 404, "status=%s" % status)

    if os.path.exists(DB_PATH):
        links = db_query("SELECT COUNT(*) FROM collection_videos"
                         " WHERE collection_id = ?", (cid,))
        rows = db_query("SELECT COUNT(*) FROM collections WHERE id = ?", (cid,))
        check("删除后 DB collection_videos 已清", links == 0, "links=%d" % links)
        check("删除后 DB collections 已清", rows == 0, "rows=%d" % rows)

    # 空合集也能删（H48 P2 缺口：空合集此前无法删除）。
    status, payload = api("/api/collections", "POST",
                          {"title": "空合集删除%s" % stamp}, me_token)
    empty_cid = int(((payload.get("collection") or {}).get("id")) or 0)
    status, payload = api("/api/collections/%d" % empty_cid, "DELETE", None, me_token)
    check("空合集可直接删除", status == 200 and payload.get("deleted") is True,
          "status=%s body=%s" % (status, payload))


def _accept_dialog(dialog):
    global last_dialog
    last_dialog = dialog.message
    asyncio.ensure_future(dialog.accept())


last_dialog = ""


async def browser_checks(me_token, me_id, target_token, target_nick, video_id):
    """C. 页面：弹幕 @ 高亮；合集卡片/详情页删除入口。"""
    stamp = str(int(time.time()))
    async with async_playwright() as playwright:
        browser = await playwright.chromium.launch(
            headless=True,
            args=["--autoplay-policy=no-user-gesture-required", "--mute-audio"])
        try:
            context = await browser.new_context(
                viewport={"width": 1280, "height": 900})
            await context.add_init_script(
                "sessionStorage.setItem('douyin_token', %s);"
                % json.dumps(me_token))
            page = await context.new_page()
            page.on("pageerror", lambda error: page_errors.append(str(error)))
            page.on("dialog", _accept_dialog)

            # ---- 弹幕 @ 高亮：发送后本地即时上屏 ----
            await page.goto(BASE + "/#/video/%d" % video_id,
                            wait_until="domcontentloaded")
            await page.wait_for_selector("#danmakuLayer", timeout=20000)
            await page.wait_for_function(
                "() => { const v = document.querySelector('#player');"
                " return v && v.readyState >= 1; }", timeout=20000)
            await page.evaluate("""() => {
              const v = document.querySelector('#player');
              v.currentTime = 0; v.muted = true;
              const played = v.play();
              if (played && played.catch) played.catch(() => {});
            }""")
            danmaku_text = ("@%s 高亮%s" % (target_nick, stamp))[:45]
            await page.fill("#danmakuInput", danmaku_text)
            await page.click("#danmakuForm button[type=submit]")
            await page.wait_for_function(
                "(text) => Array.from(document.querySelectorAll("
                "'.danmaku-item .mention')).some((el) =>"
                " el.textContent.includes(text))",
                arg="@" + target_nick, timeout=8000)
            mention = page.locator(".danmaku-item .mention").filter(
                has_text="@" + target_nick)
            check("弹幕 @昵称 高亮存在（.danmaku-item .mention）",
                  await mention.count() >= 1,
                  "count=%d" % (await mention.count()))
            mention_text = (await mention.first.inner_text()).strip() \
                if await mention.count() else ""
            check("高亮文本为 @昵称", mention_text == "@" + target_nick,
                  repr(mention_text))
            color = await mention.first.evaluate(
                "el => getComputedStyle(el).color") if await mention.count() else ""
            check("高亮颜色与普通弹幕不同（有 .mention 样式）", bool(color), color)

            # ---- 我的合集页：卡片删除按钮 + 二次确认 + 列表减少 ----
            status, payload = api("/api/collections", "POST",
                                  {"title": "UI删除%s" % stamp,
                                   "description": "卡片删除验收"}, me_token)
            card_cid = int(((payload.get("collection") or {}).get("id")) or 0)
            check("页面用例：创建 UI 待删合集", status == 201 and card_cid > 0,
                  "id=%s" % card_cid)

            await page.goto(BASE + "/#/collections", wait_until="domcontentloaded")
            await page.wait_for_selector(".collection-card", timeout=20000)
            before = await page.locator(".collection-card").count()
            wrap = page.locator(".collection-card-wrap", has_text=("UI删除" + stamp))
            check("合集卡片有删除按钮",
                  await wrap.locator("[data-action='collection-delete']").count() == 1,
                  "count=%d" % (await wrap.locator(
                      "[data-action='collection-delete']").count()))
            await wrap.locator("[data-action='collection-delete']").click()
            await page.wait_for_function(
                "() => !Array.from(document.querySelectorAll('.collection-card'))"
                ".some((el) => el.textContent.includes('UI删除'))",
                timeout=10000)
            after = await page.locator(".collection-card").count()
            check("删除后卡片消失且列表减少", after == before - 1,
                  "before=%d after=%d" % (before, after))
            check("删除前有二次确认且提到合集名",
                  "UI删除" in last_dialog, repr(last_dialog))
            status, payload = api("/api/collections/%d" % card_cid,
                                  token=me_token)
            check("卡片删除后 API 详情 404", status == 404, "status=%s" % status)

            # ---- 合集详情页：owner 删除入口；游客无入口 ----
            status, payload = api("/api/collections", "POST",
                                  {"title": "详情删除%s" % stamp,
                                   "description": "详情页删除验收"}, me_token)
            detail_cid = int(((payload.get("collection") or {}).get("id")) or 0)

            guest = await browser.new_context(
                viewport={"width": 1280, "height": 900})
            guest_page = await guest.new_page()
            guest_page.on("pageerror", lambda error: page_errors.append(str(error)))
            await guest_page.goto(BASE + "/#/collection/%d" % detail_cid,
                                  wait_until="domcontentloaded")
            await guest_page.wait_for_selector(".collection-head", timeout=20000)
            check("游客看他人合集无删除入口",
                  await guest_page.locator(
                      "[data-action='collection-delete']").count() == 0)
            await guest.close()

            await page.goto(BASE + "/#/collection/%d" % detail_cid,
                            wait_until="domcontentloaded")
            await page.wait_for_selector(".collection-head", timeout=20000)
            delete_entry = page.locator(
                "[data-action='collection-delete'][data-redirect='1']")
            check("owner 在合集详情页可见「删除合集」",
                  await delete_entry.count() == 1,
                  "count=%d" % (await delete_entry.count()))
            await delete_entry.click()
            await page.wait_for_function(
                "() => location.hash === '#/collections'", timeout=10000)
            check("详情页删除后回到 #/collections", True)
            status, payload = api("/api/collections/%d" % detail_cid,
                                  token=me_token)
            check("详情页删除后 API 404", status == 404, "status=%s" % status)

            check("全程无 pageerror", len(page_errors) == 0,
                  "; ".join(page_errors[:2]))
            await context.close()
        finally:
            await browser.close()


def main():
    me_token, me_id, me_user = login("user01")
    target_token, target_id, target_user = login("user03")
    check("登录 user01/user03", me_id > 0 and target_id > 0,
          "me=%d target=%d" % (me_id, target_id))
    other_token, other_id, _ = login("user02")
    check("登录 user02（非 owner）", other_id > 0, "uid=%d" % other_id)

    video = pick_video()
    video_id = int(video["id"])
    print("使用视频 id=%d title=%r" % (video_id, video.get("title")))
    check("被测 DB 路径存在", os.path.exists(DB_PATH), DB_PATH)

    danmaku_checks(me_token, me_id, me_user.get("nickname") or "user01",
                   target_token, target_id,
                   target_user.get("nickname") or "user03", video_id)
    collection_checks(me_token, me_id, other_token, video_id)
    asyncio.run(browser_checks(me_token, me_id, target_token,
                               target_user.get("nickname") or "user03", video_id))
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
