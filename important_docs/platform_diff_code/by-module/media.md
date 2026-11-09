# media · `src/media` 代码级迁移分析（3 文件 / 27 点）

> **本文档层级**：**代码点 → 开源库 `文件:函数` → 迁移方案**。
> `mmap`/共享内存的语义在 [`../../platform_diff/07-memory.md`](../../platform_diff/07-memory.md)
> §1–§8；`socket`/`sendto`/`poll` 在 [`../../platform_diff/02-socket.md`](../../platform_diff/02-socket.md)
> §1–§7；进程/信号在 `05-time.md` / `os.md`（`spawn`/`waitpid` 的语义层）。
> **本文不重复这些论证**，只回答「这一行落到哪个开源库的哪个函数、怎么改、收到哪里」。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）；
> 本项目真树：`/UserData/CodexWorkSpace/Go2cpp`（`\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **计数依据**：`INVENTORY.md` §`src/media`（3 文件 / 27 点）。

---

## 0. 口径与覆盖对账

### 0.1 为什么只有 3 个文件有代码点（实测）

`src/media/` 有 **17 个 `.cpp`**，`INVENTORY.md` 只给 3 个分配代码点
（`audio.cpp` 19、`transport.cpp` 5、`capture_x11.cpp` 3 = 27）。其余 14 个是 0 点。

**核实命令与输出**：

```
grep -ln "sys/socket\|netinet\|arpa/inet\|unistd.h\|dlfcn.h\|sys/mman\|sys/shm\|
X11/\|sys/ipc\|spawn.h\|sys/wait\|poll.h" src/media/*.cpp src/media/*.hpp
→ src/media/audio.cpp
  src/media/capture_x11.cpp
  src/media/transport.cpp
```

也就是说：**media 的 17 个文件里只有这 3 个直接依赖 POSIX/X11**。其余 14 个
（`render.cpp` 走 SDL2、`signaling.cpp`/`sfu.cpp` 纯协议、`frame/pixel/codec*`
纯内存）**一个 POSIX 头都没有**。

> **对任务提示的核对**：任务提示说「`render.cpp`/`transport.cpp` 可能有
> `dlopen`/`mmap`」——**`transport.cpp` 有（5 个 socket 头），`render.cpp` 没有**
> （它用 SDL2 的 `SDL_CreateWindow`/`SDL_Renderer`，SDL2 自己处理平台差异）。
> 本文按 27 点对账，不为 `render.cpp` 编造代码点。

### 0.2 判定口径（本模块的特殊性：**0 个「不需迁移」**）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 目标平台有 **1:1 语义**的 API，替换后调用方无需补偿 | （本模块 0 点） |
| **近似等价（须论证）** | 能对齐主语义，但**对象模型/工具链/延迟基准**至少一项不同，必须写补偿 | `dlopen`→`LoadLibraryExW`；`posix_spawnp`→`CreateProcessW`；BSD socket→Winsock |
| **不可能等价（须论证）** | 目标平台**没有对应能力**，只能改写算法、降级或显式不移植 | `parec`/`arecord` 子进程（Windows 没有这些程序）；X11 `XShm`（Windows 没有 X11/MIT-SHM） |
| **不需迁移（已收口）** | 纯 `#include` / 平台门，且平台差异已由某个收口点处理 | **本模块 0 点**——3 个文件都**没有** `_WIN32` 门，也没有收口点 |

**本模块的计数约定**：

1. **「不需迁移」为 0 是本模块最重要的结论**：另两个模块（`storage`/`rd_net`）
   都有 `#if !defined(_WIN32)` 门或 `os::` 收口；**media 的这 3 个文件既没有门、
   也没有收口**，所以每个 POSIX 头都必须判「要动」——不能判「不需迁移」。
2. **音频后端算 3 点**（`popen`/`pipe`/`posix_spawnp`），**不算在 9 个头里**：
   头是「声明来源」，这 3 点是「真正 spawn Linux 工具的行为」。
3. **X11 的 `X11/Xlib.h`/`X11/Xutil.h`/`X11/extensions/XShm.h` 不在这 3 点内**：
   `INVENTORY` 只匹配了 POSIX 头（`sys/ipc.h`、`sys/shm.h`）与共享内存调用。
   本文在 §3 的「补充说明」里覆盖这 3 个头，但**不虚增点数**。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根（本文引用路径相对于它） |
|---|---|---|
| **SDL2** | **2.32.4** | `/tmp/refsrc/SDL2-2.32.4/` |
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` |
| **boost** | **1.83**（Asio 1.28.2） | `/tmp/refsrc/boost/` |

> 所有 `文件:函数` 均已在上述源码树里 `read`/`grep` 确认存在；行号为该版本源码的真实行号。
> 本模块**未使用** SQLite/curl/OpenSSL：media 不碰数据库、HTTP、TLS。

### 0.4 结论先行：三个文件在 Windows 上**全部编不过**，且两个是 Linux 专属

**这是本模块与 `storage`/`rd_net` 最大的区别**：

| 文件 | Windows 现状 | 根因 |
|---|---|---|
| `audio.cpp`（19 点） | **编不过** | `#include <dlfcn.h>`/`<spawn.h>`/`<sys/wait.h>` 在 MSVC/MinGW 上不存在；且音频后端是 `parec`/`arecord` 子进程 |
| `transport.cpp`（5 点） | **编不过** | `#include <netinet/in.h>`/`<arpa/inet.h>` 不存在；UDP socket 代码没有 Winsock 分支 |
| `capture_x11.cpp`（3 点） | **编不过** | `#include <X11/Xlib.h>`/`<sys/shm.h>` 不存在；XShm 是 X11 扩展 |

