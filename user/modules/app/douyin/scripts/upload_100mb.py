#!/usr/bin/env python3
"""100MB 分片上传验收 + 服务端 RSS 采样（S6.2）。

用法：
  SERVER_PID=<pid> python3 upload_100mb.py [--file /tmp/douyin_100mb.mp4]

流程：
  1. 注册随机用户拿 Bearer token；
  2. POST /api/videos/uploads 建会话（每片 8MiB）；
  3. 逐片 PUT（body ≤8MiB，绕开 bento 32MiB 上限）；
  4. POST .../complete -> 202 + task_id；
  5. 轮询 GET /api/videos/<id>/status 直到 done/failed；
  6. 打印上传耗时、服务端 RSS 峰值/增长、任务状态。

另测「单片 100MB multipart POST」：预期被 bento max_body_bytes 拒绝，
用于如实记录框架限制。
"""
import argparse
import json
import os
import random
import string
import sys
import threading
import time
import urllib.error
import urllib.request

BASE = os.environ.get("DOUYIN_BASE", "http://127.0.0.1:30080")
PART_SIZE = 8 * 1024 * 1024


def http_json(method, path, body=None, headers=None, timeout=120):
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
            return response.status, response.read(), dict(response.headers)
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read(), dict(exc.headers or {})


def register():
    suffix = "".join(random.choice(string.ascii_lowercase + string.digits) for _ in range(8))
    account = "bench_%s@example.com" % suffix
    payload = {
        "account": account,
        "nickname": "压测" + suffix[:6],
        "password": "Bench#12345",
    }
    status, raw, _ = http_json("POST", "/api/auth/register", payload)
    if status not in (200, 201):
        print("REGISTER_FAILED", status, raw[:300])
        raise SystemExit(3)
    return account, json.loads(raw)["token"]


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
    def __init__(self, pid, interval=0.03):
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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--file", default="/tmp/douyin_100mb.mp4")
    parser.add_argument("--skip-single", action="store_true")
    args = parser.parse_args()

    path = args.file
    if not os.path.exists(path):
        print("MATERIAL_MISSING", path)
        return 2
    size = os.path.getsize(path)
    pid = int(os.environ.get("SERVER_PID") or 0)
    baseline = server_rss_kb(pid) if pid else 0

    account, token = register()
    print("REGISTERED", account)
    auth = {"Authorization": "Bearer " + token}

    if not args.skip_single:
        boundary = "----douyinbench%d" % random.randint(1000, 9999)
        head = (
            "--%s\r\nContent-Disposition: form-data; name=\"video\"; "
            "filename=\"single.mp4\"\r\nContent-Type: video/mp4\r\n\r\n" % boundary
        ).encode("utf-8")
        tail = ("\r\n--%s--\r\n" % boundary).encode("utf-8")
        with open(path, "rb") as handle:
            single_body = head + handle.read() + tail
        try:
            status, raw, _ = http_json(
                "POST", "/api/videos", single_body,
                {**auth, "Content-Type": "multipart/form-data; boundary=%s" % boundary,
                 "Idempotency-Key": "single-%s" % account},
                timeout=180,
            )
            print("SINGLE_100MB status=%d body=%s" % (status, raw[:160]))
        except Exception as exc:  # noqa: BLE001 - 记录框架拒绝的真实表现
            print("SINGLE_100MB exception=%s %s" % (type(exc).__name__, str(exc)[:160]))

    total_parts = (size + PART_SIZE - 1) // PART_SIZE
    status, raw, _ = http_json("POST", "/api/videos/uploads", {
        "title": "100MB 分片上传验收",
        "description": "bento 32MiB 限制下的分片方案",
        "tags": "压测,分片上传",
        "filename": os.path.basename(path),
        "size": size,
        "total_parts": total_parts,
    }, auth)
    if status != 201:
        print("INIT_FAILED", status, raw[:300])
        return 4
    session = json.loads(raw)
    upload_id = session["upload_id"]
    print("INIT", upload_id, "parts=", total_parts, "part_size=", session["part_size"])

    sampler = RssSampler(pid) if pid else None
    if sampler:
        sampler.start()
    started = time.time()
    with open(path, "rb") as handle:
        for index in range(total_parts):
            chunk = handle.read(PART_SIZE)
            status, raw, _ = http_json(
                "PUT", "/api/videos/uploads/%s/parts/%d" % (upload_id, index),
                chunk, {**auth, "Content-Type": "application/octet-stream"}, timeout=180)
            if status != 200:
                print("PART_FAILED", index, status, raw[:300])
                return 5
    upload_seconds = time.time() - started

    complete_started = time.time()
    status, raw, _ = http_json(
        "POST", "/api/videos/uploads/%s/complete" % upload_id, {}, auth, timeout=300)
    complete_seconds = time.time() - complete_started
    if sampler:
        sampler.stop()
    print("COMPLETE status=%d seconds=%.2f body=%s" %
          (status, complete_seconds, raw[:400]))
    if status != 202:
        return 6
    result = json.loads(raw)
    video_id = result["video_id"]
    task_id = result["task_id"]

    deadline = time.time() + 240
    final = None
    started_poll = time.time()
    while time.time() < deadline:
        status, raw, _ = http_json(
            "GET", "/api/videos/%d/status" % video_id, None, auth)
        final = json.loads(raw)
        if final["state"] in ("done", "failed", "canceled"):
            break
        time.sleep(0.5)
    print("FINAL", json.dumps(final, ensure_ascii=False))
    print("TASK_ID", task_id, "video_id", video_id)

    peak = sampler.peak if sampler else 0
    print("RESULT upload_seconds=%.2f complete_seconds=%.2f transcode_seconds=%.2f" %
          (upload_seconds, complete_seconds, time.time() - started_poll))
    print("RSS baseline_kb=%d peak_kb=%d growth_kb=%d samples=%d" %
          (baseline, peak, peak - baseline, sampler.samples if sampler else 0))
    ok = (peak - baseline) <= 50 * 1024 and final and final["state"] == "done"
    print("VERDICT", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
