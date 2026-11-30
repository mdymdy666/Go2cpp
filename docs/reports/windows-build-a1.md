# Windows 全量构建报告（A1 跨平台，2026-11-12）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 命令：robocopy 同步真树 → `E:\CodexWorkspace\Go2Cpp-sync`，再
> `cmake --build E:\CodexWorkspace\Go2Cpp-sync-build --config Release -- /m:8`（MSVC 14.44）。
> 原始日志：`/tmp/winbuild.log`（WSL）→ 本目录 `windows-build-a1.log`。

## 结论：**构建失败，103 处错误**

| 错误类型 | 数量 | 主因 |
|---|---|---|
| LNK2019（未解析外部符号） | **55** | media 音频工厂在 `_WIN32` 段未定义（`CreateAudioEncoder/Decoder`、`CreateAudioSink/CreateNullAudioSink`）；其余为测试引用未编入的符号 |
| C1083（找不到文件） | **26** | `tests/media/test_capture.cpp` 无条件 `#include <X11/Xlib.h>`；SDL2 头同理；CMake 未按平台裁剪 |
| C2059 / C2143（语法） | 7 + 6 | POSIX-only 头/宏在 MSVC 下的连带失败 |
| C3861 / C2039（未声明成员） | 4 + 2 | `setenv` 等 POSIX 函数（如 `tests/media/test_render.cpp:72/126`） |
| LNK1120 / C2513 | 1 + 1 | 链接汇总 / 声明冲突 |

## A1 判定

- **库主体可编译**（`go2cpp_error`/`go2cpp_bento_error` 等 lib 已产出）；
- **失败集中在 media 与 media 测试**：不是「没有能力位」，而是**编译期就没有平台裁剪**——
  这与 A1 的要求「所有模块在 Windows 真实工作或显式能力位 + 文档」不符；
- 另有 1 个 p2p P0（`transport.cpp` 的 `int m_fd` 截断 SOCKET）与 2 个 network P0（WSAPoll 快照/tickle），
  因本机无 Windows 运行环境，无法验证修复，均记 backlog。

## 修复计划（按 ROI）

1. **P0 media 平台裁剪**：`Go2CppMedia.cmake` 按 `WIN32` 排除 X11/SDL 测试与源；
   `audio.cpp` 的 `_WIN32` 段补全 4 个工厂（返回 nullptr + `kPlatformUnsupported`）或整体 `#if !defined(_WIN32)`；
2. **P1 POSIX 函数**：`setenv` → `_putenv_s`（项目已有 `SetEnv` 惯例）；`unistd.h`/`pthread.h` 用法逐文件换 `platform::`；
3. **P1 能力位**：`media::Capabilities` + `Probe()`（capture/encode/render/audio/h264/nvenc），
   禁止「默认合成源」静默成功；
4. **P2 文档**：`Go2CppMedia.cmake:24`「无 #if 保护」与实现不符等 4 处失真需修正。