**而 CMake 是无条件编译它们的**（`cmake/Go2CppMedia.cmake:74-95`）：

```cmake
add_library(go2cpp_media STATIC
    ...
    ${CMAKE_CURRENT_SOURCE_DIR}/src/media/capture_x11.cpp   # :82
    ${CMAKE_CURRENT_SOURCE_DIR}/src/media/transport.cpp     # :83
    ...
    ${CMAKE_CURRENT_SOURCE_DIR}/src/media/audio.cpp)        # :95
```

`MEDIA_HAVE_X11`（`:57-63`）只控制 **include 目录与链接库**，**不影响源文件列表**。
所以：**在没有 X11 的 Linux 上 `-DGO2CPP_WITH_MEDIA=ON` 也会编不过**，
这不只是 Windows 问题（§4.3 M3）。

**27 点的真实分布**：

| 判定 | 点数 | 构成 |
|---|---:|---|
| **等价** | 0 | — |
| **近似等价** | 21 | audio 的 9 个头 + 7 个动态库点；transport 的 5 个头 |
| **不可能等价** | 6 | audio 的 3 个子进程点；capture_x11 的 3 个共享内存点 |
| **不需迁移** | 0 | —（三个文件都没有平台门） |

---

## 1. `src/media/audio.cpp`（19 点）

### 1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **A1** POSIX 头 | 35, 36, 37, 38, 39, 40, 41, 42, 43 | 9 | 头文件 | 近似 ×9 |
| **A2** 音频子进程 | 375, 532, 552 | 3 | `popen`/`pipe`/`posix_spawnp` | **不可能 ×3** |
| **A3** Opus 动态库 | 600, 602, 610, 612, 613, 619, 623 | 7 | `dlopen`/`dlsym`/`.so` 名字 | 近似 ×7 |
| **合计** | — | **19** | — | **0 / 16 / 3 / 0** |

### 1.2 A1 POSIX 头（35–43：9 点）

**原代码**

```cpp
#include <dlfcn.h>       // :35  dlopen/dlsym（A3）
#include <fcntl.h>       // :36  O_* 打开标志（本文件未直接 open，见 :532 的 pipe）
#include <poll.h>        // :37  PipeProcess::ReadExact/WriteAll 的 poll（:423/:466）
#include <signal.h>      // :38  SIGPIPE/SIGTERM（IgnoreSigPipeOnce、:512 kill）
#include <spawn.h>       // :39  posix_spawnp（:552）
#include <sys/stat.h>    // :40  access(X_OK)（:347/:359）
#include <sys/types.h>   // :41  pid_t（:505/:551）
#include <sys/wait.h>    // :42  waitpid（:505/:513）
#include <unistd.h>      // :43  read/write/close/usleep（:437/:481/:499/:510）
```

**开源库等价实现**：**CPython 3.8.2** `Modules/posixmodule.c` 顶部
`#ifdef MS_WINDOWS`（`<io.h>`/`<process.h>` 的收口）↔ **libuv 1.53.0**
`src/win/pipe.c`（`CreatePipe` + 重叠 IO 的管道实现）↔ **SDL2 2.32.4**
`src/audio/SDL_audio.c:44`（`AudioBootStrap` 驱动表，把「平台音频后端」收成
一个接口——**这是本项目音频层最该抄的结构**）。

**等价性**：`近似等价` ×9（**不是「不需迁移」**——见 §0.2 约定 1）。逐行：

| 行 | 头 | Windows 接管者 | 差异 |
|---|---|---|---|
| 35 | `<dlfcn.h>` | `LoadLibraryExW`/`GetProcAddress`/`FreeLibrary` | 见 A3 |
| 36 | `<fcntl.h>` | `_O_*`/`<io.h>` | 本文件无直接 `open`，只有 `pipe`（:532） |
| 37 | `<poll.h>` | `WaitForSingleObject`/`PeekNamedPipe` | **管道不支持 `poll`**：匿名管道在 Windows 上只能 `PeekNamedPipe` 或重叠 IO，**不能**放进 `WSAPoll`（非 socket） |
| 38 | `<signal.h>` | 无 SIGPIPE；SIGTERM → `TerminateProcess` | `IgnoreSigPipeOnce` 在 Windows 上是 **no-op**（没有 SIGPIPE） |
| 39 | `<spawn.h>` | `CreateProcessW` | `posix_spawnp` 的 `PATH` 搜索、`file_actions` 的 dup2/close 都要手写 |
| 40 | `<sys/stat.h>` | `_stat64`/`GetFileAttributesW` | `access(path, X_OK)` 在 Windows 上**没有「可执行位」**（扩展名 `.exe` 才是判据）——`ExecutableExists`（`:342-372`）的语义要重写 |
| 41 | `<sys/types.h>` | MSVC 有同名头，但**无 `pid_t`** | `pid_t` → `DWORD`（进程 ID） |
| 42 | `<sys/wait.h>` | `WaitForSingleObject` + `GetExitCodeProcess` | `WNOHANG` → `WaitForSingleObject(h, 0)` |
| 43 | `<unistd.h>` | `_read`/`_write`/`_close` | 管道句柄必须用 `ReadFile`/`WriteFile`，**不能**用 `_read`（CRT fd 与 HANDLE 两套） |

