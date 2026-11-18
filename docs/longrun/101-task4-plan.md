# 大任务 4：大任务 3 的延续与彻底收尾（2026-11-18 起）

> 用户指示：任务 3 验收仍存在问题的部分**修正和复查**；代码要求与任务 3 一致；
> **完全收尾，所有问题自行解决上报**（不留待办）。

## 一、问题来源（任务 3 遗留）

| 台账 | 内容 |
|---|---|
| `docs/reports/t3/ISSUES-LEDGER.md` | **36 条**正确性/安全问题（P0/需修 6、P1 11、P2 12、P3 7）+ 10 项性能问题 |
| `docs/reports/t3/TODO-INDUSTRIAL.md` | **16 个早期模块**待补 3 节（正确性/逐 API 矩阵/安全）+ 5 个跨模块缺口（L6 变异/Windows/性能基线/示例/缺陷修复） |
| Windows 回归 | rd_net 补测 POSIX 头导致构建失败（已修 de5d55f，待重跑确认） |

## 二、阶段与批次

### 阶段 A：P0/P1 修复批次（最高优先，允许改 src）

| 批 | 问题 | 模块 | 要求 |
|---|---|---|---|
| A1 | relay_lease_90s 定时器异常（88.42s 提前结束/>40min 挂起）；relay 时间点加法溢出 UB | relay | 定位根因 + 修 + 测试 + 变异（修坏→红→还原→绿） |
| A2 | metrics 越界读×2（Histogram/BucketQuantile）+ Attach 裸 this UAF | metrics | 加长度校验 + 生命周期契约（weak_ptr 或文档+断言）+ 测试 |
| A3 | CsvReader 自定义分隔符失效（硬编码 ','） | encoding | 修 3 处 + 补测试（含 `;` 分隔符） |
| A4 | error code.hpp:216 有符号溢出 UB + error.hpp:771 静态析构顺序 UAF | error | 修 + 测试（ASan 验证 UAF 修复） |
| A5 | container Map 默认拷贝后 Get 悬垂（ASan 实证） | container | 删除拷贝或改 shared 语义 + 测试 |
| A6 | rd_net 2 P1：AttachProtocol 顺序静默失效、回调内 Attach 的 Slot& UAF | rd_net | 修 + 测试（修复后原断言翻转） |
| A7 | path EvalSymlinks 可逃出根；platform Windows size_t→int 截断；bufio Scanner 静默截断；tools bytes 越界读；os shm 2 P2；media 示例链接失败 | path/platform/bufio/tools/os/media | 逐个修 + 测试 |

### 阶段 B：16 个早期模块补 3 节（正确性/逐 API 矩阵/安全审计）

concurrency/network/tunnel/rpc/distributed/p2p/storage/logging/debug/bento/media/app/json/frame/reflect/config
——每模块：正确性缺陷清单（P 级）+ 逐 API 覆盖矩阵（缺失补测，目标 100%，装置缺失写明）+ 安全审计 6 项。

### 阶段 C：跨模块缺口

1. **L6 变异**：每模块至少 1 条「改坏→红→还原→绿」（优先 A 批修复项）；
2. **Windows 全量**：rd_net 修复后重跑 123 exe（目标 122 有效）；
3. **性能基线**：补 network ws/sse/http2、config、storage persistence、p2p 中继、debug 端到端；
4. **示例**：p2p/distributed/debug/bento/config/reflect 的示例或明确理由。

### 阶段 D：收尾

1. Linux 全量 + Windows 全量回归；
2. F7 报告更新（任务 4 收尾段）；
3. 更新 ISSUES-LEDGER（全部关闭或写明不修理由）；
4. 停定时任务。

## 三、每轮规则（继承任务 3）

- 修复类：允许改 `src/<module>` + `include/go2cpp/<module>` + `tests/<module>`；必须**测试 + 变异**；
- 补节类：只读 src；补测写 `tests/<module>`；
- 每轮 ≥2 子 agent（用户要求加大并发，可 4–7 个并行，文件所有权按模块隔离）；
- 每轮更新 `10-progress.md` / `90-checkpoint.md`；指名提交；
- 证据标准：file:line / 命令 / 数字 / commit；禁止把失败写成通过。

## 四、完成判据

1. ISSUES-LEDGER 36 条：每条「已修（commit+测试+变异）」或「明确不修理由」；
2. TODO-INDUSTRIAL 16 模块 3 节补齐 + 5 个跨模块缺口关闭或写理由；
3. Linux 全量 + Windows 全量（122 有效）绿；
4. F7 更新；定时任务停。
