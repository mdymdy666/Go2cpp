#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""G0：开播即自动采集 + 占位流退役验收（Playwright headless）。

A 主播点「开始直播」后不再点摄像头按钮 → 6s 内出现「LIVE · 摄像头推流中（WHIP）」；
B 新无痕观众进同一房间 → 「主播还未开启画面」，不出现「占位流（演示）」badge，
  不加载占位 mp4；带 ?hls=1 且没有真实流时显示「暂无画面」而非黑屏/旧切片；
C 注入 NotFoundError 的 getUserMedia → 点「开始直播」后停留在开播页，分类错误提示
  （含「屏幕共享」引导），且不创建房间（H4 起：先采集成功才建房间，避免空直播）；
D 无页面 JS 异常（pageerror）；
E 结束直播 → 显示「直播已结束」。

隔离：
  - 端口 30140；DB 副本 /var/tmp/douyin-g0/douyin.db（sqlite backup，含 WAL 一致快照）；
  - media overlay：videos/avatars/covers 软链仓库 data/media，replays 独立目录；
  - 二进制改名 douyin-g0，按 pid + cmdline 精确停止，禁用 pkill -x；
  - 复用常驻 MediaMTX 8889（不重启、不 kill）；不占用 30080。

用法（cwd = user/modules/app/douyin）：
  python3 scripts/verify_g0.py
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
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
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]  # user/modules/app/douyin
WORK = Path(os.environ.get("G0_WORK", "/var/tmp/douyin-g0"))
PORT = int(os.environ.get("G0_PORT", "30140"))
BASE = f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "G0_BIN", str(ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"
SHOT_DIR = WORK / "shots"

checks = []
failures = []
page_errors = []
console_errors = []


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


def api(method, path, token=None, body=None, timeout=10.0, xff="10.70.0.1"):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, method=method, data=data)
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
    if cmdline.exists() and b"douyin-g0" in cmdline.read_bytes():
        with contextlib.suppress(ProcessLookupError):
            os.kill(pid, signal.SIGTERM)
        for _ in range(40):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
    pid_file.unlink(missing_ok=True)


def prepare():
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 G0_BIN 覆盖）")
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

    # media overlay：大目录软链到仓库；replays 独立，避免结束直播时回放写脏真实数据。
    media = WORK / "media"
    media.mkdir()
    for name in ("videos", "avatars", "covers", "covers_small", "live"):
        target = MEDIA_SRC / name
        if target.exists():
            (media / name).symlink_to(target, target_is_directory=True)
    (media / "replays").mkdir()

    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {STATIC_DIR}\n"
        "workers = 16\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-g0"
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
            raise RuntimeError(f"douyin-g0 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.2)
    raise RuntimeError(f"douyin-g0 15s 内未就绪，见 {WORK / 'server.log'}")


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
                 "douyin-g0", "config.ini", "media"):
        path = WORK / name
        with contextlib.suppress(FileNotFoundError, OSError):
            if path.is_symlink() or path.is_file():
                path.unlink()
            elif path.is_dir():
                shutil.rmtree(path)


def attach(page):
    page.on("console", lambda msg: console_errors.append(f"[{msg.type}] {msg.text}")
            if msg.type == "error" else None)
    page.on("pageerror", lambda exc: page_errors.append(str(exc)))


async def do_login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authForm", timeout=15000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function(
        "() => location.hash.indexOf('#/login') < 0", timeout=20000)


async def start_live(page, title):
    await page.goto(BASE + "/#/live", wait_until="domcontentloaded")
    await page.wait_for_selector("#liveTitle", timeout=15000)
    await page.fill("#liveTitle", title)
    started = time.monotonic()
    await page.click("[data-action='live-start']")
    await page.wait_for_function(
        "() => /#\\/live\\/\\d+/.test(location.hash)", timeout=15000)
    room_id = int(re.search(r"#/live/(\d+)", page.url).group(1))
    await page.wait_for_selector("#liveCameraBtn", timeout=15000)
    return room_id, started


async def live_state(page):
    return await page.evaluate(
        """() => {
          const v = document.querySelector('#livePlayer');
          const ph = document.querySelector('#livePlaceholder');
          const txt = document.querySelector('#livePlaceholderText');
          return {
            hasPlayer: Boolean(v),
            srcAttr: v ? v.getAttribute('src') : null,
            src: v ? String(v.currentSrc || v.src || '') : '',
            srcObject: v ? Boolean(v.srcObject) : false,
            width: v ? v.videoWidth : 0,
            active: v ? (v.dataset.cameraActive || '') : '',
            hlsActive: v ? (v.dataset.hlsActive || '') : '',
            currentTime: v ? v.currentTime : 0,
            placeholder: ph ? !ph.hidden : null,
            placeholderText: txt ? txt.textContent.trim() : '',
            badge: (document.querySelector('#liveState') || {}).textContent || '',
            cameraBtn: (document.querySelector('#liveCameraBtn') || {}).textContent || '',
            screenBtn: (document.querySelector('#liveScreenBtn') || {}).textContent || '',
            toast: ((document.querySelector('#toast') || {}).textContent || '').trim(),
            body: document.body.innerText,
          };
        }""")


