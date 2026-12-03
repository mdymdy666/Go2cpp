#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H11：推流串房（顶掉别人画面）+ 在线人数不含主播 的修复验收（Playwright headless）。

背景（用户实测）：
  user04 在房间直播；user01 进入该房间观看，但 user01 之前在**自己的房间**点过
  屏幕共享，进入 user04 房间后推流没停，继续推流把 user04 的画面顶掉；同时房间
  「在线 1 人」没把主播算进去。

断言：
  A  user04 开播并用假摄像头推流（隔离 path live/h11）→ user01 先在**自己的房间**
     开屏幕共享推流（隔离 path live/h11-guest）→ user01 切到 user04 的房间：
     user01 的推流被停止（window.__h11PublishMode 由 screen 变 ''），
     user04 的 live/h11 的 HLS 仍 200（未被顶掉）；
  B  user01 在 user04 房间：页面无「停止共享」/无 #liveScreenBtn，且推流状态为空
     （浏览器底部不会再出现「正在共享你的屏幕」）；
  C  在线人数 = 主播 + 观众：user01 页显示「在线 2 人」（后端 live_viewers 1 行 + 主播 1）；
  D  主播推流中切到首页再回自己房间：推流仍在（window.__h11PublishMode === 'camera'，
     HLS 仍 200）——不回归「切页面不停播」的既定规则；
  E  全程无 pageerror。

隔离（不碰常驻 30080 / 不重启 MediaMTX / 禁 pkill -x）：
  - 端口 30120；DB 副本 /var/tmp/douyin-h11/douyin.db（sqlite backup 含 WAL 快照）；
  - static 副本锁定验收时点的 app.js；media overlay 软链仓库 data/media；
  - 二进制复制为 douyin-h11，按 server.pid + cmdline 精确停止；
  - MediaMTX 用已有实例（127.0.0.1:8889 WHIP / 8888 HLS），只新增隔离 path，
    绝不再向 live/demo 发布（用户可能正在直播）；
  - X-Forwarded-For 只加在 /api/auth/login（绕开 5 次/分钟/IP 限流），
    绝不加到 WHIP 跨域请求（否则会触发 MediaMTX 不接受的 CORS 预检）。

用法（cwd = user/modules/app/douyin）：
  python3 scripts/verify_h11.py
