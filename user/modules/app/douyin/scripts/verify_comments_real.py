#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H47 评论区真实化验收（API + 页面黑盒）。

覆盖：
  A. 数据：feed 前 20 个已发布视频，每个一级评论 >=6、回复 >=1、
     无 E2E/R6-B/R7-/fuzz/test 占位与纯数字短内容。
  B. @提及 API：user01 发带 `@<user03昵称>` 的评论 → user03 的
     GET /api/notifications 出现 type=mention（含 actor_id/video_id）。
     说明：任务书写的 `/api/users/me/notifications` 实际是「通知设置」，
     通知列表在 `/api/notifications`（本脚本按真实接口断言）。
  C. 页面：视频评论里 `.mention` 元素 >=1，点击后 hash 变为
     `#/user/<uid>`；评论旁「关注」按钮存在，点击后变「已关注」。

用法：
  BASE=http://127.0.0.1:30198 python3 user/modules/app/douyin/scripts/verify_comments_real.py
  # 生产（30080 重启后）：
  BASE=http://127.0.0.1:30080 python3 .../verify_comments_real.py
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
import argparse
import asyncio
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

PASSWORD = "Passw0rd!"
VIDEO_ID = 249
checks = []
page_errors = []

BAD_CONTENT = re.compile(r"(E2E|R6-B|R7-|fuzz|test)", re.IGNORECASE)
PURE_NUMBER = re.compile(r"^\d{1,4}$")


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


class Api:
    def __init__(self, base):
        self.base = base.rstrip("/")

    def call(self, path, method="GET", body=None, token=""):
        data = None
        headers = {"Accept": "application/json"}
        if body is not None:
            data = json.dumps(body, ensure_ascii=False).encode("utf-8")
            headers["Content-Type"] = "application/json"
        if token:
            headers["Authorization"] = "Bearer " + token
        req = urllib.request.Request(self.base + path, data=data,
                                     headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=15) as resp:
                text = resp.read().decode("utf-8", "replace")
                return resp.status, (json.loads(text) if text else {})
        except urllib.error.HTTPError as err:
            text = err.read().decode("utf-8", "replace")
            try:
                payload = json.loads(text) if text else {}
            except json.JSONDecodeError:
                payload = {"raw": text}
            return err.code, payload


def login(api, username):
    status, payload = 0, {}
    # 登录接口按 IP 限流（429 请求过于频繁，窗口可能是秒级也可能是退避后的
    # 数十秒）；按 detail 里的「N 秒」等待，最多重试 4 次。
    for _ in range(4):
        status, payload = api.call("/api/auth/login", "POST",
                                   {"account": username, "password": PASSWORD})
        if status != 429:
            break
        detail = str(payload.get("detail") or "")
        matched = re.search(r"(\d+)\s*秒", detail)
        wait = int(matched.group(1)) + 1 if matched else 5
        time.sleep(min(wait, 45))
    if status != 200 or not payload.get("token"):
        raise RuntimeError(f"登录 {username} 失败: {status} {payload}")
    return payload["token"], payload["user"]


def top20_videos(api):
    status, payload = api.call("/api/videos?limit=60")
    if status != 200:
        raise RuntimeError(f"GET /api/videos -> {status}")
    videos = [item for item in payload.get("items", [])
              if item.get("status") == "published"]
    return videos[:20]


def api_checks(api):
    videos = top20_videos(api)
    check("前 20 个已发布视频可取到", len(videos) == 20, f"count={len(videos)}")
    for video in videos:
        vid = int(video["id"])
        status, payload = api.call(f"/api/videos/{vid}/comments?limit=100")
        items = payload.get("items", []) if status == 200 else []
        roots = [item for item in items if not int(item.get("parent_id") or 0)]
        replies = [item for item in items if int(item.get("parent_id") or 0)]
        check(f"video {vid} 一级评论 >=6", len(roots) >= 6, f"roots={len(roots)}")
        check(f"video {vid} 回复 >=1", len(replies) >= 1, f"replies={len(replies)}")
        bad = [item for item in items
               if BAD_CONTENT.search(str(item.get("content") or ""))
               or PURE_NUMBER.match(str(item.get("content") or ""))]
        check(f"video {vid} 无占位评论", not bad,
              f"bad={len(bad)}" + (f"：{bad[0].get('content')}" if bad else ""))

    token1, user1 = login(api, "user01")
    token3, user3 = login(api, "user03")
    content = f"@{user3['nickname']} 这个素材能商用吗"
    status, payload = api.call(f"/api/videos/{VIDEO_ID}/comments", "POST",
                               {"content": content}, token1)
    check("发送带 @昵称 的评论", status in (200, 201), f"status={status}")

    status, payload = api.call("/api/notifications?limit=30", token=token3)
    items = payload.get("items", []) if status == 200 else []
    mentions = [item for item in items
                if item.get("type") == "mention"
                and int(item.get("actor_id") or 0) == int(user1["id"])]
    check("被提及者收到 type=mention 通知", bool(mentions),
          f"count={len(mentions)}")
    check("mention 通知带 video_id", any(
        int(item.get("video_id") or 0) == VIDEO_ID for item in mentions),
        f"video_ids={[item.get('video_id') for item in mentions][:3]}")

    # 选一个「非本人且未关注」的评论作者，供页面快捷关注检查。
    status, payload = api.call(f"/api/videos/{VIDEO_ID}/comments?limit=100",
                               token=token1)
    candidates = [item for item in payload.get("items", [])
                  if int(item.get("user_id") or 0) != int(user1["id"])
                  and item.get("following") is False]
    target_uid = int(candidates[0]["user_id"]) if candidates else 15
    return token1, user1, token3, user3, target_uid


