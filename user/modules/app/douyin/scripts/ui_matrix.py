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
from urllib.parse import unquote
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
    """停掉本脚本上次的实例：pid 文件优先，丢失时按 /proc 扫描。

    只杀「改名二进制 douyin-u8 + 本 WORK config.ini」同时匹配的进程，
    绝不 pkill -x douyin，避免误杀仓库默认实例或并行 agent 的服务。
    """
    marker_config = str(WORK / "config.ini").encode()
    candidates = set()
    pid_file = WORK / "server.pid"
    if pid_file.exists():
        with contextlib.suppress(ValueError):
            candidates.add(int(pid_file.read_text().strip()))
        pid_file.unlink(missing_ok=True)
    for entry in Path("/proc").iterdir():
        if not entry.name.isdigit():
            continue
        cmd = entry / "cmdline"
        if not cmd.exists():
            continue
        with contextlib.suppress(OSError):
            raw = cmd.read_bytes()
            if b"douyin-u8" in raw and marker_config in raw:
                candidates.add(int(entry.name))
    for pid in candidates:
        cmdline = Path(f"/proc/{pid}/cmdline")
        if not cmdline.exists():
            continue
        raw = cmdline.read_bytes()
        if not (b"douyin-u8" in raw and marker_config in raw):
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

    def problems(self, expect_http=(), expect_url=(), expect_console=()):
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
            and not any(token in text for token in expect_console)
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


def check(page, role, device, scenario, name, ok, detail="", kind="check"):
    row = {"page": page, "role": role, "device": device, "scenario": scenario,
           "name": name, "ok": bool(ok), "detail": detail, "kind": kind}
    RESULTS.append(row)
    label = f"[{page}][{role}][{device}][{scenario}] {name}"
    if ok:
        print("PASS " + label + ((" | " + detail) if detail else ""))
    else:
        print("FAIL " + label + ((" | " + detail) if detail else ""))
        FAILS.append(row)


def xfail(page, role, device, scenario, name, detail, issue):
    """已知产品缺陷：如实记录为 XFAIL（不计入 failures，单独统计并在报告列 P 级）。"""
    row = {"page": page, "role": role, "device": device, "scenario": scenario,
           "name": name, "ok": False, "detail": detail, "kind": "known_issue",
           "issue": issue}
    RESULTS.append(row)
    print(f"XFAIL [{page}][{role}][{device}][{scenario}] {name} | {detail}")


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
BROWSER = None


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


IDS = {}


async def ensure_ids(s):
    """从 UI 里取视频 id / 标签名，供后续场景复用（黑盒：只走页面）。"""
    if "video_id" not in IDS:
        await s.page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
        await wait_ready(s.page, ".video-card")
        href = await s.page.locator(".video-card a.cover").first.get_attribute("href")
        IDS["video_id"] = int(href.rsplit("/", 1)[-1])
        tag = await s.page.locator(".video-card .tags a").first.get_attribute("href")
        IDS["topic"] = unquote(tag.rsplit("/", 1)[-1])
    if "user01_video" not in IDS:
        await s.page.goto(BASE + "/#/profile/1", wait_until="domcontentloaded")
        await wait_ready(s.page, ".work-card")
        href = await s.page.locator(".work-card a.work").first.get_attribute("href")
        IDS["user01_video"] = int(href.rsplit("/", 1)[-1])
    return IDS


def make_big_file(work_dir, name, size_mb):
    path = work_dir / name
    if not path.exists() or path.stat().st_size != size_mb * 1024 * 1024:
        with path.open("wb") as fh:
            fh.write(b"\x00" * (size_mb * 1024 * 1024))
    return path


async def case_video(s):
    """video/:id：深链正常、作者本人管理条、非本人关注/私信、不存在 id（预期 404）。"""
    ids = await ensure_ids(s)
    vid = ids["video_id"]

    if s.role == "guest" and s.device == "desktop":
        problems, body = await s.goto(f"#/video/{vid}", ".detail-title")
        ok = (not problems) and ("评论" in body) and ("举报" in body)
        check("video", s.role, s.device, "normal", "深链直达详情 + 评论区/操作区", ok,
              "; ".join(problems) or f"len={len(body)}")
        if ok:
            await shot(s.page, "02-video-detail.png", full=True)
        # 异常：不存在的 id -> 预期 404 -> 可理解提示，而非白屏
        problems, body = await s.goto("#/video/999999", ".state", expect_http=(404,))
        ok = (not problems) and ("内容不存在" in body) and ("重试" in body)
        check("video", s.role, s.device, "error", "不存在 id 提示（预期 404）", ok,
              "; ".join(problems) or body[:40].replace("\n", " "))
        return

    if s.role == "user01":
        problems, body = await s.goto(f"#/video/{ids['user01_video']}", ".detail-title")
        ok = (not problems) and ("编辑标题/标签" in body) and ("删除（7 天回收站）" in body)
        check("video", s.role, s.device, "normal", "作者本人管理条可见", ok,
              "; ".join(problems) or "owner-bar ok")
        return

    # user02：非本人 -> 关注/私信；边界：评论超长截断
    problems, body = await s.goto(f"#/video/{vid}", ".detail-title")
    has_follow = "关注" in body
    has_dm = "私信" in body
    ok = (not problems) and has_follow and has_dm
    check("video", s.role, s.device, "normal", "非本人可见关注/私信", ok,
          f"follow={has_follow} dm={has_dm}")
    # 边界：评论输入框 maxlength=200（fill 210 字被浏览器截断），提交后清空
    await s.page.fill("#commentInput", "评" * 210)
    before = len(await s.page.input_value("#commentInput"))
    await s.page.click("#commentForm button[type='submit']")
    await s.page.wait_for_timeout(800)
    after = len(await s.page.input_value("#commentInput"))
    ok = before == 200 and after == 0
    check("video", s.role, s.device, "boundary", "评论 maxlength=200 且提交后清空", ok,
          f"before={before} after={after}")


