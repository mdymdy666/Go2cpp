# 第三方依赖三态审计（t3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 快照：`feat/isolated` @ `85be6b6`（含基线 `048612d`，`git merge-base --is-ancestor 048612d HEAD` 退出码 0）；只读审计，未改 cmake/src/include/tests。
- 方法：读 `cmake/**` 与根 `CMakeLists.txt` 的 `find_package`/`target_link_libraries`，再对 `src/`、`include/`、`tests/` 全量 grep `#include` 与符号（`boost::`/`fmt::`/`sqlite3_`/`curl_`/`SSL_`/`simdjson`）。
- 调研材料：`important_docs/compiler_diff/MinGW_With_MSVC/01-*.md` 是系统库/上游源码的编译器差异分析（`01-fmt.md:3`、`01-boost-config.md:3`、`01-sqlite.md:3`、`01-libcurl.md:3`、`01-openssl.md:3` 均注明“只读分析”），不构成项目依赖证据。

## 矩阵（库 × 三态 × 证据 × 默认构建 × 可裁剪）

| 库 | 判定 | 证据（file:line） | 默认构建 | 可裁剪 |
|---|---|---|---|---|
| boost | **none** | `cmake/Go2CppModules.cmake:4,29` 仅注释“不再有 Boost.Context 后备”；全树 0 个 `#include <boost/`、0 个 `boost::` 调用（`include/go2cpp/encoding/binary.hpp:15` 是过时注释，`container/heap.hpp:11`、`path/filepath.hpp:20`、`tools/strings.hpp:10` 是“不采用”对比表） | 不参与 | 直接删（0 代码） |
| fmt | **none** | `src/`+`include/` 0 个 `<fmt/`、0 个 `fmt::`；`tests/tools/test_fmt.cpp:15` 用自研 `go2cpp/fmt.hpp`；`cmake/Go2CppTests.cmake:99` 只是把它编进测试；`01-fmt.md:3` 是系统 fmt 9.1.0 调研 | 不参与 | 直接删（0 代码） |
| libcurl | **none** | 0 个 `<curl/`、0 个 `curl_easy_*`；`cmake/**` 无 `find_package(CURL)`/`CURL::libcurl`；`src/bento/app/backup.cpp:315,358,1012` 只 exec `curl` CLI（`curl_missing` 是变量名） | 不参与 | 直接删（0 代码；保留 CLI 检测） |
| sqlite | **production（可选）+ test/bench-only** | 生产：`src/storage/db.cpp:42`、`src/storage/orm.cpp:23`；`cmake/Go2CppStorage.cmake:16` 默认 OFF，`:18-20` OFF 时 return，`:52-54` 编译两 TU，`:81-87` PRIVATE 链接。测试/bench：`:98-148`（`GO2CPP_STORAGE_TESTS` 默认 ON）、`tests/storage/{bench_db,orm_bench,asm_probe}.cpp:19/27/18`、`tests/bench/perf_uncovered/bench_orm.cpp:8`（未注册，`Go2CppTests.cmake:1971-1972`） | OFF | 已可裁剪；bench 需归入 bench 开关 |
| OpenSSL | **production（默认 ON）+ bench-only** | 生产：`cmake/Go2CppModules.cmake:274` `GO2CPP_WITH_TLS=ON`、`:276` `find_package(OpenSSL REQUIRED)`、`:667-668` 链接 `go2cpp_network`；`src/network/http2/tls_transport.cpp:15-19`（TLS=0→stub）；`cmake/Go2CppTunnel.cmake:21` tunnel 默认 ON、`:67-68` POSIX 链接；`src/tunnel/net.cpp:41-47`（POSIX **无条件** include）、`:591` `SSL_accept`。bench：`tests/network/bench_tls.cpp:16-21,32-36`（手工 g++）、`tests/bench/a3_media_bench.cpp:25-27` + `cmake/Go2CppA3Bench.cmake:53-67` | **ON（POSIX）** | 有 `GO2CPP_WITH_TLS`，但 tunnel 耦合未解 |
| simdjson（附） | test/bench-only | `tests/bench/bench_json_vs_simdjson.cpp:33,192`；`tests/bench/run_bench_suite.sh:144,159-161` 手工 g++ + `SIMDJSON_PREFIX`；`cmake/**` 无 `find_package`/链接 | 不参与主构建 | 无 cmake 面 |

## 结论

