# P2-04 独立审查报告（p2p 8 条旧 + 3 条新）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 审查者：接管 agent（2026-11-15）；分支 `feat/isolated`。
> 被测基线：`4fb922c`（审查起点）→ 修复后 HEAD `fe7b91e`。
> 独立 build：`.build-p204`（Ninja / Release / WSL，`GO2CPP_WITH_MEDIA=OFF`）。
> 触发原因：`2465baf` 的 4 文件改动是「被中断 agent 的遗留」，只验过
> `p2p_test_p2p 111/0`，未逐条核对；`dda27d7`（P2 第 1 批）也含 p2p 改动。
> **结论：P2-04 关闭。** 11 条逐条判定：8 条已修、2 条接受现状/设计选择
> （附理由）、1 条在审查中抓出新回归并已修（`75dd351`）。

## 1. 审查方法

1. 读 `2465baf`、`dda27d7` 的 p2p diff（`git show`），列出实际改了什么；
2. 对 11 条逐条定位到**当前 HEAD 的代码行**，按行为判断「仍存在 / 已修」，
   而不是信任提交信息；
3. 独立 build（不与任何其他 agent 共用）跑 p2p 全套 8 个测试，`p2p_test_stun`
   连跑 3 次；
4. 对失败项做**对照实验**：把可疑校验临时短路，确认触发条件后再修根因，
   避免「把测试改绿」。

## 2. 逐条判定（11 条）

| # | 子项（原文缩写） | 判定 | 证据 / 位置 |
|---|---|---|---|
| 1 | 端口 0 可进 targets | ✅ 已修 `dda27d7` | `AddRemoteCandidate` 过滤 `endpoint.port()==0`；`p2p_test_p2p` 的 `TestPortZeroAndOversizedFrame` 断言候选数不变 |
| 2 | IPv6 scope 不参与 `==`/Hash/ToString | ✅ 已修 `dda27d7` | `endpoint.cpp`：`==` 比 `sin6_scope_id`、`<` 加 scope、`Hash()` 混入 4 字节 scope、`AddressString()` 输出 `%scope`；测试断言 `fe80::1%3 != fe80::1%4` 且哈希不同 |
| 3 | 接收侧不校验 `kP2PMaxPayload` | ✅ 已修 `dda27d7` | `ParseFrame`：`declared > kP2PMaxPayload` 直接 false；测试用 2000 字节超限帧验证 `Recv()==0` 且 `dropped_packets` 增长 |
| 4 | TryDirect/STUN 响应不校验 source | ✅ 已修 `dda27d7` + **`75dd351`（审查中新修）** | `TryDirect` 请求 `:1842` / 成功响应 `:1888`、`TryRelay` `:1963`/`:1980` 均要求 `ContainsEndpoint(targets, source)`；`StunClient::Binding` `:246` 要求 `source == m_server`。**该改动引入了回归，见 §3** |
| 5 | keepalive 只在 Recv 驱动 | ✅ 已修 `2465baf` | `Send()` 也调 `MaybeSendKeepalive`（纯发送型应用可保活/发现静默）；`m_last_keepalive_ns` 用 CAS 防双发、`m_keepalive_sequence` 改原子；`Send` 用 `tx` 缓冲、`Recv` 用 `rx` 缓冲 |
| 6 | Connect 无锁读 `m_local_candidates` | ✅ 已修 `fe7b91e` | 原 `:550` 直接 `m_local_candidates.empty()`（写入方持 `m_mutex`）；改为持锁取「是否为空」快照后再决定 `GatherCandidates()` |
| 7 | `kRelayed` 仍发 ICE 探测 | ✅ 已修 `fe7b91e` | 原门控只有 `m_ice_active`（候选对 ≥2 即为 true）；加 `state == kConnected`，relayed 态不再发无消费方的 direct 探测 |
| 8 | 排序稳定但选路不约束 | ⚠️ **接受现状（设计选择）** | `TryDirect` 对全部 targets 并行发检查、先成功者胜；`SortEndpointsByRemotePriority` + `IcePair` 优先级只用于发送顺序/提名。串行化「按优先级逐对尝试」会线性拉长连接时间，且与 RFC 8445 的并行检查语义不符。建议在 P2 清单中改记为「设计选择，不修」 |
| 9 | `Release` 窗口内 `Send` 仍 true | ✅ 已修 `2465baf` | `turn_client.cpp Release()`：先 `m_allocated.store(false)` 再发 200ms Release 请求，窗口内 `SendTo` 返回 false |
| 10 | Request/RecvFrom 同 socket 互吞 | ✅ 接受现状 | 中继控制面调度点固定在 Recv 线程（`p2p_channel.cpp` 注释 `:696-701`：「别处调用会和这里的 RecvFrom 抢包」）；`MaybeRefreshRelay` 由 Recv 线程唯一驱动，未发现新的抢包点 |
| 11 | NAT 探测把 420 当 FullCone | ✅ 已修 `2465baf` | `stun_client.cpp` Test II/III 改为 `has_value() && klass == kSuccessResponse`；错误响应只写 detail（`收到错误响应 420`），不再判 FullCone |

