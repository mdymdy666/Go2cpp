# examples 索引：简单入口 → 深入示例

`examples/` 不移动目录分层（移动会破坏各示例 `add_subdirectory` / `build_and_run.sh` 的相对路径），分类由本索引与各示例 README 承担：

- **简单入口 `minimal/`**：只验证「一个裁剪后的 target 能单独使用」，独立 CMake（自带 `add_subdirectory`），不需要预构建目录；
- **深入示例**：真实链路（音频/视频/文件/SDL 窗口）或完整机制（背压/RSS），默认复用主构建。

## 简单入口（minimal/）

| 示例 | 验证什么 | 构建方式 | README |
| --- | --- | --- | --- |
| `minimal/json` | `go2cpp_json` 单独可用，不拖 network/fiber/scheduler | 独立 CMake | [README](minimal/json/README.md) |
| `minimal/net_addr` | 地址层 `go2cpp_net_addr` 零 go2cpp 依赖 | 独立 CMake | [README](minimal/net_addr/README.md) |
| `minimal/platform` | `go2cpp_platform` 零依赖（WakeEvent/SteadyClock/LastError/AtomicRename） | 独立 CMake | [README](minimal/platform/README.md) |

## 深入示例

| 示例 | 验证什么 | 构建方式 | README |
| --- | --- | --- | --- |
| `audio_e2e` | 音频 采集→编码→RTP→抖动缓冲→解码→播放 全链路 | 独立 CMake + 主构建 | [README](audio_e2e/README.md) |
| `media_e2e` | 视频 采集→编码→1200B 分片→UDP→重组→解码→渲染 | 独立 CMake + 主构建 | [README](media_e2e/README.md) |
| `file_transfer` | 512 KiB 分块 + SHA-256 + 断点续传 | 脚本直编 / 独立 CMake | [README](file_transfer/README.md) |
| `sdl_render` | 真实 SDL 窗口 + vsync 渲染延迟 | 独立 CMake + 主构建 | [README](sdl_render/README.md) |
| `bounded_queue` | 有界队列背压与 RSS 稳定性 | `build_and_run.sh` 直编（链接主构建库） | [README](bounded_queue/README.md) |

## 共同前置

除 `minimal/*` 外，示例默认从主构建目录 `.build-bento-wsl` 取库（audio/media/sdl 用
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
