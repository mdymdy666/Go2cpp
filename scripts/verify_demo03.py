#!/usr/bin/env python3
"""demo 03（WebRTC 媒体栈仪表盘，端口 30303）的端到端验收脚本。

用法（真树根目录下）：

    python3 scripts/verify_demo03.py

默认行为：
  1. 若 127.0.0.1:30303 没有监听，自动拉起
     `<repo>/.build-demo03/demo03_media`（也接受 `.build-gmp/demo03_media`
     等路径），跑完自动发 SIGTERM 并等待退出；
  2. 若端口已被占用，先检查 `/healthz` 的 service 字段：
     - 是 `go2cpp-demo03-media` → 复用已有服务；
     - 不是 → 直接报错退出（避免误把 03-concurrency 当成 media demo 验证）。

常用参数：
    --binary PATH     指定可执行文件
    --base-url URL    指定服务地址（不再自动拉起）
    --keep            验证完不杀自己拉起的进程（调试用）

输出：最后一行固定为 `checks=<N> failures=<M>`，退出码 0 表示全过。
"""

from __future__ import annotations

import argparse
import json
import os
import signal
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BINARIES = [
    ROOT / ".build-demo03" / "demo03_media",
    ROOT / ".build-gmp" / "demo03_media",
    ROOT / ".build-gmp" / "demo-03-media-webrtc" / "demo03_media",
    ROOT / ".build-demo-h66" / "demo03_media",
]
DEFAULT_PORT = 30303
SERVICE = "go2cpp-demo03-media"

checks = 0
failures = 0
fail_lines: list[str] = []


def check(name: str, ok: bool, detail: str = "") -> bool:
    global checks, failures
    checks += 1
    if ok:
        print(f"[PASS] {name}")
    else:
        failures += 1
        fail_lines.append(f"{name}: {detail}")
        print(f"[FAIL] {name} {detail}")
    return ok


def http(url: str, method: str = "GET", timeout: float = 8.0, body=None):
    """返回 (status, headers, body_bytes)；不抛 HTTPError。"""
    if body is not None:
        data = json.dumps(body).encode("utf-8")
    else:
        data = b"{}" if method == "POST" else None
    request = urllib.request.Request(url, data=data, method=method)
    if method == "POST":
        request.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            return response.status, dict(response.headers), response.read()
    except urllib.error.HTTPError as error:
        return error.code, dict(error.headers), error.read()
    except Exception as error:  # noqa: BLE001 - 网络错误统一转成 0
        return 0, {}, str(error).encode("utf-8", "replace")


def http_json(url: str, method: str = "GET", body=None):
    status, _headers, body = http(url, method, body=body)
    try:
        return status, json.loads(body.decode("utf-8"))
    except Exception:
        return status, None


def port_open(port: int, timeout: float = 0.3) -> bool:
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=timeout):
            return True
    except OSError:
        return False


def wait_health(base: str, timeout: float = 10.0) -> bool:
    deadline = time.time() + timeout
    while time.time() < deadline:
        status, payload = http_json(base + "/healthz")
        if status == 200 and isinstance(payload, dict) and payload.get("ok"):
            return True
        time.sleep(0.2)
    return False


