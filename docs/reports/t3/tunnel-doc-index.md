# tunnel 文档索引与一致性检查（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；`git log -1` = **621f116**（≥6573734；检查期间另一 agent 从 6573734 提交了 T-04）。只读 src/include/tests，只改 `docs/**`，未 commit。
> 另见 [module/tunnel.md](module/tunnel.md)（大任务 3 三阶段审查，`5086302`，历史；不在 `tunnel-*` 通配内，未计入 12 份）。

## 1. 文档清单（12 份 = 主文档 + 11 份）与定位

| # | 文档 | 定位 | 时点 |
|---|---|---|---|
| 1 | [tunnel.md](../../modules/tunnel.md) | **主文档**：生产前置 / 21 参数 / 协议 / 限制 / 压测 / 排障 / 安全 / 一键回归 | 现行（`621f116`） |
| 2 | [tunnel-quickstart.md](../../modules/tunnel-quickstart.md) | 零参数一条命令上手 + ngrok/frp 对照 | 现行 |
| 3 | [tunnel-deploy.md](../../modules/tunnel-deploy.md) | 生产部署：systemd / 容器 / nginx TLS 卸载 / 多租户 / 监控 / 升级 / 限制 | 现行 |
| 4 | [tunnel-audit.md](tunnel-audit.md) | 质量审查：2 个 P0（HEAD 流泄漏、max-streams 不一致）+ T-01..T-12 | 历史 `8269276` |
| 5 | [tunnel-stress.md](tunnel-stress.md) | 高并发独立压测 A/B/C（未 TLS） | 历史 `64c1cd5`+`8afe70` |
| 6 | [tunnel-stress-final.md](tunnel-stress-final.md) | 最终压测 A/B/C/D + TLS 基线（现行数字来源） | 历史 `d2773a1` |
| 7 | [tunnel-security.md](tunnel-security.md) | 安全 / 鉴权 / 生产就绪审查：4 个 P0 + S-01..S-11 | 历史 `b56ed59` |
| 8 | [tunnel-tls.md](tunnel-tls.md) | TLS 方案、Linux 实现、Windows 探测与 fail-closed、raw 禁用 | `d8f6574` + `7ca1d09` |
| 9 | [tunnel-before-after.md](tunnel-before-after.md) | 修复前后一页对比：6 修 + 1 部分 + 4 未修 | 历史 `0ad8c14` |
| 10 | [tunnel-doc-fixes.md](tunnel-doc-fixes.md) | 文档/证据矛盾 6 条 + 待更新（已加复核注） | 历史 `ff54470` |
| 11 | [tunnel-pair.md](tunnel-pair.md) | run_pair 配对启动器与三平台复跑（Linux/MinGW/MSVC） | 历史 `c178e32` |
| 12 | [tunnel-reply.md](tunnel-reply.md) | 对反馈方正式答复：已修 / 未修 / 建议用法 | 历史 `ca0407b` |

## 2. 链接矩阵（13 份文件：12 份 + 本索引）

| 入口 | 指向 | 结果 |
|---|---|---|
| [tunnel.md](../../modules/tunnel.md) 顶部 | quickstart / deploy / 9 份报告 / [INDEX](../../INDEX.md) | 本次新增，全部有效 |
| 三件套互链 | quickstart ↔ tunnel ↔ deploy（deploy/quickstart 链接本次补） | 有效 |
| 报告互链 / 无效链接 | 显式链接 34 条 + 反引号 `.md` 引用（2 处 `tunnel-{...}.md` 通配写法，非缺失） | **0 无效** |

## 3. 修复项（8 条，只改 docs；历史快照数字保留不修）

1. `modules/tunnel.md`：顶部加「相关文档」列表（quickstart/deploy/9 报告/INDEX）；HEAD `4954f97`→`621f116`。
2. `modules/tunnel-deploy.md`：HEAD `34b58f8`→`621f116`；补 quickstart 链接。
3. `modules/tunnel-quickstart.md`：顶部与 §3 补 deploy 链接。
4. `docs/INDEX.md`：模块表新增 tunnel 行（主文档 + quickstart + deploy）；`docs/README.md` 不存在，INDEX 是唯一手工索引，`INDEX.generated.md` 未手改。
5. `modules/tunnel.md` §0/§4/§5 与 `tunnel-deploy.md` §4/§7：T-04 从「未修/改造未提交」→ 已提交 `621f116` 协程模型（据提交说明 1000 并发 11-12 线程 / 70.3 MB、3000/3000、ctest 3/3；本索引未复跑）。
6. `reports/t3/tunnel-doc-fixes.md`：「待更新」2 项加已解决复核注（原文保留）。
7. `reports/t3/tunnel-pair.md`：`run_pair.py`「未提交」→ 已提交 `91371a5`。
8. `reports/t3/tunnel-tls.md`：「CLI/运维文档待补」→ 已补（`aa10aa9`/`6573734`）；8.1「未提交」→ 已提交 `7ca1d09`。