输出：checks=N failures=0；退出码 0（全过）/ 1（有失败）。
"""
import asyncio
import contextlib
import json
import os
import random
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright
from playwright.async_api import TimeoutError as PlaywrightTimeoutError

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]  # user/modules/app/douyin
REPO = ROOT.parents[3]                      # Go2cpp
WORK = Path(os.environ.get("H11_WORK", "/var/tmp/douyin-h11"))
PORT = int(os.environ.get("H11_PORT", "30120"))
BASE = f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_SRC = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "H11_BIN", str(REPO / ".build-h11/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"
SHOT_DIR = WORK / "shots"

# 隔离 MediaMTX path：主播 live/h11（HLS 200 断言），观众自己的残留流 live/h11-guest。
# 用两个 path 是为了能同时观察「user04 的流仍在」与「user01 的流被停」；
# 真实 bug 里两者都写 live/demo（写死），这里禁止向 live/demo 发布。
HOST_PATH = "live/h11"
GUEST_PATH = "live/h11-guest"
WHIP_HOST = f"http://127.0.0.1:8889/{HOST_PATH}/whip"
WHIP_GUEST = f"http://127.0.0.1:8889/{GUEST_PATH}/whip"
HLS_HOST = f"{BASE}/hls/{HOST_PATH}/index.m3u8"

# 每次运行用独立 client IP，避开服务端登录限流（5 次/分钟/IP）跨轮次累计。
XFF4 = f"10.77.{random.randint(1, 250)}.{random.randint(1, 250)}"
XFF1 = f"10.78.{random.randint(1, 250)}.{random.randint(1, 250)}"

checks = []
failures = []
page_errors = []
console_errors = []
not_found = []

READ_STATE_JS = """() => ({
  mode: window.__h11PublishMode || '',
  screenBtn: !!document.querySelector('#liveScreenBtn'),
  cameraBtn: !!document.querySelector('#liveCameraBtn'),
  cameraText: (document.querySelector('#liveCameraBtn') || {}).textContent || '',
  screenText: (document.querySelector('#liveScreenBtn') || {}).textContent || '',
  hasStopShare: document.body.innerText.includes('停止共享'),
  viewerText: (document.querySelector('#liveViewers') || {}).textContent || '',
  hash: location.hash,
})"""

# headless 下 getDisplayMedia 没有系统选择器；用 canvas.captureStream 替代，
# 只替换浏览器采集入口，不触碰被测代码（被测代码仍走 acquireDisplayStream）。
SCREEN_MOCK_JS = """(() => {
  if (!navigator.mediaDevices) return;
  navigator.mediaDevices.getDisplayMedia = async () => {
    const canvas = document.createElement('canvas');
    canvas.width = 640;
    canvas.height = 360;
    const ctx = canvas.getContext('2d');
    let i = 0;
    setInterval(() => {
      i = (i + 7) % 360;
      ctx.fillStyle = 'hsl(' + i + ',70%,50%)';
      ctx.fillRect(0, 0, canvas.width, canvas.height);
    }, 100);
    return canvas.captureStream(30);
  };
})()"""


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


def api(method, path, token=None, body=None, timeout=10.0, xff=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, method=method, data=data)
    req.add_header("Content-Type", "application/json")
    req.add_header("X-Forwarded-For", xff or XFF4)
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


def login_api(account, xff):
    status, data = api("POST", "/api/auth/login",
                       body={"account": account, "password": PASSWORD}, xff=xff)
    if status != 200 or not data.get("token"):
        raise RuntimeError(f"登录 {account} 失败: {status} {data}")
    return data["token"]


def health():
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=2) as resp:
            return resp.status == 200
    except Exception:
        return False


def hls_ok(url, timeout=25.0):
    """轮询 HLS playlist：200 且以 #EXTM3U 开头才算真的在出流。"""
    deadline = time.time() + timeout
    last = ""
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(url, timeout=3) as resp:
                body = resp.read(400).decode("utf-8", "replace")
                if resp.status == 200 and body.startswith("#EXTM3U"):
                    return True, "200"
                last = f"{resp.status} {body[:40]!r}"
        except urllib.error.HTTPError as exc:
            last = f"HTTP {exc.code}"
        except Exception as exc:  # noqa: BLE001 - 连接未就绪继续轮询
            last = str(exc)
        time.sleep(0.5)
    return False, last or "timeout"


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
    if cmdline.exists() and b"douyin-h11" in cmdline.read_bytes():
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(pid), signal.SIGTERM)
        for _ in range(40):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with contextlib.suppress(ProcessLookupError):
                os.killpg(os.getpgid(pid), signal.SIGKILL)
    pid_file.unlink(missing_ok=True)


def prepare():
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 H11_BIN 覆盖）")
    if not DB_SRC.exists():
        raise RuntimeError(f"找不到 DB {DB_SRC}")
    WORK.mkdir(parents=True, exist_ok=True)
    for child in WORK.iterdir():
        if child.name == "shots":
            continue  # 保留历史截图
        if child.is_symlink() or child.is_file():
            child.unlink(missing_ok=True)
        else:
            shutil.rmtree(child, ignore_errors=True)
    SHOT_DIR.mkdir(parents=True, exist_ok=True)

    # SQLite backup API 读取含 WAL 的一致快照；直接 copy 主库会丢掉 -wal 里的新数据。
    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True)
    dst = sqlite3.connect(WORK / "douyin.db")
    try:
        src.backup(dst)
    finally:
        dst.close()
        src.close()

    # media overlay：大目录软链到仓库，replays 独立，避免验收写脏真实数据。
    media = WORK / "media"
    media.mkdir()
    for name in ("videos", "avatars", "covers", "covers_small", "live"):
        target = MEDIA_SRC / name
        if target.exists():
            (media / name).symlink_to(target, target_is_directory=True)
    (media / "replays").mkdir()

    # static 副本：锁定验收时点的 app.js（变异/还原后每次重新复制）。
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
    binary = WORK / "douyin-h11"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service():
    if port_open(PORT):
        raise RuntimeError(f"端口 {PORT} 已被占用；拒绝复用他人服务（可能连真库）")
    stop_previous()
    binary = prepare()
    log = (WORK / "server.log").open("wb")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(WORK / "config.ini")],
        cwd=str(ROOT), stdout=log, stderr=subprocess.STDOUT, start_new_session=True,
    )
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(100):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-h11 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.2)
    raise RuntimeError(f"douyin-h11 20s 内未就绪，见 {WORK / 'server.log'}")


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


def attach(page):
    page.on("pageerror", lambda exc: page_errors.append(str(exc)))
    page.on("console", lambda msg: console_errors.append(f"[{msg.type}] {msg.text}")
            if msg.type == "error" else None)
    page.on("response", lambda resp: not_found.append(resp.url)
            if resp.status == 404 else None)