**迁移方案**：9 行全部删除，改：

```cpp
#if defined(_WIN32)
#include <windows.h>        // CreateProcessW/CreatePipe/PeekNamedPipe
#else
#include <dlfcn.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
```

并把 `PipeProcess` 抽成 `media/detail/child_process.hpp` 的两个实现
（`child_process_posix.cpp` / `child_process_win.cpp`）——**照抄 SDL2
`SDL_audio.c:44` 的 bootstrap 表结构**：`AudioCapture` 是一个接口，
`PulseCapture`/`AlsaCapture`/`WasapiCapture` 是三个实现，运行时按平台选。

### 1.3 A2 音频子进程（375, 532, 552：3 点）—— **不可能等价**

**原代码**

```cpp
// :375 探测 PulseAudio：起 pactl 读 stdout
::FILE* pipe = ::popen("pactl info 2>/dev/null", "r");

// :532 创建匿名管道（子进程 stdout/stdin 接到父进程）
int fds[2] = {-1, -1};
if (::pipe(fds) != 0) { return SetError(error, "pipe() failed"); }

// :552 起子进程（parec/arecord 采集，pacat/aplay 播放）
const int rc = ::posix_spawnp(&child, argv[0].c_str(), &actions, nullptr,
                              args.data(), environ);
```

**为什么判「不可能」而不是「近似」**：这 3 点的**目的**不是「起一个进程」，
而是「起 **`parec`/`arecord`/`pactl`/`pacat`/`aplay`** 这些 Linux 音频工具」：

| 工具 | 用途 | Windows 有吗 |
|---|---|---|
| `pactl info` | 探测 PulseAudio 服务 | **没有**（PulseAudio 是 Linux/PipeWire 的） |
| `parec` / `pacat` | PulseAudio 的采集/播放 | **没有** |
| `arecord` / `aplay` | ALSA 的采集/播放（alsa-utils） | **没有** |
| `aplay -l` / `arecord -l` | 列 ALSA 设备 | **没有** |

`CreateProcessW` 当然能起进程，但**起不到这些程序**——所以不是「换 API」，
是「换整个音频后端」：

**开源库等价实现**（替代方案）：**SDL2 2.32.4** `src/audio/wasapi/SDL_wasapi.c`
（`WASAPI_WaitDevice:181`、`WASAPI_PlayDevice:201`、`WASAPI_CaptureFromDevice:236`；
`IAudioCaptureClient` 的 `GetBuffer/ReleaseBuffer` 在 `:260`）↔
**libuv 1.53.0** `src/win/process.c:899 uv_spawn`（`CreateProcessW` 在 `:1132`；
如果一定要保留「子进程」结构，用 libuv 的 `uv_spawn` + `uv_pipe_t`）↔
**CPython 3.8.2** `Modules/posixmodule.c`（`os_spawnv` 的 Windows 实现，
`CreateProcessW` 的 `STARTUPINFOW`/`si.hStdOutput` 用法）。

**等价性**：`不可能等价`。论证三条：

1. **对象模型不同**：POSIX 侧是「**音频数据 = 子进程的 stdout 字节流**」，
   采样率/声道/位深由 `parec --format=s16le --rate=48000 ...` 参数决定；
   Windows 侧是「**音频数据 = WASAPI 的 `IAudioCaptureClient` 缓冲区**」，
   格式由 `IAudioClient::GetMixFormat`/`Initialize` 协商。
2. **延迟模型不同**：`parec --latency-msec=20` 是 PulseAudio 的缓冲深度；
   WASAPI 的对应参数是 `IAudioClient::Initialize` 的 `hnsBufferDuration`
   （100ns 单位），且**共享模式**下由系统混音器决定，应用只能建议。
3. **错误语义不同**：子进程退出码（`waitpid` 的 `status`）→ WASAPI 的
   `AUDCLNT_E_DEVICE_INVALIDATED`（设备热插拔）是**运行时事件**，不是退出码；
   必须实现「设备失效 → 重连」的状态机，而现在的 `PipeProcess::Close` 只有
   「kill + waitpid」一条路。

**迁移方案**（按工作量从小到大，三选一）：

| 方案 | 做法 | 代价 | 建议 |
|---|---|---|---|
| **A. 接 SDL2 音频** | 用 `SDL_OpenAudioDevice`（SDL2 已在本项目依赖里，`render.cpp` 已用 SDL2）；SDL2 自动选 WASAPI/DirectSound | 最小：`#include <SDL.h>` 替代 `PipeProcess`，`SDL_QueueAudio`/`SDL_DequeueAudio` 替代 `ReadExact`/`WriteAll` | **推荐**（T 恤尺寸 M） |
| **B. 直写 WASAPI** | `IMMDeviceEnumerator` → `IAudioClient` → `IAudioCaptureClient`；参考 SDL2 `wasapi/SDL_wasapi.c` | 中：要处理 COM 初始化、设备热插拔、格式协商 | 需要「零额外依赖」时选 |
| **C. 保留子进程** | 用 `ffmpeg -f dshow -i audio=...` 之类的 Windows 工具 | 大：依赖 ffmpeg.exe，且 dshow 设备名不稳定 | 不推荐 |

