# examples 索引：简单入口 → 链接/平台依赖 → 单文件直编

`examples/` 不移动目录分层（移动会破坏各示例 `add_subdirectory` / `build_and_run.sh` 的相对路径），分类由本索引与各示例 README 承担：

- **简单入口 `minimal/`**：只验证「一个裁剪后的 target 能单独使用」，独立 CMake（自带 `add_subdirectory`），不需要预构建目录；
- **需要链接或平台依赖**：真实链路（音频/视频/文件/SDL 窗口）或完整机制（背压/调度/存储/网络），必须链接主构建库或走独立 CMake，**不能单文件直编**；
- **单文件直编**：补齐原先无独立示例的模块（config/reflect/distributed），一条 `g++` 命令编译，**不加入根 CMake 构建图**。

## 简单入口（minimal/）

| 示例 | 验证什么 | 构建方式 | README |
| --- | --- | --- | --- |
| `minimal/json` | `go2cpp_json` 单独可用，不拖 network/fiber/scheduler | 独立 CMake | [README](minimal/json/README.md) |
| `minimal/net_addr` | 地址层 `go2cpp_net_addr` 零 go2cpp 依赖 | 独立 CMake | [README](minimal/net_addr/README.md) |
| `minimal/platform` | `go2cpp_platform` 零依赖（WakeEvent/SteadyClock/LastError/AtomicRename） | 独立 CMake | [README](minimal/platform/README.md) |

## 需要链接或平台依赖的示例

这些示例不能按「单文件直编」处理：要么链接主构建产出的 `libgo2cpp_*`，要么需要独立
CMake 工程与平台依赖（PulseAudio/Opus、SDL2/X11、UDP/TCP 回环），要么只由测试入口
覆盖。先按「共同前置」构建主工程，再按各目录 README 的命令运行。

| 目录 | 用途 | 构建方式 | README |
| --- | --- | --- | --- |
| `audio_e2e/` | 音频 采集→编码（Opus/G.711/PCM）→RTP 分包→抖动缓冲→解码→播放 全链路 | 独立 CMake（`.build-audio-e2e`）或 `examples/audio_e2e/build_and_run.sh` | [README](audio_e2e/README.md) |
| `bento/` | bento 最小入口索引（HTTP / UDP Link / Relay 三条路径，无独立 demo） | 无独立可执行文件；按 README 构建主工程后 `ctest -R bento_omni_server` | [README](bento/README.md) |
| `bounded_queue/` | 有界 Channel 背压：TrySend 丢弃、阻塞 Send 限速、RSS 稳定 | `examples/bounded_queue/build_and_run.sh`（链接主构建 `libgo2cpp_*`） | [README](bounded_queue/README.md) |
| `concurrency/` | Scheduler/Fiber/Channel/Select/sync/Future 五条主线最小闭环 | `examples/concurrency/build_and_run.sh`（链接主构建 `libgo2cpp_*`） | [README](concurrency/README.md) |
| `file_transfer/` | 512 KiB 分块 + SHA-256 + 断点续传（内存/TCP 两种通道） | `examples/file_transfer/build_and_run.sh --suite` 或独立 CMake（`.build-file-transfer`） | [README](file_transfer/README.md) |
| `kv/` | `storage::KV` 的 Open/Put/Get/Delete + 有序迭代 | `BUILD_DIR=.build-p204 examples/kv/build_and_run.sh`（链接 `libgo2cpp_kv`） | [README](kv/README.md) |
| `logging/` | 日志级别过滤、自定义 worker/Sink、4 KiB 轮转 | `BUILD_DIR=.build-t3-logging examples/logging/build_and_run.sh` | [README](logging/README.md) |
| `media_e2e/` | 视频 采集→编码→1200B 分片→UDP→重组→解码→渲染（X11/SDL） | `bash examples/media_e2e/build_and_run.sh` 或独立 CMake（`.build-media-e2e`） | [README](media_e2e/README.md) |
| `network/` | 最小 HTTP/1.1 server + client（只依赖 `go2cpp_network`） | `examples/network/build_and_run.sh` 或独立 CMake；库目标 `go2cpp_network` | [README](network/README.md) |
| `p2p/` | 同进程双端 P2P 回环打洞 + 收发（无 STUN/TURN） | 无脚本；按 README 手工 `g++` 链接 `libgo2cpp_p2p.so` | [README](p2p/README.md) |
| `rpc/` | unary / NOT_FOUND / 取消 / 服务端流四场景 | `BUILD_DIR=.build examples/rpc/build_and_run.sh`（链接 `go2cpp_rpc`） | [README](rpc/README.md) |
| `sdl_render/` | 真实 SDL2 窗口 + vsync 的渲染延迟与像素校验 | `bash examples/sdl_render/build_and_run.sh` 或独立 CMake（`.build-sdl-render`）；需 WSLg/SDL2 | [README](sdl_render/README.md) |
| `storage/` | KV Watch、Queue Append/Consume/Ack、MemCache TTL | 无脚本；按 README 手工 `g++` 链接 `libgo2cpp_kv` | [README](storage/README.md) |

