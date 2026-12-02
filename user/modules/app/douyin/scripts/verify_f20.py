#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""F20（真实用户 A 报告剩余 3 个前端 P2）headless Playwright 验收。

覆盖：
  A. 进入 #/video/<published id> 后 1.5s 内 video.paused=false；若浏览器 autoplay
     策略拦截，则必须显示「点击播放」入口（不静默），点击后开始播放。
  B. 游客点赞 → 跳 #/login?redirect=<原视频路径>；登录成功后回到原视频路径且详情可见
     （只验「回原页、不丢上下文」，不把回原页冒充“自动点赞”）。
  C. 游客打开分享弹窗即可看到「站内转发」按钮；登录后点击该按钮进入与作者的私信
     路由（#/messages?dm=<author_id>），输入框已预填「分享视频：<标题> <链接>」。
  D. 全程无页面 JS 异常（pageerror / console error）。

隔离：端口 30103、DB 副本 /var/tmp/douyin-f20（sqlite3 backup，含 WAL）、
二进制副本 douyin-f20（改名避免与并行服务混淆）；停止只认 pid 文件 +
/proc/<pid>/cmdline 中的 douyin-f20 与 config.ini 路径，禁止 pkill。
可用 F20_PORT / F20_BASE / F20_BIN / F20_WORK 覆盖。

