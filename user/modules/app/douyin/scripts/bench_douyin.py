#!/usr/bin/env python3
"""抖音压测（S10）：1000 并发 Feed + 10/s 上传 + 50/s 评论，持续 60s。

指标：QPS / P50 / P99 / 错误率 / 服务端 RSS 增长。

说明：
  - Feed 用 --feed-concurrency 个 asyncio 客户端循环请求（默认 1000），
    在途连接由 --feed-inflight 限制（默认 256），避免客户端 fd/端口耗尽；
    服务端 bento 是「每连接一个 worker 线程」，1000 个同时在途连接会超出
    accept 队列（128）而被拒绝，脚本另跑 --burst 测该上限。
  - 上传/评论需要绕过固定窗口限流：启动 server 时设 DOUYIN_RATE_LIMIT=0
    （压测模式，见 README「压测」）。
  - 上传素材默认 /tmp/douyin_small.mp4（1s 360p），不存在时用 ffmpeg 生成。

用法：
  SERVER_PID=1234 python3 bench_douyin.py --duration 60
"""
import argparse
import asyncio
import json
import os
import random
import statistics
import string
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

BASE = os.environ.get("DOUYIN_BASE", "http://127.0.0.1:30080")
_parsed_base = urllib.parse.urlparse(BASE)
HOST = _parsed_base.hostname or "127.0.0.1"
PORT = _parsed_base.port or 30080


def server_rss_kb(pid):
    try:
        with open("/proc/%d/status" % pid, encoding="utf-8") as handle:
            for line in handle:
                if line.startswith("VmRSS:"):
                    return int(line.split()[1])
    except OSError:
        pass
    return 0


class RssSampler:
    def __init__(self, pid, interval=0.2):
        self.pid = pid
        self.interval = interval
        self.peak = 0
        self.samples = 0
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)

    def _run(self):
        while not self._stop.is_set():
            value = server_rss_kb(self.pid)
            if value:
                self.peak = max(self.peak, value)
                self.samples += 1
            self._stop.wait(self.interval)

    def start(self):
        self._thread.start()

    def stop(self):
        self._stop.set()
        self._thread.join(timeout=2)


def http_json_blocking(method, path, body=None, headers=None, timeout=60):
    data = None
    hdrs = dict(headers or {})
    if body is not None:
        if isinstance(body, (dict, list)):
            data = json.dumps(body).encode("utf-8")
            hdrs.setdefault("Content-Type", "application/json")
        else:
            data = body
    request = urllib.request.Request(BASE + path, data=data, method=method, headers=hdrs)
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            return response.status, response.read()
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read()


def register_user():
    suffix = "".join(random.choice(string.ascii_lowercase + string.digits) for _ in range(8))
    payload = {
        "account": "bench_%s@example.com" % suffix,
        "nickname": "压测" + suffix[:6],
        "password": "Bench#12345",
    }
    status, raw = http_json_blocking("POST", "/api/auth/register", payload)
    if status not in (200, 201):
        print("REGISTER_FAILED", status, raw[:200])
        raise SystemExit(3)
    return json.loads(raw)["token"]


async def raw_request(method, path, body, headers, timeout):
    started = time.perf_counter()
    writer = None
    try:
        reader, writer = await asyncio.wait_for(
            asyncio.open_connection(HOST, PORT, limit=4 * 1024 * 1024), timeout)
        lines = [
            "%s %s HTTP/1.1" % (method, path),
            "Host: %s:%d" % (HOST, PORT),
            "Connection: close",
        ]
        for key, value in (headers or {}).items():
            lines.append("%s: %s" % (key, value))
        if body:
            lines.append("Content-Length: %d" % len(body))
        request = ("\r\n".join(lines) + "\r\n\r\n").encode("utf-8") + (body or b"")
        writer.write(request)
        await asyncio.wait_for(writer.drain(), timeout)
        data = await asyncio.wait_for(reader.read(-1), timeout)
        elapsed = time.perf_counter() - started
        if not data.startswith(b"HTTP/1.1"):
            return None, elapsed, b""
        status = int(data.split(b" ", 2)[1])
        head_end = data.find(b"\r\n\r\n")
        return status, elapsed, data[head_end + 4:] if head_end >= 0 else b""
    except Exception:  # noqa: BLE001 - 网络错误计入错误率
        return None, time.perf_counter() - started, b""
    finally:
        if writer is not None:
            try:
                writer.close()
            except Exception:  # noqa: BLE001
                pass


class Results:
    def __init__(self):
        self.latencies = []
        self.errors = 0
        self.statuses = {}
        self.accepted = 0

    def add(self, status, latency):
        self.latencies.append(latency)
        if status is None:
            self.errors += 1
            self.statuses["network"] = self.statuses.get("network", 0) + 1
            return
        self.statuses[str(status)] = self.statuses.get(str(status), 0) + 1
        if 200 <= status < 300:
            self.accepted += 1
        else:
            self.errors += 1

    def summary(self, label, duration):
        if not self.latencies:
            print("%s qps=0 p50=0 p99=0 errors=0 total=0" % label)
            return
        ordered = sorted(self.latencies)
        p50 = ordered[int(len(ordered) * 0.50)]
        p99 = ordered[min(len(ordered) - 1, int(len(ordered) * 0.99))]
        print("%s qps=%.1f p50=%.1fms p99=%.1fms errors=%d total=%d statuses=%s" % (
            label, len(ordered) / duration, p50 * 1000, p99 * 1000,
            self.errors, len(ordered), json.dumps(self.statuses, sort_keys=True)))