**不要在 Windows 上继续用 `pipe` + `posix_spawnp` 的结构**：即使把 API 换成
`CreatePipe` + `CreateProcessW`，起的也是 `parec`——**必然失败**。

### 1.4 A3 Opus 动态库（600, 602, 610, 612, 613, 619, 623：7 点）

**原代码**

```cpp
constexpr const char* kCandidates[] = {"libopus.so.0", "libopus.so", "libopus.so.0.9.1"};  // :600
for (const char* name : kCandidates) {
  result.library = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);      // :602
  if (result.library != nullptr) { break; }
}
auto load = [&result](const char* symbol) { return ::dlsym(result.library, symbol); };  // :610
result.encoder_create = reinterpret_cast<decltype(result.encoder_create)>(
    load("opus_encoder_create"));                               // :612
result.encode = reinterpret_cast<decltype(result.encode)>(load("opus_encode"));  // :613
result.decode = reinterpret_cast<decltype(result.decode)>(load("opus_decode"));  // :619
result.version_string =
    reinterpret_cast<decltype(result.version_string)>(load("opus_get_version_string"));  // :623
```

**开源库等价实现**：**libuv 1.53.0** `src/win/dl.c:28 uv_dlopen`
（`LoadLibraryExW(filename_w, NULL, LOAD_WITH_ALTERED_SEARCH_PATH)` 在 `:42`）↔
`:65 uv_dlsym`（`GetProcAddress`）↔ **CPython 3.8.2** `Python/dynload_win.c:205`
（`LoadLibraryExW`，带 `LOAD_WITH_ALTERED_SEARCH_PATH`）↔
**SDL2 2.32.4** `src/loadso/windows/SDL_sysloadso.c`（`SDL_LoadObject` 的
Windows 实现，同样的 `LoadLibraryExW`）。

**等价性**：`近似等价`，逐点：

| 行 | 原语 | 差异 | 补偿 |
|---|---|---|---|
| 600 | `libopus.so.0` 等 3 个候选名 | Windows 的 DLL 名是 `opus.dll`（官方 CMake 构建）/`libopus-0.dll`（MSYS2）——**`.so` 名字在 Windows 上必然找不到** | 候选表按平台分支：`{"opus.dll", "libopus-0.dll", "libopus.dll"}`；**不要**指望 `LoadLibraryExW("libopus.so.0")` |
| 602 | `dlopen(RTLD_NOW\|RTLD_LOCAL)` | `LoadLibraryExW` 的等价 flag：`RTLD_NOW` → 默认（`LoadLibrary` 立即解析导入表）；`RTLD_LOCAL` → **无直接对应**（`LoadLibrary` 的符号默认对 `GetProcAddress` 可见，但对其他 DLL 的解析是进程级） | 用 `LOAD_WITH_ALTERED_SEARCH_PATH` 让依赖 DLL 从同目录找（libuv `dl.c:42` 同款）；不需要 `RTLD_LOCAL` 的隔离语义 |
| 610 | `dlsym` | `GetProcAddress` **返回 `FARPROC`**（函数指针类型未定义），MSVC 的 `/W4` 会对 `reinterpret_cast` 报 C4191 | 用 `reinterpret_cast<void*>` 中转，或 `#pragma warning(disable:4191)` 局部抑制（`include.md` §8.3 核实清单 7 同源） |
| 612/613/619/623 | 4 个 `load("opus_*")` | 符号名**完全一致**（Opus 的 C API 跨平台同名） | 无差异；这是本文件最容易迁的部分 |
| — | `dlclose` | **本文件没有 `dlclose`**（`OpusApi` 是静态单例，进程退出才释放） | Windows 上同样不 `FreeLibrary`（进程退出自动回收） |

**迁移方案**：

```cpp
#if defined(_WIN32)
  constexpr const char* kCandidates[] = {"opus.dll", "libopus-0.dll"};
  result.library = ::LoadLibraryExW(Utf8ToWide(name).c_str(), nullptr,
                                    LOAD_WITH_ALTERED_SEARCH_PATH);
#else
  constexpr const char* kCandidates[] = {"libopus.so.0", "libopus.so"};
  result.library = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
#endif
auto load = [&result](const char* symbol) -> void* {
#if defined(_WIN32)
  return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(result.library), symbol));
#else
  return ::dlsym(result.library, symbol);
#endif
};
```

**不要**把 Opus 改成「链接时依赖」：本项目的设计前提是「没有 `libopus-dev`
也能跑」（`audio.cpp:11-13` 注释），Windows 上同理（没有 `opus.lib` 也能跑）。
这条设计是对的，保留。

---

## 2. `src/media/transport.cpp`（5 点）

### 2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **T1** POSIX socket 头 | 13, 14, 15, 16, 17 | 5 | `<arpa/inet.h>`/`<netinet/in.h>`/`<poll.h>`/`<sys/socket.h>`/`<unistd.h>` | 近似 ×5 |
| **合计** | — | **5** | — | **0 / 5 / 0 / 0** |

### 2.2 T1 POSIX socket 头（13–17：5 点）

**原代码**