async def install_login_xff(page, xff):
    """只给登录请求加 X-Forwarded-For：绕开限流，同时不污染跨域 WHIP 的 CORS。"""
    async def handler(route):
        headers = {**route.request.headers, "x-forwarded-for": xff}
        await route.continue_(headers=headers)
    await page.route("**/api/auth/login", handler)


async def login(page, account, xff):
    await install_login_xff(page, xff)
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=15000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function(
        "() => location.hash.startsWith('#/feed') || location.hash === '#/'",
        timeout=15000)
    await page.wait_for_timeout(300)


async def goto_live(page, room_id, whip=""):
    query = f"?whip_url={whip}" if whip else ""
    await page.goto(f"{BASE}/#/live/{room_id}{query}", wait_until="domcontentloaded")


async def wait_mode(page, mode, timeout=20000):
    await page.wait_for_function(
        "(m) => (window.__h11PublishMode || '') === m", arg=mode, timeout=timeout)


async def wait_publishing(page, mode, badge_word, timeout=25000):
    """mode 只代表会话对象存在；badge 文案由 markWhipLive 设置，才代表 WHIP 已连上。"""
    await page.wait_for_function(
        "([m, word]) => (window.__h11PublishMode || '') === m"
        " && !!document.querySelector('#liveState')"
        " && document.querySelector('#liveState').textContent.includes(word)",
        arg=[mode, badge_word], timeout=timeout)


async def state_of(page):
    return await page.evaluate(READ_STATE_JS)