- **production 依赖清单（默认 POSIX 构建）**：仅 `OpenSSL::SSL` + `OpenSSL::Crypto`；`sqlite3` 仅在 `-DGO2CPP_WITH_SQLITE=ON` 时进入链接面。
- 5 库三态：none = boost/fmt/libcurl（3）；production = OpenSSL（默认）、sqlite（可选）；test/bench-only 面 = OpenSSL 与 sqlite 的 bench 目标。
- **可裁剪数**：直接删除 3 个（零引用）；已有开关 2 个（sqlite 默认 OFF、OpenSSL `GO2CPP_WITH_TLS`）；新增统一 bench 开关后可再隔离 6 个 bench 源文件（OpenSSL 2 + sqlite 4）。

## 裁剪动作（方案，不改 cmake）

1. **boost/fmt/libcurl**：从依赖清单/CI 镜像/文档删除；顺手修 `include/go2cpp/encoding/binary.hpp:15` 的“项目已有 Boost 依赖（仅 context）”过时注释——与 `Go2CppModules.cmake:4` 冲突，易误导后续裁剪。
2. **sqlite**：保持默认 OFF；把 `Go2CppStorage.cmake:114-148` 两个 bench 目标从 `GO2CPP_STORAGE_TESTS` 拆到 bench 开关（见 §4），测试目标保留。替换后端评估：`go2cpp_kv` 已默认 ON，可作可选 KV 后端，但 `include/go2cpp/storage/db.hpp:63` 暴露 `sqlite3*` 原生句柄，需先加 `Handle` 抽象（3–5 人日）。
3. **OpenSSL**：保留 `GO2CPP_WITH_TLS`，默认值建议改 POSIX 也 OFF（或发布预设显式 OFF）；Windows 必须 `-DGO2CPP_WITH_TLS=OFF`（否则 `find_package(OpenSSL REQUIRED)` 配置期失败，`Go2CppTunnel.cmake:65-66` 自述）。**先修** `src/tunnel/net.cpp`：POSIX 分支无 `GO2CPP_WITH_TLS` 守卫，`-DGO2CPP_WITH_TLS=OFF` + tunnel 默认 ON 会编译 OpenSSL 调用却不链接（`Go2CppTunnel.cmake:67` 只在 TLS=ON 链接）→ 链接失败；给 net.cpp 加 `#if GO2CPP_WITH_TLS` 明文分支，或 tunnel 在 TLS=OFF 时 fail-fast。
4. **统一 bench 开关**：树内**没有** `GO2CPP_WITH_BENCH_REF`（全树 grep 0）；实际开关是 `GO2CPP_BUILD_BENCHMARKS`（`cmake/Go2CppOptions.cmake:24`，默认 OFF）。建议二选一：复用该开关把 `a3_media_bench`（libcrypto）、storage bench、`bench_tls`（手工脚本）、`bench_json_vs_simdjson`（simdjson）全部纳入；或新增 `GO2CPP_WITH_BENCH_REF`（默认 OFF）并让旧开关成为别名，避免两套语义。

## 风险

- **R1（高）**：TLS=OFF + tunnel ON（Linux 默认组合若改）会链接失败（`src/tunnel/net.cpp:41-47` vs `Go2CppTunnel.cmake:67`）；注释 `Go2CppTunnel.cmake:61` 与实现不符。
- **R2（高）**：Windows 默认配置 `GO2CPP_WITH_TLS=ON` 触发 `find_package(OpenSSL REQUIRED)` 失败；MinGW/MSVC 均无 OpenSSL（`Go2CppTunnel.cmake:62-66`）。
- **R3（中）**：关 bench 会失去 simdjson/sqlite/OpenSSL SRTP 对拍数据；需保留 `run_bench_suite.sh` 手工入口与结果归档。
- **R4（中）**：sqlite 公共头暴露原生句柄（`db.hpp:63`），换后端不是纯编译开关。

## 工作量

- 删 boost/fmt/libcurl + 注释：0.5 人日（0 代码改动）
- sqlite bench 归入 bench 开关：0.5 人日
- OpenSSL 解耦（net.cpp 守卫 + 默认值 + Windows 守卫）：1 人日
- 统一 `GO2CPP_WITH_BENCH_REF`/复用旧开关：0.5 人日
- 合计 **约 2.5 人日**（不含 sqlite→KV 抽象 3–5 人日、OpenSSL→Schannel 5+ 人日）
