# -*- coding: utf-8 -*-
"""L4 在线列表验收（headless Playwright，自起隔离服务）。

覆盖：
  A. user01 开播 → 房间页显示「在线 N」；GET /viewers 200 且列表含主播（或空列表 200）；
  B. user02 打开同一房间（自动 join）→ user01 页面 5s 内观众条出现「背包客阿远」，
     且「在线 N」>=2；
  C. user01 弹幕区出现「背包客阿远 进入直播间」系统提示（本地生成，不写库），
     点「查看全部」弹层列出前 20 且含 user02；
  D. 结束直播 → /viewers 返回 404 或空列表，页面显示「直播已结束」且不再有观众条；
  E. 全程无页面 JS 异常（pageerror + 控制台 JS 错误）。

用法：python3 scripts/verify_live_list.py
前置：无。脚本自起隔离服务：端口 30088、DB 副本 /var/tmp/douyin-l4/douyin.db、
      二进制副本 /var/tmp/douyin-l4/douyin-l4（改名避免被并行的 `pkill -x douyin` 误杀；
      收尾只按 /var/tmp/douyin-l4/config.ini 的 cmdline 路径 kill，不用 pkill）。
      不占用 30080，不碰仓库 data/douyin.db。可用 L4_PORT / L4_BASE / L4_BIN 覆盖。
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
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT
WORK = Path(os.environ.get("L4_WORK", "/var/tmp/douyin-l4"))
PORT = int(os.environ.get("L4_PORT", "30088"))
EXTERNAL_BASE = os.environ.get("L4_BASE", "").rstrip("/")
BASE = EXTERNAL_BASE or f"http://127.0.0.1:{PORT}"
CONFIG = WORK / "config.ini"
DB_SRC = APP / "data/douyin.db"
MEDIA_SRC = APP / "data/media"
STATIC_DIR = APP / "static"
SCHEMA = APP / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "L4_BIN", str(ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"
HOST_NICKNAME = "山野小食光"   # user01
GUEST_NICKNAME = "背包客阿远"  # user02

checks = []
page_errors = []
console_errors = []


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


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


def _kill_config_processes():
    """按 config 路径精确清理：只杀 cmdline 里带 <WORK>/config.ini 的进程。

    不用 pkill -x douyin：并行 agent 的 douyin-l2/l3/f6 与主实例都叫 douyin，
    按名字杀会误伤别人的验证。
    """
    marker = str(CONFIG).encode()
    for entry in Path("/proc").iterdir():
        if not entry.name.isdigit():
            continue
        cmdline = entry / "cmdline"
        try:
            raw = cmdline.read_bytes()
        except OSError:
            continue
        if marker not in raw:
            continue
        pid = int(entry.name)
        if pid == os.getpid():
            continue
        with contextlib.suppress(ProcessLookupError):
            os.kill(pid, signal.SIGTERM)
        for _ in range(30):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
    (WORK / "server.pid").unlink(missing_ok=True)


def prepare():
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 L4_BIN 覆盖）")
    WORK.mkdir(parents=True, exist_ok=True)
    shutil.copy2(DB_SRC, WORK / "douyin.db")
    media = WORK / "media"
    if media.is_symlink() or media.is_file():
        media.unlink()
    elif media.exists():
        shutil.rmtree(media)
    media.symlink_to(MEDIA_SRC)
    CONFIG.write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {STATIC_DIR}\n"
        "workers = 8\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-l4"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service():
    binary = prepare()
    log = (WORK / "server.log").open("wb")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(CONFIG)],
        cwd=str(ROOT), stdout=log, stderr=subprocess.STDOUT, start_new_session=True,
    )
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-l4 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-l4 15s 内未就绪，见 {WORK / 'server.log'}")


def stop_service(proc):
    if proc is not None:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
        try:
            proc.wait(timeout=6)
        except subprocess.TimeoutExpired:
            with contextlib.suppress(ProcessLookupError):
                os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
    _kill_config_processes()


def api_get(path, token=""):
    request = urllib.request.Request(BASE + path)
    if token:
        request.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(request, timeout=5) as resp:
            return resp.status, json.loads(resp.read().decode() or "{}")
    except urllib.error.HTTPError as exc:
        return exc.code, {}


def track_page(page, label):
    page.on("pageerror", lambda exc, label=label: page_errors.append(f"{label}: {exc}"))
    page.on(
        "console",
        lambda msg, label=label: console_errors.append(f"{label}: {msg.text}")
        if msg.type == "error"
        and "favicon" not in msg.text
        and "/media/" not in msg.text
        else None,
    )


async def login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=20000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function("() => location.hash.indexOf('/feed') >= 0", timeout=20000)
    await page.wait_for_timeout(300)


async def text_of(page, selector):
    try:
        return (await page.locator(selector).inner_text(timeout=1000)).strip()
    except Exception:
        return ""


async def wait_text(page, selector, needle, timeout=6000):
    deadline = time.monotonic() + timeout / 1000.0
    while time.monotonic() < deadline:
        if needle in await text_of(page, selector):
            return True
        await asyncio.sleep(0.2)
    return False


async def viewer_count(page):
    match = re.search(r"在线\s*(\d+)", await text_of(page, "#liveViewers"))
    return int(match.group(1)) if match else -1


async def wait_viewers(page, minimum, timeout=6000):
    deadline = time.monotonic() + timeout / 1000.0
    while time.monotonic() < deadline:
        count = await viewer_count(page)
        if count >= minimum:
            return True
        await asyncio.sleep(0.2)
    return False


async def run_checks(pw):
    browser = await pw.chromium.launch(headless=True, args=["--no-sandbox"])
    ctx1 = await browser.new_context(viewport={"width": 390, "height": 844})
    ctx2 = await browser.new_context(viewport={"width": 390, "height": 844})
    page1 = await ctx1.new_page()
    page2 = await ctx2.new_page()
    track_page(page1, "user01")
    track_page(page2, "user02")

    title = f"L4 在线列表 {str(int(time.time()))[-6:]}"
    await login(page1, "user01")
    token1 = await page1.evaluate("() => localStorage.getItem('douyin_token') || ''")
    check("A0 user01 登录拿到 token", bool(token1))

    # ---------- A 开播 + 房间页在线列表 ----------
    await page1.goto(BASE + "/#/live", wait_until="domcontentloaded")
    await page1.wait_for_selector("#liveTitle", timeout=20000)
    await page1.fill("#liveTitle", title)
    await page1.click("[data-action=live-start]")
    await page1.wait_for_function(
        "() => /^#\\/live\\/\\d+$/.test(location.hash)", timeout=15000)
    hash_value = await page1.evaluate("() => location.hash")
    matched = re.search(r"/live/(\d+)", hash_value)
    session_id = int(matched.group(1)) if matched else 0
    check("A1 user01 开播并进入房间页", session_id > 0, f"hash={hash_value}")

    await page1.wait_for_selector("#liveViewers", timeout=20000)
    check("A2 房间页显示「在线 N」", await viewer_count(page1) >= 0,
          f"text={await text_of(page1, '#liveViewers')!r}")
    status, payload = api_get(f"/api/live/{session_id}/viewers?limit=20", token1)
    items = (payload or {}).get("items") or []
    host_ids = {int(item.get("user_id") or 0) for item in items}
    check("A3 viewers 接口 200 且含主播（或空列表）",
          status == 200 and (not items or 1 in host_ids),
          f"status={status} count={payload.get('count')} viewer_count={payload.get('viewer_count')}")
    check("A4 房间页观众条含主播昵称",
          await wait_text(page1, "#liveViewerStrip", HOST_NICKNAME, timeout=6000),
          f"text={await text_of(page1, '#liveViewerStrip')!r}")

    # ---------- B user02 进入 → user01 观众条 5s 内出现 ----------
    await login(page2, "user02")
    await page2.goto(BASE + f"/#/live/{session_id}", wait_until="domcontentloaded")
    await page2.wait_for_selector("#liveViewers", timeout=20000)
    check("B1 user02 进入房间且显示在线数", await viewer_count(page2) >= 1,
          f"text={await text_of(page2, '#liveViewers')!r}")
    appeared = await wait_text(page1, "#liveViewerStrip", GUEST_NICKNAME, timeout=5000)
    check("B2 user01 观众条 5s 内出现 user02 昵称", appeared,
          f"text={await text_of(page1, '#liveViewerStrip')!r}")
    check("B3 user01 页面「在线 N」>=2", await wait_viewers(page1, 2, timeout=5000),
          f"count={await viewer_count(page1)}")
    check("B4 user02 页面观众条含自己昵称",
          await wait_text(page2, "#liveViewerStrip", GUEST_NICKNAME, timeout=6000),
          f"text={await text_of(page2, '#liveViewerStrip')!r}")

    # ---------- C 进场提示 + 查看全部弹层 ----------
    check("C1 user01 弹幕区出现进场提示", await wait_text(
        page1, "#liveChat", f"{GUEST_NICKNAME} 进入直播间", timeout=5000),
        f"text={await text_of(page1, '#liveChat')!r}")
    await page1.click('[data-action="live-viewers-all"]')
    await page1.wait_for_selector("#liveViewersModal", timeout=5000)
    modal_text = await text_of(page1, "#liveViewersModal")
    check("C2 查看全部弹层列出前 20 且含 user02", GUEST_NICKNAME in modal_text,
          f"text={modal_text[:120]!r}")
    await page1.click('[data-action="live-viewers-close"]')
    check("C3 关闭弹层", await page1.locator("#liveViewersModal").count() == 0)

    # ---------- D 结束直播 ----------
    await page1.click("[data-action=live-end]")
    ended = False
    for _ in range(40):
        if "直播已结束" in await text_of(page1, "body") and \
                await page1.locator("#liveViewerStrip").count() == 0:
            ended = True
            break
        await asyncio.sleep(0.2)
    check("D1 结束后房间页收口且不再有观众条", ended)
    status, payload = api_get(f"/api/live/{session_id}/viewers?limit=20", token1)
    check("D2 结束后 viewers 返回 404 或空列表",
          status in (200, 404) and (status == 404 or not ((payload or {}).get("items") or [])),
          f"status={status} count={payload.get('count')}")
    check("D3 结束后页面无 JS 异常", not page_errors, f"errors={page_errors[:2]}")

    # ---------- E 全程 JS 异常 ----------
    check("E1 无 pageerror", len(page_errors) == 0, f"errors={page_errors[:3]}")
    check("E2 无控制台 JS 错误", len(console_errors) == 0, f"errors={console_errors[:3]}")

    await browser.close()
    print(f"INFO session={session_id} title={title!r}")


async def main():
    proc = None
    try:
        if not EXTERNAL_BASE:
            _kill_config_processes()
            if not port_free():
                print(f"FAIL 端口 {PORT} 被占用且不是本脚本的 douyin-l4；"
                      "请设置 L4_PORT 或先释放端口")
                return 1
            proc = start_service()
            print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}）")
        elif not health():
            print(f"FAIL 外部服务 {BASE} 不健康，请检查 L4_BASE")
            return 1

        async with async_playwright() as pw:
            await run_checks(pw)
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL 未捕获异常: {exc}")
        return 1
    finally:
        stop_service(proc)

    failed = [name for name, ok, _ in checks if not ok]
    print(f"checks={len(checks)} failures={len(failed)}")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
