#!/usr/bin/env bash
# ThreadSanitizer 全库插桩：用 -fsanitize=thread 构建 runtime 共享库，
# 再编译并运行 channel + sync 的线程级测试（不启动 Scheduler / Fiber）。
#
# 为什么只跑线程级测试：
#   Fiber 使用自定义栈，切换栈时 TSAN 无法维护 shadow stack，会得到假阳性；
#   只有不启动 Scheduler 的普通 std::thread 测试才是可靠的 race 检测面。
#   因此 test_channel_concurrency / test_sync / test_locks（都启动 Scheduler）
#   不纳入本脚本。
#
# 覆盖矩阵（共享库全部插桩，测试只负责并发驱动）：
#   tsan_smoke           锁 / ConditionVariable / Channel / ParkingCondition / Timer
#   tsan_channel_stress  817 行 channel 高频混合压测
#                        （mpmc64 / mpmc8_64 / mpmc8_0 / mpmc1 / mpmc0 / rtt0 / mixed）
#   tsan_primitives      10 类并发结构压力（Mutex/RWMutex/RecursiveMutex/
#                        TimedMutex/SpinMutex/FutexMutex/CV/WaitGroup/PC/Channel）
#   tsan_pc_stress       ParkingCondition futex 丢唤醒专项压测
#   tsan_select_stress   Select 并发压测：arm -> 等待 -> disarm 与 Send/Close
#                        对端竞争（P1-② 回归；多通道 disarm 也覆盖）
#   tsan_channel_data_plane    test_channel_data_plane --thread-only：1P1C/4P3C/SPSC/close
#                        唤醒/随机 Try 等纯 std::thread 并发面
#   tsan_fiber_channel_try
#                        test_fiber_channel --try-only：只跑不启动 Scheduler 的
#                        Try 快路径/随机对拍（无自定义栈切换，无 TSan 假阳性）
#
# Fiber/Scheduler 的全量并发用例仍不纳入 TSan：Fiber 切换自定义栈时 shadow
# stack 不维护，任何跨 Fiber 交接都会产生假阳性；FiberChannel 的契约又是
# 「同一 worker 线程」，没有可供 TSan 观测的线程级竞争面。Fiber 路径由
# `go2cpp_fiber_channel_test` 在 ASan/UBSan 下覆盖（见 P1-② 的 ASan 构建）。
#
# CI 接入（门禁语义，失败即非零退出）：
#   - 本脚本在任一测试 exit != 0、构建失败或 grep 到 "WARNING: ThreadSanitizer"
#     时 `exit 1/2`；CI 步骤必须直接透传退出码（禁止 `|| true`）。
#   - 示例（GitHub Actions）：job `tsan` -> ubuntu-22.04 ->
#     `cmake -S . -B /tmp/tsan && tests/concurrency/run_tsan.sh`，
#     `TSAN_OUT_DIR`/`TSAN_REPORT` 指到 artifact 目录保留报告。
#   - 接入 scripts/ci.sh 时把本脚本作为独立阶段（夜间/预发布），保留
#     `$TSAN_REPORT` 产物；脚本自身可重复运行，增量构建插桩库。
#   - 只用于本地/CI 验证，不注册 ctest（避免默认 ctest 套件时间翻倍）。
#
# 用法：
#   tests/concurrency/run_tsan.sh
# 环境变量：
#   TSAN_BUILD_DIR    插桩构建目录（默认 /tmp/go2cpp-tsan-build-off）
#   TSAN_OUT_DIR      输出目录（默认 /tmp/go2cpp_tsan）
#   TSAN_REPORT       报告路径（默认 /tmp/tsan_report.txt）
#   TSAN_CHANNEL_MSGS channel 压测每场景消息数（默认 20000）
#   TSAN_DEBUG_DUMP   OFF=生产配置（默认，门禁配置）/ ON=dump 插桩配置
#   CXX / JOBS        编译器与并行度
#
# 两种插桩配置（库与测试必须一致，否则 GO2CPP_DEBUG_RESOURCES 的 ABI 不同）：
#   TSAN_DEBUG_DUMP=OFF：接近生产配置，不编译资源事件调试读（**默认**）；
#   TSAN_DEBUG_DUMP=ON ：含 dump/回放插桩，会暴露 sync 调试读竞态。
#     2026-11-26 实测共 6 处：ConditionVariable::Wait（sync.cpp:2704）与
#     WaitGroup::Wait（:3240）的 DEBUG 事件锁外读非原子 `m_waiters.size()`。
#     **已修（core-v2）**：两处改用原子镜像（m_waiter_count / m_ctr.waiter_count），
#     ON 配置复测 `race warnings total: 0` / `status: CLEAN`（/tmp/tsan_on_after2.txt），
#     门禁默认仍用 OFF（更快；ON 用于 dump 插桩专项）。
#     需要 ON 配置时请显式指定并换构建目录：
#   TSAN_BUILD_DIR=/tmp/go2cpp-tsan-build-on TSAN_DEBUG_DUMP=ON \
#   TSAN_OUT_DIR=/tmp/go2cpp_tsan_on tests/concurrency/run_tsan.sh
set -uo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD=${TSAN_BUILD_DIR:-/tmp/go2cpp-tsan-build-off}
OUT=${TSAN_OUT_DIR:-/tmp/go2cpp_tsan}
REPORT=${TSAN_REPORT:-/tmp/tsan_report.txt}
CXX=${CXX:-g++}
JOBS=${JOBS:-$(nproc)}
CHANNEL_MSGS=${TSAN_CHANNEL_MSGS:-20000}
DUMP_MODE=${TSAN_DEBUG_DUMP:-OFF}
if [[ "${DUMP_MODE}" == "OFF" ]]; then
    DUMP_VALUE=0
