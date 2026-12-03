#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H3：抖音直播 WHIP 同源代理验收（Playwright headless）。

验证链路：
  https://8.148.80.173:30001/（公网 TLS，SSH 隧道到本机 30081 的 tls_proxy.py）
    → /whip/live/demo/whip 去掉 /whip 前缀 → MediaMTX 127.0.0.1:8889。

页面内容由本脚本自起的 30180（/var/tmp/douyin-h3 副本）提供：Playwright
route 把公网页面的非 /whip 请求转发到 30180，/whip 请求放行到真实公网代理，
因此既不污染常驻 30080，又能验证真实的 TLS 代理路径分流。

覆盖：
  A 公网 https 页面里前端实际采用的 WHIP URL = PUBLIC + /whip/live/demo/whip；
  B 假摄像头开播 → POST 该 URL → 2xx（201）；
  C MediaMTX 新增 [WebRTC] 会话且 path 为 live/demo；
  D 无页面 JS 异常；
  E 本地 30180 与公网 /healthz 均 200。

隔离：
  - 端口 30180；/var/tmp/douyin-h3 副本（sqlite backup + static 副本 + media 软链）；
  - 复用常驻 MediaMTX 1935/8888/8889，不启动、不 kill、不 pkill -x；
  - 二进制改名 douyin-h3，按 pid + cmdline 精确停止；不占用 30080。

用法（cwd = user/modules/app/douyin）：
  python3 scripts/verify_h3.py
输出：checks=N failures=0；退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import contextlib
import json
import os
import re
import shutil
import signal
import socket
import sqlite3
import ssl
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]      # user/modules/app/douyin
REPO = ROOT.parents[3]                          # Go2cpp
WORK = Path(os.environ.get("H3_WORK", "/var/tmp/douyin-h3"))
PORT = int(os.environ.get("H3_PORT", "30180"))
LOCAL_BASE = f"http://127.0.0.1:{PORT}"
PUBLIC = os.environ.get("H3_PUBLIC", "https://8.148.80.173:30001").rstrip("/")
PUBLIC_WHIP = PUBLIC + "/whip/live/demo/whip"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_SRC = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "H3_BIN", str(REPO / ".build-p204/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"
SHOT_DIR = WORK / "shots"
MTX_LOG = Path(os.environ.get("H3_MTX_LOG", "/tmp/mediamtx.log"))

checks = []
failures = []
page_errors = []
whip_responses = []


def check(name, ok, detail=""):
    checks.append(name)
    if ok:
        print(f"CHECK {name} PASS {detail}".rstrip())
    else:
        failures.append(name)
        print(f"CHECK {name} FAIL {detail}".rstrip())
    return ok


def port_open(port, host="127.0.0.1", timeout=0.4):
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def local_api(method, path, token=None, body=None, timeout=10.0, xff="10.73.0.1"):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(LOCAL_BASE + path, method=method, data=data)
    req.add_header("Content-Type", "application/json")
    req.add_header("X-Forwarded-For", xff)
    if token:
        req.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8") or "{}")
    except urllib.error.HTTPError as exc:
        raw = exc.read().decode("utf-8", "replace")
        try:
            return exc.code, json.loads(raw or "{}")
        except json.JSONDecodeError:
            return exc.code, {"error": raw}


def local_health():
    try:
        with urllib.request.urlopen(LOCAL_BASE + "/healthz", timeout=2) as resp:
            return resp.status == 200
    except Exception:
        return False


def public_health():
    ctx = ssl._create_unverified_context()
    try:
        with urllib.request.urlopen(PUBLIC + "/healthz", timeout=4, context=ctx) as resp:
            return resp.status == 200
    except Exception:
        return False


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
    if cmdline.exists() and b"douyin-h3" in cmdline.read_bytes():
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(pid), signal.SIGTERM)
        for _ in range(50):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with contextlib.suppress(ProcessLookupError):
                os.killpg(os.getpgid(pid), signal.SIGKILL)
    pid_file.unlink(missing_ok=True)


