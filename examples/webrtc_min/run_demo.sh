#!/usr/bin/env bash
# WebRTC 最小 demo 双进程复跑脚本。
#
# 用法：bash examples/webrtc_min/run_demo.sh <build-dir> [port] [frames] [drop] [psk]
#   例：bash examples/webrtc_min/run_demo.sh .build-webrtc 28491 50
#       bash examples/webrtc_min/run_demo.sh .build-webrtc 28491 10 2      # 模拟丢包 → NACK
#       bash examples/webrtc_min/run_demo.sh .build-webrtc 28491 10 -1 bad # 变异：错误 PSK → DTLS 握手失败（红）
#
# 退出码：0 = 两端都 PASS；非 0 表示至少一端失败（日志已打印）。
set -uo pipefail

BUILD_DIR="${1:-.build-webrtc}"
PORT="${2:-28491}"
FRAMES="${3:-50}"
DROP="${4:--1}"
PSK="${5:-}"
OFF_LOG="/tmp/webrtc_off_$$.log"
ANS_LOG="/tmp/webrtc_ans_$$.log"

cd "$BUILD_DIR" || exit 2

ANS_PSK_ARGS=()
if [ -n "$PSK" ]; then
    ANS_PSK_ARGS=(--psk="$PSK")
fi

./webrtc_min_demo --role=answerer --port="$PORT" --frames="$FRAMES" "${ANS_PSK_ARGS[@]}" \
    >"$ANS_LOG" 2>&1 &
ANS_PID=$!
sleep 0.5
./webrtc_min_demo --role=offerer --port="$PORT" --frames="$FRAMES" --drop="$DROP" >"$OFF_LOG" 2>&1
OFF=$?
wait "$ANS_PID"
AN=$?

echo "offerer_exit=$OFF answerer_exit=$AN port=$PORT frames=$FRAMES drop=$DROP psk=${PSK:-default}"
echo "--- offerer ---"
cat "$OFF_LOG"
echo "--- answerer ---"
cat "$ANS_LOG"
rm -f "$OFF_LOG" "$ANS_LOG"

[ "$OFF" -eq 0 ] && [ "$AN" -eq 0 ]