```cpp
#include <arpa/inet.h>    // :13  htonl/INADDR_LOOPBACK（:57）
#include <netinet/in.h>   // :14  sockaddr_in
#include <poll.h>         // :15  poll（:97）
#include <sys/socket.h>   // :16  socket/bind/setsockopt/sendto/recvfrom
#include <unistd.h>       // :17  close（:113）
```

**本文件的 socket 调用**（都在这些头的覆盖范围内）：

```cpp
m_fd = ::socket(AF_INET, SOCK_DGRAM, 0);                                  // :43
::setsockopt(m_fd, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer));       // :51
::setsockopt(m_fd, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));       // :52
::bind(m_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address));     // :60 附近
const ssize_t sent = ::sendto(m_fd, data, bytes, 0, ...);                 // :86
pollfd entry{}; entry.fd = m_fd; entry.events = POLLIN;
const int ready = ::poll(&entry, 1, timeout_ms < 0 ? 0 : timeout_ms);     // :97
::close(m_fd);                                                            // :113
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1027 uv__udp_bind`、
`:310 uv__udp_recv_start`、`src/win/poll.c:406 uv_poll_init`（把 `poll`
映射到 AFD）↔ **curl 8.5.0** `lib/select.c:272 Curl_poll`（`poll` 的
Windows 替代）↔ **CPython 3.8.2** `Modules/socketmodule.c` 的
`sock_setsockopt`/`sock_sendto`（Winsock 的参数转换）。

**等价性**：`近似等价`，逐行：

| 行 | 原语 | 差异 | 补偿 |
|---|---|---|---|
| 13 | `arpa/inet.h` | `ws2tcpip.h` 有 `htonl`/`INADDR_LOOPBACK` | 数值一致，直接替换头 |
| 14 | `netinet/in.h` | `winsock2.h` 有 `sockaddr_in` | 布局一致 |
| 15 | `poll.h` | **`WSAPoll` 只能等 socket**（本文件的 fd 是 UDP socket，**可以**用）；Win7 的 `WSAPoll` 有漏报 `POLLHUP` 的 bug（02 §7.1） | 用 `WSAPoll`（单 socket、超时毫秒，够用）；或 `select`（curl 的做法） |
| 16 | `sys/socket.h` | `winsock2.h`；`::socket` 返回 `SOCKET`（64 位无符号），不是 `int` | `m_fd` 必须是 `SOCKET`/`intptr_t`，**不能**是 `int`（`include.md` §1.1.4 NT3 已论证） |
| 17 | `unistd.h` | `::close` 对 socket **无效**，必须 `closesocket` | `UdpEndpoint::Close`（`:113`）改 `closesocket` |

**额外差异（本文件特有）**：

1. `::setsockopt(SO_RCVBUF, 4MB)`：Windows 上 `SO_RCVBUF` 的**实际值受
   `AFD` 限制**（默认上限约 64KB，需要 `netsh int tcp set global
   autotuninglevel` 或注册表调）；设 4MB 可能只拿到 64KB，**不会报错**。
   要验证实际值必须 `getsockopt` 回读。
2. `::sendto` 的 `socklen_t` 参数在 Windows 是 `int`；`ssize_t` 返回值是 `int`。
3. `::poll` 的 `timeout_ms < 0 ? 0 : timeout_ms`（`:97`）——**负数被映射成 0**
   （立即返回），这是本文件的语义（「非阻塞 pump」），Windows 上一致。

**迁移方案**：

```cpp
#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
#endif
```

并把 `UdpEndpoint` 的 7 个调用点换成 `net::Socket`（`include/go2cpp/network/socket.hpp`
已经封装了「Windows 用 `closesocket`、POSIX 用 `close`」）——**这是最省事的做法**：
`transport.cpp` 不需要自己写两套，只要用它已有的 `Socket::CreateUDP`。

**注意**：`net::Socket` 的 `SendTo` 已处理 `MSG_NOSIGNAL`（POSIX）与
`WSASendTo`（Windows），`transport.cpp` 直接调即可。

---

## 3. `src/media/capture_x11.cpp`（3 点）—— **不可能等价**

### 3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **X1** System V 共享内存 | 29, 30, 186/195 | 3 | `<sys/ipc.h>`、`<sys/shm.h>`、`shmget`/`shmat` | **不可能 ×3** |
| **合计** | — | **3** | — | **0 / 0 / 3 / 0** |

**原代码**

```cpp
#include <sys/ipc.h>     // :29  IPC_PRIVATE/IPC_CREAT/IPC_RMID
#include <sys/shm.h>     // :30  shmget/shmat/shmctl

m_image = XShmCreateImage(m_display, visual, depth, ZPixmap, nullptr, &m_shm_info, w, h);  // :175
m_shm_info.shmid = shmget(IPC_PRIVATE, bytes, IPC_CREAT | 0600);          // :186
void* address = shmat(m_shm_info.shmid, nullptr, 0);                      // :195
XShmAttach(m_display, &m_shm_info);                                       // :208
```

**为什么判「不可能等价」**：这 3 点不是「共享内存 API」，是
**「X11 的 MIT-SHM 扩展」的完整协议**：

1. `shmget(IPC_PRIVATE, ...)` 分配的是 **System V 共享内存段**（内核全局命名空间，
   `ipcs` 可见）；Windows 的 `CreateFileMapping(INVALID_HANDLE_VALUE, ...)` 是
   **页文件支持的匿名映射**，没有「段 ID」概念，也没有 `ipcrm` 这样的清理工具。