async def run() -> int:
    proc = None
    browser = None
    try:
        proc = start_service()
        print(f"INFO 测试服务 {BASE}（DB {WORK / 'douyin.db'}）")

        token4 = login_api("user04", XFF4)
        token1 = login_api("user01", XFF1)
        status, data = api("POST", "/api/live/rooms",
                           token=token4, body={"title": "H11 主播房"}, xff=XFF4)
        if status not in (200, 201) or not data.get("session"):
            raise RuntimeError(f"user04 建房失败: {status} {data}")
        room4 = int(data["session"]["id"])
        status, data = api("POST", "/api/live/rooms",
                           token=token1, body={"title": "H11 观众自己的房"}, xff=XFF1)
        if status not in (200, 201) or not data.get("session"):
            raise RuntimeError(f"user01 建房失败: {status} {data}")
        room1 = int(data["session"]["id"])
        print(f"INFO room4={room4} room1={room1}")

        async with async_playwright() as p:
            browser = await p.chromium.launch(
                headless=True,
                args=[
                    "--no-sandbox",
                    "--use-fake-device-for-media-stream",
                    "--use-fake-ui-for-media-stream",
                    "--autoplay-policy=no-user-gesture-required",
                ],
            )
            ctx4 = await browser.new_context(viewport={"width": 1280, "height": 900})
            page4 = await ctx4.new_page()
            attach(page4)

            # ---------- 1. user04 开播 + 假摄像头推流到隔离 path live/h11 ----------
            await login(page4, "user04", XFF4)
            await goto_live(page4, room4, WHIP_HOST)
            await page4.wait_for_selector("#liveCameraBtn", timeout=20000)
            await page4.click("#liveCameraBtn")
            try:
                await wait_publishing(page4, "camera", "摄像头推流中")
                ok_host_publish = True
            except PlaywrightTimeoutError:
                ok_host_publish = False
            check("A0_user04_推流已建立", ok_host_publish,
                  await page4.evaluate("window.__h11PublishMode || ''"))
            if not ok_host_publish:
                await page4.screenshot(path=str(SHOT_DIR / "h11-host-publish-fail.png"))
                raise RuntimeError("user04 假摄像头推流未建立，后续断言无意义")
            host_hls, host_detail = hls_ok(HLS_HOST, timeout=25)
            check("A1_主播流_HLS_200", host_hls, host_detail)

            # ---------- 2. user01 在自己的房间开屏幕共享（残留推流） ----------
            ctx1 = await browser.new_context(viewport={"width": 1280, "height": 900})
            await ctx1.add_init_script(SCREEN_MOCK_JS)
            page1 = await ctx1.new_page()
            attach(page1)
            await login(page1, "user01", XFF1)
            await goto_live(page1, room1, WHIP_GUEST)
            await page1.wait_for_selector("#liveScreenBtn", timeout=20000)
            await page1.click("#liveScreenBtn")
            try:
                await wait_publishing(page1, "screen", "屏幕共享推流中")
                ok_guest_publish = True
            except PlaywrightTimeoutError:
                ok_guest_publish = False
            check("A2_user01_自己房间推流已建立", ok_guest_publish,
                  await page1.evaluate("window.__h11PublishMode || ''"))
            if not ok_guest_publish:
                await page1.screenshot(path=str(SHOT_DIR / "h11-guest-publish-fail.png"))
                raise RuntimeError("user01 屏幕共享推流未建立，无法验证串房修复")

            # ---------- 3. user01 hash 切到 user04 的房间（不刷新，真实路由切换） ----------
            await page1.evaluate("(id) => { location.hash = '#/live/' + id; }", room4)
            await page1.wait_for_selector("#liveChat", timeout=20000)
            await page1.wait_for_timeout(500)
            st1 = await state_of(page1)
            check("A3_进别人房间后_user01_推流已停", st1["mode"] == "", f"mode={st1['mode']!r}")
            host_hls_after, host_detail_after = hls_ok(HLS_HOST, timeout=10)
            check("A4_主播流未被顶掉_HLS_仍200", host_hls_after, host_detail_after)

            # 停流后 MediaMTX 侧该 path 不再有 publisher：给一个旁观信号（不参与判定）。
            guest_hls, guest_detail = hls_ok(f"{BASE}/hls/{GUEST_PATH}/index.m3u8",
                                             timeout=0.5)
            print(f"INFO user01 残留 path 状态（软信息）：{guest_detail}")

            # ---------- B. 页面上没有「停止共享」/推流按钮（推流已停） ----------
            check("B1_无停止共享文案", not st1["hasStopShare"], st1["viewerText"])
            check("B2_观众页无推流按钮且推流会话已清空",
                  not st1["screenBtn"] and not st1["cameraBtn"] and st1["mode"] == "",
                  f"screenBtn={st1['screenBtn']} cameraBtn={st1['cameraBtn']} mode={st1['mode']!r}")
            await page1.screenshot(path=str(SHOT_DIR / "h11-viewer-in-other-room.png"))

            # ---------- C. 在线人数 = 主播 + 观众 ----------
            try:
                await page1.wait_for_function(
                    "() => { const el = document.querySelector('#liveViewers');"
                    " return el && el.textContent.trim() === '在线 2 人'; }",
                    timeout=15000)
                viewer_text = (await state_of(page1))["viewerText"]
                check("C1_在线人数含主播_显示2人", True, viewer_text)
            except PlaywrightTimeoutError:
                viewer_text = (await state_of(page1))["viewerText"]
                check("C1_在线人数含主播_显示2人", False, f"实际 {viewer_text!r}")

            # ---------- D. 主播切首页再回来，推流仍在（不回归切页不停播） ----------
            await page4.evaluate("() => { location.hash = '#/feed'; }")
            await page4.wait_for_selector("#feedList", timeout=20000)
            await page4.wait_for_timeout(800)
            mode_feed = await page4.evaluate("window.__h11PublishMode || ''")
            check("D1_切首页不停播", mode_feed == "camera", f"mode={mode_feed!r}")
            await page4.evaluate("(id) => { location.hash = '#/live/' + id; }", room4)
            await page4.wait_for_selector("#liveCameraBtn", timeout=20000)
            await page4.wait_for_timeout(500)
            st4 = await state_of(page4)
            check("D2_回房间后仍是推流中", st4["mode"] == "camera",
                  f"mode={st4['mode']!r} btn={st4['cameraText']!r}")
            check("D3_回房间按钮为停止摄像头", st4["cameraText"] == "停止摄像头",
                  repr(st4["cameraText"]))
            host_hls_d, host_detail_d = hls_ok(HLS_HOST, timeout=10)
            check("D4_切回后主播流_HLS_仍200", host_hls_d, host_detail_d)
            await page4.screenshot(path=str(SHOT_DIR / "h11-host-back-from-feed.png"))

            # ---------- E. 无 pageerror ----------
            check("E1_无_pageerror", not page_errors,
                  "; ".join(page_errors[:3]))
    finally:
        if browser is not None:
            with contextlib.suppress(Exception):
                await browser.close()
        stop_service(proc)

    total = len(checks)
    print(f"checks={total} failures={len(failures)}")
    if console_errors:
        print(f"INFO console.error {len(console_errors)} 条（仅记录）：{console_errors[:3]}")
    if not_found:
        print(f"INFO 404 URL（仅记录）：{not_found[:5]}")
    if failures:
        print("FAILED " + ", ".join(failures))
        return 1
    return 0


def main() -> int:
    try:
        return asyncio.run(run())
    except Exception as exc:  # noqa: BLE001 - 顶层报告失败原因
        print(f"ERROR {type(exc).__name__}: {exc}")
        print(f"checks={len(checks)} failures={len(failures)}")
        return 2


if __name__ == "__main__":
    sys.exit(main())
