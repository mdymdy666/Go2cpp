# 依赖审计：近零依赖验证（t3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 快照：`feat/isolated` @ `55aa26e`（"refactor(container): collapse UnifiedMap to Boost FCA single backend"，2026-11-29 19:41）。方法：只读审计 `cmake/**`/`include/**`/`src/**`；`readelf -d` 逐 `.so` 溯源 NEEDED；`.build-minimal`（core-only + 可选全 OFF）实测对比 `.build-p204`。
- 前序 `docs/reports/t3/dependency-audit.md` @ `85be6b6` 的「Boost 零引用」结论**已过时**：`55aa26e` 把 UnifiedMap 收敛为 Boost FCA 单后端。

## 1. 依赖分级

| 依赖 | 用途 | 分级 | CMake 开关（默认） | 关闭后影响 | 可去 |
|---|---|---|---|---|---|
| libc / libstdc++ / libm / libgcc_s | C++ 运行时 | 必需 | 无 | 无法运行 | 否 |
| libbpf | eBPF 网络统计（`src/os/monitor/net_ebpf_monitor.cpp`） | 功能可选 | `GO2CPP_ENABLE_EBPF`（**ON**，`Go2CppMonitor.cmake:14`） | `NetEbpfMonitor` 恒返回 kUnsupported；/proc 采集器不受影响（同文件 `:11-13`） | 是 |
| libelf | libbpf 的 NEEDED（间接） | 功能可选（间接） | 无独立开关（仅 `find_library` 探测，`Go2CppMonitor.cmake:23`） | 随 libbpf | 随 libbpf |
| libzstd | **libelf 的 NEEDED**（源码/CMake 零引用，仅 `json/plugins.hpp:159` 注释提及） | 功能可选（间接） | 无 | 随 libelf | 随 libbpf |
| libssl / libcrypto | TLS/DTLS/SRTP（`src/network/http2/tls_transport.cpp`） | 功能可选 | `GO2CPP_WITH_TLS`（**自适应**：找到→ON，找不到→OFF；显式 OFF 尊重，`Go2CppOptions.cmake:113-181`） | TlsTransport 为 stub 返回 nullptr；明文 HTTP/WS 不受影响（`Go2CppModules.cmake:719-722`） | 是 |
| Boost（仅头文件） | `UnifiedMap` 唯一后端 `boost::unordered_flat_map` | **须移除** | **无开关**：`unified_map.hpp:76`→`boost_backend.hpp:57-58`；`flat_map.hpp:815` 无条件 include | src/ 与默认构建不 include（实测 0 命中），故默认构建可无 Boost；任何 include 公开头 `container/flat_map.hpp` 的消费者需 Boost ≥1.81 | 是（自研 FCA） |
| SQLite3 | storage 层（kv 对照） | 对照/bench（用户明确允许） | `GO2CPP_WITH_SQLITE`（**OFF**，`Go2CppStorage.cmake:16`） | storage 库与测试不构建（`:18-20`） | 保留 |
| LevelDB | kv 对照 | 对照/bench（用户明确允许） | `GO2CPP_WITH_LEVELDB`（**OFF**，`Go2CppLevelDb.cmake:19`） | leveldb 后端不构建 | 保留 |
| libuv / Python3 | io/network bench 对照；bench 脚本/oracle | bench-only | 无（libuv 仅 `bench/io/bench_io_libuv.cpp` 手工编译，未进 CMake） | 无影响 | 是 |

> 不存在 `GO2CPP_WITH_ZLIB` / `GO2CPP_WITH_ZSTD` / `GO2CPP_WITH_SSL` / `GO2CPP_WITH_EBPF`：zlib/zstd 非项目直接依赖，TLS 用 `GO2CPP_WITH_TLS`，eBPF 用 `GO2CPP_ENABLE_EBPF`（任务书里 `GO2CPP_WITH_EBPF` 名称有误）。

## 2. 外部库归属（默认 `.build-p204` 逐项溯源）

`go2cpp_tests` 自身 NEEDED 仅 4 个系统库，其余全由 **2 个模块 `.so`** 传递引入：
`libgo2cpp_network.so.0` → libssl.so.3 + libcrypto.so.3（→libc）；
`libgo2cpp_os_monitor.so.0` → libbpf.so.1（→libelf.so.1 + libz.so.1；libelf→libzstd.so.1 + libz.so.1）；
其余 26 个 `libgo2cpp_*.so` 无外部 NEEDED。

**结论**：默认构建运行时第三方库 = OpenSSL(2) + libbpf/libelf/libz/libzstd(4)，与 `GO2CPP_WITH_TLS`、`GO2CPP_ENABLE_EBPF` 一一对应。

## 3. 「近零依赖」实测

