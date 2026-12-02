#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""F10（U9）两项真问题修复的 headless + HTTP 验收。

覆盖：
  A. 未登录进直播间：弹幕输入框前置 disabled + placeholder「登录后参与互动」+
     「去登录」入口，无发送按钮，点击不出现「请先登录」toast（F14 有意行为）；
  B. 开播 + 发弹幕 → button.live-msg-report 计算 opacity >= 0.5 且未被遮挡可点击；
     B5/B6 移动端（390x844 + has_touch）同一按钮仍可点开举报弹窗；
  C. 房间 header「举报直播」→ 弹窗标题「举报直播」→ 提交 → toast 回执 R-；
     HTTP POST /api/reports target_type=live_session → 201；
  D. 非法 target_type=foo → 400 error=invalid_target_type（回归）；
  E. 无 pageerror / 控制台 JS 错误；
  F. 审核后台显示「直播 #id」，不直出英文枚举 live_session。

隔离：自起 30094 + /var/tmp/douyin-f10 DB 副本 + 改名二进制 douyin-f10；
停止只按 pid 文件 + /proc/<pid>/cmdline（douyin-f10 + 本 WORK config.ini）双重校验后
kill，不使用 pkill -x douyin。登录请求用 X-Forwarded-For 分散限流配额。

用法：cd user/modules/app/douyin && python3 scripts/verify_u9_fix.py
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
from __future__ import annotations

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
WORK = Path(os.environ.get("F10_WORK", "/var/tmp/douyin-f10"))
PORT = int(os.environ.get("F10_PORT", "30094"))
BASE = os.environ.get("F10_BASE", f"http://127.0.0.1:{PORT}").rstrip("/")
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "F10_BIN", str(ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin")))
CONFIG = WORK / "config.ini"
PASSWORD = "Passw0rd!"
MSG_TEXT = "F10 常显验证弹幕"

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
    """只停本脚本的实例：pid 文件 + cmdline（douyin-f10 + 本 WORK config）双重校验。"""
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
                if b"douyin-f10" in raw and marker in raw:
                    candidates.add(int(entry.name))
    for pid in candidates:
        cmdline = Path(f"/proc/{pid}/cmdline")
        if not cmdline.exists():
            continue
        raw = cmdline.read_bytes()
        if not (b"douyin-f10" in raw and marker in raw):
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
        raise RuntimeError(f"找不到构建产物 {BIN_SRC}（可用 F10_BIN 覆盖）")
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
    binary = WORK / "douyin-f10"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service(binary: Path) -> subprocess.Popen:
    log = (WORK / "server.log").open("wb")
    # user01 设为管理员，供 F 段验证审核后台中文名。
    env = dict(os.environ, DOUYIN_ADMIN_USERS="user01")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(CONFIG)],
        cwd=str(ROOT), env=env, stdout=log, stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-f10 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-f10 20s 内未就绪，见 {WORK / 'server.log'}")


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
              payload: dict | None = None, xff: str = "10.80.9.9"):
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
        # 本脚本 A 段故意触发一次 401（未登录发弹幕），浏览器会为失败请求打资源错误日志。
        and "Failed to load resource" not in msg.text
        else None,
    )


async def new_context(browser, xff: str, mobile: bool = False):
    options = {
        "viewport": {"width": 390, "height": 844} if mobile else {"width": 1280, "height": 900},
        "device_scale_factor": 1,
        "extra_http_headers": {"X-Forwarded-For": xff},
    }
    if mobile:
        options.update({"is_mobile": True, "has_touch": True})
    return await browser.new_context(**options)


async def login(page, account: str) -> None:
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authAccount", timeout=20000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function("() => location.hash.indexOf('/feed') >= 0", timeout=20000)
    await page.wait_for_timeout(300)


async def open_room(page, session_id: int, mobile: bool = False) -> None:
    await page.goto(f"{BASE}/#/live/{session_id}", wait_until="domcontentloaded")
    await page.wait_for_selector("#liveInput", timeout=20000)
    if mobile:
        await page.wait_for_function(
            "(text) => { const chat = document.querySelector('#liveChat');"
            " return !!chat && chat.textContent.includes(text); }",
            arg=MSG_TEXT, timeout=15000)


async def report_metrics(page):
    return await page.evaluate(
        """() => {
          const btn = document.querySelector('#liveChat .live-msg .live-msg-report');
          if (!btn) return null;
          const cs = getComputedStyle(btn);
          const rect = btn.getBoundingClientRect();
          const hit = document.elementFromPoint(
            rect.left + rect.width / 2, rect.top + rect.height / 2);
          return {
            opacity: parseFloat(cs.opacity),
            display: cs.display,
            visibility: cs.visibility,
            width: rect.width,
            height: rect.height,
            hit: !!hit && (hit === btn || btn.contains(hit)),
          };
        }""")


