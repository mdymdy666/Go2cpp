#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""F11（U10）两项 P3 修复的 headless 验收：Enter 发送 + 举报按钮对比度/热区。

覆盖：
  A. 开播 + 发弹幕 → #liveInput 输入文本 + Enter → 弹幕上屏（计数 +1），输入框清空；
     同一次 fill 连按两次 Enter，计数仍只 +1（发送中互斥 / 成功后空值拦截）；
  B. Shift+Enter 不发送：弹幕数不变、输入内容保留、聊天区不出现该文本；
  C. button.live-msg-report computed opacity >= 0.85 且有底色/描边，bbox >= 24x24，
     且按钮在 .live-msg flex 行末独立占位、不覆盖 .live-msg-text 正文；
  D. 无 pageerror / 控制台 JS 错误。

隔离：自起 30096 + /var/tmp/douyin-f11 DB 副本 + 改名二进制 douyin-f11；
停止只按 pid 文件 + /proc/<pid>/cmdline（douyin-f11 + 本 WORK config.ini）双重校验后
kill，不使用 pkill -x douyin。登录请求用 X-Forwarded-For 分散限流配额。

用法：cd user/modules/app/douyin && python3 scripts/verify_u10_fix.py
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
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
WORK = Path(os.environ.get("F11_WORK", "/var/tmp/douyin-f11"))
PORT = int(os.environ.get("F11_PORT", "30096"))
BASE = os.environ.get("F11_BASE", f"http://127.0.0.1:{PORT}").rstrip("/")
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "F11_BIN", str(ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin")))
CONFIG = WORK / "config.ini"
PASSWORD = "Passw0rd!"
TEXT_A = "F11 Enter 发送验证弹幕"
TEXT_B = "F11 Shift+Enter 不应发送"
SEED_TEXT = "F11 种子弹幕（测 C 段用）"

checks: list[tuple[str, bool, str]] = []
page_errors: list[str] = []
console_errors: list[str] = []


def check(name: str, ok: bool, detail: str = "") -> None:
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""), flush=True)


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
    """只停本脚本的实例：pid 文件 + cmdline（douyin-f11 + 本 WORK config）双重校验。"""
    marker = str(CONFIG).encode()
    candidates: set[int] = set()
    pid_file = WORK / "server.pid"
    if pid_file.exists():
        with contextlib.suppress(ValueError):
            candidates.add(int(pid_file.read_text().strip()))
        pid_file.unlink(missing_ok=True)
    proc_root = Path("/proc")
    if proc_root.is_dir():
        for entry in proc_root.iterdir():
            if not entry.name.isdigit():
                continue
            cmd = entry / "cmdline"
            if not cmd.exists():
                continue
            with contextlib.suppress(OSError):
                raw = cmd.read_bytes()
                if b"douyin-f11" in raw and marker in raw:
                    candidates.add(int(entry.name))
    for pid in candidates:
        cmdline = Path(f"/proc/{pid}/cmdline")
        if not cmdline.exists():
            continue
        raw = cmdline.read_bytes()
        if not (b"douyin-f11" in raw and marker in raw):
            continue
        with contextlib.suppress(ProcessLookupError):
            os.kill(pid, signal.SIGTERM)
        for _ in range(50):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
            time.sleep(0.2)


def prepare() -> Path:
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到构建产物 {BIN_SRC}（可用 F11_BIN 覆盖）")
    WORK.mkdir(parents=True, exist_ok=True)
    # DB 副本：连 WAL/SHM 一起复制，保证副本是仓库库的一致快照。
    for suffix in ("", "-wal", "-shm"):
        src = Path(str(DB_SRC) + suffix)
        dst = WORK / ("douyin.db" + suffix)
        if src.exists():
            shutil.copy2(src, dst)
        elif dst.exists():
            dst.unlink()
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
    binary = WORK / "douyin-f11"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service(binary: Path) -> subprocess.Popen:
    log = (WORK / "server.log").open("wb")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(CONFIG)],
        cwd=str(ROOT), env=dict(os.environ), stdout=log, stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-f11 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-f11 20s 内未就绪，见 {WORK / 'server.log'}")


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


# ---------------------------------------------------------------- HTTP / 浏览器辅助


def http_json(method: str, path: str, token: str | None = None,
              payload: dict | None = None, xff: str = "10.90.9.9"):
    data = json.dumps(payload).encode("utf-8") if payload is not None else None
    request = urllib.request.Request(BASE + path, data=data, method=method)
    request.add_header("Content-Type", "application/json")
    request.add_header("X-Forwarded-For", xff)
    if token:
        request.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(request, timeout=8) as resp:
            return resp.status, json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as err:
        body = err.read().decode("utf-8", errors="replace")
        try:
            return err.code, json.loads(body)
        except json.JSONDecodeError:
            return err.code, {"raw": body}


