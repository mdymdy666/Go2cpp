#!/usr/bin/env python3
"""下载 Pexels 真实视频素材（Windows 侧运行，供复现）。

背景：抖音种子视频需要真实世界素材，不能再用 ffmpeg lavfi 彩条合成。
Pexels 视频页对脚本 403，但 CDN 直链 videos.pexels.com 可直连，
因此本脚本按「视频 id + 变体名」拼直链并 Range 探测，命中后整段下载。

用法（Windows）：
    python scripts/fetch_pexels_videos.py --out .dsh_tmp/pexels
    # 然后复制到 WSL：
    #   mkdir -p /tmp/pexels && cp /mnt/e/.../pexels/*.mp4 /tmp/pexels/

许可证：Pexels License（免费商用、无需署名、可修改），
https://www.pexels.com/license/ ；每个源视频的归属与裁剪区间见
data/media/REAL-SOURCES.json。

注意：Pexels 并非所有视频都带音轨。本清单中 3571264 / 2098989 / 2278095
自带 AAC 音轨；3195394 / 856973 为无声源，导入时由
scripts/import_real_videos.py 从有声源借一条 AAC 音轨（保持「全部有声」）。
"""

from __future__ import annotations

import argparse
import json
import sys
import urllib.error
import urllib.request
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

UA = {"User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                    "(KHTML, like Gecko) Chrome/124.0 Safari/537.36"}

# 已核实存在的 Pexels 视频（城市/自然/人物/美食/运动），变体按 720p 优先，
# 避免下载 4K 大文件。has_audio 为 ffprobe 实测结果。
SOURCES = [
    {"category": "city", "id": 3195394, "has_audio": False,
     "variants": ["hd_1280_720_25fps", "hd_1920_1080_25fps", "sd_640_360_25fps"]},
    {"category": "nature", "id": 3571264, "has_audio": True,
     "variants": ["hd_1280_720_30fps", "hd_1920_1080_30fps", "sd_640_360_30fps"]},
    {"category": "people", "id": 2098989, "has_audio": True,
     "variants": ["hd_1280_720_30fps", "hd_1920_1080_30fps", "sd_640_360_30fps"]},
    {"category": "sport", "id": 2278095, "has_audio": True,
     "variants": ["hd_1280_720_30fps", "hd_1920_1080_30fps", "sd_640_360_30fps"]},
    {"category": "food", "id": 856973, "has_audio": False,
     "variants": ["hd_1280_720_25fps", "hd_1920_1080_25fps", "sd_640_360_25fps"]},
]


def url_for(vid: int, variant: str) -> str:
    return f"https://videos.pexels.com/video-files/{vid}/{vid}-{variant}.mp4"


def head(url: str) -> tuple[int, int]:
    req = urllib.request.Request(url, headers=UA)
    req.add_header("Range", "bytes=0-0")
    try:
        with urllib.request.urlopen(req, timeout=25) as r:
            crange = r.headers.get("Content-Range") or "bytes 0-0/0"
            size = int(crange.split("/")[-1] or 0)
            return r.status, size
    except urllib.error.HTTPError as exc:
        return exc.code, 0


def download(url: str, dest: Path) -> int:
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=180) as r, dest.open("wb") as f:
        while True:
            chunk = r.read(1 << 20)
            if not chunk:
                break
            f.write(chunk)
    return dest.stat().st_size


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=".dsh_tmp/pexels")
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    manifest = []
    for src in SOURCES:
        for variant in src["variants"]:
            url = url_for(src["id"], variant)
            status, size = head(url)
            if status not in (200, 206):
                print(f"skip {src['id']} {variant}: HTTP {status}")
                continue
            dest = out / f"{src['category']}_{src['id']}.mp4"
            try:
                n = download(url, dest)
            except Exception as exc:  # noqa: BLE001
                print(f"download fail {url}: {exc}")
                break
            print(f"OK {src['category']} id={src['id']} {variant} {n / 1e6:.1f}MB")
            manifest.append({**src, "variant": variant, "url": url, "file": dest.name,
                             "bytes": n})
            break
        else:
            print(f"MISS {src['category']} id={src['id']}")
    (out / "download-manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"downloaded {len(manifest)}/{len(SOURCES)} sources -> {out}")
    return 0 if len(manifest) == len(SOURCES) else 1


if __name__ == "__main__":
    sys.exit(main())
