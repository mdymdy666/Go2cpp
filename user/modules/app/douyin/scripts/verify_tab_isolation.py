# -*- coding: utf-8 -*-
"""H41 多标签强制隔离验收：同一浏览器 context 的两个标签（真正共享 localStorage）。

背景：本轮之前 token 存 localStorage，并有 storage 事件同步（syncAuthAcrossTabs）。
同一浏览器开两个标签、各自登录不同账号时：
  - 后登录的标签会改写 localStorage token，把先登录的标签踢成游客；
  - 先登录标签刷新会读到后登录标签的 token（串号）；
  - 任一标签退出会清 localStorage token，其他标签被强制回游客态。
本轮改造要求：token 只存 sessionStorage（每标签独立），删除 storage 同步；
账号相关缓存按 user id 分区；theme/倍速等全局项保持 localStorage 共享。

场景（两个 page 在同一个 context 中，localStorage 共享、sessionStorage 隔离）：
  1. A 登录 user01；B 登录 user02；两标签 token 必须不同，localStorage 不得残留 token；
  2. A 点赞视频 / 关注作者 / 发弹幕 / 改昵称 → B 的昵称、点赞态、关注态、token 均不变；
  3. A 退出 → B 仍保持 user02 登录态；
  4. A 刷新 → 仍 user01（sessionStorage 刷新保留）；
  5. B 刷新 → 仍 user02。

改前基线（token 在 localStorage + storage 监听）预期的红项：
  localStorage 无 token / A 不被 B 登录踢掉 / A 刷新仍 user01 / A 退出后 B 仍 user02 /
  B 刷新仍 user02 —— 至少 4 项 FAIL。
改后（token 在 sessionStorage + 无 storage 同步）应 checks=N failures=0。

用法：
  python3 user/modules/app/douyin/scripts/verify_tab_isolation.py
      # 自起隔离实例：端口 30198、工作目录 /var/tmp/douyin-h41、DB 副本（不碰真库）
  BASE=http://127.0.0.1:30198 python3 .../verify_tab_isolation.py
      # 复用已起服务（必须确认它指向测试库，否则点赞/改昵称会写真实数据）
  H41_PORT=30198 H41_WORK=/var/tmp/douyin-h41 H41_BIN=<douyin 二进制> 可覆盖默认值。

输出：逐条 PASS/FAIL，末尾 `checks=N failures=0`；失败退出码 1。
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

ROOT = Path(__file__).resolve().parents[1]          # user/modules/app/douyin
REPO = ROOT.parents[3]                              # 仓库根
WORK = Path(os.environ.get("H41_WORK", "/var/tmp/douyin-h41"))
PORT = int(os.environ.get("H41_PORT", "30198"))
BASE = os.environ.get("BASE", "").rstrip("/") or f"http://127.0.0.1:{PORT}"
BIN_SRC = Path(os.environ.get(
    "H41_BIN", str(REPO / ".build-p204/user/modules/app/douyin/douyin")))

PASSWORD = "Passw0rd!"
USER01 = ("user01", "山野小食光")
USER02 = ("user02", "背包客阿远")
VIDEO_ID = 170          # seed 数据里 published 视频，作者 user04
VIDEO_AUTHOR = 4
USER01_ID = 1           # 关注接口约定：:id 必须是自己的 uid，被关注者在 followee_id

CHECKS: list[dict] = []


def check(name: str, ok: bool, detail: str = "") -> None:
    CHECKS.append({"name": name, "ok": bool(ok), "detail": detail})
    print(("PASS " if ok else "FAIL ") + name + (f" | {detail}" if detail else ""))


# ---------------------------------------------------------------------------
# 服务管理：自起隔离实例（复制 DB 到 WORK，绝不使用真实 data/douyin.db）
# ---------------------------------------------------------------------------
def health() -> bool:
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=2) as resp:
            return resp.status == 200
    except Exception:
        return False


def port_in_use() -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(0.5)
        return sock.connect_ex(("127.0.0.1", PORT)) == 0


def stop_previous() -> None:
    """只按 pid 文件 + 改名二进制 + 本 WORK config 三重匹配停进程。"""
    marker_config = str(WORK / "config.ini").encode()
    candidates: set[int] = set()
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
            if b"douyin-h41" in raw and marker_config in raw:
                candidates.add(int(entry.name))
    for pid in candidates:
        cmdline = Path(f"/proc/{pid}/cmdline")
        if not cmdline.exists():
            continue
        raw = cmdline.read_bytes()
        if not (b"douyin-h41" in raw and marker_config in raw):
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
        raise RuntimeError(f"找不到二进制 {BIN_SRC}（可用 H41_BIN 覆盖）")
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
    binary = WORK / "douyin-h41"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service() -> subprocess.Popen | None:
    if BASE != f"http://127.0.0.1:{PORT}":
        # 外部 BASE：不管理进程，但必须先健康
        if not health():
            raise RuntimeError(f"外部 BASE 不可用: {BASE}")
        return None
    if port_in_use():
        raise RuntimeError(f"端口 {PORT} 已被占用；请先停掉或显式设置 BASE 复用")
    stop_previous()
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
            raise RuntimeError(f"douyin-h41 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-h41 20s 内未就绪，见 {WORK / 'server.log'}")


def stop_service(proc: subprocess.Popen | None) -> None:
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
# 浏览器辅助
# ---------------------------------------------------------------------------
async def auth_text(page) -> str:
    el = await page.query_selector("#authEntry")
    if el is None:
        return ""
    return (await el.evaluate("el => el.textContent.trim()")) or ""


async def wait_auth(page, expected: str, timeout: int = 8000) -> bool:
    deadline = time.time() + timeout / 1000.0
    while time.time() < deadline:
        if await auth_text(page) == expected:
            return True
        await page.wait_for_timeout(200)
    return False


async def open_login_page(page):
    """打开登录页，返回 (is_guest, text)。

    改前 token 在 localStorage 时，新标签会被已有 token 自动登录（串号），
    登录表单不出现——这正是隔离缺陷，调用方把 is_guest=False 记为 FAIL。
    """
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
    try:
        await page.wait_for_selector("#authForm", timeout=6000)
        return True, await auth_text(page)
    except Exception:
        return False, await auth_text(page)


async def force_guest(page) -> None:
    """把当前标签清成游客（仅为在改前缺陷下继续跑完后续断言，不掩盖 FAIL）。"""
    await page.evaluate(
        "() => { try { clearAuth(); } catch (e) {"
        " sessionStorage.removeItem('douyin_token');"
        " localStorage.removeItem('douyin_token'); } }")
    await page.goto(BASE + "/#/login", wait_until="domcontentloaded")


async def login(page, username: str, nickname: str) -> bool:
    await page.wait_for_selector("#authForm", timeout=10000)
    await page.fill("#authAccount", username)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    return await wait_auth(page, "@" + nickname, timeout=15000)


async def logout(page) -> None:
    """点设置页「退出登录」。标签若已被 storage 同步踢成游客则没有按钮，直接忽略。"""
    await page.goto(BASE + "/#/settings", wait_until="domcontentloaded")
    try:
        await page.wait_for_selector("[data-action='logout']", timeout=6000)
        await page.click("[data-action='logout']")
    except Exception:
        pass


async def api_call(page, method: str, path: str, body: dict | None = None):
    """用本标签 sessionStorage 里的 token 调接口（模拟该标签用户的写操作）。"""
    return await page.evaluate(
        """async ({method, path, body}) => {
            const token = sessionStorage.getItem('douyin_token') || '';
            const res = await fetch(path, {
              method,
              headers: {'Authorization': 'Bearer ' + token,
                        'Content-Type': 'application/json'},
              body: body == null ? undefined : JSON.stringify(body),
            });
            let data = null;
            try { data = await res.json(); } catch (e) { /* 非 JSON 响应 */ }
            return {status: res.status, data};
        }""",
        {"method": method, "path": path, "body": body})


async def video_state(page) -> dict:
    await page.goto(BASE + f"/#/video/{VIDEO_ID}", wait_until="domcontentloaded")
    await page.wait_for_selector("[data-action='like']", timeout=15000)
    liked = await page.eval_on_selector(
        "[data-action='like']", "el => el.classList.contains('liked')")
    follow_el = await page.query_selector("[data-action='follow']")
    following = await follow_el.evaluate("el => el.dataset.following || ''") if follow_el else ""
    raw = await page.eval_on_selector(
        "[data-action='like'] [data-like-count]", "el => el.dataset.raw || ''")
    return {"liked": liked, "following": following, "like_raw": raw}


# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------
async def run_checks(browser) -> None:
    context = await browser.new_context(
        viewport={"width": 390, "height": 844}, device_scale_factor=1)
    page_a = await context.new_page()
    page_b = await context.new_page()
    errors: list[str] = []
    page_a.on("pageerror", lambda exc: errors.append(f"A pageerror: {exc}"))
    page_b.on("pageerror", lambda exc: errors.append(f"B pageerror: {exc}"))

    # ---- 1. A 登录 user01 ----
    guest_a, text_a = await open_login_page(page_a)
    check("A 打开登录页为游客（无自动登录）", guest_a, text_a)
    if not guest_a:
        await force_guest(page_a)
    ok_a = await login(page_a, USER01[0], USER01[1])
    check("A 登录 user01", ok_a, await auth_text(page_a))
    token_a = await page_a.evaluate("sessionStorage.getItem('douyin_token') || ''")
    check("A token 存于 sessionStorage", bool(token_a), f"len={len(token_a)}")
    local_token = await page_a.evaluate("localStorage.getItem('douyin_token') || ''")
    check("localStorage 不残留 token（改前应红）", local_token == "", f"len={len(local_token)}")

    # ---- 2. B 登录 user02（同 context 第二个标签）----
    guest_b, text_b = await open_login_page(page_b)
    check("B 打开登录页未被 A 串号（改前应红）", guest_b, text_b)
    if not guest_b:
        await force_guest(page_b)
    ok_b = await login(page_b, USER02[0], USER02[1])
    check("B 登录 user02", ok_b, await auth_text(page_b))
    token_b = await page_b.evaluate("sessionStorage.getItem('douyin_token') || ''")
    check("两标签 token 不同", bool(token_a) and bool(token_b) and token_a != token_b,
          f"A={token_a[:8]}… B={token_b[:8]}…")
    check("B 登录后 A 仍 user01（不被踢，改前应红）",
          await wait_auth(page_a, "@" + USER01[1]), await auth_text(page_a))

    # ---- 3. A 刷新：sessionStorage 保留 ----
    await page_a.reload(wait_until="domcontentloaded")
    check("A 刷新仍 user01（改前应红）",
          await wait_auth(page_a, "@" + USER01[1], timeout=15000),
          await auth_text(page_a))

    # ---- 4. B 基线（点赞/关注/昵称）----
    baseline = await video_state(page_b)
    await page_b.goto(BASE + "/#/profile/2", wait_until="domcontentloaded")
    await page_b.wait_for_selector(".profile-head h1", timeout=15000)
    base_nick = await page_b.eval_on_selector(".profile-head h1", "el => el.textContent.trim()")
    check("B 基线昵称=user02", base_nick == USER02[1], base_nick)
    await page_b.goto(BASE + f"/#/video/{VIDEO_ID}", wait_until="domcontentloaded")
    await page_b.wait_for_selector("[data-action='like']", timeout=15000)

    # ---- 5. A 写操作：点赞 / 关注 / 发弹幕 / 改昵称 ----
    like = await api_call(page_a, "POST", f"/api/videos/{VIDEO_ID}/like")
    if like["status"] not in (200, 201):
        await api_call(page_a, "DELETE", f"/api/videos/{VIDEO_ID}/like")
        like = await api_call(page_a, "POST", f"/api/videos/{VIDEO_ID}/like")
    check("A 点赞成功", like["status"] in (200, 201), f"status={like['status']}")

    follow = await api_call(page_a, "POST",
                            f"/api/users/{USER01_ID}/follow?followee_id={VIDEO_AUTHOR}")
    if follow["status"] not in (200, 201):
        await api_call(page_a, "DELETE",
                       f"/api/users/{USER01_ID}/follow?followee_id={VIDEO_AUTHOR}")
        follow = await api_call(page_a, "POST",
                                f"/api/users/{USER01_ID}/follow?followee_id={VIDEO_AUTHOR}")
    check("A 关注成功", follow["status"] in (200, 201), f"status={follow['status']}")

    room = await api_call(page_a, "POST", "/api/live/rooms", {"title": "H41 隔离验证"})
    room_id = 0
    if room["status"] in (200, 201):
        room_id = int(((room["data"] or {}).get("session") or {}).get("id") or 0)
    check("A 开播成功", room_id > 0, f"status={room['status']} room={room_id}")
    danmaku_ok = False
    if room_id:
        msg = await api_call(page_a, "POST", f"/api/live/{room_id}/messages",
                             {"content": "H41-弹幕-隔离验证"})
        danmaku_ok = msg["status"] in (200, 201)
    check("A 发弹幕成功", danmaku_ok, f"room={room_id}")

    nick = await api_call(page_a, "PATCH", "/api/users/me",
                          {"nickname": "H41隔离临时昵称"})
    check("A 改昵称成功", nick["status"] in (200, 201), f"status={nick['status']}")

    # ---- 6. B 不受 A 的写操作影响 ----
    await page_b.goto(BASE + f"/#/video/{VIDEO_ID}", wait_until="domcontentloaded")
    await page_b.wait_for_selector("[data-action='like']", timeout=15000)
    after = await video_state(page_b)
    check("B 点赞态不变", after["liked"] == baseline["liked"],
          f"before={baseline['liked']} after={after['liked']}")
    check("B 关注态不变", after["following"] == baseline["following"],
          f"before={baseline['following']} after={after['following']}")
    check("B 顶部昵称仍 user02", (await auth_text(page_b)) == "@" + USER02[1],
          await auth_text(page_b))
    await page_b.goto(BASE + "/#/profile/2", wait_until="domcontentloaded")
    await page_b.wait_for_selector(".profile-head h1", timeout=15000)
    nick_after = await page_b.eval_on_selector(".profile-head h1", "el => el.textContent.trim()")
    check("B 主页昵称不变", nick_after == USER02[1], nick_after)
    token_b_after = await page_b.evaluate("sessionStorage.getItem('douyin_token') || ''")
    check("B token 未被 A 改写", token_b_after == token_b,
          f"len={len(token_b_after)}")

    # ---- 7. A 退出：B 必须仍保持 user02 ----
    await logout(page_a)
    check("A 退出后变游客", await wait_auth(page_a, "登录", timeout=10000),
          await auth_text(page_a))
    check("A 退出后 B 仍 user02（改前应红）",
          await wait_auth(page_b, "@" + USER02[1], timeout=8000),
          await auth_text(page_b))
    await page_b.reload(wait_until="domcontentloaded")
    check("B 刷新仍 user02（改前应红）",
          await wait_auth(page_b, "@" + USER02[1], timeout=15000),
          await auth_text(page_b))

    # ---- 8. A 刷新：已退出的标签不能借别人 token 复活 ----
    await page_a.reload(wait_until="domcontentloaded")
    check("A 刷新仍游客", await wait_auth(page_a, "登录", timeout=15000),
          await auth_text(page_a))
    final_local = await page_a.evaluate("localStorage.getItem('douyin_token') || ''")
    check("localStorage 最终无 token", final_local == "", f"len={len(final_local)}")
    check("无 pageerror", not errors, "; ".join(errors[:3]))

    if room_id:
        with contextlib.suppress(Exception):
            await api_call(page_a, "POST", f"/api/live/{room_id}/end")
    await context.close()


async def main() -> int:
    proc = None
    try:
        proc = start_service()
        async with async_playwright() as p:
            browser = await p.chromium.launch(
                headless=True, args=["--no-sandbox", "--hide-scrollbars"])
            try:
                await run_checks(browser)
            finally:
                await browser.close()
    except Exception as exc:  # 启动/浏览器级错误也按失败上报
        check("执行环境", False, f"{type(exc).__name__}: {exc}")
    finally:
        stop_service(proc)
    failures = [c for c in CHECKS if not c["ok"]]
    print()
    print(f"checks={len(CHECKS)} failures={len(failures)}")
    if not CHECKS:
        return 2
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