def http_login(account: str, xff: str) -> str:
    status, body = http_json(
        "POST", "/api/auth/login",
        payload={"account": account, "password": PASSWORD}, xff=xff)
    if status != 200 or not body.get("token"):
        raise RuntimeError(f"{account} HTTP 登录失败：status={status} body={body}")
    return body["token"]


def track_page(page, label: str) -> None:
    page.on("pageerror", lambda exc, label=label: page_errors.append(f"{label}: {exc}"))
    page.on(
        "console",
        lambda msg, label=label: console_errors.append(f"{label}: {msg.text}")
        if msg.type == "error"
        and "favicon" not in msg.text
        and "/media/" not in msg.text
        and "Failed to load resource" not in msg.text
        else None,
    )


async def new_context(browser, xff: str):
    return await browser.new_context(
        viewport={"width": 1280, "height": 900},
        device_scale_factor=1,
        extra_http_headers={"X-Forwarded-For": xff},
    )


async def login(page, account: str) -> None:
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=20000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function("() => location.hash.indexOf('/feed') >= 0", timeout=20000)
    await page.wait_for_timeout(300)


async def open_room(page, session_id: int) -> None:
    await page.goto(f"{BASE}/#/live/{session_id}", wait_until="domcontentloaded")
    await page.wait_for_selector("#liveInput", timeout=20000)
    await page.wait_for_function(
        "() => !!document.querySelector('[data-action=\"live-send\"]')", timeout=10000)


async def live_count(page) -> int:
    return int(await page.evaluate(
        "() => Number((document.querySelector('#liveMsgCount') || {}).textContent || 0)"))


async def report_metrics(page):
    return await page.evaluate(
        """() => {
          const btn = document.querySelector('#liveChat .live-msg .live-msg-report');
          if (!btn) return null;
          const cs = getComputedStyle(btn);
          const rect = btn.getBoundingClientRect();
          const row = btn.closest('.live-msg');
          const text = row ? row.querySelector('.live-msg-text') : null;
          const textRect = text ? text.getBoundingClientRect() : null;
          const hit = document.elementFromPoint(
            rect.left + rect.width / 2, rect.top + rect.height / 2);
          return {
            opacity: parseFloat(cs.opacity),
            backgroundColor: cs.backgroundColor,
            borderTopWidth: parseFloat(cs.borderTopWidth),
            borderTopColor: cs.borderTopColor,
            width: rect.width,
            height: rect.height,
            buttonLeft: rect.left,
            textRight: textRect ? textRect.right : -1,
            textWidth: textRect ? textRect.width : 0,
            hit: !!hit && (hit === btn || btn.contains(hit)),
          };
        }""")