def make_small_video(path):
    if os.path.exists(path):
        return
    subprocess.run([
        "ffmpeg", "-y", "-loglevel", "error",
        "-f", "lavfi", "-i", "testsrc2=size=360x640:rate=30",
        "-f", "lavfi", "-i", "sine=frequency=440",
        "-t", "1", "-c:v", "libx264", "-preset", "ultrafast", "-b:v", "800k",
        "-c:a", "aac", "-shortest", path,
    ], check=True)


def multipart_body(path, boundary, title):
    with open(path, "rb") as handle:
        payload = handle.read()
    head = ((
        "--%s\r\nContent-Disposition: form-data; name=\"title\"\r\n\r\n%s\r\n"
        "--%s\r\nContent-Disposition: form-data; name=\"tags\"\r\n\r\n压测\r\n"
        "--%s\r\nContent-Disposition: form-data; name=\"video\"; "
        "filename=\"bench.mp4\"\r\nContent-Type: video/mp4\r\n\r\n"
    ) % (boundary, title, boundary, boundary)).encode("utf-8")
    tail = ("\r\n--%s--\r\n" % boundary).encode("utf-8")
    return head + payload + tail


async def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--duration", type=float, default=60.0)
    parser.add_argument("--feed-concurrency", type=int, default=1000)
    parser.add_argument("--feed-inflight", type=int, default=256)
    parser.add_argument("--upload-rate", type=float, default=10.0)
    parser.add_argument("--comment-rate", type=float, default=50.0)
    parser.add_argument("--small-video", default="/tmp/douyin_small.mp4")
    parser.add_argument("--burst", action="store_true", help="只做 1000 同时连接突发测试")
    args = parser.parse_args()

    token = register_user()
    auth = {"Authorization": "Bearer " + token}
    status, raw = http_json_blocking("GET", "/api/feed?limit=10")
    videos = json.loads(raw)["items"] if status == 200 else []
    video_ids = [item["id"] for item in videos] or [1]
    print("READY feed_status=%d videos=%d" % (status, len(video_ids)))

    pid = int(os.environ.get("SERVER_PID") or 0)
    baseline = server_rss_kb(pid) if pid else 0
    sampler = RssSampler(pid) if pid else None
    if sampler:
        sampler.start()

    feed = Results()
    comments = Results()
    uploads = Results()
    make_small_video(args.small_video)

    if args.burst:
        started = time.perf_counter()
        statuses = await asyncio.gather(*[
            raw_request("GET", "/api/feed?limit=1", None, {}, 30)
            for _ in range(args.feed_concurrency)
        ])
        elapsed = time.perf_counter() - started
        ok = sum(1 for status, _, _ in statuses if status and 200 <= status < 300)
        print("BURST concurrent=%d ok=%d errors=%d seconds=%.2f" % (
            args.feed_concurrency, ok, len(statuses) - ok, elapsed))
        return 0

    deadline = time.perf_counter() + args.duration
    semaphore = asyncio.Semaphore(args.feed_inflight)

    async def feed_worker():
        while time.perf_counter() < deadline:
            async with semaphore:
                status, latency, _ = await raw_request(
                    "GET", "/api/feed?limit=10", None, {}, 20)
            feed.add(status, latency)

    async def comment_worker():
        index = 0
        while time.perf_counter() < deadline:
            index += 1
            video_id = video_ids[index % len(video_ids)]
            payload = json.dumps({
                "content": "压测评论 %d-%d" % (int(time.time()), index)
            }).encode("utf-8")
            status, latency, body = await raw_request(
                "POST", "/api/videos/%d/comments" % video_id, payload,
                {**auth, "Content-Type": "application/json"}, 20)
            if status and status >= 400 and not getattr(comments, "first_body", b""):
                comments.first_body = body
                print("COMMENT_ERR", status, body[:240])
            comments.add(status, latency)
            await asyncio.sleep(max(0.0, 1.0 / args.comment_rate))

    async def upload_worker():
        index = 0
        while time.perf_counter() < deadline:
            index += 1
            boundary = "----bench%d" % index
            body = multipart_body(args.small_video, boundary,
                                  "压测上传 %d-%d" % (int(time.time()), index))
            status, latency, response_body = await raw_request(
                "POST", "/api/videos", body,
                {"Authorization": auth["Authorization"],
                 "Content-Type": "multipart/form-data; boundary=%s" % boundary,
                 "Idempotency-Key": "bench-%d-%d" % (int(time.time()), index)}, 60)
            if status and status >= 400 and not getattr(uploads, "first_body", b""):
                uploads.first_body = response_body
                print("UPLOAD_ERR", status, response_body[:240])
            uploads.add(status, latency)
            await asyncio.sleep(max(0.0, 1.0 / args.upload_rate))

    tasks = [feed_worker() for _ in range(args.feed_concurrency)]
    tasks += [comment_worker(), upload_worker()]
    started = time.perf_counter()
    await asyncio.gather(*tasks)
    elapsed = time.perf_counter() - started
    if sampler:
        sampler.stop()

    feed.summary("FEED", elapsed)
    comments.summary("COMMENT", elapsed)
    uploads.summary("UPLOAD", elapsed)
    peak = sampler.peak if sampler else 0
    print("RSS baseline_kb=%d peak_kb=%d growth_kb=%d samples=%d" % (
        baseline, peak, peak - baseline, sampler.samples if sampler else 0))
    if feed.latencies:
        ordered = sorted(feed.latencies)
        p99 = ordered[min(len(ordered) - 1, int(len(ordered) * 0.99))]
        error_rate = feed.errors / len(ordered)
        mem_ok = (peak - baseline) <= max(0, int(baseline * 0.10)) if baseline else False
        verdict = ("PASS" if p99 <= 0.5 and error_rate <= 0.01 and mem_ok else "FAIL")
        print("VERDICT %s p99_ms=%.1f error_rate=%.3f mem_ok=%s" % (
            verdict, p99 * 1000, error_rate, mem_ok))
    return 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
