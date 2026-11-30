# P1-01 独立审查报告（判定：closed）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 审查 agent `74dce8b0`，2026-11-14 16:53。对象：commit `c74f5d9`（tunnel 握手 fatal 修复）。
> 真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `6e4a47b`（tunnel 代码与 `c74f5d9` 一致）。

## 1. 环境

- 独立 build `.build-f18-p1`，g++ 13.3，`-fsanitize=address,undefined`（`ldd` 确认 libasan/libubsan）；
- 命令：`ASAN_OPTIONS=detect_leaks=1:abort_on_error=1:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 ./go2cpp_tunnel_test`，**连跑 5 次**。

## 2. 结果（5/5）

- **rc=0，每次 `checks=5,500,459 failures=0`**；**无 ASan / UBSan / Leak 输出**；
- `5b` 用例每轮 5 次全部 `fatal=1 attempts=1 reconnects=0`；日志 `/tmp/f18-run-{1..5}.log`。

## 3. 变异验证（补 backtrace）

修复版 0/5 不复现、无 bt。**把 `c74f5d9` 恢复旧语义**（`fatal` 置 `m_running=false` + 旧 `Stop`）：

- **5/5 rc=134（core dumped）**；
- `gdb bt full` = **`TunnelClient::~TunnelClient` -> `std::thread::~thread` -> `std::terminate`**；
- **证明用例确实覆盖 core 根因**（不是「碰巧过了」）。

## 4. 进程级实跑

**错 token 时 tunnel-client 29ms 退出 rc=3**，日志：
「服务端拒绝注册（unauthorized）」「不重连；检查 token/协议版本/子域名」。

## 5. 三个审查问

**问 1（不误伤正常重连）**：`fatal` 仅 `kUnauthorized` / `kBadVersion` / 控制面 `kRejected`；
**数据面 `kRejected`（unknown tunnel 竞态）与 `kServerShutdown` 均可重试** -> **不误伤**。

**问 2（失败路径生命周期）**：`fatal` 只置 `m_fatal` 不动 `m_running`；`Stop` 完整路径 join、
析构调 `Stop`、`Emit` 锁内拷贝 handler 且线程已 join -> **无析构后调用，5 轮 ASan 无 UAF**。
次要：fatal 的 notify 未持 `m_state_mutex`（理论丢唤醒，靠 15s 超时兜底）；Stop 二次调用分支
join 前不 notify（当前仅 Stop 自身写 `m_running`，不可达）。

**问 3（可诊断）**：退出码 3 + 明确中文日志 + `Emit` 带 status/message，实测 29ms 可见。

## 6. 判定：**closed**

理由：token 错 **N=1 fatal**、**不再重连**、修复后 **5/5 无 core**，且**变异 5/5 复现旧 core**，
证明用例与根因对应。

## 7. 不阻塞建议（后续可选）

1. 补 `client_main` **rc=3 自动化用例**（当前是人工实跑）；
2. 把 `fatal` 的 **store + notify 放进锁内**（消除理论丢唤醒）。
