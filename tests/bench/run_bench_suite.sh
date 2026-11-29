#!/usr/bin/env bash
# =============================================================================
# run_bench_suite.sh — 统一基准复跑套件（P0：绑核 + flock 防并发 + loadavg 门禁）
#
# 背景：docs/reports/t3/bench-methodology.md §⑥ P0-2。
#   - 工业标准要求 taskset 绑核、5 轮、median/CV/p50/p99、记录环境（§③/§④）；
#   - 本项目旧脚本只有 run_concurrency_baseline.sh 有 LOAD_MAX 门禁，
#     JSON/fast_channel/math 无统一入口，且 05-PERF 的 CV 50–90% 项不可用。
#
# 本脚本做四件事：
#   1. 用 flock 保证同一时刻只有一个 bench 套件在跑（防并发构建/测试互扰）；
#   2. 用 taskset -c $CPU 绑定单核（fast_channel 的 1P1C 由 bench 自身逻辑决定，
#      外部绑单核会把两个线程串行化，故该 bench 用 CPU_PAIR 绑两个逻辑核）；
#   3. 1min loadavg > nproc*20% 时先等待，仍超限则退出（LOAD_GATE=warn 可降级）；
#   4. 每个 bench 跑 5 个进程轮，汇总 median/CV/p50/p99 到 summary.json + summary.md。
#
# 用法：
#   tests/bench/run_bench_suite.sh                 # 跑 json/math/relay/fast_channel
#   tests/bench/run_bench_suite.sh --build         # 先编译 json/math 两个自研 bench
#   CPU=3 CPU_PAIR=2,3 ROUNDS=5 tests/bench/run_bench_suite.sh
#   BENCHES="json math" ...                        # 只跑子集
#
# 环境变量：
#   CPU=3                 单线程 bench 的绑核（默认 3）
#   CPU_PAIR=2,3          fast_channel 1P1C 用的两个逻辑核（SMT 兄弟优先）
#   ROUNDS=5              进程级轮数
#   WARMUP_ROUNDS=1       每个 bench 先跑的不计时预热进程轮数
#   LOAD_LIMIT            loadavg 上限，默认 nproc*0.2
#   LOAD_GATE=strict|warn 超限时退出还是仅警告（默认 strict）
#   BENCHES="json math relay fast"  选择要跑的 bench
#   JSON_ARGS=--medium    JSON bench 参数
#   FAST_ARGS="200000 1"  FastChannel 参数（reps=1：每进程一个样本）
#   SIMDJSON_PREFIX=/usr  --build 时 simdjson 安装前缀
#   JSON_LIB_DIR=$ROOT/.build-t3-json  libgo2cpp_json 所在目录
#   OUT_DIR=...           结果目录（默认 tests/bench/results/bench-suite-<UTC>）
#
# 退出码：0 全部有效；2 已有套件在跑；3 loadavg 超限；4 绑核不可用；
#         5 某个 bench 进程失败；6 缺少二进制/依赖。
# =============================================================================
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
CPU=${CPU:-3}
CPU_PAIR=${CPU_PAIR:-2,3}
ROUNDS=${ROUNDS:-5}
WARMUP_ROUNDS=${WARMUP_ROUNDS:-1}
BENCHES=${BENCHES:-"json math relay fast"}
JSON_ARGS=${JSON_ARGS:---medium}
FAST_ARGS=${FAST_ARGS:-"200000 1"}
SIMDJSON_PREFIX=${SIMDJSON_PREFIX:-/usr}
JSON_LIB_DIR=${JSON_LIB_DIR:-"$ROOT/.build-t3-json"}
BUILD=0

usage() { sed -n '2,40p' "${BASH_SOURCE[0]}"; }

