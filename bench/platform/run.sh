#!/usr/bin/env bash
# platform 基准复跑脚本（2026-11-29，阶段⑤）。
#
# 用法（真树根目录）：
#   bench/platform/run.sh
# 输出：L1/L2 socket 1e6、L3 固定种子 10 万、L4 文件 3 场景、L5 混合，
#       以及三个包装层探针的 objdump 指令数。
#
# 说明：
# - 独立编译，不依赖共享 CMake（本任务不可改 cmake/*.cmake）；
# - 绑核到 CPU0（若 taskset 可用），减少调度抖动；报告须同时记录 /proc/loadavg；
# - 构建目录固定 .build-plat9（任务约定的独立目录）。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD="${ROOT}/.build-plat9/bench_platform"
CXX="${CXX:-g++}"

echo "[run] root=${ROOT}"
echo "[run] loadavg=$(cat /proc/loadavg)"
"${CXX}" -O2 -std=c++17 -DNDEBUG -I"${ROOT}/include" \
    "${ROOT}/bench/platform/bench_platform.cpp" \
    "${ROOT}/src/platform/last_error.cpp" \
    "${ROOT}/src/platform/steady_clock.cpp" \
    "${ROOT}/src/platform/wake_event.cpp" \
    "${ROOT}/src/platform/atomic_file.cpp" \
    "${ROOT}/src/platform/socket_option.cpp" \
    -lpthread -o "${BUILD}"

if command -v taskset >/dev/null 2>&1; then
    taskset -c 0 "${BUILD}"
else
    "${BUILD}"
fi

echo "[run] objdump probe instruction counts:"
for fn in Go2cppProbeCreateSocket Go2cppProbeSetNonBlocking Go2cppProbeClose; do
    n=$(objdump -d --disassemble="${fn}" "${BUILD}" | grep -cE "^ +[0-9a-f]+:")
    echo "[run]   ${fn}=${n}"
done
