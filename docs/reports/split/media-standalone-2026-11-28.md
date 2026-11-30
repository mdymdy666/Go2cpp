# media-standalone 裁剪验证报告（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 产物 `/UserData/CodexWorkSpace/media-standalone`（新建；主仓仅新增本报告与 deps 报告，源码零改动）。真树 `Go2cpp`，分支 `feat/isolated`，HEAD `ad01b3c`；模板 `json-standalone` + `net-standalone`；命名空间 `g2cmedia`。

## 1. 产物结构

| 目录 | 内容 |
|---|---|
| `include/media/` | media 公共头 26 个（SRTP/SRTCP、DTLS+密钥导出、RTP/RTCP/RTX/TWCC、jitter、GCC/Pacer、video、audio、capture、render、pipeline、sfu、signaling） |
| `include/media/{bento,net,network,hash,platform,error,config,tools}/` | 闭包 52 头：bento_core 7、fec/reorder 2、endian 1、hash 3、platform 5、error 3、env 1、tools 2 |
| `src/media/` + `src/{bento/net,net,hash,platform}/` | 31 个 media 实现（含 `video_codec.cpp` D-2 修复后版本）+ 12 个闭包 TU |
| `tests/` | `test_dtls_handshake` / `test_video_codec` / `test_srtp` / `test_jitter_buffer` + `media_test_util.hpp` |
| `examples/` | `srtp_protect` / `dtls_srtp_keys` / `video_codec_10frames` |
| `docs/` + `PROGRESS.md` + `CMakeLists.txt` | README/API/GUIDE；C++17 STATIC `media` + INTERFACE `media::header_only`；pkg-config 探测 libavcodec/libavutil、find_package OpenSSL、探测 X11/SDL2；`MEDIA_BUILD_TESTS/EXAMPLES` 开关 |

## 2. 裁剪清晰度

```bash
grep -rn 'include .*go2cpp' include src | wc -l   # 0
grep -rn 'go2cpp' include src tests examples | wc -l   # 0
```
- 命名空间 `go2cpp::media` → `g2cmedia`；闭包保留 `g2cmedia::{bento,hash,platform,error,net,config,tools}` 子层；宏 `GO2CPP_*` → `G2CMEDIA_*`。
- 闭包判定见 deps 报告：**不带 p2p（代码零引用）、不带 frame（零引用）**。

## 3. 验证（干净目录，`rm -rf build` 后重建）

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DMEDIA_BUILD_TESTS=ON -DMEDIA_BUILD_EXAMPLES=ON
cmake --build build -j4 && ctest --test-dir build --output-on-failure
```
| 项 | 结果 |
|---|---|
| 配置 | libavcodec ON（avcodec;avutil）、libssl DTLS ON、X11 ON、SDL2 ON |
| 构建 | 0 error（GCC 13.3，`-Wall -Wextra`） |
| ctest | **4/4 passed，0 failed**（18.3s）；checks：dtls **10217**、video **4737**、srtp **250**、jitter **17476**，合计 **32680** |
| examples | 3/3 rc=0：`[srtp] OK rtp=28 srtp=38 tag=10 tamper_rejected=1`；`[dtls-srtp] OK material=60B interop=1`；`[video] OK frames=10 bytes=27956 decode=320x240 pts_monotonic=1` |

## 4. 未做 / 风险 / 回滚

- 未做：p2p ICE 互转（需整个 p2p 闭包，media 仅注释引用）；公网 TURN 测试（任务排除）；X11/音频实机采集测试（设备相关，代码已编译）；Windows/MSVC 未验证（仅 WSL2 GCC 13.3）。
- 变异：不适用——裁剪搬运非缺陷修复；`video_codec` 的 D-2 pts 单调由主仓 `ad01b3c` 修复，本版 4737 checks 与示例 `pts_monotonic=1` 覆盖。
- 风险：bento_core 约 5.2k 行被一并带入（media 硬依赖 `VideoChannel`）；要更小闭包需把 `sfu/transport/pipeline` 与纯 RTP 路径拆成两个目标。
- 回滚：删除 `/UserData/CodexWorkSpace/media-standalone` 即可；主仓零源码改动。