else
    DUMP_MODE=ON
    DUMP_VALUE=1
fi
mkdir -p "$OUT"

if [[ ! -f "$BUILD/CMakeCache.txt" ]]; then
    echo "[tsan] configuring $BUILD"
    cmake -S "$ROOT" -B "$BUILD" \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DGO2CPP_BUILD_TESTS=OFF \
        -DGO2CPP_BUILD_EXAMPLES=OFF \
        -DGO2CPP_ENABLE_TSAN=ON \
        -DGO2CPP_DEBUG_DUMP=${DUMP_MODE} || { echo "[tsan] configure FAILED"; exit 2; }
fi

CACHED_DUMP=$(grep -m1 '^GO2CPP_DEBUG_DUMP:BOOL=' "$BUILD/CMakeCache.txt" 2>/dev/null | cut -d= -f2)
if [[ -n "${CACHED_DUMP}" && "${CACHED_DUMP}" != "${DUMP_MODE}" ]]; then
    echo "[tsan] 配置不一致：$BUILD 的 GO2CPP_DEBUG_DUMP=${CACHED_DUMP}，" \
        "但 TSAN_DEBUG_DUMP=${DUMP_MODE}；请换构建目录或删掉该目录" >&2
    exit 2
fi

# 每次都做增量构建：插桩库与源码同步，避免复用旧的 .so。
# 只构建本脚本链接的插桩库（显式 target 列表），不要 `cmake --build` 全量：
# 全量 all 会连带构建其他模块的测试 target，任何无关模块的编译失败都会让
# race 门禁误报为失败（2026-11-26 实测：distributed 测试源与头文件不同步
# 导致 TSan 全量构建中断）。
echo "[tsan] building instrumented runtime libs in $BUILD"
LIB_TARGETS=(
    go2cpp_control_flow go2cpp_channel go2cpp_future go2cpp_network
    go2cpp_math go2cpp_rand go2cpp_path go2cpp_container go2cpp_compress
    go2cpp_encoding go2cpp_metrics go2cpp_debug go2cpp_sync
    go2cpp_debug_event go2cpp_io go2cpp_context go2cpp_error
    go2cpp_config go2cpp_scheduler go2cpp_fiber go2cpp_log go2cpp_hash
)
cmake --build "$BUILD" --target "${LIB_TARGETS[@]}" -j"$JOBS" ||
    { echo "[tsan] build FAILED"; exit 2; }

LIBS=(
    -lgo2cpp_control_flow -lgo2cpp_channel -lgo2cpp_future
    -lgo2cpp_network -lgo2cpp_math -lgo2cpp_rand -lgo2cpp_path
    -lgo2cpp_container -lgo2cpp_compress -lgo2cpp_encoding
    -lgo2cpp_metrics -lgo2cpp_debug -lgo2cpp_sync -lgo2cpp_debug_event
    ${HOOK_LIB:+-lgo2cpp_hook} -lgo2cpp_io -lgo2cpp_context -lgo2cpp_error
    -lgo2cpp_config -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_log
    -lgo2cpp_hash -lz -ldl -lm
)

build_test() { # <name> <source>
    local name="$1"
    local source="$2"
    echo "[tsan] compiling $name <- $source"
    "$CXX" -std=c++20 -O1 -g -fsanitize=thread -fno-omit-frame-pointer \
        -DGO2CPP_DEBUG_DUMP=${DUMP_VALUE} \
        -I"$ROOT/include" -I"$ROOT/tests" -pthread \
        "$ROOT/$source" \
        -o "$OUT/$name" \
        -Wl,--no-as-needed -Wl,-rpath,"$BUILD" -L"$BUILD" \
        "${LIBS[@]}"
}

build_test tsan_smoke tests/concurrency/test_tsan_smoke.cpp ||
    { echo "[tsan] tsan_smoke build FAILED"; exit 2; }
