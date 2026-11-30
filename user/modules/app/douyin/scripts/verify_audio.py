#!/usr/bin/env python3
"""验证 60 个抖音视频都有真实、可听的 AAC 音轨。

对每个 vNNN.mp4：
  - ffprobe 确认存在 codec_name=aac 的音频流；
  - ffmpeg volumedetect 实测 mean_volume / max_volume；
  - 要求 mean_volume ≥ −30 dB（用户红线：不能是静音）。

同时把 AUDIO-SOURCES.json 的登记音源与实测结果交叉核对，
打印 mean_volume 分布与每个音频源的使用次数。

用法：python3 scripts/verify_audio.py [--media data/media] [--min-mean -30]
退出码 0 = 全部通过。
"""

from __future__ import annotations

import argparse
import collections
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MIN_MEAN_DEFAULT = -30.0


def run(cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace")


def volumedetect(path: Path) -> tuple[float, float]:
    r = run(["ffmpeg", "-hide_banner", "-nostats", "-i", str(path),
             "-map", "0:a:0", "-af", "volumedetect", "-f", "null", "-"])
    mean = re.search(r"mean_volume:\s*(-?[\d.]+) dB", r.stderr)
    peak = re.search(r"max_volume:\s*(-?[\d.]+) dB", r.stderr)
    if not mean or not peak:
        raise RuntimeError(f"volumedetect 失败: {r.stderr.strip()[-200:]}")
    return float(mean.group(1)), float(peak.group(1))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--media", default=str(ROOT / "data" / "media"))
    ap.add_argument("--min-mean", type=float, default=MIN_MEAN_DEFAULT)
    args = ap.parse_args()

    media = Path(args.media)
    videos = sorted((media / "videos").glob("v*.mp4"))
    if len(videos) != 60:
        print(f"FAIL 视频数 {len(videos)}，期望 60", file=sys.stderr)
        return 1

    manifest_path = media / "AUDIO-SOURCES.json"
    manifest = {}
    if manifest_path.is_file():
        data = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest = {Path(v["video"]).name: v for v in data.get("videos", [])}

    rows = []
    failures = []
    for video in videos:
        probe = run(["ffprobe", "-v", "error", "-print_format", "json",
                     "-show_format", "-show_streams", str(video)])
        info = json.loads(probe.stdout or "{}")
        audio = [s for s in info.get("streams", []) if s.get("codec_type") == "audio"]
        if not audio or audio[0].get("codec_name") != "aac":
            failures.append(f"{video.name}: 无 AAC 音轨")
            continue
        dur = float(info.get("format", {}).get("duration", 0))
        mean, peak = volumedetect(video)
        entry = manifest.get(video.name, {})
        rows.append((video.name, dur, audio[0].get("sample_rate"),
                     audio[0].get("channels"), mean, peak, entry.get("audio_id", "?")))
        if mean < args.min_mean:
            failures.append(f"{video.name}: mean={mean:.1f} dB < {args.min_mean}")
        if peak > 0.0:
            failures.append(f"{video.name}: peak={peak:.1f} dB 有削波风险")

    means = [r[4] for r in rows]
    print(f"{'视频':8} {'时长s':>6} {'采样率':>7} {'声道':>3} {'mean_dB':>8} "
          f"{'peak_dB':>7}  音频源")
    for name, dur, sr, ch, mean, peak, sid in rows:
        print(f"{name:8} {dur:6.1f} {sr or '?':>7} {ch or '?':>3} "
              f"{mean:8.1f} {peak:7.1f}  {sid}")

    dist = collections.Counter(r[6] for r in rows)
    print(f"\nAAC 音轨 {len(rows)}/60；mean_volume: min={min(means):.1f} "
          f"max={max(means):.1f} avg={sum(means)/len(means):.1f} dB "
          f"(红线 {args.min_mean})")
    print("音源使用: " + ", ".join(f"{k}×{v}" for k, v in dist.most_common()))
    print(f"不同音频源 {len(dist)} 个（要求 5–10）")

    if len(dist) < 5 or len(dist) > 10:
        failures.append(f"音频源数量 {len(dist)} 不在 5–10")
    if failures:
        print(f"\nFAIL {len(failures)} 项:", file=sys.stderr)
        for f in failures[:20]:
            print("  " + f, file=sys.stderr)
        return 1

    print(f"\nPASS 60/60 视频均有可听 AAC 音轨，mean_volume ≥ {args.min_mean} dB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