async def main():
    if port_open(PORT):
        stop_previous()
        if port_open(PORT):
            raise RuntimeError(f"端口 {PORT} 已被其他进程占用，拒绝启动（不 pkill）")
    if not port_open(8889):
        raise RuntimeError("MediaMTX 8889 未就绪；请先复用常驻实例（本脚本不启动/重启 MediaMTX）")

    proc = start_service()
    try:
        token = login_api("user01", "10.70.0.1")
        _, rooms = api("GET", "/api/live/rooms", token=token)
        for room in rooms.get("items", []):
            if room.get("status") == "live":
                api("POST", f"/api/live/{room['id']}/end", token=token, xff="10.70.0.1")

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
                # ---------- A：主播开播 → 不点按钮，自动推流 ----------
                host_ctx = await browser.new_context(
                    viewport={"width": 390, "height": 844},
                    permissions=["camera", "microphone"],
                )
                host = await host_ctx.new_page()
                attach(host)
                await do_login(host, "user01")
                room_id, started = await start_live(host, "G0 自动开播验收")
                print(f"ROOM {room_id}")
                try:
                    await host.wait_for_function(
                        "() => { const v = document.querySelector('#livePlayer');"
                        " const s = document.querySelector('#liveState');"
                        " return v && v.dataset.cameraActive === '1'"
                        " && s && s.textContent.includes('摄像头推流中（WHIP）'); }",
                        timeout=12000)
                except Exception as exc:
                    print("A_TIMEOUT", exc)
                elapsed = time.monotonic() - started
                a = await live_state(host)
                check("A_auto_whip_badge",
                      "摄像头推流中（WHIP）" in a["badge"], f"badge={a['badge']!r}")
                check("A_auto_within_6s", elapsed < 6.0, f"elapsed={elapsed:.2f}s")
                check("A_no_extra_click_srcobject", a["srcObject"] is True,
                      f"srcObject={a['srcObject']}")
                check("A_video_has_picture", a["width"] > 0, f"videoWidth={a['width']}")
                check("A_placeholder_hidden", a["placeholder"] is False,
                      f"placeholder={a['placeholder']}")
                check("A_no_demo_badge", "占位流（演示）" not in a["body"],
                      "body 无「占位流（演示）」")
                check("A_button_becomes_stop", a["cameraBtn"].strip() == "停止摄像头",
                      f"button={a['cameraBtn']!r}")
                await host.screenshot(path=str(SHOT_DIR / "g0-host-auto-whip.png"))

                # ---------- B：无痕观众（未登录） ----------
                viewer_ctx = await browser.new_context(viewport={"width": 390, "height": 844})
                viewer = await viewer_ctx.new_page()
                attach(viewer)
                await viewer.goto(BASE + f"/#/live/{room_id}", wait_until="domcontentloaded")
                await viewer.wait_for_selector("#livePlaceholder", timeout=15000)
                b = await live_state(viewer)
                check("B_viewer_wait_text", "主播还未开启画面" in b["placeholderText"],
                      f"text={b['placeholderText']!r}")
                check("B_viewer_no_demo_badge", "占位流（演示）" not in b["body"],
                      "body 无「占位流（演示）」")
                # H4：观众自动 HLS（G0b 保留）会先把 video.src 换成 blob:（MSE），
                # 「src 为空」不再是稳定条件；断言语义仍是「不加载占位 mp4」。
                check("B_viewer_no_mp4_src",
                      "v001.mp4" not in (b["srcAttr"] or "")
                      and "v001.mp4" not in b["src"],
                      f"srcAttr={b['srcAttr']!r} src={b['src']!r}")
                await viewer.screenshot(path=str(SHOT_DIR / "g0-viewer-wait.png"))

                # ?hls=1：没有真实 HLS 时必须显示「暂无画面」，不能黑屏或回退旧切片。
                await viewer.goto(BASE + f"/#/live/{room_id}?hls=1",
                                  wait_until="domcontentloaded")
                try:
                    await viewer.wait_for_function(
                        "() => { const v = document.querySelector('#livePlayer');"
                        " const t = document.querySelector('#livePlaceholderText');"
                        " return (v && v.dataset.hlsActive === '1' && v.currentTime > 0.2)"
                        " || (t && t.textContent.includes('暂无画面')); }",
                        timeout=30000)
                except Exception as exc:
                    print("B_HLS_TIMEOUT", exc)
                h = await live_state(viewer)
                hls_playing = h["hlsActive"] == "1" and h["currentTime"] > 0.2
                no_picture = h["placeholder"] is True and "暂无画面" in h["placeholderText"]
                check("B_hls_no_black_screen", hls_playing or no_picture,
                      f"hls={h['hlsActive']} t={h['currentTime']:.2f} "
                      f"placeholder={h['placeholder']} text={h['placeholderText']!r}")
                check("B_hls_no_demo_fallback", "占位流（演示）" not in h["body"],
                      f"badge={h['badge']!r}")
                check("B_hls_placeholder_visible", h["placeholder"] is not False,
                      f"placeholder={h['placeholder']}")
                await viewer.screenshot(path=str(SHOT_DIR / "g0-viewer-hls.png"))

                # ---------- C：无摄像头（getUserMedia NotFoundError） ----------
                # H4：点「开始直播」先 getUserMedia，失败就留在开播页且不建房间，
                # 因此这里不再等待进入直播间，而是验证「提示 + 留在原页 + 房间数不变」。
                nocam_ctx = await browser.new_context(
                    viewport={"width": 390, "height": 844},
                    permissions=["camera", "microphone"],
                )
                await nocam_ctx.add_init_script(
                    """try {
                      navigator.mediaDevices.getUserMedia = () =>
                        Promise.reject(new DOMException('no camera', 'NotFoundError'));
                    } catch (error) { /* 注入失败时让页面自然失败 */ }""")
                nocam = await nocam_ctx.new_page()
                attach(nocam)
                await do_login(nocam, "user01")
                _, before_rooms = api("GET", "/api/live/rooms", token=token)
                before_live = len([r for r in before_rooms.get("items", [])
                                   if r.get("status") == "live"])
                await nocam.goto(BASE + "/#/live", wait_until="domcontentloaded")
                await nocam.wait_for_selector("#liveTitle", timeout=15000)
                await nocam.fill("#liveTitle", "G0 无摄像头验收")
                await nocam.click("[data-action='live-start']")
                try:
                    await nocam.wait_for_function(
                        "() => { const t = document.querySelector('#toast');"
                        " return t && t.textContent.includes('未检测到摄像头'); }",
                        timeout=12000)
                except Exception as exc:
                    print("C_TOAST_TIMEOUT", exc)
                with contextlib.suppress(Exception):
                    await nocam.wait_for_function(
                        """() => { const b = document.querySelector(
                          '[data-action=\"live-start\"]');
                          return b && !b.disabled; }""", timeout=5000)
                c = await nocam.evaluate(
                    """() => {
                      const t = document.querySelector('#toast');
                      const b = document.querySelector('[data-action=\"live-start\"]');
                      return {
                        hash: location.hash,
                        hasTitle: Boolean(document.querySelector('#liveTitle')),
                        hasPlayer: Boolean(document.querySelector('#livePlayer')),
                        startDisabled: Boolean(b && b.disabled),
                        toast: t ? t.textContent.trim() : '',
                      };
                    }""")
                _, after_rooms = api("GET", "/api/live/rooms", token=token)
                after_live = len([r for r in after_rooms.get("items", [])
                                  if r.get("status") == "live"])
                check("C_toast_notfound", "未检测到摄像头" in c["toast"], repr(c["toast"]))
                check("C_toast_mentions_screen", "屏幕共享" in c["toast"], repr(c["toast"]))
                check("C_stays_on_start_page",
                      c["hash"] in ("#/live", "#/live/") and c["hasTitle"],
                      f"hash={c['hash']!r} hasTitle={c['hasTitle']}")
                check("C_no_live_player", not c["hasPlayer"],
                      f"hasPlayer={c['hasPlayer']}")
                check("C_no_room_created", after_live == before_live,
                      f"before={before_live} after={after_live}")
                check("C_start_button_reenabled", not c["startDisabled"],
                      f"disabled={c['startDisabled']}")
                await nocam.screenshot(path=str(SHOT_DIR / "g0-nocam.png"))

                # ---------- D：无页面 JS 异常 ----------
                check("D_no_page_errors", len(page_errors) == 0,
                      f"{len(page_errors)}: {page_errors[:3]}")

                # ---------- E：结束直播 → 直播已结束 ----------
                await host.click("[data-action='live-end']")
                try:
                    await host.wait_for_function(
                        "() => document.body.innerText.includes('直播已结束')", timeout=15000)
                except Exception as exc:
                    print("E_TIMEOUT", exc)
                e = await live_state(host)
                check("E_ended_text", "直播已结束" in e["body"],
                      f"body 含={('直播已结束' in e['body'])}")
                check("E_ended_placeholder", e["placeholderText"] == "直播已结束",
                      f"text={e['placeholderText']!r}")
                check("E_ended_no_camera_button", not e["cameraBtn"],
                      f"button={e['cameraBtn']!r}")
                await host.screenshot(path=str(SHOT_DIR / "g0-ended.png"))

                await host_ctx.close()
                await viewer_ctx.close()
                await nocam_ctx.close()
            finally:
                await browser.close()
    finally:
        print(f"STOP procs=1")
        stop_service(proc)
        cleanup_copies()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(130)
    finally:
        print(f"checks={len(checks)} failures={len(failures)}")
        for item in failures:
            print("FAILED", item)
    sys.exit(1 if failures else 0)