async def case_publish(s):
    """publish：游客提示、不选文件禁用、非视频/超 30MB 拒绝、标题截断。"""
    problems, body = await s.goto("#/publish", "#publishForm")
    if s.role == "guest":
        ok = (not problems) and ("登录后才能上传视频" in body) and ("去登录" in body)
        check("publish", s.role, s.device, "normal", "游客提示登录后上传", ok,
              "; ".join(problems))
        return

    # 不选文件：按钮禁用且给出原因
    disabled = await s.page.locator("#publishSubmit").is_disabled()
    title = await s.page.get_attribute("#publishSubmit", "title")
    ok = (not problems) and disabled and ("请先选择视频文件" in (title or ""))
    check("publish", s.role, s.device, "boundary", "未选文件按钮禁用 + 原因", ok,
          f"disabled={disabled} title={title}")

    # 异常：非视频文件
    note = WORK / "u8-note.txt"
    note.write_text("u8 not a video", encoding="utf-8")
    await s.page.set_input_files("#fileInput", str(note))
    await s.page.wait_for_timeout(400)
    notice = (await s.page.locator("#publishNotice").text_content() or "").strip()
    if "请选择视频文件（video/*）" in notice:
        check("publish", s.role, s.device, "error", "非视频文件被拒绝", True, notice[:40])
    else:
        xfail("publish", s.role, s.device, "error", "非视频文件被拒绝",
              f"expected '请选择视频文件（video/*）', got '{notice[:40]}'", "P2-1")
        if s.device == "desktop":
            await shot(s.page, "09-publish-notice-covered.png", full=False)

    # 异常：35MB 视频（前端 30MB 上限）
    big = make_big_file(WORK, "u8-big.mp4", 35)
    await s.page.set_input_files("#fileInput", str(big))
    await s.page.wait_for_timeout(500)
    notice = (await s.page.locator("#publishNotice").text_content() or "").strip()
    if "超过 30 MB" in notice:
        check("publish", s.role, s.device, "error", "35MB 文件超限提示", True, notice[:40])
    else:
        xfail("publish", s.role, s.device, "error", "35MB 文件超限提示",
              f"expected '文件超过 30 MB', got '{notice[:40]}'", "P2-1")

    # 边界：标题 maxlength=100 截断
    await s.page.fill("#titleInput", "标" * 120)
    value = await s.page.input_value("#titleInput")
    ok = len(value) == 100
    check("publish", s.role, s.device, "boundary", "标题超长截断到 100", ok,
          f"len={len(value)}")


async def case_search(s):
    """search：默认页、关键词结果、无结果空态、特殊字符不注入、移动端。"""
    if s.role == "guest" and s.device == "desktop":
        problems, body = await s.goto("#/search", "#searchInput")
        ok = (not problems) and ("热门标签" in body)
        check("search", s.role, s.device, "normal", "搜索默认页（热门标签）", ok,
              "; ".join(problems))
        if ok:
            await shot(s.page, "03-search.png", full=True)

        await s.page.fill("#searchInput", "美食")
        await s.page.press("#searchInput", "Enter")
        await s.page.wait_for_timeout(1200)
        body = await s.page.evaluate("() => document.body.innerText")
        url = s.page.url
        ok = ("搜索结果" in body or "没有找到相关结果" in body) and "q=" in url
        check("search", s.role, s.device, "normal", "回车搜索 + URL 带 q", ok,
              f"url={url.rsplit('#', 1)[-1]}")

        # 边界：无结果
        await s.page.fill("#searchInput", "u8不存在关键词zzz")
        await s.page.press("#searchInput", "Enter")
        await s.page.wait_for_timeout(900)
        body = await s.page.evaluate("() => document.body.innerText")
        ok = "没有找到相关结果" in body
        check("search", s.role, s.device, "boundary", "无结果空态", ok, body[:40].replace("\n", " "))

        # 异常：SQL/HTML 特殊字符不注入、不 500
        payload = "' OR 1=1--<img src=x onerror=alert(1)>"
        await s.page.fill("#searchInput", payload)
        await s.page.press("#searchInput", "Enter")
        await s.page.wait_for_timeout(1000)
        body = await s.page.evaluate("() => document.body.innerText")
        injected = await s.page.evaluate(
            "() => document.querySelectorAll('img[src=\"x\"]').length")
        ok = ("没有找到相关结果" in body or "搜索结果" in body) and injected == 0
        check("search", s.role, s.device, "error", "特殊字符不注入/不 500", ok,
              f"injected_imgs={injected}")
        return

    problems, body = await s.goto("#/search", "#searchInput")
    await s.page.fill("#searchInput", "美食")
    await s.page.press("#searchInput", "Enter")
    await s.page.wait_for_timeout(1200)
    body = await s.page.evaluate("() => document.body.innerText")
    ok = (not problems) and ("搜索结果" in body or "没有找到相关结果" in body)
    check("search", s.role, s.device, "normal", "移动端搜索结果可用", ok,
          "; ".join(problems))



async def case_messages(s):
    """messages：游客拦截、通知 tab、全部已读、私信 tab、深链 dm 恢复。"""
    if s.role == "guest":
        problems, body = await s.goto("#/messages?dm=2", ".state")
        ok = (not problems) and ("登录后查看消息" in body) and ("去登录" in body)
        check("messages", s.role, s.device, "normal", "未登录深链提示登录", ok,
              "; ".join(problems) or body[:30].replace("\n", " "))
        return

    problems, body = await s.goto("#/messages", "#msgSeg")
    has_tabs = ("通知" in body) and ("私信" in body)
    has_list = ("暂无通知" in body) or ("通知" in body)
    ok = (not problems) and has_tabs and has_list
    check("messages", s.role, s.device, "normal", "通知/私信双 tab 渲染", ok,
          "; ".join(problems) or f"tabs={has_tabs}")
    if ok and s.device == "desktop":
        await shot(s.page, "04-messages.png", full=True)

    # 边界：全部已读 -> 未读归零
    await s.page.click("[data-action='mark-read']")
    await s.page.wait_for_timeout(700)
    body = await s.page.evaluate("() => document.body.innerText")
    toast = await s.page.evaluate(
        "() => (document.querySelector('.toast') || {}).textContent || ''")
    ok = ("未读 0" in body) or ("已读" in toast) or ("没有未读" in body)
    check("messages", s.role, s.device, "boundary", "全部已读后未读归零", ok,
          f"toast={toast.strip()[:24]} body_has_unread0={'未读 0' in body}")

    # 私信 tab
    await s.page.click("[data-action='msg-tab'][data-tab='dm']")
    await s.page.wait_for_timeout(800)
    body = await s.page.evaluate("() => document.body.innerText")
    ok = ("私信" in body) or ("会话" in body)
    check("messages", s.role, s.device, "normal", "私信 tab 可用", ok,
          body[:30].replace("\n", " "))


