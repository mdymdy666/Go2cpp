# concurrency-standalone 同步报告（A6，2026-11-30）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）
## 结论
完成。主仓 concurrency 九阶段改动已同步到 `/UserData/CodexWorkSpace/concurrency-standalone`；
clean build、15/15 ctest、3/3 示例通过；SelectCase 实测 64 B。
## 范围核对
- 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `209e42a`
  （开工 `19c496a`；两点间 concurrency 源码零差异）。
- 依据：`5afc61e`、`bc3cf88`、`docs/reports/t3/module/concurrency.md` §15。
- **偏差**：两仓均无 `src/concurrency/select.cpp`；三个 SendCase 转发器内联在
  `include/go2cpp/concurrency/select.hpp` L731–L756，select 主循环在 channel.cpp，未虚构文件。
## 同步内容
- `channel_data_plane.hpp`：改名；删 `FastChannel` 别名，`FastChannelLock`→
  `ChannelLockBaseline`；同步批量收发与 `Cap==1` 物理槽改动。
- `select.hpp`：`detail::SelectCaseVTable` 8 指针；`SelectCase` 加 `keepalive`
  默认成员并缩至 64 B；三个 `SelectSend*` 按 `SendCaseContext{channel*,value*}` 解引用；
  `AfterCaseArm` 装入 `kAfterCaseVTable`。
- `fiber_channel.hpp`、`src/concurrency/channel.cpp`：同步发送表及 SelectCase 新 API。
- 测试：`test_fast_channel.cpp`→`test_channel_data_plane.cpp`；新增
  `test_select_vtable.cpp`（sizeof==64、9 个发送表项地址、AfterCase arm、keepalive）。
- 代码中 `fast_channel` / `FastChannel` / `FastChannelLock` 旧名引用为 0。
## 验证（独立项目，Release）
```bash
rm -rf build && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCONCURRENCY_BUILD_TESTS=ON -DCONCURRENCY_BUILD_EXAMPLES=ON
cmake --build build -j4
ctest --test-dir build --output-on-failure
```
- 构建 0 error；ctest **15/15 passed, 0 failed**，111.52 s。
- `test_select_vtable`：`sizeof(SelectCase)=64 alignof=8 failures=0`。
- 三个示例 rc=0；无 select bench（未移植 bench_*），1.48× 量级未复测、不伪报。
## 变异（红→绿）
- 红：Channel 发送表 `notify_change` 错接 `SelectNotifyChange<ChannelT>` → 1 failure。
- 绿：还原 `SelectSendNotifyChange<ChannelT,T>` → 0 failure。
## 未做 / 风险
- Windows/MSVC 未验证；独立项目非 git，无 commit 可回滚（同步前源码快照可恢复）。
- 主仓 lockorder 多核专项未移植，建议后续补 select 微基准或迁移该测试。
