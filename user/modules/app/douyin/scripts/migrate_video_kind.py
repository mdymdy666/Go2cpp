#!/usr/bin/env python3
"""抖音视频时长分类迁移脚本（2026-11-30）。

背景：`videos` 表新增 `kind` 列（short/long），历史数据只有 `duration_ms`。
本脚本幂等补齐列并按真实时长回填，规则与后端 model/models.h 保持一致：

  * duration_ms <= 60000            -> short（短视频，≤60 秒）
  * 60000 < duration_ms <= 3600000  -> long （长视频，1–60 分钟）
  * duration_ms > 3600000           -> long （理论上不应存在；上传入口已 400 拒绝）

用法：
  python3 scripts/migrate_video_kind.py                  # 迁移默认 data/douyin.db
  python3 scripts/migrate_video_kind.py --check          # 只检查，不一致退出码 1
  python3 scripts/migrate_video_kind.py --db /tmp/x.db   # 指定 DB
"""

import argparse
import sqlite3
import sys
from pathlib import Path

SHORT_VIDEO_MAX_MS = 60 * 1000
MAX_VIDEO_DURATION_MS = 60 * 60 * 1000


def expected_kind(duration_ms) -> str:
    """≤60 秒为 short，其余为 long（与后端 VideoKindForDuration 一致）。"""
    return "short" if int(duration_ms or 0) <= SHORT_VIDEO_MAX_MS else "long"


def column_exists(conn: sqlite3.Connection, table: str, column: str) -> bool:
    rows = conn.execute(f"PRAGMA table_info({table})").fetchall()
    return any(row[1] == column for row in rows)


def main() -> int:
    default_db = Path(__file__).resolve().parent.parent / "data" / "douyin.db"
    parser = argparse.ArgumentParser(description="videos.kind 幂等迁移/检查")
    parser.add_argument("--db", default=str(default_db), help="SQLite 数据库路径")
    parser.add_argument(
        "--check", action="store_true", help="只检查不写入；有不一致时退出码 1"
    )
    args = parser.parse_args()

    db_path = Path(args.db).resolve()
    if not db_path.is_file():
        print(f"[error] 数据库不存在：{db_path}", file=sys.stderr)
        return 2

    conn = sqlite3.connect(str(db_path))
    try:
        has_kind = column_exists(conn, "videos", "kind")
        if not has_kind:
            if args.check:
                print(f"[check] 缺少列 videos.kind：{db_path}")
                return 1
            conn.execute(
                "ALTER TABLE videos ADD COLUMN kind TEXT NOT NULL DEFAULT 'short'"
            )
            conn.commit()
            print(f"[migrate] 已新增列 videos.kind -> {db_path}")
            has_kind = True

        rows = conn.execute("SELECT id, duration_ms, kind FROM videos").fetchall()
        mismatched = [
            (vid, int(duration_ms or 0), kind or "")
            for vid, duration_ms, kind in rows
            if expected_kind(duration_ms) != (kind or "")
        ]
        too_long = [row for row in rows if int(row[1] or 0) > MAX_VIDEO_DURATION_MS]

        if args.check:
            for vid, duration_ms, kind in mismatched[:10]:
                print(
                    f"[check] video #{vid}: duration={duration_ms}ms "
                    f"kind={kind!r} 期望={expected_kind(duration_ms)!r}"
                )
            short_n = sum(1 for row in rows if expected_kind(row[1]) == "short")
            print(
                f"[check] videos={len(rows)} short={short_n} "
                f"long={len(rows) - short_n} mismatch={len(mismatched)} "
                f"over_60min={len(too_long)}"
            )
            return 0 if not mismatched else 1

        if mismatched:
            conn.executemany(
                "UPDATE videos SET kind = ? WHERE id = ?",
                [(expected_kind(duration_ms), vid) for vid, duration_ms, _ in mismatched],
            )
            conn.commit()
        short_n = sum(1 for row in rows if expected_kind(row[1]) == "short")
        print(
            f"[migrate] videos={len(rows)} short={short_n} long={len(rows) - short_n} "
            f"updated={len(mismatched)} over_60min={len(too_long)} -> {db_path}"
        )
        return 0
    finally:
        conn.close()


if __name__ == "__main__":
    sys.exit(main())
