#!/usr/bin/env python3
"""录制 douyin 首页 feed 多用户能力演示（H57，满足多用户真实性硬要求）。

三阶段真实 UI 操作（Playwright headless 录屏）：
  A. 游客：打开 #/feed、滚动、点开视频进详情（自动播放）、返回。
  B. user01（山野小食光）：真实登录 → 点开视频 249 → 点 ♥ 点赞（计数 +1）
     → 点「关注」作者（按钮变「已关注」）。
  C. user02（背包客阿远）：退出 user01 → 真实登录 user02 → 看同一个视频 249，
     点赞未点亮（但计数为 1）、关注按钮仍为「关注」——证明多用户状态隔离。

约束：
  - 所有状态变化只由真实 click/type/wheel 产生；page.evaluate 仅**读取**播放器
    状态与按钮文本，不写 DOM、不伪造计数。
  - 依赖已在 127.0.0.1:30080 运行的 douyin 实例（脚本不启动/重启服务）。
  - 中间 webm 写 /var/tmp/demo-recv/raw，最终 mp4 写 docs/demos/douyin-feed.mp4。
"""

from __future__ import annotations

import argparse
import asyncio
import json
import subprocess
import sys
import time
from pathlib import Path

from playwright.async_api import Page, async_playwright

ROOT = Path("/UserData/CodexWorkSpace/Go2cpp")
BASE = "http://127.0.0.1:30080"
RAW_DIR = Path("/var/tmp/demo-recv/raw")
OUT_MP4 = ROOT / "docs/demos/douyin-feed.mp4"
METRICS = Path("/var/tmp/demo-recv/metrics.json")
VIEWPORT = {"width": 1280, "height": 800}
TARGET_VIDEO = 249  # 作者 27；录制前 user01/user02 均未点赞、未关注该作者
ACCOUNTS = {
    "user01": {"password": "Passw0rd!", "nickname": "山野小食光"},
    "user02": {"password": "Passw0rd!", "nickname": "背包客阿远"},
}


class Recorder:
    def __init__(self) -> None:
        self.t0 = time.monotonic()
        self.timeline: list[dict] = []

    def mark(self, name: str) -> None:
        t = round(time.monotonic() - self.t0, 2)
        self.timeline.append({"step": name, "t": t})
        print(f"[{t:6.2f}s] {name}", flush=True)


async def read_video(page: Page) -> dict | None:
    return await page.evaluate(
        """() => {
            const v = document.querySelector('#player');
            if (!v) return null;
            return {readyState: v.readyState, videoWidth: v.videoWidth,
                    paused: v.paused, currentTime: v.currentTime};
        }"""
    )


async def like_state(page: Page) -> dict:
    btn = page.locator("button[data-action=like]").first
    return {
        "raw": await btn.locator("[data-like-count]").get_attribute("data-raw"),
        "cls": await btn.get_attribute("class"),
    }


async def follow_text(page: Page) -> str:
    return (await page.locator("button[data-action=follow]").first.inner_text()).strip()


async def scroll_to_top(page: Page) -> None:
    """用真实滚轮回到顶部（不用 evaluate 改滚动）。"""
    await page.mouse.move(640, 400)
    for _ in range(3):
        await page.mouse.wheel(0, -1200)
        await page.wait_for_timeout(200)


async def login(page: Page, account: str, rec: Recorder) -> str:
    """通过真实点击/输入完成登录，返回顶部入口文本。"""
    await page.locator("#authEntry").click()
    await page.wait_for_selector("#authAccount", timeout=20000)
    await page.wait_for_timeout(900)
    rec.mark(f"登录页打开（{account}）")
    await page.locator("#authAccount").click()
    await page.type("#authAccount", account, delay=70)
    await page.locator("#authPassword").click()
    await page.type("#authPassword", ACCOUNTS[account]["password"], delay=70)
    await page.wait_for_timeout(500)
    await page.locator("#authSubmit").click()
    await page.wait_for_function(
        "() => { const e = document.querySelector('#authEntry'); return e && e.textContent.trim() !== '登录'; }",
        timeout=20000,
    )
    await page.wait_for_selector(".feed-grid", timeout=20000)
    await page.wait_for_timeout(1400)
    entry = (await page.locator("#authEntry").inner_text()).strip()
    rec.mark(f"登录成功 {account} -> 入口 {entry}")
    return entry