async def cancel_modal(page) -> None:
    if await page.locator("#reportModal").count():
        await page.click('#reportModal [data-action="report-cancel"]')
        await page.wait_for_function("() => !document.querySelector('#reportModal')", timeout=5000)


async def run_checks() -> None:
    title = f"F10 举报验证 {int(time.time())}"
    token01 = http_login("user01", "10.80.0.9")
    status, body = http_json(
        "POST", "/api/live/rooms", token01, {"title": title}, xff="10.80.0.9")
    session_id = int((body.get("session") or {}).get("id") or 0)
    check("A0 HTTP 开播 201 且有房间 id", status == 201 and session_id > 0,
          f"status={status} id={session_id}")

    async with async_playwright() as pw:
        browser = await pw.chromium.launch(
            headless=True, args=["--no-sandbox", "--hide-scrollbars"])
        try:
            # ---------- A 游客弹幕输入前置禁用（F14 eade145e 有意行为） ----------
            # F14 起游客不再「输入后点发送才报错」：输入框直接 disabled、
            # placeholder 改为「登录后参与互动」、旁边给「去登录」，不渲染发送按钮。
            guest_ctx = await new_context(browser, "10.80.0.1")
            guest = await guest_ctx.new_page()
            track_page(guest, "guest")
            await open_room(guest, session_id)
            disabled = await guest.locator("#liveInput").is_disabled()
            placeholder = (await guest.locator("#liveInput").get_attribute("placeholder")) or ""
            check("A1 游客弹幕输入框前置 disabled", disabled, f"disabled={disabled}")
            check("A2 游客输入框 placeholder 含「登录后参与互动」",
                  "登录后参与互动" in placeholder, f"placeholder={placeholder!r}")
            send_count = await guest.locator("[data-action='live-send']").count()
            login_link = guest.locator(".live-input-guest a[href='#/login']")
            login_count = await login_link.count()
            login_visible = login_count == 1 and await login_link.is_visible()
            check("A3 游客无发送按钮且有「去登录」入口",
                  send_count == 0 and login_visible,
                  f"send={send_count} login_link={login_count} visible={login_visible}")
            # 禁用态点击输入框不应产生「请先登录」toast（前置拦截而非事后报错）。
            await guest.locator("#liveInput").click(force=True)
            await guest.wait_for_timeout(500)
            toast_text = await guest.evaluate(
                "() => (document.querySelector('#toast') || {}).textContent || ''")
            check("A4 游客点击弹幕区无「请先登录」toast",
                  "请先登录" not in toast_text, f"toast={toast_text!r}")
            await guest_ctx.close()

            # ---------- B 弹幕举报按钮常显且可点 ----------
            host_ctx = await new_context(browser, "10.80.0.2")
            host = await host_ctx.new_page()
            track_page(host, "user01")
            await login(host, "user01")
            await open_room(host, session_id)
            await host.fill("#liveInput", MSG_TEXT)
            await host.click("[data-action='live-send']")
            await host.wait_for_function(
                "(text) => { const chat = document.querySelector('#liveChat');"
                " return !!chat && chat.textContent.includes(text); }",
                arg=MSG_TEXT, timeout=10000)
            metrics = await report_metrics(host)
            opacity = float(metrics["opacity"]) if metrics else -1.0
            check("B1 弹幕举报按钮 computed opacity >= 0.5",
                  opacity >= 0.5,
                  f"opacity={opacity} display={metrics and metrics['display']} "
                  f"visibility={metrics and metrics['visibility']}")
            check("B2 按钮未被遮挡且尺寸可点",
                  bool(metrics) and metrics["hit"]
                  and metrics["width"] > 0 and metrics["height"] > 0,
                  f"hit={metrics and metrics['hit']} "
                  f"size={metrics and metrics['width']}x{metrics and metrics['height']}")
            await host.click("#liveChat .live-msg .live-msg-report")
            await host.wait_for_selector("#reportModal", state="visible", timeout=6000)
            modal_text = await host.locator("#reportModal").inner_text()
            check("B3 点击弹幕举报按钮打开弹窗", True,
                  f"title={modal_text.splitlines()[0] if modal_text else ''!r}")
            check("B4 弹窗标题为「举报直播弹幕」", "举报直播弹幕" in modal_text)
            await cancel_modal(host)

            # ---------- B5/B6 移动端仍常显且可点 ----------
            mobile_ctx = await new_context(browser, "10.80.0.3", mobile=True)
            mobile = await mobile_ctx.new_page()
            track_page(mobile, "mobile")
            await login(mobile, "user02")
            await open_room(mobile, session_id, mobile=True)
            mobile_metrics = await report_metrics(mobile)
            mobile_opacity = float(mobile_metrics["opacity"]) if mobile_metrics else -1.0
            check("B5 移动端弹幕举报按钮 opacity >= 0.5", mobile_opacity >= 0.5,
                  f"opacity={mobile_opacity}")
            await mobile.tap("#liveChat .live-msg .live-msg-report")
            try:
                await mobile.wait_for_selector("#reportModal", state="visible", timeout=6000)
                mobile_modal = True
            except Exception:
                mobile_modal = False
            check("B6 移动端点击弹幕举报按钮打开弹窗", mobile_modal)
            await cancel_modal(mobile)
            await mobile_ctx.close()

            # ---------- C 房间 header「举报直播」→ 提交 → 回执 ----------
            await host.click("[data-action='report'][data-type='live_session']")
            await host.wait_for_selector("#reportModal", state="visible", timeout=6000)
            modal_text = await host.locator("#reportModal").inner_text()
            modal_title = modal_text.splitlines()[0].strip() if modal_text else ""
            check("C1 房间 header 举报弹窗标题为「举报直播」",
                  modal_title == "举报直播", f"title={modal_title!r}")
            await host.check('#reportModal input[name="reason"][value="spam"]')
            await host.click('#reportForm button[type="submit"]')
            try:
                await host.wait_for_function(
                    "() => { const el = document.querySelector('#toast');"
                    " return !!el && /回执\\s*R-\\d+/.test(el.textContent || ''); }",
                    timeout=8000)
                receipt_ok = True
            except Exception:
                receipt_ok = False
            toast_text = await host.evaluate(
                "() => (document.querySelector('#toast') || {}).textContent || ''")
            check("C2 提交后 toast 含「回执 R-」", receipt_ok, f"toast={toast_text!r}")
            try:
                await host.wait_for_function(
                    "() => !document.querySelector('#reportModal')", timeout=5000)
                modal_closed = True
            except Exception:
                modal_closed = False
            check("C3 提交后弹窗关闭", modal_closed)
            receipt_match = re.search(r"R-(\d+)", toast_text)
            report_id = int(receipt_match.group(1)) if receipt_match else 0

            # ---------- C4/C5/C6 HTTP 举报 live_session ----------
            token02 = http_login("user02", "10.80.0.4")
            status, body = http_json(
                "POST", "/api/reports", token02,
                {"target_type": "live_session", "target_id": session_id,
                 "reason": "spam", "detail": "F10 HTTP 房间级闭环"},
                xff="10.80.0.4")
            report = body.get("report") or {}
            check("C4 HTTP 举报 live_session 返回 201", status == 201,
                  f"status={status} body_error={body.get('error')}")
            check("C5 report.target_type=live_session",
                  report.get("target_type") == "live_session",
                  f"type={report.get('target_type')}")
            check("C6 HTTP 回执为 R-", str(body.get("receipt", "")).startswith("R-"),
                  f"receipt={body.get('receipt')!r}")

            # ---------- D 非法 target_type 回归 ----------
            status, body = http_json(
                "POST", "/api/reports", token02,
                {"target_type": "foo", "target_id": session_id, "reason": "spam"},
                xff="10.80.0.5")
            check("D1 非法 target_type 返回 400", status == 400, f"status={status}")
            check("D2 error=invalid_target_type",
                  body.get("error") == "invalid_target_type",
                  f"error={body.get('error')!r}")

            # ---------- F 审核后台中文名 ----------
            admin_text = ""
            if report_id > 0:
                await host.goto(BASE + "/#/admin/review", wait_until="domcontentloaded")
                try:
                    await host.wait_for_selector(
                        '[data-action="admin-tab"][data-tab="reports"]', timeout=15000)
                    await host.click('[data-action="admin-tab"][data-tab="reports"]')
                    await host.wait_for_function(
                        "(id) => { const body = document.querySelector('#adminBody');"
                        " return !!body && body.textContent.includes('直播 #' + id); }",
                        arg=report_id, timeout=10000)
                    admin_ok = True
                except Exception:
                    admin_ok = False
                if admin_ok:
                    admin_text = await host.locator("#adminBody").inner_text()
                check("F1 审核后台显示「直播 #id」", admin_ok, f"report_id={report_id}")
                check("F2 后台不直出英文枚举 live_session",
                      "live_session" not in admin_text,
                      f"contains={'live_session' in admin_text}")
            else:
                check("F1 审核后台显示「直播 #id」", False, "未从 toast 解析到回执 id")
                check("F2 后台不直出英文枚举 live_session", False, "跳过")

            # ---------- E 页面 JS 异常 ----------
            await host.wait_for_timeout(500)
            check("E1 无 pageerror", len(page_errors) == 0, f"errors={page_errors[:2]}")
            check("E2 无控制台 JS 错误", len(console_errors) == 0,
                  f"errors={console_errors[:2]}")
            await host_ctx.close()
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