def prepare():
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 H3_BIN 覆盖）")
    if not DB_SRC.exists():
        raise RuntimeError(f"找不到 DB {DB_SRC}")
    WORK.mkdir(parents=True, exist_ok=True)
    for child in WORK.iterdir():
        if child.name == "shots":
            continue
        if child.is_symlink() or child.is_file():
            child.unlink(missing_ok=True)
        else:
            shutil.rmtree(child, ignore_errors=True)
    SHOT_DIR.mkdir(parents=True, exist_ok=True)

    # SQLite backup API 读取含 WAL 的一致快照。
    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True)
    dst = sqlite3.connect(WORK / "douyin.db")
    try:
        src.backup(dst)
    finally:
        dst.close()
        src.close()

    media = WORK / "media"
    media.mkdir()
    for name in ("videos", "avatars", "covers", "covers_small", "live"):
        target = MEDIA_SRC / name
        if target.exists():
            (media / name).symlink_to(target, target_is_directory=True)
    (media / "replays").mkdir()

    # static 副本：验收的是复制那一刻的 app.js。
    shutil.copytree(STATIC_SRC, WORK / "static",
                    ignore=shutil.ignore_patterns("screenshots"))

    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {WORK / 'static'}\n"
        "workers = 16\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-h3"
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
    for _ in range(100):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-h3 启动失败，见 {WORK / 'server.log'}")
        if local_health():
            return proc
        time.sleep(0.2)
    raise RuntimeError(f"douyin-h3 20s 内未就绪，见 {WORK / 'server.log'}")


def stop_service(proc):
    if proc is None:
        return
    with contextlib.suppress(ProcessLookupError):
        os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
    try:
        proc.wait(timeout=8)
    except subprocess.TimeoutExpired:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
    with contextlib.suppress(FileNotFoundError):
        (WORK / "server.pid").unlink()


def cleanup_copies():
    for name in ("douyin.db", "douyin.db-wal", "douyin.db-shm",
                 "douyin-h3", "config.ini", "media", "static"):
        path = WORK / name
        with contextlib.suppress(FileNotFoundError, OSError):
            if path.is_symlink() or path.is_file():
                path.unlink()
            elif path.is_dir():
                shutil.rmtree(path)


def login_api(account, xff):
    status, data = local_api("POST", "/api/auth/login",
                             body={"account": account, "password": PASSWORD}, xff=xff)
    if status != 200 or not data.get("token"):
        raise RuntimeError(f"登录 {account} 失败: {status} {data}")
    return data["token"]


def attach(page):
    page.on("pageerror", lambda exc: page_errors.append(str(exc)))


async def route_public(route):
    """公网 URL 的页面/API 转发到 30180；/whip/ 放行到真实 TLS 代理。"""
    parsed = urllib.parse.urlsplit(route.request.url)
    if parsed.path.startswith("/whip/"):
        await route.continue_()
        return
    target = LOCAL_BASE + parsed.path
    if parsed.query:
        target += "?" + parsed.query
    try:
        response = await route.fetch(url=target)
        await route.fulfill(response=response)
    except Exception:
        await route.abort()


async def do_login(page, account):
    await page.goto(PUBLIC + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authForm", timeout=15000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function(
        "() => location.hash.indexOf('#/login') < 0", timeout=20000)


async def start_live(page, title):
    await page.goto(PUBLIC + "/#/live", wait_until="domcontentloaded")
    await page.wait_for_selector("#liveTitle", timeout=15000)
    await page.fill("#liveTitle", title)
    await page.click("[data-action='live-start']")
    await page.wait_for_function(
        "() => /#\\/live\\/\\d+/.test(location.hash)", timeout=15000)
    room_id = int(re.search(r"#/live/(\d+)", page.url).group(1))
    await page.wait_for_selector("#liveCameraBtn", timeout=15000)
    return room_id


def mtx_log_from(offset):
    try:
        size = MTX_LOG.stat().st_size
    except OSError:
        return ""
    start = offset if size >= offset else 0
    with MTX_LOG.open("rb") as handle:
        handle.seek(start)
        return handle.read().decode("utf-8", "replace")


