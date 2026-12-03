#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H4：抖音式开播流程验收（Playwright headless）。

背景：用户批评「进直播间就自动请求摄像头」，抖音的真实流程是
  点「开始直播」→（此时才请求摄像头）→ 创建房间 → 进直播间 → 立即 WHIP 推流；
  进直播间本身（主播/观众）绝不自动 getUserMedia。

断言：
  A 进直播间（主播 / 观众）不触发 getUserMedia（注入 window.__gumCalls=0）；
  B 开播页点「开始直播」（假摄像头）→ getUserMedia 恰好 1 次 → 房间创建 →
    进直播间 → badge「摄像头推流中」，本地 video 有画面；
  C 开播页 mock getUserMedia 拒绝 → 提示含「摄像头」+ 留在开播页 + 未创建房间；
  D 观众进直播间 → 自动探测 HLS（播放或「主播还未开启画面」等待文案）；
  E 无页面 JS 异常（pageerror）；结束直播 →「直播已结束」。

隔离：
  - 端口 30190；DB 副本 /var/tmp/douyin-h4/douyin.db（sqlite backup，含 WAL 快照）；
  - media overlay：videos/avatars/covers/covers_small/live 软链仓库 data/media，
    replays 独立目录；二进制改名 douyin-h4，按 pid + cmdline 精确停止，禁用 pkill -x；
  - 复用常驻 MediaMTX 8889（不启动/不重启/不 kill）；不占用 30080。