> `minimal/` 没有顶层 README（3 个子入口见上节）；`webrtc_min/` 也没有 README（目标
> `webrtc_min_demo` 由 `cmake/Go2CppTests.cmake` 注册，需 media+p2p）。二者不在 27 个
> `examples/*/README.md` 内，故不列入本表。

## 单文件直编（config / reflect / compress / bufio / hash / encoding / distributed / error / container / os / json / cache / frame / app）

| 示例 | 验证什么 | 源文件（含模块实现） | README |
| --- | --- | --- | --- |
| `config/config_hot_reload.cpp` | `ConfigVar<T>` + 校验器 + INI 加载 + `StartWatcher` 热更新 | 示例 + `src/config/config.cpp` + 4 个 reflect 源文件 | [README](config/README.md) |
| `reflect/reflect_json_demo.cpp` | `GO2CPP_REFLECT_FIELD` 字段枚举 + JSON 文本编解码往返 | 示例 + `src/reflect/{type,json,compress,codec}.cpp` | [README](reflect/README.md) |
| `compress/flate_demo.cpp` | flate 压缩→解压→逐字节比对 + 压缩比断言 | 示例 + `src/compress/*.cpp` | [README](compress/README.md) |
| `bufio/reader_demo.cpp` | Reader.ReadLine + Scanner 逐行读，CRLF/空行边界 | 示例 + `src/bufio/bufio.cpp` | [README](bufio/README.md) |
| `hash/sha256_demo.cpp` | SHA-256 一次性摘要 + 流式摘要，与 FIPS 向量对拍 | 示例 + `src/hash/{sha256,hash}.cpp` | [README](hash/README.md) |
| `encoding/hex_base64_demo.cpp` | hex 大小写兼容往返 + std/raw-url base64 往返 | 示例 + `src/encoding/{hex,base64}.cpp` | [README](encoding/README.md) |
| `distributed/metadata_store_demo.cpp` | 内存 `MetadataStore` 的 Put/Get/List/Watch/Delete | 示例 + `src/distributed/metadata_store.cpp` | [README](distributed/README.md) |
| `error/error_chain_demo.cpp` | NewError + Wrap 错误链，`Is` 身份匹配 + `UnwrapAll` 逐层展开 | 示例 + `src/error/legacy.cpp` | [README](error/README.md) |
| `container/unified_map_demo.cpp` | `UnifiedMap` 插入/查找/遍历/erase（`std::unordered_map` 别名，header-only） | 示例（无 `src/` 源文件） | [README](container/README.md) |
| `os/file_env_demo.cpp` | `Setenv`→`Getenv` 往返 + `WriteFile`→`ReadFile` 往返与临时文件清理 | 示例 + `src/os/{file,config}.cpp` + `src/config/{config,config_codec}.cpp` + `src/reflect/json.cpp` | [README](os/README.md) |
| `json/sax_stream_demo.cpp` | SAX + NDJSON 流式统计（记录数/key 数/最大深度），固定 3 行输入 | 示例（header-only，无 `src/` 源文件） | [README](json/README.md) |
| `cache/lru_demo.cpp` | `LruCache` 容量 2 的命中/淘汰次序 + `CacheStats` 计数 | 示例（header-only，无 `src/` 源文件） | [README](cache/README.md) |
| `frame/frame_demo.cpp` | `FrameSpec` + Encode/Feed 往返 + payload/CRC 篡改的失败路径 | 示例 + `src/frame/frame_codec.cpp` + `src/hash/crc32.cpp` | [README](frame/README.md) |
| `app/kv_demo.cpp` | `app::KvTable` 文本解析（顺序/空值）+ 覆盖语义 + 二进制编解码往返 | 示例 + `src/app/{kv,frame}.cpp` | [README](app/README.md) |