while (($# > 0)); do
    case "$1" in
        --build) BUILD=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "unknown argument: $1" >&2; usage >&2; exit 64 ;;
    esac
    shift
done

NPROC=$(nproc)
LOAD_LIMIT=${LOAD_LIMIT:-$(awk -v n="$NPROC" 'BEGIN { printf "%.2f", n * 0.2 }')}
LOAD_GATE=${LOAD_GATE:-strict}
STAMP=$(date -u +%Y%m%dT%H%M%SZ)
OUT_DIR=${OUT_DIR:-"$ROOT/tests/bench/results/bench-suite-$STAMP"}
RAW_DIR="$OUT_DIR/raw"
LOAD_TSV="$OUT_DIR/rounds.tsv"
mkdir -p "$RAW_DIR"

log() { printf '[suite] %s\n' "$*"; }

# --- 0. 环境固化 -------------------------------------------------------------
{
    echo "timestamp_utc=$STAMP"
    echo "host=$(hostname)"
    echo "kernel=$(uname -srm)"
    echo "nproc=$NPROC"
    echo "cpu_model=$(awk -F': ' '/model name/ { print $2; exit }' /proc/cpuinfo)"
    echo "loadavg_start=$(cat /proc/loadavg)"
    echo "cpu_pin=$CPU"
    echo "cpu_pair=$CPU_PAIR"
    echo "rounds=$ROUNDS"
    echo "warmup_rounds=$WARMUP_ROUNDS"
    echo "load_limit=$LOAD_LIMIT"
    echo "load_gate=$LOAD_GATE"
    echo "gcc=$(g++ --version 2>/dev/null | head -1)"
    echo "python=$(python3 --version 2>&1)"
} | tee "$OUT_DIR/environment.txt"

# --- 1. flock：同机只允许一个 bench 套件 ------------------------------------
LOCK_FILE="${TMPDIR:-/tmp}/go2cpp-bench-suite.lock"
exec 9>"$LOCK_FILE"
if ! flock -n 9; then
    log "another bench suite is running (lock: $LOCK_FILE); refuse to start"
    exit 2
fi

# --- 2. 绑核可用性 -----------------------------------------------------------
if ! taskset -c "$CPU" true 2>/dev/null; then
    log "taskset -c $CPU unavailable (cpuset restriction?)"
    exit 4
fi
if ! taskset -c "$CPU_PAIR" true 2>/dev/null; then
    log "taskset -c $CPU_PAIR unavailable for fast_channel"
    exit 4
fi
log "cpu=$CPU pair=$CPU_PAIR nproc=$NPROC load_limit=$LOAD_LIMIT rounds=$ROUNDS"

# --- 3. loadavg 门禁 ---------------------------------------------------------
read_load() { awk '{ print $1 }' /proc/loadavg; }

load_over() {
    local load
    load=$(read_load)
    awk -v l="$load" -v m="$LOAD_LIMIT" 'BEGIN { exit !(l > m) }'
}

wait_for_low_load() {
    local waited=0
    while load_over; do
        if ((waited >= 60)); then
            return 1
        fi
        log "loadavg $(read_load) > $LOAD_LIMIT, waiting 2s ($waited/60)"
        sleep 2
        waited=$((waited + 2))
    done
    return 0
}

if ! wait_for_low_load; then
    if [[ "$LOAD_GATE" == "strict" ]]; then
        log "loadavg still above limit; abort (set LOAD_GATE=warn to override)"
        exit 3
    fi
    log "WARNING: loadavg above limit, continuing because LOAD_GATE=warn"
fi

# --- 4. 二进制与可选构建 -----------------------------------------------------
JSON_BIN=${JSON_BIN:-"$ROOT/.build-p0-bench/bench_json_vs_simdjson"}
MATH_BIN=${MATH_BIN:-"$ROOT/.build-p0-bench/bench_math"}
RELAY_BIN=${RELAY_BIN:-"$ROOT/.build-t4-relay/go2cpp_relay_bench"}
FAST_BIN=${FAST_BIN:-"$ROOT/.build-p204/go2cpp_channel_data_plane_bench"}

build_benches() {
    local cxx=${CXX:-g++}
    local simd_inc="$SIMDJSON_PREFIX/include"
    local simd_lib="$SIMDJSON_PREFIX/lib/x86_64-linux-gnu"
    [[ -d "$simd_lib" ]] || simd_lib="$SIMDJSON_PREFIX/lib"
    mkdir -p "$ROOT/.build-p0-bench"
    log "building bench_math (cxx=$cxx)"
    "$cxx" -std=c++17 -O3 -DNDEBUG -I"$ROOT/include" \
        "$ROOT/tests/bench/bench_math.cpp" -o "$MATH_BIN"
    if [[ -f "$simd_inc/simdjson.h" ]]; then
        log "building bench_json_vs_simdjson (simdjson=$SIMDJSON_PREFIX)"
        "$cxx" -std=c++17 -O2 -DNDEBUG -I"$ROOT/include" -I"$simd_inc" \
            "$ROOT/tests/bench/bench_json_vs_simdjson.cpp" -o "$JSON_BIN" \
            -L"$JSON_LIB_DIR" -lgo2cpp_json -Wl,-rpath,"$JSON_LIB_DIR" \
            -L"$simd_lib" -lsimdjson -Wl,-rpath,"$simd_lib" -pthread
    else
        log "WARNING: simdjson.h not found under $simd_inc; skipping json build"
    fi
}

if ((BUILD == 1)); then
    build_benches
fi

missing=0
for spec in "json:$JSON_BIN" "math:$MATH_BIN" "relay:$RELAY_BIN" "fast:$FAST_BIN"; do
    name=${spec%%:*}
    bin=${spec#*:}
    if [[ " $BENCHES " == *" $name "* ]] && [[ ! -x "$bin" ]]; then
        log "missing binary for $name: $bin"
        missing=1
    fi
done
if ((missing == 1)); then
    log "run with --build or set *_BIN environment variables"
    exit 6
fi

# --- 5. 逐 bench × 逐轮 -------------------------------------------------------
: >"$LOAD_TSV"
failures=0

run_one() {
    local bench=$1 bin=$2 args=$3 cpus=$4 label=$5 record=${6:-1}
    local raw="$RAW_DIR/${bench}_${label}.txt"
    local load_before load_after valid=1 rc=0
    load_before=$(read_load)
    # shellcheck disable=SC2086  # args 需要按空格拆分（如 "--medium" / "200000 1"）
    taskset -c "$cpus" "$bin" $args >"$raw" 2>&1 || rc=$?
    load_after=$(read_load)
    if ((rc != 0)); then
        valid=0
        failures=$((failures + 1))
    fi
    if awk -v l="$load_after" -v m="$LOAD_LIMIT" 'BEGIN { exit !(l > m) }'; then
        valid=0
    fi
    if ((record == 1)); then
        printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$bench" "$label" "$load_before" \
            "$load_after" "$valid" "$rc" >>"$LOAD_TSV"
    fi
    log "$bench $label rc=$rc load=$load_before->$load_after valid=$valid"
}

for bench in $BENCHES; do
    case "$bench" in
        json)  bin=$JSON_BIN; args=$JSON_ARGS; cpus=$CPU ;;
        math)  bin=$MATH_BIN; args=""; cpus=$CPU ;;
        relay) bin=$RELAY_BIN; args=""; cpus=$CPU ;;
        fast)  bin=$FAST_BIN; args=$FAST_ARGS; cpus=$CPU_PAIR ;;
        *) log "unknown bench: $bench"; exit 64 ;;
    esac
    log "=== $bench ($bin $args) on cpus $cpus ==="
    for ((w = 1; w <= WARMUP_ROUNDS; ++w)); do
        log "warmup $bench ($w/$WARMUP_ROUNDS，不计入统计)"
        run_one "$bench" "$bin" "$args" "$cpus" "warmup$w" 0
        sleep 0.3
    done
    for ((r = 1; r <= ROUNDS; ++r)); do
        if load_over; then
            log "loadavg $(read_load) > $LOAD_LIMIT before $bench round $r; waiting"
            wait_for_low_load || true
        fi
        run_one "$bench" "$bin" "$args" "$cpus" "r$r"
        sleep 0.3
    done