async def run():
    if port_open(PORT):
        stop_previous()
        if port_open(PORT):
            raise RuntimeError(f"端口 {PORT} 已被其他进程占用，拒绝启动（不 pkill）")
    for port, name in ((8889, "WHIP"), (1935, "RTMP"), (8888, "HLS")):
        if not port_open(port):
            raise RuntimeError(f"MediaMTX {name} 端口 {port} 未就绪；本脚本复用常驻实例")
    if not public_health():
        raise RuntimeError(f"公网 {PUBLIC}/healthz 非 200；TLS 代理/隧道未就绪")
    mtx_offset = MTX_LOG.stat().st_size if MTX_LOG.exists() else 0

    proc = start_service()
    local_ok = local_health()
    context = None
    try:
        token = login_api("user01", "10.73.0.1")
        _, rooms = local_api("GET", "/api/live/rooms", token=token)
        for room in rooms.get("items", []):
            if room.get("status") == "live":
                local_api("POST", f"/api/live/{room['id']}/end",
                          token=token, xff="10.73.0.1")

        async with async_playwright() as p:
            browser = await p.chromium.launch(
                headless=True,
                args=[
                    "--no-sandbox",
                    "--hide-scrollbars",
                    "--use-fake-device-for-media-stream",
                    "--use-fake-ui-for-media-stream",
                    "--autoplay-policy=no-user-gesture-required",
                ],
            )
            try:
                context = await browser.new_context(
                    viewport={"width": 390, "height": 844},
                    permissions=["camera", "microphone"],
                    ignore_https_errors=True,
                )
                page = await context.new_page()
                attach(page)

                def on_response(resp):
                    if resp.request.method == "POST" and "/whip/" in resp.url:
                        whip_responses.append((resp.url, resp.status))
                page.on("response", on_response)
                await page.route(PUBLIC + "/**", route_public)

                await do_login(page, "user01")
                room_id = await start_live(page, "H3 WHIP 同源代理验收")
                print(f"ROOM {room_id}")

                # ---------- A：前端采用的 WHIP URL ----------
                try:
                    await page.wait_for_function(
                        "() => window.__whipUrl !== undefined", timeout=15000)
                except Exception as exc:
                    print("A_WAIT_TIMEOUT", exc)
                whip_url = await page.evaluate("window.__whipUrl || ''")
                check("A_whip_url_same_origin", whip_url == PUBLIC_WHIP,
                      f"url={whip_url!r}")
                check("A_whip_url_not_localhost",
                      "127.0.0.1" not in whip_url and "localhost" not in whip_url,
                      f"url={whip_url!r}")

                # ---------- B：假摄像头开播 → POST 公网 WHIP URL ----------
                deadline = time.monotonic() + 20
                while time.monotonic() < deadline and not whip_responses:
                    await asyncio.sleep(0.2)
                if not whip_responses:
                    # 自动流程没抢到就手动点一次（按钮可用时）。
                    with contextlib.suppress(Exception):
                        await page.click("#liveCameraBtn", timeout=3000)
                        deadline = time.monotonic() + 15
                        while time.monotonic() < deadline and not whip_responses:
                            await asyncio.sleep(0.2)
                matched = [(url, status) for url, status in whip_responses
                           if url == PUBLIC_WHIP]
                check("B_whip_request_public_url", bool(matched),
                      f"responses={whip_responses[:3]}")
                check("B_whip_response_2xx",
                      any(200 <= status < 300 for _, status in matched),
                      f"matched={matched[:3]}")
                with contextlib.suppress(Exception):
                    await page.wait_for_function(
                        "() => { const s = document.querySelector('#liveState');"
                        " return s && s.textContent.includes('WHIP'); }",
                        timeout=15000)
                with contextlib.suppress(Exception):
                    await page.screenshot(path=str(SHOT_DIR / "h3-public-whip-live.png"))

                # ---------- C：MediaMTX 新增 [WebRTC] live/demo 会话 ----------
                await asyncio.sleep(0.8)
                new_log = mtx_log_from(mtx_offset)
                webrtc = re.findall(
                    r"\[WebRTC\] \[session [0-9a-f]+\] is publishing to path 'live/demo'",
                    new_log)
                check("C_mediamtx_webrtc_live_demo", bool(webrtc),
                      f"sessions={len(webrtc)}")

                # ---------- D：无页面 JS 异常 ----------
                check("D_no_page_errors", not page_errors,
                      f"{len(page_errors)}: {page_errors[:3]}")
            finally:
                if context is not None:
                    with contextlib.suppress(Exception):
                        await context.close()
                await browser.close()
    finally:
        print("STOP procs=1")
        stop_service(proc)
        cleanup_copies()

    # ---------- E：健康检查 ----------
    check("E_local_health", local_ok, LOCAL_BASE + "/healthz")
    check("E_public_health", public_health(), PUBLIC + "/healthz")


async def main():
    try:
        await run()
    finally:
        print(f"checks={len(checks)} failures={len(failures)}")
        for item in failures:
            print("FAILED", item)


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(130)
    sys.exit(1 if failures else 0)
