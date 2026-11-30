#!/usr/bin/env python3
"""验收种子数据：SQL 计数 + 媒体文件 ffprobe 检查。

检查项（对应 docs/plans/douyin-requirements-2026-11-30.md 第四部分）：
  1. 9 张表存在；
  2. users=30、videos=60、tags>=20；
  3. 每个视频：mp4 与封面存在、ffprobe 有音频流、时长 5..60 s、标签数 1..5；
  4. 作者数 >=3、被使用标签数 >=3；
  5. 互动计数落在业务区间（点赞 0..500、评论 0..50）。

用法：python3 scripts/verify_seed.py [--data-dir DIR]
退出码：0 全过；1 有失败项（打印失败明细）。
"""

from __future__ import annotations

import argparse
import json
import sqlite3
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_DATA = ROOT / "data"

TABLES = ["users", "videos", "tags", "video_tags", "likes", "comments",
          "follows", "favorites", "notifications"]


def ffprobe_json(path: Path) -> dict:
    result = subprocess.run(
        ["ffprobe", "-v", "error", "-print_format", "json",
         "-show_format", "-show_streams", str(path)],
        capture_output=True, text=True,
    )
    if result.returncode != 0:
        raise RuntimeError(result.stderr.strip()[:300])
    return json.loads(result.stdout)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--data-dir", default=str(DEFAULT_DATA))
    args = parser.parse_args()
    data = Path(args.data_dir).resolve()
    db_path = data / "douyin.db"
    failures: list[str] = []

    if not db_path.exists():
        print(f"FAIL 数据库不存在: {db_path}")
        return 1

    conn = sqlite3.connect(db_path)
    conn.row_factory = sqlite3.Row
    present = {r[0] for r in conn.execute("SELECT name FROM sqlite_master WHERE type='table'")}
    missing = [t for t in TABLES if t not in present]
    if missing:
        failures.append(f"缺表: {missing}")
    print(f"表: {len(TABLES) - len(missing)}/9 存在")

    def scalar(sql: str, *params):
        return conn.execute(sql, params).fetchone()[0]

    users = scalar("SELECT COUNT(*) FROM users")
    videos = scalar("SELECT COUNT(*) FROM videos")
    tags = scalar("SELECT COUNT(*) FROM tags")
    authors = scalar("SELECT COUNT(DISTINCT author_id) FROM videos")
    used_tags = scalar("SELECT COUNT(DISTINCT tag_id) FROM video_tags")
    with_audio = scalar("SELECT COUNT(*) FROM videos WHERE has_audio=1 AND audio_codec='aac'")
    like_ok = scalar("SELECT COUNT(*) FROM videos WHERE like_count BETWEEN 0 AND 500")
    comment_ok = scalar("SELECT COUNT(*) FROM videos WHERE comment_count BETWEEN 0 AND 50")

    print(f"SQL users={users} videos={videos} tags={tags} "
          f"authors={authors} used_tags={used_tags}")
    print(f"SQL has_audio=1&aac={with_audio} like_count∈[0,500]={like_ok} "
          f"comment_count∈[0,50]={comment_ok}")
    if users != 30:
        failures.append(f"users={users}，期望 30")
    if videos != 60:
        failures.append(f"videos={videos}，期望 60")
    if tags < 20:
        failures.append(f"tags={tags}，期望 >=20")
    if with_audio != videos:
        failures.append(f"有音轨标记的视频 {with_audio}/{videos}")
    if authors < 3:
        failures.append(f"作者数 {authors} < 3")
    if used_tags < 3:
        failures.append(f"被使用标签数 {used_tags} < 3")
    if like_ok != videos or comment_ok != videos:
        failures.append("互动计数越界")

    bad_tags = conn.execute(
        "SELECT v.id, COUNT(vt.tag_id) AS n FROM videos v "
        "LEFT JOIN video_tags vt ON vt.video_id=v.id GROUP BY v.id "
        "HAVING n < 1 OR n > 5"
    ).fetchall()
    if bad_tags:
        failures.append(f"标签数不在 1..5 的视频: {[r['id'] for r in bad_tags]}")

    media_ok = audio_ok = duration_ok = 0
    media_fail: list[str] = []
    rows = conn.execute(
        "SELECT id, video_path, cover_path, duration_ms FROM videos ORDER BY id"
    ).fetchall()
    for row in rows:
        video = data / row["video_path"]
        cover = data / row["cover_path"]
        if not video.is_file() or video.stat().st_size < 1024:
            media_fail.append(f"v{row['id']:03d} 视频缺失/过小: {video}")
            continue
        if not cover.is_file() or cover.stat().st_size < 512:
            media_fail.append(f"v{row['id']:03d} 封面缺失: {cover}")
            continue
        media_ok += 1
        try:
            probe = ffprobe_json(video)
        except RuntimeError as exc:
            media_fail.append(f"v{row['id']:03d} ffprobe 失败: {exc}")
            continue
        audio = [s for s in probe.get("streams", []) if s.get("codec_type") == "audio"]
        if not audio or audio[0].get("codec_name") != "aac":
            media_fail.append(f"v{row['id']:03d} 无 AAC 音轨")
            continue
        audio_ok += 1
        duration = float(probe.get("format", {}).get("duration", 0))
        if 5.0 <= duration <= 60.5 and abs(duration * 1000 - row["duration_ms"]) < 1500:
            duration_ok += 1
        else:
            media_fail.append(
                f"v{row['id']:03d} 时长 {duration:.1f}s 与 DB {row['duration_ms']}ms 不符"
            )
    print(f"媒体: 文件存在={media_ok}/{videos} AAC音轨={audio_ok}/{videos} "
          f"时长5-60s={duration_ok}/{videos}")
    if media_ok != videos or audio_ok != videos or duration_ok != videos:
        failures.append("媒体检查未全过")

    summary = {
        "users": users, "videos": videos, "tags": tags,
        "media_files_ok": media_ok, "aac_audio_ok": audio_ok,
        "duration_ok": duration_ok,
        "failures": failures + media_fail[:20],
    }
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    if failures or media_fail:
        print(f"结果: FAIL（{len(failures) + len(media_fail)} 项）")
        return 1
    print("结果: PASS（30 用户 / 60 视频 / 60 个含 AAC 音轨且时长合规）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
