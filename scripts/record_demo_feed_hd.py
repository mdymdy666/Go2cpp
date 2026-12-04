#!/usr/bin/env python3
"""录制 douyin 首页 feed 多用户能力演示 —— H60 1920x1080 高清版。

在 scripts/record_demo_feed.py（H57，1280x800）基础上只改「录制画质」与「目标视频」，
操作流程与时间轴保持不变：
  A. 游客：打开 #/feed、滚动、点开视频进详情（自动播放）、返回。
  B. user01（山野小食光）：真实登录 → 点开视频 247 → 点 ♥ 点赞（计数 0 → 1）
     → 点「关注」作者（按钮变「已关注」）。
  C. user02（背包客阿远）：退出 user01 → 真实登录 user02 → 看同一个视频 247，
     点赞未点亮（但计数为 1）、关注按钮仍为「关注」——证明多用户状态隔离。

画质增强手段（H60）：
  - viewport 1920x1080 + device_scale_factor=2：页面按 3840x2160 设备像素渲染，
    screencast 按 record_video_size=1920x1080 输出，等于 2x 超采样后缩放——
    文字边缘和细线不再发虚；
  - 转码 libx264 preset slow / 30fps / yuv420p / +faststart，
    码率用两遍 ABR 4 Mbps（实测 CRF 18 在这种大面积纯色 UI 上只出 1.95 Mbps，
    达不到「≥3 Mbps」验收线；ABR 4M 的 SSIM 0.99869 反而高于 CRF18 的 0.99753）。

约束：
  - 所有状态变化只由真实 click/type/wheel 产生；page.evaluate 仅**读取**播放器
    状态与按钮文本，不写 DOM、不伪造计数。
  - 依赖已在 127.0.0.1:30080 运行的 douyin 实例（脚本不启动/重启服务）。
  - 目标视频 247（作者 25 咖啡因依赖）录制前对 user01 未点赞、未关注该作者；
    录制后 247 已被点赞，重录必须换新视频或先取消（否则 delta 变成 -1）。

复用已录 webm（避免重复点赞）：
  python3 scripts/record_demo_feed_hd.py --from-webm <webm> \
      --metrics-json /var/tmp/demo-recv/metrics-hd.json
  —— 跳过录制，沿用上次录制的 UI 指标，只重新转码/抽帧/自检。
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
METRICS = Path("/var/tmp/demo-recv/metrics-hd.json")
VIEWPORT = {"width": 1920, "height": 1080}
DEVICE_SCALE_FACTOR = 2
TARGET_VIDEO = 247  # 作者 25 咖啡因依赖；录制前 user01/user02 均未点赞、未关注该作者
MIN_BITRATE_BPS = 3_000_000
TARGET_BITRATE = "4M"
ACCOUNTS = {
    "user01": {"password": "Passw0rd!", "nickname": "山野小食光"},
    "user02": {"password": "Passw0rd!", "nickname": "背包客阿远"},
}
PASSLOG = "/var/tmp/demo-recv/x264-pass"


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
    await page.mouse.move(960, 540)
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


async def record(rec: Recorder, metrics: dict, page_errors: list[str]) -> Path:
    RAW_DIR.mkdir(parents=True, exist_ok=True)
    async with async_playwright() as p:
        browser = await p.chromium.launch(headless=True)
        context = await browser.new_context(
            viewport=VIEWPORT,
            device_scale_factor=DEVICE_SCALE_FACTOR,
            record_video_dir=str(RAW_DIR),
            record_video_size=VIEWPORT,
        )
        page = await context.new_page()
        page.set_default_timeout(20000)
        page.on("pageerror", lambda exc: page_errors.append(str(exc)))

        # ================= A. 游客 =================
        rec.mark("A0 打开 #/feed（游客）")
        await page.goto(f"{BASE}/#/feed", wait_until="domcontentloaded")
        await page.wait_for_selector(".feed-grid", timeout=20000)
        await page.wait_for_timeout(2200)
        metrics["feed_cards"] = await page.locator("article.video-card").count()
        metrics["guest_entry"] = (await page.locator("#authEntry").inner_text()).strip()
        rec.mark(f"A1 feed 可见 {metrics['feed_cards']} 张卡片，顶部入口「{metrics['guest_entry']}」")

        await page.mouse.move(960, 560)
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
        return Path(await video.path())


def transcode(webm: Path, out_mp4: Path) -> None:
    """两遍 ABR 4 Mbps：静态 UI 上 CRF 18 只出 ~1.95 Mbps，达不到 ≥3 Mbps 验收线。"""
    out_mp4.parent.mkdir(parents=True, exist_ok=True)
    Path(PASSLOG).parent.mkdir(parents=True, exist_ok=True)
    for stale in Path("/var/tmp/demo-recv").glob("x264-pass*"):
        stale.unlink()
    base = [
        "/usr/bin/ffmpeg", "-y", "-loglevel", "error", "-i", str(webm),
        "-c:v", "libx264", "-preset", "slow", "-b:v", TARGET_BITRATE,
        "-pix_fmt", "yuv420p", "-r", "30", "-passlogfile", PASSLOG,
    ]
    print(f"ffmpeg pass1（ABR {TARGET_BITRATE}）", flush=True)
    subprocess.run(base + ["-pass", "1", "-an", "-f", "null", "/dev/null"], check=True)
    print(f"ffmpeg pass2（ABR {TARGET_BITRATE}）", flush=True)
    subprocess.run(base + ["-pass", "2", "-movflags", "+faststart", "-an", str(out_mp4)], check=True)


async def run(out_mp4: Path, from_webm: Path | None, metrics_json: Path | None) -> dict:
    rec = Recorder()
    metrics: dict = {}
    page_errors: list[str] = []

    if from_webm is None:
        webm = await record(rec, metrics, page_errors)
        metrics["webm"] = str(webm)
        metrics["webm_bytes"] = webm.stat().st_size if webm.exists() else 0
        rec.mark(f"webm 落盘 {webm.name} ({metrics['webm_bytes']} bytes)")
    else:
        if not from_webm.exists():
            raise FileNotFoundError(from_webm)
        if metrics_json is not None and metrics_json.exists():
            metrics = json.loads(metrics_json.read_text(encoding="utf-8"))
        webm = from_webm
        metrics["webm"] = str(webm)
        metrics["webm_bytes"] = webm.stat().st_size
        metrics["reused_webm"] = True
        page_errors = list(metrics.get("page_errors") or [])
        rec.mark(f"复用 webm {webm.name} ({metrics['webm_bytes']} bytes)，跳过录制")

    metrics["record_seconds"] = round(time.monotonic() - rec.t0, 2)
    if from_webm is None:
        metrics["timeline"] = rec.timeline
    metrics["page_errors"] = page_errors

    transcode(webm, out_mp4)
    probe = subprocess.run(
        ["ffprobe", "-v", "error",
         "-show_entries", "format=duration,size,bit_rate",
         "-show_entries", "stream=width,height,bit_rate,avg_frame_rate,codec_name",
         "-of", "json", str(out_mp4)],
        check=True, capture_output=True, text=True,
    )
    info = json.loads(probe.stdout)
    stream = (info.get("streams") or [{}])[0]
    metrics["mp4"] = str(out_mp4)
    metrics["mp4_bytes"] = int(info["format"]["size"])
    metrics["mp4_duration"] = round(float(info["format"]["duration"]), 2)
    metrics["mp4_format_bitrate"] = int(info["format"].get("bit_rate") or 0)
    metrics["mp4_width"] = stream.get("width")
    metrics["mp4_height"] = stream.get("height")
    metrics["mp4_stream_bitrate"] = int(stream.get("bit_rate") or 0)
    metrics["mp4_avg_frame_rate"] = stream.get("avg_frame_rate")
    metrics["mp4_codec"] = stream.get("codec_name")
    print(
        f"mp4 {metrics['mp4_duration']}s {metrics['mp4_width']}x{metrics['mp4_height']} "
        f"{metrics['mp4_bytes']} bytes stream_bitrate={metrics['mp4_stream_bitrate']} "
        f"fps={metrics['mp4_avg_frame_rate']}",
        flush=True,
    )

    # 抽帧（3s 游客 feed / 15s user01 登录后 feed），覆盖旧图
    for idx, ts in ((1, 3), (2, 15)):
        png = ROOT / f"docs/demos/douyin-feed-frame-{idx}.png"
        subprocess.run(
            ["/usr/bin/ffmpeg", "-y", "-loglevel", "error",
             "-ss", str(ts), "-i", str(out_mp4), "-frames:v", "1", str(png)],
            check=True,
        )
        metrics[f"frame{idx}_path"] = str(png)
        metrics[f"frame{idx}_bytes"] = png.stat().st_size if png.exists() else 0
        rec.mark(f"抽帧 {ts}s -> {png.name} ({metrics[f'frame{idx}_bytes']} bytes)")

    # ---------------- 自检 ----------------
    checks: list[tuple[str, bool]] = [
        ("分辨率 1920x1080", metrics["mp4_width"] == 1920 and metrics["mp4_height"] == 1080),
        ("码率 >= 3 Mbps", metrics["mp4_stream_bitrate"] >= MIN_BITRATE_BPS),
        ("时长 20-60s", 20 <= metrics["mp4_duration"] <= 60),
        ("大小 > 1 MiB", metrics["mp4_bytes"] > 1024 * 1024),
        ("帧1 非空(>20KiB)", metrics["frame1_bytes"] > 20 * 1024),
        ("帧2 非空(>20KiB)", metrics["frame2_bytes"] > 20 * 1024),
        ("多用户隔离仍在(isolation_ok)", metrics.get("isolation_ok") is True),
        ("点赞计数变化可见(0->1)",
         metrics.get("user01_like_delta") == 1 and metrics.get("user01_like_after") == "1"),
        ("关注状态变化可见",
         metrics.get("user01_follow_before") == "关注" and metrics.get("user01_follow_after") == "已关注"),
        ("登录两个账号成功",
         metrics.get("user01_login_ok") is True and metrics.get("user02_login_ok") is True),
        ("feed 卡片 >= 6", (metrics.get("feed_cards") or 0) >= 6),
        ("无 pageerror", len(page_errors) == 0),
    ]
    failures = 0
    for name, ok in checks:
        print(f"CHECK {'PASS' if ok else 'FAIL'}  {name}", flush=True)
        failures += 0 if ok else 1
    print(f"checks={len(checks)} failures={failures}", flush=True)
    metrics["checks"] = len(checks)
    metrics["failures"] = failures
    METRICS.write_text(json.dumps(metrics, ensure_ascii=False, indent=2), encoding="utf-8")
    print("RECORD_OK" if failures == 0 else "RECORD_CHECK_FAILED", flush=True)
    return metrics


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=Path, default=OUT_MP4)
    parser.add_argument("--from-webm", type=Path, default=None,
                        help="跳过录制，复用已录 webm 只做转码/抽帧/自检")
    parser.add_argument("--metrics-json", type=Path, default=None,
                        help="配合 --from-webm：沿用上次录制的 UI 指标")
    args = parser.parse_args()
    try:
        metrics = asyncio.run(run(args.out, args.from_webm, args.metrics_json))
    except Exception as exc:  # noqa: BLE001 - 录制失败要把原因带回终端
        print(f"录制失败: {type(exc).__name__}: {exc}", file=sys.stderr, flush=True)
        return 1
    return 0 if metrics.get("failures") == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
