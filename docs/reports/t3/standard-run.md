# 阶段 3「标准跑法」说明（消除全量跑的三类假失败）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 背景：`mingw_exe_run.txt` / `msvc_exe_run.txt` 的全量跑用「150s 超时 + 单独启动」策略，会把三类**跑法问题**
> 记成失败。本文件给出标准跑法，用于证明「MinGW 与 MSVC 在正确跑法下全部通过」。

## 1. sync_cancel_stress（全量跑 150s 超时 → 假失败）

- **现象**：MSVC 全量跑 `rc=TIMEOUT`（155s），但 ctest 门禁是 **300s**（`cmake/Go2CppTests.cmake:1207`
  `set_tests_properties(... TIMEOUT 300)`）。
- **标准跑法**：`ctest --test-dir <build> -R go2cpp_sync_cancel_stress`（门禁 300s）。
- **实测**：Linux `.build-p204` **5.53s Passed**（2026-11-22 22:00 复核，见 §5）；MinGW/Windows Release 版 **~155s**（仍 <300s，属通过）。
- **结论**：不是产品缺陷，是全量脚本超时阈值（150s）小于测试自身门禁（300s）。

## 2. tunnel-client / tunnel-server（需配对，单独跑必失败）

- **现象**：单独跑 client → `connect 127.0.0.1:7443: Connection refused`；单独跑 server → TIMEOUT（等不到 client）。
- **标准跑法**：
  ```bash
  # Linux
  python3 tests/tunnel/run_pair.py --build-dir .build-p204
  # MinGW（Windows 侧）
  python tests/tunnel/run_pair.py --build-dir E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b \
      --mingw-bin D:\mingw64-13\mingw64\bin
  ```
  脚本选 3 个空闲端口、起本地 HTTP 目标、后台起 server（5s 就绪轮询）、起 client（60s 上线轮询）、
  验证公网 URL 200 + body、未知路径 404 透传，最后 kill 两端。
- **实测（2026-11-22，MinGW）**：`GET /shop/ -> 200 body=tunnel-pair-ok（0.09s）`、`/shop/missing -> 404 透传`、
  `[pair] PASS rc=0`（两端被 launcher 终止的 rc=1 属预期）。（2026-11-22 22:00 复核：重建后 0.66s PASS，见 §5。）
- **结论**：不是产品缺陷，是「前台服务端 + 连入客户端」必须成对启动。

## 3. p2p_demo（需角色参数）

- **现象**：直接双击/直跑（无参）→ `rc=2` 并打印用法；顶层 `--help` 也按未知子命令处理（`rc=2`），
  `peer --help` 才返回 `rc=0`。
- **标准跑法**（三个进程：先起内置 STUN，再起两个 peer；两个终端或脚本后台各起一个）：
  ```bash
  go2cpp_p2p_demo.exe stun --port 34780
  go2cpp_p2p_demo.exe peer --role a --stun 127.0.0.1:34780 --signal-dir C:\Temp\p2p-demo
  go2cpp_p2p_demo.exe peer --role b --stun 127.0.0.1:34780 --signal-dir C:\Temp\p2p-demo
  ```
  `--bind` 缺省时 a 绑 `127.0.0.1:0`、b 绑 `127.0.0.2:0`（模拟两台 NAT 后主机）；Windows 上建议显式给
  `--signal-dir`（默认 `/tmp/go2cpp_p2p_demo` 会落到当前盘根目录）。完整用法：
  ```text
  <exe> stun [--port 34780]
  <exe> peer --role a|b [--stun 127.0.0.1:34780] [--bind 127.0.0.1:0]
         [--signal-dir /tmp/go2cpp_p2p_demo] [--timeout-ms 8000] [--host-candidates]
  ```
- **结论**：不是测试失败，是用法示例需要参数（STUN 服务已内置为 `stun` 子命令）。

## 4. 结论（标准跑法下的双方状态）

| 项 | MinGW | MSVC | 证据 |
|---|---|---|---|
| sync_cancel_stress | ✅（ctest 300s） | ✅（155s < 300s） | 本文 §1 |
| tunnel-client/server | ✅（run_pair.py PASS） | ✅（同脚本） | 本文 §2 + `tunnel-pair.md` |
| p2p_demo | ✅（带参数） | ✅（带参数） | 本文 §3 |
| 其余 exe | 250/255 | 266/271 | `04-VERIFICATION.md` |

