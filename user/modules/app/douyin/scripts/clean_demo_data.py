#!/usr/bin/env python3
"""清理抖音演示库中由 E2E / 黑盒测试写入的测试数据（默认 dry-run，--apply 才写库）。

背景（用户 A 报告 P1）：E2E/黑盒测试直接写真库 data/douyin.db，首页与个人主页出现「E2E 上传 xxx」（作者「E2E用户xxx」）、「R3 UI 闭环」「BUG1 复现上传」等测试件。
匹配：videos.title/description + users.username/nickname 命中 TEST_MARKERS（大小写不
敏感），已软删行跳过，可重复执行；有 status/deleted_at 则软删（写 video_deletions，
关联表保留可回滚），否则硬删 + 级联清理（缺表跳过并提示）。
用法：`python3 scripts/clean_demo_data.py`｜`--apply`｜`--apply --vacuum`｜`--db <path>`。
备份：写库前用 SQLite backup API 生成 data/douyin.db.bak-<YYYYmmddTHHMMSS>（含 WAL 未 checkpoint 数据，裸 cp 会丢）；备份失败不改库。退出码：0 成功；1 失败；2 参数非法。
"""

import argparse
import sqlite3
import sys
import time
from pathlib import Path

TEST_MARKERS = ["E2E 上传", "E2E用户", "R3 UI 闭环", "R3闭环", "BUG1 复现上传",
                "UA 日常测试", "B 测试", "C 测试", "验收测试", "测试视频"]
DEFAULT_DB = Path(__file__).resolve().parent.parent / "data" / "douyin.db"
VIDEO_SCOPED = ["comments", "likes", "favorites", "video_tags", "notifications", "video_uploads",
                "video_deletions", "watch_history", "watch_later"]

def table_exists(conn, name):
    return conn.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name=?",
                        (name,)).fetchone() is not None

def table_columns(conn, name):
    return [r[1] for r in conn.execute("PRAGMA table_info(%s)" % name)]

def scalar(conn, sql, args=()):
    return conn.execute(sql, args).fetchone()[0]

def scan(conn):
    """扫描待清理视频，返回 [(id, title, status, username, nickname, hits)]。"""
    where = " WHERE v.status <> 'deleted'" if "status" in table_columns(conn, "videos") else ""
    rows = conn.execute("SELECT v.id, v.title, COALESCE(v.status,''), COALESCE(u.username,''), "
                        "COALESCE(u.nickname,''), COALESCE(v.description,'') FROM videos v "
                        "LEFT JOIN users u ON u.id=v.author_id" + where + " ORDER BY v.id").fetchall()
    found = []
    for vid, title, status, username, nickname, desc in rows:
        lowered = [(f or "").lower() for f in (title, desc, username, nickname)]
        hits = [m for m in TEST_MARKERS if any(m.lower() in f for f in lowered)]
        if hits:
            found.append((vid, title, status, username, nickname, hits))
    return found

def related_counts(conn, ids):
    """统计指向待清理视频的关联行（软删保留 / 硬删级联）。"""
    placeholders = ",".join("?" * len(ids))
    out = []
    for name in ("comments", "likes", "favorites", "notifications", "video_tags"):
        scoped = table_exists(conn, name) and "video_id" in table_columns(conn, name)
        out.append((name, scalar(conn, "SELECT COUNT(*) FROM %s WHERE video_id IN (%s)"
                                 % (name, placeholders), ids) if scoped else "跳过（缺表或缺列）"))
    return out

def snapshot(conn):
    """清理前后计数：(全库 videos, 有效行, feed, user01 主页作品)。"""
    cols, has = table_columns(conn, "videos"), "status" in table_columns(conn, "videos")
    total = scalar(conn, "SELECT COUNT(*) FROM videos")
    live = scalar(conn, "SELECT COUNT(*) FROM videos WHERE status <> 'deleted'") if has else total
    feed = total
    if has:
        feed = scalar(conn, "SELECT COUNT(*) FROM videos WHERE status='published' AND taken_down=0"
                      if "taken_down" in cols else "SELECT COUNT(*) FROM videos WHERE status='published'")
    user = conn.execute("SELECT id FROM users WHERE username='user01'").fetchone()
    works = scalar(conn, "SELECT COUNT(*) FROM videos WHERE author_id=?" +
                   (" AND status='published'" if has else ""), (user[0],)) if user else 0
    return total, live, feed, works

def make_backup(conn, db_path):
    """SQLite backup API：生成含 WAL 数据的一致性快照，返回备份路径。"""
    stamp = time.strftime("%Y%m%dT%H%M%S")
    target, suffix = db_path.with_name(db_path.name + ".bak-" + stamp), 1
    while target.exists():
        target = db_path.with_name("%s.bak-%s-%d" % (db_path.name, stamp, suffix))
        suffix += 1
    dest = sqlite3.connect(str(target))
    try:
        conn.backup(dest)
    finally:
        dest.close()
    return target

def soft_delete(conn, candidates, columns):
    """置 status='deleted'（有 deleted_at 列一并置），写 video_deletions，返回记录数。"""
    now, ids = int(time.time()), [c[0] for c in candidates]
    placeholders = ",".join("?" * len(ids))
    assignments = ["status = 'deleted'"] + (["deleted_at = %d" % now] if "deleted_at" in columns else [])
    conn.execute("UPDATE videos SET %s WHERE id IN (%s)" % (", ".join(assignments), placeholders), ids)
    if table_exists(conn, "video_deletions") and {"video_id", "prev_status", "deleted_at",
                                                  "purge_at"} <= set(table_columns(conn, "video_deletions")):
        conn.executemany("INSERT OR REPLACE INTO video_deletions"
                         "(video_id, prev_status, deleted_at, purge_at) VALUES(?, ?, ?, ?)",
                         [(c[0], c[2] or "published", now, now + 604800) for c in candidates])
        return len(candidates)
    return 0

