# 大任务 3（重做版）：按模块 × 三阶段（2026-11-17 起）

> **背景**：用户 2026-11-17 打回第一版——「我的要求是针对每一个模块的，大任务 3 太敷衍了」。
> 第一版只做了全局抽样（4 个性能热点、3 个示例），不符合「每个模块」的要求。
> 本版改为**31 个 src 模块逐个**完成三阶段，每模块一份报告、有独立证据。

## 一、对象：31 个模块（src/ 目录）

| # | 模块 | 对应 docs/modules | 备注 |
|---|---|---|---|
| 1 | app | app-framework.md | 应用层流框架（默认 OFF） |
| 2 | bento | bento-*.md（7 篇） | UDP 传输（默认 OFF） |
| 3 | bufio | io.md | 缓冲 IO |
| 4 | compress | infra-usage.md | gzip/CRC |
| 5 | concurrency | channel/fiber/scheduler/sync/timer/select-semantics | 核心 |
| 6 | config | config.md | 配置 |
| 7 | container | infra-usage.md | 容器 |
| 8 | debug | debug.md | 调试（默认 OFF） |
| 9 | distributed | distributed.md | 分布式 |
| 10 | encoding | infra-usage.md | 编码 |
| 11 | error | error-thread-fiber.md | 错误 |
| 12 | frame | frame-codec.md | 帧编解码 |
| 13 | hash | infra-usage.md | 哈希 |
| 14 | json | sse.md？/ storage 文档 | JSON（自研引擎） |
| 15 | logging | logging.md / ops-log-config.md | 日志 |
| 16 | math | infra-usage.md | 数学 |
| 17 | media | media-audio.md / webrtc-media.md | 媒体（默认 OFF） |
| 18 | metrics | metrics.md / metrics-prometheus.md | 指标 |
| 19 | net | p2p-nat-traversal.md 关联 | 网络模拟/工具 |
| 20 | network | network.md / http1/http2/tls/ws/sse | 网络核心 |
| 21 | os | os.md / portability.md | OS 抽象 |
| 22 | p2p | p2p-nat-traversal.md / ice-switchover.md | P2P |
| 23 | path | infra-usage.md | 路径 |
| 24 | platform | portability.md | 平台兼容 |
| 25 | rd_net | （rd_net 文档） | JinShan 兼容 |
| 26 | reflect | （reflect 文档） | 反射序列化 |
| 27 | relay | hub-lease.md / relay-pipe.md | Relay |
| 28 | rpc | rpc.md | RPC |
| 29 | storage | storage-*.md（5 篇） | KV/LevelDB/SQLite/ORM |
| 30 | tools | tools.md / go-api-compat.md | 工具 |
| 31 | tunnel | tunnel.md | 公网 tunnel |

## 二、每模块的三阶段模板（7 项，全部要有证据）

每模块产出 `docs/reports/t3/module/<module>.md`：

1. **默认配置**：该模块 CMake 开关 + 运行时 `Options/Config` 默认值 → 默认配置下可用能力；
2. **扩展性**：扩展点（接口/工厂/枚举/编译期分支）与「新增后端/类型需改几处」（file:line 计数）；
3. **性能**：该模块热点 + 基线（可跑：5 轮中位/CV/绑核；不可跑：写清理由与替代证据）；
4. **public API 面**：该模块 public 方法数 / tests-only / **逐个 private 候选判定**（保留/转 detail/删除）；
5. **用法演示**：tests 覆盖情况 + 新增 `examples/<module>/` 或文档代码块（可运行优先）；
6. **文档时效**：`docs/modules/*.md` 与代码一致性检查（函数名/默认值/示例），过期内容合并/修正；
7. **结论**：达标 / 已改进（含 commit）/ 明确不修理由。

## 三、轮次安排（每轮 2 模块，≤2 子 agent 并行）

| 批次 | 轮 | 模块 |
|---|---|---|
| B1 核心 | 1–2 | concurrency、network |
| B1 核心 | 3–4 | rpc、tunnel |
| B1 核心 | 5–6 | p2p、distributed |
| B1 核心 | 7–8 | storage、logging |
| B2 | 9–10 | debug、bento |
| B2 | 11–12 | media、app |
| B2 | 13–14 | json、frame |
| B2 | 15–16 | reflect、config |
| B2 | 17–18 | metrics、relay |
| B3 | 19–20 | os、platform |
| B3 | 21–22 | net、rd_net |
| B3 | 23–24 | tools、bufio |
| B3 | 25–26 | compress、encoding |
| B3 | 27–28 | hash、math |
| B3 | 29–30 | container、path |
| B3 | 31 | error（最后一个小模块） |
| 收尾 | 32–33 | 汇总报告 + Linux/Windows 全量回归 + F7 更新 |

**预算：33 轮 × 30 分钟 ≈ 16.5 小时**（含并行，实际墙钟约 8–10 小时）。

## 四、并行与所有权

- 每轮 2 个子 agent，各负责 1 个模块；文件所有权严格隔离（模块目录 + 自己的报告）；
- 子 agent 用独立 build（`.build-t3-<module>`）；不允许改其他模块代码；
- 子 agent 不 commit；父 agent 验收后指名提交；
- 每轮父 agent 更新 `10-progress.md` / `90-checkpoint.md`。

## 五、验收标准（每模块）

1. 报告 7 项齐全，**每项有证据**（file:line / 命令 / 数字 / commit）；缺证据标「未做 + 原因」；
2. 性能项：可跑模块必须有 5 轮基线（中位/CV/绑核），不可跑写明理由；
3. API 面：该模块 public 方法逐个判定（至少给出统计 + 候选清单）；
4. 示例：每个模块有可运行示例或明确「为何不适合示例」；
5. 文档：该模块 docs/modules 与代码一致（函数名/默认值/示例可编译性）；
6. 全模块完成后：33 轮收尾（汇总 + 双平台回归 + F7）。

## 六、与第一版的关系

- 第一版全局报告（t1-*/t2-*/t3-*）保留作为**跨模块参考**，但**不能替代**每模块报告；
- 第一版已做的示例（kv/logging/rpc）保留，模块报告中引用；
- 第一版打回原因与新版差异记录在本文件顶部，避免再犯。