async def run_checks() -> None:
    title = f"F11 Enter 验证 {int(time.time())}"
    token01 = http_login("user01", "10.90.0.9")
    status, body = http_json(
        "POST", "/api/live/rooms", token01, {"title": title}, xff="10.90.0.9")
    session_id = int((body.get("session") or {}).get("id") or 0)
    check("A0 HTTP 开播 201 且有房间 id", status == 201 and session_id > 0,
          f"status={status} id={session_id}")
    # C 段需要至少一条带 id 的弹幕才有举报按钮；先用 HTTP 发一条种子，
    # 避免「A 段失败导致聊天区为空、C 段假红」的耦合。
    seed_status, seed_body = http_json(
        "POST", f"/api/live/{session_id}/messages", token01,
        {"content": SEED_TEXT}, xff="10.90.1.9")
    if seed_status != 201:
        raise RuntimeError(f"种子弹幕失败：status={seed_status} body={seed_body}")

    async with async_playwright() as pw:
        browser = await pw.chromium.launch(
            headless=True, args=["--no-sandbox", "--hide-scrollbars"])
        try:
            ctx = await new_context(browser, "10.90.0.2")
            host = await ctx.new_page()
            track_page(host, "user01")
            await login(host, "user01")
            await open_room(host, session_id)
            initial = await live_count(host)

            # ---------- A Enter 发送（同一次 fill 连按两次，验证互斥/空值拦截） ----------
            await host.fill("#liveInput", TEXT_A)
            await host.press("#liveInput", "Enter")
            await host.press("#liveInput", "Enter")
            try:
                await host.wait_for_function(
                    "(text) => { const chat = document.querySelector('#liveChat');"
                    " return !!chat && chat.textContent.includes(text); }",
                    arg=TEXT_A, timeout=10000)
                shown = True
            except Exception:
                shown = False
            check("A1 Enter 后弹幕上屏", shown, f"text={TEXT_A!r}")

            try:
                await host.wait_for_function(
                    "(target) => Number((document.querySelector('#liveMsgCount') || {}).textContent || 0) === target",
                    arg=initial + 1, timeout=10000)
                counted = True
            except Exception:
                counted = False
            # 越过一个 2s 轮询周期，确认后端真值没有被重复提交拉到 2。
            await host.wait_for_timeout(2500)
            final_count = await live_count(host)
            check("A2 弹幕计数 +1 且连按 Enter 不重复提交",
                  counted and final_count == initial + 1,
                  f"initial={initial} final={final_count} target={initial + 1}")

            try:
                await host.wait_for_function(
                    "() => (document.querySelector('#liveInput') || {}).value === ''",
                    timeout=5000)
                cleared = True
            except Exception:
                cleared = False
            check("A3 发送成功后输入框清空", cleared)

            # ---------- B Shift+Enter 不发送 ----------
            await host.fill("#liveInput", TEXT_B)
            await host.press("#liveInput", "Shift+Enter")
            await host.wait_for_timeout(2500)
            after_shift = await live_count(host)
            input_value = await host.evaluate(
                "() => (document.querySelector('#liveInput') || {}).value || ''")
            chat_text = await host.evaluate(
                "() => (document.querySelector('#liveChat') || {}).textContent || ''")
            check("B1 Shift+Enter 后弹幕数不变", after_shift == final_count,
                  f"before={final_count} after={after_shift}")
            check("B2 Shift+Enter 后输入内容保留", input_value == TEXT_B,
                  f"value={input_value!r}")
            check("B3 Shift+Enter 未渲染新弹幕", TEXT_B not in chat_text,
                  f"chat_contains={TEXT_B in chat_text}")

            # ---------- C 举报按钮对比度 / 热区 / 不遮挡正文 ----------
            metrics = await report_metrics(host)
            opacity = float(metrics["opacity"]) if metrics else -1.0
            bg = (metrics or {}).get("backgroundColor", "")
            border_w = float((metrics or {}).get("borderTopWidth", 0) or 0)
            border_c = (metrics or {}).get("borderTopColor", "")
            # 透明色（含 rgba(...,0)）不算可见表面；背景或边框至少一项可见。
            clear = ("", "transparent", "rgba(0, 0, 0, 0)")
            has_surface = bg not in clear or (border_w >= 1 and border_c not in clear)
            check("C1 举报按钮 opacity>=0.85 且有底色/描边",
                  opacity >= 0.849 and has_surface,
                  f"opacity={opacity} bg={bg} borderTopWidth={border_w} "
                  f"borderTopColor={border_c}")
            check("C2 举报按钮热区 >= 24x24",
                  bool(metrics) and metrics["width"] >= 24 and metrics["height"] >= 24,
                  f"size={metrics and metrics['width']}x{metrics and metrics['height']}")
            check("C3 按钮在 flex 行末独立占位、不覆盖正文",
                  bool(metrics) and metrics["hit"] and metrics["textWidth"] > 0
                  and metrics["buttonLeft"] >= metrics["textRight"] - 0.5,
                  f"text_right={metrics and metrics['textRight']} "
                  f"button_left={metrics and metrics['buttonLeft']} "
                  f"hit={metrics and metrics['hit']}")

            # ---------- D 页面 JS 异常 ----------
            await host.wait_for_timeout(500)
            check("D1 无 pageerror", len(page_errors) == 0, f"errors={page_errors[:2]}")
            check("D2 无控制台 JS 错误", len(console_errors) == 0,
                  f"errors={console_errors[:2]}")
            await ctx.close()
        finally:
            await browser.close()

    print(f"INFO session={session_id} title={title!r}")


def main() -> int:
    stop_previous()
    if not port_free():
        print(f"FAIL 端口 {PORT} 已被其他进程占用（非本脚本实例），拒绝启动。")
        return 1
    binary = prepare()
    proc = None
    try:
        proc = start_service(binary)
        print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}）")
        asyncio.run(run_checks())
    except Exception as exc:  # 环境/启动失败也算失败，不能静默退出 0
        print(f"FAIL 运行异常：{exc}")
        checks.append(("运行异常", False, str(exc)))
    finally:
        stop_service(proc)

    failures = [item for item in checks if not item[1]]
    print(f"checks={len(checks)} failures={len(failures)}")
    for name, _, detail in failures:
        print(f"  - {name} {detail}")
    return 0 if not failures else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