async def open_video(page: Page, video_id: int, rec: Recorder) -> dict:
    await scroll_to_top(page)
    link = page.locator(f'a[href="#/video/{video_id}"]').first
    await link.hover()
    await page.wait_for_timeout(300)
    await link.click()
    await page.wait_for_selector("#player", timeout=20000)
    rec.mark(f"进入视频 {video_id} 详情")
    await page.wait_for_timeout(1800)
    v = await read_video(page)
    return v or {}


async def run(out_mp4: Path) -> dict:
    rec = Recorder()
    metrics: dict = {}
    RAW_DIR.mkdir(parents=True, exist_ok=True)
    out_mp4.parent.mkdir(parents=True, exist_ok=True)

    async with async_playwright() as p:
        browser = await p.chromium.launch(headless=True)
        context = await browser.new_context(
            viewport=VIEWPORT,
            record_video_dir=str(RAW_DIR),
            record_video_size=VIEWPORT,
        )
        page = await context.new_page()
        page.set_default_timeout(20000)

        # ================= A. 游客 =================
        rec.mark("A0 打开 #/feed（游客）")
        await page.goto(f"{BASE}/#/feed", wait_until="domcontentloaded")
        await page.wait_for_selector(".feed-grid", timeout=20000)
        await page.wait_for_timeout(2200)
        metrics["feed_cards"] = await page.locator("article.video-card").count()
        metrics["guest_entry"] = (await page.locator("#authEntry").inner_text()).strip()
        rec.mark(f"A1 feed 可见 {metrics['feed_cards']} 张卡片，顶部入口「{metrics['guest_entry']}」")

        await page.mouse.move(640, 420)
        for i in range(2):
            await page.mouse.wheel(0, 520)
            rec.mark(f"A2 游客滚动 {i + 1}/2")
            await page.wait_for_timeout(1200)

        card = page.locator("article.video-card").nth(2)
        await card.locator("a.cover").hover()
        await page.wait_for_timeout(300)
        await card.locator("a.cover").click()
        await page.wait_for_selector("#player", timeout=20000)
        rec.mark("A3 游客点开视频详情")
        await page.wait_for_timeout(2000)
        vg1 = await read_video(page)
        await page.wait_for_timeout(1200)
        vg2 = await read_video(page)
        metrics["guest_video_advance"] = (
            round(vg2["currentTime"] - vg1["currentTime"], 2) if vg1 and vg2 else None
        )
        metrics["guest_video_ready"] = vg2["readyState"] if vg2 else None
        rec.mark(f"A4 游客视角视频播放推进 {metrics['guest_video_advance']}s")
        await page.locator("button.detail-back").click()
        await page.wait_for_selector(".feed-grid", timeout=20000)
        await page.wait_for_timeout(1200)
        rec.mark("A5 游客返回 feed")

        # ================= B. user01 =================
        metrics["user01_entry"] = await login(page, "user01", rec)
        metrics["user01_login_ok"] = metrics["user01_entry"] == "@" + ACCOUNTS["user01"]["nickname"]

        vinfo = await open_video(page, TARGET_VIDEO, rec)
        metrics["video_ready_state"] = vinfo.get("readyState")
        metrics["video_width"] = vinfo.get("videoWidth")
        v1 = await read_video(page)
        await page.wait_for_timeout(1400)
        v2 = await read_video(page)
        metrics["video_time_advance"] = (
            round(v2["currentTime"] - v1["currentTime"], 2) if v1 and v2 else None
        )
        rec.mark(f"B1 视频 readyState={metrics['video_ready_state']} 推进 {metrics['video_time_advance']}s")

        before = await like_state(page)
        await page.locator("button[data-action=like]").first.hover()
        await page.wait_for_timeout(400)
        await page.locator("button[data-action=like]").first.click()
        await page.wait_for_timeout(1500)
        after = await like_state(page)
        metrics["user01_like_before"] = before["raw"]
        metrics["user01_like_after"] = after["raw"]
        metrics["user01_like_delta"] = int(after["raw"]) - int(before["raw"])
        metrics["user01_liked_class"] = after["cls"]
        rec.mark(f"B2 user01 点赞 {before['raw']} -> {after['raw']}，按钮 class={after['cls']}")

        f_before = await follow_text(page)
        await page.locator("button[data-action=follow]").first.click()
        await page.wait_for_timeout(1400)
        f_after = await follow_text(page)
        metrics["user01_follow_before"] = f_before
        metrics["user01_follow_after"] = f_after
        rec.mark(f"B3 user01 关注作者「{f_before}」->「{f_after}」")
        await page.wait_for_timeout(1000)
        await page.locator("button.detail-back").click()
        await page.wait_for_selector(".feed-grid", timeout=20000)
        await page.wait_for_timeout(1200)
        rec.mark("B4 user01 返回 feed（切换前停留）")

        # ================= C. user02 =================
        await page.locator("#authEntry").click()
        await page.wait_for_selector("button[data-action=logout]", timeout=20000)
        await page.wait_for_timeout(900)
        rec.mark("C0 打开个人主页（user01）")
        await page.locator("button[data-action=logout]").first.click()
        await page.wait_for_selector(".feed-grid", timeout=20000)
        await page.wait_for_timeout(1200)
        rec.mark("C1 退出 user01，回到游客态")

        metrics["user02_entry"] = await login(page, "user02", rec)
        metrics["user02_login_ok"] = metrics["user02_entry"] == "@" + ACCOUNTS["user02"]["nickname"]

        await open_video(page, TARGET_VIDEO, rec)
        await page.wait_for_timeout(1000)
        u2_like = await like_state(page)
        u2_follow = await follow_text(page)
        metrics["user02_like_raw"] = u2_like["raw"]
        metrics["user02_like_class"] = u2_like["cls"]
        metrics["user02_follow_text"] = u2_follow
        metrics["isolation_ok"] = (
            u2_like["raw"] == str(int(metrics["user01_like_after"]))
            and "liked" not in (u2_like["cls"] or "")
            and u2_follow == "关注"
        )
        rec.mark(
            f"C2 user02 看同一视频：♥计数={u2_like['raw']} liked={'liked' in (u2_like['cls'] or '')} "
            f"关注按钮「{u2_follow}」——与 user01 状态不同"
        )
        await page.wait_for_timeout(2200)
        rec.mark("C3 结束（user02 视角停留）")

        video = page.video
        await context.close()
        await browser.close()
        webm = Path(await video.path())
        metrics["webm"] = str(webm)
        metrics["webm_bytes"] = webm.stat().st_size if webm.exists() else 0
        rec.mark(f"webm 落盘 {webm.name} ({metrics['webm_bytes']} bytes)")

    metrics["record_seconds"] = round(time.monotonic() - rec.t0, 2)
    metrics["timeline"] = rec.timeline

    cmd = [
        "/usr/bin/ffmpeg", "-y", "-loglevel", "error",
        "-i", metrics["webm"],
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-movflags", "+faststart",
        "-an", str(out_mp4),
    ]
    print("ffmpeg 转 mp4", flush=True)
    subprocess.run(cmd, check=True)
    probe = subprocess.run(
        ["ffprobe", "-v", "error", "-show_entries", "format=duration,size",
         "-show_entries", "stream=width,height", "-of", "json", str(out_mp4)],
        check=True, capture_output=True, text=True,
    )
    info = json.loads(probe.stdout)
    stream = (info.get("streams") or [{}])[0]
    metrics["mp4"] = str(out_mp4)
    metrics["mp4_bytes"] = int(info["format"]["size"])
    metrics["mp4_duration"] = round(float(info["format"]["duration"]), 2)
    metrics["mp4_width"] = stream.get("width")
    metrics["mp4_height"] = stream.get("height")
    print(
        f"mp4 {metrics['mp4_duration']}s {metrics['mp4_width']}x{metrics['mp4_height']} "
        f"{metrics['mp4_bytes']} bytes",
        flush=True,
    )

    METRICS.write_text(json.dumps(metrics, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(metrics, ensure_ascii=False, indent=2), flush=True)
    return metrics


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=Path, default=OUT_MP4)
    args = parser.parse_args()
    try:
        metrics = asyncio.run(run(args.out))
    except Exception as exc:  # noqa: BLE001 - 录制失败要把原因带回终端
        print(f"录制失败: {type(exc).__name__}: {exc}", file=sys.stderr, flush=True)
        return 1
    ok = (
        metrics.get("user01_login_ok") is True
        and metrics.get("user02_login_ok") is True
        and metrics.get("feed_cards", 0) >= 6
        and metrics.get("user01_like_delta") == 1
        and metrics.get("user01_follow_after") == "已关注"
        and metrics.get("isolation_ok") is True
        and (metrics.get("video_ready_state") or 0) >= 2
        and (metrics.get("video_time_advance") or 0) > 0.3
        and 20 <= (metrics.get("mp4_duration") or 0) <= 60
        and metrics.get("mp4_width") == 1280
        and metrics.get("mp4_height") == 800
    )
    print("RECORD_OK" if ok else "RECORD_CHECK_FAILED", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