## 3. 审查中抓到的回归（P2-04 副作用）

**现象**：`p2p_test_stun` 在 `4fb922c` 上 **1 failure / 3 次连跑全中**（确定性，非 flaky）：
`tests/p2p/test_stun.cpp:602: Symmetric 检测结果 PortRestrictedCone，期望 Symmetric`，
detail 显示 `Test IV 备用服务器无响应(STUN 请求超时（127.0.0.2:36994）)`。

**根因**：不是测试问题，是两处修复叠加后的语义冲突——
1. `dda27d7` 给 `StunClient::Binding` 加了 `source == m_server` 校验；
2. `StunServer` 对**普通 Binding** 固定用 `socket 0`（primary）回复（`response_index = 0`），
   而 `NatTypeDetector` 的 Test IV 会向 **alternate 地址**发普通 Binding。
   响应源是 primary → 被新校验丢弃 → Test IV 超时 → Symmetric 误判成
   PortRestrictedCone。这违反 RFC 5389 §7.3.1（响应必须从收到请求的地址/端口发出）。

**对照实验（证明触发条件）**：把 `source != m_server` 临时短路 → `p2p_test_stun`
3/3 通过（2294/2308/2271 checks，0 failures）；恢复校验后 1 failure 复现。
说明失败由「校验 + 服务器错误响应源」共同造成，不是环境噪声。

**修复**：`75dd351` 改 `stun_server.cpp`：普通 Binding 的 `response_index = socket_index`
（CHANGE-REQUEST 分支不变）。保留安全校验，服务器行为对齐 RFC。

## 4. 验证证据（独立 build `.build-p204`，HEAD `fe7b91e`）

| 测试 | 结果 |
|---|---|
| `p2p_test_p2p` | **111 checks / 0 failures**（修复前后各跑） |
| `p2p_test_stun` | **2283 checks / 0**（修复后；修复前 3/3 均为 1 failure） |
| `p2p_test_peer_validation` | rc=0（`[PASS] p2p peer validation`） |
| `p2p_test_ice_switchover` | **3920 checks / 0** |
| `p2p_test_turn_allocate` | **254 checks / 0** |
| `p2p_test_turn_permission` | **246 checks / 0** |
| `p2p_test_relay_refresh` | **46 checks / 0** |
| `p2p_test_tcp_punch` | **1 check / 0** |
| `p2p_test_stun` ×3（最终版） | 2327 / 2260 / 2321 checks，均 0 failures |

变异/对照：STUN 来源校验的短路对照（§3）；其余子项无独立变异测试（见 §5）。

## 5. 遗留与如实标注

1. **Windows 侧未验证**：本报告全部数字来自 WSL Release 构建。Windows 第十八轮
   （`.dsh_tmp/win_round18_keep.py`）在本报告写作时仍在运行，p2p 相关 exe 的结果
   以 `windows-test-run18.md` 为准；不得用 Linux 结论代替 Windows。
2. **三条改动没有新增单测**：keepalive 由 Send 驱动（#5）、STUN 来源校验（#4 的
   `Binding` 部分）、Release 窗口（#9）依赖既有用例与代码审查；若要求「每条修复
   有断言」，建议补 3 个用例（短，S）：
   - 纯 Send 不调 Recv 时 `keepalives_sent` 增长；
   - 伪造源地址的成功响应被丢弃；
   - `Release()` 并发窗口内 `SendTo` 返回 false。
3. **#8 选路不约束**：判定为设计选择，不修；已在 §2 写理由，建议同步到 backlog。
4. 审查只覆盖 p2p 模块与 `stun_server` 的响应源；P2-04 之外的 p2p 代码未再审。

## 6. 结论

- P2-04：**关闭**（11 条：9 条已修、2 条接受现状并写明理由）。
- 新增提交：`75dd351`（STUN 服务器响应源）、`fe7b91e`（Connect 加锁 + relayed 门控）。
- 下一步：更新 `docs/reports/backlog.md` 的 P2-04 状态；Windows 第十八轮结果并入 F7。