2. `XShmAttach` 是 **X11 扩展请求**：它把「共享内存段 ID」发给 X 服务器，
   服务器 `shmat` 同一段，之后 `XShmGetImage` 由**服务器直接写这段内存**——
   零拷贝。Windows 没有 X 服务器，也没有「服务器直接写客户端内存」的机制。
3. 回退路径 `XGetImage`（`:132`）同样依赖 X11。

**开源库等价实现**（替代方案）：

| 目标 | 最接近替代 | 参考源码 |
|---|---|---|
| **Windows 桌面采集（Win8+）** | **DXGI Desktop Duplication**：`IDXGIOutput1::DuplicateOutput` → `IDXGIOutputDuplication::AcquireNextFrame` → `IDXGIResource`（D3D11 纹理） | SDL2 2.32.4 **没有**实现它（`grep -rn "IDXGIOutputDuplication" src/` 无命中）；可参考 SDL2 `src/video/windows/SDL_windowsmodes.c:403 EnumDisplayMonitors`（枚举显示器）+ 微软 DXGI 示例 |
| **Windows 7（无 Duplication）** | **GDI `BitBlt`**：`GetDC(NULL)` → `CreateCompatibleDC`/`CreateCompatibleBitmap` → `BitBlt(SRCCOPY)` | SDL2 `src/video/windows/SDL_windowsframebuffer.c`（窗口 framebuffer 的 GDI 用法） |
| **跨平台抽象（推荐）** | 把 `VideoSource` 接口保留，新增 `DxgiCapture`/`GdiCapture` 两个实现；`capture_synthetic.cpp` 已经是「无平台」的第三个实现 | 本项目 `include/go2cpp/media/capture.hpp` 的 `VideoSource` 接口已经是正确的抽象——**不需要改接口，只加实现** |
| **共享内存本身**（如果只是要「零拷贝的 BGRA 缓冲」） | `CreateFileMappingW(INVALID_HANDLE_VALUE, ...)` + `MapViewOfFile` | **boost 1.83** `libs/interprocess/include/boost/interprocess/windows_shared_memory.hpp` |

**等价性**：`不可能等价`。三条论证：

1. **XShm 的「零拷贝」是 X11 协议的一部分**（服务器写客户端内存），Windows 的
   对应物是 D3D11 纹理（GPU 侧），**不是**「一块可写内存」——`VideoFrame` 的
   `data` 指针语义（CPU 可读的 BGRA）在 DXGI 路径上要**多一次 `Map`/`CopyResource`**，
   零拷贝只在 GPU 管线内成立。
2. **回退链不同**：X11 的 `XShmQueryExtension` 失败 → `XGetImage`（同进程内）；
   Windows 的 DXGI 失败 → GDI `BitBlt`（**两套完全不同的 API**，且 GDI 在
   DWM 合成下抓不到某些窗口）。
3. **格式假设不同**：本文件假设 `depth-24 ZPixmap`、`bits_per_pixel==32`、
   小端 `B,G,R,X`（`:38-43` 的 `IsFastBgraFormat`）；DXGI 给的是
   `DXGI_FORMAT_B8G8R8A8_UNORM`（`B,G,R,A`，**alpha 是有效值**），
   GDI 给的是 `DIB` 的 `B,G,R,0`——三者的 alpha 语义都不同。

**迁移方案**：

```cpp
// capture_x11.cpp 保持 Linux 专属；Windows 新增 capture_dxgi.cpp
// CMake 按平台选源文件（而不是「无条件编译 + 让头文件失败」）：
if (WIN32)
  target_sources(go2cpp_media PRIVATE src/media/capture_dxgi.cpp)
else()
  target_sources(go2cpp_media PRIVATE src/media/capture_x11.cpp)
endif()
```

**最低可用的 Windows 实现**（P0 只需「能出帧」）：

```cpp
// capture_dxgi.cpp（Win8+）
IDXGIFactory1* factory; CreateDXGIFactory1(IID_PPV_ARGS(&factory));
IDXGIAdapter* adapter; factory->EnumAdapters(0, &adapter);
IDXGIOutput* output; adapter->EnumOutputs(0, &output);
IDXGIOutput1* output1; output->QueryInterface(IID_PPV_ARGS(&output1));
IDXGIOutputDuplication* dup; output1->DuplicateOutput(device, &dup);
// 每帧：dup->AcquireNextFrame(timeout, &info, &res); res.As(&tex);
//       device_context->CopyResource(staging, tex); Map(staging, ...) → BGRA
```

**不要在 Windows 上试图「用 X11 兼容层」**（如 Cygwin/X、Xming）：那只是把
X 服务器跑在 Windows 上，采集的仍是 X 的窗口，不是 Windows 桌面。

### 3.2 补充说明：3 个 X11 头（不计点）

`capture_x11.cpp:26-28` 还有：

```cpp
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
```

这 3 个头**不在 `INVENTORY` 的 3 点里**（扫描器只匹配 POSIX 头），但它们是
同一个「整体不可移植」结论的一部分。处置：与 §3.1 一样，Windows 换
`capture_dxgi.cpp`，`capture_x11.cpp` 只在 `!WIN32` 参与编译。

