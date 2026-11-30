#!/usr/bin/env python3
"""给 data/media/videos 下的 60 个真实 Pexels 视频配上真实 CC0/CC-BY 音频。

背景：Pexels 实拍素材几乎无音轨，此前 vNNN.mp4 的音轨是静音 AAC（−91 dB），
用户反馈「听不到声音」。本脚本用真实免费音乐（Pixabay / FMA / Incompetech /
ccMixter）重新混流：

  - 视频流原样保留（-c:v copy），只换音轨；
  - 音频循环并裁剪到视频时长（-stream_loop -1 -t <dur>）；
  - loudnorm 归一化，目标 mean_volume ≥ −30 dB；
  - 按视频 topic 轮换音频（每个 topic 有 2–4 个候选，避免 60 个视频同曲）；
  - 生成 data/media/AUDIO-SOURCES.json（vNNN → 音频源 URL + 许可）。

用法：
  python3 scripts/attach_audio.py --audio-dir /tmp/douyin_audio
                                  [--candidates /tmp/douyin_audio/candidates.json]
                                  [--jobs 4] [--limit N]
完成后跑：python3 scripts/verify_audio.py && python3 scripts/verify_seed.py
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / "data"
MEDIA = DATA / "media"
VIDEOS = MEDIA / "videos"

# topic → 可用音频 id 池（按风格匹配，跨类可借用）
TOPIC_POOLS = {
    "city-skyline": ["pixabay-urban-01", "incompetech-airport-lounge",
                     "incompetech-life-of-riley"],
    "food-outdoor-pizza": ["fma-tours-enthusiast", "incompetech-life-of-riley",
                           "incompetech-carefree"],
    "food-table-nachos": ["fma-tours-enthusiast", "incompetech-carefree",
                          "incompetech-life-of-riley"],
    "people-outdoor-chat": ["incompetech-carefree", "incompetech-sneaky-snitch",
                            "incompetech-monkeys"],
    "laboratory-pipette": ["pixabay-ambient-01", "incompetech-monkeys",
                           "ccmixter-hollow-heart"],
    "coding-screen": ["pixabay-ambient-01", "ccmixter-hollow-heart",
                      "incompetech-monkeys"],
    "ocean-waves": ["incompetech-wallpaper", "pixabay-ambient-01",
                    "ccmixter-hollow-heart"],
    "forest-waterfall": ["incompetech-wallpaper", "ccmixter-hollow-heart",
                         "pixabay-ambient-01"],
    "sunset-meadow": ["incompetech-wallpaper", "pixabay-ambient-01",
                      "incompetech-life-of-riley"],
}

TARGET_MEAN_DB = -20.0   # 期望 RMS；loudnorm 后一般 −22..−15
MIN_MEAN_DB = -30.0      # 验收红线


def run(cmd: list[str], timeout: int = 300) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=timeout)


def probe(path: Path) -> dict:
    r = run(["ffprobe", "-v", "error", "-print_format", "json",
             "-show_format", "-show_streams", str(path)])
    if r.returncode != 0:
        raise RuntimeError(f"ffprobe {path.name}: {r.stderr.strip()[:200]}")
    return json.loads(r.stdout)


def volumedetect(path: Path) -> tuple[float, float]:
    """返回 (mean_volume_dB, max_volume_dB)。"""
    r = run(["ffmpeg", "-hide_banner", "-nostats", "-i", str(path),
             "-map", "0:a:0", "-af", "volumedetect", "-f", "null", "-"])
    text = r.stderr
    mean = re.search(r"mean_volume:\s*(-?[\d.]+) dB", text)
    peak = re.search(r"max_volume:\s*(-?[\d.]+) dB", text)
    if not mean or not peak:
        raise RuntimeError(f"volumedetect 失败: {text[-300:]}")
    return float(mean.group(1)), float(peak.group(1))


def mux(video: Path, audio: Path, out: Path, dur: float, gain_db: float = 0.0) -> None:
    """视频流 copy，音频循环裁剪到 dur，AAC 128k，loudnorm 归一化。"""
    fade_out = max(0.0, dur - 0.6)
    af = ("loudnorm=I=-16:TP=-1.5:LRA=11,"
          f"afade=t=in:st=0:d=0.4,afade=t=out:st={fade_out:.3f}:d=0.6")
    if abs(gain_db) > 0.05:
        af = f"volume={gain_db:+.1f}dB," + af
    cmd = ["ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
           "-i", str(video),
           "-stream_loop", "-1", "-i", str(audio),
           "-map", "0:v:0", "-map", "1:a:0",
           "-c:v", "copy", "-c:a", "aac", "-b:a", "128k",
           "-ar", "48000", "-ac", "2",
           "-af", af, "-t", f"{dur:.3f}",
           "-movflags", "+faststart", str(out)]
    r = run(cmd, timeout=600)
    if r.returncode != 0:
        raise RuntimeError(f"ffmpeg {video.name}: {r.stderr.strip()[-400:]}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--audio-dir", default="/tmp/douyin_audio")
    ap.add_argument("--candidates", default="")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--overwrite", action="store_true")
    args = ap.parse_args()

    audio_dir = Path(args.audio_dir)
    cand_path = Path(args.candidates) if args.candidates else audio_dir / "candidates.json"
    if not cand_path.is_file():
        print(f"FAIL 音频 manifest 不存在: {cand_path}", file=sys.stderr)
        return 1
    sources = {s["id"]: s for s in json.loads(cand_path.read_text(encoding="utf-8"))}
    print(f"音频源 {len(sources)} 个")

    real_path = MEDIA / "REAL-SOURCES.json"
    real = json.loads(real_path.read_text(encoding="utf-8"))
    clips = real["clips"]

    # 预检：每个音频源可解码、非静音
    usable = {}
    for sid, src in sources.items():
        p = audio_dir / src["file"]
        if not p.is_file():
            print(f"SKIP 缺失文件 {sid}", file=sys.stderr)
            continue
        try:
            info = probe(p)
            mean, peak = volumedetect(p)
        except Exception as exc:
            print(f"SKIP {sid} 探测失败 {exc}", file=sys.stderr)
            continue
        dur = float(info["format"]["duration"])
        if mean < MIN_MEAN_DB:
            print(f"SKIP {sid} 音源静音 mean={mean}dB", file=sys.stderr)
            continue
        usable[sid] = {**src, "duration": dur, "source_mean_db": mean}
        print(f"OK   {sid:28} {dur:6.1f}s mean={mean:6.1f}dB peak={peak:6.1f}dB")
    if len(usable) < 5:
        print(f"FAIL 可用音频仅 {len(usable)} 个，需要 ≥5", file=sys.stderr)
        return 1

    # 按 topic 过滤池（只保留确实可用的源），并用全局游标轮换
    pools: dict[str, list[str]] = {}
    for topic, ids in TOPIC_POOLS.items():
        kept = [i for i in ids if i in usable]
        if not kept:
            kept = sorted(usable)
        pools[topic] = kept
    fallback = sorted(usable)

    counters: dict[str, int] = {}

    def pick(topic: str, _idx: int) -> str:
        pool = pools.get(topic) or fallback
        # 每个主题独立轮换，保证池内每个音频都被使用、组合多样
        c = counters.get(topic, 0)
        counters[topic] = c + 1
        return pool[c % len(pool)]

    tmpdir = Path(tempfile.mkdtemp(prefix="attach-audio-"))
    jobs = []
    for idx, clip in enumerate(clips, start=1):
        if args.limit and idx > args.limit:
            break
        video = MEDIA / clip["video"].replace("media/", "", 1)
        if not video.is_file():
            print(f"FAIL 视频缺失 {video}", file=sys.stderr)
            return 1
        sid = pick(clip.get("topic", ""), idx)
        jobs.append((idx, clip, video, usable[sid], sid))

    results = []

    def work(job):
        idx, clip, video, src, sid = job
        out = tmpdir / f"v{idx:03d}.mp4"
        info = probe(video)
        dur = float(info["format"]["duration"])
        audio_path = audio_dir / src["file"]
        mux(video, audio_path, out, dur)
        mean, peak = volumedetect(out)
        gain = 0.0
        if mean < MIN_MEAN_DB:
            gain = TARGET_MEAN_DB - mean
            mux(video, audio_path, out, dur, gain_db=gain)
            mean, peak = volumedetect(out)
        return {
            "index": idx,
            "video": clip["video"],
            "audio_id": sid,
            "audio_url": src["url"],
            "audio_source": src["source"],
            "audio_license": src["license"],
            "audio_page": src.get("page", ""),
            "audio_style": src.get("style", ""),
            "audio_bytes": src.get("bytes", 0),
            "video_duration_s": round(dur, 3),
            "gain_db": round(gain, 1),
            "mean_volume_db": mean,
            "max_volume_db": peak,
            "out": str(out),
        }

    with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        for res in pool.map(work, jobs):
            results.append(res)
            print(f"[{len(results):2}/{len(jobs)}] {res['video']} + {res['audio_id']:28} "
                  f"mean={res['mean_volume_db']:6.1f}dB")

    low = [r for r in results if r["mean_volume_db"] < MIN_MEAN_DB]
    if low:
        print(f"FAIL {len(low)} 个视频低于 {MIN_MEAN_DB} dB", file=sys.stderr)
        for r in low[:5]:
            print(f"  {r['video']} mean={r['mean_volume_db']}", file=sys.stderr)
        return 1

    # 原子替换（同目录 rename，避免半写文件被服务读到）
    for res in results:
        dst = VIDEOS / Path(res["video"]).name
        shutil.move(res["out"], dst)
    shutil.rmtree(tmpdir, ignore_errors=True)

    # 更新 DB 音轨字段 + 实测时长
    db = DATA / "douyin.db"
    if db.is_file():
        conn = sqlite3.connect(db)
        for res in results:
            probe_info = probe(VIDEOS / Path(res["video"]).name)
            astream = next((s for s in probe_info["streams"]
                            if s["codec_type"] == "audio"), None)
            dur_ms = int(round(float(probe_info["format"]["duration"]) * 1000))
            conn.execute(
                "UPDATE videos SET duration_ms=?, audio_codec=?, has_audio=? WHERE id=?",
                (dur_ms, astream.get("codec_name") if astream else None,
                 1 if astream else 0, res["index"]))
        conn.commit()
        conn.close()
        print("DB 已更新音轨字段")

    # manifest
    manifest = {
        "generated_at": __import__("datetime").datetime.now().astimezone().isoformat(timespec="seconds"),
        "note": "60 个 Pexels 实拍视频（画面）+ Pixabay / Free Music Archive / "
                "Incompetech / ccMixter 真实音乐（音轨）。视频流未重编码，仅替换音轨并 loudnorm。",
        "target_mean_volume_db": TARGET_MEAN_DB,
        "license_summary": {
            "Pixabay Content License": "免费商用，无需署名（Pixabay 内容许可）",
            "CC BY 4.0": "署名即可商用（Creative Commons Attribution 4.0）",
        },
        "audio_sources": [v for v in usable.values()],
        "videos": [{k: v for k, v in r.items() if k != "out"} for r in results],
    }
    out_path = MEDIA / "AUDIO-SOURCES.json"
    out_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=1),
                        encoding="utf-8")

    means = [r["mean_volume_db"] for r in results]
    used = {}
    for r in results:
        used[r["audio_id"]] = used.get(r["audio_id"], 0) + 1
    print(f"\n完成 {len(results)} 个视频；mean_volume: min={min(means):.1f} "
          f"max={max(means):.1f} avg={sum(means)/len(means):.1f} dB")
    print("音频使用分布: " + ", ".join(f"{k}×{v}" for k, v in sorted(used.items())))
    print(f"manifest -> {out_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
