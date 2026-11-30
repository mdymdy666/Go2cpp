# tunnel 新特性回归测试（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，
> 验证 HEAD **`d9c613c`**（≥219b3d4；构建快照含 4f0b6c6 metrics 端点、T-04 协程、T-03 Spawn、session-id、TLS）。
> 构建 `.build-tuntest`（Ninja/Release/OpenSSL TLS ON）。新增用例在 `tests/tunnel/tunnel_features.inc`，
> 由 `test_tunnel.cpp` 在 `main` 前 include ⇒ **不改 `cmake/Go2CppTunnel.cmake`** 即进入既有 ctest 目标 `tunnel`。

## 1. 测试清单（命令 = ctest `tunnel`，除非另行标注）

| # | 特性 | 用例 | 断言 / 期望输出 |
|---|---|---|---|
| 1 | token | `TestAuth`、`TestCliTokenExitCodes` | 空 token `Start()`=false；`tunnel-server` 无 `--token` 退出码 **2**；错 token client 退出码 **3**（输出含 `拒绝注册`/`unauthorized`）；正确 token 公网 **200**、SIGTERM 退出 **0** |
| 2 | session-id | `TestSessionIdBinding` | 真实 client（data_conns=1）不触发 `明文 token 兼容路径`；`sha256(域‖token‖子域)` 前 16B hex 数据连接 `kOk`；篡改 1 字符→`kUnauthorized`+`invalid session binding`；空 token 同样拒绝 |
| 3 | 禁顶替 | `TestSubdomainAlreadyInUse` | 同名二次注册 ACK `kRejected` + `already in use`；原会话仍 online 且 `/shop/` **200**；事件含 `register rejected` |
| 4 | max-streams | `TestDefaultMaxStreamsUnified`、`TestMaxStreamsOverflow503` | `kDefaultMaxStreams==1024` 且 server/client/mux 同值；服务端上限 2 时第 3 条 **503** `at stream limit`；客户端上限 1 时第 2 条 **503** `too many concurrent streams` + `streams_rejected`+1；均为完整 HTTP 响应（非 RST） |
| 5 | 流泄漏 | `TestHeadKeepAliveNoLeak` | 50×HEAD 保持 30s：**50/50 200**；t=0/5/…/30s `streams_active` 恒 **0**（修复前恒 50） |
| 6 | Spawn 失败 | `TestSpawnFailureObservable`（Linux） | fork 子进程 `RLIMIT_NPROC` 卡线程数→公网 **503** `thread spawn failed`（5/5）；`go2cpp_tunnel_spawn_failures_total`=5；事件 5 条含 `spawn failed`（errno/active） |
| 7 | TLS | `python3 tests/tunnel/run_pair.py --build-dir .build-tuntest --tls`（脚本） | 自签证书 CN/SAN=127.0.0.1、`s_client` 校验 ok、明文探测被拒、公网 200 + 路由 404、rc=0 |

## 2. 覆盖矩阵

| 项 | ctest `tunnel` | 脚本 | 旧实现可红（变异证据） |
|---|---|---|---|
| token 必填/错 token | ✅ 库级 + CLI 退出码 | ✅（同一用例内 fork/exec） | ✅ 空 token 曾=无鉴权 |
| session-id 绑定 | ✅ | — | ✅ `session_bound=false` → 7 断言红 |
| 禁顶替 | ✅ | — | ✅ 旧「最新连接接管」 |
| max-streams 503/指标 | ✅ | — | ✅ 旧超限直接 `Close()` |
| HEAD 流泄漏 | ✅ | — | ✅ 关 HEAD 判定 → streams 恒 50、7 断言红 |
| Spawn 失败 | ✅（Linux） | — | ✅ 503 前置检查禁用 → 503 0/5、3 断言红 |
| TLS | — | ✅ run_pair --tls | ✅ TLS 前明文可连 |

## 3. 复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-tuntest -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
ninja -C .build-tuntest go2cpp_tunnel_test go2cpp_tunnel_api_test tunnel_server tunnel_client
ctest --test-dir .build-tuntest -R tunnel --output-on-failure      # 期望 2/2 passed
TUNNEL_TEST_ONLY_FEATURES=1 .build-tuntest/go2cpp_tunnel_test      # 新增用例独立复跑：checks=184 failures=0
python3 tests/tunnel/run_pair.py --build-dir .build-tuntest --tls  # 期望 PASS rc=0
```

## 4. 结果与边界（HEAD `d9c613c`，构建快照含 4f0b6c6）

- 新增用例：**184 checks / 0 failures**；全量 `go2cpp_tunnel_test`：**5,501,102 checks / 0 failures**。
- `ctest -R tunnel`：**2/2 passed**（`tunnel` 82.45 s + `tunnel_api` 0.05 s）；TLS 脚本 **PASS rc=0**。
- 变异（副本 worktree，已还原删除）：`4530831` 上 HEAD 判定→false ⇒ streams 恒 50（7 红）；`session_bound=false`
  ⇒ session-id 7 红；Spawn catch→`return true` ⇒ 3 红。`4eb7af2`（T-04 后）禁用 `ThreadCreationAvailable()`
  前置 503 ⇒ 503 0/5、metric/events 0（3 红）。
- 边界：Spawn 用例依赖 `RLIMIT_NPROC`（root/CAP_SYS_RESOURCE 环境自动 SKIP）；TLS 仅 Linux、走脚本不进 ctest；
  证书由 `run_pair.py --tls` 用 openssl 现生成（ctest 环境需 openssl）。