done

# --- 6. 汇总 ----------------------------------------------------------------
export SUITE_OUT="$OUT_DIR" SUITE_ROUNDS="$ROUNDS"
python3 - "$OUT_DIR" <<'PY'
import glob
import json
import os
import re
import statistics
import sys

out_dir = sys.argv[1]
raw_dir = os.path.join(out_dir, "raw")
rounds = int(os.environ.get("SUITE_ROUNDS", "5"))

# 每轮的 loadavg/有效性（shell 写入 rounds.tsv）
valid_by_bench = {}
with open(os.path.join(out_dir, "rounds.tsv"), encoding="utf-8") as handle:
    for line in handle:
        parts = line.rstrip("\n").split("\t")
        if len(parts) != 6:
            continue
        bench, _round, _lb, _la, valid, _rc = parts
        valid_by_bench.setdefault(bench, []).append(int(valid) == 1 and int(_rc) == 0)

def add(metrics, bench, metric, unit, values):
    if not values:
        return
    ordered = sorted(values)
    n = len(ordered)
    median = statistics.median(ordered)
    mean = statistics.fmean(ordered)
    pstdev = statistics.pstdev(ordered) if n > 1 else 0.0
    cv = (pstdev / mean * 100.0) if mean > 0 else 0.0
    # 最近秩 p99：ceil(0.99*n)，用整数运算避免浮点误差
    rank = max(1, min(n, (99 * n + 99) // 100))
    p99 = ordered[rank - 1]
    valid = valid_by_bench.get(bench)
    metrics.append({
        "bench": bench,
        "metric": metric,
        "unit": unit,
        "n": n,
        "median": round(median, 4),
        "mean": round(mean, 4),
        "cv_pct": round(cv, 2),
        "p50": round(median, 4),
        "p99": round(p99, 4),
        "min": round(ordered[0], 4),
        "max": round(ordered[-1], 4),
        "valid": all(valid) if valid else True,
    })

def read_rounds(bench):
    paths = sorted(glob.glob(os.path.join(raw_dir, f"{bench}_r*.txt")))
    return [open(path, encoding="utf-8", errors="replace").read() for path in paths]

metrics = []

# json：5 进程 × 每进程 5 轮 = 25 个 ns/op 样本
json_texts = read_rounds("json")
for name in ("go2cpp", "simdjson"):
    values = []
    for text in json_texts:
        values += [float(x) for x in re.findall(rf"^{name} round=\d+ ns=([0-9.]+)", text, re.M)]
    add(metrics, "json", f"{name}_ns_per_op", "ns/op", values)
if json_texts:
    ours = [float(x) for text in json_texts for x in re.findall(r"^go2cpp round=\d+ ns=([0-9.]+)", text, re.M)]
    ref = [float(x) for text in json_texts for x in re.findall(r"^simdjson round=\d+ ns=([0-9.]+)", text, re.M)]
    if ours and ref:
        add(metrics, "json", "ratio_ours_over_ref", "x", [statistics.median(ours) / statistics.median(ref)])

# math：bench_math 每 case 5 轮 × 5 进程
for case in ("sqrt", "exp", "log"):
    values = []
    for text in read_rounds("math"):
        values += [float(x) for x in re.findall(rf"^\[bench_math\] round=\d+ case={case} ns=([0-9.]+)", text, re.M)]
    add(metrics, "math", f"{case}_ns_per_op", "ns/op", values)
    add(metrics, "math", f"{case}_mops", "Mops/s", [1000.0 / v for v in values if v > 0])

# relay：每进程 1 个样本（Renew / lease P50 / hub 单线程）
renew, lease_p50, hub_single = [], [], []
for text in read_rounds("relay"):
    renew += [float(x) for x in re.findall(r"Renew 热路径: \d+ 次, ([0-9.]+) ns/次", text)]
    lease_p50 += [float(x) for x in re.findall(r"租约触发迟到: P50=([0-9.]+)", text)]
    hub_single += [float(x) for x in re.findall(r"单线程 Register\+Lookup\+Unregister: \d+ 次迭代, ([0-9.]+) ns", text)]
add(metrics, "relay", "lease_renew_ns_per_op", "ns/op", renew)
add(metrics, "relay", "lease_lateness_p50_ms", "ms", lease_p50)
add(metrics, "relay", "hub_single_ns_per_iter", "ns/iter", hub_single)

# fast_channel：每进程 reps=1，因此 median 即该进程样本；5 进程 = 5 样本
fast_values = {}
for text in read_rounds("fast"):
    for match in re.finditer(r"^\s+(\S+)\s+median\s+([0-9.]+)\s+min\s+([0-9.]+)\s+ns/op", text, re.M):
        fast_values.setdefault(match.group(1), []).append(float(match.group(2)))
for label, values in sorted(fast_values.items()):
    add(metrics, "fast_channel", f"{label}_ns_per_msg", "ns/msg", values)

environment = {}
with open(os.path.join(out_dir, "environment.txt"), encoding="utf-8") as handle:
    for line in handle:
        if "=" in line:
            key, value = line.rstrip("\n").split("=", 1)
            environment[key] = value

summary = {
    "generated_at": environment.get("timestamp_utc", ""),
    "environment": environment,
    "config": {"rounds": rounds},
    "metrics": metrics,
}
with open(os.path.join(out_dir, "summary.json"), "w", encoding="utf-8") as handle:
    json.dump(summary, handle, ensure_ascii=False, indent=2)

lines = [
    "# bench suite summary",
    "",
    f"- 时间(UTC)：{environment.get('timestamp_utc', '')}",
    f"- 主机/内核：{environment.get('host', '')} / {environment.get('kernel', '')}",
    f"- CPU：{environment.get('cpu_model', '')}（nproc={environment.get('nproc', '')}）",
    f"- 绑核：CPU={environment.get('cpu_pin', '')}，CPU_PAIR={environment.get('cpu_pair', '')}",
    f"- 轮数：{rounds}（进程级，另有 {environment.get('warmup_rounds', '')} 轮预热不计入）",
    f"- loadavg 门禁：{environment.get('load_limit', '')}",
    f"- 起始 loadavg：{environment.get('loadavg_start', '')}",
    f"- 编译器：{environment.get('gcc', '')}",
    "",
    "| bench | metric | unit | n | median | CV% | p50 | p99 | valid |",
    "|---|---|---|---:|---:|---:|---:|---:|---|",
]
for item in metrics:
    lines.append(
        "| {bench} | {metric} | {unit} | {n} | {median} | {cv_pct} | {p50} | {p99} | {valid} |".format(**item)
    )
lines += [
    "",
    "> p99 为最近秩 `ceil(0.99*n)`；n=5 时等于最大轮，仅作上界。",
    "> json/math 的 n=25 来自 5 进程 × 每进程 5 轮（轮内交替）。",
    "> fast_channel 以 `reps=1` 运行，每进程 1 个样本，n=5。",
    "",
]
with open(os.path.join(out_dir, "summary.md"), "w", encoding="utf-8") as handle:
    handle.write("\n".join(lines))

print("\n".join(lines))
PY

log "results: $OUT_DIR/summary.json / summary.md"
if ((failures > 0)); then
    log "WARNING: $failures bench process(es) returned non-zero; see rounds.tsv"
    exit 5
fi
exit 0