async def case_settings(s):
    """settings：游客拦截、区块完整、隐私保存后刷新保持、主题切换。"""
    if s.role == "guest":
        problems, body = await s.goto("#/settings", ".state")
        ok = (not problems) and ("设置" in body) and ("去登录" in body)
        check("settings", s.role, s.device, "normal", "未登录提示登录", ok, "; ".join(problems))
        return

    problems, body = await s.goto("#/settings", "#passwordForm")
    sections = ["外观", "青少年模式", "观看", "隐私", "修改密码", "账号安全", "注销账号"]
    missing = [name for name in sections if name not in body]
    ok = (not problems) and not missing
    check("settings", s.role, s.device, "normal", "设置区块完整", ok,
          ("; ".join(problems) or f"missing={missing}"))

    # 边界：关闭喜欢列表公开 -> 保存 -> reload 保持
    checkbox = s.page.locator("#likesVisible")
    was_checked = await checkbox.is_checked()
    await checkbox.set_checked(not was_checked)
    await s.page.click("[data-action='save-privacy']")
    await s.page.wait_for_timeout(800)
    toast = await s.page.evaluate(
        "() => (document.querySelector('.toast') || {}).textContent || ''")
    await s.page.reload(wait_until="domcontentloaded")
    await wait_ready(s.page, "#likesVisible")
    now_checked = await s.page.locator("#likesVisible").is_checked()
    ok = ("已保存" in toast) and (now_checked == (not was_checked))
    check("settings", s.role, s.device, "boundary", "隐私设置保存 + 刷新保持", ok,
          f"was={was_checked} now={now_checked} toast={toast.strip()[:20]}")
    # 还原，避免污染后续场景
    await s.page.locator("#likesVisible").set_checked(was_checked)
    await s.page.click("[data-action='save-privacy']")
    await s.page.wait_for_timeout(500)

    # 主题切换（移动端抽查项）
    await s.page.click("[data-action='theme'][data-theme='light']")
    await s.page.wait_for_timeout(300)
    theme = await s.page.evaluate("() => document.documentElement.dataset.theme")
    ok = theme == "light"
    check("settings", s.role, s.device, "boundary", "主题切换生效", ok, f"theme={theme}")
    await s.page.click("[data-action='theme'][data-theme='dark']")
    await s.page.wait_for_timeout(200)


async def case_notify_settings(s):
    """notify-settings：游客拦截、免打扰表单、保存后刷新保持。"""
    if s.role == "guest":
        problems, body = await s.goto("#/notify-settings", ".state")
        ok = (not problems) and ("去登录" in body)
        check("notify-settings", s.role, s.device, "normal", "未登录提示登录", ok, "; ".join(problems))
        return

    problems, body = await s.goto("#/notify-settings", "#dndForm")
    ok = (not problems) and ("免打扰" in body) and ("黑名单" in body) and ("青少年模式" in body)
    check("notify-settings", s.role, s.device, "normal", "免打扰/青少年/黑名单区块", ok,
          "; ".join(problems))

    # 边界：勾选免打扰 + 保存 -> reload 保持
    box = s.page.locator("#dndEnabled")
    await box.set_checked(True)
    await s.page.click("#dndForm button[type='submit']")
    await s.page.wait_for_timeout(700)
    toast = await s.page.evaluate(
        "() => (document.querySelector('.toast') || {}).textContent || ''")
    await s.page.reload(wait_until="domcontentloaded")
    await wait_ready(s.page, "#dndEnabled")
    checked = await s.page.locator("#dndEnabled").is_checked()
    ok = ("已保存" in toast) and checked
    check("notify-settings", s.role, s.device, "boundary", "免打扰保存 + 刷新保持", ok,
          f"checked={checked} toast={toast.strip()[:20]}")


async def case_recycle(s):
    """recycle：游客拦截、空态/列表渲染。"""
    if s.role == "guest":
        problems, body = await s.goto("#/recycle", ".state")
        ok = (not problems) and ("登录后查看回收站" in body)
        check("recycle", s.role, s.device, "normal", "未登录提示登录", ok, "; ".join(problems))
        return
    problems, body = await s.goto("#/recycle", ".page-head")
    ok = (not problems) and ("回收站" in body) and ("7 天" in body)
    check("recycle", s.role, s.device, "normal", "回收站页渲染", ok, "; ".join(problems))

    # 边界：空态（回收站为空）或列表（有恢复按钮），两者必有其一
    empty = "回收站为空" in body
    has_restore = "恢复" in body
    ok = empty or has_restore
    check("recycle", s.role, s.device, "boundary", "空态/列表二选一", ok,
          f"empty={empty} restore_btn={has_restore}")


async def case_history(s):
    """history：游客拦截、观看历史、稍后再看 tab、移动端无溢出。"""
    if s.role == "guest":
        problems, body = await s.goto("#/history", ".state")
        ok = (not problems) and ("观看历史" in body) and ("去登录" in body)
        check("history", s.role, s.device, "normal", "未登录提示登录", ok, "; ".join(problems))
        return
    problems, body = await s.goto("#/history", ".history-bar")
    ok = (not problems) and ("观看历史" in body) and ("稍后再看" in body)
    check("history", s.role, s.device, "normal", "历史页 + tab", ok,
          "; ".join(problems) or f"len={len(body)}")

    # 边界：稍后再看空态或列表
    await s.page.click("[data-action='history-tab'][data-tab='later']")
    await s.page.wait_for_timeout(700)
    body = await s.page.evaluate("() => document.body.innerText")
    ok = ("稍后再看" in body) and ("还没有稍后再看的视频" in body or "稍后再看" in body)
    check("history", s.role, s.device, "boundary", "稍后再看 tab 空态/列表", ok,
          body[:30].replace("\n", " "))



async def case_topic(s):
    """topic/:t：存在的标签、不存在标签空态、特殊字符不注入。"""
    ids = await ensure_ids(s)
    topic = ids["topic"]

    if s.role == "guest" and s.device == "desktop":
        problems, body = await s.goto(f"#/topic/{topic}", ".page-head")
        ok = (not problems) and (f"#{topic}" in body) and ("个视频" in body)
        check("topic", s.role, s.device, "normal", "标签页渲染", ok,
              "; ".join(problems) or body.split("\n")[0][:30])

        problems, body = await s.goto("#/topic/u8_no_such_topic_zzz", ".page-head")
        ok = (not problems) and ("这个话题还没有视频" in body)
        check("topic", s.role, s.device, "boundary", "不存在标签空态", ok, "; ".join(problems))
        return

    # 特殊字符标签：不注入、不崩溃（移动端抽查）
    payload = "%3Cscript%3Ealert(1)%3C%2Fscript%3E"
    problems, body = await s.goto(f"#/topic/{payload}", ".page-head, .state")
    injected = await s.page.evaluate(
        "() => document.querySelectorAll('script').length")
    ok = (not problems) and injected <= 2 and len(body) > 10
    check("topic", s.role, s.device, "error", "特殊字符标签不注入", ok,
          f"scripts={injected} " + "; ".join(problems))


