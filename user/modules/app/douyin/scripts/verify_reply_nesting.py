# -*- coding: utf-8 -*-
"""评论回复嵌套 headless 验证 + 截图（Playwright Python，仅 headless）。

验证点：
  1. 注册登录 -> /#/video/1 发一级评论 -> 点「回复」后 placeholder/取消按钮/聚焦/滚动；
  2. 发送回复后 DOM 里回复嵌套在父评论的 .comment-replies 内（.comment.reply）；
  3. 缩进/左边框/头像尺寸（桌面 32px / 2px / 26px）；
  4. 「回复 @xxx：」目标行；父评论不在当前页 -> 孤儿回复 + 提示；不显示 @自己；
  5. console/pageerror/HTTP>=400 均为 0；截图 static/screenshots/13-comment-reply.png。

用法：python3 user/modules/app/douyin/scripts/verify_reply_nesting.py
"""
import asyncio
import os
import sys
import time
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "static" / "screenshots"
BASE = os.environ.get("BASE", "http://127.0.0.1:30080")
STAMP = str(int(time.time()))
EMAIL = f"reply{STAMP}@example.com"
NICKNAME = f"回复测试{STAMP[-6:]}"
PASSWORD = "reply-pass-123"

console_errors = []
page_errors = []
http_errors = []


async def shot(page, name, full=False):
    style = None
    if full:
        style = await page.add_style_tag(
            content=".tabbar{display:none!important}.toast{display:none!important}"
        )
    await page.screenshot(path=str(OUT / name), full_page=full)
    if style is not None:
        await style.evaluate("el => el.remove()")
    print(f"SHOT {name}")