```
cmake -S . -B .build-minimal -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_CORE_ONLY=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_ENABLE_EBPF=OFF \
  -DGO2CPP_WITH_SQLITE=OFF -DGO2CPP_WITH_LEVELDB=OFF -DGO2CPP_WITH_KV=OFF \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BUILD_EXAMPLES=OFF -DGO2CPP_BUILD_BENCHMARKS=OFF
```

- configure 5.9s 通过；ON=22 个 core 模块，OFF=22 个上层模块（net/kv/monitor/... 全关）。
- **`go2cpp_tests` 在该配置下不存在**（设计非失败）：`Go2CppTests.cmake:4-8` 见 `NOT GO2CPP_FULL_MODULES` 即 `include(cmake/Go2CppCoreTests.cmake); return()`，改用按模块守卫的独立小测试集；`ninja -t targets all | grep -c go2cpp_tests` = 0 可复现。
- 构建：`ninja -C .build-minimal -j8 all` → **306/306 成功，EXIT=0**，25 个 `libgo2cpp_*.so` + 一组独立测试可执行文件。

| ldd 对象 | 外部库 |
|---|---|
| `go2cpp_concurrency_api_test` / `go2cpp_compress_test` | libstdc++ / libm / libgcc_s / libc（+ vdso、ld-linux） |
| 25 个 `.so` 全扫 `readelf -d` | 仅额外 `libm.so.6`（2 个库） |
| 对照 `.build-p204/go2cpp_tests` | 上述 4 个 **+ libbpf/libelf/libz/libzstd + libssl/libcrypto** |

**「关掉所有可选后仍剩什么」= libc + libstdc++ + libm + libgcc_s，零第三方库**。SQLite/LevelDB/KV 默认 OFF 未进链；Boost 为 header-only，不进 ldd，也不进默认构建编译路径。
（`.build-p204` 的 container.so 时间 11-27 22:48 早于 `55aa26e` 19:41，其中无 Boost 痕迹；HEAD 的 container 模块本身不实例化 `UnifiedMap`。）

## 4. Boost 移除进度（只读，未改）

| 位置 | 性质 | 说明 |
|---|---|---|
| `include/go2cpp/container/boost_backend.hpp:57-58` | **生产（唯一切换点）** | `boost/functional/hash.hpp` + `boost/unordered/unordered_flat_map.hpp` |
| `include/go2cpp/container/unified_map.hpp:76` | **生产（无条件）** | include `boost_backend.hpp`；`:60` 自述「无 Boost 的环境无法编译本头文件」 |
| `include/go2cpp/container/flat_map.hpp:815` | **生产（无条件，文件末尾）** | include `unified_map.hpp`；注释仍写「小表 flat_map、大表 robin_hood_map」，与单后端不符（**过时注释**） |
| `tests/container/{unified_map,boost_backend}_selftest.cpp:23/17` | 测试（手工编译，未注册 ctest） | `grep cmake/*.cmake` 无这两目标 |
| `tests/os/bench_os_syscalls.cpp:18`、`bench/container/*.cpp`、`bench/path/bench_path_boost.cpp:11` | bench | 直接 include（`bench/reflect/bench_reflect_r9.cpp:28` 有 `__has_include` 保护） |

**实测边界**：`grep "unified_map.hpp|container/flat_map.hpp" src/ --include=*.cpp` = 0 命中；`ninja -C .build-minimal -t deps | grep -c boost` = 0 → Boost **不在项目自身编译路径**，只在「消费者 include 公开头」与 bench/selftest 时生效。

**移除路径**：`boost_backend.hpp:57` 不是唯一引用点——生产头共 3 处。在途 `include/go2cpp/container/fca_own.hpp`（未提交，另一 agent `ecd2dc71`）替换 `fca_map` 别名后，`boost_backend.hpp` 删两个 include；`unified_map.hpp:76` 与 `flat_map.hpp:815` 的 include 保留（指向自研头），顺带修正 `flat_map.hpp:811-813` 过时双后端注释。

## 5. 建议

1. **保持** `GO2CPP_WITH_TLS` 自适应默认（有 OpenSSL 用、无则降级，Windows 不再 configure 失败）。
2. **`GO2CPP_ENABLE_EBPF` 建议默认改 OFF**：默认 ON 使每个默认构建拖入 libbpf→libelf→libz/libzstd 共 4 个系统库，而 eBPF 只是监控的一个可选数据源（/proc 采集器已覆盖 CPU/内存/磁盘/网络）。改 OFF 后默认运行时第三方库 6→2（仅 OpenSSL），全关时 0。
3. **libzstd 无需单独处理**：项目零引用，随 libelf 进出；eBPF 默认 OFF 后自然消失。
4. **Boost 是唯一无法用 CMake 开关规避的公开头依赖**（不影响默认构建，但影响「几乎 0 依赖」的对外承诺），优先级高于上述 2 条，由 `ecd2dc71` 收口。