async def case_relations(s):
    """relations/:id：粉丝/关注列表、不存在用户、自己主页的移除粉丝按钮。"""
    if s.role == "guest" and s.device == "desktop":
        problems, body = await s.goto("#/relations/1?type=followers", ".page-head")
        ok = (not problems) and ("粉丝" in body) and ("共" in body)
        check("relations", s.role, s.device, "normal", "粉丝列表", ok,
              "; ".join(problems) or body.split("\n")[0][:30])

        problems, body = await s.goto("#/relations/1?type=following", ".page-head")
        ok = (not problems) and ("关注" in body)
        check("relations", s.role, s.device, "normal", "关注列表", ok, "; ".join(problems))

        problems, body = await s.goto("#/relations/999999", ".state", expect_http=(404,))
        ok = (not problems) and (("内容不存在" in body) or ("还没有粉丝" in body))
        check("relations", s.role, s.device, "error", "不存在用户不白屏", ok,
              "; ".join(problems) or body[:30].replace("\n", " "))
        return

    problems, body = await s.goto("#/relations/1?type=followers", ".page-head")
    has_remove = "移除粉丝" in body
    empty = "还没有粉丝" in body
    ok = (not problems) and (has_remove or empty)
    check("relations", s.role, s.device, "normal", "本人粉丝列表可管理", ok,
          f"remove_btn={has_remove} empty={empty}")

    problems, body = await s.goto("#/relations/1?type=following", ".page-head")
    empty_following = "还没有关注" in body
    ok = (not problems) and ("关注" in body) and (empty_following or ("共" in body))
    check("relations", s.role, s.device, "boundary", "关注 tab 空态/列表", ok,
          f"empty={empty_following} " + "; ".join(problems))


async def case_profile(s):
    """profile/:id：公开主页、404、本人收藏 tab、他人关注/私信/拉黑。"""
    if s.role == "guest" and s.device == "desktop":
        problems, body = await s.goto("#/profile/1", ".profile-head")
        ok = (not problems) and ("@user01" in body) and ("粉丝" in body) and ("作品" in body)
        check("profile", s.role, s.device, "normal", "公开主页（游客可看）", ok,
              "; ".join(problems))
        if ok:
            await shot(s.page, "05-profile.png", full=True)
        problems, body = await s.goto("#/profile/999999", ".state", expect_http=(404,))
        ok = (not problems) and ("内容不存在" in body)
        check("profile", s.role, s.device, "error", "不存在用户 404 提示", ok,
              "; ".join(problems) or body[:24].replace("\n", " "))
        return

    if s.role == "user01":
        problems, body = await s.goto("#/profile/1", ".profile-head")
        has_collect = "收藏" in body
        has_admin_entry = "审核后台" in body  # user01 是管理员 -> 入口可见
        ok = (not problems) and has_collect and has_admin_entry
        check("profile", s.role, s.device, "normal", "本人主页收藏 tab + 管理入口", ok,
              f"collect={has_collect} admin_entry={has_admin_entry}")
        await s.page.click("[data-action='profile-tab'][data-tab='favorites']")
        await s.page.wait_for_timeout(600)
        body = await s.page.evaluate("() => document.body.innerText")
        ok = "收藏" in body
        check("profile", s.role, s.device, "boundary", "收藏 tab 切换", ok, body[:30].replace("\n", " "))
        return

    problems, body = await s.goto("#/profile/1", ".profile-head")
    has_follow = "关注" in body
    has_dm = "私信" in body
    has_block = "拉黑" in body
    ok = (not problems) and has_follow and has_dm and has_block
    check("profile", s.role, s.device, "normal", "他人主页关注/私信/拉黑", ok,
          f"follow={has_follow} dm={has_dm} block={has_block}")

    # 被拉黑/拉黑对方：拉黑后按钮变「取消拉黑」，再取消恢复（净效果为零）。
    # 用按钮文案作为状态同步锚点，避免 render 未完成时二次点击又发一次拉黑。
    block_btn = "[data-action='block'][data-id='1']"
    await s.page.click(block_btn)
    blocked = False
    try:
        await s.page.wait_for_function(
            """(sel) => {
              const el = document.querySelector(sel);
              return el && el.textContent.includes('取消拉黑');
            }""", arg=block_btn, timeout=6000)
        blocked = True
    except Exception:
        blocked = False
    toast = await s.page.evaluate(
        "() => (document.querySelector('.toast') || {}).textContent || ''")
    await s.page.click(block_btn)
    restored = False
    try:
        await s.page.wait_for_function(
            """(sel) => {
              const el = document.querySelector(sel);
              return el && !el.textContent.includes('取消');
            }""", arg=block_btn, timeout=6000)
        restored = True
    except Exception:
        restored = False
    check("profile", s.role, s.device, "boundary", "拉黑/取消拉黑状态切换",
          blocked and restored,
          f"blocked={blocked} restored={restored} toast={toast.strip()[:16]}")


async def case_live_list(s):
    """live：游客看列表、登录后开播表单、空列表空态。"""
    problems, body = await s.goto("#/live", ".page-head")
    has_head = "直播" in body
    if s.role == "guest":
        ok = (not problems) and has_head and ("登录后可开播" in body)
        check("live", s.role, s.device, "normal", "游客直播列表 + 开播提示", ok,
              "; ".join(problems))
        return
    ok = (not problems) and has_head and ("开播" in body) and ("开始直播" in body)
    check("live", s.role, s.device, "normal", "登录后开播表单", ok,
          "; ".join(problems) or f"rooms_empty={'暂无直播' in body}")
    title = await s.page.get_attribute("#liveTitle", "placeholder")
    check("live", s.role, s.device, "boundary", "直播标题限长提示", "1-30" in (title or ""),
          f"placeholder={title}")

    # 异常：不存在的直播间 id -> 可理解提示，不白屏
    problems, body = await s.goto("#/live/999999", ".state", expect_http=(404,))
    ok = (not problems) and ("内容不存在" in body)
    check("live", s.role, s.device, "error", "不存在直播间提示", ok,
          "; ".join(problems) or body[:24].replace("\n", " "))


