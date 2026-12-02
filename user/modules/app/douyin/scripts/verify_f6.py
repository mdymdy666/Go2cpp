# -*- coding: utf-8 -*-
"""F6（第六轮剩余 P2/P3）headless Playwright 验收。

覆盖：
  A. 设置页有「青少年模式」开关；勾选即保存 → API enabled=true → feed/详情页顶部出现
     「青少年模式」提示条 → 重进设置仍为开（页面 + API 双向确认）。
  B. 举报弹窗默认无 radio 选中；不选直接提交 → toast「请选择举报原因」且弹窗不关闭。
  C. 选原因提交举报 → toast 出现 → 导航到 feed → toast 已消失（class.show=false / opacity=0）。
  D. 分享弹窗点「系统分享」→ 出现任意非空 toast（支持/不支持两条路径都必须有反馈）。
  E. 全程无页面 JS 异常（pageerror + 控制台 JS 错误）。

用法：python3 scripts/verify_f6.py
前置：无。脚本自起隔离服务：端口 30086、DB 副本 /var/tmp/douyin-f6/douyin.db、
      二进制副本 /var/tmp/douyin-f6/douyin-f6（改名避免被并行的 `pkill -x douyin` 误杀；
      /tmp 会被并行 agent 清理，故放 /var/tmp）。
      不占用 30080，不碰仓库 data/douyin.db。可用 F6_PORT / F6_BASE 覆盖。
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
WORK = Path(os.environ.get("F6_WORK", "/var/tmp/douyin-f6"))
PORT = int(os.environ.get("F6_PORT", "30086"))
EXTERNAL_BASE = os.environ.get("F6_BASE", "").rstrip("/")
BASE = EXTERNAL_BASE or f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin"
PASSWORD = "Passw0rd!"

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


def http_json(path, method="GET", body=None, token=""):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method=method)
    req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(req, timeout=10) as resp:
        return json.loads(resp.read().decode())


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
    pid_file = WORK / "server.pid"
    if not pid_file.exists():
        return
    try:
        pid = int(pid_file.read_text().strip())
    except ValueError:
        pid_file.unlink(missing_ok=True)
        return
    cmdline = Path(f"/proc/{pid}/cmdline")
    # 只杀自己的改名副本，绝不误杀并行的 douyin / douyin-l2。
    if cmdline.exists() and b"douyin-f6" in cmdline.read_bytes():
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
    binary = WORK / "douyin-f6"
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
            raise RuntimeError(f"douyin-f6 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-f6 15s 内未就绪，见 {WORK / 'server.log'}")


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
            # 注意：arg 是整体传入，写成 ([text]) 会解构出首字（"举"），
            # 从而把「请选择举报原因」误判成「举报已受理」。
            "(text) => { const el = document.querySelector('#toast');"
            " return !!el && el.classList.contains('show') && el.textContent.includes(text); }",
            arg=text, timeout=timeout,
        )
        return True
    except Exception:
        return False


async def wait_toast_any(page, timeout=6000):
    try:
        await page.wait_for_function(
            "() => { const el = document.querySelector('#toast');"
            " return !!el && el.classList.contains('show') && el.textContent.trim().length > 0; }",
            timeout=timeout,
        )
        return True
    except Exception:
        return False


async def toast_state(page):
    return await page.evaluate(
        "() => { const el = document.querySelector('#toast');"
        " return el ? {text: el.textContent, show: el.classList.contains('show'),"
        " opacity: getComputedStyle(el).opacity} : null; }"
    )


async def api_via_page(page, path, method="GET", body=None):
    return await page.evaluate(
        """async ({path, method, body}) => {
          const token = localStorage.getItem('douyin_token') || '';
          const resp = await fetch(path, {method, cache: 'no-store',
            headers: {'Authorization': 'Bearer ' + token, 'Content-Type': 'application/json'},
            body: body ? JSON.stringify(body) : undefined});
          let data = null;
          try { data = await resp.json(); } catch (error) { data = null; }
          return {status: resp.status, data};
        }""",
        {"path": path, "method": method, "body": body},
    )


async def run_checks(page, video_id):
    # ---------- A 青少年模式 ----------
    await page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
    await page.wait_for_selector(".page-head", timeout=20000)
    await page.wait_for_timeout(700)
    check("A0 未开启时 feed 无青少年提示条", await page.locator(".teen-banner").count() == 0)

    await page.goto(BASE + "/#/settings", wait_until="domcontentloaded")
    await page.wait_for_selector("#teenEnabled", timeout=20000)
    check("A1 设置页存在青少年模式开关", await page.locator("#teenSection").count() == 1)
    check("A2 初始为关闭", not await page.locator("#teenEnabled").is_checked())

    await page.locator("#teenEnabled").click()
    check("A3 勾选后提示已开启", await wait_toast(page, "青少年模式已开启"))
    state = await api_via_page(page, "/api/users/me/teen-mode")
    check("A4 服务端状态 enabled=true",
          state["status"] == 200 and bool(state["data"] and state["data"].get("enabled")))

    await page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
    await page.wait_for_timeout(900)
    banner = page.locator(".teen-banner")
    banner_text = await banner.inner_text() if await banner.count() else ""
    check("A5 feed 顶部出现青少年模式提示", await banner.count() == 1 and "青少年模式" in banner_text)

    await page.goto(f"{BASE}/#/video/{video_id}", wait_until="domcontentloaded")
    await page.wait_for_selector("#player", timeout=20000)
    await page.wait_for_timeout(500)
    banner2 = page.locator(".teen-banner")
    banner2_text = await banner2.inner_text() if await banner2.count() else ""
    check("A6 详情页顶部出现青少年模式提示", await banner2.count() == 1 and "青少年模式" in banner2_text)

    await page.goto(BASE + "/#/settings", wait_until="domcontentloaded")
    await page.wait_for_selector("#teenEnabled", timeout=20000)
    check("A7 重进设置仍为开", await page.locator("#teenEnabled").is_checked())
    state = await api_via_page(page, "/api/users/me/teen-mode")
    check("A8 再次读取 API 仍为开", bool(state["data"] and state["data"].get("enabled")))

    # ---------- B 举报默认不选中 ----------
    await page.goto(f"{BASE}/#/video/{video_id}", wait_until="domcontentloaded")
    await page.wait_for_selector("[data-action=report]", timeout=20000)
    await page.click("[data-action=report]")
    await page.wait_for_selector("#reportForm", timeout=10000)
    checked = await page.locator("#reportForm input[name=reason]:checked").count()
    check("B1 举报弹窗无默认选中原因", checked == 0, f"checked={checked}")
    await page.click("#reportForm button[type=submit]")
    check("B2 未选原因提交提示「请选择举报原因」", await wait_toast(page, "请选择举报原因"))
    check("B3 未选原因不关闭弹窗", await page.locator("#reportModal").count() == 1)

    # ---------- C 举报 toast 生命周期 ----------
    await page.locator("#reportForm input[name=reason][value=spam]").check()
    await page.click("#reportForm button[type=submit]")
    shown = await wait_toast(page, "举报已受理")
    state = await toast_state(page)
    check("C1 选原因提交后 toast 出现", shown and bool(state and state["show"] and state["text"].strip()))

    await page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
    await page.wait_for_selector(".page-head", timeout=20000)
    await page.wait_for_timeout(700)
    state = await toast_state(page)
    check("C2 导航到 feed 后 toast 消失",
          bool(state) and not state["show"] and state["opacity"] == "0" and not state["text"].strip(),
          f"url={page.url} show={state['show'] if state else None}"
          f" opacity={state['opacity'] if state else None} text={state['text'] if state else None}")

    # ---------- D 系统分享反馈 ----------
    await page.goto(f"{BASE}/#/video/{video_id}", wait_until="domcontentloaded")
    await page.wait_for_selector("[data-action=share]", timeout=20000)
    await page.wait_for_timeout(300)
    pre = await toast_state(page)
    check("D0 导航到详情后无残留 toast",
          bool(pre) and not pre["show"] and not pre["text"].strip(),
          f"show={pre['show'] if pre else None} text={pre['text'] if pre else None}")
    await page.click("[data-action=share]")
    await page.wait_for_selector("[data-share=native]", timeout=10000)
    await page.click("[data-share=native]")
    check("D1 系统分享点击后有 toast 反馈", await wait_toast_any(page),
          (await toast_state(page) or {}).get("text", ""))


async def main():
    proc = None
    try:
        if not EXTERNAL_BASE:
            stop_previous()
            if not port_free():
                print(f"FAIL 端口 {PORT} 被占用且不是本脚本的 douyin-f6；请设置 F6_PORT 或先释放端口")
                return 1
            proc = start_service()
            print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}）")
        elif not health():
            print(f"FAIL 外部服务 {BASE} 不健康，请检查 F6_BASE")
            return 1

        token = http_json("/api/auth/login", "POST",
                          {"account": "user01", "password": PASSWORD})["token"]
        http_json("/api/users/me/teen-mode", "PUT",
                  {"enabled": False, "daily_limit_minutes": 40}, token)

        db_path = Path(os.environ.get("F6_DB", str(WORK / "douyin.db")))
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
            check("E1 无页面 JS 异常", not js_errors, "; ".join(js_errors[:3]))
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
