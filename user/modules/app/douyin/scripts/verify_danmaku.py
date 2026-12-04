# -*- coding: utf-8 -*-
"""H45 视频弹幕最小可用验收（API + 播放器黑盒）。

覆盖：
  A. API：登录 user01 → POST 2 条弹幕（time_ms=1000/2000）→ after_id 增量 GET
     能拉回这 2 条且字段（id/user/content/time_ms/color/created_at）齐全；
     未登录 POST 401；敏感词 422；超长 400；非法 color 400。
  B. 前端：视频详情页存在 .danmaku-layer / #danmakuToggle / #danmakuInput；
     播放后 3s 内出现 .danmaku-item；发送框本地即时上屏；开关能隐藏/恢复弹幕层；
     全程无 pageerror。

用法：
  BASE=http://127.0.0.1:30198 python3 user/modules/app/douyin/scripts/verify_danmaku.py
前置：douyin --serve 运行在该 BASE；账号 user01/Passw0rd! 存在。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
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
js_errors = []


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


def pick_video():
    """优先选没有历史弹幕的已发布视频：首屏只有本次 POST 的 2 条，断言不受旧数据干扰。"""
    status, payload = api("/api/videos?limit=60")
    if status != 200:
        raise RuntimeError(f"GET /api/videos -> {status}")
    fallback = None
    for item in payload.get("items", []):
        if item.get("status") != "published" or int(item.get("duration_ms") or 0) < 5000:
            continue
        if not item.get("video"):
            continue
        if fallback is None:
            fallback = item
        item_status, item_payload = api(f"/api/videos/{int(item['id'])}/danmaku?after_id=0")
        if item_status == 200 and not item_payload.get("items"):
            return item
    if fallback is not None:
        return fallback
    raise RuntimeError("没有可用的 published 视频（需 duration_ms>=5000）")


def api_checks(video, token):
    vid = int(video["id"])
    duration = int(video.get("duration_ms") or 0)

    # 基线：记录当前最大 id，后续用 after_id 增量校验只拿到本次新增。
    status, payload = api(f"/api/videos/{vid}/danmaku?after_id=0&limit=200")
    check("GET 弹幕列表 200", status == 200, f"status={status}")
    before_max = max([int(it.get("id") or 0) for it in payload.get("items", [])] or [0])

    stamp = str(int(time.time()))
    first = f"验收弹幕A{stamp}"
    second = f"验收弹幕B{stamp}"
    status1, payload1 = api(f"/api/videos/{vid}/danmaku", "POST",
                            {"content": first, "time_ms": 1000}, token)
    check("POST 第一条 201", status1 == 201, f"status={status1}")
    item1 = payload1.get("item") or {}
    check("POST 第一条字段完整",
          all(k in item1 for k in ("id", "user", "content", "time_ms", "color", "created_at")),
          str(sorted(item1.keys())))
    check("POST 第一条 time_ms=1000", int(item1.get("time_ms") or -1) == 1000)
    check("POST 第一条默认 color=#ffffff", item1.get("color") == "#ffffff")

    status2, payload2 = api(f"/api/videos/{vid}/danmaku", "POST",
                            {"content": second, "time_ms": 2000, "color": "#ffcc00"}, token)
    check("POST 第二条 201", status2 == 201, f"status={status2}")
    item2 = payload2.get("item") or {}
    check("POST 第二条 color 回显", item2.get("color") == "#ffcc00")

    status3, payload3 = api(
        f"/api/videos/{vid}/danmaku?after_id={before_max}&limit=200")
    got = payload3.get("items", [])
    ids = [int(it.get("id") or 0) for it in got]
    check("增量 GET 只含新增 2 条", status3 == 200 and len(got) == 2,
          f"status={status3} count={len(got)}")
    check("增量 GET 按 id 升序", ids == sorted(ids) and len(ids) == 2, str(ids))
    check("增量 GET 内容匹配", [it.get("content") for it in got] == [first, second])
    check("增量 GET time_ms 匹配",
          [int(it.get("time_ms") or 0) for it in got] == [1000, 2000])
    check("增量 GET user 非空", all(it.get("user") for it in got))

    status4, _ = api(f"/api/videos/{vid}/danmaku", "POST",
                     {"content": "未登录弹幕", "time_ms": 1000})
    check("未登录 POST 401", status4 == 401, f"status={status4}")

    status5, payload5 = api(f"/api/videos/{vid}/danmaku", "POST",
                            {"content": "包含赌博字样", "time_ms": 1000}, token)
    check("敏感词 422", status5 == 422 and payload5.get("error") == "sensitive_word",
          f"status={status5}")

    status6, _ = api(f"/api/videos/{vid}/danmaku", "POST",
                     {"content": "长" * 51, "time_ms": 1000}, token)
    check("超长 51 字 400", status6 == 400, f"status={status6}")

    status7, _ = api(f"/api/videos/{vid}/danmaku", "POST",
                     {"content": "颜色测试", "time_ms": 1000, "color": "red"}, token)
    check("非法 color 400", status7 == 400, f"status={status7}")

    status8, _ = api(f"/api/videos/{vid}/danmaku", "POST",
                     {"content": "时间越界", "time_ms": duration + 60000}, token)
    check("time_ms 超过时长 400", status8 == 400, f"status={status8}")

    return vid, first


def on_pageerror(error):
    js_errors.append(str(error))
    print(f"JS-ERROR {error}")


async def browser_checks(video_id, first_content, content_for_local):
    async with async_playwright() as playwright:
        browser = await playwright.chromium.launch(
            headless=True,
            args=["--autoplay-policy=no-user-gesture-required", "--mute-audio"],
        )
        context = await browser.new_context(viewport={"width": 1280, "height": 900})
        page = await context.new_page()
        page.on("pageerror", on_pageerror)
        try:
            await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
            await page.wait_for_selector("#authAccount", timeout=15000)
            await page.fill("#authAccount", "user01")
            await page.fill("#authPassword", PASSWORD)
            await page.click("#authForm button[type=submit]")
            await page.wait_for_function(
                "() => Boolean(sessionStorage.getItem('douyin_token'))", timeout=15000)
            check("页面登录成功（sessionStorage token）", True)

            await page.goto(BASE + f"/#/video/{video_id}", wait_until="domcontentloaded")
            await page.wait_for_selector("#danmakuLayer", timeout=15000)
            check("弹幕层 .danmaku-layer 存在",
                  await page.locator("#danmakuLayer.danmaku-layer").count() == 1)
            check("弹幕输入框存在", await page.locator("#danmakuInput").count() == 1)
            check("弹幕开关存在", await page.locator("#danmakuToggle").count() == 1)

            # 等 metadata 就绪后把进度归零再播放：避免历史进度跳过 time_ms=1000 的弹幕。
            await page.wait_for_function(
                "() => { const v = document.querySelector('#player');"
                " return v && v.readyState >= 1; }", timeout=15000)
            await page.evaluate("""() => {
              const v = document.querySelector('#player');
              v.currentTime = 0;
              v.muted = true;
              const played = v.play();
              if (played && played.catch) played.catch(() => {});
            }""")
            started = time.time()
            appeared = True
            try:
                # 等到「本次 POST 的那条」上屏：视频若已有历史弹幕，也不会误判。
                await page.wait_for_function(
                    "(text) => Array.from(document.querySelectorAll('.danmaku-item'))"
                    ".some((el) => el.textContent.includes(text))",
                    arg=first_content, timeout=4000)
            except Exception:
                appeared = False
            elapsed = time.time() - started
            check("播放后 3s 内出现本次弹幕", appeared and elapsed <= 3.0,
                  f"elapsed={elapsed:.2f}s appeared={appeared}")
            if appeared:
                texts = await page.eval_on_selector_all(
                    ".danmaku-item", "els => els.map((el) => el.textContent)")
                check("上屏弹幕包含本次 POST 内容",
                      any(first_content in (text or "") for text in texts),
                      str(texts[:3]))
                top = await page.locator(".danmaku-item").first.evaluate(
                    "el => getComputedStyle(el).top")
                check("弹幕有纵向定位", bool(top) and top != "auto", str(top))

            # 本地发送即时上屏：输入 → 提交 → 不依赖下一次 timeupdate。
            await page.fill("#danmakuInput", content_for_local)
            await page.click("#danmakuForm button[type=submit]")
            local_seen = True
            try:
                await page.wait_for_function(
                    "(text) => Array.from(document.querySelectorAll('.danmaku-item'))"
                    ".some((el) => el.textContent.includes(text))",
                    arg=content_for_local, timeout=4000)
            except Exception:
                local_seen = False
            check("发送成功后本地即时显示", local_seen)
            remain = await page.input_value("#danmakuInput")
            check("发送成功后输入框清空", remain == "", repr(remain))

            # 开关：关 → layer hidden + 文案「关」；再开 → 恢复。
            await page.click("#danmakuToggle")
            off_hidden = await page.evaluate(
                "() => document.querySelector('#danmakuLayer').hidden")
            off_text = await page.text_content("#danmakuToggle")
            check("关闭弹幕后弹幕层隐藏", off_hidden is True, f"hidden={off_hidden}")
            check("关闭后按钮文案为「弹幕 关」", "关" in (off_text or ""), str(off_text))
            await page.click("#danmakuToggle")
            on_hidden = await page.evaluate(
                "() => document.querySelector('#danmakuLayer').hidden")
            check("再次开启后弹幕层恢复", on_hidden is False, f"hidden={on_hidden}")

            check("全程无 pageerror", len(js_errors) == 0, "; ".join(js_errors[:2]))
        finally:
            await browser.close()


async def main():
    status, payload = api("/api/auth/login", "POST",
                          {"account": "user01", "password": PASSWORD})
    if status != 200 or not payload.get("token"):
        print(f"登录失败 status={status} payload={payload}")
        return 1
    token = payload["token"]
    check("API 登录 user01", True)

    video = pick_video()
    print(f"使用视频 id={video['id']} duration_ms={video['duration_ms']}")
    vid, first = api_checks(video, token)
    await browser_checks(vid, first, "本地即时弹幕" + str(int(time.time())))
    return 0


if __name__ == "__main__":
    code = 1
    try:
        code = __import__("asyncio").run(main())
    except Exception:
        traceback.print_exc()
        code = 1
    finally:
        total = len(checks)
        failures = sum(1 for _, ok, _ in checks if not ok)
        print(f"checks={total} failures={failures}")
        sys.stdout.flush()
    sys.exit(0 if code == 0 and all(ok for _, ok, _ in checks) else 1)