def start_server(binary: Path, base: str, keep: bool):
    if not binary.is_file():
        print(f"[FAIL] 找不到可执行文件: {binary}", file=sys.stderr)
        return None
    log_path = Path("/tmp/demo03_verify.log")
    print(f"[INFO] 启动 {binary}，日志 {log_path}")
    log = open(log_path, "wb")
    process = subprocess.Popen(
        [str(binary)],
        cwd=str(ROOT),
        stdout=log,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    process._log_file = log  # type: ignore[attr-defined]
    if not wait_health(base, 10.0):
        print("[FAIL] 服务 10s 内未通过 /healthz", file=sys.stderr)
        if not keep:
            stop_server(process)
        return None
    return process


def stop_server(process) -> None:
    if process is None:
        return
    if process.poll() is None:
        try:
            process.send_signal(signal.SIGTERM)
            process.wait(timeout=5)
        except Exception:
            try:
                process.kill()
                process.wait(timeout=3)
            except Exception:
                pass
    log = getattr(process, "_log_file", None)
    if log is not None:
        try:
            log.close()
        except Exception:
            pass


def metric_map(scenario: dict) -> dict[str, str]:
    out: dict[str, str] = {}
    for item in scenario.get("metrics", []):
        out[str(item.get("key", ""))] = str(item.get("value", ""))
    return out


def series_map(scenario: dict) -> dict[str, list]:
    return {str(item.get("name", "")): item.get("points", []) for item in scenario.get("series", [])}


def as_float(text: str, default: float = -1.0) -> float:
    cleaned = text.replace("%", "").replace(" ", "").replace(",", "")
    try:
        return float(cleaned)
    except ValueError:
        return default


def ratio_ok(text: str, numerator: float, denominator: float) -> bool:
    return text.strip() == f"{numerator:.0f}/{denominator:.0f}"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", type=Path, default=None)
    parser.add_argument("--base-url", type=str, default=None)
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()

    base = (args.base_url or f"http://127.0.0.1:{DEFAULT_PORT}").rstrip("/")
    process = None

    print(f"[INFO] 验证目标: {base}")
    if args.base_url is None and port_open(DEFAULT_PORT):
        status, payload = http_json(base + "/healthz")
        service = payload.get("service") if isinstance(payload, dict) else None
        if status != 200 or service != SERVICE:
            print(
                f"[FAIL] 30303 已被其它服务占用（service={service!r}，期望 {SERVICE!r}）。\n"
                "       请先停止旧 demo（例如 demo03_concurrency），再重跑本脚本。",
                file=sys.stderr,
            )
            return 2
        print("[INFO] 复用已有 demo03-media 服务")
    else:
        binary = args.binary
        if binary is None:
            binary = next((candidate for candidate in DEFAULT_BINARIES if candidate.is_file()), None)
        if binary is None:
            print(
                "[FAIL] 找不到 demo03_media；先编译：\n"
                "       cmake --build .build-demo03 --target demo03_media -j8",
                file=sys.stderr,
            )
            return 2
        process = start_server(Path(binary), base, args.keep)
        if process is None:
            return 2

    try:
        verify_ui_and_api(base)
    finally:
        if process is not None and not args.keep:
            stop_server(process)

    print()
    if fail_lines:
        print("失败项：")
        for line in fail_lines:
            print("  -", line)
    print(f"checks={checks} failures={failures}")
    return 0 if failures == 0 else 1


def verify_ui_and_api(base: str) -> None:
    # --- 静态源码检查：行数与真实 media 调用 --------------------------------
    sources = sorted(Path(ROOT, "demo", "03-media-webrtc").glob("*.cpp")) + sorted(
        Path(ROOT, "demo", "03-media-webrtc").glob("*.hpp")
    )
    total_lines = 0
    source_text = ""
    for source in sources:
        try:
            text = source.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        total_lines += len(text.splitlines())
        source_text += text
    check("C++ 源码 >= 3000 行", total_lines >= 3000, f"实际 {total_lines}")
    media_calls = {
        "RtpPacketView::Parse": "RTP 解析",
        "EncodeFixedRtpHeader": "RTP 编码",
        "EncodeCompound": "RTCP 复合包",
        "ParseCompound": "RTCP 解析",
        "SrtpSession": "SRTP",
        "SrtpReceiver": "重放窗口",
        "JitterBuffer": "Jitter Buffer",
        "NackGenerator": "NACK",
        "RtxCache": "RTX",
        "TwccFeedbackBuilder": "TWCC",
        "GccCongestionController": "GCC",
        "Pacer": "Pacer",
        "CreateEncoder": "编解码",
        "CreateDecoder": "编解码",
    }
    missing = [name for name in media_calls if name not in source_text]
    check("源码真实调用 media 的 14 个符号", not missing, f"缺失 {missing}")

    # --- 首页 --------------------------------------------------------------
    status, headers, index = http(base + "/")
    index_text = index.decode("utf-8", "replace")
    check("GET / 返回 200", status == 200, f"status={status}")
    check("首页 > 5000 字节", len(index) > 5000, f"bytes={len(index)}")
    check("首页 Content-Type 是 HTML", "text/html" in headers.get("Content-Type", ""), headers.get("Content-Type", ""))
    for scenario_id in ("rtp", "srtp", "jitter", "nack", "twcc", "p2p"):
        check(f"首页包含卡片 {scenario_id}", f'data-id="{scenario_id}"' in index_text)
    check("首页是暗色主题", "--bg: #060a14" in index_text and "background" in index_text)
    check("首页含 500ms 自刷新", "setInterval(refresh" in index_text and "500" in index_text)
    check("首页含输入参数控件", "data-param=" in index_text and "renderInputs" in index_text)
    check("首页含一键全跑汇总表",
          'id="run-summary"' in index_text and "summary-body" in index_text
          and "summary-table" in index_text)
    check("首页 API 使用相对路径", "api/" in index_text and "location.pathname" in index_text)
    for title in ("RTP / RTCP 编解码", "SRTP 加解密与认证", "Jitter Buffer 重排",
                  "NACK / RTX 重传", "TWCC / GCC 带宽估计", "P2P 媒体经 ICE 通道"):
        check(f"首页包含标题「{title}」", title in index_text)

    # --- 公网前缀与健康检查 -------------------------------------------------
    status, _headers, prefix_index = http(base + "/demo/03/")
    check("GET /demo/03/ 返回 200", status == 200, f"status={status}")
    check("/demo/03/ 与首页一致", prefix_index == index, f"{len(prefix_index)} vs {len(index)}")
    status, prefixed = http_json(base + "/demo/03/api/status")
    check("/demo/03/api/status 返回 JSON", status == 200 and isinstance(prefixed, dict) and prefixed.get("ok") is True)
    status, health = http_json(base + "/healthz")
    check("/healthz 返回本服务", status == 200 and isinstance(health, dict) and health.get("service") == SERVICE)
    status, meta = http_json(base + "/api/meta")
    meta_scenarios = meta.get("scenarios", []) if isinstance(meta, dict) else []
    meta_params = sum(len(item.get("params", [])) for item in meta_scenarios)
    check("/api/meta 含 6 个场景与复用清单",
          status == 200 and isinstance(meta, dict) and len(meta_scenarios) == 6
          and len(meta.get("reuse", [])) >= 10)
    check("/api/meta 每个场景都有可调输入参数",
          len(meta_scenarios) == 6
          and all(len(item.get("params", [])) >= 1 for item in meta_scenarios)
          and meta_params >= 10,
          f"params={meta_params}")
    check("/api/meta 参数带 min/max/default/step",
          all("min" in p and "max" in p and "default" in p and "step" in p
              for item in meta_scenarios for p in item.get("params", [])))

    # --- 错误路径 ----------------------------------------------------------
    status, _headers, _body = http(base + "/api/scenario/nope")
    check("未知场景返回 404", status == 404, f"status={status}")
    status, _headers, _body = http(base + "/api/run/nope", method="POST")
    check("运行未知场景返回 404", status == 404, f"status={status}")
    status, _headers, _body = http(base + "/nope/nope")
    check("未知路径返回 404", status == 404, f"status={status}")

    # --- 重置 + 全跑 --------------------------------------------------------
    status, reset = http_json(base + "/api/reset", method="POST")
    check("POST /api/reset 成功", status == 200 and isinstance(reset, dict) and reset.get("ok") is True)
    status, payload = http_json(base + "/api/run-all", method="POST")
    check("POST /api/run-all 启动 6 个场景",
          status == 200 and isinstance(payload, dict) and payload.get("started_count") == 6,
          f"status={status} payload={payload}")

    # 运行中重复触发同一场景应 409（选耗时最长的 p2p）。
    status, _headers, _body = http(base + "/api/run/p2p", method="POST")
    check("运行中重复触发返回 409", status == 409, f"status={status}")

    scenarios: dict[str, dict] = {}
    deadline = time.time() + 25.0
    while time.time() < deadline:
        status, payload = http_json(base + "/api/status")
        if status == 200 and isinstance(payload, dict):
            scenarios = {str(item.get("id")): item for item in payload.get("scenarios", [])}
            if scenarios and all(item.get("status") in ("done", "error") for item in scenarios.values()):
                break
        time.sleep(0.4)

    check("6 个场景全部结束", len(scenarios) == 6 and all(s.get("status") in ("done", "error") for s in scenarios.values()),
          f"statuses={ {k: v.get('status') for k, v in scenarios.items()} }")
    for key in ("rtp", "srtp", "jitter", "nack", "twcc", "p2p"):
        check(f"场景 {key} 状态为 done", scenarios.get(key, {}).get("status") == "done",
              f"status={scenarios.get(key, {}).get('status')} error={scenarios.get(key, {}).get('error')}")

    # --- 场景 1：RTP/RTCP ---------------------------------------------------
    rtp = scenarios.get("rtp", {})
    rtp_metrics = metric_map(rtp)
    rtp_series = series_map(rtp)
    check("RTP: 包数 >= 500", as_float(rtp_metrics.get("rtp_packets", "")) >= 500, rtp_metrics.get("rtp_packets"))
    check("RTP: 解析成功率 100%", rtp_metrics.get("parse_rate") == "100.0%", rtp_metrics.get("parse_rate"))
    check("RTP: RTCP 块数 >= 100", as_float(rtp_metrics.get("rtcp_blocks", "")) >= 100, rtp_metrics.get("rtcp_blocks"))
    check("RTP: REMB=850000", rtp_metrics.get("remb_bps") == "850000", rtp_metrics.get("remb_bps"))
    check("RTP: CSRC/扩展 18/18", rtp_metrics.get("ext_packets") == "18/18", rtp_metrics.get("ext_packets"))
    check("RTP: 两条曲线非空", len(rtp_series) == 2 and all(len(points) >= 10 for points in rtp_series.values()),
          {name: len(points) for name, points in rtp_series.items()})

    # --- 场景 2：SRTP -------------------------------------------------------
    srtp = scenarios.get("srtp", {})
    srtp_metrics = metric_map(srtp)
    srtp_series = series_map(srtp)
    check("SRTP: 往返 300/300", srtp_metrics.get("roundtrip") == "300/300", srtp_metrics.get("roundtrip"))
    check("SRTP: tag/密文篡改拒绝 >= 50", as_float(srtp_metrics.get("tag_rejected", "")) >= 50, srtp_metrics.get("tag_rejected"))
    check("SRTP: 截断拒绝 15", srtp_metrics.get("truncated") == "15", srtp_metrics.get("truncated"))
    check("SRTP: 重放拒绝 20/20", srtp_metrics.get("replay") == "20/20", srtp_metrics.get("replay"))
    check("SRTP: 乱序接受 10/10", srtp_metrics.get("reorder") == "10/10", srtp_metrics.get("reorder"))
    check("SRTP: SRTCP 往返 1", srtp_metrics.get("srtcp") == "1", srtp_metrics.get("srtcp"))
    check("SRTP: 曲线非空", len(srtp_series) >= 2 and all(len(points) >= 1 for points in srtp_series.values()),
          {name: len(points) for name, points in srtp_series.items()})

    # --- 场景 3：Jitter -----------------------------------------------------
    jitter = scenarios.get("jitter", {})
    jitter_metrics = metric_map(jitter)
    jitter_series = series_map(jitter)
    check("Jitter: 交付 >= 500", as_float(jitter_metrics.get("delivered", "")) >= 500, jitter_metrics.get("delivered"))
    check("Jitter: 有重排", as_float(jitter_metrics.get("reordered", "")) > 0, jitter_metrics.get("reordered"))
    check("Jitter: 无缓冲对照有乱序", as_float(jitter_metrics.get("direct", "")) > 0, jitter_metrics.get("direct"))
    check("Jitter: 抖动估计 > 0", as_float(jitter_metrics.get("jitter", "")) > 0, jitter_metrics.get("jitter"))
    check("Jitter: 三条曲线非空", len(jitter_series) == 3 and all(len(points) >= 10 for points in jitter_series.values()),
          {name: len(points) for name, points in jitter_series.items()})

    # --- 场景 4：NACK/RTX ---------------------------------------------------
    nack = scenarios.get("nack", {})
    nack_metrics = metric_map(nack)
    nack_series = series_map(nack)
    recovery = as_float(nack_metrics.get("recovery_rate", "").replace("%", ""))
    check("NACK: 恢复率 >= 80%", recovery >= 80.0, nack_metrics.get("recovery_rate"))
    check("NACK: RTX 发送 > 0", as_float(nack_metrics.get("rtx_sent", "")) > 0, nack_metrics.get("rtx_sent"))
    check("NACK: 内容不一致 = 0", nack_metrics.get("payload_mismatch") == "0", nack_metrics.get("payload_mismatch"))
    check("NACK: RTX 解析失败 = 0", nack_metrics.get("decode_fail") == "0", nack_metrics.get("decode_fail"))
    check("NACK: 曲线非空", len(nack_series) == 2 and all(len(points) >= 5 for points in nack_series.values()),
          {name: len(points) for name, points in nack_series.items()})

    # --- 场景 5：TWCC/GCC ---------------------------------------------------
    twcc = scenarios.get("twcc", {})
    twcc_metrics = metric_map(twcc)
    twcc_series = series_map(twcc)
    target_points = twcc_series.get("目标码率", [])
    check("TWCC: 反馈 > 0", as_float(twcc_metrics.get("feedbacks", "0/0").split("/")[0]) > 0,
          twcc_metrics.get("feedbacks"))
    check("TWCC: GCC 样本 > 0", as_float(twcc_metrics.get("samples", "")) > 0, twcc_metrics.get("samples"))
    check("TWCC: 目标码率曲线非空", len(target_points) >= 20, f"points={len(target_points)}")
    check("TWCC: 最终目标码率 > 0", as_float(twcc_metrics.get("target_last", "")) > 0,
          twcc_metrics.get("target_last"))
    check("TWCC: 有丢包（丢包率 > 0）",
          as_float(twcc_metrics.get("loss", "").replace("%", "")) > 0, twcc_metrics.get("loss"))
    check("TWCC: 三条曲线非空", len(twcc_series) == 3 and all(len(points) >= 10 for points in twcc_series.values()),
          {name: len(points) for name, points in twcc_series.items()})

    # --- 场景 6：P2P --------------------------------------------------------
    p2p = scenarios.get("p2p", {})
    p2p_metrics = metric_map(p2p)
    p2p_series = series_map(p2p)
    check("P2P: ICE RTT > 0", as_float(p2p_metrics.get("ice_rtt", "")) > 0, p2p_metrics.get("ice_rtt"))
    check("P2P: SRTP 认证失败 = 0", p2p_metrics.get("srtp") == "0", p2p_metrics.get("srtp"))
    check("P2P: RTP 解析失败 = 0", p2p_metrics.get("rtp_fail") == "0", p2p_metrics.get("rtp_fail"))
    check("P2P: checksum 一致 >= 1", as_float(p2p_metrics.get("checksum_ok", "")) >= 1, p2p_metrics.get("checksum_ok"))
    check("P2P: 完整帧 >= 1", as_float(p2p_metrics.get("complete", "")) >= 1, p2p_metrics.get("complete"))
    check("P2P: 三条曲线非空", len(p2p_series) == 3 and all(len(points) >= 1 for points in p2p_series.values()),
          {name: len(points) for name, points in p2p_series.items()})

    # --- 输入参数可调：改大丢包/抖动后，输出必须跟着变 ----------------------
    default_lost = as_float(jitter_metrics.get("network_lost", ""))
    status, started = http_json(
        base + "/api/run/jitter",
        method="POST",
        body={"loss_pct": 25, "late_pct": 20, "jitter_ms": 20},
    )
    check("参数化启动 jitter 返回 ok",
          status == 200 and isinstance(started, dict) and started.get("ok") is True,
          f"status={status} body={started}")
    tuned = {}
    deadline = time.time() + 15.0
    while time.time() < deadline:
        status, payload = http_json(base + "/api/scenario/jitter")
        scenario = payload.get("scenario", {}) if isinstance(payload, dict) else {}
        if scenario.get("status") in ("done", "error"):
            tuned = scenario
            break
        time.sleep(0.25)
    tuned_inputs = {str(item.get("key")): str(item.get("value"))
                    for item in tuned.get("inputs", [])}
    tuned_metrics = metric_map(tuned)
    tuned_lost = as_float(tuned_metrics.get("network_lost", ""))
    check("参数化 jitter 跑完且 done", tuned.get("status") == "done",
          f"status={tuned.get('status')} error={tuned.get('error')}")
    check("参数回显 25/20/20", tuned_inputs.get("loss_pct") == "25"
          and tuned_inputs.get("late_pct") == "20"
          and tuned_inputs.get("jitter_ms") == "20", str(tuned_inputs))
    check("改大丢包率后网络丢失数上升",
          tuned_lost > default_lost * 1.5 and tuned_lost > 80,
          f"default={default_lost} tuned={tuned_lost}")
    check("参数化后 jitter 曲线仍非空",
          len(series_map(tuned)) == 3
          and all(len(points) >= 10 for points in series_map(tuned).values()))

    # 越界参数必须被 clamp 到 ParamSpec 的 [min,max]，不能把场景打挂。
    status, started = http_json(base + "/api/run/srtp", method="POST",
                                body={"packets": 99999})
    check("越界参数启动成功（服务端 clamp）",
          status == 200 and isinstance(started, dict) and started.get("ok") is True)
    clamped = {}
    deadline = time.time() + 15.0
    while time.time() < deadline:
        status, payload = http_json(base + "/api/scenario/srtp")
        scenario = payload.get("scenario", {}) if isinstance(payload, dict) else {}
        if scenario.get("status") in ("done", "error"):
            clamped = scenario
            break
        time.sleep(0.25)
    clamped_inputs = {str(item.get("key")): str(item.get("value"))
                      for item in clamped.get("inputs", [])}
    check("越界 packets 被 clamp 到 800",
          clamped.get("status") == "done" and clamped_inputs.get("packets") == "800",
          f"status={clamped.get('status')} inputs={clamped_inputs}")

    # --- 导出与重置 ---------------------------------------------------------
    status, headers, export_body = http(base + "/api/export")
    check("/api/export 返回 JSON 附件",
          status == 200 and "attachment" in headers.get("Content-Disposition", "")
          and len(export_body) > 1000,
          f"status={status} bytes={len(export_body)}")
    status, payload = http_json(base + "/api/reset", method="POST")
    check("重置后返回 ok", status == 200 and isinstance(payload, dict) and payload.get("ok") is True)
    status, payload = http_json(base + "/api/status")
    idle = isinstance(payload, dict) and all(item.get("status") == "idle" for item in payload.get("scenarios", []))
    check("重置后 6 个场景均为 idle", idle)


if __name__ == "__main__":
    sys.exit(main())
