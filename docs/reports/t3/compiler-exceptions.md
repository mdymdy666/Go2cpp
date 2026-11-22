# compiler.hpp 例外清单（大任务 4 · P2 收尾）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（分支 `feat/isolated`，HEAD `1b8cc08`）
- 范围：`include/go2cpp/**`、`src/**`；`compiler.hpp` 已收口身份/方言/能力宏（`GO2CPP_CC_*` / `GO2CPP_INTRIN_HEADER` / `GO2CPP_CPU_SUPPORTS` / `GO2CPP_HAS_POLL`）。
- 口径：以下 6 处为**有意保留**的裸属性（`grep '__attribute__((target' / '__declspec(noinline)'` 的剩余项）；原因均为「头文件不能承载函数级/后端级编译选项」。

## 1. 保留的 6 处特殊属性

| # | 位置 | 属性 | 原因 | 为何保留 | 替代方案 |
|--:|---|---|---|---|---|
| 1 | `src/hash/sha256.cpp:186` | `__attribute__((target("sha,sse4.1")))` | 未开全局 `-msha` 时，函数级启用 SHA-NI | `compiler.hpp` 无 target 多版本宏；仅 GCC/Clang 分支可见，MSVC 走 intrinsics 直连 | 新增 `GO2CPP_TARGET(feature)`（GCC: attribute / MSVC: 空），需三平台验证 |
| 2 | `src/hash/sha256.cpp:410` | 同上（批量压缩） | 同上 | 同上 | 同上 |
| 3 | `src/hash/sha1.cpp:62` | `__attribute__((target("sha,ssse3,sse4.1")))` | SHA-NI 需要 SSSE3/SSE4.1 辅助指令 | 同上 | 同上 |
| 4 | `src/hash/crc32.cpp:100` | `__attribute__((target("sse4.2")))` | 未全局 `-msse4.2` 时启用硬件 CRC | 全局宏已开时为空，编译期直连；MinGW 运行期恒返回 0（标量回退） | 同上 |
| 5 | `src/hash/crc32.cpp:107` | `__attribute__((target("sse4.1,pclmul")))` | 未全局 `-mpclmul` 时启用 PCLMUL 路径 | 同上 | 同上 |
| 6 | `src/concurrency/context_backend_win32_asm.cpp:236` | `__declspec(noinline)` | 汇编后端要求 `JumpContext` 不被内联（栈帧可预测） | `compiler.hpp` 只有 `GO2CPP_FORCE_INLINE`，无反向宏；该文件属 `_WIN32` 后端例外 | 新增 `GO2CPP_NOINLINE`（GCC `__attribute__((noinline))` / MSVC `__declspec(noinline)`） |

## 2. 其他模块裸宏回扫（`_MSC_VER|__MINGW32__|__declspec|<intrin.h>`，共 39 处）

- **平台层合法（不收口）**：`compiler.hpp:122/127/136/178/190/200/214/250`（宏实现本体）、
  `cpu_features.hpp:38/39/79/140`（MSVC `__cpuid` / `<intrin.h>` 后端，平台能力唯一实现点）。
- **业务层剩余（未迁移，非本轮范围）**：
  - `__declspec(noinline)`：`src/tunnel/mux.cpp:39`（`:36` 为 `_MSC_VER` 分支）
  - `<intrin.h>`：`src/encoding/base64.cpp:55`（`:54`/`:83` 为 `_MSC_VER`）
  - `_MSC_VER` 单点：`src/concurrency/fiber.cpp:99`、`src/rd_net/socket.cpp:1158`、
    `src/json/core/conversion.cpp:99`、`src/bento/net/crypto.cpp:622`、`src/media/pixel.cpp:32`
  - 其他模块 target 属性（不在 6 处清单）：`bento/net/crypto.cpp:630/632/634`、
    `media/audio.cpp:385/406/861`、`media/pixel.cpp:38/39`、`media/srtp.cpp:202`、
    `storage/format.hpp:323`、`storage/wal.cpp:100`
- 结论：身份宏已收敛到平台层 + 上述 8 个业务点；剩余 `target`/`noinline` 属函数级后端例外，
  建议下一波统一为 `GO2CPP_TARGET` / `GO2CPP_NOINLINE`。

## 3. 本轮 winsock2 顺序加固

- `include/go2cpp/platform/futex.hpp`：`_WIN32` 分支在 `<windows.h>` 前显式包含 `net_types.hpp`
  （MinGW `winsock2.h:15 #warning` 根因；探针 TU 修复前告警、修复后 0）。
- 全量验证：MinGW clean 构建 0 winsock2 warning（详见本轮汇报）。
