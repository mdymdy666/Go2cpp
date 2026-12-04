# douyin Windows 跨平台：构建与运行（2026-12-04）

> 结论：**douyin.exe 已在 Windows（MinGW GCC 13.2）实编并运行成功**（bento 线程池，`healthz=200`）。
> 限制：**Windows 上没有 GMP**（hook 仅 Linux），自动回退 bento。

## 一、依赖（一次性准备）

| 项 | 位置 | 说明 |
|---|---|---|
| CMake | `D:\Program Files\CMake\bin\cmake.exe` | 3.2x |
| **MinGW GCC 13.2** | `D:\mingw64-13\mingw64\bin\{gcc,g++,ar}.exe` | **必须 13.x**：GCC 8.1 的 `<charconv>` 缺浮点 `std::to_chars`，会挂 `src/json/writer.cpp:351` |
| Ninja | `D:\mingw64-13\mingw64\bin\ninja.exe` | |
| **sqlite3（Windows 静态库）** | `E:\CodexWorkspace\Go2Cpp-cross-deps\` | 见下方「编译 sqlite3」 |

### 编译 sqlite3（Windows）
```bat
:: 下载 https://www.sqlite.org/2024/sqlite-amalgamation-3460100.zip 解压到 %DEPS%
gcc -O2 -c sqlite3.c -o sqlite3-gcc13.o -DSQLITE_ENABLE_FTS5 -DSQLITE_THREADSAFE=1
ar rcs libsqlite3-gcc13.a sqlite3-gcc13.o
```
> 注意：必须用**与最终构建相同的编译器**（GCC 13）编译，否则 msvcrt/ucrt ABI 不一致。

## 二、构建

```bat
set DEPS=E:\CodexWorkspace\Go2Cpp-cross-deps
set SRC=E:\CodexWorkspace\Go2Cpp-cross

cmake -S %SRC% -B %SRC%\.build-win13 -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_C_COMPILER=D:\mingw64-13\mingw64\bin\gcc.exe ^
  -DCMAKE_CXX_COMPILER=D:\mingw64-13\mingw64\bin\g++.exe ^
  -DGO2CPP_WITH_BENTO=ON ^
  -DGO2CPP_BUILD_HOOK=OFF ^
  -DSQLITE3_INCLUDE_DIR=%DEPS%\sqlite-amalgamation-3460100 ^
  -DSQLITE3_LIBRARY=%DEPS%\libsqlite3-gcc13.a

cmake --build %SRC%\.build-win13 --target douyin -j8
```
期望输出（4 行 douyin 状态 + 链接）：
```
-- douyin: sqlite3 = <libsqlite3-gcc13.a>（include <amalgamation>）
-- douyin: Windows 无 hook interposition，GMP 连接层不参与构建（自动回退 bento）
-- douyin: HTTP 接线已启用（go2cpp_bento_http，默认 127.0.0.1:30080）
-- douyin: GMP HTTP 连接层跳过（go2cpp_network/go2cpp_runtime 不可用）
[114/114] Linking CXX executable user\modules\app\douyin\douyin.exe
```

## 三、运行（需要两个 DLL）

```bat
:: exe 依赖 libgo2cpp_hook.dll（Windows 恒建的空 stub：enabled()=false，系统调用直通）
:: 以及 MinGW 的 libwinpthread-1.dll——都复制到 exe 同目录
copy %SRC%\.build-win13\libgo2cpp_hook.dll %SRC%\.build-win13\user\modules\app\douyin\
copy D:\mingw64-13\mingw64\bin\libwinpthread-1.dll %SRC%\.build-win13\user\modules\app\douyin\

:: 配置（绝对路径）
:: host = 127.0.0.1 / port = 30091 / data_dir / schema_path / static_dir / workers = 8
douyin.exe --serve --bento --config win-run.ini
```
期望：`HTTP 连接层: bento（线程池）`、`HTTP 服务已启动: http://127.0.0.1:30091（API 109 条）`，`/healthz` 返回 200。

## 四、与 Linux 版的差异

| 能力 | Linux（生产） | Windows |
|---|---|---|
| HTTP 连接层 | **GMP**（Fiber + libc hook） | **bento 线程池**（回退） |
| 同步写法异步执行 | ✅（hook park） | ❌ |
| 阻塞区补位 M | ✅（sysmon） | ❌（线程池） |
| 存储 / API / 静态文件 / 直播（MediaMTX） | ✅ | ✅（同代码） |
| `/debug/scheduler` | ✅ GMP 指标 | 空 stub |

## 五、想恢复 Windows 的 GMP 需要什么（评估）

现有可复用件：
- `src/network/io_backend_wsa_poll.cpp`（**400 行**，WSAPoll 后端）+ `include/go2cpp/platform/**` 平台抽象；
- `hook_win32_stub.cpp` 已是「符号齐全、enabled=false」的骨架。

缺：**Windows 专用的 IAT Hook 层**（替换 `ws2_32!recv/send/connect/accept/WSAPoll` + `kernel32!ReadFile/WriteFile`），
以及把 `hook.cpp` 的 `cooperative_io` 等待逻辑抽成「平台等待接口」由 WSAPoll 实现。
**估计 2–4 周**，需引入 Detours/MinHook（MIT）。技术可行，不是「无解」。