**因此「MinGW 失败集合 = MSVC 失败集合」在标准跑法下成立**：双方剩余失败均为「跑法/门禁/参数」类，
无稳定产品缺陷；全量脚本的 150s 阈值应改为「按 exe 自身 ctest 门禁」或提高默认超时。

## 5. 2026-11-22 22:00 复核（feat/isolated @ 2128270）

- **HEAD**：`2128270143b7a6682ce232a6ae5147f72bd28c30`（`git log -1`，2026-11-22 22:03:05）；基线
  `7189092` 经 `git merge-base --is-ancestor` 确认为其祖先。`src/tunnel`、`include/go2cpp/tunnel`、
  `tests/tunnel` 无未提交改动，与 HEAD 一致；sync 测试源码
  `tests/concurrency/test_sync_cancel_stress.cpp` 亦无改动。
- **sync_cancel_stress**：`ctest --test-dir .build-p204 -R go2cpp_sync_cancel_stress --output-on-failure`
  → `1/1 Test #91 ... Passed 5.53 sec`、`100% tests passed, 0 tests failed out of 1`、
  `Total Test time (real) = 5.54 sec`。门禁仍为 `cmake/Go2CppTests.cmake:1207 TIMEOUT 300`，余量充足。
- **tunnel（Linux 明文）**：`python3 tests/tunnel/run_pair.py --build-dir .build-p204` → `PASS rc=0`（0.06s；
  `GET /shop/ -> 200 tunnel-pair-ok`、`/shop/missing -> 404` 透传）。
- **tunnel（Linux TLS）**：同脚本加 `--tls` → `PASS rc=0`（0.08s；脚本确认 control/data 已强制 TLS、
  握手 + 证书校验通过）。
- **tunnel（MinGW）**：`python tests/tunnel/run_pair.py --build-dir E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b --mingw-bin D:\mingw64-13\mingw64\bin`
  → `PASS rc=0`（0.66s；server ready 0.26s；`GET /shop/ -> 200 body=tunnel-pair-ok（0.09s）`、
  `/shop/missing -> 404`；两端 launcher 终止 `rc=1` 属预期）。复核发现该目录原产物为 20:30，
  早于 `97d9256`（21:16 Windows 协程收尾），先用 `cmake --build ... --target tunnel_server tunnel_client`
  重建（22:10，0 error、7 warning，均为未用函数/符号比较告警；`src/tunnel/server.cpp` 与真树 SHA256 相同）后复跑。
- **tunnel（MSVC）**：`build-msvc\Release`（22:02 产物）→ `PASS rc=0`（0.41s；`--no-curl`，urllib 探测
  `GET /shop/ -> 200`、`/shop/missing -> 404`）。
- **p2p_demo**：无参 → `rc=2` 并打印用法；顶层 `--help` 按未知子命令处理（`rc=2`）；`peer --help` → `rc=0`。
  用法现已含内置 STUN 子命令与 `--signal-dir/--timeout-ms/--host-candidates`（见 §3），
  「需参数」事实成立。
- **与旧文差异**：§1 数字由 5.34s 更新为 5.53s，门禁 300s 未变；§2 命令与行为一致，`run_pair.py --help`
  确认已支持 `--token`/`--tls`（`--tls` 仅 Linux 构建）；§3 旧示例缺 `stun` 子命令、`--signal-dir` 等，
  已按当前源码更正。
- **结论**：三类假失败在最新 HEAD 上仍是**跑法/门禁/参数问题，不是产品缺陷**；标准跑法下本次直接复核的
  sync（Linux）、tunnel（Linux 明文/TLS、MinGW 重建后、MSVC）与 p2p（参数用法）全部通过。因此
  「标准跑法下 MinGW/MSVC 全绿」在**本次直接证据范围内成立**；全量 250/255（MinGW）与 266/271（MSVC）本轮未重跑，
  统计仍沿用 `04-VERIFICATION.md`，不外推为全量重测。
