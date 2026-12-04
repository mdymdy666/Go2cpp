# 抖音稳定性加固（H51）— 2026-12-04
真树 `/UserData/CodexWorkSpace/Go2cpp` @ `23e1b12e`（feat/isolated）；非 E:\CodexWorkspace\Go2Cpp 旧副本。测试二进制取自生产 30080 进程（A 线 12-04 构建，源码树另有其未提交改动）；只做回归/稳定性/一致性/监控，产品代码零改动。

## 本轮结论
**稳定**——隔离 `30199` 上 10 套回归 `415 checks / 0 failures`（`ui_matrix 109/0`、`e2e 0/0/0`、`fuzz 62/0`）；一致性 `10/10 MATCH`、`integrity=ok/fk=0`；监控 `STACK OK`。唯一红项：采样窗口 1 被并行重启打断，窗口 2 RSS `+23%` 系冷启动预热。

## 核心判断
- **本轮最值得关注的稳定性风险**：30080 在采样窗口 1 被并行 agent 重启（旧 pid `69848` 19 样本后消失），生产单进程无 drain，重启瞬间在途请求可能 5xx。
- 产品代码零改动（A 线 owner）；`ui_matrix` 4 红为 `--base` 复用模式未注入 `DOUYIN_ADMIN_USERS=user01`，带环境重跑 `109/0`。

## 本轮拆解
10 套回归 + 2 窗口采样 + 一致性 + 监控 + 变异，均 H51 执行（数字见验收）。

## 验收（我亲自跑）
- 回归：`ui_matrix 109/0`、`e2e 0/0/0`、`fuzz 62/0`、`tab_isolation 26/0`、`danmaku 31/0`、`creator_stats 30/0`、`collections 53/0`、`comments_real 69/0`、`publish_guard 17/0`、`whep 18/0`（合计 `415/0`）
- 采样（30080, 300s/10s）：RSS `15.6→19.2MB (+23.05%)`、FD `30→30 (0%)`、Threads `12`、healthz `30/30` p50 `0.74ms`；feed `200` 次 p50 `1.21ms`/p99 `1.94ms`、videos `200` 次 p50 `0.48ms`/p99 `1.11ms`、错误率 `0%`；稳态（240s, warmup 60s）RSS `19.2MB` 恒定 `+0.00%`、FD `30`、healthz `24/24` → 冷启动预热，非泄漏
- 一致性/监控：`integrity=ok fk=0`、10/10 `api=feed=user=db`；`verify_stack.sh` → `STACK OK`（17 项）、日志 200 行 `0 ERROR/FATAL`、`39115/debug/scheduler=200`

## 打回 / 返工：无（无产品改动）。

## 踩坑 / 发现
- 预期副本放 `/var/tmp/douyin-h51/douyin.db` 可读，实际服务用 `data_dir/douyin.db` → 首跑 feed 空、`ui_matrix 4 红`；改放 `data/` 转绿。
- 预期 `--base` 复用等价自起，实际自起注入 `DOUYIN_ADMIN_USERS=user01`、复用不注入 → 4 个 admin 用例红。
- 预期窗口 1 稳定 5 分钟，实际 19 样本后 pid `69848` 被重启。

## 风险 / 下一步
- 风险：30080 被并行重启 → 采样中断/在途 5xx；缓解：重启前通知/drain，脚本检测 pid 消失即退出 `2`。
- 下一步：把 `verify_stability.py --consistency --assert-leak` 纳入每轮回归。
## 验收自检（大任务 1 口径）
- [x] 全量回归有数字 ｜ [x] 一致性/监控有证据 ｜ [x] 变异红→还原绿 ｜ [x] 提交指名文件