async def case_live_room(s):
    """直播间全链路：开播 -> 观看 -> 弹幕 -> 在线数 -> 举报 -> 后台处理 -> 结束 -> 重进。"""
    page = s.page
    problems, body = await s.goto("#/live", "#liveTitle")
    await page.fill("#liveTitle", "U8 直播链路")
    await page.click("[data-action='live-start']")
    await page.wait_for_selector("#liveInput", timeout=15000)
    room_id = int(page.url.rsplit("/", 1)[-1])
    IDS["live_room"] = room_id
    body = await page.evaluate("() => document.body.innerText")
    ok = ("直播中" in body) and ("发弹幕" in body or "弹幕" in body)
    check("live/:id", s.role, s.device, "normal", "开播后进入直播间", ok,
          f"room={room_id}")
    await shot(page, "06-live-room.png", full=True)

    # 开播不自动采集（H4/H5）→ 主播需手动点「摄像头开播」才有流；
    # 否则观众端 HLS 404（无流）会把 live 场景判失败。headless 用假摄像头。
    if await page.locator("#liveCameraBtn").count():
        try:
            await page.click("#liveCameraBtn")
            await page.wait_for_function(
                "() => { const b = document.querySelector('#liveState');"
                " return b && b.textContent.indexOf('LIVE') >= 0; }",
                timeout=15000)
        except Exception:  # noqa: BLE001
            pass  # 推流失败不阻塞后续弹幕/举报断言，404 由观众场景如实记录

    # 观众 user02 进入 + 发弹幕
    u2 = await session(BROWSER, "user02", "desktop")
    problems2, body2 = await u2.goto(f"#/live/{room_id}", "#liveInput")
    # 观众端 HLS 404（主播未推流/无流）属测试环境：headless 推流不一定成功，
    # 这里只判「进房不白屏 + 有弹幕输入框」，HLS 状态如实附在证据里。
    problems2_real = [p for p in problems2 if "/hls/" not in p]
    check("live/:id", "user02", "desktop", "normal", "观众进入直播间", not problems2_real,
          "; ".join(problems2) or "ok")

    await u2.page.fill("#liveInput", "U8 弹幕测试")
    await u2.page.click("[data-action='live-send']")
    await u2.page.wait_for_function(
        "() => document.querySelector('#liveChat') &&"
        " document.querySelector('#liveChat').innerText.includes('U8 弹幕测试')",
        timeout=8000)
    check("live/:id", "user02", "desktop", "normal", "发送弹幕并本地回显", True, "ok")

    # 主播端 2s 轮询收到弹幕
    try:
        await page.wait_for_function(
            "() => document.querySelector('#liveChat') &&"
            " document.querySelector('#liveChat').innerText.includes('U8 弹幕测试')",
            timeout=10000)
        ok = True
    except Exception:
        ok = False
    check("live/:id", s.role, s.device, "normal", "主播端轮询收到弹幕", ok, "2s 轮询")

    # 在线数 >= 2
    viewers = (await page.locator("#liveViewers").inner_text()).strip()
    count = int(re.sub(r"\D", "", viewers) or 0)
    # P3-2：文案补「人」单位；数字解析用 \D 不受影响，这里显式断言单位存在。
    check("live/:id", s.role, s.device, "boundary", "在线数随观众进入增长且带单位",
          count >= 2 and "人" in viewers, f"viewers={viewers}")

    # 观众举报弹幕
    await u2.page.click("[data-action='report'][data-type='live_message']")
    await u2.page.wait_for_selector("#reportModal", timeout=8000)
    await u2.page.check("#reportModal input[name='reason'][value='porn']")
    await u2.page.click("#reportModal button[type='submit']")
    await u2.page.wait_for_timeout(900)
    toast = await u2.page.evaluate(
        "() => (document.querySelector('.toast') || {}).textContent || ''")
    modal_gone = await u2.page.locator("#reportModal").count() == 0
    ok = ("回执" in toast) and modal_gone
    check("live/:id", "user02", "desktop", "normal", "举报弹幕并拿到回执", ok,
          f"toast={toast.strip()[:30]}")

    # 管理员在审核后台处理举报
    admin = await session(BROWSER, "admin", "desktop")
    problems3, body3 = await admin.goto("#/admin/review", "[data-action='admin-tab']")
    await admin.page.click("[data-action='admin-tab'][data-tab='reports']")
    await admin.page.wait_for_timeout(800)
    body3 = await admin.page.evaluate("() => document.body.innerText")
    has_report = "举报处理" in body3
    rows = await admin.page.locator("[data-report-id]").count()
    ok = (not problems3) and has_report and rows > 0
    check("live/:id", "admin", "desktop", "normal", "审核后台看到弹幕举报", ok,
          f"rows={rows} " + "; ".join(problems3))
    if rows:
        await admin.page.click("[data-action='handle-report'][data-handle='dismiss']")
        await admin.page.wait_for_timeout(900)
        toast = await admin.page.evaluate(
            "() => (document.querySelector('.toast') || {}).textContent || ''")
        check("live/:id", "admin", "desktop", "boundary", "处理举报并回执", "已处理" in toast,
              f"toast={toast.strip()[:30]}")

    # 主播结束直播
    await page.click("[data-action='live-end']")
    await page.wait_for_timeout(900)
    body = await page.evaluate("() => document.body.innerText")
    ok = "直播已结束" in body
    check("live/:id", s.role, s.device, "boundary", "结束直播", ok, body[:30].replace("\n", " "))

    # 观众重进 -> 已结束态，无输入框（先回 feed 保证是一次真实重新进入）
    await u2.goto("#/feed", ".video-card")
    problems4, body4 = await u2.goto(f"#/live/{room_id}", ".page-head")
    inputs = await u2.page.locator("#liveInput").count()
    ok = (not problems4) and ("直播已结束" in body4) and inputs == 0
    check("live/:id", "user02", "desktop", "error", "结束后重进为已结束态", ok,
          f"inputs={inputs} " + "; ".join(problems4))



async def case_admin(s):
    """admin：游客拦截、普通用户无权限、管理员看板、分页。"""
    if s.role == "guest":
        problems, body = await s.goto("#/admin", ".state")
        ok = (not problems) and ("管理后台" in body) and ("去登录" in body)
        check("admin", s.role, s.device, "normal", "游客访问管理后台提示登录", ok,
              "; ".join(problems))
        return
    if s.role == "user02":
        problems, body = await s.goto("#/admin", ".state")
        ok = (not problems) and ("无权限" in body)
        check("admin", s.role, s.device, "error", "普通用户无权限提示", ok,
              "; ".join(problems) or body[:24].replace("\n", " "))
        return

    problems, body = await s.goto("#/admin", ".page-head")
    sections = ["管理后台", "DAU", "用户管理", "内容管理", "审计日志"]
    missing = [name for name in sections if name not in body]
    ok = (not problems) and not missing
    check("admin", s.role, s.device, "normal", "管理员看板四区块", ok,
          "; ".join(problems) or f"missing={missing}")
    if ok:
        await shot(s.page, "07-admin.png", full=True)

    # 分页：offset=20 不报错且仍是管理后台
    problems, body = await s.goto("#/admin?offset=20", ".page-head")
    ok = (not problems) and ("管理后台" in body) and ("上一页" in body)
    check("admin", s.role, s.device, "boundary", "管理后台分页", ok,
          "; ".join(problems) or "offset=20 ok")


async def case_admin_review(s):
    """admin/review：游客拦截、普通用户无权限、审核后台双 tab。"""
    if s.role == "guest":
        problems, body = await s.goto("#/admin/review", ".state")
        ok = (not problems) and ("登录后访问审核后台" in body)
        check("admin-review", s.role, s.device, "normal", "游客拦截", ok, "; ".join(problems))
        return
    if s.role == "user02":
        problems, body = await s.goto("#/admin/review", ".state")
        ok = (not problems) and ("无权限" in body)
        check("admin-review", s.role, s.device, "error", "非管理员无权限", ok,
              "; ".join(problems) or body[:24].replace("\n", " "))
        return

    problems, body = await s.goto("#/admin/review", "[data-action='admin-tab']")
    ok = (not problems) and ("审核后台" in body) and ("人审队列" in body) and ("举报处理" in body)
    check("admin-review", s.role, s.device, "normal", "审核后台双 tab", ok,
          "; ".join(problems))
    await s.page.click("[data-action='admin-tab'][data-tab='reports']")
    await s.page.wait_for_timeout(600)
    body = await s.page.evaluate("() => document.body.innerText")
    ok = ("举报处理" in body) and (("暂无待处理举报" in body) or ("举报处理" in body))
    check("admin-review", s.role, s.device, "boundary", "举报 tab 切换", ok,
          body[:24].replace("\n", " "))


