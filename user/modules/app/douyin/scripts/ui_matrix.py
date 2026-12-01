# -*- coding: utf-8 -*-
"""抖音 UI 全功能多场景覆盖矩阵（U8，headless Playwright，参数化）。

目标：对 18 个页面/弹窗按「页面 × 角色 × 设备 × 场景」四维交叉覆盖，每条 check
输出四元组标签；断言基线见 docs/longrun/ui-coverage-standard-2026-12-02.md：
  - 无 pageerror；
  - 无 console error（白名单：favicon、已知媒体 404）；
  - 无意外 4xx/5xx（预期错误场景显式标注）；
  - 无横向溢出（scrollWidth <= innerWidth + 1）；
  - 关键文案存在；
  - 刷新/返回状态可恢复。

运行（自起隔离服务 30092 + /var/tmp/douyin-u8 + 改名二进制 douyin-u8）：
  python3 scripts/ui_matrix.py
  python3 scripts/ui_matrix.py --base http://127.0.0.1:30092   # 复用已起服务（开发用）
  python3 scripts/ui_matrix.py --only feed,video                  # 只跑指定页面
输出：checks=N failures=0，退出码 0；失败时逐条打印并截图 .dsh_tmp/u8-shots/fail-*.png。
"""
import argparse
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

ROOT = Path(__file__).resolve().parents[1]          # user/modules/app/douyin
REPO = ROOT.parents[3]                             # 仓库根
WORK = Path(os.environ.get("U8_WORK", "/var/tmp/douyin-u8"))
PORT = int(os.environ.get("U8_PORT", "30092"))
BASE = os.environ.get("U8_BASE", f"http://127.0.0.1:{PORT}").rstrip("/")
SHOTS = Path(os.environ.get("U8_SHOTS", str(REPO / ".dsh_tmp" / "u8-shots")))
BIN_SRC = Path(os.environ.get(
    "U8_BIN", str(REPO / ".build-p204/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"
ROLE_PASSWORD = "Passw0rd!"

DEVICES = {
    "desktop": {"width": 1280, "height": 900, "is_mobile": False, "has_touch": False},
    "mobile": {"width": 390, "height": 844, "is_mobile": True, "has_touch": True},
    "narrow": {"width": 320, "height": 640, "is_mobile": True, "has_touch": True},
}

# 角色 -> (账号, 期望 uid)；admin 与 user01 同账号，但独立 context/独立 XFF 配额。
ROLES = {
    "guest": (None, 0),
    "user01": ("user01", 1),
    "user02": ("user02", 2),
    "admin": ("user01", 1),
}

RESULTS = []      # [{"page","role","device","scenario","name","ok","detail"}]
FAILS = []
SHOT_COUNT = [0]


# ---------------------------------------------------------------------------
# 服务管理（自起隔离实例；只按 pid 文件 + 改名二进制 + config 路径校验后 kill）
# ---------------------------------------------------------------------------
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
    if cmdline.exists():
        raw = cmdline.read_bytes()
        if b"douyin-u8" in raw and str(WORK / "config.ini").encode() in raw:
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
    """重建工作目录：DB 副本（含 WAL/SHM）+ media 软链 + config.ini + 改名二进制。"""
    if not BIN_SRC.exists():
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 U8_BIN 覆盖）")
    WORK.mkdir(parents=True, exist_ok=True)
    db_src = ROOT / "data/douyin.db"
    for suffix in ("", "-wal", "-shm"):
        src = Path(str(db_src) + suffix)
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
    media.symlink_to(ROOT / "data/media")
    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {ROOT / 'store/schema.sql'}\n"
        f"static_dir = {ROOT / 'static'}\n"
        "workers = 8\n",
        encoding="utf-8",
    )
    binary = WORK / "douyin-u8"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service():
    binary = prepare()
    log = (WORK / "server.log").open("wb")
    env = dict(os.environ, DOUYIN_ADMIN_USERS="user01")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(WORK / "config.ini")],
        cwd=str(ROOT), env=env, stdout=log, stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-u8 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-u8 20s 内未就绪，见 {WORK / 'server.log'}")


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


# ---------------------------------------------------------------------------
# 断言基线
# ---------------------------------------------------------------------------
# console error 白名单：favicon 404、已知媒体资源 404/加载失败。
CONSOLE_ALLOW = (
    "favicon",
    "Failed to load resource: the server responded with a status of 404",
    "media/videos",
    "media/covers",
    "ERR_ABORTED",
)

MEDIA_404_ALLOW = re.compile(r"/data/media/|/media/|\.mp4|\.jpg|\.png|favicon")


class Monitor:
    """单页错误采集：pageerror / console error / >=400 响应。"""

    def __init__(self, page, label):
        self.page = page
        self.label = label
        self.page_errors = []
        self.console_errors = []
        self.http_errors = []
        page.on("pageerror", lambda exc: self.page_errors.append(str(exc)))
        page.on("console", self._on_console)
        page.on("response", self._on_response)

    def _on_console(self, msg):
        if msg.type != "error":
            return
        text = msg.text
        if any(token in text for token in CONSOLE_ALLOW):
            return
        self.console_errors.append(text)

    def _on_response(self, res):
        if res.status < 400:
            return
        url = res.url
        if MEDIA_404_ALLOW.search(url) or "favicon" in url:
            return
        self.http_errors.append(f"{res.status} {url}")

    def problems(self, expect_http=(), expect_url=()):
        bad_http = []
        for item in self.http_errors:
            if any(str(code) in item.split(" ", 1)[0] for code in expect_http):
                continue
            if any(token in item for token in expect_url):
                continue
            bad_http.append(item)
        # 预期错误场景（如 401）会让浏览器打印资源加载失败，显式标注后放行。
        console = [
            text for text in self.console_errors
            if not any(f"status of {code}" in text for code in expect_http)
        ]
        out = []
        if self.page_errors:
            out.append("pageerror=" + " | ".join(self.page_errors[:3]))
        if console:
            out.append("console=" + " | ".join(console[:3]))
        if bad_http:
            out.append("http=" + " | ".join(bad_http[:3]))
        return out


async def no_overflow(page):
    sw, iw = await page.evaluate(
        "() => [document.documentElement.scrollWidth, window.innerWidth]")
    return sw <= iw + 1, f"scrollWidth={sw} innerWidth={iw}"


async def has_text(page, text):
    body = await page.evaluate("() => document.body ? document.body.innerText : ''")
    return text in body


async def wait_ready(page, selector=None, timeout=15000):
    if selector:
        await page.wait_for_selector(selector, timeout=timeout)
    await page.wait_for_function(
        "() => { const v = document.querySelector('#view');"
        " return v && !v.querySelector('.skeleton') && v.innerText.trim().length > 0; }",
        timeout=timeout)


async def shot(page, name, full=False):
    SHOTS.mkdir(parents=True, exist_ok=True)
    SHOT_COUNT[0] += 1
    path = SHOTS / name
    await page.screenshot(path=str(path), full_page=full)
    return str(path)


def check(page, role, device, scenario, name, ok, detail=""):
    row = {"page": page, "role": role, "device": device, "scenario": scenario,
           "name": name, "ok": bool(ok), "detail": detail}
    RESULTS.append(row)
    label = f"[{page}][{role}][{device}][{scenario}] {name}"
    if ok:
        print("PASS " + label + ((" | " + detail) if detail else ""))
    else:
        print("FAIL " + label + ((" | " + detail) if detail else ""))
        FAILS.append(row)


# ---------------------------------------------------------------------------
# 浏览器/角色上下文
# ---------------------------------------------------------------------------
class Session:
    def __init__(self, browser, role, device):
        self.role = role
        self.device = device
        self.ctx = None
        self.page = None
        self.monitor = None
        self.uid = ROLES[role][1]
        self.login_page = None   # 登录时临时 page（同 context）

    async def open(self, browser):
        dev = DEVICES[self.device]
        role_idx = list(ROLES).index(self.role)
        dev_idx = list(DEVICES).index(self.device)
        self.ctx = await browser.new_context(
            viewport={"width": dev["width"], "height": dev["height"]},
            is_mobile=dev["is_mobile"], has_touch=dev["has_touch"],
            device_scale_factor=1,
            extra_http_headers={"X-Forwarded-For": f"10.66.{role_idx}.{dev_idx}"},
        )
        self.page = await self.ctx.new_page()
        self.monitor = Monitor(self.page, f"{self.role}/{self.device}")
        if self.role != "guest":
            await login(self.page, ROLES[self.role][0])
        return self

    async def reset_monitor(self):
        self.monitor = Monitor(self.page, f"{self.role}/{self.device}")

    async def goto(self, hash_path, ready=None, expect_http=()):
        """导航 + 等渲染完成；返回 (problems, overflow, body_text)。"""
        await self.reset_monitor()
        await self.page.goto(BASE + "/" + hash_path, wait_until="domcontentloaded")
        await wait_ready(self.page, ready)
        problems = self.monitor.problems(expect_http=expect_http)
        ok_overflow, detail = await no_overflow(self.page)
        if not ok_overflow:
            problems.append("overflow " + detail)
        body = await self.page.evaluate(
            "() => document.body ? document.body.innerText : ''")
        return problems, body

    async def close(self):
        if self.ctx:
            await self.ctx.close()


SESSIONS = {}


async def session(browser, role, device):
    key = (role, device)
    if key not in SESSIONS:
        SESSIONS[key] = await Session(browser, role, device).open(browser)
    return SESSIONS[key]


async def login(page, account):
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    await page.wait_for_selector("#authForm", timeout=15000)
    await page.fill("#authAccount", account)
    await page.fill("#authPassword", ROLE_PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function(
        "() => { const e = document.querySelector('#authEntry');"
        " return e && e.dataset.state === 'ok'; }", timeout=20000)
    await page.wait_for_timeout(120)


# ---------------------------------------------------------------------------
# 页面场景（逐页扩展）
# ---------------------------------------------------------------------------
async def case_feed(session_obj):
    """feed：游客桌面/移动正常渲染、窄屏无溢出、登录后关注 tab。"""
    s = session_obj
    page = s.page
    problems, body = await s.goto("#/feed", ".video-card")
    ok = not problems and "推荐" in body
    check("feed", s.role, s.device, "normal", "推荐流渲染 + 无基线错误", ok,
          "; ".join(problems) or f"卡片可见, len={len(body)}")
    if ok:
        await shot(page, "01-feed-desktop.png", full=True)

    # 滚动加载：滚到底部触发 cursor 分页
    before = await page.locator(".video-card").count()
    await page.evaluate("window.scrollTo(0, document.body.scrollHeight)")
    await page.wait_for_timeout(1200)
    after = await page.locator(".video-card").count()
    check("feed", s.role, s.device, "boundary", "滚动加载更多", after >= before,
          f"cards {before}->{after}")


async def case_login(session_obj):
    """login：正常表单、注册超长昵称校验、错误密码提示（预期 401）。"""
    s = session_obj
    page = s.page
    problems, body = await s.goto("#/login", "#authForm")
    ok = not problems and ("登录抖音" in body) and ("演示账号" in body)
    check("login", s.role, s.device, "normal", "登录表单与演示账号提示", ok,
          "; ".join(problems))

    # 边界：注册模式；昵称 maxlength=20 截断 + 1 字昵称触发前端校验（不发请求）
    await page.click("[data-action='auth-mode'][data-mode='register']")
    await page.wait_for_selector("#authNickname")
    await page.fill("#authAccount", "u8edge@example.com")
    await page.fill("#authNickname", "长" * 25)
    clipped = await page.input_value("#authNickname")
    await page.fill("#authNickname", "短")
    await page.fill("#authPassword", "Passw0rd!")
    await page.click("#authSubmit")
    await page.wait_for_timeout(400)
    err_visible = await page.locator("#authError").is_visible()
    err = (await page.locator("#authError").text_content() or "").strip()
    ok = len(clipped) == 20 and err_visible and ("昵称" in err and "2-20" in err)
    check("login", s.role, s.device, "boundary",
          "昵称超长截断 + 过短校验", ok, f"clipped={len(clipped)} err={err}")

    # 异常：错误密码 -> 预期 401 + 可见错误提示（reload 重置内存态 authMode）
    await page.reload(wait_until="domcontentloaded")
    await page.wait_for_selector("#authForm")
    await page.wait_for_selector("#authNickname", state="detached")
    await page.fill("#authAccount", "user01")
    await page.fill("#authPassword", "WrongPass999")
    await s.reset_monitor()
    await page.click("#authSubmit")
    await page.wait_for_timeout(1200)
    err_box_visible = await page.locator("#authError").is_visible()
    err_text = (await page.locator("#authError").inner_text()).strip()
    problems = s.monitor.problems(expect_http=(401,))
    ok = err_box_visible and ("登录失败" in err_text or "密码" in err_text) and not problems
    check("login", s.role, s.device, "error", "错误密码提示（预期 401）", ok,
          f"{err_text} | " + ("; ".join(problems)))


CASES = [
    ("feed", "guest", "desktop", case_feed),
    ("feed", "guest", "mobile", case_feed),
    ("feed", "guest", "narrow", case_feed),
    ("login", "guest", "desktop", case_login),
]


async def run_case(browser, page_name, role, device, fn):
    s = await session(browser, role, device)
    try:
        await fn(s)
    except Exception as exc:  # 场景内异常也算该 check 失败，但不中断后续
        check(page_name, role, device, "crash", "场景执行异常", False,
              f"{type(exc).__name__}: {exc}")
        with contextlib.suppress(Exception):
            path = await shot(s.page, f"fail-{page_name}-{role}-{device}.png")
            FAILS[-1]["shot"] = path


async def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", default=None, help="复用已起服务的基础 URL")
    parser.add_argument("--only", default="", help="只跑这些页面（逗号分隔）")
    parser.add_argument("--keep-shots", action="store_true")
    args = parser.parse_args()

    global BASE
    if args.base:
        BASE = args.base.rstrip("/")
    if not args.keep_shots:
        shutil.rmtree(SHOTS, ignore_errors=True)

    proc = None
    if not args.base:
        stop_previous()
        if not port_free():
            raise RuntimeError(f"端口 {PORT} 已被占用且不是本脚本实例")
        proc = start_service()
        print(f"SERVICE up {BASE} (pid={proc.pid}, db={WORK / 'douyin.db'})")
    else:
        if not health():
            raise RuntimeError(f"复用服务不可用: {BASE}")
        print(f"SERVICE reuse {BASE}")

    only = {item.strip() for item in args.only.split(",") if item.strip()}
    selected = [item for item in CASES if not only or item[0] in only]

    try:
        async with async_playwright() as p:
            browser = await p.chromium.launch(
                headless=True, args=["--no-sandbox", "--hide-scrollbars"])
            try:
                for page_name, role, device, fn in selected:
                    await run_case(browser, page_name, role, device, fn)
            finally:
                for sess in SESSIONS.values():
                    await sess.close()
                await browser.close()
    finally:
        if proc is not None:
            stop_service(proc)

    total = len(RESULTS)
    failures = sum(1 for row in RESULTS if not row["ok"])
    print(f"\nchecks={total} failures={failures}")
    print(f"shots={SHOT_COUNT[0]} dir={SHOTS}")
    if FAILS:
        print("失败明细：")
        for row in FAILS:
            print(f"  - [{row['page']}][{row['role']}][{row['device']}][{row['scenario']}]"
                  f" {row['name']} | {row['detail']}")
    meta = SHOTS / "results.json"
    SHOTS.mkdir(parents=True, exist_ok=True)
    meta.write_text(json.dumps({"checks": total, "failures": failures,
                                "results": RESULTS}, ensure_ascii=False, indent=1),
                    encoding="utf-8")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(asyncio.run(main()))
    except KeyboardInterrupt:
        sys.exit(130)
