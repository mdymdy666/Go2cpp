# tunnel 配对启动器与三平台复跑（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`。
> 编写时 `git log -1` = `43fd0ce`（08:30，并发 agent 的 debug 测试告警修复）；本报告验证的二进制构建于
> `c178e32` + 本目录 3 处未提交修复（`src/logging/log.cpp`、`tests/math/test_math.cpp`、
> `user/modules/app/stream_demo/main.cpp`）。三平台增量构建均 **0 error**：
> Linux `.build-p204` 08:22（293 目标）、MinGW `build-mingw13b` 08:05 tunnel 目标（修复后再建 3 个测试目标）、
> MSVC `build-msvc` 08:22（全量增量）。
> 新增文件：`tests/tunnel/run_pair.py` 已提交 `91371a5`（后续 `0891cb9`/`0ad8c14` 继续更新）；本文件为复跑说明，无 cmake 改动。

## 1. 背景：为什么必须配对跑

`tunnel-server` 是**前台服务**（control 端口供客户端连入、public 端口供浏览器访问），
`tunnel-client` 启动后必须连上 server 才会上线。全量门禁单跑这两个 exe 的结果是确定的失败：

- `tunnel-client` rc=1：15s 内 `dial 127.0.0.1:7443` 失败（`mingw-msvc-final-verify.md` MSVC #10 / MinGW #4）；
- `tunnel-server` TIMEOUT：前台阻塞，150s 门禁到点被杀（同报告 MSVC #11 / MinGW #5）。

这是**环境依赖**，不是产品缺陷。`run_pair.py` 把这两条从「必红」变成可一键复跑的集成验证。

## 2. 脚本行为（`tests/tunnel/run_pair.py`）

按固定顺序执行，任一步失败即返回 1：

1. 选 3 个空闲端口（control / public / local），在 127.0.0.1 起本地 HTTP 目标：
   `/` → 200 + `tunnel-pair-ok`，其它路径 → 404（用于透传验证）；
2. 后台启动 `tunnel-server`（`--control-host/--public-host/--display-host 127.0.0.1` + 两个端口）；
3. 轮询 control 端口 TCP 连接，**最多 5s**（`--server-ready-timeout`，server 提前退出立即失败）；
4. 启动 `tunnel-client --server 127.0.0.1:<control> --local 127.0.0.1:<local> --subdomain shop`；
5. 轮询 `http://127.0.0.1:<public>/shop/`，**最多 60s**（`--client-timeout`）直到 200 且 body 匹配；
6. 请求 `/shop/missing`，要求本地 404 透传（验证服务端剥离子域名前缀）；
7. `finally` 收尾：client 先停、**server 最后 kill**；打印两端 rc 与日志尾部；
   Linux 下 SIGTERM 走优雅停止（rc=0），Windows 下 TerminateProcess（rc=1，见 §4）。

退出码：`0` = 配对成功；`1` = 配对失败；`2` = 参数/产物缺失。
验收判据是**脚本 rc=0 + 公网 URL 200 + 404 透传**，不是「两端进程 rc=0」。

## 3. 三平台实测（全部 rc=0）

| 平台 | 产物构建 | control 就绪 | client 上线 | 404 透传 | launcher rc | server/client rc |
|---|---|---|---|---|---|---|
| Linux `.build-p204` | 2026-11-22 08:22 | 0.05s | 0.01s | 404 | **0**（2/2 次） | **0 / 0**（SIGTERM 优雅） |
| MinGW `build-mingw13b` | 08:05 | 0.25s | 0.03s | 404 | **0**（2/2 次） | 1 / 1（TerminateProcess） |
| MSVC `build-msvc/Release` | 08:22 | 0.26–0.27s | 0.02–0.05s | 404 | **0**（6/6 次） | 1 / 1（TerminateProcess） |

Linux（真树 `.build-p204`，08:22 二进制）：

```text
[pair] server ready : control 59795 就绪（0.05s）
[pair] online       : GET http://127.0.0.1:60025/shop/ -> 200 body=tunnel-pair-ok（0.01s）
[pair] passthrough  : GET http://127.0.0.1:60025/shop/missing -> 404（本地 404 正确透传）
[pair] rc           : server=0（由 launcher 终止） client=0（由 launcher 终止）
[pair] PASS rc=0
# server 日志：shop 上线 ← … → 下线 → drain GOAWAY → server stopped
```