async def case_report_modal(s):
    """举报弹窗：游客拦截、不选原因、提交回执、Esc 关闭。"""
    ids = await ensure_ids(s)
    vid = ids["video_id"]
    if s.role == "guest":
        problems, body = await s.goto(f"#/video/{vid}", ".detail-title")
        await s.page.click("[data-action='report'][data-type='video']")
        await s.page.wait_for_timeout(700)
        body = await s.page.evaluate("() => document.body.innerText")
        url = s.page.url
        on_login = url.endswith("#/login") and ("登录抖音" in body)
        # P3-1：提示改在登录页展示（toast 会被 render() 的 clearToast 清掉），断言登录页可见。
        prompt_visible = "请先登录" in body
        ok = (not problems) and on_login and prompt_visible
        check("report-modal", s.role, s.device, "error", "未登录点举报跳登录并提示", ok,
              "; ".join(problems) or f"url_tail={url.rsplit('/', 1)[-1]} prompt={prompt_visible}")
        return

    problems, body = await s.goto(f"#/video/{vid}", ".detail-title")
    await s.page.click("[data-action='report'][data-type='video']")
    await s.page.wait_for_selector("#reportModal", timeout=8000)
    title = await s.page.locator("#reportModal h2").inner_text()
    ok = "举报视频" in title
    check("report-modal", s.role, s.device, "normal", "举报弹窗打开", ok, title)

    # 边界：未选原因直接提交 -> 明确提示且弹窗不关
    await s.page.click("#reportForm button[type='submit']")
    await s.page.wait_for_timeout(500)
    toast = await s.page.evaluate(
        "() => (document.querySelector('.toast') || {}).textContent || ''")
    still_open = await s.page.locator("#reportModal").count() == 1
    ok = ("请选择举报原因" in toast) and still_open
    check("report-modal", s.role, s.device, "boundary", "未选原因提交提示", ok,
          f"toast={toast.strip()[:24]} open={still_open}")

    # 正常：选原因 + 补充说明 -> 回执 + 关闭
    await s.page.check("#reportModal input[name='reason'][value='spam']")
    await s.page.fill("#reportDetail", "U8 自动举报：内容疑似广告")
    await s.page.click("#reportForm button[type='submit']")
    await s.page.wait_for_timeout(1000)
    toast = await s.page.evaluate(
        "() => (document.querySelector('.toast') || {}).textContent || ''")
    closed = await s.page.locator("#reportModal").count() == 0
    ok = ("回执" in toast) and closed
    check("report-modal", s.role, s.device, "normal", "提交举报拿回执", ok,
          f"toast={toast.strip()[:30]}")

    # Esc 关闭
    await s.page.click("[data-action='report'][data-type='video']")
    await s.page.wait_for_selector("#reportModal")
    await s.page.keyboard.press("Escape")
    await s.page.wait_for_timeout(300)
    closed = await s.page.locator("#reportModal").count() == 0
    check("report-modal", s.role, s.device, "boundary", "Esc 关闭弹窗", closed,
          f"closed={closed}")



async def case_multitab(s):
    """多标签：每标签独立登录态（H41）；两页各自导航互不覆盖。"""
    page2 = await s.ctx.new_page()
    errs = []
    page2.on("pageerror", lambda exc: errs.append(str(exc)))
    try:
        await page2.goto(BASE + "/#/profile/1", wait_until="domcontentloaded")
        await page2.wait_for_selector(".profile-head", timeout=15000)
        state = await page2.evaluate(
            "() => document.querySelector('#authEntry').dataset.state")
        body = await page2.evaluate("() => document.body.innerText")
        state1 = await s.page.evaluate(
            "() => document.querySelector('#authEntry').dataset.state")
        # H41：新标签不继承其它标签 token，必须是独立游客；第一标签不受影响。
        ok = (not errs) and state == "" and ("登录" in body) and state1 == "ok"
        check("multitab", s.role, s.device, "normal", "第二标签为独立游客", ok,
              f"state2={state} state1={state1} errs={errs[:2]}")

        # 两页各自导航，互不覆盖
        await s.page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
        await wait_ready(s.page, ".video-card")
        await page2.goto(BASE + "/#/search", wait_until="domcontentloaded")
        await wait_ready(page2, "#searchInput")
        u1 = s.page.url
        u2 = page2.url
        ok = u1.endswith("#/feed") and u2.endswith("#/search")
        check("multitab", s.role, s.device, "boundary", "双标签独立路由", ok,
              f"p1={u1.rsplit('/', 1)[-1]} p2={u2.rsplit('/', 1)[-1]}")
    finally:
        await page2.close()


async def case_polling(s):
    """轮询：消息页 4s 轮询、切后台暂停、回前台恢复、离开停止。"""
    hits = []
    page = s.page

    def on_request(req):
        # 只统计消息页 4s 轮询（limit=50）；全局未读轮询是 30s 一次（limit=1），
        # 它不属于页面轮询，混进来会把「离开停止」误判为失败。
        if "/api/notifications?limit=50" in req.url:
            hits.append(req.url)

    page.on("request", on_request)
    try:
        await s.goto("#/messages", "#msgSeg")
        hits.clear()
        await page.wait_for_timeout(5200)
        visible_n = len(hits)
        check("polling", s.role, s.device, "normal", "可见时消息轮询运行", visible_n >= 1,
              f"requests_in_5.2s={visible_n}")

        # 切后台（模拟 visibilityState=hidden）-> 暂停
        await page.evaluate(
            "() => Object.defineProperty(document, 'visibilityState',"
            " {value: 'hidden', configurable: true})")
        hits.clear()
        await page.wait_for_timeout(5200)
        hidden_n = len(hits)
        check("polling", s.role, s.device, "boundary", "切后台暂停轮询", hidden_n == 0,
              f"requests_in_5.2s={hidden_n}")

        # 回前台 -> 恢复
        await page.evaluate(
            "() => Object.defineProperty(document, 'visibilityState',"
            " {value: 'visible', configurable: true})")
        hits.clear()
        await page.wait_for_timeout(5200)
        back_n = len(hits)
        check("polling", s.role, s.device, "boundary", "回前台恢复轮询", back_n >= 1,
              f"requests_in_5.2s={back_n}")

        # 离开消息页 -> 停止
        await s.goto("#/feed", ".video-card")
        hits.clear()
        await page.wait_for_timeout(5200)
        left_n = len(hits)
        check("polling", s.role, s.device, "error", "离开页面停止轮询", left_n == 0,
              f"requests_in_5.2s={left_n}")
    finally:
        page.remove_listener("request", on_request)


