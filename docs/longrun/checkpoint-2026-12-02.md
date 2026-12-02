# 恢复检查点（2026-12-02 11:1x）

> 用途：会话中断后恢复的入口。基线 HEAD `64bf16f4`（交接文档入库）。真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 E:\ 旧副本），分支 `feat/isolated`。

## 一、三线状态（全部收尾）

| 线 | 状态 | 关键数字 | 证据 |
|---|---|---|---|
| 库侧 | 绿 | Linux `396/0/8`（C++17/C++20 同窗）；Windows MSVC `211/208/0`；examples `direct=14 link=13 total=27` | `docs/reports/project-status-2026-12-02.md`；`docs/plans/cpp20-windows-msvc-2026-12-02.md`；`examples/check_index.py` |
| 抖音 | 绿 | 全量 `355 checks/0`、18/18 脚本；11 轮黑盒；直播 L1–L6 + HLS + MediaMTX + 低延迟 1.71s 中位 | `docs/reports/status-2026-12-02.md`；`docs/reports/douyin-user-bugs-11-2026-12-02.md`；`docs/plans/douyin-live-http-2026-12-02.md` |
| 转译器 | 已退役 | 278 golden checks 保留可跑，不扩展 | `docs/plans/transpiler-retired-2026-12-01.md` |

## 二、本轮已完成（关键 commit）

- 抖音：F1–F13 修复、L1–L6 直播、U1–U24 测试/修复轮次全部验收；最近：`53f3a987`（F13 toast 生命周期）、`edf261cb`（第十一轮报告）、`57f620d3`（355/0 全量回归）。
- C++20：C7–C22（评估→矩阵→告警修复→17 基线→MSVC 构建/测试/ci.yml→全量回归）。
- 文档：`project-status-2026-12-02.md`（57 行）、`handoff-2026-12-02.md`（74 行）、`doc-consistency-2026-12-02.md`（39 行）。

## 三、未完成 / 待决策（恢复后先看这里）

1. **公网部署**：MediaMTX 仅在 `/tmp/mediamtx`（备份 `/var/tmp/u17/mediamtx.bin`），仅 127.0.0.1；需用户授权（`server-ops` skill）。
2. **C++20 默认切换**：默认仍 `GO2CPP_CXX_STD=17`，由用户拍板；前置=CI 首跑绿。
3. **CI 远程首跑**：`cxx-matrix`/`windows-build` 已配置，`continue-on-error: true` 保留，需看 GitHub Actions 结果（web_fetch 曾失败）。
4. **抖音慢网 `sync=2` 降级**：U22 建议，未改码；目标 `--throttle` 下 `failures=2 → 0`。
5. **MSVC 396 全量**：Windows 口径为 211（Bento/SQLite/LevelDB/app/CLI 未开），是否收敛由用户定。
6. **抖音 P3-4**：用户主页举报入口 / 已结束直播列表入口，待产品决策。

## 四、恢复入口

1. 读：`docs/reports/handoff-2026-12-02.md`（交档+复跑手册）→ `docs/reports/project-status-2026-12-02.md`（总览）→ `docs/longrun/task-ledger-2026-12-01.md`（台账，含 U1–U24/F1–F13/L1–L6 行）。
2. 环境检查：`cd /UserData/CodexWorkSpace/Go2cpp && git log -1 --oneline && git status --short`；确认 `.build-p204` 存在。
3. 最小验证：`ctest --test-dir .build-p204 -j2`（396/0/8，约 400s）；抖音 `python3 user/modules/app/douyin/scripts/e2e_flow.py`（需 30080 副本）。
4. 定时任务：本轮已按用户要求停用（`schedule-a24fc049-cf4c-423a-8200-839edce340c8`，active=false）；恢复后如需继续轮次，用 `schedule_edit(active=true)` 或新建。
5. 恢复后应先向用户确认：继续 C++20 默认切换、公网部署、还是新方向。
