#!/usr/bin/env python3
"""按 ffprobe 实测值回填 videos 的 duration_ms/width/height/has_audio（BUG-5）。

用法：python3 scripts/fix_durations.py [--dry-run]
可重复执行；只改与文件实测不一致的行。
"""
import argparse
import json
import sqlite3
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DB = ROOT / "data" / "douyin.db"
MEDIA = ROOT / "data"


def probe(path):
    out = subprocess.run(
        ["ffprobe", "-v", "error", "-print_format", "json",
         "-show_format", "-show_streams", str(path)],
        capture_output=True, text=True)
    if out.returncode != 0:
        raise RuntimeError(out.stderr.strip()[:200])
    data = json.loads(out.stdout)
    vs = next(s for s in data["streams"] if s["codec_type"] == "video")
    audio = next((s for s in data["streams"] if s["codec_type"] == "audio"), None)
    dur = int(round(float(data["format"]["duration"]) * 1000))
    return dur, int(vs["width"]), int(vs["height"]), 1 if audio else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()
    if not DB.exists():
        print(f"FAIL 数据库不存在: {DB}", file=sys.stderr)
        return 1
    db = sqlite3.connect(DB)
    rows = db.execute("SELECT id, video_path, duration_ms FROM videos ORDER BY id").fetchall()
    changed = 0
    for vid, rel, old in rows:
        path = MEDIA / rel
        if not path.exists():
            print(f"SKIP id={vid} 文件不存在 {rel}")
            continue
        dur, width, height, has_audio = probe(path)
        if (dur, width, height, has_audio) == (old, None, None, None):
            continue
        print(f"id={vid} duration {old} -> {dur}ms ({width}x{height} audio={has_audio})")
        if not args.dry_run:
            db.execute(
                "UPDATE videos SET duration_ms=?, width=?, height=?, has_audio=? WHERE id=?",
                (dur, width, height, has_audio, vid))
        changed += 1
    if not args.dry_run:
        db.commit()
    print(f"updated={changed} total={len(rows)} dry_run={args.dry_run}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