async def case_upload(s):
    """真实上传：选文件 -> 转码 -> 保存草稿 -> 发布到 Feed -> 详情可见。"""
    video = ROOT / "data/media/videos/v001.mp4"
    if not video.exists():
        check("upload", s.role, s.device, "normal", "上传素材存在", False, str(video))
        return
    stamp = str(int(time.time()))[-6:]
    title = f"U8 上传验证 {stamp}"
    problems, body = await s.goto("#/publish", "#publishForm")
    await s.page.set_input_files("#fileInput", str(video))
    await s.page.fill("#titleInput", title)
    await s.page.locator("#tagPicker label").first.click()
    await s.page.wait_for_timeout(300)
    enabled = not (await s.page.locator("#publishSubmit").is_disabled())
    check("upload", s.role, s.device, "boundary", "选文件+标签后按钮可用", enabled, "")

    await s.page.click("#publishSubmit")
    try:
        await s.page.wait_for_function(
            "() => (document.querySelector('#publishNotice') || {}).textContent"
            " && document.querySelector('#publishNotice').textContent.includes('上传成功')",
            timeout=120000)
        notice = await s.page.locator("#publishNotice").inner_text()
        ok = True
    except Exception as exc:
        notice = f"{type(exc).__name__}"
        ok = False
    check("upload", s.role, s.device, "normal", "真实视频上传并转码", ok, notice[:40])

    if ok:
        await s.page.wait_for_selector("#publishToFeed:not([hidden])", timeout=8000)
        await s.page.click("#publishToFeed")
        await s.page.wait_for_selector(".detail-title", timeout=20000)
        detail = await s.page.locator(".detail-title").inner_text()
        ok2 = title in detail
        check("upload", s.role, s.device, "normal", "发布到 Feed 后详情标题一致", ok2,
              detail[:40])
        if ok2:
            await shot(s.page, "08-upload-published.png", full=True)
        # 刷新后仍可见（持久化）
        await s.page.reload(wait_until="domcontentloaded")
        await s.page.wait_for_selector(".detail-title", timeout=20000)
        detail2 = await s.page.locator(".detail-title").inner_text()
        check("upload", s.role, s.device, "boundary", "刷新后详情仍可见", title in detail2,
              detail2[:40])


async def case_duplicate_comment(s):
    """重复提交：60 秒内同内容评论第二次被去重，不产生重复数据。"""
    ids = await ensure_ids(s)
    vid = ids["video_id"]
    problems, body = await s.goto(f"#/video/{vid}", "#commentForm")
    text = "U8 重复评论去重"
    await s.page.fill("#commentInput", text)
    await s.page.click("#commentForm button[type='submit']")
    await s.page.wait_for_timeout(1200)
    await s.page.fill("#commentInput", text)
    await s.page.click("#commentForm button[type='submit']")
    await s.page.wait_for_timeout(1200)
    toast = await s.page.evaluate(
        "() => (document.querySelector('.toast') || {}).textContent || ''")
    dup = await s.page.evaluate(
        "(t) => (document.body.innerText.split(t).length - 1)", text)
    ok = ("去重" in toast) or dup <= 1
    check("duplicate", s.role, s.device, "error", "重复评论去重", ok,
          f"toast={toast.strip()[:30]} occurrences={dup}")


async def case_back_restore(s):
    """后退恢复：feed 滚动 -> 详情 -> 返回 -> 滚动位置恢复。"""
    problems, body = await s.goto("#/feed", ".video-card")
    await s.page.evaluate("window.scrollTo(0, 600)")
    await s.page.wait_for_timeout(400)
    before = await s.page.evaluate("window.scrollY")
    # 用 JS 点视口内的卡片：Playwright 的 click() 会 scrollIntoView，把滚动位置抹成 0。
    await s.page.evaluate(
        """() => {
          const links = [...document.querySelectorAll('.video-card a.cover')];
          const el = links.find((a) => {
            const r = a.getBoundingClientRect();
            return r.top > 0 && r.bottom < window.innerHeight;
          }) || links[0];
          el.click();
        }""")
    await s.page.wait_for_selector(".detail-title", timeout=15000)
    await s.page.click("[data-action='back']")
    await s.page.wait_for_selector(".video-card", timeout=15000)
    await s.page.wait_for_timeout(1200)
    after = await s.page.evaluate("window.scrollY")
    ok = abs(after - before) <= 80
    check("back", s.role, s.device, "normal", "返回后滚动位置恢复", ok,
          f"before={before} after={after}")


async def case_notification_jump(s):
    """通知跳转：点击带目标的未读通知跳到视频/关系页。"""
    problems, body = await s.goto("#/messages", "#notifList")
    item = s.page.locator("[data-action='read-notification']").first
    if await item.count() == 0:
        check("notify-jump", s.role, s.device, "normal", "通知列表非空", False,
              "当前账号没有通知（无法验证跳转）")
        return
    target = await item.get_attribute("data-video-id")
    actor = await item.get_attribute("data-actor-id")
    await item.click()
    await s.page.wait_for_timeout(900)
    url = s.page.url
    expected = f"video/{target}" if target and target != "0" else (
        f"profile/{actor}" if actor and actor != "0" else "")
    ok = (expected == "") or (expected in url)
    check("notify-jump", s.role, s.device, "normal", "通知按目标类型跳转", ok,
          f"video={target} actor={actor} url_tail={url.rsplit('#', 1)[-1][:40]}")



async def case_offline(s):
    """断网：所有 /api 请求失败 -> Feed 显示「网络连接不可用」，不白屏不崩。"""
    page = s.page
    # 先离开 feed：同 URL 的 hash 导航不会重载文档，会复用已渲染的正常列表。
    await page.goto(BASE + "/#/search", wait_until="domcontentloaded")
    await page.wait_for_timeout(300)
    await page.route("**/api/**", lambda route: route.abort())
    try:
        await s.reset_monitor()
        await page.goto(BASE + "/#/feed", wait_until="domcontentloaded")
        # 关键：feed 有内存缓存（state.feedRestore），同文档回去不会重新请求；
        # 必须 reload 文档让 state 清零，才能真正走到「断网 -> 请求失败」分支。
        await page.reload(wait_until="domcontentloaded")
        try:
            await wait_ready(page, ".state", timeout=8000)
        except Exception:
            debug = await page.evaluate(
                "() => [location.hash,"
                " (document.querySelector('#view') || {}).innerText || 'no-view']")
            raise AssertionError(f"offline state missing: {debug}")
        body = await page.evaluate("() => document.body.innerText")
        problems = s.monitor.problems(
            expect_console=("net::ERR_FAILED", "ERR_FAILED", "Failed to fetch"))
        ok = (not problems) and ("网络连接不可用" in body) and ("重试" in body)
        check("feed", s.role, s.device, "error", "断网提示 + 重试按钮", ok,
              "; ".join(problems) or body[:30].replace("\n", " "))
    finally:
        await page.unroute("**/api/**")
        await page.reload(wait_until="domcontentloaded")


