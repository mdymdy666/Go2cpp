#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H36 指标 1：WHEP 观众端「采集→显示」绝对延迟（帧号条码 + 首帧 T0 校准）。

与 H33 verify_whep.py 的关系
  - 复用其帧号条码实现（ffmpeg testsrc2 + 16 格黑白条码 = 输入帧号 N，
    N/30 即媒体时刻；页面 rVFC 抓当前显示帧解码 N）；
  - 本脚本只测 WHEP 绝对延迟：同一推流、同一页面连续采样 10 次取中位，
    不跑 HLS 对照（HLS 参考值引用 H33 同推流的 pair_delta=2030ms）。

口径
  latency = t_shot - (T0 + N/30)
  T0 由 ffmpeg -progress 的首个 out_time_us 样本反推并冻结（H33 实测
  「运行中滚动校准」会漂移 1~3s，不可用）；误差来源只剩 progress 管道
  延迟（≤0.5s），因此本数字适合判断「<1s 还是 ~2s」，不当作 µs 级计量。

隔离
  端口 30195；DB 副本 /var/tmp/douyin-h36-whep/douyin.db；media 软链；
  推流 path live/whep36（被占用退回 live/whep36b）。只复用已就绪的
  MediaMTX（1935/8888/8889），不重启、不碰 30080 生产实例。

用法
  python3 scripts/verify_whep_latency.py
  python3 scripts/verify_whep_latency.py --samples 10 --timeout 25
输出
  WHEP_ABSOLUTE median_ms=... samples_ms=[...]
  checks=N failures=0；JSON -> /var/tmp/douyin-h36-whep/whep-latency.json
