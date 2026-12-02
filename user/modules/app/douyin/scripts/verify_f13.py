# -*- coding: utf-8 -*-
"""F13（第十一轮 P3-1）headless Playwright 验收：举报校验提示的 toast 生命周期。

背景：举报弹窗未选原因点提交时，提示「请选择举报原因」在 2.8s 后只是 opacity=0，
节点仍占 129×39、role=status 文本常驻，读屏与 Playwright 文本定位仍判定「可见」；
黑盒报告据此记为「3.6s 仍可见」。修复让 toast 淡出后 visibility:hidden 并清空文本。

覆盖：
  A. 打开举报弹窗 → 不选原因提交 → 「请选择举报原因」toast 出现，弹窗不关闭。
  B. 出现后 3.5s → 提示已消失：文本清空、visibility!=visible、文本定位不可见。
  C. 选原因提交 → 成功 toast「举报已受理，回执」出现，3.5s 后同样消失（回归）。
  D. 全程无页面 JS 异常（pageerror + console error）。

用法：python3 scripts/verify_f13.py
前置：无。脚本自起隔离服务：端口 30099、DB 副本 /var/tmp/douyin-f13/douyin.db、
      二进制副本 /var/tmp/douyin-f13/douyin-f13（改名避免被并行的 douyin 误杀；
      /tmp 会被并行 agent 清理，故放 /var/tmp）。
      停止时只认 pid 文件 + /proc/<pid>/cmdline 里的 douyin-f13 与 config.ini 路径，
      禁止 pkill。可用 F13_PORT / F13_BASE 覆盖。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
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

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
WORK = Path(os.environ.get("F13_WORK", "/var/tmp/douyin-f13"))
PORT = int(os.environ.get("F13_PORT", "30099"))
EXTERNAL_BASE = os.environ.get("F13_BASE", "").rstrip("/")
BASE = EXTERNAL_BASE or f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin"
PASSWORD = "Passw0rd!"
PROMPT = "请选择举报原因"
RECEIPT_PREFIX = "举报已受理"

checks = []
js_errors = []


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


def pick_published_video(db_path: Path) -> int:
    """动态选一个已发布且媒体文件存在的作品。

    F19：F15 数据清理会把旧脚本硬编码的作品（#100/#103）置为 deleted，
    详情页会拿不到 #player / 首用例直接超时；这里按 DB 现状选数据，
    并要求 media 文件真实存在（播放类用例不再依赖固定 id）。
    """
    con = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True, timeout=10)
    try:
        rows = con.execute(
            "SELECT id, video_path FROM videos WHERE status = 'published' "
            "AND IFNULL(video_path, '') <> '' ORDER BY id").fetchall()
    finally:
        con.close()
    for video_id, rel in rows:
        if (ROOT / "data" / rel).is_file():
            return int(video_id)
    raise RuntimeError(f"副本库 {db_path} 没有可用的 published 视频（媒体文件缺失）")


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
    """只停上一次本脚本留下的 douyin-f13；按 cmdline 中的改名二进制 + config 路径双重校验。"""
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
    if b"douyin-f13" in raw and expected_config in raw:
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
        print(f"WARN pid {pid} 的 cmdline 不是 douyin-f13 + {WORK / 'config.ini'}，跳过不杀")
    pid_file.unlink(missing_ok=True)


def prepare():
    WORK.mkdir(parents=True, exist_ok=True)
    shutil.copy2(DB_SRC, WORK / "douyin.db")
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
    binary = WORK / "douyin-f13"
    shutil.copy2(BIN_SRC, binary)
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
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-f13 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-f13 15s 内未就绪，见 {WORK / 'server.log'}")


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


async def login(page):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=20000)
    await page.fill("#authAccount", "user01")
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function("() => location.hash.indexOf('/feed') >= 0", timeout=20000)
    await page.wait_for_timeout(500)


async def wait_toast(page, text, timeout=6000):
    try:
        await page.wait_for_function(
            "(text) => { const el = document.querySelector('#toast');"
            " return !!el && el.classList.contains('show') && el.textContent.includes(text); }",
            arg=text, timeout=timeout,
        )
        return True
    except Exception:
        return False


async def toast_snapshot(page):
    return await page.evaluate(
        "() => { const el = document.querySelector('#toast');"
        " if (!el) return {exists: false};"
        " const cs = getComputedStyle(el); const r = el.getBoundingClientRect();"
        " return {exists: true, text: el.textContent || '',"
        " show: el.classList.contains('show'), opacity: cs.opacity,"
        " visibility: cs.visibility,"
        " box: [Math.round(r.width), Math.round(r.height)]}; }"
    )


async def sleep_until(page, deadline):
    remaining = deadline - time.monotonic()
    if remaining > 0:
        await page.wait_for_timeout(int(remaining * 1000))


async def assert_gone(page, label):
    """3.5s 后应真正消失：文本清空 + visibility 隐藏 + 文本定位不可见（黑盒口径）。"""
    snap = await toast_snapshot(page)
    text_visible = await page.get_by_text(label, exact=False).is_visible()
    detail = json.dumps(snap, ensure_ascii=False) + f" text_locator_visible={text_visible}"
    check(f"{label} 提示 3.5s 后文本已清空", snap["exists"] and not snap["text"].strip(), detail)
    check(f"{label} 提示 3.5s 后 visibility 隐藏",
          snap["exists"] and snap["visibility"] != "visible", detail)
    check(f"{label} 提示 3.5s 后黑盒文本定位不可见", not text_visible, detail)


async def run_checks(page, video_id):
    # ---------- A 未选原因提交 ----------
    await page.goto(f"{BASE}/#/video/{video_id}", wait_until="domcontentloaded")
    await page.wait_for_selector("[data-action=report]", timeout=20000)
    await page.wait_for_timeout(400)
    await page.click("[data-action=report]")
    await page.wait_for_selector("#reportForm", timeout=10000)
    await page.click("#reportForm button[type=submit]")
    shown = await wait_toast(page, PROMPT)
    t_prompt = time.monotonic()
    snap = await toast_snapshot(page)
    check("A1 未选原因提交出现「请选择举报原因」",
          shown and snap["show"] and PROMPT in snap["text"],
          json.dumps(snap, ensure_ascii=False))
    check("A2 未选原因时举报弹窗不关闭",
          await page.locator("#reportModal").count() == 1)

    # ---------- B 提示自动消失（3.5s 后）----------
    await sleep_until(page, t_prompt + 3.5)
    await assert_gone(page, PROMPT)
    check("B4 提示消失后弹窗仍在（用户可继续选择）",
          await page.locator("#reportModal").count() == 1)

    # ---------- C 成功 toast 回归 ----------
    await page.locator("#reportForm input[name=reason][value=spam]").check()
    await page.click("#reportForm button[type=submit]")
    shown = await wait_toast(page, RECEIPT_PREFIX)
    t_ok = time.monotonic()
    snap = await toast_snapshot(page)
    check("C1 选原因提交出现成功回执 toast",
          shown and snap["show"] and "回执" in snap["text"],
          json.dumps(snap, ensure_ascii=False))
    check("C2 成功提交后弹窗关闭", await page.locator("#reportModal").count() == 0)
    await sleep_until(page, t_ok + 3.5)
    await assert_gone(page, RECEIPT_PREFIX)


async def main():
    proc = None
    try:
        if not EXTERNAL_BASE:
            stop_previous()
            if not port_free():
                print(f"FAIL 端口 {PORT} 被占用且不是本脚本的 douyin-f13；请设置 F13_PORT 或先释放端口")
                return 1
            proc = start_service()
            print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}）")
        elif not health():
            print(f"FAIL 外部服务 {BASE} 不健康，请检查 F13_BASE")
            return 1

        db_path = Path(os.environ.get("F13_DB", str(WORK / "douyin.db")))
        video_id = pick_published_video(db_path)
        print(f"INFO 动态选中 published 作品 #{video_id}（DB {db_path}）")

        async with async_playwright() as pw:
            browser = await pw.chromium.launch(headless=True, args=["--no-sandbox"])
            ctx = await browser.new_context(viewport={"width": 1280, "height": 860})
            page = await ctx.new_page()

            def on_pageerror(error):
                js_errors.append("pageerror: " + str(error))
                print(f"JS-ERROR {error}")

            def on_console(message):
                text = message.text
                ignored = ("favicon", "/media/", "net::ERR_ABORTED", "Failed to load resource")
                if message.type == "error" and not any(part in text for part in ignored):
                    js_errors.append("console: " + text)

            page.on("pageerror", on_pageerror)
            page.on("console", on_console)

            await login(page)
            await run_checks(page, video_id)
            check("D1 无页面 JS 异常", not js_errors, "; ".join(js_errors[:3]))
            await browser.close()
    except Exception as error:  # 启动/浏览器异常也要给出明确失败
        check("X1 验收流程未抛异常", False, f"{type(error).__name__}: {error}")
        raise
    finally:
        if proc is not None:
            stop_service(proc)

    failed = [name for name, ok, _ in checks if not ok]
    print(f"checks={len(checks)} failures={len(failed)}")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
