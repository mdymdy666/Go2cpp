# hash 独立项目切割（S4 首模块）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 日期：2026-11-28
- 真树：`/UserData/CodexWorkSpace/Go2cpp`（分支 `feat/isolated`，不是 E: 旧副本）
- 来源 commit：`61dd8c1569288ca54d973c89bfa9516bf9a7e35e`
- 产出：`/UserData/CodexWorkSpace/hash-standalone`（非 git 仓库）
- 模板：`/UserData/CodexWorkSpace/json-standalone`（S3b）

## 结构（34 文件）
- `include/hash/`：8 个算法/契约头 + `platform/compiler.hpp`（纯宏）
- `src/hash/`：6 个 .cpp；sha512 为 header-only
- `tests/`：4 类（vectors/random/scenarios/stress+mixed）+ oracle tsv + gen_oracle.py + common/temp_dir.hpp
- `examples/`：sha256_digest / hmac_demo / incremental_demo
- `bench/`：CRC-32 硬件基准（可选，需 zlib）；`docs/`：README/API/GUIDE
- `CMakeLists.txt`：C++17，hash STATIC + hash_header_only INTERFACE，tests/examples 开关

## 裁剪
- 命名空间门禁 `grep -rn 'go2cpp::' include src tests bench | grep -v 'go2cpp::hash'` → 0 行。
- 无 `go2cpp/` 前缀 include/注释（0 处）；仅复制 `platform/compiler.hpp`。
- 三处外部引用就地内联：`net::ReadBE32` → 4 字节大端移位；`config::GetEnv` → `std::getenv`；测试 `temp_dir.hpp` 本地化。
- **error 最小集未复制**：hash 不依赖 error；`SumBufferTooSmall` 继承 `std::length_error`。

## 验证（WSL2 Ubuntu / GCC 13.3.0 / Release / 干净 build）
- 配置+构建：0 error / 0 warning。
- ctest：1/1 passed（4.34 s），100%。
- hash_test：向量 + 10,000 随机 oracle + 场景 + 8 线程混合（checks=40, mismatches=0）+ 1 GiB 压测 + 1e7 硬/表对拍，all checks passed。
- 吞吐（单线程 1 GiB）：CRC32 20303.56、Adler32 4967.78、SHA-256 448.02、MD5 992.82、SHA-1 2750.32 MiB/s。
- examples：3/3 rc=0（SHA-256 FIPS、HMAC RFC 4231 TC2、增量三路径一致）。

## 关系与后续
- 主仓源码未改；本报告为唯一新增文件；独立目录非 git 仓库、无 commit。
- 后续 S4 模块沿用同一模板；`tests/common/temp_dir.hpp` 可复用。
