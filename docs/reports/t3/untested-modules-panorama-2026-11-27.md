# 未覆盖组可测试性/门禁盘点（2026-11-27）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 仓库：`/UserData/CodexWorkSpace/Go2cpp`（分支 `feat/isolated`，HEAD `f5486eb`）
- 构建目录：`.build-p204`（完整配置，`GO2CPP_BUILD_TESTS=ON`，已注册 376 条用例）
- 口径：`ctest -N -R '<模块名>'` 的 `Total Tests`；条件开关取 `.build-p204/CMakeCache.txt`
- 本盘点只读，未改代码、未提交；仅抽跑 1 条最轻用例

## 总览

| 模块 | 库目标 | ctest 目标数（.build-p204 实查） | 最近提交 | 状态判定 |
|---|---|---|---|---|
| media | `go2cpp_media` | 0（`GO2CPP_WITH_MEDIA=OFF`，18 个 `media_test_*` 未注册） | `a779422` 2026-11-24 | 条件关闭 |
| app | `go2cpp_app` | 14 | `e07398f` 2026-11-14 | 可跑 |
| bento | `go2cpp_bento` 及 9 个子库 | 60 | `3de03b7` 2026-11-24 | 可跑 |
| frame | `go2cpp_frame` | 6（专属 3：`go2cpp_frame_*`；另 3 条交叉 `bento_frame`/`app_frame`/`app_frame_bits`） | `203ebc3` 2026-11-10 | 可跑 |
| go_api | `go2cpp_go_api`（INTERFACE）+ `go2cpp_go_api_channel` | 9（`go_api_*`） | `913a15c` 2026-11-24 | 可跑 |
| monitor | `go2cpp_os_monitor` | 12（`go2cpp_os_monitor_*` 等；root/eBPF 组 3 条需权限） | `3de03b7` 2026-11-24 | 可跑 |
| rd_net | `go2cpp_rd_net` | 7 | `df10049` 2026-11-23 | 可跑 |
| leveldb | `go2cpp_leveldb` | 0（`GO2CPP_WITH_LEVELDB=OFF`，`go2cpp_leveldb_kv_test` 在 OFF 分支 `return()`） | `dd5eead` 2026-11-20 | 条件关闭 |
| cache | `go2cpp_cache`（INTERFACE） | 4（专属 2：`go2cpp_cache_test`/`_bench`；另 2 条交叉 `json_test_reflect_cache`/`memcache`） | `7d6d338` 2026-11-13 | 可跑 |
| bufio | `go2cpp_bufio` | 4 | `87d8422` 2026-11-24 | 可跑 |
| distributed | `go2cpp_distributed` | 14 | `0a88070` 2026-11-26 | 可跑 |

统计：**可跑 9 / 条件关闭 2 / 无测试 0 / 暂停 0**。

- 抽测：`ctest --test-dir .build-p204 -I 295,295 --timeout 30` → `app_frame` **Passed 0.73s**（`100% tests passed, 0 failed out of 1`）。
- 说明：其余 8 个"可跑"模块只做了 `ctest -N` 存在性核对，未执行全部用例；不得据此宣称全绿。
- 未覆盖组中仅 media / leveldb 因默认 OFF 而 0 注册，其余 9 模块在 `.build-p204` 已有 ctest 目标。

## 可低成本补测

1. **media**（`cmake/Go2CppMedia.cmake:17`，默认 OFF）：
   `cmake -S . -B .build-media -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_BUILD_TESTS=ON`
   预期 `ctest -N -R media` 从 0 变为 18 个 `media_test_*`；依赖 X11/SDL2，缺依赖时部分用例由 CMake 自动跳过（见 `cmake/Go2CppTests.cmake:25`）。
2. **leveldb**（`cmake/Go2CppLevelDb.cmake`，默认 OFF）：
   `cmake -S . -B .build-leveldb -DGO2CPP_WITH_LEVELDB=ON`
   需 `~/.local/lib/libleveldb.a` + `~/.local/include/leveldb`（或 `-DLEVELDB_STATIC_LIB=...`）；预期新增 1 条 `go2cpp_leveldb_kv_test`（TIMEOUT 900，不宜按轻量用例对待）。
3. 其余 9 个模块无需改配置，直接：
   `ctest --test-dir .build-p204 -R '<模块名>' --output-on-failure`

## 实查命令

```bash
ctest --test-dir .build-p204 -N -R '<模块名>' | tail -1     # Total Tests: N
git log -1 --format='%h %ad' --date=short -- <模块目录>      # 最近提交
grep -E 'GO2CPP_WITH_|GO2CPP_BUILD_TESTS' .build-p204/CMakeCache.txt
```

- 模块目录：media/app/bento/frame 用 `src/<模块>`；go_api 用 `tests/go_api`+`include/go2cpp/go`；monitor 用 `src/os/monitor`；leveldb 用 `src/storage/leveldb_kv.cpp`；cache 用 `include/go2cpp/cache`；bufio/distributed/rd_net 用 `src/<模块>`。
- 构建配置：`GO2CPP_WITH_APP/BENTO/FRAME/RD_NET/DISTRIBUTED=ON`，`GO2CPP_WITH_MEDIA=OFF`，`GO2CPP_WITH_LEVELDB=OFF`。
