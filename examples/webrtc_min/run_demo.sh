#!/usr/bin/env bash
# WebRTC 最小 demo 双进程复跑脚本（默认 PCM；--video= 切真实视频编解码）。
#
# 用法：bash examples/webrtc_min/run_demo.sh <build-dir> [port] [frames] [drop] [psk]
#       bash examples/webrtc_min/run_demo.sh <build-dir> [port] [frames] [--video=<codec>]
#   例：bash examples/webrtc_min/run_demo.sh .build-ve 28521 50                 # PCM 50 帧
#       bash examples/webrtc_min/run_demo.sh .build-ve 28521 50 --video=mjpeg   # 真实 MJPEG
#       bash examples/webrtc_min/run_demo.sh .build-ve 28521 50 --video=h264    # 真实 H.264
#       bash examples/webrtc_min/run_demo.sh .build-ve 28521 10 2               # 丢包 → NACK
#       bash examples/webrtc_min/run_demo.sh .build-ve 28521 10 -1 bad          # 变异：错误 PSK（红）
#
# 参数：drop/psk 仍支持旧的位置写法；--video=/--drop=/--psk= 是新的显式写法。
# 退出码：0 = 两端都 PASS；非 0 表示至少一端失败（日志已打印）。
set -uo pipefail

BUILD_DIR="${1:-.build-webrtc}"
PORT="${2:-28491}"
FRAMES="${3:-50}"
if [ "$#" -ge 3 ]; then shift 3; else shift "$#"; fi

VIDEO=""
DROP_OPT=""
PSK_OPT=""
POS=()
for arg in "$@"; do
    case "$arg" in
        --video=*) VIDEO="${arg#--video=}" ;;
        --drop=*) DROP_OPT="${arg#--drop=}" ;;
        --psk=*) PSK_OPT="${arg#--psk=}" ;;
        *) POS+=("$arg") ;;
    esac
done
DROP="${POS[0]:--1}"
PSK="${POS[1]:-}"
if [ -n "$DROP_OPT" ]; then DROP="$DROP_OPT"; fi
if [ -n "$PSK_OPT" ]; then PSK="$PSK_OPT"; fi

OFF_LOG="/tmp/webrtc_off_$$.log"
ANS_LOG="/tmp/webrtc_ans_$$.log"

cd "$BUILD_DIR" || exit 2

ANS_PSK_ARGS=()
if [ -n "$PSK" ]; then
    ANS_PSK_ARGS=(--psk="$PSK")
fi
VIDEO_ARGS=()
if [ -n "$VIDEO" ]; then
    VIDEO_ARGS=(--video="$VIDEO")
fi

./webrtc_min_demo --role=answerer --port="$PORT" --frames="$FRAMES" "${ANS_PSK_ARGS[@]}" \
    "${VIDEO_ARGS[@]}" >"$ANS_LOG" 2>&1 &
ANS_PID=$!
sleep 0.5
./webrtc_min_demo --role=offerer --port="$PORT" --frames="$FRAMES" --drop="$DROP" \
    "${VIDEO_ARGS[@]}" >"$OFF_LOG" 2>&1
OFF=$?
wait "$ANS_PID"
AN=$?

echo "offerer_exit=$OFF answerer_exit=$AN port=$PORT frames=$FRAMES drop=$DROP psk=${PSK:-default} video=${VIDEO:-none}"
echo "--- offerer ---"
cat "$OFF_LOG"
echo "--- answerer ---"
cat "$ANS_LOG"
rm -f "$OFF_LOG" "$ANS_LOG"

[ "$OFF" -eq 0 ] && [ "$AN" -eq 0 ]
