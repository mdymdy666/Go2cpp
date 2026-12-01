# -*- coding: utf-8 -*-
"""L3 在线人数 UI 验收（headless Playwright，自起隔离服务）。

覆盖：
  A. user01 开播 → 房间页显示「在线 N」，join 后自己页面数字 >=1；
  B. user02 打开同一房间（自动 join）→ 双方页面「在线」数字 >=2（user01 5s 内）；
  C. 列表页该房间卡片显示「在线 N」且 >=2；
  D. 结束直播 → 房间页显示「直播已结束」且不再显示在线数；结束后不再 join；
     观众页轮询检测到结束态；
  E. 全程无页面 JS 异常（pageerror + 控制台 JS 错误）。

用法：python3 scripts/verify_live_viewers_ui.py
前置：无。脚本自起隔离服务：端口 30087、DB 副本 /var/tmp/douyin-l3/douyin.db、
      二进制副本 /var/tmp/douyin-l3/douyin-l3（改名避免被并行的 `pkill -x douyin` 误杀；
      /tmp 会被并行 agent 清理，故放 /var/tmp）。
      不占用 30080，不碰仓库 data/douyin.db。可用 L3_PORT / L3_BASE / L3_BIN 覆盖。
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
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "user/modules/app/douyin"
WORK = Path(os.environ.get("L3_WORK", "/var/tmp/douyin-l3"))
PORT = int(os.environ.get("L3_PORT", "30087"))
EXTERNAL_BASE = os.environ.get("L3_BASE", "").rstrip("/")
BASE = EXTERNAL_BASE or f"http://127.0.0.1:{PORT}"
DB_SRC = APP / "data/douyin.db"
MEDIA_SRC = APP / "data/media"
STATIC_DIR = APP / "static"
SCHEMA = APP / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "L3_BIN", str(ROOT / ".build-p204/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"

checks = []
page_errors = []
console_errors = []
join_requests = []  # (page_label, monotonic ts)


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
    # 只杀自己的改名副本，绝不误杀并行的 douyin / douyin-l2 / douyin-f6。
    if cmdline.exists() and b"douyin-l3" in cmdline.read_bytes():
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
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 L3_BIN 覆盖）")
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
    binary = WORK / "douyin-l3"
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
            raise RuntimeError(f"douyin-l3 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-l3 15s 内未就绪，见 {WORK / 'server.log'}")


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


def track_page(page, label):
    page.on("pageerror", lambda exc, label=label: page_errors.append(f"{label}: {exc}"))
    page.on(
        "console",
        lambda msg, label=label: console_errors.append(f"{label}: {msg.text}")
        if msg.type == "error"
        else None,
    )
    page.on(
        "request",
        lambda req, label=label: join_requests.append((label, time.monotonic()))
        if req.method == "POST" and "/api/live/" in req.url and req.url.endswith("/join")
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


async def viewer_count(page):
    try:
        return await page.evaluate(
            """() => {
              const el = document.querySelector('#liveViewers');
              if (!el) return -1;
              const m = (el.textContent || '').match(/在线\\s*(\\d+)/);
              return m ? Number(m[1]) : -1;
            }"""
        )
    except Exception:
        return -1


async def wait_viewers(page, minimum, timeout=6000):
    try:
        await page.wait_for_function(
            """(minimum) => {
              const el = document.querySelector('#liveViewers');
              if (!el) return false;
              const m = (el.textContent || '').match(/在线\\s*(\\d+)/);
              return !!m && Number(m[1]) >= minimum;
            }""",
            arg=minimum,
            timeout=timeout,
        )
        return True
    except Exception:
        return False


async def wait_join(label, after_ts, timeout=6000):
    deadline = time.monotonic() + timeout / 1000.0
    while time.monotonic() < deadline:
        if any(lbl == label and ts >= after_ts for lbl, ts in join_requests):
            return True
        await asyncio.sleep(0.1)
    return False


async def wait_live_state(page, text, timeout=8000):
    try:
        await page.wait_for_function(
            """(text) => {
              const el = document.querySelector('.live-state');
              return !!el && el.textContent.includes(text);
            }""",
            arg=text,
            timeout=timeout,
        )
        return True
    except Exception:
        return False


async def run_checks(pw):
    browser = await pw.chromium.launch(headless=True, args=["--no-sandbox"])
    ctx1 = await browser.new_context(viewport={"width": 390, "height": 844})
    ctx2 = await browser.new_context(viewport={"width": 390, "height": 844})
    page1 = await ctx1.new_page()
    page2 = await ctx2.new_page()
    track_page(page1, "user01")
    track_page(page2, "user02")

    title = f"L3 在线人数 UI {str(int(time.time()))[-6:]}"
    await login(page1, "user01")

    # ---------- A 开播 + 房间页在线文本 ----------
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
    text_a = (await page1.locator("#liveViewers").inner_text()).strip()
    check("A2 房间页显示「在线 N」", bool(re.search(r"在线\s*\d+", text_a)), f"text={text_a!r}")
    check("A3 join 后自己页面在线数 >=1", await wait_viewers(page1, 1, timeout=6000),
          f"count={await viewer_count(page1)}")

    # ---------- B user02 自动 join → 双端 >=2 ----------
    await login(page2, "user02")
    before_join = time.monotonic()
    await page2.goto(BASE + f"/#/live/{session_id}", wait_until="domcontentloaded")
    await page2.wait_for_selector("#liveViewers", timeout=20000)
    check("B1 user02 打开房间自动 join",
          await wait_join("user02", before_join, timeout=6000))
    check("B2 user02 页面在线数 >=2", await wait_viewers(page2, 2, timeout=7000),
          f"count={await viewer_count(page2)}")
    check("B3 user01 页面 5s 内在线数 >=2", await wait_viewers(page1, 2, timeout=5000),
          f"count={await viewer_count(page1)}")

    # ---------- C 列表页卡片在线数 ----------
    await page1.goto(BASE + "/#/live", wait_until="domcontentloaded")
    await page1.wait_for_selector(".live-card", timeout=20000)
    card = page1.locator(f'.live-card[href="#/live/{session_id}"]')
    card_text = ""
    if await card.count() > 0:
        card_text = (await card.inner_text()).strip()
    card_match = re.search(r"在线\s*(\d+)", card_text)
    check("C1 列表卡片显示「在线 N」", bool(card_match), f"text={card_text!r}")
    check("C2 列表卡片在线数 >=2",
          bool(card_match) and int(card_match.group(1)) >= 2,
          f"count={card_match.group(1) if card_match else None}")

    # ---------- D 结束态 ----------
    await page1.goto(BASE + f"/#/live/{session_id}", wait_until="domcontentloaded")
    await page1.wait_for_selector("#liveViewers", timeout=20000)
    await wait_viewers(page1, 2, timeout=6000)
    ended_at = time.monotonic()
    await page1.click("[data-action=live-end]")
    try:
        await page1.wait_for_function(
            """() => {
              const state = document.querySelector('.live-state');
              return !!state && state.textContent.includes('直播已结束')
                && !document.querySelector('#liveViewers');
            }""",
            timeout=10000,
        )
        ended_ok = True
    except Exception:
        ended_ok = False
    check("D1 结束后房间页显示「直播已结束」", ended_ok)
    check("D2 结束后不再显示在线数",
          await page1.locator("#liveViewers").count() == 0,
          f"count={await viewer_count(page1)}")
    check("D3 观众页轮询检测到结束态",
          await wait_live_state(page2, "直播已结束", timeout=8000))
    await page1.wait_for_timeout(3000)
    late = [ts for label, ts in join_requests if ts > ended_at + 0.5]
    check("D4 结束后 3s 内不再发起 join", len(late) == 0, f"join={len(late)}")

    # ---------- E 页面 JS 异常 ----------
    check("E1 无 pageerror", len(page_errors) == 0, f"errors={page_errors[:3]}")
    check("E2 无控制台 JS 错误", len(console_errors) == 0, f"errors={console_errors[:3]}")

    await browser.close()
    print(f"INFO session={session_id} title={title!r}")


async def main():
    proc = None
    try:
        if not EXTERNAL_BASE:
            stop_previous()
            if not port_free():
                print(f"FAIL 端口 {PORT} 被占用且不是本脚本的 douyin-l3；请设置 L3_PORT 或先释放端口")
                return 1
            proc = start_service()
            print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}）")
        elif not health():
            print(f"FAIL 外部服务 {BASE} 不健康，请检查 L3_BASE")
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