以下命令均从仓库根目录执行，**不需要 CMake**；输出目录 `.build-example-*` 已被 `.gitignore` 忽略：

```bash
# config：config.cpp 是整模块 TU，--gc-sections 丢弃未引用的 scheduler/log 绑定
mkdir -p .build-example-config && g++ -std=c++17 -O2 -Iinclude \
  examples/config/config_hot_reload.cpp \
  src/config/config.cpp src/reflect/type.cpp src/reflect/json.cpp \
  src/reflect/compress.cpp src/reflect/codec.cpp \
  -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread \
  -o .build-example-config/config_hot_reload
./.build-example-config/config_hot_reload

# reflect：字段反射 + JSON 编解码
mkdir -p .build-example-reflect && g++ -std=c++17 -O2 -Iinclude \
  examples/reflect/reflect_json_demo.cpp \
  src/reflect/type.cpp src/reflect/json.cpp src/reflect/compress.cpp \
  src/reflect/codec.cpp -pthread \
  -o .build-example-reflect/reflect_json_demo
./.build-example-reflect/reflect_json_demo

# compress：flate 压缩 -> 解压 -> 逐字节比对
mkdir -p .build-example-compress && g++ -std=c++17 -O2 -Iinclude \
  examples/compress/flate_demo.cpp src/compress/compress.cpp \
  src/compress/deflater.cpp src/compress/inflater.cpp \
  src/compress/errors.cpp src/error/legacy.cpp src/hash/crc32.cpp src/hash/hash.cpp -pthread \
  -o .build-example-compress/flate_demo
./.build-example-compress/flate_demo

# bufio：Reader.ReadLine + Scanner 逐行读
mkdir -p .build-example-bufio && g++ -std=c++17 -O2 -Iinclude \
  examples/bufio/reader_demo.cpp src/bufio/bufio.cpp src/error/legacy.cpp -pthread \
  -o .build-example-bufio/reader_demo
./.build-example-bufio/reader_demo

# hash：SHA-256 一次性 + 流式摘要（与 FIPS 向量对拍）
mkdir -p .build-example-hash && g++ -std=c++17 -O2 -Iinclude \
  examples/hash/sha256_demo.cpp src/hash/sha256.cpp src/hash/hash.cpp \
  -pthread -o .build-example-hash/sha256_demo
./.build-example-hash/sha256_demo

# encoding：hex / base64 编解码往返
mkdir -p .build-example-encoding && g++ -std=c++17 -O2 -Iinclude \
  examples/encoding/hex_base64_demo.cpp src/encoding/hex.cpp \
  src/encoding/base64.cpp src/error/legacy.cpp -pthread \
  -o .build-example-encoding/hex_base64_demo
./.build-example-encoding/hex_base64_demo

# distributed：MetadataStore KV + Watch（内存模式，无协调者进程）
mkdir -p .build-example-distributed && g++ -std=c++17 -O2 -Iinclude \
  examples/distributed/metadata_store_demo.cpp \
  src/distributed/metadata_store.cpp -pthread \
  -o .build-example-distributed/metadata_store_demo
./.build-example-distributed/metadata_store_demo

# error：NewError + Wrap 错误链 -> Is 身份匹配 -> UnwrapAll 逐层展开
mkdir -p .build-example-error && g++ -std=c++17 -O2 -Iinclude \
  examples/error/error_chain_demo.cpp src/error/legacy.cpp -pthread \
  -o .build-example-error/error_chain_demo
./.build-example-error/error_chain_demo

# container：UnifiedMap 插入/查找/遍历/erase（header-only，无需 src/*.cpp）
mkdir -p .build-example-container && g++ -std=c++17 -O2 -Iinclude \
  examples/container/unified_map_demo.cpp -pthread \
  -o .build-example-container/unified_map_demo
./.build-example-container/unified_map_demo

# os：环境变量 Setenv/Getenv 往返 + WriteFile/ReadFile 往返（含临时文件清理）
mkdir -p .build-example-os && g++ -std=c++17 -O2 -Iinclude \
  examples/os/file_env_demo.cpp src/os/file.cpp src/os/config.cpp \
  src/config/config.cpp src/config/config_codec.cpp src/reflect/json.cpp \
  -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread \
  -o .build-example-os/file_env_demo
./.build-example-os/file_env_demo

# json：SAX + NDJSON 流式统计（header-only，无需 src/*.cpp；固定 3 行输入）
mkdir -p .build-example-json && g++ -std=c++17 -O2 -Iinclude \
  examples/json/sax_stream_demo.cpp -o .build-example-json/sax_stream_demo
printf '%s\n' '{"id":1,"tags":["a","b"]}' '{"id":2,"tags":[]}' '{"id":3,"nested":{"x":1}}' \
  | ./.build-example-json/sax_stream_demo

# cache：LRU 容量 2 的命中 / 淘汰次序 + stats 计数（header-only，无需 src/*.cpp）
mkdir -p .build-example-cache && g++ -std=c++17 -O2 -Iinclude \
  examples/cache/lru_demo.cpp -pthread -o .build-example-cache/lru_demo
./.build-example-cache/lru_demo

# frame：FrameSpec + Encode/Feed 往返 + 篡改 payload / CRC 的失败路径
mkdir -p .build-example-frame && g++ -std=c++17 -O2 -Wall -Wextra -Werror -Iinclude \
  examples/frame/frame_demo.cpp src/frame/frame_codec.cpp src/hash/crc32.cpp \
  -pthread -o .build-example-frame/frame_demo
./.build-example-frame/frame_demo

# app：KvTable 文本解析 + 覆盖语义 + 二进制编解码往返（app 核心只需 kv/frame 两个 TU）
mkdir -p .build-example-app && g++ -std=c++17 -O2 -Wall -Wextra -Werror -Iinclude examples/app/kv_demo.cpp src/app/kv.cpp src/app/frame.cpp -pthread -o .build-example-app/kv_demo
./.build-example-app/kv_demo
```

