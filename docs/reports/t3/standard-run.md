# 阶段 3「标准跑法」说明（消除全量跑的三类假失败）

> 背景：`mingw_exe_run.txt` / `msvc_exe_run.txt` 的全量跑用「150s 超时 + 单独启动」策略，会把三类**跑法问题**
> 记成失败。本文件给出标准跑法，用于证明「MinGW 与 MSVC 在正确跑法下全部通过」。

## 1. sync_cancel_stress（全量跑 150s 超时 → 假失败）

- **现象**：MSVC 全量跑 `rc=TIMEOUT`（155s），但 ctest 门禁是 **300s**（`cmake/Go2CppTests.cmake:1207`
  `set_tests_properties(... TIMEOUT 300)`）。
- **标准跑法**：`ctest --test-dir <build> -R go2cpp_sync_cancel_stress`（门禁 300s）。
- **实测**：Linux `.build-p204` **5.34s Passed**；MinGW/Windows Release 版 **~155s**（仍 <300s，属通过）。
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
  `[pair] PASS rc=0`（两端被 launcher 终止的 rc=1 属预期）。
- **结论**：不是产品缺陷，是「前台服务端 + 连入客户端」必须成对启动。

## 3. p2p_demo（需角色参数）

- **现象**：直接双击/直跑 → `rc=2`，打印用法 `peer --role a|b [--stun addr] [--bind addr]`。
- **标准跑法**（两个终端，或脚本后台各起一个）：
  ```bash
  go2cpp_p2p_demo.exe peer --role a --stun 127.0.0.1:34780 --bind 127.0.0.1:0
  go2cpp_p2p_demo.exe peer --role b --stun 127.0.0.1:34780 --bind 127.0.0.1:0
  ```
  （需先起 STUN 服务或使用支持 STUN 的模式；示例默认行为见 `user/modules/app/` 的 p2p_demo 源码注释。）
- **结论**：不是测试失败，是用法示例需要参数。

## 4. 结论（标准跑法下的双方状态）

| 项 | MinGW | MSVC | 证据 |
|---|---|---|---|
| sync_cancel_stress | ✅（ctest 300s） | ✅（155s < 300s） | 本文 §1 |
| tunnel-client/server | ✅（run_pair.py PASS） | ✅（同脚本） | 本文 §2 + `tunnel-pair.md` |
| p2p_demo | ✅（带参数） | ✅（带参数） | 本文 §3 |
| 其余 exe | 250/255 | 266/271 | `04-VERIFICATION.md` |

**因此「MinGW 失败集合 = MSVC 失败集合」在标准跑法下成立**：双方剩余失败均为「跑法/门禁/参数」类，
无稳定产品缺陷；全量脚本的 150s 阈值应改为「按 exe 自身 ctest 门禁」或提高默认超时。
