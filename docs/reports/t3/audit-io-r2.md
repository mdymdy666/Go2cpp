# io 审计 R2（标准对照）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 标准：`docs/reports/t3/ACCEPTANCE-TEMPLATE.md` 8 节 + 安全 6 项；对照物 `docs/reports/t3/module/io.md`（缺失）。

## 8 节对照

| 节 | 状态 | 证据 |
|---|---|---|
| ①缺陷清单 P0-P3 | **缺失** | `module/io.md` 不存在，无 P 分级台账 |
| ②默认配置 | 缺失 | io 无独立 CMake 开关，随 network 编译；无报告记录默认后端/条带数 |
| ③扩展性 | 缺失 | 扩展点为 `IOBackend`/`IOBackendFactory`，无「新增后端需改几处」量化 |
| ④性能+安全优化 | 缺失 | 无 io 专属 bench |
| ⑤public API 覆盖矩阵 | 缺失 | `network/io.hpp` 约 15 个公开类型（IOManager、DescriptorToken/Guard、WaitResult/Status/Request/Any/Many、DebugSnapshot），无逐 API→测试 file:line |
| ⑥安全审计 6 项 | 缺失 | 整数溢出/生命周期/UB/资源/并发/错误处理无逐项结论 |
| ⑦用法+文档时效 | 缺失 | 无 |
| ⑧结论 | 缺失 | — |

## 安全 6 项（本轮抽查）

| 项 | 结论 | 证据 |
|---|---|---|
| 1 整数溢出 | 未见新问题 | `Capture` 代际自增跳过 0（io.cpp:288-291） |
| 2 生命周期 | 递归锁 + 弱引用注册表 | io.hpp:84-90；io.cpp:262-269 |
| 3 并发 | 64 条带递归锁；close_registry 独立 mutex | io.cpp:205-230、3636-3663 |
| 4 错误处理 | 无 assert/abort，错误码返回 | grep assert/abort 0 命中 |
| 5 资源 | token 表有界、backend 槽已知泄漏 | 见 R1 I1/I4 |
| 6 时序 | 未核 | wait_many 回滚未读 |

## 结论

io 不满足 D 阶段「8 节 + 安全 6 项」验收：**模块报告缺失**，API 覆盖矩阵为 0。建议补 `module/io.md`，或明确并入 `module/network.md`（二者 API 重叠）。
