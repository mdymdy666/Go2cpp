#!/usr/bin/env bash
# boost_backend（Boost FCA 后端薄封装）自检。期望输出：
#   SPACE fca_map sizeof=48
#   [boost-backend-selftest] checks=36856 failures=0
# 变异说明见 docs/reports/t3/module/container.md 的「Boost FCA A/B」节。
# 可复跑：bash tests/container/run_boost_backend_selftest.sh
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-boost-cnt
mkdir -p "$OUT"
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    tests/container/boost_backend_selftest.cpp -o "$OUT/boost_backend_selftest"
"$OUT/boost_backend_selftest"
