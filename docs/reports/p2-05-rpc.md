# P2-05 rpc：Wait 超时误报修复（2026-11-15）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 来源：L34 rpc A4 第 1 轮转 backlog 的 5 条 P2（Wait 竞态 / 错误文本覆写 /
> 重复 call_id / trace 未升版本 / args 映射）。错误文本覆写已由 `4895cbf` 修复；
> 本轮处理「Wait 超时竞态」。

## 1. 缺陷定位

`Connection::Wait`（`src/rpc/client.cpp`）有两条等待路径：
- **自读模式**（`m_caller_read`）：`PumpUntil` 返回 `timed_out=true` 后直接
  `FinishTimedOutCall` + `kDeadlineExceeded`；
- **共享读线程**：`cv.wait_for` 返回 false 后直接判超时。

两条路径在判超时前**都没有复查 `state->done`**。终止时刻与响应落地可能同时发生
（自读模式的 PumpUntil 下一轮之前、或 `wait_for` 的谓词边界），此时调用方会看到
`kDeadlineExceeded`，而响应其实已经成功落地。

**排除的假设**：`HandleResponse`（762-802）与 `FinishTimedOutCall`（333-347）都在
`state->mutex` 下检查/设置 `done`，终态先到者胜——**状态不会被互相覆盖**，所以
原摘要若指「状态覆盖」，不成立。

## 2. 修复

两条路径在超时分支返回前、持 `state->mutex` 复查 `done`；命中则返回
`state->status`（真实结果），未命中才 `FinishTimedOutCall` + 超时。

## 3. 验证

| 测试 | 结果 |
|---|---|
| `go2cpp_rpc_protocol_test` | **142 checks / 0 failures** |
| `go2cpp_rpc_stream_test` | **1457 checks / 0 failures** |
| `go2cpp_rpc_test` | **121 checks / 0 failures**（p50 99.5µs / p99 202.3µs） |

## 4. 未做（如实）

1. **没有新增时序用例**：该竞态窗口（响应落地与超时判定同一时刻）无法确定性
   构造——需要注入假 `Transport` 精确控制 `WaitReadable` 返回 0 与响应帧落地的
   先后，属下一轮 M 任务；
2. **变异验证未做**：无新用例可让它变红，按「跑不出来写未测 + 原因」处理；
3. **重复 call_id 无代码证据**：`NextId()` 是 uint64 `fetch_add`、连接内单调；
   `HandleResponse` 只接受 pending 表内 id。原 A4 摘要缺少代码细节，需要找原审查
   记录或补「服务端回填错误 call_id」负例；
4. **trace 未升版本 / args 映射**两条未动。

## 5. 结论

- P2-05：**部分闭环**——「Wait 超时误报」已修并回归通过；其余 3 条（重复
  call_id、trace 版本、args 映射）未完成，如实保留。

## 6. 剩余 3 条闭环（2026-11-16，rpc 子任务）

### 6.1 重复 call_id → 已修（真实缺陷，`a1951dd`）

审查发现：`HandlePong` 对**任意** pending id 置 `Ok()`——伪服务端（或串线的 Pong）
可以用一个真实 call_id 提前完成 unary 调用（payload 为空 → 调用方解码失败），并把
随后到达的真正 Response 当迟到响应丢弃。

修复：`CallState` 新增 `ping_wait`（只有 `Client::Ping` 置位，写入发生在
`RegisterPending` 之前，经等待表锁发布）；`HandlePong` 只完成 `ping_wait` 条目，
且**不摘除**普通调用条目。

`NextId`/`m_pending`/`HandleResponse` 审查结论：id 单调不复用（uint64）、pending
覆盖仅 2^64 次调用后可达、未知 id 已丢弃——**未改**。

### 6.2 trace 未升版本 → 不升（文档补充 `a1951dd`）

结论：帧层 version 是严格相等校验（不等即 `kBadVersion` 断连，无降级）；trace 是
`kFlagTrace` 置位才追加的**可选尾部**，不置位时与 v1 字节流完全一致。升 2 会让
「旧客户端 → 新服务端」也断连；保持 1 时旧→新兼容、新→旧在 `DecodeRequest`
尾随字节检查处 fail-closed。已在 `protocol.hpp` 补 flags 位表与版本策略说明。

### 6.3 args 映射 → 无缺陷，补测试（`a1951dd`）

审查：varint 长度前缀 + 子 Buffer 恰好读完 + 尾随拒绝 + 整型范围检查，未发现
丢失/错位/截断。补测试：空 args（Noop/协议层）、1 MiB 大 args、嵌套类型
（int32/int64 边界、uint8 255、bool、空字段）。

### 6.4 验收与变异

主 build（`.build-p204`）复核：protocol **206/0**、stream **1457/0**、rpc **159/0**
（基线 142/1457/121，新增 64+38 checks）。
子任务侧变异：pong 变异去掉 `ping_wait` 检查 → rpc 4 FAIL；trace 变异不读尾部 →
protocol 7 FAIL；arglen 变异破坏长度前缀 → RpcError abort；三者还原后全绿。

## 7. P2-05 最终状态：**关闭**

| 条目 | 状态 |
|---|---|
| Wait 超时误报 | ✅ `7ed7461`（两条等待路径复查 done） |
| 错误文本覆写 | ✅ `4895cbf`（此前已修） |
| 重复 call_id（Pong 漏洞） | ✅ `a1951dd` |
| trace 未升版本 | ✅ 不升（策略文档化） |
| args 映射 | ✅ 无缺陷 + 边界测试 |