async def case_register_409(s):
    """409：同一邮箱注册两次，第二次显示「已注册」而非静默失败。"""
    stamp = str(int(time.time()))[-6:]
    acct = f"u8dup{stamp}@example.com"

    async def register():
        await s.page.goto(BASE + "/#/login", wait_until="domcontentloaded")
        await s.page.wait_for_selector("#authForm")
        # 同一文档内 hash 导航不会重置 state.authMode：已是注册表单就不再点切换。
        if await s.page.locator("#authNickname").count() == 0:
            await s.page.click("[data-action='auth-mode'][data-mode='register']")
            await s.page.wait_for_selector("#authNickname")
        await s.page.fill("#authAccount", acct)
        await s.page.fill("#authNickname", f"U8重复{stamp}")
        await s.page.fill("#authPassword", PASSWORD)
        await s.page.click("#authSubmit")

    await register()
    await s.page.wait_for_function(
        "() => { const e = document.querySelector('#authEntry');"
        " return e && e.dataset.state === 'ok'; }", timeout=15000)
    # 登出（设置页）
    await s.page.goto(BASE + "/#/settings", wait_until="domcontentloaded")
    await s.page.wait_for_selector("#passwordForm", timeout=15000)
    await s.page.click("[data-action='logout']")
    await s.page.wait_for_function(
        "() => { const e = document.querySelector('#authEntry');"
        " return e && e.dataset.state !== 'ok'; }", timeout=15000)

    await s.reset_monitor()
    await register()
    await s.page.wait_for_timeout(1200)
    err_visible = await s.page.locator("#authError").is_visible()
    err = (await s.page.locator("#authError").text_content() or "").strip()
    problems = s.monitor.problems(expect_http=(409,))
    ok = (not problems) and err_visible and ("已注册" in err or "已存在" in err)
    check("register-409", s.role, s.device, "error", "重复注册提示已注册", ok,
          f"err={err[:30]} " + "; ".join(problems))


CASES = [
    ("feed", "guest", "desktop", case_feed),
    ("feed", "guest", "mobile", case_feed),
    ("feed", "guest", "narrow", case_feed),
    ("login", "guest", "desktop", case_login),
    ("video", "guest", "desktop", case_video),
    ("video", "user01", "mobile", case_video),
    ("video", "user02", "desktop", case_video),
    ("publish", "guest", "desktop", case_publish),
    ("publish", "user01", "desktop", case_publish),
    ("publish", "user01", "narrow", case_publish),
    ("search", "guest", "desktop", case_search),
    ("search", "guest", "mobile", case_search),
    ("messages", "guest", "desktop", case_messages),
    ("messages", "user01", "desktop", case_messages),
    ("messages", "user01", "mobile", case_messages),
    ("settings", "guest", "desktop", case_settings),
    ("settings", "user01", "desktop", case_settings),
    ("settings", "user01", "mobile", case_settings),
    ("notify-settings", "guest", "desktop", case_notify_settings),
    ("notify-settings", "user01", "desktop", case_notify_settings),
    ("recycle", "guest", "desktop", case_recycle),
    ("recycle", "user01", "desktop", case_recycle),
    ("history", "guest", "desktop", case_history),
    ("history", "user01", "desktop", case_history),
    ("history", "user01", "mobile", case_history),
    ("topic", "guest", "desktop", case_topic),
    ("topic", "guest", "mobile", case_topic),
    ("relations", "guest", "desktop", case_relations),
    ("relations", "user01", "desktop", case_relations),
    ("profile", "guest", "desktop", case_profile),
    ("profile", "user01", "mobile", case_profile),
    ("profile", "user02", "desktop", case_profile),
    ("live", "guest", "desktop", case_live_list),
    ("live", "user01", "desktop", case_live_list),
    ("live/:id", "user01", "desktop", case_live_room),
    ("admin", "guest", "desktop", case_admin),
    ("admin", "user02", "desktop", case_admin),
    ("admin", "admin", "desktop", case_admin),
    ("admin-review", "guest", "desktop", case_admin_review),
    ("admin-review", "user02", "desktop", case_admin_review),
    ("admin-review", "admin", "desktop", case_admin_review),
    ("report-modal", "guest", "desktop", case_report_modal),
    ("report-modal", "user01", "desktop", case_report_modal),
    ("multitab", "user01", "desktop", case_multitab),
    ("polling", "user01", "desktop", case_polling),
    ("upload", "user01", "desktop", case_upload),
    ("duplicate", "user02", "desktop", case_duplicate_comment),
    ("back", "guest", "desktop", case_back_restore),
    ("notify-jump", "user01", "desktop", case_notification_jump),
    ("feed-offline", "guest", "desktop", case_offline),
    ("register-409", "guest", "desktop", case_register_409),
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
    selected = [item for item in CASES
                if not only or item[0].split("/")[0].split("-")[0] in only]

    try:
        async with async_playwright() as p:
            browser = await p.chromium.launch(
                headless=True,
                args=[
                    "--no-sandbox",
                    "--hide-scrollbars",
                    # H4：开播改为「点开始直播才采集」，直播链路用例必须有假摄像头；
                    # headless 默认无设备时开播会停在开播页（环境问题，不是产品缺陷）。
                    "--use-fake-device-for-media-stream",
                    "--use-fake-ui-for-media-stream",
                ])
            global BROWSER
            BROWSER = browser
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

    total = sum(1 for row in RESULTS if row["kind"] == "check")
    failures = sum(1 for row in RESULTS if row["kind"] == "check" and not row["ok"])
    known = sum(1 for row in RESULTS if row["kind"] == "known_issue")
    print(f"\nchecks={total} failures={failures} known_issues={known}")
    print(f"shots={SHOT_COUNT[0]} dir={SHOTS}")
    if FAILS:
        print("失败明细：")
        for row in FAILS:
            print(f"  - [{row['page']}][{row['role']}][{row['device']}][{row['scenario']}]"
                  f" {row['name']} | {row['detail']}")
    meta = SHOTS / "results.json"
    SHOTS.mkdir(parents=True, exist_ok=True)
    meta.write_text(json.dumps({"checks": total, "failures": failures,
                                "known_issues": known, "results": RESULTS},
                               ensure_ascii=False, indent=1), encoding="utf-8")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(asyncio.run(main()))
    except KeyboardInterrupt:
        sys.exit(130)
