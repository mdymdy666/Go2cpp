#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""U7（第七轮 P2/P3）headless Playwright 验收。

覆盖：
  A. user01 在 user02 的作品下评论 → user02 消息页点「评论了你的视频」→ 跳 #/video/<id>；
  B. 审核通知（构造 type=review、带 video_id）点击 → 跳 #/video/<id>；
     无 video_id 的历史通知点击 → 必须有「该通知没有可跳转的内容」toast（不静默）；
  C. 直播间发 1 条弹幕 → 列表只渲染 1 条（button.live-msg-report 计数=1，等 3s 跨过轮询）；
  D. 发弹幕后 header「弹幕 N」5s 内 +1；
  E. 详情页播放 3.5s → 「N播放」本地 +1（不刷新页面）；
  F. 全程无页面 JS 异常（pageerror + 控制台 JS 错误）。

用法：python3 scripts/verify_u7_fix.py
前置：无。脚本自起隔离服务：端口 30091、DB 副本 /var/tmp/douyin-f8/douyin.db、
      二进制副本 /var/tmp/douyin-f8/douyin-f8（改名，避免并行任务按进程名误杀；
      /tmp 会被并行 agent 清理，故放 /var/tmp）。
      停止服务只按 /var/tmp/douyin-f8/server.pid + /proc/<pid>/cmdline 校验，
      不使用 pkill -x douyin。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
from __future__ import annotations

import asyncio
import contextlib
import json
import os
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
WORK = Path(os.environ.get("F8_WORK", "/var/tmp/douyin-f8"))
PORT = int(os.environ.get("F8_PORT", "30091"))
EXTERNAL_BASE = os.environ.get("F8_BASE", "").rstrip("/")
BASE = EXTERNAL_BASE or f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin"
PASSWORD = "Passw0rd!"

checks: list[tuple[str, bool, str]] = []
js_errors: list[str] = []


def check(name: str, ok: bool, detail: str = "") -> None:
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


# ---------------------------------------------------------------- 服务生命周期


def health() -> bool:
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=2) as resp:
            return resp.status == 200
    except Exception:
        return False


def port_free() -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(0.5)
        return sock.connect_ex(("127.0.0.1", PORT)) != 0


def stop_previous() -> None:
    """只停自己启动的改名副本：pid 文件 + cmdline 校验，绝不按进程名扫杀。"""
    pid_file = WORK / "server.pid"
    if not pid_file.exists():
        return
    try:
        pid = int(pid_file.read_text().strip())
    except ValueError:
        pid_file.unlink(missing_ok=True)
        return
    cmdline = Path(f"/proc/{pid}/cmdline")
    if cmdline.exists() and b"douyin-f8" in cmdline.read_bytes():
        with contextlib.suppress(ProcessLookupError):
            os.kill(pid, signal.SIGTERM)
        for _ in range(30):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
    pid_file.unlink(missing_ok=True)


def seed_notifications(db_path: Path) -> dict:
    """在副本库构造 B 用例所需通知：一条带 video_id 的 review（审核），
    一条无 video_id 的 system（验证「无目标也要 toast」）。"""
    conn = sqlite3.connect(db_path)
    try:
        candidates = conn.execute(
            "SELECT id, video_path FROM videos WHERE author_id = 2"
            " AND status = 'published' ORDER BY id DESC").fetchall()
        # F19：不硬编码作品 id（F15 清理会把它置 deleted），动态取一个
        # published 且媒体文件存在的作品；A/B 段跳转与 E 段播放共用该 id。
        picked = next(((int(cid), rel) for cid, rel in candidates
                       if (ROOT / "data" / (rel or "")).is_file()), None)
        if picked is None:
            raise RuntimeError("副本库没有 user02 的可播放已发布作品，无法构造审核通知")
        video_id = picked[0]
        now = int(time.time())
        review = conn.execute(
            "INSERT INTO notifications(user_id, type, actor_id, video_id, content,"
            " is_read, created_at) VALUES(2, 'review', NULL, ?,"
            " '你的视频已通过审核并发布', 0, ?)", (video_id, now + 2))
        system = conn.execute(
            "INSERT INTO notifications(user_id, type, actor_id, video_id, content,"
            " is_read, created_at) VALUES(2, 'system', NULL, NULL,"
            " '系统通知：这是一条没有可跳转内容的历史通知', 0, ?)", (now + 3,))
        conn.commit()
        return {"video_id": video_id, "review_id": int(review.lastrowid),
                "system_id": int(system.lastrowid)}
    finally:
        conn.close()


def prepare() -> tuple[Path, dict]:
    WORK.mkdir(parents=True, exist_ok=True)
    shutil.copy2(DB_SRC, WORK / "douyin.db")
    seed = seed_notifications(WORK / "douyin.db")
    media = WORK / "media"
    if media.is_symlink() or media.is_file():
        media.unlink()
    elif media.exists():
        shutil.rmtree(media)
    media.symlink_to(MEDIA_SRC)
    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {STATIC_DIR}\n"
        "workers = 8\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-f8"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary, seed