### 不补示例：debug（书面理由）

`debug` 不新增 `examples/debug/`，理由与 `docs/reports/t3/module/debug.md` §5.3 一致：

1. **演示已充分**：`tests/debug/` 有 4 个可执行 demo（category filter、实时 subscribe、resource history、Doctor 死锁）与 6 个驱动脚本，其中 `run_diagnostic_e2e.sh` 含 14 项 e2e 断言；再加一个「打印 dump」的示例信息量更低。
2. **主用法有平台门槛**：socket 订阅、SIGUSR1、跨进程 Doctor 依赖 Unix domain socket / POSIX 信号，Windows 上为 `platform-unsupported`，放入 `examples/` 会变成「能编译、跑失败」的陷阱。
3. **跨平台替代已存在**：进程内 `DumpEvents`/`DumpScheduler` 的完整用例是 `tests/debug/test_debug_dump.cpp`，示例只会重复。

## 共同前置

除 `minimal/*` 与「单文件直编」外，示例默认从主构建目录 `.build-bento-wsl` 取库（audio/media/sdl 用
`libgo2cpp_media*`，`file_transfer` 用 `libgo2cpp_app.a`，`bounded_queue` 直接链接
`libgo2cpp_*`）。先构建主工程：

```bash
cmake -S . -B .build-bento-wsl -G Ninja \
  -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_APP=ON
cmake --build .build-bento-wsl -j
```

各示例的构建目录由脚本/独立 CMake 创建（`.build-audio-e2e` / `.build-media-e2e` /
`.build-sdl-render` / `.build-file-transfer`）；`GO2CPP_BUILD_DIR`（audio/media/sdl/
file_transfer）与 `BUILD_DIR`（bounded_queue）可覆盖。`minimal/*` 不需要预构建目录，
命令见各自 README。media / sdl 另需 X11 + SDL2；`audio_e2e` 的 Opus 场景用 `dlopen`
加载 `libopus`（详见各自 README）。

> 应用级服务示例（web/chat/p2p/cache/stream）不在本目录，见 [`../user/modules/app/README.md`](../user/modules/app/README.md)。