用法：cd user/modules/app/douyin && python3 scripts/verify_f20.py
输出：checks=N failures=0；退出码 0（全过）/ 1（有失败）。
"""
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
from urllib.parse import parse_qs, urljoin

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
WORK = Path(os.environ.get("F20_WORK", "/var/tmp/douyin-f20"))
PORT = int(os.environ.get("F20_PORT", "30103"))
EXTERNAL_BASE = os.environ.get("F20_BASE", "").rstrip("/")
BASE = EXTERNAL_BASE or f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
REPO = ROOT.parents[3]
PASSWORD = "Passw0rd!"

CHECKS = 0
FAILURES = []
JS_ERRORS = []


def check(label, ok, detail=""):
    global CHECKS
    CHECKS += 1
    print(("PASS " if ok else "FAIL ") + label + (f" | {detail}" if detail else ""))
    if not ok:
        FAILURES.append(label)


def health():
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=2) as resp:
            return resp.status == 200
    except Exception:
        return False


def port_free():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(0.5)
        return sock.connect_ex(("127.0.0.1", PORT)) != 0


def stop_previous():
    """只停本脚本上一次留下的 douyin-f20（cmdline + config 路径双重校验）。"""
    pid_file = WORK / "server.pid"
    if not pid_file.exists():
        return
    try:
        pid = int(pid_file.read_text().strip())
    except ValueError:
        pid_file.unlink(missing_ok=True)
        return
    cmdline = Path(f"/proc/{pid}/cmdline")
    if not cmdline.exists():
        pid_file.unlink(missing_ok=True)
        return
    raw = cmdline.read_bytes()
    expected_config = str(WORK / "config.ini").encode()
    if b"douyin-f20" in raw and expected_config in raw:
        with contextlib.suppress(ProcessLookupError):
            os.kill(pid, signal.SIGTERM)
        for _ in range(30):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
    else:
        print(f"WARN pid {pid} 的 cmdline 不是 douyin-f20 + {WORK / 'config.ini'}，跳过不杀")
    pid_file.unlink(missing_ok=True)


def pick_binary():
    override = os.environ.get("F20_BIN", "")
    if override:
        return Path(override)
    for name in ("f20", "f14"):
        candidate = REPO / f".build-{name}-douyin/user/modules/app/douyin/douyin"
        if candidate.exists():
            return candidate
    return REPO / ".build-douyin/user/modules/app/douyin/douyin"


def copy_db():
    """sqlite3 backup：连同 WAL 里已提交的事务一起拍快照。"""
    dest = WORK / "douyin.db"
    for suffix in ("", "-wal", "-shm"):
        Path(str(dest) + suffix).unlink(missing_ok=True)
    source = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True)
    target = sqlite3.connect(dest)
    try:
        source.backup(target)
    finally:
        target.close()
        source.close()


def prepare():
    WORK.mkdir(parents=True, exist_ok=True)
    copy_db()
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
    binary = WORK / "douyin-f20"
    shutil.copy2(pick_binary(), binary)
    binary.chmod(0o755)
    return binary


def start_service():
    binary = prepare()
    log = (WORK / "server.log").open("wb")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(WORK / "config.ini")],
        cwd=str(ROOT), stdout=log, stderr=subprocess.STDOUT, start_new_session=True,
    )
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(100):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-f20 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-f20 25s 内未就绪，见 {WORK / 'server.log'}")


def stop_service(proc):
    if proc is None:
        return
    with contextlib.suppress(ProcessLookupError):
        os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
    try:
        proc.wait(timeout=6)
    except subprocess.TimeoutExpired:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
    (WORK / "server.pid").unlink(missing_ok=True)


def fetch_json(path):
    with urllib.request.urlopen(BASE + path, timeout=10) as resp:
        return json.loads(resp.read().decode("utf-8"))


def video_reachable(item):
    path = str(item.get("video") or "")
    if not path:
        return False
    try:
        with urllib.request.urlopen(urljoin(BASE + "/", path.lstrip("/")), timeout=8) as resp:
            return resp.status == 200
    except Exception:
        return False


def pick_playable(items):
    for item in items:
        if video_reachable(item):
            return item
    return items[0] if items else None


async def user_id(page):
    return await page.evaluate(
        """async () => {
            const token = localStorage.getItem('douyin_token') || '';
            const resp = await fetch('/api/auth/me', {
                headers: token ? { Authorization: 'Bearer ' + token } : {},
            });
            if (!resp.ok) return 0;
            const data = await resp.json();
            return Number(data.id || 0);
        }"""
    )


async def pick_forward_target(page, items, uid):
    """选一个作者非当前用户、且私信会话可读的视频，避免拉黑/用户不存在干扰。"""
    for item in items:
        author = int(item.get("author_id") or 0)
        if author <= 0 or author == uid:
            continue
        status = await page.evaluate(
            """async (author) => {
                const token = localStorage.getItem('douyin_token') || '';
                const resp = await fetch('/api/messages/' + author + '?limit=1', {
                    headers: { Authorization: 'Bearer ' + token },
                });
                return resp.status;
            }""",
            author,
        )
        if status == 200:
            return item
    return None


async def check_a(page, item):
    vid = int(item["id"])
    await page.goto(f"{BASE}/#/video/{vid}", wait_until="domcontentloaded")
    await page.wait_for_selector("#player", timeout=20000)
    await page.wait_for_timeout(1500)
    state = await page.evaluate(
        """() => {
            const video = document.querySelector('#player');
            const hint = document.querySelector('#autoplayHint');
            return {
                paused: Boolean(video && video.paused),
                currentTime: Number(video && video.currentTime || 0),
                hintVisible: Boolean(hint && !hint.hidden),
                hintText: hint ? hint.textContent.trim() : '',
            };
        }"""
    )
    if not state["paused"]:
        check("A1 进入详情页 1.5s 内自动播放（paused=false）", True,
              f"t={state['currentTime']:.2f}s")
        check("A2 自动播放无需用户额外点击", True, "paused=false")
        return
    check("A1 自动播放被拦截时显示「点击播放」提示（不静默）",
          state["hintVisible"] and "点击播放" in state["hintText"],
          f"visible={state['hintVisible']} text={state['hintText']!r} t={state['currentTime']:.2f}s")
    clicked = False
    try:
        await page.click("#autoplayHint")
        await page.wait_for_function(
            "() => !document.querySelector('#player').paused", timeout=10000)
        clicked = True
    except Exception:
        clicked = False
    check("A2 点击「点击播放」后开始播放", clicked,
          "paused=false" if clicked else "10s 内仍 paused")


async def check_share_guest(page, item):
    """C 前半：用户 A 报告的场景是游客打开分享弹窗——按钮必须直接可见。"""
    vid = int(item["id"])
    await page.goto(f"{BASE}/#/video/{vid}", wait_until="domcontentloaded")
    await page.wait_for_selector("[data-action=share]", timeout=20000)
    await page.wait_for_timeout(500)
    await page.click("[data-action=share]")
    await page.wait_for_selector(".share-sheet", timeout=10000)
    button = page.locator("[data-share=dm]")
    count = await button.count()
    visible = count == 1 and await button.is_visible()
    text = (await button.inner_text()).strip() if count else ""
    check("C1 游客分享弹窗有「站内转发」按钮", visible and "站内转发" in text,
          f"count={count} visible={visible} text={text!r}")
    await page.click("[data-share=cancel]")


async def check_b(page, item):
    vid = int(item["id"])
    original = f"#/video/{vid}"
    await page.goto(f"{BASE}/{original}", wait_until="domcontentloaded")
    await page.wait_for_selector("[data-action=like]", timeout=20000)
    await page.wait_for_timeout(400)
    await page.click("[data-action=like]")
    await page.wait_for_function(
        "() => location.hash.indexOf('#/login') === 0", timeout=10000)
    login_hash = await page.evaluate("location.hash")
    redirect = ""
    if "?" in login_hash:
        redirect = parse_qs(login_hash.split("?", 1)[1]).get("redirect", [""])[0]
    check("B1 游客点赞跳 #/login?redirect=...", "redirect=" in login_hash, login_hash)
    check("B2 redirect 指向原视频路径", redirect == original, f"redirect={redirect!r}")
    await page.fill("#authAccount", "user01")
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    returned = False
    try:
        await page.wait_for_function(
            "(expected) => location.hash === expected", arg=original, timeout=20000)
        returned = True
    except Exception:
        returned = False
    final_hash = await page.evaluate("location.hash")
    check("B3 登录成功回到原视频路径", returned and final_hash == original,
          f"hash={final_hash!r}")
    detail_visible = await page.locator(".detail-title").count() == 1
    check("B4 回到原页后详情标题可见（上下文未丢）", detail_visible,
          f"detail-title={detail_visible}")


async def check_c_forward(page, item):
    vid = int(item["id"])
    author = int(item["author_id"])
    title = str(item.get("title") or "")
    await page.goto(f"{BASE}/#/video/{vid}", wait_until="domcontentloaded")
    await page.wait_for_selector("[data-action=share]", timeout=20000)
    await page.wait_for_timeout(500)
    await page.click("[data-action=share]")
    await page.wait_for_selector(".share-sheet", timeout=10000)
    button = page.locator("[data-share=dm]")
    check("C2 登录后分享弹窗有「站内转发」按钮", await button.count() == 1,
          f"author={author} title={title!r}")
    await button.click()
    try:
        await page.wait_for_function(
            "(author) => location.hash.indexOf('#/messages?dm=' + author) === 0",
            arg=author, timeout=15000)
        routed = True
    except Exception:
        routed = False
    final_hash = await page.evaluate("location.hash")
    check("C3 点击站内转发进入与作者的私信路由", routed,
          f"hash={final_hash!r} author={author}")
    value = ""
    if routed:
        try:
            await page.wait_for_selector("#dmInput", timeout=20000)
            value = await page.input_value("#dmInput")
        except Exception:
            value = ""
    ok = (value.startswith("分享视频：") and title in value
          and f"#/video/{vid}" in value)
    check("C4 私信输入框已预填分享文案", ok, f"value={value!r}")


async def main():
    proc = None
    try:
        if not EXTERNAL_BASE:
            stop_previous()
            if not port_free():
                print(f"FAIL 端口 {PORT} 被占用且不是本脚本的 douyin-f20；"
                      f"请设置 F20_PORT 或先释放端口")
                return 1
            binary = pick_binary()
            if not binary.exists():
                print(f"FAIL 未找到构建产物：{binary}（可用 F20_BIN 指定）")
                return 2
            proc = start_service()
            print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}，"
                  f"binary {WORK / 'douyin-f20'}）")
        elif not health():
            print(f"FAIL 外部服务 {BASE} 不健康，请检查 F20_BASE")
            return 1

        feed = fetch_json("/api/feed?limit=50")
        items = [item for item in (feed.get("items") or [])
                 if int(item.get("id") or 0) > 0]
        if len(items) < 2:
            print(f"FAIL Feed 只返回 {len(items)} 条，无法覆盖详情页/分享场景")
            return 1
        playable = pick_playable(items)
        second = items[1] if items[0]["id"] == playable["id"] else items[0]
        print(f"INFO 视频：A/C1={playable['id']} B={second['id']}")

        async with async_playwright() as pw:
            # 不传 --autoplay-policy：按真实浏览器策略验证「被拦截也不静默」。
            browser = await pw.chromium.launch(headless=True, args=["--no-sandbox"])
            ctx = await browser.new_context(viewport={"width": 1280, "height": 900})
            page = await ctx.new_page()

            def on_pageerror(error):
                JS_ERRORS.append("pageerror: " + str(error))
                print(f"JS-ERROR {error}")

            def on_console(message):
                if message.type != "error":
                    return
                text = message.text
                url = (message.location or {}).get("url", "")
                ignored = ("favicon", "net::ERR_ABORTED")
                if any(part in text for part in ignored):
                    return
                detail = text + (f" @ {url}" if url else "")
                JS_ERRORS.append("console: " + detail)
                print(f"JS-ERROR {detail}")

            page.on("pageerror", on_pageerror)
            page.on("console", on_console)

            await check_a(page, playable)
            await check_share_guest(page, playable)
            await check_b(page, second)

            uid = await user_id(page)
            target = await pick_forward_target(page, items, uid)
            if target is None:
                check("C0 找到可转发的作者（非本人且可读私信）", False,
                      f"uid={uid}")
            else:
                check("C0 找到可转发的作者（非本人且可读私信）", True,
                      f"author={target['author_id']} title={target['title']!r}")
                await check_c_forward(page, target)

            check("D1 无页面 JS 异常", not JS_ERRORS, "; ".join(JS_ERRORS[:3]))
            await browser.close()
    except Exception as error:
        check("X1 验收流程未抛异常", False, f"{type(error).__name__}: {error}")
        raise
    finally:
        if proc is not None:
            stop_service(proc)

    print(f"checks={CHECKS} failures={len(FAILURES)}")
    if FAILURES:
        for name in FAILURES:
            print(f"  - {name}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
