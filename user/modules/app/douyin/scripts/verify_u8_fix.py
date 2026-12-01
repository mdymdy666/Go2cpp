#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""U8（F9）三项遗留修复的 headless Playwright 验收。

覆盖：
  A. 非视频文件 → #publishNotice 显示「请选择视频文件（video/*）」，不被通用文案覆盖；
  B. 35MB 视频 → #publishNotice 显示「文件超过 30 MB」；
  C. 未登录点举报 → 跳 #/login 且登录页可见「请先登录」；
  D. 直播间在线数带单位（「在线 N 人」）。

隔离：自起 30093 + /var/tmp/douyin-f9 DB 副本 + 改名二进制 douyin-f9；
停止只按 pid 文件与 /proc/<pid>/cmdline（douyin-f9 + 本 WORK 的 config.ini）双重校验后 kill，
不使用 pkill -x douyin，避免误杀并行任务。登录请求用 X-Forwarded-For 分散限流配额。

用法：cd user/modules/app/douyin && python3 scripts/verify_u8_fix.py
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
from __future__ import annotations

import asyncio
import contextlib
import os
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
WORK = Path(os.environ.get("F9_WORK", "/var/tmp/douyin-f9"))
PORT = int(os.environ.get("F9_PORT", "30093"))
BASE = os.environ.get("F9_BASE", f"http://127.0.0.1:{PORT}").rstrip("/")
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = ROOT.parents[3] / ".build-p204/user/modules/app/douyin/douyin"
PASSWORD = "Passw0rd!"

checks: list[tuple[str, bool, str]] = []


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
    """只停本脚本的实例：pid 文件 + cmdline（douyin-f9 + 本 WORK config）双重校验。"""
    marker = str(WORK / "config.ini").encode()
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
                if b"douyin-f9" in raw and marker in raw:
                    candidates.add(int(entry.name))
    for pid in candidates:
        cmdline = Path(f"/proc/{pid}/cmdline")
        if not cmdline.exists():
            continue
        raw = cmdline.read_bytes()
        if not (b"douyin-f9" in raw and marker in raw):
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


def make_big_file(size_mb: int) -> Path:
    path = WORK / f"f9-big-{size_mb}mb.mp4"
    size = size_mb * 1024 * 1024
    if not path.exists() or path.stat().st_size != size:
        with path.open("wb") as fh:
            fh.write(b"\x00" * size)
    return path


def prepare() -> Path:
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到构建产物 {BIN_SRC}（可用 F9_BIN 覆盖）")
    WORK.mkdir(parents=True, exist_ok=True)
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
    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {SCHEMA}\n"
        f"static_dir = {STATIC_DIR}\n"
        "workers = 8\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-f9"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service(binary: Path) -> subprocess.Popen:
    log = (WORK / "server.log").open("wb")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(WORK / "config.ini")],
        cwd=str(ROOT), stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-f9 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-f9 20s 内未就绪，见 {WORK / 'server.log'}")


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


# ---------------------------------------------------------------- 浏览器辅助


def new_context(browser, xff: str):
    return browser.new_context(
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


# ---------------------------------------------------------------- 用例


async def case_ab(browser) -> None:
    """A/B：user01 上传非视频 / 35MB 视频，具体失败原因不得被通用文案覆盖。"""
    ctx = await new_context(browser, "10.79.0.1")
    page = await ctx.new_page()
    try:
        await login(page, "user01")
        await page.goto(BASE + "/#/publish", wait_until="domcontentloaded")
        await page.wait_for_selector("#publishForm", timeout=20000)

        note = WORK / "f9-note.txt"
        note.write_text("F9 not a video", encoding="utf-8")
        await page.set_input_files("#fileInput", str(note))
        await page.wait_for_timeout(500)
        text = (await page.locator("#publishNotice").inner_text()).strip()
        check("A 非视频上传提示具体原因", "请选择视频文件（video/*）" in text,
              f"notice={text[:60]}")

        big = make_big_file(35)
        await page.set_input_files("#fileInput", str(big))
        await page.wait_for_timeout(600)
        text = (await page.locator("#publishNotice").inner_text()).strip()
        check("B 35MB 上传提示超限", "文件超过 30 MB" in text, f"notice={text[:60]}")
    finally:
        await ctx.close()


async def case_c(browser) -> None:
    """C：游客点举报 → 跳登录页且「请先登录」在页面可见（不是被清掉的 toast）。"""
    ctx = await new_context(browser, "10.79.1.1")
    page = await ctx.new_page()
    try:
        await page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
        await page.wait_for_selector(".video-card a.cover", timeout=20000)
        href = await page.locator(".video-card a.cover").first.get_attribute("href")
        if not href:
            check("C 未登录点举报：登录页显示请先登录", False, "feed 里取不到视频链接")
            return
        await page.goto(BASE + "/" + href, wait_until="domcontentloaded")
        await page.wait_for_selector(".detail-title", timeout=20000)
        await page.click("[data-action='report'][data-type='video']")
        await page.wait_for_timeout(900)
        body = await page.evaluate("() => document.body.innerText")
        url = page.url
        ok = url.endswith("#/login") and "请先登录" in body
        check("C 未登录点举报：登录页显示请先登录", ok,
              f"url_tail={url.rsplit('/', 1)[-1]} body_has={'请先登录' in body}")
    finally:
        await ctx.close()


async def case_d(browser) -> None:
    """D：user01 开播，主播端在线数必须带「人」单位。"""
    ctx = await new_context(browser, "10.79.2.1")
    page = await ctx.new_page()
    try:
        await login(page, "user01")
        await page.goto(BASE + "/#/live", wait_until="domcontentloaded")
        await page.wait_for_selector("[data-action='live-start']", timeout=20000)
        await page.fill("#liveTitle", f"F9 在线数验证 {int(time.time())}")
        await page.click("[data-action='live-start']")
        await page.wait_for_selector("#liveViewers", timeout=20000)
        await page.wait_for_timeout(600)
        viewers = (await page.locator("#liveViewers").inner_text()).strip()
        ok = "人" in viewers and any(ch.isdigit() for ch in viewers)
        check("D 直播间在线数带「人」单位", ok, f"viewers={viewers}")
        with contextlib.suppress(Exception):
            await page.click("[data-action='live-end']")
            await page.wait_for_timeout(500)
    finally:
        await ctx.close()


async def run_cases() -> None:
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(
            headless=True, args=["--no-sandbox", "--hide-scrollbars"])
        try:
            await case_ab(browser)
            await case_c(browser)
            await case_d(browser)
        finally:
            await browser.close()


def main() -> int:
    stop_previous()
    if not port_free():
        print(f"FAIL 端口 {PORT} 已被其他进程占用（非本脚本实例），拒绝启动。")
        return 1
    binary = prepare()
    proc = None
    try:
        proc = start_service(binary)
        asyncio.run(run_cases())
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
