#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H47：抖音评论区「真实化」种子脚本（可重复执行 / 幂等）。

做两件事：
  1. 清理：把 E2E / R6-B / R7- / fuzz / test 前缀、纯数字（1-4 位）、
     纯标点短内容等测试残留评论硬删（连同其子孙回复），并重算受影响视频的
     comment_count。
  2. 种子：为 feed 前 20 个已发布视频生成 6-15 条一级评论 + 1-4 条回复。
     评论按视频标签/标题从分主题语料池抽取，回复带 `@昵称` 且与父评论语义相关；
     作者只用 user01..user30（52 个用户里另外 22 个是 E2E 测试账号），
     created_at 落在视频发布后、过去 30 天内，like_count 偏态分布 0-500。

幂等：
  - 清理每次重跑都是 0 条（已删）；
  - 种子以 (video_id, content) 为键查重，重复执行跳过已有评论；
  - 每个视频用固定随机种子，生成结果确定性可复现。

用法：
  # 预览（不写库）
  python3 user/modules/app/douyin/scripts/seed_comments_real.py --dry-run
  # 对隔离库执行（30198 验证）
  python3 .../seed_comments_real.py --db /var/tmp/douyin-h47/douyin.db --apply
  # 生产执行（先备份 data/douyin.db）
  python3 .../seed_comments_real.py --apply