def start_service(binary: Path) -> subprocess.Popen:
    log = (WORK / "server.log").open("wb")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(WORK / "config.ini")],
        cwd=str(ROOT), stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-f8 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-f8 15s 内未就绪，见 {WORK / 'server.log'}")


def stop_service(proc: subprocess.Popen | None) -> None:
    if proc is None:
        return
    with contextlib.suppress(ProcessLookupError):
        os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
    try:
        proc.wait(timeout=8)
    except subprocess.TimeoutExpired:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
    (WORK / "server.pid").unlink(missing_ok=True)


# ---------------------------------------------------------------- 浏览器辅助


def watch_errors(page) -> None:
    page.on("pageerror", lambda exc: js_errors.append(f"pageerror: {exc}"))
    page.on("console", lambda msg: js_errors.append(f"console: {msg.text}")
            if msg.type == "error" and "favicon" not in msg.text
            and "/media/" not in msg.text and "net::ERR_ABORTED" not in msg.text
            else None)


async def login(page, account: str) -> None:
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=20000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function("() => location.hash.indexOf('/feed') >= 0", timeout=20000)
    await page.wait_for_timeout(400)


async def current_hash(page) -> str:
    return await page.evaluate("() => location.hash")


async def toast_text(page) -> str:
    return await page.evaluate(
        "() => { const el = document.querySelector('#toast');"
        " return el ? el.textContent : ''; }")


async def wait_toast(page, text: str, timeout: int = 6000) -> bool:
    try:
        await page.wait_for_function(
            "(text) => { const el = document.querySelector('#toast');"
            " return !!el && el.classList.contains('show')"
            " && el.textContent.includes(text); }",
            arg=text, timeout=timeout)
        return True
    except Exception:
        return False


# ---------------------------------------------------------------- 用例


async def case_a(browser, seed: dict) -> None:
    """A：user01 评论 user02 作品 → user02 点评论通知跳 #/video/<id>。"""
    video_id = seed["video_id"]
    ctx1 = await browser.new_context(viewport={"width": 1280, "height": 900})
    ctx2 = await browser.new_context(viewport={"width": 1280, "height": 900})
    p1 = await ctx1.new_page()
    watch_errors(p1)
    await login(p1, "user01")
    await p1.goto(f"{BASE}/#/video/{video_id}", wait_until="domcontentloaded")
    await p1.wait_for_selector("#commentInput", timeout=20000)
    text = f"U7-A 评论跳转验证 {int(time.time())}"
    await p1.fill("#commentInput", text)
    await p1.click("#commentForm button[type=submit]")
    try:
        await p1.wait_for_function(
            "(text) => document.querySelector('#commentList')"
            " && document.querySelector('#commentList').innerText.includes(text)",
            arg=text, timeout=10000)
        posted = True
    except Exception:
        posted = False
    check("A1 user01 评论提交成功", posted, text)

    p2 = await ctx2.new_page()
    watch_errors(p2)
    await login(p2, "user02")
    await p2.goto(BASE + "/#/messages", wait_until="domcontentloaded")
    await p2.wait_for_selector("#notifList .notif", timeout=20000)
    notif = p2.locator(f'#notifList .notif[data-video-id="{video_id}"]',
                       has_text="评论了你的视频").first
    found = await notif.count() > 0
    check("A2 user02 收到评论通知", found, f"video_id={video_id}")
    if not found:
        await ctx1.close()
        await ctx2.close()
        return
    await notif.click()
    await p2.wait_for_timeout(900)
    got = await current_hash(p2)
    check("A3 评论通知跳 #/video/<id>", got == f"#/video/{video_id}", f"hash={got}")
    await ctx1.close()
    await ctx2.close()


async def case_b(browser, seed: dict) -> None:
    """B：审核通知跳详情；无 video_id 历史通知必须 toast。"""
    video_id = seed["video_id"]
    ctx = await browser.new_context(viewport={"width": 1280, "height": 900})
    page = await ctx.new_page()
    watch_errors(page)
    await login(page, "user02")
    await page.goto(BASE + "/#/messages", wait_until="domcontentloaded")
    await page.wait_for_selector("#notifList .notif", timeout=20000)

    review = page.locator(f'#notifList .notif[data-id="{seed["review_id"]}"]')
    has_review = await review.count() == 1
    check("B0 审核通知存在且带 video_id", has_review,
          f"id={seed['review_id']} video_id={video_id}")
    if has_review:
        await review.click()
        await page.wait_for_timeout(900)
        got = await current_hash(page)
        check("B1 审核通知跳 #/video/<id>", got == f"#/video/{video_id}", f"hash={got}")

    await page.goto(BASE + "/#/messages", wait_until="domcontentloaded")
    await page.wait_for_selector("#notifList .notif", timeout=20000)
    system = page.locator(f'#notifList .notif[data-id="{seed["system_id"]}"]')
    has_system = await system.count() == 1
    check("B2 无目标历史通知存在", has_system, f"id={seed['system_id']}")
    if has_system:
        await system.click()
        toasted = await wait_toast(page, "该通知未关联作品", timeout=6000)
        got = await current_hash(page)
        check("B3 无目标通知有 toast 且不跳转",
              toasted and got == "#/messages", f"hash={got} toast={await toast_text(page)}")
    await ctx.close()


