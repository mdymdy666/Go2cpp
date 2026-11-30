#!/usr/bin/env python3
"""30 天冷静期到期后物理删除已软删视频及其关联数据。

背景（C 线遗留）：DELETE /api/videos/:id 只做软删（videos.status='deleted'，
删除时间写在 video_deletions.deleted_at，回收站 7 天内可恢复）；30 天到期清理
没有落地。本脚本可手动执行，也可由 cron / systemd timer 定时调用：

    python3 scripts/purge_deleted.py --days 30
    python3 scripts/purge_deleted.py --days 30 --dry-run

删除时间来源：优先 `video_deletions.deleted_at`（当前 schema）；若旧库
`videos` 自带 `deleted_at` 列则回退到该列。

清理范围（按外键依赖顺序）：
  hidden_comments -> comments -> likes -> favorites -> video_tags
  -> notifications -> video_uploads -> video_deletions
  -> review_items / reports（target_type='video'）
  -> videos 主行
不删除磁盘上的媒体文件（避免误删共享素材）；如需回收请在确认后单独处理。

退出码：0 成功（含无过期数据）；2 数据库不存在/参数非法；1 执行失败。
"""

import argparse
import sqlite3
import sys
import time
from pathlib import Path

DEFAULT_DB = Path(__file__).resolve().parent.parent / "data" / "douyin.db"

# 关联表 -> 删除条件（占位符为 video id）；顺序即删除顺序。
RELATED_DELETES = [
    ("hidden_comments",
     "DELETE FROM hidden_comments WHERE comment_id IN "
     "(SELECT id FROM comments WHERE video_id = ?)"),
    ("comments", "DELETE FROM comments WHERE video_id = ?"),
    ("likes", "DELETE FROM likes WHERE video_id = ?"),
    ("favorites", "DELETE FROM favorites WHERE video_id = ?"),
    ("video_tags", "DELETE FROM video_tags WHERE video_id = ?"),
    ("notifications", "DELETE FROM notifications WHERE video_id = ?"),
    ("video_uploads", "DELETE FROM video_uploads WHERE video_id = ?"),
    ("video_deletions", "DELETE FROM video_deletions WHERE video_id = ?"),
    ("review_items",
     "DELETE FROM review_items WHERE target_type = 'video' AND target_id = ?"),
    ("reports", "DELETE FROM reports WHERE target_type = 'video' AND target_id = ?"),
]


def table_exists(conn, name):
    row = conn.execute(
        "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", (name,)
    ).fetchone()
    return row is not None


def candidate_query(conn):
    """返回 (sql, 删除时间来源说明)；无可用删除时间列时返回 (None, 原因)。"""
    if table_exists(conn, "video_deletions"):
        columns = [row[1] for row in conn.execute("PRAGMA table_info(video_deletions)")]
        if "deleted_at" in columns:
            return (
                "SELECT v.id, v.title, d.deleted_at FROM videos v "
                "JOIN video_deletions d ON d.video_id = v.id "
                "WHERE v.status = 'deleted' AND d.deleted_at > 0 AND d.deleted_at < ? "
                "ORDER BY d.deleted_at ASC",
                "video_deletions.deleted_at",
            )
    columns = [row[1] for row in conn.execute("PRAGMA table_info(videos)")]
    if "deleted_at" in columns:
        return (
            "SELECT id, title, deleted_at FROM videos "
            "WHERE status = 'deleted' AND deleted_at > 0 AND deleted_at < ? "
            "ORDER BY deleted_at ASC",
            "videos.deleted_at",
        )
    return (None, "既无 video_deletions.deleted_at 也无 videos.deleted_at")


def main(argv=None):
    parser = argparse.ArgumentParser(description="物理删除超过冷静期的视频")
    parser.add_argument("--db", default=str(DEFAULT_DB), help="SQLite 数据库路径")
    parser.add_argument("--days", type=int, default=30, help="冷静期天数（默认 30）")
    parser.add_argument("--dry-run", action="store_true", help="只列出待删记录")
    args = parser.parse_args(argv)

    db_path = Path(args.db)
    if not db_path.is_file():
        print(f"数据库不存在: {db_path}", file=sys.stderr)
        return 2
    if args.days < 1:
        print("--days 必须 >= 1", file=sys.stderr)
        return 2

    cutoff = int(time.time()) - args.days * 86400
    conn = sqlite3.connect(str(db_path))
    conn.execute("PRAGMA foreign_keys = ON")
    try:
        sql, source = candidate_query(conn)
        if sql is None:
            print(f"跳过：{source}")
            return 0
        rows = conn.execute(sql, (cutoff,)).fetchall()
        print(f"cutoff={cutoff} (now-{args.days}d) source={source} candidates={len(rows)}")
        if not rows:
            return 0
        if args.dry_run:
            for video_id, title, deleted_at in rows:
                print(f"  would purge id={video_id} deleted_at={deleted_at} title={title!r}")
            return 0

        totals = {"videos": 0}
        for table, _sql in RELATED_DELETES:
            totals[table] = 0
        for video_id, title, _deleted_at in rows:
            for table, delete_sql in RELATED_DELETES:
                if not table_exists(conn, table):
                    continue
                cursor = conn.execute(delete_sql, (video_id,))
                totals[table] += max(cursor.rowcount, 0)
            conn.execute(
                "DELETE FROM videos WHERE id = ? AND status = 'deleted'", (video_id,)
            )
            totals["videos"] += 1
            print(f"  purged id={video_id} title={title!r}")
        conn.commit()
        summary = " ".join(f"{key}={value}" for key, value in totals.items())
        print(f"done {summary}")
        return 0
    finally:
        conn.close()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # noqa: BLE001 - 脚本入口统一报错
        print(f"purge failed: {exc}", file=sys.stderr)
        sys.exit(1)