def hard_delete(conn, ids):
    """无软删列时的兜底：级联物理删除，返回 (各表行数, 跳过表, videos 行数)。"""
    placeholders = ",".join("?" * len(ids))
    steps = [("hidden_comments", ("comment_id",), "DELETE FROM hidden_comments WHERE comment_id IN "
              "(SELECT id FROM comments WHERE video_id IN (%s))"),
             ("comment_likes", ("comment_id",), "DELETE FROM comment_likes WHERE comment_id IN "
              "(SELECT id FROM comments WHERE video_id IN (%s))")]
    steps += [(n, ("video_id",), "DELETE FROM %s WHERE video_id IN (%%s)" % n) for n in VIDEO_SCOPED]
    steps += [(n, ("target_type", "target_id"), "DELETE FROM %s WHERE target_type='video' "
               "AND target_id IN (%%s)" % n) for n in ("review_items", "reports")]
    conn.execute("PRAGMA foreign_keys = ON")
    counts, skipped = [], []
    for name, required, sql in steps:
        if not table_exists(conn, name) or not set(required) <= set(table_columns(conn, name)):
            skipped.append(name)
        else:
            counts.append((name, conn.execute(sql % placeholders, ids).rowcount))
    return counts, skipped, conn.execute(
        "DELETE FROM videos WHERE id IN (%s)" % placeholders, ids).rowcount

def main(argv=None):
    parser = argparse.ArgumentParser(description="清理抖音演示库中的 E2E 测试数据（默认 dry-run）")
    parser.add_argument("--db", type=Path, default=DEFAULT_DB, help="数据库路径（默认 data/douyin.db）")
    parser.add_argument("--apply", action="store_true", help="执行删除（默认只 dry-run）")
    parser.add_argument("--dry-run", action="store_true", help="只打印不写库（默认行为）")
    parser.add_argument("--vacuum", action="store_true", help="apply 后执行 VACUUM 回收空间")
    args = parser.parse_args(argv)
    if args.apply and args.dry_run:
        print("错误: --apply 与 --dry-run 互斥", file=sys.stderr)
        return 2
    db_path = args.db.resolve()
    if not db_path.is_file():
        print("错误: 数据库不存在: %s" % db_path, file=sys.stderr)
        return 2
    mode = "apply" if args.apply else "dry-run"
    conn = (sqlite3.connect(str(db_path), timeout=10) if args.apply else
            sqlite3.connect("file:%s?mode=ro" % db_path, uri=True, timeout=10))
    try:
        if not table_exists(conn, "videos"):
            print("错误: 库里没有 videos 表，可能不是抖音库: %s" % db_path, file=sys.stderr)
            return 2
        columns = table_columns(conn, "videos")
        soft = "status" in columns or "deleted_at" in columns
        candidates, before = scan(conn), snapshot(conn)
        print("== 抖音演示库测试数据清理 [%s] ==" % mode)
        print("数据库: %s" % db_path)
        print("策略: %s" % ("软删（status='deleted' + video_deletions 记录）" if soft
                          else "硬删（级联清理关联表）"))
        print("匹配标记: %s" % " / ".join(TEST_MARKERS))
        print("待清理: %d 条" % len(candidates))
        for vid, title, status, username, nickname, hits in candidates:
            print("  #%-4d [%-9s] %-30s 作者 %s/%s  标记=%s"
                  % (vid, status, title[:30], username, nickname, ",".join(hits)))
        if candidates:
            print("关联行: %s" % "  ".join("%s=%s" % kv for kv in
                                          related_counts(conn, [c[0] for c in candidates])))
        print("清理前: 全库 videos=%d（有效 %d）| feed=%d | user01 作品=%d" % before)
        if not args.apply:
            print("[dry-run] 未写库；确认后执行: python3 scripts/clean_demo_data.py --apply")
            return 0
        if not candidates:
            print("[apply] 没有待清理记录，无需备份/写库")
            return 0
        backup_path = make_backup(conn, db_path)
        print("备份完成: %s (%d bytes)" % (backup_path, backup_path.stat().st_size))
        conn.isolation_level = None
        try:
            conn.execute("BEGIN IMMEDIATE")
            ids = [c[0] for c in candidates]
            if soft and "status" in columns:
                print("软删: %d 条（video_deletions 记录 %d 条）"
                      % (len(ids), soft_delete(conn, candidates, columns)))
            elif soft:
                conn.executemany("UPDATE videos SET deleted_at = ? WHERE id = ?",
                                 [(int(time.time()), vid) for vid in ids])
                print("软删: %d 条（deleted_at）" % len(ids))
            else:
                counts, skipped, deleted = hard_delete(conn, ids)
                print("硬删: videos %d 条；级联 %s"
                      % (deleted, "  ".join("%s=%d" % kv for kv in counts) or "无"))
                if skipped:
                    print("跳过的关联表（缺表或缺列）: %s" % ", ".join(skipped))
            conn.execute("COMMIT")
        except sqlite3.Error as exc:
            conn.execute("ROLLBACK")
            print("执行失败已回滚: %s" % exc, file=sys.stderr)
            return 1
        print("验证: 重新扫描剩余 %d 条" % len(scan(conn)))
        print("清理后: 全库 videos=%d（有效 %d）| feed=%d | user01 作品=%d" % snapshot(conn))
        if args.vacuum:
            conn.execute("VACUUM")
            print("VACUUM 完成: %d bytes" % db_path.stat().st_size)
        return 0
    except sqlite3.Error as exc:
        print("数据库错误: %s" % exc, file=sys.stderr)
        return 1
    finally:
        conn.close()

if __name__ == "__main__": sys.exit(main())