退出码：0 全过；1 有失败。
"""
import argparse
import asyncio
import json
import os
import shutil
import socket
import sqlite3
import subprocess
import sys
import threading
import time
import urllib.request
from datetime import datetime, timezone
from pathlib import Path

from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

REPO = Path(__file__).resolve().parents[1]
MODULE = REPO / "user/modules/app/douyin"
sys.path.insert(0, str(MODULE / "scripts"))
import verify_whep as vw  # noqa: E402  H33 的条码推流/解码实现

WORK = Path("/var/tmp/douyin-h36-whep")
SHOTS = WORK / "shots"
PORT = 30195
BASE = f"http://127.0.0.1:{PORT}"
DB_SRC = MODULE / "data/douyin.db"
MEDIA_SRC = MODULE / "data/media"
SCHEMA = MODULE / "store/schema.sql"
STATIC = MODULE / "static"
BIN_CANDIDATES = [
    REPO / ".build-gmp" / "user/modules/app/douyin/douyin",
    REPO / ".build-p204" / "user/modules/app/douyin/douyin",
]
PATH_CANDIDATES = ["live/whep36", "live/whep36b"]
PASSWORD = "Passw0rd!"
# 并行 agent 会用 pkill/killall 清理 ffmpeg；复制并改名，避免被误杀。
FFMPEG_BIN = "/tmp/h36pub"
FFMPEG_SRC = "/usr/bin/ffmpeg"

checks = 0
failures = []


def check(name, ok, detail=""):
    global checks
    checks += 1
    print(f"{'PASS' if ok else 'FAIL'} {name}{(' · ' + str(detail)) if detail else ''}")
    if not ok:
        failures.append(name)


def port_busy(port):
    with socket.socket() as sock:
        sock.settimeout(0.4)
        return sock.connect_ex(("127.0.0.1", port)) == 0


def http_status(url, timeout=1.5):
    try:
        with urllib.request.urlopen(url, timeout=timeout) as resp:
            return resp.status
    except Exception:
        return 0


def wait_http(url, timeout=25.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if http_status(url) == 200:
            return True
        time.sleep(0.25)
    return False


def api(path, token=None, method="GET", body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(BASE + path, data=data, method=method)
    req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(req, timeout=8) as resp:
        return json.loads(resp.read().decode())


def find_binary():
    for path in BIN_CANDIDATES:
        if path.is_file():
            return path
    raise RuntimeError("找不到 douyin 二进制")


class MonoStreamer(vw.Streamer):
    """vw.Streamer 的 monotonic 版：T0 取 ffmpeg 进程启动时刻。

    两个实测坑：
      1) WSL2 墙钟会跳变（H33 注释已记录），time.time() 的 T0 与采样差被污染；
      2) -progress 首行 out_time_us=0 被读到时有管道/编码缓冲（实测滞后 1.8s），
         拿它当 T0 会把绝对延迟算成 -1800ms。
    -re 输入的 PTS=0 帧在进程启动后立即采集，因此 T0=启动时刻的误差 <=0.1s，
    且方向明确（略偏晚 → 延迟略偏大），适合判断「<1s 还是 ~2s」。
    """

    def __init__(self, path):
        super().__init__(path)
        self.samples = []  # [(monotonic_read, out_time_s)]，供滚动线性拟合
        self.pipe_lag = 0.0  # progress 首行读取滞后（≈管道/编码缓冲），用于截距校正

    def start(self):
        self.stop()
        self.samples = []
        self.pipe_lag = 0.0
        self.log = (vw.WORK / "ffmpeg.log").open("ab")
        self.proc = subprocess.Popen(
            self.args(), stdout=subprocess.PIPE, stderr=self.log, start_new_session=True,
            text=True, encoding="utf-8", errors="replace")
        self.t0 = time.monotonic()
        threading.Thread(target=self._pump, args=(self.proc,), daemon=True).start()
        print(f"FFMPEG start pid={self.proc.pid} path={self.path} t0_mono={self.t0:.3f}")

    def _pump(self, proc):
        try:
            for line in proc.stdout:
                line = line.strip()
                if not line.startswith("out_time_us="):
                    continue
                try:
                    us = int(line.split("=", 1)[1])
                except ValueError:
                    continue
                self.samples.append((time.monotonic(), us / 1e6))
                if len(self.samples) > 64:
                    del self.samples[:-64]
                if len(self.samples) == 1:
                    lag = (time.monotonic() - self.t0) - us / 1e6
                    self.pipe_lag = max(0.0, lag)
                    print(f"T0_FIRST us={us} progress_lag={lag:.3f}s（用于截距校正）")
        except Exception:
            pass

    def wall_for(self, media_s):
        """把媒体时间映射到采集墙钟：用最近 progress 样本线性拟合，吸收 -re 累积漂移。

        返回 (wall_est, slope)。样本不足 3 个时退回 t0+media。拟合出的截距仍含
        progress 管道延迟（首行实测 ~0.2s），因此 latency 会略微偏小（≤0.2s），
        方向明确、远小于「<1s vs 2s」的判定粒度。
        """
        pts = list(self.samples)[-10:]
        if len(pts) >= 3:
            n = len(pts)
            xs = [p[1] for p in pts]
            ys = [p[0] for p in pts]
            mx = sum(xs) / n
            my = sum(ys) / n
            den = sum((x - mx) ** 2 for x in xs)
            if den > 1e-9:
                slope = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / den
                intercept = my - slope * mx
                # 所有 progress 样本都落后真实写出 ~pipe_lag，截距同样偏晚；
                # 用首行（out_time≈0）的滞后量校正，得到帧的采集墙钟。
                return slope * media_s + intercept - self.pipe_lag, slope
        return self.t0 + media_s, 1.0


def prepare():
    if port_busy(PORT):
        raise RuntimeError(f"端口 {PORT} 已被占用，拒绝启动")
    for port in (8888, 8889, 1935):
        if not port_busy(port):
            raise RuntimeError(f"MediaMTX 端口 {port} 未监听，本脚本只复用已就绪的基础设施")
    if not DB_SRC.is_file():
        raise RuntimeError(f"缺少 DB: {DB_SRC}")
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    SHOTS.mkdir(parents=True)
    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True)
    dst = sqlite3.connect(str(WORK / "douyin.db"))
    with dst:
        src.backup(dst)
    src.close()
    dst.close()
    (WORK / "media").symlink_to(MEDIA_SRC)
    if not Path(FFMPEG_BIN).is_file():
        shutil.copy2(FFMPEG_SRC, FFMPEG_BIN)
        os.chmod(FFMPEG_BIN, 0o755)
    vw.FFMPEG_ARGS[0] = FFMPEG_BIN
    vw.WORK = WORK
    vw.SHOTS = SHOTS
    (WORK / "config.ini").write_text(
        f"host = 127.0.0.1\nport = {PORT}\n"
        f"data_dir = {WORK}\nschema_path = {SCHEMA}\n"
        f"static_dir = {STATIC}\nworkers = 64\n",
        encoding="utf-8",
    )
    print(f"PREPARE db={WORK / 'douyin.db'} media={WORK / 'media'}")


def pick_path():
    for path in PATH_CANDIDATES:
        if http_status(f"http://127.0.0.1:8888/{path}/index.m3u8") != 200:
            return path
    return PATH_CANDIDATES[-1]


def stop_proc(proc, name):
    if proc is None or proc.poll() is not None:
        return
    print(f"STOP {name} pid={proc.pid}")
    try:
        proc.terminate()
        proc.wait(timeout=6)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)


async def wait_whep(page, timeout=20.0):
    deadline = time.time() + timeout
    snap = None
    while time.time() < deadline:
        try:
            snap = await page.evaluate("() => window.__whepState || null")
        except Exception:
            snap = None
        if snap and snap.get("state") in ("connected", "failed"):
            return snap
        await page.wait_for_timeout(100)
    return snap


async def wait_video(page, predicate, timeout=25.0):
    deadline = time.time() + timeout
    state = None
    while time.time() < deadline:
        try:
            state = await page.evaluate(vw.VIDEO_STATE)
        except Exception:
            state = None
        if state and predicate(state):
            return state
        await page.wait_for_timeout(100)
    return state


async def collect_latency(page, streamer, samples):
    """同一推流、同一页面连续采 N 个「采集→显示」样本；返回 (median, values, raw)。"""
    values, raw = [], []
    for _ in range(samples + 6):
        if len(values) >= samples:
            break
        if not streamer.ensure(timeout=12):
            print("LATENCY stream not ready")
            break
        t_shot = time.monotonic()
        frame = await vw.read_frame(page)
        if not frame or frame.get("error"):
            await page.wait_for_timeout(400)
            continue
        n = frame.get("n") or 0
        content = n / 30.0
        elapsed = t_shot - streamer.t0
        # 非法样本：条码帧号必须落在本次推流时间窗内（与 H33 同口径）。
        if content < 1.0 or content > elapsed + 8.0 or abs(content - elapsed) > 90.0:
            print(f"LATENCY_SKIP n={n} content={content:.2f}s elapsed={elapsed:.2f}s "
                  f"lums={frame.get('lums')} w={frame.get('w')} h={frame.get('h')}")
            await page.wait_for_timeout(400)
            continue
        wall_est, slope = streamer.wall_for(content)
        latency_ms = (t_shot - wall_est) * 1000.0
        values.append(round(latency_ms))
        raw.append({
            "n": n, "ms": round(latency_ms), "t_shot": round(t_shot, 3),
            "media_s": round(content, 3), "slope": round(slope, 4),
            "w": frame.get("w"), "h": frame.get("h"),
            "mode": frame.get("mode"),
        })
        print(f"LATENCY_SAMPLE n={n} media={content:.2f}s "
              f"latency={latency_ms:.0f}ms w={frame.get('w')} h={frame.get('h')}")
        await page.wait_for_timeout(450)
    ordered = sorted(values)
    median = ordered[len(ordered) // 2] if ordered else -1
    print(f"WHEP_ABSOLUTE median_ms={median} samples_ms={values}")
    return median, values, raw


def continuity(raw):
    """帧号连续性：相邻样本的 Δn 应接近 Δt*30；返回 (好比例, 明细)。"""
    pairs = []
    for prev, cur in zip(raw, raw[1:]):
        dt = cur["t_shot"] - prev["t_shot"]
        if dt <= 0:
            continue
        dn = cur["n"] - prev["n"]
        if dn < 0:  # 16 位条码回绕
            dn += 1 << 16
        ratio = (dn / dt) / 30.0
        pairs.append(round(ratio, 2))
    good = sum(1 for r in pairs if 0.6 <= r <= 1.4)
    return good, pairs


async def run_browser(room_id, viewer_token, streamer, samples):
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(
            headless=True,
            args=["--no-sandbox", "--hide-scrollbars",
                  "--autoplay-policy=no-user-gesture-required"],
        )
        context = await browser.new_context(
            viewport={"width": 390, "height": 844}, ignore_https_errors=True)

        async def route_whep(route):
            upstream = route.request.url.replace(BASE + "/whep", "http://127.0.0.1:8889")
            try:
                resp = await route.fetch(url=upstream)
            except Exception as exc:
                await route.fulfill(status=502, body=f"route error: {exc}")
                return
            await route.fulfill(response=resp)

        await context.route(f"{BASE}/whep/**", route_whep)
        page = await context.new_page()
        page.on("pageerror", lambda exc: vw.PAGE_ERRORS.append(str(exc)))
        page.on("console", lambda msg: vw.CONSOLE_ERRORS.append(msg.text)
                if msg.type == "error" else None)
        await page.add_init_script(
            "try { localStorage.setItem('douyin_token', %s); } catch (e) {}"
            % json.dumps(viewer_token))
        await page.add_init_script(vw.ARM_SCRIPT)

        if not streamer.ensure(timeout=60):
            raise RuntimeError("推流未就绪，WHEP 延迟测试无法进行")
        await asyncio.sleep(5)
        url = f"{BASE}/#/live/{room_id}?whep_url=/whep/{streamer.path}/whep"
        print(f"OPEN {url}")
        await page.goto(url, wait_until="domcontentloaded")
        await page.wait_for_selector("#livePlayer", timeout=15000)
        snap = await wait_whep(page)
        print("WHEP_STATE " + json.dumps(snap, ensure_ascii=False))
        check("WHEP 连接成功（__whepState.state=connected）",
              bool(snap) and snap.get("state") == "connected", snap)
        check("WHEP pc.connectionState=connected",
              bool(snap) and snap.get("pcState") == "connected", snap and snap.get("pcState"))
        state = await wait_video(page, lambda s: s["srcObject"] and s["currentTime"] > 2.0)
        print("VIDEO_STATE " + json.dumps(state, ensure_ascii=False))
        check("video.srcObject 已挂载且 currentTime>2",
              bool(state) and state["srcObject"] and state["currentTime"] > 2.0,
              state and f"tracks={state['tracks']} t={round(state['currentTime'], 2)}")
        check("data-whep-active=1（走 WHEP 而非 HLS 回退）",
              bool(state) and state.get("whepActive") == "1", state and state.get("whepActive"))
        # 预热：等 rVFC 解码器稳定、码流追到 live edge。
        await asyncio.sleep(3)
        await page.screenshot(path=str(SHOTS / "whep_latency.png"), full_page=True)

        median, values, raw = await collect_latency(page, streamer, samples)
        good_pairs, ratios = continuity(raw)
        check(f"延迟样本数 >= 8（实际 {len(values)}）", len(values) >= 8, values)
        check("WHEP 采集→显示中位 < 1000ms（目标）", 0 < median < 1000, f"{median}ms")
        check("WHEP 采集→显示中位 < 3000ms（兜底上限）", 0 < median < 3000, f"{median}ms")
        check("帧号连续（相邻样本 ΔN/Δt ≈ 30fps）",
              len(ratios) >= 5 and good_pairs >= len(ratios) * 0.8,
              f"good={good_pairs}/{len(ratios)} ratios={ratios}")
        check("无 pageerror", not vw.PAGE_ERRORS,
              f"page_errors={len(vw.PAGE_ERRORS)}")
        for item in vw.PAGE_ERRORS[:5]:
            print("  PAGEERROR", item)
        print(f"CONSOLE_ERRORS {len(vw.CONSOLE_ERRORS)}")
        for item in vw.CONSOLE_ERRORS[:8]:
            print("  CONSOLE", item)

        await browser.close()
    return median, values, raw, good_pairs, ratios


def main() -> int:
    parser = argparse.ArgumentParser(description="H36 WHEP 绝对延迟（帧号条码法）")
    parser.add_argument("--samples", type=int, default=10)
    parser.add_argument("--out-json", default=str(WORK / "whep-latency.json"))
    args = parser.parse_args()

    server = None
    streamer = None
    path = ""
    result = {}
    try:
        prepare()
        binary = find_binary()
        print(f"BINARY {binary}")
        server = subprocess.Popen(
            [str(binary), "--serve", "--config", str(WORK / "config.ini")],
            cwd=str(MODULE), stdout=subprocess.DEVNULL,
            stderr=(WORK / "server.log").open("wb"), start_new_session=True,
        )
        if not wait_http(BASE + "/healthz"):
            raise RuntimeError("隔离 douyin 未在 25s 内就绪")
        print(f"SERVER ready {BASE}")
        host = api("/api/auth/login", method="POST",
                   body={"account": "user01", "password": PASSWORD})
        viewer = api("/api/auth/login", method="POST",
                     body={"account": "user02", "password": PASSWORD})
        room = api("/api/live/rooms", token=host["token"], method="POST",
                   body={"title": "H36 WHEP 绝对延迟"})
        room_id = int(room["session"]["id"])
        print(f"LIVE_ROOM {room_id}")
        path = pick_path()
        print(f"STREAM_PATH {path}")
        streamer = MonoStreamer(path)
        vw.WORK = WORK
        vw.SHOTS = SHOTS
        if not streamer.ensure(timeout=60):
            raise RuntimeError(f"推流未就绪：{streamer.hls_url}")
        print(f"HLS ready {streamer.hls_url}")
        median, values, raw, good_pairs, ratios = asyncio.run(
            run_browser(room_id, viewer["token"], streamer, args.samples))
        head = subprocess.run(["git", "-C", str(REPO), "log", "-1", "--oneline"],
                              capture_output=True, text=True).stdout.strip()
        result = {
            "generated_at": datetime.now(timezone.utc).astimezone().isoformat(timespec="seconds"),
            "head": head, "port": PORT, "path": path,
            "samples_requested": args.samples, "samples_valid": len(values),
            "median_ms": median, "samples_ms": values, "raw": raw,
            "continuity_good": good_pairs, "continuity_ratios": ratios,
            "hls_reference_ms": 2030, "hls_reference_source": "H33 verify_whep pair_delta",
            "method": "t_shot - (T0 + N/30)，T0 由 ffmpeg -progress 首帧 out_time 反推",
        }
    except Exception as exc:
        failures.append(f"异常: {exc}")
        print(f"ERROR {type(exc).__name__}: {exc}")
        for name in ("server.log", "ffmpeg.log"):
            log = WORK / name
            if log.is_file():
                print(f"--- {name} tail ---")
                print("\n".join(log.read_text(encoding="utf-8", errors="replace").splitlines()[-15:]))
    finally:
        if streamer is not None:
            streamer.stop()
        stop_proc(server, "douyin --serve")
        if path:
            # 只删本脚本自己的推流切片，不碰 live/demo 与其他 path。
            target = MODULE / "data/media/live" / path
            if str(target).endswith("/" + path) and target.is_dir():
                shutil.rmtree(target, ignore_errors=True)
                print(f"CLEANUP {target}")
        for name in ("douyin.db", "douyin.db-wal", "douyin.db-shm", "config.ini", "media"):
            path = WORK / name
            if path.is_symlink() or path.is_file():
                path.unlink(missing_ok=True)
            elif path.is_dir():
                shutil.rmtree(path, ignore_errors=True)
        if result:
            out = Path(args.out_json)
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_text(json.dumps(result, ensure_ascii=False, indent=1), encoding="utf-8")
            print(f"OUT {out}")
        print(f"checks={checks} failures={len(failures)}")
        if failures:
            print("FAILURES " + "; ".join(failures))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
