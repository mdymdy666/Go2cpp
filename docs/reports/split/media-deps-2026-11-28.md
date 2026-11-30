# media 裁剪依赖分析（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 依据 `t2-module-4dim-gap.md §5` / `module-split-plan.md §2.0.1`；真树 `Go2cpp`，分支 `feat/isolated`，HEAD `ad01b3c`。口径：`grep -rhn 'go2cpp::'` + `#include` 实测。

## 1. 命名空间分布（media 自身 121 处除外）

| 命名空间 | 命中 | 实际用途 |
|---|---|---|
| `go2cpp::bento` | 55 | `VideoChannel` 分片/重组、`FrameHeader`/`DecodeHeader`、`BandwidthStats`、`Bbr` |
| `go2cpp::hash` | 20 | `Sha1`（SRTP HMAC）、`Fnv1a`（audio） |
| `go2cpp::platform` | 3 | socket 类型/`LastErrorMessage`/`CreateSocket`/CPU 探测 |
| `go2cpp::error` | 3 | `PlatformAbilityError`（audio/render/capture） |
| `go2cpp::p2p` | 1 | **仅 `signaling.hpp:65` 注释**；`candidate.hpp` 互转受 `G2CMEDIA_MEDIA_HAVE_P2P` 保护，本裁剪未启用 |
| `go2cpp::config` | 1 | `GetEnvOr`（audio 后端选择） |

## 2. 头文件包含（按子目录聚合）

`media/*` 26（自身）、`bento/net/*` 4（传递 congestion/fec/relation）、`hash/*` 2（src 另含 sha1）、
`platform/*` 5、`error/*` 1（传递 code/error_local/config/env）、`config/env` 1、`tools/*` 2。
**`p2p/*` = 0、`frame/*`（独立模块）= 0**——实测零引用。

## 3. 最小闭包判定

- **必带**：media + bento_core 7 TU（protocol/relation/congestion/bandwidth/fec/channel/bwe_gcc）
  + net 的 fec_controller/reorder_histogram + network/endian + hash + platform + error(3 头)
  + config/env + tools(2 头)。
- **必不带**：`frame`（零引用）、`concurrency`（零引用）。
- **p2p 修正**：§5 称「media 必须带 p2p」，实测代码 0 引用（主仓 CMake 亦为可选
  `if (TARGET go2cpp_p2p)`）；本裁剪默认关闭，纯 SDP/候选逻辑完整保留。
- **外部依赖**：libavcodec/libavutil、libssl、X11/SDL2，全部探测、缺失按能力降位。

## 4. 结论

media 可独立裁剪。实际闭包比 §5 少 `p2p`，比 §2.0.1 多 `bento_core + net(fec/reorder) + tools/config`。
落盘 `include/media/{bento,net,network,hash,platform,error,config,tools}/` 共 64 文件（52 头 + 12 实现）；
`#include "go2cpp/` 与 `go2cpp::` 均清零。