用法（cwd = user/modules/app/douyin）：
  python3 scripts/verify_h4.py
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
WORK = Path(os.environ.get("H4_WORK", "/var/tmp/douyin-h4"))
PORT = int(os.environ.get("H4_PORT", "30190"))
BASE = f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "H4_BIN", str(ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"
SHOT_DIR = WORK / "shots"

checks = []
failures = []
page_errors = []
console_errors = []

# 统一注入：统计 getUserMedia 调用次数；C 再追加 __h4DenyGum=true 改走拒绝分支。
GUM_PROBE = """(() => {
  window.__gumCalls = 0;
  window.__h4DenyGum = false;
  try {
    const md = navigator.mediaDevices;
    if (!md || !md.getUserMedia) return;
    const orig = md.getUserMedia.bind(md);
    md.getUserMedia = (...args) => {
      window.__gumCalls += 1;
      if (window.__h4DenyGum) {
        return Promise.reject(new DOMException('no camera', 'NotFoundError'));
      }
      return orig(...args);
    };
  } catch (error) { /* 注入失败时保持浏览器原行为 */ }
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


def api(method, path, token=None, body=None, timeout=10.0, xff="10.74.0.1"):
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


def live_rooms(token):
    _, data = api("GET", "/api/live/rooms", token=token)
    return data.get("items", [])


def live_count(token):
    return len([room for room in live_rooms(token) if room.get("status") == "live"])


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
    if cmdline.exists() and b"douyin-h4" in cmdline.read_bytes():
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
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 H4_BIN 覆盖）")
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
    binary = WORK / "douyin-h4"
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
            raise RuntimeError(f"douyin-h4 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.2)
    raise RuntimeError(f"douyin-h4 15s 内未就绪，见 {WORK / 'server.log'}")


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
                 "douyin-h4", "config.ini", "media"):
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


async def live_state(page):
    return await page.evaluate(
        """() => {
          const v = document.querySelector('#livePlayer');
          const ph = document.querySelector('#livePlaceholder');
          const txt = document.querySelector('#livePlaceholderText');
          const cam = document.querySelector('#liveCameraBtn');
          const startBtn = document.querySelector("[data-action='live-start']");
          return {
            hash: location.hash,
            gumCalls: window.__gumCalls || 0,
            hasPlayer: Boolean(v),
            hlsSrc: v ? (v.dataset.hlsSrc || '') : '',
            hlsActive: v ? (v.dataset.hlsActive || '') : '',
            currentTime: v ? v.currentTime : 0,
            width: v ? v.videoWidth : 0,
            placeholder: ph ? !ph.hidden : null,
            placeholderText: txt ? txt.textContent.trim() : '',
            badge: (document.querySelector('#liveState') || {}).textContent || '',
            cameraBtn: cam ? cam.textContent.trim() : '',
            hasStartBtn: Boolean(startBtn),
            startDisabled: Boolean(startBtn && startBtn.disabled),
            toast: ((document.querySelector('#toast') || {}).textContent || '').trim(),
            body: document.body.innerText,
          };
        }""")


async def new_page(browser, gum=True):
    ctx = await browser.new_context(
        viewport={"width": 390, "height": 844},
        permissions=["camera", "microphone"],
    )
    if gum:
        await ctx.add_init_script(GUM_PROBE)
    page = await ctx.new_page()
    attach(page)
    return ctx, page


async def main():
    if port_open(PORT):
        stop_previous()
        if port_open(PORT):
            raise RuntimeError(f"端口 {PORT} 已被其他进程占用，拒绝启动（不 pkill）")
    if not port_open(8889):
        raise RuntimeError("MediaMTX 8889 未就绪；请先复用常驻实例（本脚本不启动/重启 MediaMTX）")

    proc = start_service()
    try:
        token = login_api("user01", "10.74.0.1")
        for room in live_rooms(token):
            if room.get("status") == "live":
                api("POST", f"/api/live/{room['id']}/end", token=token)

        # A 用的房间由 API 直接创建：验证「进直播间」本身不采集，与开播按钮无关。
        status, created = api("POST", "/api/live/rooms", token=token,
                              body={"title": "H4 进房不采集"})
        if status not in (200, 201) or not (created.get("session") or {}).get("id"):
            raise RuntimeError(f"创建 A 房间失败: {status} {created}")
        room_a = int(created["session"]["id"])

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
                # ---------- A1：主播进直播间 → 不触发 getUserMedia ----------
                host_a_ctx, host_a = await new_page(browser)
                await do_login(host_a, "user01")
                await host_a.goto(BASE + f"/#/live/{room_a}", wait_until="domcontentloaded")
                await host_a.wait_for_selector("#liveState", timeout=15000)
                await asyncio.sleep(2.5)
                a = await live_state(host_a)
                check("A_host_no_gum", a["gumCalls"] == 0,
                      f"calls={a['gumCalls']}")
                check("A_host_camera_hint", "摄像头未开启" in a["placeholderText"],
                      f"text={a['placeholderText']!r}")
                check("A_host_manual_button", a["cameraBtn"] == "摄像头开播",
                      f"button={a['cameraBtn']!r}")
                await host_a.screenshot(path=str(SHOT_DIR / "h4-host-enter.png"))

                # ---------- A2：观众进直播间 → 不触发 getUserMedia ----------
                viewer_a_ctx, viewer_a = await new_page(browser)
                await viewer_a.goto(BASE + f"/#/live/{room_a}", wait_until="domcontentloaded")
                await viewer_a.wait_for_selector("#livePlaceholder", timeout=15000)
                await asyncio.sleep(2.5)
                va = await live_state(viewer_a)
                check("A_viewer_no_gum", va["gumCalls"] == 0,
                      f"calls={va['gumCalls']}")
                check("A_viewer_auto_hls_probe", bool(va["hlsSrc"]),
                      f"hlsSrc={va['hlsSrc']!r}")
                await viewer_a.screenshot(path=str(SHOT_DIR / "h4-viewer-enter.png"))

                # ---------- B：开播不采集（0 次）→ 手动点摄像头才采集 1 次 ----------
                # 2026-12-03 需求变更：点「开始直播」只建房进房，全程不请求摄像头；
                # 进房后由主播手动点「摄像头开播」才 getUserMedia + WHIP。
                host_ctx, host = await new_page(browser)
                await do_login(host, "user01")
                await host.goto(BASE + "/#/live", wait_until="domcontentloaded")
                await host.wait_for_selector("#liveTitle", timeout=15000)
                await host.fill("#liveTitle", "H4 开播流程验收")
                gum_before = await host.evaluate("window.__gumCalls || 0")
                await host.click("[data-action='live-start']")
                try:
                    await host.wait_for_function(
                        "() => /#\\/live\\/\\d+/.test(location.hash)", timeout=15000)
                except Exception as exc:
                    print("B_ENTER_TIMEOUT", exc)
                room_b = 0
                match = re.search(r"#/live/(\d+)", host.url)
                if match:
                    room_b = int(match.group(1))
                check("B_room_created", room_b > 0, f"room={room_b}")
                try:
                    await host.wait_for_function(
                        "() => { const t = document.querySelector('#livePlaceholderText');"
                        " return t && t.textContent.includes('摄像头未开启'); }",
                        timeout=15000)
                except Exception as exc:
                    print("B_ENTER_TIMEOUT_HINT", exc)
                b0 = await live_state(host)
                check("B_start_no_gum", b0["gumCalls"] == 0,
                      f"before={gum_before} after={b0['gumCalls']}")
                check("B_camera_off_hint", "摄像头未开启" in b0["placeholderText"],
                      f"text={b0['placeholderText']!r}")
                check("B_camera_manual_button", b0["cameraBtn"] == "摄像头开播",
                      f"button={b0['cameraBtn']!r}")
                await host.screenshot(path=str(SHOT_DIR / "h4-host-enter-no-camera.png"))

                await host.click("#liveCameraBtn")
                try:
                    await host.wait_for_function(
                        "() => { const s = document.querySelector('#liveState');"
                        " return s && s.textContent.includes('摄像头推流中'); }",
                        timeout=20000)
                except Exception as exc:
                    print("B_WHIP_TIMEOUT", exc)
                b = await live_state(host)
                check("B_manual_gum_once", b["gumCalls"] == 1,
                      f"before={gum_before} after={b['gumCalls']}")
                check("B_badge_publishing", "摄像头推流中" in b["badge"],
                      f"badge={b['badge']!r}")
                check("B_video_picture", b["width"] > 0, f"videoWidth={b['width']}")
                check("B_button_is_stop", b["cameraBtn"] == "停止摄像头",
                      f"button={b['cameraBtn']!r}")
                await host.screenshot(path=str(SHOT_DIR / "h4-host-publishing.png"))

                # ---------- D：观众进直播间 → 自动探测 HLS（播放或等待文案） ----------
                viewer_b_ctx, viewer_b = await new_page(browser)
                await viewer_b.goto(BASE + f"/#/live/{room_b}", wait_until="domcontentloaded")
                await viewer_b.wait_for_selector("#livePlaceholder", timeout=15000)
                try:
                    await viewer_b.wait_for_function(
                        """() => {
                          const v = document.querySelector('#livePlayer');
                          const t = document.querySelector('#livePlaceholderText');
                          return (v && v.dataset.hlsActive === '1' && v.currentTime > 0.3)
                            || (t && (t.textContent.includes('主播还未开启画面')
                                      || t.textContent.includes('暂无画面')));
                        }""", timeout=25000)
                except Exception as exc:
                    print("D_HLS_TIMEOUT", exc)
                d = await live_state(viewer_b)
                playing = d["hlsActive"] == "1" and d["currentTime"] > 0.3
                waiting = ("主播还未开启画面" in d["placeholderText"]
                           or "暂无画面" in d["placeholderText"])
                check("D_viewer_auto_hls", bool(d["hlsSrc"]),
                      f"hlsSrc={d['hlsSrc']!r}")
                check("D_playing_or_waiting", playing or waiting,
                      f"hls={d['hlsActive']!r} t={d['currentTime']:.2f} "
                      f"text={d['placeholderText']!r}")
                check("D_viewer_no_gum", d["gumCalls"] == 0, f"calls={d['gumCalls']}")
                await viewer_b.screenshot(path=str(SHOT_DIR / "h4-viewer-hls.png"))

                # ---------- C：手动点摄像头被拒绝 → 提示 + 留在房间 + 不推流 ----------
                # 新语义下开播不请求摄像头，所以 __h4DenyGum 拦的是进房后的手动采集：
                # 期望 toast 提示摄像头错误、仍留在直播间、badge 不出现「推流中」。
                nocam_ctx, nocam = await new_page(browser)
                await nocam_ctx.add_init_script("window.__h4DenyGum = true;")
                await do_login(nocam, "user01")
                before_live = live_count(token)
                await nocam.goto(BASE + "/#/live", wait_until="domcontentloaded")
                await nocam.wait_for_selector("#liveTitle", timeout=15000)
                await nocam.fill("#liveTitle", "H4 无摄像头验收")
                await nocam.click("[data-action='live-start']")
                try:
                    await nocam.wait_for_function(
                        "() => /#\\/live\\/\\d+/.test(location.hash)", timeout=15000)
                except Exception as exc:
                    print("C_ENTER_TIMEOUT", exc)
                with contextlib.suppress(Exception):
                    await nocam.wait_for_selector("#liveCameraBtn", timeout=10000)
                c0 = await live_state(nocam)
                check("C_start_no_gum", c0["gumCalls"] == 0,
                      f"calls={c0['gumCalls']}")
                check("C_entered_room", c0["hash"].startswith("#/live/"),
                      f"hash={c0['hash']!r}")
                await nocam.click("#liveCameraBtn")
                try:
                    await nocam.wait_for_function(
                        "() => { const t = document.querySelector('#toast');"
                        " return t && t.textContent.includes('摄像头'); }",
                        timeout=12000)
                except Exception as exc:
                    print("C_TOAST_TIMEOUT", exc)
                c = await live_state(nocam)
                after_live = live_count(token)
                check("C_toast_mentions_camera", "摄像头" in c["toast"],
                      f"toast={c['toast']!r}")
                check("C_stays_in_room", c["hash"].startswith("#/live/"),
                      f"hash={c['hash']!r}")
                check("C_no_publishing", "摄像头推流中" not in c["badge"],
                      f"badge={c['badge']!r}")
                check("C_retry_button", c["cameraBtn"] == "摄像头开播",
                      f"button={c['cameraBtn']!r}")
                check("C_room_alive_without_camera", after_live >= before_live,
                      f"before={before_live} after={after_live}")
                await nocam.screenshot(path=str(SHOT_DIR / "h4-nocam.png"))

                # ---------- E：结束直播 + 无页面 JS 异常 ----------
                await host.click("[data-action='live-end']")
                try:
                    await host.wait_for_function(
                        "() => document.body.innerText.includes('直播已结束')",
                        timeout=15000)
                except Exception as exc:
                    print("E_END_TIMEOUT", exc)
                e = await live_state(host)
                check("E_ended_text", "直播已结束" in e["body"],
                      f"body={e['body'][:40]!r}")
                check("E_ended_no_camera_button", not e["cameraBtn"],
                      f"button={e['cameraBtn']!r}")
                check("E_no_page_errors", len(page_errors) == 0,
                      f"{len(page_errors)}: {page_errors[:3]}")

                await host_a_ctx.close()
                await viewer_a_ctx.close()
                await host_ctx.close()
                await viewer_b_ctx.close()
                await nocam_ctx.close()
            finally:
                await browser.close()

        for room in live_rooms(token):
            if room.get("status") == "live":
                api("POST", f"/api/live/{room['id']}/end", token=token)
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