async def main():
    OUT.mkdir(parents=True, exist_ok=True)
    async with async_playwright() as p:
        browser = await p.chromium.launch(
            headless=True, args=["--no-sandbox", "--hide-scrollbars"]
        )
        context = await browser.new_context(
            viewport={"width": 1100, "height": 900}, device_scale_factor=1
        )
        page = await context.new_page()
        page.on(
            "console",
            lambda msg: console_errors.append(f"[{msg.type}] {msg.text}")
            if msg.type == "error"
            else None,
        )
        page.on("pageerror", lambda exc: page_errors.append(str(exc)))
        page.on(
            "response",
            lambda res: http_errors.append(f"{res.status} {res.url}")
            if res.status >= 400
            else None,
        )

        # 1) 注册（同时建立登录态）
        await page.goto(BASE + "/#/login", wait_until="domcontentloaded")
        await page.wait_for_selector("#authForm", timeout=15000)
        await page.click("[data-action='auth-mode'][data-mode='register']")
        await page.wait_for_selector("#authNickname", timeout=5000)
        await page.fill("#authAccount", EMAIL)
        await page.fill("#authNickname", NICKNAME)
        await page.fill("#authPassword", PASSWORD)
        await page.click("#authSubmit")
        await page.wait_for_selector(".feed-grid", timeout=20000)
        print(f"REGISTERED {NICKNAME}")

        # 2) 视频详情页发一级评论
        await page.goto(BASE + "/#/video/1", wait_until="domcontentloaded")
        await page.wait_for_selector("#commentForm", timeout=15000)
        root_text = f"一级评论 {STAMP}"
        reply_text = f"嵌套回复 {STAMP}"
        await page.fill("#commentInput", root_text)
        await page.click("#commentForm button[type='submit']")
        await page.wait_for_function(
            "(t) => [...document.querySelectorAll('#commentList .comment')]"
            ".some(n => n.dataset.depth === '0' && n.textContent.includes(t))",
            arg=root_text,
            timeout=20000,
        )
        root_id = await page.evaluate(
            "(t) => { const n = [...document.querySelectorAll('#commentList .comment')]"
            ".find(x => x.dataset.depth === '0' && x.textContent.includes(t));"
            "return n ? Number(n.dataset.commentId) : 0; }",
            root_text,
        )
        assert root_id > 0, root_id
        print(f"ROOT_COMMENT {root_id}")

        # 3) 点「回复」：placeholder / 取消按钮 / 聚焦 / 滚动到输入框
        await page.click(
            f".comment[data-comment-id='{root_id}'] [data-action='reply-comment']"
        )
        placeholder = await page.get_attribute("#commentInput", "placeholder")
        assert placeholder == f"回复 @{NICKNAME}", placeholder
        assert await page.is_visible("#cancelReplyBtn"), "取消回复按钮应可见"
        focused = await page.evaluate(
            "() => document.activeElement && document.activeElement.id"
        )
        assert focused == "commentInput", focused
        await page.wait_for_timeout(600)
        in_view = await page.evaluate(
            """() => {
                const r = document.querySelector('#commentInput').getBoundingClientRect();
                return r.top >= 0 && r.bottom <= window.innerHeight;
            }"""
        )
        assert in_view, "输入框应滚动到视口内"
        print(f"REPLY_COMPOSER placeholder={placeholder} focused=ok scrolled=ok")

        # 4) 发送回复 -> 断言嵌套在父评论下
        await page.fill("#commentInput", reply_text)
        await page.click("#commentForm button[type='submit']")
        await page.wait_for_function(
            """(pid) => {
                const p = document.querySelector(`.comment[data-comment-id="${pid}"]`);
                if (!p) return false;
                const r = p.querySelector('.comment-replies > .comment.reply');
                return !!r && Number(r.dataset.parentId) === Number(pid)
                    && r.textContent.includes('嵌套回复');
            }""",
            arg=root_id,
            timeout=20000,
        )
        info = await page.evaluate(
            """(pid) => {
                const p = document.querySelector(`.comment[data-comment-id="${pid}"]`);
                const r = p.querySelector('.comment-replies > .comment.reply');
                const s = getComputedStyle(r);
                const av = getComputedStyle(r.querySelector('.avatar'));
                const target = r.querySelector('.reply-target');
                return {
                    replyId: Number(r.dataset.commentId),
                    parentId: Number(r.dataset.parentId),
                    depth: r.dataset.depth,
                    inReplies: r.parentElement.classList.contains('comment-replies'),
                    holderId: Number(r.parentElement.closest('.comment').dataset.commentId),
                    marginLeft: s.marginLeft,
                    borderLeft: s.borderLeftWidth,
                    avatarWidth: av.width,
                    target: target ? target.textContent.trim() : '',
                    orphan: r.classList.contains('orphan'),
                };
            }""",
            root_id,
        )
        assert info["inReplies"], info
        assert info["holderId"] == root_id, info
        assert info["parentId"] == root_id, info
        assert info["depth"] == "1", info
        assert info["marginLeft"] == "32px", info
        assert info["borderLeft"] == "2px", info
        assert info["avatarWidth"] == "26px", info
        # 回复的是自己刚发的一级评论：按需求不显示 @自己，只显示「回复：」
        assert info["target"] == "回复：", info
        assert info["orphan"] is False, info
        print(f"NESTED_SELF {info}")

        # 4b) 回复别人的一级评论 -> 「回复 @xxx：」
        other = await page.evaluate(
            """(selfName) => {
                const nodes = [...document.querySelectorAll('#commentList > .comment[data-depth="0"]')];
                for (const n of nodes) {
                    const btn = n.querySelector('[data-action="reply-comment"]');
                    const name = btn ? btn.dataset.user : '';
                    if (name && name !== selfName) {
                        return {id: Number(n.dataset.commentId), user: name};
                    }
                }
                return null;
            }""",
            NICKNAME,
        )
        assert other, "应能找到别人的一级评论"
        other_text = f"跨用户回复 {STAMP}"
        await page.click(
            f".comment[data-comment-id='{other['id']}'] [data-action='reply-comment']"
        )
        assert await page.get_attribute("#commentInput", "placeholder") == f"回复 @{other['user']}"
        await page.fill("#commentInput", other_text)
        await page.click("#commentForm button[type='submit']")
        await page.wait_for_function(
            """(args) => {
                const p = document.querySelector(`.comment[data-comment-id="${args[0]}"]`);
                if (!p) return false;
                return [...p.querySelectorAll('.comment-replies > .comment.reply')]
                    .some((n) => n.textContent.includes(args[1]));
            }""",
            arg=[other["id"], other_text],
            timeout=20000,
        )
        cross = await page.evaluate(
            """(args) => {
                const p = document.querySelector(`.comment[data-comment-id="${args[0]}"]`);
                const r = [...p.querySelectorAll('.comment-replies > .comment.reply')]
                    .find((n) => n.textContent.includes(args[1]));
                const target = r.querySelector('.reply-target');
                return {
                    parentId: Number(r.dataset.parentId),
                    holderId: Number(r.parentElement.closest('.comment').dataset.commentId),
                    target: target ? target.textContent.trim() : '',
                    marginLeft: getComputedStyle(r).marginLeft,
                };
            }""",
            [other["id"], other_text],
        )
        assert cross["parentId"] == other["id"], cross
        assert cross["holderId"] == other["id"], cross
        assert cross["target"] == f"回复 @{other['user']}：", cross
        assert cross["marginLeft"] == "32px", cross
        print(f"NESTED_OTHER {cross}")

        # 5) 孤儿回复 + 不显示 @自己（用真实页面里的分组函数构造数据）
        probe = await page.evaluate(
            """(args) => {
                const selfName = args[0];
                const html = commentListHtml([
                    {id: 9001, user_id: 1, user: '甲', parent_id: 0, parent_user: '',
                     content: '根评论', like_count: 0, created_at: 1},
                    {id: 9002, user_id: 2, user: '乙', parent_id: 777,
                     parent_user: '已翻页用户', content: '孤儿回复', like_count: 0, created_at: 2},
                    {id: 9003, user_id: 3, user: '丙', parent_id: 9001,
                     parent_user: selfName, content: '回复自己', like_count: 0, created_at: 3},
                ]);
                const box = document.createElement('div');
                box.innerHTML = html;
                document.body.appendChild(box);
                const orphan = box.querySelector('.comment-orphans .comment.reply.orphan');
                const selfReply = box.querySelector(
                    '.comment[data-comment-id="9003"] .reply-target');
                const res = {
                    hasOrphanBox: !!box.querySelector('.comment-orphans'),
                    orphanParentId: orphan ? Number(orphan.dataset.parentId) : 0,
                    orphanText: orphan ? orphan.textContent : '',
                    orphanNote: box.querySelector('.orphan-note')
                        ? box.querySelector('.orphan-note').textContent : '',
                    selfTarget: selfReply ? selfReply.textContent.trim() : '',
                };
                box.remove();
                return res;
            }""",
            [NICKNAME],
        )
        assert probe["hasOrphanBox"], probe
        assert probe["orphanParentId"] == 777, probe
        assert "回复 @已翻页用户" in probe["orphanText"], probe
        assert "不在当前页" in probe["orphanNote"], probe
        assert probe["selfTarget"] == "回复：", probe
        print(f"ORPHAN_SELF @self_hidden=ok orphan=ok")

        # 6) 截图（整页，含嵌套回复）
        await page.evaluate(
            """(pid) => {
                const p = document.querySelector(`.comment[data-comment-id="${pid}"]`);
                if (p) p.scrollIntoView({ block: 'center' });
            }""",
            root_id,
        )
        await page.wait_for_timeout(500)
        await page.screenshot(path=str(OUT / "13-comment-reply.png"))
        print("SHOT 13-comment-reply.png")

        # 7) 移动端：320px~390px 下缩进收敛、不横向溢出
        await page.set_viewport_size({"width": 390, "height": 844})
        await page.wait_for_timeout(300)
        mobile = await page.evaluate(
            """(pid) => {
                const p = document.querySelector(`.comment[data-comment-id="${pid}"]`);
                const r = p.querySelector('.comment.reply');
                return {
                    marginLeft: getComputedStyle(r).marginLeft,
                    overflow: document.documentElement.scrollWidth > window.innerWidth + 1,
                };
            }""",
            root_id,
        )
        assert mobile["marginLeft"] == "16px", mobile
        assert mobile["overflow"] is False, mobile
        print(f"MOBILE {mobile}")

        await browser.close()

    errors = console_errors + page_errors + http_errors
    print(
        f"ERRORS console={len(console_errors)} page={len(page_errors)} "
        f"http={len(http_errors)}"
    )
    for err in errors:
        print("  " + err)
    assert not errors, errors
    print("RESULT ok")


if __name__ == "__main__":
    asyncio.run(main())
