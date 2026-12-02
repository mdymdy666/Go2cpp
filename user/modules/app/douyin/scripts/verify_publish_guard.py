# -*- coding: utf-8 -*-
"""F1 发布页校验与失败反馈的 headless 验证（Playwright chromium）。

覆盖：
  A. 标签未选 → 「上传并保存草稿」disabled=true 且 title 含「标签」；无 POST /api/videos。
  A5. 兜底：强行解除 disabled 后点击 → validatePublish 拦住（无 POST，红字 + toast）。
  B. 勾选 1 个标签 → 按钮实时启用。
  C. 上传失败（拦截 500）→ 页内红字 class=notice err + toast data-kind=err。
  D. 真实上传 → POST /api/videos 202 → notice 含「上传成功」，发布到 Feed 启用。
  E. 未上传时「发布到 Feed」disabled=true 且 title 含「上传」。

用法：python3 user/modules/app/douyin/scripts/verify_publish_guard.py [--use-real-db]
前置：无。默认自起隔离服务（端口 30101、DB 副本 /tmp/douyin-test-verify_publish_guard）；
      不写仓库 data/douyin.db；--use-real-db 才连 30080 真库且需二次确认。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import json
import os
import sys
import traceback
import urllib.request

import _test_isolation as iso
from pathlib import Path
from urllib.parse import urlparse

from playwright.async_api import async_playwright
from playwright.async_api import TimeoutError as PlaywrightTimeoutError

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
VIDEO = ROOT / "data" / "media" / "videos" / "v001.mp4"
BASE = os.environ.get("BASE", "")
USE_REAL_DB = "--use-real-db" in sys.argv

checks = []
posts = []
responses = []


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


def on_request(request):
    try:
        path = urlparse(request.url).path
    except Exception:
        return
    if request.method == "POST" and path == "/api/videos":
        posts.append({"url": request.url, "method": request.method})


def on_response(response):
    try:
        path = urlparse(response.url).path
    except Exception:
        return
    if response.request.method == "POST" and path == "/api/videos":
        responses.append({"url": response.url, "status": response.status})


async def probe() -> int:
    try:
        with urllib.request.urlopen(BASE + "/", timeout=3) as response:
            return response.status
    except Exception:
        return 0


async def login(page):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=10000)
    await page.fill("#authAccount", "user01")
    await page.fill("#authPassword", "Passw0rd!")
    await page.click("#authSubmit")
    await page.wait_for_timeout(1200)
    return await page.evaluate("location.hash")


async def run() -> int:
    global BASE
    service = iso.use_service("verify_publish_guard", 30101, USE_REAL_DB)
    if not BASE:
        BASE = service.base.rstrip("/")
    print(f"INFO 测试服务 {BASE}（DB {service.work / 'douyin.db'}）")
    try:
        return await _run_checks()
    finally:
        service.stop()


async def _run_checks() -> int:
    status = await probe()
    if status != 200:
        print(f"FAIL 服务未就绪（{BASE}/ -> {status}）")
        return 2
    if not VIDEO.exists():
        print(f"FAIL 测试视频不存在：{VIDEO}")
        return 2

    async with async_playwright() as p:
        browser = await p.chromium.launch(headless=True, args=["--no-sandbox"])
        context = await browser.new_context(viewport={"width": 1280, "height": 900})
        page = await context.new_page()
        page.on("request", on_request)
        page.on("response", on_response)

        try:
            hash_after_login = await login(page)
            check("登录 user01", "#/feed" in hash_after_login, hash_after_login)

            await page.goto(BASE + "/#/publish", wait_until="domcontentloaded")
            await page.wait_for_selector("#publishSubmit", state="attached", timeout=15000)
            await page.wait_for_selector("#tagPicker input[type=checkbox]", state="attached", timeout=15000)

            # ---- A. 选文件 + 填标题，但不选标签 ----
            await page.set_input_files("#fileInput", str(VIDEO))
            await page.fill("#titleInput", "F1 守卫验证 " + str(os.getpid()))
            await page.wait_for_timeout(900)

            submit = page.locator("#publishSubmit")
            disabled = await submit.is_disabled()
            title = (await submit.get_attribute("title")) or ""
            check("A1 未选标签时上传按钮 disabled", disabled, f"disabled={disabled}")
            check("A2 上传按钮 title 说明缺少标签", "标签" in title, f"title={title!r}")

            label_text = await page.evaluate(
                """() => {
                  const picker = document.querySelector('#tagPicker');
                  const label = picker && picker.closest('.field') && picker.closest('.field').querySelector('label');
                  return label ? label.textContent.replace(/\\s+/g, ' ').trim() : '';
                }"""
            )
            check("A3 标签区标题含「至少 1 个」「最多 5 个」",
                  "至少" in label_text and "最多" in label_text, f"label={label_text!r}")

            feed_disabled = await page.locator("#publishToFeed").is_disabled()
            feed_title = (await page.locator("#publishToFeed").get_attribute("title")) or ""
            check("A4 未上传时发布到 Feed disabled", feed_disabled, f"disabled={feed_disabled}")
            check("A5 发布到 Feed title 提示先上传", "上传" in feed_title, f"title={feed_title!r}")

            posts.clear()
            await page.wait_for_timeout(700)
            check("A6 未选标签点击前后无 POST /api/videos", len(posts) == 0,
                  f"posts={len(posts)}")

            # A7 兜底：即使有人强行解除 disabled，validatePublish 仍必须拦住且给反馈
            await page.evaluate("document.querySelector('#publishSubmit').disabled = false")
            posts.clear()
            await page.locator("#publishSubmit").click()
            await page.wait_for_timeout(700)
            notice_class = (await page.locator("#publishNotice").get_attribute("class")) or ""
            notice_text = await page.locator("#publishNotice").inner_text()
            toast_text = await page.locator("#toast").inner_text()
            toast_kind = (await page.locator("#toast").get_attribute("data-kind")) or ""
            check("A7 强行点击仍被校验拦截（无 POST）", len(posts) == 0, f"posts={len(posts)}")
            check("A8 拦截反馈：页内红字 + toast",
                  "err" in notice_class and "至少选择 1 个标签" in notice_text and "至少选择 1 个标签" in toast_text,
                  f"class={notice_class!r} notice={notice_text[:40]!r} toast={toast_text[:40]!r} kind={toast_kind}")

            # ---- B. 勾选 1 个标签 → 按钮实时启用 ----
            await page.locator("#tagPicker input[type=checkbox]").first.check()
            await page.wait_for_timeout(350)
            submit2 = page.locator("#publishSubmit")
            check("B1 勾选 1 个标签后上传按钮启用",
                  not await submit2.is_disabled(), f"disabled={await submit2.is_disabled()}")
            check("B2 启用后 title 清空",
                  not ((await submit2.get_attribute("title")) or ""),
                  f"title={(await submit2.get_attribute('title'))!r}")

            # ---- C. 上传失败路径：拦截 POST 返回 500 ----
            async def fail_upload(route):
                await route.fulfill(
                    status=500,
                    content_type="application/json",
                    body=json.dumps({"detail": "模拟转码失败"}),
                )

            await page.route("**/api/videos", fail_upload)
            try:
                await page.locator("#publishSubmit").click()
                await page.wait_for_timeout(1500)
                fail_notice_class = (await page.locator("#publishNotice").get_attribute("class")) or ""
                fail_notice_text = await page.locator("#publishNotice").inner_text()
                fail_toast_kind = (await page.locator("#toast").get_attribute("data-kind")) or ""
                fail_toast_text = await page.locator("#toast").inner_text()
                check("C1 上传失败 → 页内 notice 变红字",
                      "err" in fail_notice_class and "上传失败" in fail_notice_text,
                      f"class={fail_notice_class!r} text={fail_notice_text[:60]!r}")
                check("C2 上传失败 → toast 错误提示",
                      fail_toast_kind == "err" and "上传失败" in fail_toast_text,
                      f"kind={fail_toast_kind} text={fail_toast_text[:60]!r}")
            finally:
                await page.unroute("**/api/videos", fail_upload)

            # ---- D. 真实上传 → 202 → 上传成功 ----
            posts.clear()
            responses.clear()
            await page.locator("#publishSubmit").click()
            upload_ok = True
            try:
                await page.wait_for_function(
                    "() => { const el = document.querySelector('#publishNotice');"
                    " return !!el && el.textContent.includes('上传成功'); }",
                    timeout=180000,
                )
            except PlaywrightTimeoutError:
                upload_ok = False
            notice_after = await page.locator("#publishNotice").inner_text()
            statuses = [item["status"] for item in responses]
            check("D1 真实上传发出 POST /api/videos", len(posts) == 1, f"posts={len(posts)}")
            check("D2 上传响应 202", 202 in statuses, f"statuses={statuses}")
            check("D3 notice 含「上传成功」", upload_ok and "上传成功" in notice_after,
                  f"notice={notice_after[:80]!r}")
            feed_enabled = not await page.locator("#publishToFeed").is_disabled()
            check("D4 上传成功后发布到 Feed 启用", feed_enabled, f"disabled={not feed_enabled}")
        finally:
            await context.close()
            await browser.close()

    failures = sum(1 for _, ok, _ in checks if not ok)
    print(f"checks={len(checks)} failures={failures}")
    return 0 if failures == 0 else 1


def main() -> int:
    try:
        return asyncio.run(run())
    except Exception:
        traceback.print_exc()
        failures = sum(1 for _, ok, _ in checks if not ok)
        print(f"checks={len(checks)} failures={failures}")
        return 1


if __name__ == "__main__":
    sys.exit(main())
