#!/usr/bin/env python3
"""抖音竖屏模式（H86）端到端验收脚本。

用法（真树根目录，服务已在 30080 运行；脚本只读验证，不启动/重启/杀进程）：
    python3 scripts/verify_portrait_ui.py
    python3 scripts/verify_portrait_ui.py --base-url http://127.0.0.1:30080

覆盖：
  1) 默认桌面版：本地无 douyin_ui_mode 时仍是原布局；
  2) 设置页「竖屏模式（手机版）」开关存在、未勾选、可切换、localStorage 持久化；
  3) 切换后立即生效：全屏覆盖层、一屏一视频、scroll-snap、顶部关注/推荐、右侧操作栏、
     底部 @作者/文案/话题/音乐；
  4) mouse.wheel 滚动切 3 个视频，键盘 ↑↓ 切换；
  5) 刷新后竖屏模式保持；
  6) 单击暂停/播放、双击点赞（心形变红、数字 +1）；
  7) 评论按钮 → 底部半屏抽屉（可滚动、不遮顶部、可关闭、可发评论——POST 用 mock，
     不往生产库写测试评论）；
  8) 切回 desktop：覆盖层消失、原布局恢复、刷新后保持；
  9) 1280×800 桌面视口下竖屏画面居中呈手机形状。

输出最后一行固定为 `checks=N failures=M`，失败退出码 1。
截图写入 docs/demos/ui-shots/portrait/。
"""

from __future__ import annotations

import argparse
import asyncio
import json
import re
import sys
import time
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parent.parent
SHOT_DIR = ROOT / "docs" / "demos" / "ui-shots" / "portrait"
ACCOUNT = "user01"
PASSWORD = "Passw0rd!"

CHECKS = 0
FAILURES = 0
DETAILS: list[str] = []


def check(name: str, ok: bool, detail: str = "") -> bool:
    global CHECKS, FAILURES
    CHECKS += 1
    if not ok:
        FAILURES += 1
        DETAILS.append(f"FAIL {name}: {detail}")
        print(f"[FAIL] {name}  {detail}", flush=True)
    else:
        print(f"[ok]   {name}  {detail}", flush=True)
    return ok


async def wait_active(page, index: int, timeout: float = 8000) -> bool:
    try:
        await page.wait_for_function(
            "(i) => { const s = document.querySelector('.dy-slide.is-active');"
            " return Boolean(s) && Number(s.dataset.index) === i; }",
            arg=index,
            timeout=timeout,
        )
        return True
    except Exception:
        return False


async def active_state(page) -> dict:
    return await page.evaluate(
        """() => {
          const slide = document.querySelector('.dy-slide.is-active');
          if (!slide) return null;
          const video = slide.querySelector('video');
          const like = slide.querySelector('.dy-act-like');
          const poster = slide.querySelector('.dy-poster');
          return {
            index: Number(slide.dataset.index),
            videoId: Number(slide.dataset.videoId),
            poster: poster ? poster.getAttribute('src') : '',
            videoSrc: video ? (video.currentSrc || video.getAttribute('src') || '') : '',
            paused: video ? video.paused : null,
            playing: slide.classList.contains('is-playing'),
            pausedClass: slide.classList.contains('is-paused'),
            liked: like ? like.dataset.liked : null,
            likeRaw: like ? Number(like.dataset.raw || 0) : null,
            likeFill: like ? getComputedStyle(like.querySelector('svg')).fill : '',
            likeColor: like ? getComputedStyle(like).color : '',
          };
        }"""
    )


async def screenshot(page, name: str) -> None:
    SHOT_DIR.mkdir(parents=True, exist_ok=True)
    await page.screenshot(path=str(SHOT_DIR / name), animations="disabled")
    print(f"[shot] {name}", flush=True)