async def case_cd(browser) -> None:
    """C/D：开播 → 发 1 条弹幕 → 只渲染 1 条；header 弹幕数 5s 内 +1。"""
    ctx = await browser.new_context(viewport={"width": 1280, "height": 900})
    page = await ctx.new_page()
    watch_errors(page)
    await login(page, "user01")
    await page.goto(BASE + "/#/live", wait_until="domcontentloaded")
    await page.wait_for_selector('[data-action="live-start"]', timeout=20000)
    title = f"U7 直播验证 {int(time.time())}"
    await page.fill("#liveTitle", title)
    await page.click('[data-action="live-start"]')
    await page.wait_for_function("() => location.hash.indexOf('/live/') >= 0", timeout=15000)
    await page.wait_for_selector("#liveChat", timeout=20000)
    room = (await current_hash(page)).rsplit("/", 1)[-1]
    check("C0 开播进入房间", room.isdigit(), f"hash={await current_hash(page)}")

    before = int(await page.locator("#liveMsgCount").inner_text() or 0)
    content = f"U7-C 弹幕去重 {int(time.time())}"
    await page.fill("#liveInput", content)
    await page.click('[data-action="live-send"]')
    await page.wait_for_timeout(3000)  # 跨过至少一次 2s 轮询，重复渲染会在这里暴露

    texts = await page.locator("#liveChat .live-msg:not(.live-sys)").count()
    reports = await page.locator("#liveChat button.live-msg-report").count()
    check("C1 弹幕只渲染 1 条", texts == 1, f".live-msg={texts}")
    check("C2 举报按钮只 1 个（id 去重生效）", reports == 1, f"report={reports}")
    ok_header = False
    try:
        await page.wait_for_function(
            "(base) => Number((document.querySelector('#liveMsgCount') || {}).textContent || 0)"
            " >= base + 1", arg=before, timeout=5000)
        ok_header = True
    except Exception:
        ok_header = False
    after = await page.locator("#liveMsgCount").inner_text()
    check("D1 发弹幕后 header 弹幕数 5s 内 +1", ok_header, f"{before} -> {after}")
    await ctx.close()


async def case_e(browser, video_id: int) -> None:
    """E：详情页播放 3.5s → 播放数本地 +1，不刷新。"""
    ctx = await browser.new_context(viewport={"width": 1280, "height": 900})
    page = await ctx.new_page()
    watch_errors(page)
    await login(page, "user01")
    await page.goto(f"{BASE}/#/video/{video_id}", wait_until="domcontentloaded")
    await page.wait_for_selector("[data-play-count]", timeout=20000)
    before = int(await page.get_attribute("[data-play-count]", "data-raw") or 0)
    await page.evaluate(
        "() => { const v = document.querySelector('#player'); v.muted = true; v.play(); }")
    try:
        await page.wait_for_function(
            "() => (document.querySelector('#player') || {}).currentTime >= 3.5",
            timeout=30000)
        played = True
    except Exception:
        played = False
    check("E1 视频播放到 3.5s", played)
    bumped = False
    if played:
        try:
            await page.wait_for_function(
                "(base) => Number(document.querySelector('[data-play-count]')"
                ".dataset.raw || 0) >= base + 1", arg=before, timeout=5000)
            bumped = True
        except Exception:
            bumped = False
    after = int(await page.get_attribute("[data-play-count]", "data-raw") or 0)
    check("E2 播放数本地 +1（未刷新）", bumped, f"{before} -> {after}")
    await ctx.close()


async def main() -> int:
    stop_previous()
    if not port_free():
        print(f"FAIL 端口 {PORT} 已被其他进程占用（非本脚本实例），拒绝启动。")
        return 1
    if not BIN_SRC.exists():
        print(f"FAIL 缺少构建产物 {BIN_SRC}")
        return 1
    binary, seed = prepare()
    proc = None
    try:
        proc = start_service(binary)
        async with async_playwright() as pw:
            browser = await pw.chromium.launch(
                headless=True,
                args=["--no-sandbox", "--autoplay-policy=no-user-gesture-required"])
            await case_a(browser, seed)
            await case_b(browser, seed)
            await case_cd(browser)
            await case_e(browser, seed["video_id"])
            await browser.close()
        check("F1 无页面 JS 异常", not js_errors, str(js_errors[:3]))
    finally:
        stop_service(proc)

    failures = [item for item in checks if not item[1]]
    print(f"checks={len(checks)} failures={len(failures)}")
    for name, _, detail in failures:
        print(f"  - {name} {detail}")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