async def ui_checks(api, base, token1, user1, target_uid):
    status, user_payload = api.call(f"/api/users/{target_uid}", token=token1)
    following_before = bool(user_payload.get("is_following"))
    if following_before:
        api.call(f"/api/users/{user1['id']}/follow?followee_id={target_uid}",
                 "DELETE", token=token1)

    async with async_playwright() as playwright:
        browser = await playwright.chromium.launch(
            headless=True,
            args=["--autoplay-policy=no-user-gesture-required", "--mute-audio"])
        context = await browser.new_context(viewport={"width": 1280, "height": 900})
        # 直接注入 API 拿到的 token，绕开登录接口的 IP 限流（登录本身不在本
        # 验收范围；bootstrap 会先 restoreAuth 再 render，按钮状态正确）。
        await context.add_init_script(
            "sessionStorage.setItem('douyin_token', %s);" % json.dumps(token1))
        page = await context.new_page()
        page.on("pageerror", lambda error: page_errors.append(str(error)))
        clicked_uid = target_uid
        try:
            await page.goto(base + f"/#/video/{VIDEO_ID}",
                            wait_until="domcontentloaded")
            await page.wait_for_selector("#commentList .comment", timeout=20000)
            await page.wait_for_timeout(600)

            mentions = page.locator("#commentList .mention")
            mention_count = await mentions.count()
            check("评论里 .mention 元素 >=1", mention_count >= 1,
                  f"count={mention_count}")
            if mention_count:
                uid = await mentions.first.get_attribute("data-uid")
                await page.evaluate(
                    "() => { window.__h47hash = [];"
                    " window.addEventListener('hashchange',"
                    " () => window.__h47hash.push(location.hash)); }")
                await mentions.first.click()
                await page.wait_for_timeout(800)
                hashes = await page.evaluate("() => window.__h47hash || []")
                check("点击 mention 后 hash 变 #/user/<id>",
                      any(h.startswith(f"#/user/{uid}") for h in hashes),
                      f"uid={uid} hashes={hashes[:4]}")

            await page.goto(base + f"/#/video/{VIDEO_ID}",
                            wait_until="domcontentloaded")
            await page.wait_for_selector("#commentList .comment", timeout=20000)
            await page.wait_for_timeout(600)
            follow = page.locator(
                f'#commentList .comment-follow[data-id="{target_uid}"]')
            if await follow.count() == 0:
                follow = page.locator("#commentList .comment-follow")
                if await follow.count():
                    clicked_uid = int(await follow.first.get_attribute("data-id"))
                    status, user_payload = api.call(
                        f"/api/users/{clicked_uid}", token=token1)
                    following_before = bool(user_payload.get("is_following"))
            follow_count = await follow.count()
            check("评论旁快捷关注按钮存在", follow_count >= 1,
                  f"count={follow_count}")
            if follow_count:
                await follow.first.click()
                await page.wait_for_function(
                    "() => { const b = document.querySelector("
                    "'#commentList .comment-follow');"
                    " return b && b.textContent.includes('已关注'); }",
                    timeout=10000)
                text = await follow.first.inner_text()
                check("点击后按钮变「已关注」", "已关注" in text, text)
        finally:
            await browser.close()

    # 恢复测试前的关注状态（验收不改变生产数据）。
    if following_before:
        api.call(f"/api/users/{user1['id']}/follow?followee_id={clicked_uid}",
                 "POST", token=token1)
    else:
        api.call(f"/api/users/{user1['id']}/follow?followee_id={clicked_uid}",
                 "DELETE", token=token1)


def main():
    parser = argparse.ArgumentParser(description="H47 评论区真实化验收")
    parser.add_argument("--base", default=os.environ.get(
        "BASE", "http://127.0.0.1:30080"))
    parser.add_argument("--skip-ui", action="store_true")
    args = parser.parse_args()
    base = args.base.rstrip("/")
    api = Api(base)
    token1, user1, _token3, _user3, target_uid = api_checks(api)
    if not args.skip_ui:
        asyncio.run(ui_checks(api, base, token1, user1, target_uid))
    if page_errors:
        check("页面无 pageerror", False, str(page_errors[:2]))
    else:
        check("页面无 pageerror", True)
    failures = [item for item in checks if not item[1]]
    print(f"checks={len(checks)} failures={len(failures)}")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