MinGW（`build-mingw13b`，server/client 08:05 产物）：

```text
[pair] server ready : control 55430 就绪（0.25s）
[pair] online       : GET http://127.0.0.1:55431/shop/ -> 200 body=tunnel-pair-ok（0.03s）
[pair] passthrough  : GET http://127.0.0.1:55431/shop/missing -> 404
[pair] rc           : server=1（由 launcher 终止） client=1（由 launcher 终止）
[pair] PASS rc=0
```

MSVC（`build-msvc/Release`，3 轮全绿；基线 3 轮同样全绿）：

```text
run1 0.27s/0.02s PASS    run2 0.26s/0.05s PASS    run3 0.27s/0.05s PASS
# 日志尾部可见 stderr 告警（不经 CRT 缓冲，终止后仍落盘）：
# go2cpp: GO2CPP_TUNNEL_SPLICE 已忽略——splice: unsupported platform (requires Linux)
```

## 4. Windows rc=1 与空日志的判读

Windows 没有 SIGTERM：`Popen.terminate()` 走 `TerminateProcess`，两端 C++ 进程来不及执行
`g_stop` 收尾路径，`rc=1` 是**预期值**，脚本如实记录。同理 MinGW 下 logger 的异步缓冲随进程
被丢弃，日志尾部可能为空——这不影响判据（HTTP 200 + 404 由 launcher 直接观测）。
MSVC 二进制的 `GO2CPP_TUNNEL_SPLICE` 告警走 stderr（无 CRT 缓冲），所以还能看到一行。
Linux 的 `SIGTERM` 由两端 `std::signal(SIGTERM, OnSignal)` 接住，main 循环退出后 rc=0。

## 5. cmake 集成（本轮未注册）

现有门禁是「逐个 exe 直跑」，且根 cmake / `cmake/Go2CppTunnel.cmake` 不在本轮文件所有权内，
故只落文档。若要挂 ctest，可在 tunnel 目标定义后加：

```cmake
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME tunnel_pair
           COMMAND ${Python3_EXECUTABLE}
                   ${PROJECT_SOURCE_DIR}/tests/tunnel/run_pair.py
                   --build-dir ${CMAKE_BINARY_DIR})
  set_tests_properties(tunnel_pair PROPERTIES TIMEOUT 90)
endif()
```

注意：Windows 多配置生成器的产物在 `Release/`，脚本的 `_find_exe` 已做子目录回退，无需额外参数。

## 6. 复跑命令

Linux（真树内）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake --build .build-p204 --target tunnel_server tunnel_client -j 8
python3 tests/tunnel/run_pair.py --build-dir .build-p204
```

MinGW / MSVC（Windows 侧）：真树在 WSL，Windows Python 读不到 `/UserData`，先把脚本拷到
Windows 可见目录（本轮用 `E:\CodexWorkspace\Go2Cpp\.dsh_tmp\run_pair.py`，sha256 与真树一致）：

```bash
# 真树在 WSL，Windows Python 读不到 /UserData：先拷到 Windows 可见目录
cp /UserData/CodexWorkSpace/Go2cpp/tests/tunnel/run_pair.py /mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/run_pair.py
```

```bat
"D:\Program Files\Python312\python.exe" E:\CodexWorkspace\Go2Cpp\.dsh_tmp\run_pair.py ^
    --build-dir E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b --mingw-bin D:\mingw64-13\mingw64\bin
"D:\Program Files\Python312\python.exe" E:\CodexWorkspace\Go2Cpp\.dsh_tmp\run_pair.py ^
    --build-dir E:\CodexWorkspace\Go2Cpp-sync\build-msvc
```

可调参数：`--server-ready-timeout`（默认 5s）、`--client-timeout`（默认 60s）、
`--control-port/--public-port/--local-port`（默认 0=自动）、`--keep-logs`（保留两端日志目录）。

## 7. 结论

- 三平台共 **10 次配对全部 launcher rc=0**（Linux 2、MinGW 2、MSVC 6），公网 200 与 404 透传均成立。
- 13 项 MSVC 清单中的 `tunnel-client` / `tunnel-server` 两项由「环境必红」转为可复跑、可判读的验证；
  单跑仍会失败，这是**调用方式**问题，门禁必须走本 launcher。
- 未改任何 cmake / 产品代码；脚本仅依赖 Python 3 标准库。