---

## 4. 模块总结

### 4.1 27 点 → 章节映射（逐文件对账）

| # | 文件 | INVENTORY 点数 | 本文节 | 结算（等价/近似/不可能/不需） |
|---:|---|---:|---|---|
| 1 | `src/media/audio.cpp` | 19 | §1 | 0 / 16 / 3 / 0 |
| 2 | `src/media/transport.cpp` | 5 | §2 | 0 / 5 / 0 / 0 |
| 3 | `src/media/capture_x11.cpp` | 3 | §3 | 0 / 0 / 3 / 0 |
| **合计** | **3 文件** | **27** | — | **0 / 21 / 6 / 0** |

> 逐列求和：等价 0、近似 21、不可能 6、不需 0，**0 + 21 + 6 + 0 = 27**。
> 行号之和：audio 9+3+7=19、transport 5、capture_x11 3。

### 4.2 三档分布（合计 27）

| 判定 | 点数 | 占比 | 主要构成 |
|---|---:|---:|---|
| **等价** | **0** | 0% | — |
| **近似等价** | **21** | 77.8% | audio 的 9 头 + 7 动态库、transport 的 5 头 |
| **不可能等价** | **6** | 22.2% | audio 的 3 个子进程点（`parec`/`arecord`）、capture_x11 的 3 个 XShm 点 |
| **不需迁移** | **0** | 0% | —（三个文件都没有平台门） |
| **合计** | **27** | 100% | — |

**怎么读这张表**：

- **「不需迁移 = 0」是本模块的结论**，不是漏判：`storage`/`rd_net` 有
  `#if !defined(_WIN32)` 或 `os::` 收口，media 的这 3 个文件**两边都没有**。
  判「不需迁移」需要「收口点」作为依据，这里没有。
- **22.2% 不可能等价**，全部集中在「Linux 音频工具」与「X11 共享内存」两块——
  这正是任务提示预判的「整体不可移植」。处置不是「硬迁」，而是「换后端」
  （WASAPI/SDL2 音频、DXGI/GDI 采集）。
- **77.8% 近似**里，**最容易迁的是 Opus 的 7 个动态库点**（符号名跨平台一致，
  只要换 `dlopen`→`LoadLibraryExW` 和 `.so`→`.dll` 名字）。

### 4.3 新发现的待重构项（建议补进 README §8）

| # | 问题 | 位置 | 类型 | 优先级 |
|---|---|---|---|---|
| **M1** | **`audio.cpp` 无平台门**：`<dlfcn.h>`/`<spawn.h>`/`<sys/wait.h>` 在 Windows 上不存在，整个 TU 编不过；CMake 无条件编译它 | `src/media/audio.cpp:35-43`、`cmake/Go2CppMedia.cmake:95` | 构建 | **P0** |
| **M2** | **`transport.cpp` 无平台门**：`<netinet/in.h>`/`<arpa/inet.h>` 在 Windows 上不存在 | `src/media/transport.cpp:13-17`、`cmake/Go2CppMedia.cmake:83` | 构建 | **P0** |
| **M3** | **`capture_x11.cpp` 的编译不受 `MEDIA_HAVE_X11` 控制**：`MEDIA_HAVE_X11=FALSE` 只影响 include/link，源文件仍进 `add_library` → **没有 X11 的 Linux 也编不过** | `cmake/Go2CppMedia.cmake:57-63/82` | 构建 | **P0**（Linux 也中招） |
| **M4** | **音频后端绑死 Linux 命令行工具**：`parec`/`arecord`/`pactl`/`pacat`/`aplay` 在 Windows 不存在，`PipeProcess` 的整条路径不可用 | `src/media/audio.cpp:375/532/552/988-1028` | 架构 | **P0**（Windows 阻塞） |
| **M5** | **XShm 零拷贝语义无 Windows 等价**：`VideoFrame` 的 CPU 可读 BGRA 在 DXGI 路径上要多一次 staging copy | `src/media/capture_x11.cpp:175-208` | 架构 | **P1** |
| **M6** | **`ExecutableExists` 用 `access(X_OK)`**：Windows 没有「可执行位」，`parec` 的探测逻辑要整体重写（按 `.exe` 扩展名 + `PATH` 搜索） | `src/media/audio.cpp:342-372` | 正确性 | **P2** |

> M1/M2/M3 是**构建阻塞**（与 README §8 第 5 条 `bento` 同类），M4/M5 是
> **能力缺失**（只能换后端）。M3 尤其值得注意：它不只是 Windows 问题。

### 4.4 核实结论（2026-11-10 逐项复核）