async def main(base_url: str) -> int:
    SHOT_DIR.mkdir(parents=True, exist_ok=True)
    errors: list[str] = []
    mock_hits: list[str] = []

    async with async_playwright() as p:
        browser = await p.chromium.launch(
            headless=True,
            args=["--autoplay-policy=no-user-gesture-required"],
        )
        context = await browser.new_context(
            viewport={"width": 390, "height": 844},
            device_scale_factor=2,
            locale="zh-CN",
        )
        page = await context.new_page()
        page.on(
            "console",
            lambda msg: errors.append(f"console:{msg.type}:{msg.text}")
            if msg.type == "error"
            else None,
        )
        page.on("pageerror", lambda exc: errors.append(f"pageerror:{exc}"))

        try:
            # ---------------- A. 默认桌面版 + 登录 + 设置开关 ----------------
            await page.goto(f"{base_url}/#/feed", wait_until="domcontentloaded")
            await page.wait_for_selector(".video-card", timeout=20000)
            await page.wait_for_timeout(800)
            check(
                "A1 默认桌面版：本地无 douyin_ui_mode 时不挂载竖屏",
                await page.evaluate("localStorage.getItem('douyin_ui_mode')") is None
                and await page.locator("#dyPortrait").count() == 0,
                "mode=None, overlay=0",
            )
            check(
                "A2 桌面版原布局：feed 卡片与底部导航正常",
                await page.locator(".video-card").count() >= 1
                and await page.locator(".tabbar").is_visible(),
                f"cards={await page.locator('.video-card').count()}",
            )
            check(
                "A3 顶栏齿轮入口指向设置页",
                await page.locator("#settingsBtn").get_attribute("href") == "#/settings",
                "href=#/settings",
            )

            await page.goto(f"{base_url}/#/login")
            await page.wait_for_selector("#authForm", timeout=10000)
            await page.fill("#authAccount", ACCOUNT)
            await page.fill("#authPassword", PASSWORD)
            await page.click("#authSubmit")
            try:
                await page.wait_for_function(
                    "() => (document.querySelector('#authEntry')?.textContent || '').trim().startsWith('@')",
                    timeout=15000,
                )
                logged_in = True
            except Exception:
                logged_in = False
            check("A4 登录成功（user01）", logged_in, "authEntry=@nickname")

            await page.goto(f"{base_url}/#/settings")
            await page.wait_for_selector("#uiModePortrait", timeout=10000)
            await page.wait_for_timeout(500)
            check(
                "A5 设置页含「竖屏模式（手机版）」开关且默认未勾选",
                not await page.is_checked("#uiModePortrait")
                and "竖屏模式" in await page.locator("#uiModeSection").inner_text(),
                "switch=off",
            )
            await screenshot(page, "00-settings.png")

            await page.check("#uiModePortrait")
            try:
                await page.wait_for_selector("#dyPortrait", state="visible", timeout=10000)
                overlay_open = True
            except Exception:
                overlay_open = False
            await page.wait_for_function(
                "() => document.querySelectorAll('.dy-slide').length >= 3", timeout=20000
            )
            await page.wait_for_timeout(900)
            check(
                "A6 开关切换立即生效并写入 localStorage",
                await page.evaluate("localStorage.getItem('douyin_ui_mode')") == "portrait"
                and overlay_open
                and await page.evaluate("location.hash") == "#/feed",
                "mode=portrait, hash=#/feed",
            )
            check(
                "A7 竖屏一屏一个视频：slide 高度=视口 844 且仅 1 个 active",
                await page.evaluate(
                    """() => {
                      const s = document.querySelector('.dy-slide');
                      const n = document.querySelectorAll('.dy-slide.is-active').length;
                      return Boolean(s) && s.clientHeight === innerHeight && n === 1;
                    }"""
                ),
                "slideH=844, active=1",
            )
            snap = await page.evaluate(
                """() => {
                  const f = document.querySelector('#dyFeed');
                  const s = document.querySelector('.dy-slide');
                  return {
                    snap: getComputedStyle(f).scrollSnapType,
                    align: getComputedStyle(s).scrollSnapAlign,
                    slides: document.querySelectorAll('.dy-slide').length,
                  };
                }"""
            )
            check(
                "A8 scroll-snap：容器 y mandatory + 每项 start",
                "mandatory" in snap["snap"]
                and "y" in snap["snap"]
                and snap["align"] == "start"
                and snap["slides"] >= 3,
                f"snap={snap['snap']}, align={snap['align']}, slides={snap['slides']}",
            )
            check(
                "A9 顶部「关注 | 推荐」tab，推荐高亮",
                await page.evaluate(
                    """() => {
                      const active = document.querySelector('.dy-tab.active');
                      const tabs = Array.from(document.querySelectorAll('.dy-tab')).map(t => t.textContent.trim());
                      return Boolean(active) && active.textContent.trim() === '推荐'
                        && tabs.join('|') === '关注|推荐';
                    }"""
                ),
                "tabs=关注|推荐, active=推荐",
            )
            rail = await page.evaluate(
                """() => {
                  const slide = document.querySelector('.dy-slide.is-active');
                  return {
                    like: !!slide.querySelector('.dy-act-like'),
                    comment: !!slide.querySelector('.dy-act-comment'),
                    fav: !!slide.querySelector('.dy-act-fav'),
                    share: !!slide.querySelector('.dy-act-share'),
                    avatar: !!slide.querySelector('.dy-avatar'),
                    follow: !!slide.querySelector('.dy-follow-plus'),
                  };
                }"""
            )
            check(
                "A10 右侧竖排操作栏：头像/关注+/赞/评论/收藏/分享",
                all(rail.values()),
                json.dumps(rail, ensure_ascii=False),
            )
            info = await page.evaluate(
                """() => {
                  const slide = document.querySelector('.dy-slide.is-active');
                  return {
                    author: (slide.querySelector('.dy-author')?.textContent || '').trim(),
                    desc: (slide.querySelector('.dy-desc')?.textContent || '').trim().length,
                    tags: slide.querySelectorAll('.dy-tag').length,
                    music: (slide.querySelector('.dy-music')?.textContent || '').trim(),
                  };
                }"""
            )
            check(
                "A11 底部信息：@作者 / 文案 / 话题 / 音乐条",
                info["author"].startswith("@")
                and info["desc"] > 0
                and info["tags"] >= 1
                and "原创音乐" in info["music"],
                f"author={info['author']}, tags={info['tags']}",
            )
            await screenshot(page, "01-feed.png")

            # ---------------- B. 滚动切换 3 个视频 ----------------
            first = await active_state(page)
            await page.mouse.move(195, 430)
            await page.mouse.wheel(0, 760)
            await wait_active(page, 1)
            await page.wait_for_timeout(900)
            second = await active_state(page)
            check(
                "B1 鼠标滚轮切到第 2 个视频（视频不同）",
                second is not None
                and second["index"] == 1
                and second["videoId"] != first["videoId"]
                and second["poster"] != first["poster"],
                f"{first['videoId']} -> {second['videoId'] if second else 'None'}",
            )
            await screenshot(page, "02-scrolled.png")

            await page.mouse.wheel(0, 760)
            await wait_active(page, 2)
            await page.wait_for_timeout(900)
            third = await active_state(page)
            check(
                "B2 再滚一屏到第 3 个视频（三屏互不相同）",
                third is not None
                and third["index"] == 2
                and len({first["videoId"], second["videoId"], third["videoId"]}) == 3,
                f"ids={first['videoId']},{second['videoId']},{third['videoId']}",
            )
            await screenshot(page, "02b-scrolled-3.png")

            await page.keyboard.press("ArrowDown")
            down_ok = await wait_active(page, 3)
            await page.wait_for_timeout(500)
            await page.keyboard.press("ArrowUp")
            up_ok = await wait_active(page, 2)
            check("B3 键盘 ↑↓ 也能切屏", down_ok and up_ok, "ArrowDown 2->3, ArrowUp 3->2")

            # ---------------- C. 刷新后持久化 ----------------
            await page.reload(wait_until="domcontentloaded")
            await page.wait_for_selector("#dyPortrait", state="visible", timeout=20000)
            await page.wait_for_function(
                "() => document.querySelectorAll('.dy-slide').length >= 3", timeout=20000
            )
            await page.wait_for_timeout(1000)
            check(
                "C1 刷新后竖屏模式保持（localStorage 生效）",
                await page.evaluate("localStorage.getItem('douyin_ui_mode')") == "portrait"
                and await page.locator("#dyPortrait").count() == 1,
                "mode=portrait after reload",
            )

            # ---------------- D. 单击暂停 / 播放 ----------------
            await page.wait_for_function(
                "() => { const v = document.querySelector('.dy-slide.is-active video');"
                " return Boolean(v) && !v.paused; }",
                timeout=15000,
            )
            box = await page.locator(".dy-slide.is-active").bounding_box()
            center_x = box["x"] + box["width"] / 2
            center_y = box["y"] + box["height"] * 0.42
            await page.mouse.click(center_x, center_y)
            await page.wait_for_timeout(520)
            paused_state = await active_state(page)
            await page.mouse.click(center_x, center_y)
            await page.wait_for_timeout(520)
            resumed_state = await active_state(page)
            check(
                "D1 单击暂停/再点播放（抖音式点按）",
                paused_state is not None
                and paused_state["paused"] is True
                and paused_state["pausedClass"] is True
                and resumed_state is not None
                and resumed_state["paused"] is False,
                f"paused={paused_state['paused'] if paused_state else None}, "
                f"resumed={resumed_state['paused'] if resumed_state else None}",
            )

            # ---------------- E. 双击点赞（选一个当前账号未点赞的视频） ----------------
            unliked = await page.evaluate(
                """async () => {
                  const token = sessionStorage.getItem('douyin_token') || '';
                  const slides = Array.from(document.querySelectorAll('.dy-slide'));
                  for (const slide of slides) {
                    const id = Number(slide.dataset.videoId);
                    const resp = await fetch('/api/videos/' + id, {
                      headers: { Authorization: 'Bearer ' + token }, cache: 'no-store',
                    });
                    if (!resp.ok) continue;
                    const data = await resp.json();
                    if (!data.liked) {
                      return { index: Number(slide.dataset.index), id, count: Number(data.like_count) || 0 };
                    }
                  }
                  return null;
                }"""
            )
            if not unliked:
                # 重复跑脚本时前 8 条可能都被 user01 点过赞：先取消第 1 条，
                # 刷新后重新找，保证双击测试仍有 +1 的空间（只动测试点赞数据）。
                await page.evaluate(
                    """async () => {
                      const token = sessionStorage.getItem('douyin_token') || '';
                      const slide = document.querySelector('.dy-slide');
                      const id = Number(slide.dataset.videoId);
                      await fetch('/api/videos/' + id + '/like', {
                        method: 'DELETE', headers: { Authorization: 'Bearer ' + token },
                      });
                    }"""
                )
                await page.reload(wait_until="domcontentloaded")
                await page.wait_for_selector("#dyPortrait", state="visible", timeout=20000)
                await page.wait_for_function(
                    "() => document.querySelectorAll('.dy-slide').length >= 3", timeout=20000
                )
                await page.wait_for_timeout(900)
                unliked = await page.evaluate(
                    """async () => {
                      const token = sessionStorage.getItem('douyin_token') || '';
                      const slide = document.querySelector('.dy-slide');
                      const id = Number(slide.dataset.videoId);
                      const resp = await fetch('/api/videos/' + id, {
                        headers: { Authorization: 'Bearer ' + token }, cache: 'no-store',
                      });
                      const data = await resp.json();
                      return { index: 0, id, count: Number(data.like_count) || 0 };
                    }"""
                )
                check(
                    "E0b 重复运行：已取消一个点赞重置双击测试数据",
                    unliked is not None,
                    f"video={unliked['id'] if unliked else 'None'}",
                )
            like_index = unliked["index"] if unliked else 0
            like_before = unliked["count"] if unliked else 0
            check(
                "E0 找到未点赞视频用于双击测试",
                unliked is not None,
                f"video={unliked['id'] if unliked else 'None'}, likes={like_before}",
            )
            await page.evaluate(
                "(i) => { const f = document.querySelector('#dyFeed');"
                " if (f) f.scrollTo({ top: i * f.clientHeight }); }",
                like_index,
            )
            await wait_active(page, like_index)
            await page.wait_for_timeout(700)
            state_before = await active_state(page)
            box = await page.locator(".dy-slide.is-active").bounding_box()
            await page.mouse.dblclick(
                box["x"] + box["width"] / 2, box["y"] + box["height"] * 0.45
            )
            try:
                await page.wait_for_function(
                    "() => document.querySelector('.dy-slide.is-active .dy-act-like')?.dataset.liked === 'true'",
                    timeout=10000,
                )
                liked_ok = True
            except Exception:
                liked_ok = False
            await page.wait_for_timeout(800)
            state_after = await active_state(page)
            check(
                "E1 双击点赞：心形变红、点赞数 +1",
                liked_ok
                and state_after is not None
                and state_after["likeRaw"] == like_before + 1
                and "254, 44, 85" in state_after["likeFill"]
                and state_after["paused"] is False,
                f"count {like_before} -> {state_after['likeRaw'] if state_after else 'None'}, "
                f"fill={state_after['likeFill'] if state_after else ''}",
            )
            await page.wait_for_timeout(1800)  # 等 toast 淡出，截图更干净
            await screenshot(page, "03-liked.png")

            # ---------------- F. 评论抽屉 ----------------
            await page.locator(".dy-slide.is-active .dy-act-comment").click()
            await page.wait_for_selector("#dyComments.is-open", timeout=10000)
            await page.wait_for_timeout(1000)
            drawer = await page.evaluate(
                """() => {
                  const d = document.querySelector('#dyComments');
                  const r = d.getBoundingClientRect();
                  const list = document.querySelector('#dyCommentList');
                  return {
                    open: d.classList.contains('is-open'),
                    topRatio: r.top / innerHeight,
                    heightRatio: r.height / innerHeight,
                    count: document.querySelectorAll('.dy-comment').length,
                    overflow: getComputedStyle(list).overflowY,
                  };
                }"""
            )
            check(
                "F1 评论按钮打开底部半屏抽屉（不遮挡视频顶部、可滚动）",
                drawer["open"]
                and 0.28 <= drawer["topRatio"] <= 0.56
                and 0.4 <= drawer["heightRatio"] <= 0.66
                and drawer["overflow"] == "auto",
                f"top={drawer['topRatio']:.2f}, h={drawer['heightRatio']:.2f}, "
                f"overflow={drawer['overflow']}",
            )
            check(
                "F2 抽屉内加载到真实评论列表",
                drawer["count"] >= 1,
                f"comments={drawer['count']}",
            )
            await screenshot(page, "04-comments.png")

            count_text_before = (
                await page.locator(".dy-slide.is-active .dy-comment-count").inner_text()
            ).strip()
            try:
                count_before = int(count_text_before)
            except ValueError:
                count_before = 1

            async def handle_comments(route):
                if route.request.method != "POST":
                    await route.continue_()
                    return
                payload = json.loads(route.request.post_data or "{}")
                text = payload.get("content", "")
                match = re.search(r"/api/videos/(\d+)/comments", route.request.url)
                video_id = int(match.group(1)) if match else 0
                mock_hits.append(text)
                await route.fulfill(
                    status=201,
                    content_type="application/json",
                    body=json.dumps(
                        {
                            "deduplicated": False,
                            "comment": {
                                "id": 990001,
                                "video_id": video_id,
                                "user_id": 1,
                                "user": "改头换面了",
                                "parent_id": 0,
                                "parent_user": "",
                                "content": text,
                                "like_count": 0,
                                "liked": False,
                                "created_at": int(time.time()),
                            },
                            "comment_count": count_before + 1,
                        },
                        ensure_ascii=False,
                    ),
                )

            await page.route("**/api/videos/*/comments", handle_comments)
            unique_text = f"竖屏模式验收评论 {int(time.time())}"
            try:
                await page.fill("#dyCommentInput", unique_text)
                await page.click("#dyCommentSend")
                await page.wait_for_timeout(900)
                list_text = await page.locator("#dyCommentList").inner_text()
                count_text_after = (
                    await page.locator(".dy-slide.is-active .dy-comment-count").inner_text()
                ).strip()
                check(
                    "F3 抽屉内可发评论（前端 POST 用 mock 校验，不写生产库）",
                    unique_text in list_text
                    and len(mock_hits) == 1
                    and count_text_after == str(count_before + 1),
                    f"posted={len(mock_hits)}, count {count_text_before}->{count_text_after}",
                )
            finally:
                await page.unroute("**/api/videos/*/comments")

            await page.locator('[data-dy="drawer-close"]').click()
            await page.wait_for_timeout(400)
            check(
                "F4 评论抽屉可关闭",
                "is-open" not in (await page.locator("#dyComments").get_attribute("class") or ""),
                "drawer closed",
            )

            # ---------------- G. 切回桌面版 ----------------
            await page.click("#dySettings")
            await page.wait_for_selector("#uiModePortrait", timeout=10000)
            await page.wait_for_timeout(400)
            check(
                "G1 竖屏内齿轮可进设置页，开关显示已开启",
                await page.is_checked("#uiModePortrait"),
                "checked=true",
            )
            await page.uncheck("#uiModePortrait")
            await page.wait_for_timeout(1200)
            await page.wait_for_selector(".video-card", timeout=15000)
            check(
                "G2 切回桌面版立即生效并落盘",
                await page.evaluate("localStorage.getItem('douyin_ui_mode')") == "desktop"
                and await page.locator("#dyPortrait").count() == 0
                and await page.locator(".feed-grid").count() == 1,
                "mode=desktop, overlay=0",
            )
            await page.set_viewport_size({"width": 1280, "height": 800})
            await page.wait_for_timeout(800)
            columns = await page.evaluate(
                "() => getComputedStyle(document.querySelector('.feed-grid'))"
                ".gridTemplateColumns.split(' ').length"
            )
            check(
                "G3 桌面版原布局恢复（1280 下多列网格 + 顶栏/底栏）",
                columns >= 2
                and await page.locator(".topbar").is_visible()
                and await page.locator(".tabbar").is_visible(),
                f"columns={columns}",
            )
            await screenshot(page, "05-desktop.png")

            await page.reload(wait_until="domcontentloaded")
            await page.wait_for_selector(".video-card", timeout=20000)
            await page.wait_for_timeout(800)
            check(
                "G4 刷新后仍为桌面版（不回流竖屏）",
                await page.evaluate("localStorage.getItem('douyin_ui_mode')") == "desktop"
                and await page.locator("#dyPortrait").count() == 0,
                "mode=desktop after reload",
            )

            # ---------------- H. 1280×800 桌面视口下的竖屏 ----------------
            await page.click("#settingsBtn")
            await page.wait_for_selector("#uiModePortrait", timeout=10000)
            await page.check("#uiModePortrait")
            await page.wait_for_selector("#dyPortrait", state="visible", timeout=12000)
            await page.wait_for_function(
                "() => document.querySelectorAll('.dy-slide').length >= 3", timeout=20000
            )
            await page.wait_for_timeout(1200)
            frame = await page.evaluate(
                """() => {
                  const r = document.querySelector('#dyFrame').getBoundingClientRect();
                  return { x: r.x, y: r.y, width: r.width, height: r.height,
                           vw: innerWidth, vh: innerHeight };
                }"""
            )
            centered = abs(frame["x"] - (frame["vw"] - frame["width"]) / 2) <= 2
            check(
                "H1 1280×800 下竖屏画面居中成手机形状（宽 440）",
                frame["width"] <= 460
                and frame["height"] == frame["vh"]
                and centered,
                f"frame={frame['width']}x{frame['height']} @x={frame['x']}",
            )
            await screenshot(page, "06-feed-1280x800.png")

            check(
                "I1 无前端运行时错误（console error / pageerror）",
                not errors,
                "; ".join(errors[-3:])[:300] if errors else "none",
            )
        except Exception as exc:  # noqa: BLE001 - 验收脚本要如实报告失败
            check("脚本执行未中断", False, f"{type(exc).__name__}: {exc}")
        finally:
            await context.close()
            await browser.close()

    print()
    for line in DETAILS:
        print(line)
    print(f"checks={CHECKS} failures={FAILURES}")
    return 0 if FAILURES == 0 else 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="抖音竖屏模式 UI 验收")
    parser.add_argument("--base-url", default="http://127.0.0.1:30080", help="douyin 服务地址")
    args = parser.parse_args()
    sys.exit(asyncio.run(main(args.base_url.rstrip("/"))))
