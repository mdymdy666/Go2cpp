#!/usr/bin/env python3
"""生成抖音骨架的种子数据与合成媒体。

产物（默认写入 user/modules/app/douyin/data/）：
  douyin.db                 SQLite（schema 见 store/schema.sql）
  media/videos/vNNN.mp4     60 个 ffmpeg lavfi 合成视频（testsrc2 + 正弦波 AAC）
  media/covers/vNNN.jpg     每个视频第 1 秒抽帧封面
  media/avatars/uNN.png     30 个头像（纯色 + 编号水印）

媒体说明：全部由 ffmpeg lavfi **程序合成**（测试图 + 正弦波 + 文字水印），
不是真实拍摄素材；但都是真实编码、可播放、含 AAC 音轨的 mp4。

用法：
  python3 scripts/seed_data.py [--data-dir DIR] [--skip-media]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import random
import shutil
import sqlite3
import subprocess
import sys
import time
from datetime import datetime, timedelta, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_DATA = ROOT / "data"
SCHEMA = ROOT / "store" / "schema.sql"
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
RNG_SEED = 20261130

NICKNAMES = [
    "山野小食光", "背包客阿远", "橘猫日记", "铁馆老张", "耳机里的风",
    "硅基漫游者", "笑场研究所", "慢生活手记", "胶片放映厅", "通关存档点",
    "辣妹穿搭局", "早八化妆间", "快门与光", "车库里的人", "球场边线",
    "深夜自习室", "K线之外", "舞房打卡", "木头与钉子", "山顶见",
    "翻书的人", "凌晨三点的电台", "数码拆解员", "菜市场诗人", "咖啡因依赖",
    "跑步机上的猫", "老电影修复师", "像素猎人", "阳台园艺师", "城市观察者",
]

BIOS = [
    "记录日常里的小确幸，偶尔翻车。", "用镜头丈量城市，用脚步丈量山野。",
    "两只猫的铲屎官，更新看猫心情。", "撸铁第五年，分享不伤膝的训练。",
    "耳机常驻，歌单比话多。", "折腾硬件，也折腾生活。",
    "专业制造快乐，副业上班。", "把日子过成慢镜头。",
    "老电影和胶片爱好者。", "通关记录 + 冷门游戏安利。",
    "穿搭是每天的第一件作品。", "早八人，化妆台就是战场。",
    "拍照的人，偶尔被拍。", "周末在车库，工作日在地铁。",
    "野球场常客，左脚选手。", "自习室占座选手，考研中。",
    "不荐股，只记录市场情绪。", "舞房打卡，练到镜子起雾。",
    "木工新手，作品丑但结实。", "每周一座山，山顶见。",
    "一年读 50 本，读到好就分享。", "深夜电台主播，白天是社畜。",
    "拆解一切会亮的东西。", "菜市场是城市最真实的展厅。",
    "一天两杯，心跳加速。", "跑步机和猫，缺一不可。",
    "修复老影像，也修复记忆。", "像素游戏收藏者。",
    "阳台种菜，从入门到放弃。", "观察城市，也观察自己。",
]

TAGS = [
    "美食", "旅行", "宠物", "健身", "音乐", "科技", "搞笑", "生活",
    "影视", "游戏", "穿搭", "美妆", "摄影", "汽车", "体育", "教育",
    "财经", "舞蹈", "手工", "户外", "读书", "情感", "数码", "城市",
]

TITLES = {
    "美食": ["这家巷子口的小店藏了二十年", "三分钟复刻夜市炒面", "一口下去全是炭火香"],
    "旅行": ["一个人坐绿皮火车去大理", "凌晨四点的山顶日出", "把周末交给一座陌生小城"],
    "宠物": ["橘猫第一次见到雪", "猫主子的一天有多忙", "狗狗偷吃被当场抓获"],
    "健身": ["深蹲膝盖不内扣的三个提示", "下班后 20 分钟全身训练", "硬拉从 60kg 到 100kg"],
    "音乐": ["耳机里循环了一整周的歌", "用四个和弦弹完这首", "深夜适合听的现场片段"],
    "科技": ["把旧手机改成监看屏", "十分钟看懂端侧推理", "这个开源工具有点东西"],
    "搞笑": ["当代打工人的真实早晨", "室友的迷惑行为大赏", "当我试图早睡"],
    "生活": ["出租屋改造第 7 天", "一周备菜实录", "把阳台收拾成想要的样子"],
    "影视": ["重看这部老片依然起鸡皮疙瘩", "被低估的年度冷门佳片", "三分钟讲完一个长镜头"],
    "游戏": ["无伤通关第 12 次尝试", "这个隐藏结局你见过吗", "手残党也能玩的解压游戏"],
    "穿搭": ["一件白衬衫的三种穿法", "通勤穿搭不重样", "小个子显高思路"],
    "美妆": ["早八五分钟底妆", "新手最容易忽略的一步", "黄皮显白口红试色"],
    "摄影": ["逆光人像的参数思路", "扫街遇到好光线", "用手机拍出电影感"],
    "汽车": ["老车整备第一集", "周末跑山的正确姿势", "车内收纳改造"],
    "体育": ["野球场最后十秒", "业余选手的投篮手型", "看完这场再说放弃"],
    "教育": ["费曼学习法实操", "背书总是忘怎么办", "一小时搞定一章"],
    "财经": ["普通人看懂财报的第一课", "这周市场在交易什么", "记账三年后的变化"],
    "舞蹈": ["副歌部分分解教学", "零基础第一节课", "练舞房镜子起雾了"],
    "手工": ["用边角料做个小凳子", "第一次尝试榫卯", "木头打磨到 800 目"],
    "户外": ["轻量化露营装备清单", "雨天徒步要注意什么", "山顶的风值得"],
    "读书": ["这本书我划了 200 条线", "通勤路上读完的一本小书", "年度最惊喜的非虚构"],
    "情感": ["分开后第一次整理房间", "成年人的告别都很安静", "给三年前的自己写信"],
    "数码": ["桌面理线改造", "这个键盘声音有点上头", "旧平板再利用"],
    "城市": ["菜市场清晨六点", "地铁末班车的人", "老城区的招牌字体"],
}

COMMENTS = [
    "这个也太治愈了吧", "已经收藏，周末就试", "求个详细教程！", "画面质感好棒",
    "看完立刻去下单了", "哈哈哈哈笑死", "这就是我想要的生活", "声音好听",
    "第一次刷到，关注了", "这个思路很实用", "蹲一个后续", "请问用的什么设备",
    "太真实了", "被种草了", "已经三刷", "评论区集合", "有被鼓励到", "细节拉满",
    "这个 BGM 是什么", "看起来好难但想学",
]


def run(cmd: list[str]) -> None:
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(
            f"命令失败 ({result.returncode}): {' '.join(cmd)}\n{result.stderr[-800:]}"
        )


def sha256_password(password: str, salt: str) -> str:
    return "sha256$" + salt + "$" + hashlib.sha256((salt + password).encode()).hexdigest()


def make_avatar(path: Path, index: int) -> None:
    color = f"0x{(index * 53) % 200 + 40:02x}{(index * 97) % 180 + 50:02x}{(index * 151) % 190 + 40:02x}"
    run([
        "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
        "-f", "lavfi", "-i", f"color=c={color}:s=256x256:d=1",
        "-vf", f"drawtext=fontfile={FONT}:text='U{index:02d}':fontcolor=white:fontsize=64:x=(w-text_w)/2:y=(h-text_h)/2",
        "-frames:v", "1", str(path),
    ])


def make_video(video_path: Path, cover_path: Path, index: int, duration: int,
               width: int, height: int, freq: int) -> None:
    watermark = f"Go2Cpp Douyin #{index:02d}"
    run([
        "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
        "-f", "lavfi", "-i", f"testsrc2=size={width}x{height}:rate=24:duration={duration}",
        "-f", "lavfi", "-i", f"sine=frequency={freq}:sample_rate=44100:duration={duration}",
        "-vf", f"drawtext=fontfile={FONT}:text='{watermark}':fontcolor=white:fontsize=24:"
               "box=1:boxcolor=black@0.45:boxborderw=8:x=24:y=24",
        "-c:v", "libx264", "-preset", "veryfast", "-crf", "30", "-pix_fmt", "yuv420p",
        "-c:a", "aac", "-b:a", "96k", "-ac", "2",
        "-shortest", "-movflags", "+faststart", str(video_path),
    ])
    run([
        "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
        "-ss", "1", "-i", str(video_path), "-frames:v", "1", "-q:v", "4", str(cover_path),
    ])


def seed(data_dir: Path, skip_media: bool) -> dict:
    rng = random.Random(RNG_SEED)
    now = int(time.time())
    db_path = data_dir / "douyin.db"
    media = data_dir / "media"
    for sub in ("videos", "covers", "avatars"):
        target = media / sub
        if target.exists():
            shutil.rmtree(target)
        target.mkdir(parents=True)
    if db_path.exists():
        db_path.unlink()

    conn = sqlite3.connect(db_path)
    conn.executescript(SCHEMA.read_text(encoding="utf-8"))

    user_ids: list[int] = []
    for i, (nickname, bio) in enumerate(zip(NICKNAMES, BIOS), start=1):
        created = now - rng.randint(30, 500) * 86400 - rng.randint(0, 86399)
        salt = f"{rng.getrandbits(64):016x}"
        avatar = f"media/avatars/u{i:02d}.png"
        if not skip_media:
            make_avatar(data_dir / avatar, i)
        cur = conn.execute(
            "INSERT INTO users(username, nickname, password_hash, avatar_path, bio, created_at)"
            " VALUES(?,?,?,?,?,?)",
            (f"user{i:02d}", nickname, sha256_password("Passw0rd!", salt), avatar, bio, created),
        )
        user_ids.append(int(cur.lastrowid))

    tag_ids: dict[str, int] = {}
    for name in TAGS:
        cur = conn.execute(
            "INSERT INTO tags(name, video_count, created_at) VALUES(?,0,?)", (name, now)
        )
        tag_ids[name] = int(cur.lastrowid)

    video_ids: list[int] = []
    tasks = []
    for i in range(1, 61):
        author = user_ids[(i - 1) % len(user_ids)]
        duration = rng.randint(5, 60)
        width, height = (360, 640) if i % 3 == 2 else (640, 360)
        freq = rng.choice([220, 262, 330, 392, 440, 523, 660])
        video_rel = f"media/videos/v{i:03d}.mp4"
        cover_rel = f"media/covers/v{i:03d}.jpg"
        created = now - rng.randint(1, 90) * 86400 - rng.randint(0, 86399)
        chosen_tags = rng.sample(TAGS, rng.randint(1, 5))
        # 标题按标签挑一个模板，再加序号保证唯一（60 条 < 72 个模板，仍然加序号防撞）。
        tag_for_title = chosen_tags[0]
        title = f"{rng.choice(TITLES[tag_for_title])}｜{i:02d}"
        description = f"#{chosen_tags[0]} 记录一下。#{rng.choice(TAGS)} #日常"
        like_count = rng.randint(0, 500)
        comment_count = rng.randint(0, 50)
        favorite_count = rng.randint(0, 120)
        share_count = rng.randint(0, 80)
        play_count = like_count * rng.randint(8, 40) + rng.randint(100, 5000)
        cur = conn.execute(
            "INSERT INTO videos(author_id,title,description,video_path,cover_path,duration_ms,"
            "width,height,video_codec,audio_codec,has_audio,status,like_count,comment_count,"
            "favorite_count,share_count,play_count,created_at)"
            " VALUES(?,?,?,?,?,?,?,?,?,?,1,'published',?,?,?,?,?,?)",
            (author, title, description, video_rel, cover_rel, duration * 1000,
             width, height, "h264", "aac", like_count, comment_count,
             favorite_count, share_count, play_count, created),
        )
        vid = int(cur.lastrowid)
        video_ids.append(vid)
        for tag in chosen_tags:
            conn.execute(
                "INSERT INTO video_tags(video_id, tag_id) VALUES(?,?)", (vid, tag_ids[tag])
            )
        tasks.append((i, duration, width, height, freq, video_rel, cover_rel))

        # 点赞明细：30 个用户最多产生 30 条唯一明细；业务计数 like_count 独立随机
        # （0..500），模拟历史/端外数据。README 对此有说明。
        for uid in rng.sample(user_ids, rng.randint(0, len(user_ids))):
            conn.execute(
                "INSERT INTO likes(user_id, video_id, created_at) VALUES(?,?,?)",
                (uid, vid, created - rng.randint(0, 86400)),
            )
        # 评论：0..50 条，少量二级回复
        local_comments: list[int] = []
        for _ in range(comment_count):
            parent = rng.choice(local_comments) if local_comments and rng.random() < 0.18 else None
            cur_c = conn.execute(
                "INSERT INTO comments(video_id,user_id,parent_id,content,like_count,created_at)"
                " VALUES(?,?,?,?,?,?)",
                (vid, rng.choice(user_ids), parent, rng.choice(COMMENTS),
                 rng.randint(0, 120), created + rng.randint(1, 86400)),
            )
            local_comments.append(int(cur_c.lastrowid))
        for uid in rng.sample(user_ids, rng.randint(0, 20)):
            conn.execute(
                "INSERT INTO favorites(user_id,video_id,folder,created_at) VALUES(?,?,?,?)",
                (uid, vid, "默认收藏夹", created + rng.randint(0, 86400)),
            )

    if not skip_media:
        for (i, duration, width, height, freq, video_rel, cover_rel) in tasks:
            make_video(data_dir / video_rel, data_dir / cover_rel, i, duration,
                       width, height, freq)
            if i % 10 == 0:
                print(f"  媒体进度 {i}/60", flush=True)

    # 关注关系：每人关注 3..12 个不同用户
    for uid in user_ids:
        targets = [x for x in user_ids if x != uid]
        for followee in rng.sample(targets, rng.randint(3, 12)):
            conn.execute(
                "INSERT INTO follows(follower_id,followee_id,created_at) VALUES(?,?,?)",
                (uid, followee, now - rng.randint(1, 200) * 86400),
            )

    # 通知：前 10 个用户各 5..15 条
    types = ["like", "comment", "reply", "follow", "system", "review"]
    for uid in user_ids[:10]:
        for _ in range(rng.randint(5, 15)):
            kind = rng.choice(types)
            actor = None if kind in ("system", "review") else rng.choice(user_ids)
            vid = None if kind in ("follow", "system") else rng.choice(video_ids)
            content = {
                "like": "赞了你的作品", "comment": "评论了你的作品",
                "reply": "回复了你的评论", "follow": "关注了你",
                "system": "欢迎加入抖音，完善资料可获得更多推荐",
                "review": "你的作品已通过审核",
            }[kind]
            conn.execute(
                "INSERT INTO notifications(user_id,type,actor_id,video_id,content,is_read,created_at)"
                " VALUES(?,?,?,?,?,?,?)",
                (uid, kind, actor, vid, content, 1 if rng.random() < 0.4 else 0,
                 now - rng.randint(0, 30) * 86400),
            )

    conn.execute(
        "UPDATE tags SET video_count=(SELECT COUNT(*) FROM video_tags WHERE tag_id=tags.id)"
    )
    conn.commit()

    stats = {
        "users": conn.execute("SELECT COUNT(*) FROM users").fetchone()[0],
        "videos": conn.execute("SELECT COUNT(*) FROM videos").fetchone()[0],
        "tags": conn.execute("SELECT COUNT(*) FROM tags").fetchone()[0],
        "video_tags": conn.execute("SELECT COUNT(*) FROM video_tags").fetchone()[0],
        "likes": conn.execute("SELECT COUNT(*) FROM likes").fetchone()[0],
        "comments": conn.execute("SELECT COUNT(*) FROM comments").fetchone()[0],
        "follows": conn.execute("SELECT COUNT(*) FROM follows").fetchone()[0],
        "favorites": conn.execute("SELECT COUNT(*) FROM favorites").fetchone()[0],
        "notifications": conn.execute("SELECT COUNT(*) FROM notifications").fetchone()[0],
    }
    conn.close()
    (data_dir / "seed_manifest.json").write_text(
        json.dumps({"generated_at": datetime.now(timezone.utc).isoformat(),
                    "rng_seed": RNG_SEED, "stats": stats}, ensure_ascii=False, indent=2),
        encoding="utf-8",
    )
    return stats


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--data-dir", default=str(DEFAULT_DATA))
    parser.add_argument("--skip-media", action="store_true",
                        help="只写 DB，不重新编码 60 个视频（调试用）")
    args = parser.parse_args()
    data_dir = Path(args.data_dir).resolve()
    data_dir.mkdir(parents=True, exist_ok=True)
    try:
        stats = seed(data_dir, args.skip_media)
    except Exception as exc:  # noqa: BLE001 - CLI 边界统一打印
        print(f"种子数据生成失败: {exc}", file=sys.stderr)
        return 1
    print("种子数据完成:", json.dumps(stats, ensure_ascii=False))
    print(f"数据库: {data_dir / 'douyin.db'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