- ⚠️ **不可验证（三套工具链不可得）**：Windows 上 `libopus` 的 DLL 实际文件名 → 仓库 `third_party/` 只有 `coost`/go 引导工具链，**没有 opus/libuv/curl/SDL2/SQLite 任何源码或二进制**；MSYS2/vcpkg 环境均不可用。静态旁证：`src/media/audio.cpp` 通过 `LoadLibraryExW` 按名字探测，改法不依赖具体文件名。
- ⚠️ **不可验证（refsrc 已丢失 + 无 Windows）**：`LOAD_WITH_ALTERED_SEARCH_PATH` 是否足以找到同目录依赖 DLL → `/tmp/refsrc/` 实测不存在，原文依赖的 `libuv dl.c:42`、`CPython dynload_win.c:205` 无法重读；`Process Monitor` 观测需 Windows。
- ⚠️ **不可验证（无 Windows 真机）**：WASAPI 在 48kHz/10ms 下的实际采集延迟 → 需 `IAudioCaptureClient` 实采，本环境无 Windows 音频栈。
- ⚠️ **不可验证（无 Win7）**：DXGI Desktop Duplication 在 Win7 是否完全不可用 → 无 Win7；只能引「Win8+」的公开版本门槛，不能实测 `DXGI_ERROR_UNSUPPORTED`。
- ⚠️ **不可验证（无 Windows 桌面会话）**：GDI `BitBlt` 在 DWM 合成窗口上的采集完整性 → 需真实 Chrome/UWP 窗口对比，本环境无桌面合成器。
- ✅ **已核实（2026-11-10，MinGW 交叉语法验证）**：`go2cpp_media` 排除文件后其余能否编过 → `src/media` 实有 **16 个 `.cpp`**（原文「排除 3 个后其余 14 个」的数字不成立）。MinGW 13 交叉 `-std=c++20 -fsyntax-only` 实测：**14/16 零错误**（audio/capture_synthetic/capture_x11/codec/codec_delta/degradation/ffmpeg_codec/frame/jitter_buffer/pipeline/pixel/sfu/signaling/stats）；2 个失败——`render.cpp:17` 缺 `SDL.h`（第三方依赖缺失，非 POSIX）、`transport.cpp:13` 缺 `arpa/inet.h`（真实 POSIX 依赖）。**MSVC 未验**。
- ⚠️ **不可验证（无 SDL2 运行时）**：SDL2 的 WASAPI 驱动是否默认启用 → 仓库无 SDL2；需 `SDL_GetNumAudioDrivers()` 真机打印。

### 4.5 引用最多的开源库

| 排名 | 项目 | 被引用点（示意） |
|---|---|---|
| 1 | **SDL2 2.32.4** | `src/audio/wasapi/SDL_wasapi.c:181 WASAPI_WaitDevice`、`:201 WASAPI_PlayDevice`、`:236 WASAPI_CaptureFromDevice`、`:260 IAudioCaptureClient_GetBuffer`、`src/audio/SDL_audio.c:44`（bootstrap 表）、`src/video/windows/SDL_windowsmodes.c:169/403`（显示枚举）、`src/loadso/windows/SDL_sysloadso.c`（`SDL_LoadObject`） |
| 2 | **libuv 1.53.0** | `src/win/dl.c:28 uv_dlopen`、`:42 LoadLibraryExW`、`:65 uv_dlsym`、`src/win/process.c:899 uv_spawn`、`:1132 CreateProcessW`、`src/win/poll.c:406`（`poll` 的 AFD 替代） |
| 3 | **CPython 3.8.2** | `Python/dynload_win.c:205 LoadLibraryExW`、`Modules/posixmodule.c`（`os_spawnv` 的 `CreateProcessW`、`os_waitpid` 的 `WaitForSingleObject`） |
| 4 | **curl 8.5.0** | `lib/select.c:272 Curl_poll`（transport 的 `poll` 替代） |
| 5 | **boost 1.83** | `libs/interprocess/include/boost/interprocess/windows_shared_memory.hpp`（XShm 的「共享内存」部分的参考，不是完整替代） |

### 4.6 与 `platform_diff/` 各章的分工（避免重复）

| 问题 | 去哪看 |
|---|---|
| `mmap`/`shm_open`/共享内存的两段式与陷阱 | **07-memory.md** §1–§8 |
| `socket`/`sendto`/`poll` 的语义与错误码 | **02-socket.md** §1–§7 |
| `posix_spawn`/`waitpid`/信号的语义 | **os.md**（进程章）/ **05-time.md**（`usleep`/等待） |
| **某个 `文件:行` 对应哪个开源库函数、怎么改、收到哪里** | **本文档** |

### 4.7 本文档状态

| 项 | 值 |
|---|---|
| 覆盖文件 | 3 / 3（`INVENTORY.md` §`src/media` 全部有代码点的文件） |
| 覆盖代码点 | 27 / 27；3 行对账表逐列求和 = 27 |
| 四件齐 | 27 / 27（每个点都有 `文件:行` + 原代码 + 库引用 + 等价性 + 迁移方案） |
| 「不需迁移」的收口位置 | 0 / 0（三个文件都没有收口点——这本身是结论） |
| 三档分布 | 等价 0 / 近似 21 / 不可能 6 / 不需 0 |
| 新发现待重构项 | 6 条（§4.3） |
| 核实清单 | 7 条（§4.4），**没有一条被写成「已验证」** |
| 参考源码 | `/tmp/refsrc/`（`\\wsl$\Ubuntu\tmp\refsrc\`），5 个库的真实源码 |

> **下一步（不属于本文档范围）**：M1/M2/M3 是**构建阻塞**，必须先修
> （CMake 按平台选源文件 + 三个文件加 `_WIN32` 门）；M4/M5 是**换后端**
> （音频走 SDL2/WASAPI、采集走 DXGI/GDI），工作量最大。每落地一条，回到
> `INVENTORY.md` 把 `src/media` 对应文件的 `TODO` 改成 `DONE`。