输出：清理条数 / 新增一级与回复数 / 跳过数，末行 `seed_comments_real ok`。
"""
import argparse
import random
import re
import sqlite3
import sys
import time
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = Path(__file__).resolve().parents[1]
DEFAULT_DB = BASE / "data" / "douyin.db"
PASSWORD_USERS = 30  # user01..user30 是真实用户；31+ 是 E2E/时长测试账号

# ---------------------------------------------------------------- 语料池
# 每个标签的评论都带该主题的具体名词/细节，禁止跨标签混用。
TAG_POOLS = {
    "游戏": [
        "这波操作反应真快", "什么游戏，求个名字", "这连招练了多久", "这走位有点东西",
        "帧数看着挺稳", "键盘还是手柄", "这关我卡了一周", "队友配合真好",
        "这波反杀太爽了", "现在什么段位", "这操作我能学会吗", "细节处理可以",
        "这游戏我玩过，第二关特别难", "手柄玩这个舒服吗",
    ],
    "体育": [
        "这球感绝了", "什么场地，塑胶还是木地板", "这动作核心力量要求挺高", "慢放看更清楚",
        "平时怎么练的", "这弹跳力可以", "落地缓冲做得好", "这步频太快了",
        "求个训练方法", "有专业队的感觉了", "这起跑反应可以", "这体能储备真够",
        "比赛里这球能进十佳", "这姿势容易伤膝盖吗",
    ],
    "影视": [
        "这镜头语言可以", "什么片子，求片名", "这段配乐是哪部", "剪辑节奏舒服",
        "演技在线", "这个转场怎么做的", "光影用得真好", "求个片单",
        "这台词太熟了", "结尾那个镜头绝了", "这长镜头是一镜到底吧", "什么摄影机拍的",
        "这色调像胶片", "求个完整片段",
    ],
    "汽车": [
        "这声浪好听", "什么型号", "这过弯挺稳", "多少钱落地",
        "手动挡吗", "这颜色少见", "这姿态改过吧", "轮胎什么规格",
        "这提速可以", "求个改装清单", "这刹车点头控制得好", "这车日常代步油耗多少",
        "这排气是改过的吧", "这底盘高度能下地库吗",
    ],
    "生活": [
        "太真实了", "这不就是我", "同款日常", "哈哈哈哈笑死",
        "我也这样", "细节太真实了", "演我本人", "这就是我的生活",
        "谁懂啊", "看着就舒服", "这状态我羡慕了", "我家也这样",
        "这条建议置顶", "评论区都是自己人",
    ],
    "摄影": [
        "这构图舒服", "什么镜头拍的", "光线怎么打的", "后期调色求参数",
        "这焦外好看", "机位在哪", "这色温偏暖还是偏冷", "宽容度可以",
        "求个拍摄思路", "这快门速度多少", "这逆光压得住", "这前景用得巧",
        "这组是接片吗", "求个原图看看",
    ],
    "搞笑": [
        "哈哈哈哈", "笑不活了", "这梗我懂", "第二遍才看懂",
        "谁懂啊", "太损了", "我笑出声了", "这反转没想到",
        "救命好好笑", "建议加个字幕", "这表情管理失败", "我宣布这是本期最佳",
        "这配乐一响我就知道要出事", "笑点密集",
    ],
    "美妆": [
        "这色号显白", "什么牌子", "持妆多久", "这手法要练多久",
        "干皮能用吗", "求个链接", "这底妆服帖", "黄皮能驾驭吗",
        "这眼妆好看", "求个详细教程", "这遮瑕力可以", "这口红什么色号",
        "这妆感不重", "油皮夏天会脱吗",
    ],
    "科技": [
        "什么设备", "这参数可以", "求型号", "价格多少",
        "这散热行吗", "接口够用吗", "这屏幕素质不错", "续航怎么样",
        "求个链接", "这配置打游戏够吗", "这代提升大吗", "这尺寸放包里方便",
        "这价格有点香", "求个实测数据",
    ],
    "穿搭": [
        "求链接", "这套配色好看", "身高体重多少", "哪买的",
        "这版型显瘦", "鞋子是什么", "这颜色挑人吗", "求同款",
        "这叠穿有想法", "小个子能穿吗", "这面料垂感好", "这腰带哪买的",
        "这套上班能穿吗", "求个尺码建议",
    ],
    "音乐": [
        "这歌叫什么", "副歌好听", "什么乐器", "求歌名",
        "这现场稳", "循环一下午了", "这编曲有感觉", "求个完整版",
        "这嗓音绝了", "什么风格的", "这鼓点舒服", "这歌适合开车听",
        "这版比原唱好听", "求个歌单",
    ],
    "健身": [
        "这重量多少", "动作标准", "练了多久", "核心怎么发力",
        "这背阔可以", "求训练计划", "这组数怎么安排的", "深蹲这个深度可以",
        "求个饮食建议", "这线条练出来了", "这动作容易伤腰吗", "组间休息多久",
        "这重量我做不了", "求个新手计划",
    ],
    "宠物": [
        "这猫太可爱了", "什么品种", "几个月大", "这毛色好看",
        "我家也这样", "求猫粮", "这猫好乖", "这眼神绝了",
        "求个链接", "这猫会拆家吗", "这睡姿笑死", "这猫多大了",
        "这毛掉得厉害吗", "这猫粘人吗",
    ],
    "旅行": [
        "这是哪", "几月份去合适", "人多吗", "求路线",
        "这景色值了", "住宿怎么订", "这地方要门票吗", "求个攻略",
        "这天气怎么样", "一个人去安全吗", "这地方适合带娃吗", "这季节去冷不冷",
        "求个机位", "这趟花了多少",
    ],
    "美食": [
        "看饿了", "哪家店", "求教程", "这火候绝了",
        "什么做法", "求地址", "这色泽可以", "这酱怎么调的",
        "求个配方", "几个人吃合适", "这菜看着下饭", "这刀工可以",
        "这汤炖了多久", "求个详细步骤",
    ],
    "城市": [
        "这机位在哪", "哪个城市", "这街景有感觉", "什么时候拍的",
        "人少吗", "这楼拍得好看", "求个坐标", "这光线下班路上吧",
        "这街道有味道", "求个拍摄时间", "这城市我待过三年", "这角度像电影",
        "这地方现在拆了吗", "求个散步路线",
    ],
    "数码": [
        "什么型号", "这屏幕素质", "续航怎么样", "求链接",
        "这价格可以", "这手感如何", "这接口够用吗", "求个测评",
        "这发热控制行吗", "这代值得换吗", "这重量通勤方便", "这系统流畅吗",
        "这配件哪买的", "求个对比",
    ],
    "情感": [
        "看哭了", "说到心里了", "这文案扎心", "同款经历",
        "抱抱", "后来呢", "这感觉我懂", "深夜刷到这条",
        "谢谢你说出来", "有被安慰到", "这结局我没猜到", "我也在等一个答案",
        "这句话我记下了", "希望你一切都好",
    ],
    "读书": [
        "什么书", "求书名", "这段写得真好", "已加入书单",
        "哪个版本", "这作者还有别的书吗", "看到第几章了", "这本适合入门吗",
        "求个读书笔记", "这段我划了", "这本书我读了三年", "这翻译怎么样",
        "求个阅读顺序", "这观点有意思",
    ],
    "户外": [
        "这是哪条线", "难度大吗", "装备求清单", "几月去合适",
        "这营地不错", "这路好走吗", "求个轨迹", "一个人去可以吗",
        "这天气变化快吗", "这装备多少钱", "这地方信号怎么样", "这季节有蛇吗",
        "求个营地推荐", "这水源方便吗",
    ],
    "手工": [
        "这手艺可以", "什么材料", "求教程", "做了多久",
        "工具哪买的", "这细节处理得好", "新手能做吗", "求个图纸",
        "这配色好看", "求个链接", "这打磨到多少目", "这漆是什么漆",
        "这榫卯结构吗", "求个尺寸",
    ],
    "舞蹈": [
        "这动作怎么练", "什么舞种", "卡点舒服", "学多久能这样",
        "求分解", "这控制力可以", "这转圈稳", "求个教学",
        "这音乐配得好", "这力度绝了", "这动作伤膝盖吗", "这基本功练了几年",
        "这编舞是谁的", "求个慢放",
    ],
    "财经": [
        "这波怎么看", "什么标的", "数据来源哪", "讲得清楚",
        "求个复盘", "这逻辑可以", "这仓位多少", "风险怎么控",
        "求个入门书", "这波我踏空了", "这数据在哪查", "这策略回测过吗",
        "这观点有分歧", "求个详细拆解",
    ],
    "教育": [
        "这个方法有用吗", "求详细", "适合几年级", "已收藏",
        "讲得比老师清楚", "这思路可以", "求个练习", "这方法我试过",
        "求个资料", "这总结到位", "这适合零基础吗", "这方法要坚持多久",
        "求个例题", "这讲法孩子能听懂",
    ],
}

MATERIAL_POOL = [
    "这个素材不错", "在哪个素材站找的", "能商用吗", "已收藏",
    "这段适合做片头", "原片是 4K 吗", "求无水印版", "这运镜可以",
    "这段时长刚好", "这光线太适合调色了", "这段剪进 vlog 很合适",
    "求个下载链接", "这实拍质感可以", "找了半天这种镜头",
    "这镜头运动稳", "这段有版权吗",
]

INTERACTION_POOL = [
    "已关注，蹲后续", "第一次刷到，关注了", "这期质量可以", "求更新",
    "博主回一下", "这个转场怎么做的", "声音好听", "画面质感好棒",
    "这期剪得舒服", "收藏了慢慢看",
]

REPLY_QUESTION = [
    "同问", "我也想知道", "+1", "蹲一个答案", "问到点子上了",
    "我也想问这个", "楼主知道了踢我一下", "同求",
]

REPLY_STATEMENT = [
    "确实", "楼上说得对", "+1", "说到我心里了", "哈哈哈是这样",
    "同感", "我也发现了", "已赞", "这条说到点上", "我也是这么想的",
]

REPLY_AUTHOR_QUESTION = [
    "这个我回头单独出一期", "下期安排", "后面会多拍点这个",
    "收到，这就去准备", "下期讲这个",
]

REPLY_AUTHOR_STATEMENT = [
    "谢谢支持", "感谢喜欢", "这条我记下了", "谢谢，继续拍",
]

# 非素材标题的关键词 -> 主题（标题优先于标签；标签可能被随机分配错）。
TITLE_TOPICS = [
    (("海浪", "浪花", "礁石"), "旅行"),
    (("瀑布", "森林"), "旅行"),
    (("日落", "草原"), "摄影"),
    (("人像", "跟拍", "夜色"), "摄影"),
    (("派对", "露台"), "生活"),
    (("菜", "备菜", "美食"), "美食"),
    (("猫", "狗"), "宠物"),
    (("健身", "硬拉", "训练"), "健身"),
    (("穿搭", "衬衫"), "穿搭"),
    (("口红", "底妆"), "美妆"),
    (("游戏", "通关"), "游戏"),
    (("电影", "长镜头"), "影视"),
    (("徒步", "露营"), "户外"),
    (("代码", "开源"), "科技"),
]

BAD_PATTERN = re.compile(
    r"^(E2E 评论|E2E 上传|R6-B\d*|R7-|R3评论|fuzz|test|回归主评论|回归自回复)")
PURE_NUMBER = re.compile(r"^\d{1,4}$")
PURE_PUNCT = re.compile(r"^[?？。，!！]{1,3}$")
LOW_VALUE = {"好了", "嗯", "哦", "啊", "。", "？", "?", "555", "999"}


def is_low_value(content):
    text = (content or "").strip()
    if not text:
        return True
    if BAD_PATTERN.match(text):
        return True
    if PURE_NUMBER.match(text) or PURE_PUNCT.match(text):
        return True
    if text in LOW_VALUE:
        return True
    return False


def tags_of(conn, video_id):
    rows = conn.execute(
        "SELECT t.name FROM video_tags vt JOIN tags t ON t.id = vt.tag_id "
        "WHERE vt.video_id = ? ORDER BY t.id", (video_id,)).fetchall()
    return [row[0] for row in rows]


def topic_of(title, tags):
    for keywords, topic in TITLE_TOPICS:
        if any(word in title for word in keywords):
            return topic
    usable = [tag for tag in tags if tag in TAG_POOLS and tag != "测试"]
    return usable[0] if usable else "生活"


def build_plan(video, tags, users, now, existing_roots, existing_replies):
    """确定性生成「补足」计划：need = target - 已有一级/回复数。

    existing_roots: [{id, content, nickname, user_id, created_at, like_count}]
    语义是「清理后补足到 6-15 条」，不是「有评论就整段跳过」：
      - 已有一级 < target 时补差额，内容避开已有评论；
      - 已有一级 >= target 时不新增（幂等），但仍保证回复 >=1。
    """
    rng = random.Random(20261204 * 1000 + int(video["id"]))
    title = video["title"]
    material_video = title.startswith("实拍素材")
    topic = topic_of(title, tags)
    secondary = next((tag for tag in tags if tag in TAG_POOLS
                      and tag != "测试" and tag != topic), None)
    target = rng.choices([6, 7, 8, 9, 10, 11, 12, 13, 14, 15],
                         weights=[2, 3, 5, 6, 7, 7, 6, 5, 3, 2])[0]
    # 空评论区：一次生成 6-15 条；已有评论：只补到下限 6 条
    # （已有 6-15 条视为达标，不重复补；>15 条也不删真实评论）。
    need_roots = target if not existing_roots else max(0, 6 - len(existing_roots))
    reply_target = rng.randint(1, 4)
    # 回复只要求「每个视频至少 1 条」：已有任何回复就不再补，
    # 否则重复执行会因 rng 序列变化不断补出不同内容的回复（不幂等）。
    need_replies = reply_target if existing_replies == 0 else 0

    existing_texts = {row["content"] for row in existing_roots}
    primary_pool = list(TAG_POOLS.get(topic, TAG_POOLS["生活"]))
    secondary_pool = list(TAG_POOLS.get(secondary, [])) if secondary else []
    label_candidates = [item for item in primary_pool + secondary_pool
                        if item not in existing_texts]
    material_candidates = [item for item in MATERIAL_POOL
                           if item not in existing_texts]
    rng.shuffle(label_candidates)
    rng.shuffle(material_candidates)
    picked = []
    # 至少 1 条与标签/内容相关的评论，避免补位只剩素材通用句。
    if need_roots and label_candidates:
        picked.append(label_candidates.pop())
    rest = label_candidates + material_candidates
    rng.shuffle(rest)
    while len(picked) < need_roots and rest:
        picked.append(rest.pop())
    if len(picked) < need_roots and material_video:
        number = re.search(r"素材\s*(\d+)", title)
        seconds = re.search(r"·\s*(\d+)\s*秒", title)
        extras = []
        if number:
            extras.append(f"第 {int(number.group(1))} 期了，素材库越来越全")
        if seconds:
            extras.append(f"{int(seconds.group(1))} 秒这个长度剪 vlog 刚好")
        extras = [item for item in extras if item not in existing_texts]
        picked.extend(extras[:need_roots - len(picked)])
    picked = picked[:need_roots]

    author_pool = [user for user in users if user["id"] != video["author_id"]]
    rng.shuffle(author_pool)
    start = max(int(video["created_at"]) + 60, now - 30 * 86400)
    end = max(start + 60, now - 60)
    root_plan = []
    for index, content in enumerate(picked):
        author = author_pool[index % len(author_pool)]
        stamp = start + int((end - start) * rng.betavariate(1.2, 2.8))
        if rng.random() < 0.12:
            likes = rng.randint(120, 500)
        else:
            likes = int(500 * rng.betavariate(0.75, 5.0))
        root_plan.append({
            "content": content, "user_id": author["id"],
            "nickname": author["nickname"], "created_at": stamp,
            "like_count": likes,
        })

    parents = list(existing_roots) + root_plan
    replies = []
    for _ in range(need_replies):
        if not parents:
            break
        parent = rng.choice(parents)
        question = any(word in parent["content"] for word in
                       ("?", "？", "吗", "多少", "什么", "怎么", "哪", "求"))
        author_reply = rng.random() < 0.3
        if author_reply:
            reply_author = {"id": video["author_id"], "nickname": video["author"]}
            text = rng.choice(REPLY_AUTHOR_QUESTION if question
                              else REPLY_AUTHOR_STATEMENT)
        else:
            candidates = [user for user in author_pool
                          if user["id"] != parent["user_id"]]
            if not candidates:
                candidates = author_pool
            reply_author = rng.choice(candidates)
            text = rng.choice(REPLY_QUESTION if question else REPLY_STATEMENT)
        stamp = min(parent["created_at"] + rng.randint(60, 6 * 3600), now - 30)
        replies.append({
            "parent": parent,
            "content": f"@{parent['nickname']} {text}",
            "user_id": reply_author["id"],
            "nickname": reply_author["nickname"],
            "created_at": stamp,
            "like_count": int(60 * rng.betavariate(0.8, 4.0)),
        })
    return root_plan, replies


def clean(conn, apply):
    # 全库扫描（不只前 20 视频）：测试残留可能挂任何视频。
    rows = conn.execute(
        "SELECT id, video_id, content, like_count FROM comments").fetchall()
    # 只删「内容匹配占位且没被点过赞」的；like_count>=1 视为真人互动保留。
    bad = [row for row in rows if is_low_value(row[2]) and row[3] < 1]
    if not bad:
        return 0, set()
    bad_ids = {row[0] for row in bad}
    video_ids = {row[1] for row in bad}
    # 递归收集子孙回复（父评论删掉后不能留孤儿）。
    doomed = set(bad_ids)
    frontier = set(bad_ids)
    while frontier:
        marks = ",".join("?" * len(frontier))
        children = conn.execute(
            f"SELECT id, video_id FROM comments WHERE parent_id IN ({marks})",
            tuple(frontier)).fetchall()
        frontier = {row[0] for row in children} - doomed
        for row in children:
            video_ids.add(row[1])
        doomed |= frontier
    if apply:
        ordered = sorted(doomed)
        for start in range(0, len(ordered), 400):
            chunk = ordered[start:start + 400]
            marks = ",".join("?" * len(chunk))
            conn.execute(f"DELETE FROM comments WHERE id IN ({marks})", tuple(chunk))
        conn.commit()
    return len(doomed), video_ids


def recalc_comment_counts(conn, video_ids):
    if not video_ids:
        return 0
    updated = 0
    for video_id in video_ids:
        total = conn.execute(
            "SELECT COUNT(*) FROM comments WHERE video_id = ?", (video_id,)).fetchone()[0]
        conn.execute("UPDATE videos SET comment_count = ? WHERE id = ?",
                     (min(total, 50), video_id))
        updated += 1
    conn.commit()
    return updated


def insert_video(conn, video, root_plan, replies, apply):
    added_roots = added_replies = skipped = 0
    existing = {row[0]: row[1] for row in conn.execute(
        "SELECT content, id FROM comments WHERE video_id = ?", (video["id"],))}
    for index, item in enumerate(root_plan):
        if item["content"] in existing:
            skipped += 1
            continue
        if not apply:
            item["id"] = -(index + 1)  # dry-run 占位，仅用于回复计数
            added_roots += 1
            continue
        cursor = conn.execute(
            "INSERT INTO comments(video_id, user_id, parent_id, content, like_count, created_at) "
            "VALUES(?, ?, NULL, ?, ?, ?)",
            (video["id"], item["user_id"], item["content"],
             item["like_count"], item["created_at"]))
        item["id"] = cursor.lastrowid
        existing[item["content"]] = item["id"]
        added_roots += 1
    for item in replies:
        if item["content"] in existing:
            skipped += 1
            continue
        if not apply:
            added_replies += 1
            continue
        parent = item["parent"]
        parent_id = parent.get("id") or existing.get(parent["content"], 0)
        if not parent_id:
            skipped += 1
            continue
        conn.execute(
            "INSERT INTO comments(video_id, user_id, parent_id, content, like_count, created_at) "
            "VALUES(?, ?, ?, ?, ?, ?)",
            (video["id"], item["user_id"], parent_id,
             item["content"], item["like_count"], item["created_at"]))
        existing[item["content"]] = 0
        added_replies += 1
    if apply:
        conn.commit()
    return added_roots, added_replies, skipped


def main():
    parser = argparse.ArgumentParser(description="H47 评论区真实化种子")
    parser.add_argument("--db", default=str(DEFAULT_DB), help="SQLite 库路径")
    parser.add_argument("--apply", action="store_true", help="实际写库（默认只预览）")
    parser.add_argument("--samples", type=int, default=0, help="打印 N 条样本")
    args = parser.parse_args()
    db_path = Path(args.db)
    if not db_path.is_file():
        raise SystemExit(f"数据库不存在: {db_path}")
    conn = sqlite3.connect(str(db_path))
    conn.execute("PRAGMA foreign_keys = ON")
    now = int(time.time())
    before = conn.execute("SELECT COUNT(*) FROM comments").fetchone()[0]

    removed, affected = clean(conn, args.apply)
    retained = before - removed
    video_ids = [row[0] for row in conn.execute(
        "SELECT id FROM videos WHERE status = 'published' "
        "ORDER BY created_at DESC, id DESC LIMIT 20")]
    users = [{"id": row[0], "nickname": row[1]} for row in conn.execute(
        "SELECT id, nickname FROM users WHERE id <= ? AND status = 'active' "
        "ORDER BY id", (PASSWORD_USERS,))]
    if len(users) < 5:
        raise SystemExit("真实用户不足（user01..user30）")
    total_roots = total_replies = total_skipped = 0
    samples = []
    for video_id in video_ids:
        video = conn.execute(
            "SELECT id, author_id, title, created_at FROM videos WHERE id = ?",
            (video_id,)).fetchone()
        if not video:
            continue
        author = conn.execute("SELECT nickname FROM users WHERE id = ?",
                              (video[1],)).fetchone()
        video_row = {"id": video[0], "author_id": video[1], "title": video[2],
                     "created_at": video[3], "author": author[0] if author else ""}
        tags = tags_of(conn, video_id)
        existing_roots = [
            {"id": row[0], "content": row[1], "nickname": row[2],
             "user_id": row[3], "created_at": row[4], "like_count": row[5]}
            for row in conn.execute(
                "SELECT c.id, c.content, u.nickname, c.user_id, c.created_at, "
                "c.like_count FROM comments c JOIN users u ON u.id = c.user_id "
                "WHERE c.video_id = ? AND (c.parent_id IS NULL OR c.parent_id = 0) "
                "ORDER BY c.id", (video_id,))]
        existing_replies = conn.execute(
            "SELECT COUNT(*) FROM comments WHERE video_id = ? "
            "AND parent_id IS NOT NULL AND parent_id <> 0",
            (video_id,)).fetchone()[0]
        root_plan, replies = build_plan(video_row, tags, users, now,
                                        existing_roots, existing_replies)
        roots, reps, skipped = insert_video(conn, video_row, root_plan, replies,
                                            args.apply)
        total_roots += roots
        total_replies += reps
        total_skipped += skipped
        affected.add(video_id)
        pool = [(item["nickname"], item["content"], item["like_count"])
                for item in root_plan] or \
               [(row["nickname"], row["content"], row["like_count"])
                for row in existing_roots]
        if len(samples) < args.samples and pool:
            preferred = next(
                (item for item in pool
                 if item[1] not in MATERIAL_POOL
                 and item[1] not in INTERACTION_POOL
                 and not item[1].startswith("第 ")
                 and "秒" not in item[1][:6]),
                pool[0])
            samples.append((video_row["title"], "/".join(tags), preferred[0],
                            preferred[1], preferred[2]))
        mode = "新增" if args.apply else "待新增"
        print(f"[video {video_id}] {video_row['title']} | {'/'.join(tags)} | "
              f"已有一级={len(existing_roots)} 回复={existing_replies} | "
              f"{mode}一级={roots} 回复={reps} 跳过={skipped}")
    if args.apply:
        recalc_comment_counts(conn, affected)
    total_after = conn.execute("SELECT COUNT(*) FROM comments").fetchone()[0]
    print(f"清理 {removed} 条 / 新增一级 {total_roots} 条 / "
          f"新增回复 {total_replies} 条 / 保留 {retained} 条"
          f"（库内共 {total_after} 条）")
    if samples:
        print("--- 样本 ---")
        for title, tags, nickname, content, likes in samples[:args.samples]:
            print(f"{title} [{tags}] -> {nickname}: {content}（{likes} 赞）")
    print("seed_comments_real ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