build_test tsan_channel_stress \
    tests/concurrency/test_channel_thread_stress.cpp ||
    { echo "[tsan] tsan_channel_stress build FAILED"; exit 2; }
build_test tsan_primitives tests/concurrency/test_primitives_stress.cpp ||
    { echo "[tsan] tsan_primitives build FAILED"; exit 2; }
build_test tsan_pc_stress tests/concurrency/test_parking_condition_stress.cpp ||
    { echo "[tsan] tsan_pc_stress build FAILED"; exit 2; }
build_test tsan_select_stress tests/concurrency/test_select_thread_stress.cpp ||
    { echo "[tsan] tsan_select_stress build FAILED"; exit 2; }
build_test tsan_channel_data_plane tests/concurrency/test_channel_data_plane.cpp ||
    { echo "[tsan] tsan_channel_data_plane build FAILED"; exit 2; }
build_test tsan_fiber_channel_try tests/concurrency/test_fiber_channel.cpp ||
    { echo "[tsan] tsan_fiber_channel_try build FAILED"; exit 2; }

HAVE_SETARCH=0
if command -v setarch >/dev/null 2>&1; then
    HAVE_SETARCH=1
    echo "[tsan] 用 setarch -R 关闭 ASLR（规避 WSL 下 TSAN 的 unexpected memory mapping）"
fi

NAMES=()
STATUSES=()
RACES=()
LOGS=()

run_test() { # <name> [test args...]
    local name="$1"
    shift
    local log="$OUT/$name.log"
    local files
    rm -f "$OUT/$name".tsan.*
    local cmd=("$OUT/$name" "$@")
    if [[ $HAVE_SETARCH -eq 1 ]]; then
        cmd=(setarch "$(uname -m)" -R "${cmd[@]}")
    fi
    echo "[tsan] running $name $*"
    env "TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1:log_path=$OUT/$name.tsan" \
        "${cmd[@]}" >"$log" 2>&1
    local status=$?
    local races=0
    files=$(ls "$OUT/$name".tsan.* 2>/dev/null || true)
    if [[ -n "$files" ]]; then
        races=$(grep -h "WARNING: ThreadSanitizer" $files 2>/dev/null | wc -l | tr -d ' ')
    fi
    NAMES+=("$name")
    STATUSES+=("$status")
    RACES+=("$races")
    LOGS+=("$log")
    echo "[tsan] $name exit=$status races=$races"
}

run_test tsan_smoke
run_test tsan_channel_stress --rounds=1 --msgs="$CHANNEL_MSGS" \
    --scenario=all --hang-sec=120 --no-gdb
run_test tsan_primitives
run_test tsan_pc_stress
run_test tsan_select_stress
run_test tsan_channel_data_plane --thread-only
run_test tsan_fiber_channel_try --try-only

FAILED=0
TOTAL_RACES=0
for i in "${!NAMES[@]}"; do
    if [[ "${STATUSES[$i]}" -ne 0 || "${RACES[$i]}" -ne 0 ]]; then
        FAILED=1
    fi
    TOTAL_RACES=$((TOTAL_RACES + RACES[i]))
done

{
    echo "=== Go2Cpp TSAN report（全库插桩 + channel/select/channel-data-plane 线程级测试）==="
    echo "build: $BUILD"
    echo "插桩配置: GO2CPP_DEBUG_DUMP=$DUMP_MODE"
    echo "channel 压测规模: rounds=1 msgs=$CHANNEL_MSGS scenario=all"
    echo
    printf '%-22s %-8s %-8s %s\n' "test" "exit" "races" "log"
    for i in "${!NAMES[@]}"; do
        printf '%-22s %-8s %-8s %s\n' \
            "${NAMES[$i]}" "${STATUSES[$i]}" "${RACES[$i]}" "${LOGS[$i]}"
    done
    echo
    echo "race warnings total: $TOTAL_RACES"
    for i in "${!NAMES[@]}"; do
        if [[ "${RACES[$i]}" -gt 0 ]]; then
            echo
            echo "--- first race in ${NAMES[$i]} ---"
            grep -h -A 12 "WARNING: ThreadSanitizer" \
                "$OUT/${NAMES[$i]}".tsan.* 2>/dev/null | head -40
        fi
        if [[ "${STATUSES[$i]}" -ne 0 ]]; then
            echo
            echo "--- ${NAMES[$i]} stdout tail (exit ${STATUSES[$i]}) ---"
            tail -20 "${LOGS[$i]}" 2>/dev/null || true
        fi
    done
    echo
    echo "status: $([[ $FAILED -eq 0 ]] && echo CLEAN || echo RACES_OR_ERRORS)"
} | tee "$REPORT"

if [[ $FAILED -ne 0 ]]; then
    exit 1
fi
echo "[tsan] CLEAN (no data races reported)"
exit 0
