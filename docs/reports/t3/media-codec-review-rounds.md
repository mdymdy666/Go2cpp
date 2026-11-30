# media 编解码 3 轮独立审查（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 审查对象：`src/media/video_codec.cpp`（libavcodec 后端）、`codec_delta.cpp`、`pixel.cpp`、`ffmpeg_codec.cpp`；
  测试 `tests/media/test_video_codec.cpp`（4,737 checks）。HEAD `479ef16` + 本日 tests 增强。
- 环境：`.build-media-hi`（Release/Ninja，ffmpeg 6.1.1，`GO2CPP_WITH_FFMPEG=1`，4 后端全部可用）。

## 第 1 轮：正确性（4 后端 × 边界分辨率 / 色彩 / 帧率）

- 分辨率矩阵 `test_video_codec.cpp:406`：4 后端 × {64×48, 128×96, 320×240} × 20 帧，
  最差 PSNR **42.15–52.03 dB**（MJPEG 64×48 最低 42.15；VP8 128×96 最高 52.03）。
- 帧率/连续性 `test_video_codec.cpp:208`：H.264 64×48 串行 **1e5 帧** `ok=100000 bad=0`，
  最差 PSNR 65.27 dB，111.77 µs/帧对；`config.fps=30` 贯穿。
- 色彩：随机 I420 只发 limited range（Y 16..235、U/V 16..240，`test_video_codec.cpp:181`），
  limited↔full 换算在 `pixel.cpp` 的整数路径，避免编码器钳位污染 PSNR。
- 随机内容 `test_video_codec.cpp:264`：4 后端 × 1000 帧，`bad=0`；H.264 min PSNR 18.86、
  VP8 16.83（随机噪声的合理下界），MJPEG/MPEG-4 34.17/42.33。
- 结论：**P0=0、P1=0**。P2-1：H.264 分辨率矩阵仅 320×240（其余分辨率由 MJPEG/MPEG-4/VP8 承担）；
  P2-2：1e5 连续帧固定在 64×48。

## 第 2 轮：安全 / 健壮性（畸形码流 / 超大帧 / 空帧 / 超时）

- 空帧/空指针/尺寸不匹配/方向误用 `test_video_codec.cpp:94`：`Encode(322×240)` 明确拒绝、
  `Encode(frame,nullptr)`/`Decode(nullptr,0,..)`/`Decode(nullptr,8,nullptr)` 全拒，
  编码器不能解码、解码器不能编码；拒绝后 `LastError()` 非空，合法包仍可解（不误伤）。
- 超大帧：`VideoFrame` 尺寸与 `width*height` 不一致时 `video_codec.cpp:279-295` 的输入校验拒绝；
  解码器按配置宽高分配，包内分辨率变化不重配（P2-3，调用方换流需重建实例）。
- 畸形码流：libavcodec 返回负值，`VideoCodec::Decode` 透传 `false` 并保留错误串；
  无独立畸形码流 fuzz 用例（P2-4，使用 ffmpeg 自身健壮性，不虚报为本项目覆盖）。
- 超时：编解码为同步 API，无内部超时参数；1e5 帧连续 11.18 s 内完成、无挂起
  （`test_video_codec.cpp:208` 的 600 s CTest 上限内）。
- 结论：**P0=0、P1=0**；P2-3、P2-4 记录不阻断。

## 第 3 轮：性能一致性（与 C 列对齐，无回退）

- 本轮 1e5 frame-pair：**111.77 µs/帧对**（H.264 64×48，`.build-media-hi`）。
- C 列既有 5 轮中位（`docs/reports/t3/module/media.md` §8.2）：H.264 320×240 **973.2 µs CV 0.068%**、
  MJPEG 416.8 µs CV 4.652%、MPEG-4 209.8 µs CV 0.513%、VP8 593.9 µs CV 0.560%；
  ffmpeg CLI 对照 x264 **1.12×**、libvpx **0.37×**。
- 一致性：本轮分辨率/内容不同，耗时与 C 列同量级（64×48 111.77 µs vs 320×240 973.2 µs），
  无回退；未新增 bench 轮次（C 列 5 轮 CV 已达标，不重复造数）。
- 结论：**无回退、P1=0**。P3：1e5 帧压测仅单分辨率，未按后端分档给 CV。

## 缺陷闭环与判定

| 编号 | 级别 | 状态 | 证据 |
|---|---|---|---|
| D-2 非单调 pts → MJPEG/MPEG-4 第 2 帧 EPERM | P1 | **已关闭**（`ad01b3c`） | 修复：`frame_->pts = next_pts_++` + send 后 drain；`TestContinuousRandomFrames` 同实例随机 10 帧 MJPEG/MPEG-4 全过（PSNR 33.97/39.42 dB）；本轮 1e5 帧 + 4×1000 随机帧无 EPERM |
| P2-1 H.264 分辨率覆盖窄 | P2 | 记录 | §第 1 轮 |
| P2-2 1e5 帧固定 64×48 | P2 | 记录 | §第 1 轮 |
| P2-3 包内分辨率变化不重配 | P2 | 记录（文档化契约） | `video_codec.cpp:279-295` |
| P2-4 无畸形码流 fuzz | P2 | 记录（依赖 ffmpeg 自身健壮性） | §第 2 轮 |
| P3 压测单分辨率 | P3 | 记录 | §第 3 轮 |

**判定：编解码 D 维 3 轮完成，P0/P1=0（P1 D-2 已修并回归），无未闭 P1。**
复跑：`./.build-media-hi/media_test_video_codec` → `OK (4737 checks)`。
