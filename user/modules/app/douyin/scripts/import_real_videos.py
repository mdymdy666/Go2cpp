#!/usr/bin/env python3
"""把 Pexels 真实素材导入抖音种子数据（替换原 ffmpeg 彩条合成视频）。

流程：
  1. 校验 /tmp/real_media/REAL-SOURCES.json 与 60 个 mp4/封面齐全；
  2. 备份旧 data/media/videos、data/media/covers 到
     data/media.backup-synthetic-<ts>/（媒体未入 git，备份可随时删除）；
  3. 复制真实视频与封面，保持 media/videos/vNNN.mp4 / media/covers/vNNN.jpg 命名；
  4. 用 ffprobe 实测时长/分辨率/音轨，更新 videos 表
     （duration_ms、width、height、video_codec、audio_codec、has_audio）；
  5. 把 manifest 写入 data/media/REAL-SOURCES.json。

用法：
  python3 scripts/import_real_videos.py [--materials /tmp/real_media]
                                        [--data-dir data] [--no-backup]
完成后跑：python3 scripts/verify_seed.py   （30/60/AAC 60/标签 24 全 PASS）
"""

from __future__ import annotations

import argparse
import json
import shutil
import sqlite3
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_DATA = ROOT / "data"
DEFAULT_MATERIALS = Path("/tmp/real_media")
EXPECTED = 60


def ffprobe(path: Path) -> dict:
    r = subprocess.run(
        ["ffprobe", "-v", "error", "-print_format", "json",
         "-show_format", "-show_streams", str(path)],
        capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"ffprobe {path}: {r.stderr.strip()[:200]}")
    return json.loads(r.stdout)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--materials", default=str(DEFAULT_MATERIALS))
    ap.add_argument("--data-dir", default=str(DEFAULT_DATA))
    ap.add_argument("--no-backup", action="store_true")
    args = ap.parse_args()
    mat = Path(args.materials).resolve()
    data = Path(args.data_dir).resolve()
    media = data / "media"

    manifest_src = mat / "REAL-SOURCES.json"
    if not manifest_src.is_file():
        print(f"FAIL manifest 不存在: {manifest_src}", file=sys.stderr)
        return 1
    manifest = json.loads(manifest_src.read_text(encoding="utf-8"))
    clips = manifest.get("clips", [])
    if len(clips) != EXPECTED:
        print(f"FAIL clips={len(clips)}，期望 {EXPECTED}", file=sys.stderr)
        return 1

    # 1) 校验素材齐全
    missing = []
    for clip in clips:
        for rel in (clip["video"], clip["cover"]):
            p = mat / Path(rel).name if rel.startswith("media/") else mat / rel
            # 素材目录结构是 videos/、covers/；manifest 用 media/ 前缀
            p = mat / rel.replace("media/", "", 1)
            if not p.is_file():
                missing.append(str(p))
    if missing:
        print(f"FAIL 缺失 {len(missing)} 个素材，例如 {missing[:3]}", file=sys.stderr)
        return 1

    # 2) 备份旧 videos/covers（avatars 原地保留）
    if not args.no_backup and (media / "videos").exists():
        backup = data / f"media.backup-synthetic-{time.strftime('%Y%m%d-%H%M%S')}"
        backup.mkdir(parents=True, exist_ok=True)
        for sub in ("videos", "covers"):
            if (media / sub).exists():
                shutil.move(str(media / sub), str(backup / sub))
        print(f"已备份旧媒体到 {backup}")

    # 3) 复制真实素材
    for sub in ("videos", "covers"):
        (media / sub).mkdir(parents=True, exist_ok=True)
    copied = 0
    for clip in clips:
        for key in ("video", "cover"):
            rel = clip[key].replace("media/", "", 1)
            src = mat / rel
            dst = media / rel
            shutil.copy2(src, dst)
            copied += 1
    print(f"已复制 {copied} 个文件到 {media}")

    # 4) 更新 DB（按 id 顺序对应 vNNN）
    db_path = data / "douyin.db"
    if not db_path.exists():
        print(f"FAIL 数据库不存在: {db_path}", file=sys.stderr)
        return 1
    conn = sqlite3.connect(db_path)
    updated = 0
    for idx, clip in enumerate(clips, start=1):
        video = media / clip["video"].replace("media/", "", 1)
        probe = ffprobe(video)
        vstream = next(s for s in probe["streams"] if s["codec_type"] == "video")
        astream = next((s for s in probe["streams"] if s["codec_type"] == "audio"), None)
        dur_ms = int(round(float(probe["format"]["duration"]) * 1000))
        conn.execute(
            "UPDATE videos SET duration_ms=?, width=?, height=?, video_codec=?,"
            " audio_codec=?, has_audio=? WHERE id=?",
            (dur_ms, int(vstream["width"]), int(vstream["height"]),
             vstream.get("codec_name", "h264"),
             astream.get("codec_name") if astream else None,
             1 if astream else 0, idx))
        if conn.total_changes < idx:
            print(f"WARN DB 无 id={idx} 的视频行", file=sys.stderr)
        updated += 1
    conn.commit()
    conn.close()
    print(f"DB 已更新 {updated} 条 videos")

    # 5) manifest 落地
    (media / "REAL-SOURCES.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"manifest -> {media / 'REAL-SOURCES.json'}")
    print("OK 导入完成；下一步：python3 scripts/verify_seed.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
