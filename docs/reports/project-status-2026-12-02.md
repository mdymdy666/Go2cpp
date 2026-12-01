# 全项目阶段总览（2026-12-02）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；HEAD `bf96d56d`（开工 `2b438e04`，本报告不改代码）。
> 口径：只汇总现有报告，不跑测试、不改代码；数字均为各报告/台账在其 HEAD 时点的实测值。
> 阅读顺序：§1 总表 → §2 里程碑 → §3 遗留 → §4 下一步。

## §1 总表

| 线 | 状态 | 关键数字 | 证据 |
|---|---|---|---|
| 库侧 | 绿：Linux 双标准就绪；Windows 默认口径可构建可跑 | ctest `396/0/8`（C++17 同窗，C++20 同集）；MSVC `1,287,393 checks / 0 failures`（5 exe）；examples 单文件直编 `14` 示例（标题索引 `12` 模块） | `cpp20-c17-baseline-2026-12-02.md` §C++17 结果；`cpp20-windows-msvc-2026-12-02.md` §结果；`examples/README.md` §单文件直编 |
| 抖音 | 绿：回归全绿；直播 L1–L6 + HLS 本地演示；真实推流阻塞 | `341 checks / 0 failures`、`17/17` 脚本 EXIT=0；直播 L1–L6 `10/15/14/17/17/21` checks 全 0 失败；HLS 演示 `12/0` | `status-2026-12-02.md` §汇总；`douyin-live-2026-12-01.md` §六；`douyin-live-hls-2026-12-02.md` §四 |
| 转译器 | 已退役（终止，非完成）：代码保留、不扩展 | `278` golden checks 保留可跑（早期基线 `205`） | `transpiler-retired-2026-12-01.md` §一/§三 |

## §2 关键里程碑

| 里程碑 | commit | 数字 / 结果 | 来源 |
|---|---|---|---|
| C9 C++20 原生修复 | `aaabcbe2` / `2c9e17e3` | `396/0/8`、429.26s；两处 `-Werror` 告警源码修复 | `cpp20-test-matrix-2026-12-02.md` §6 |
| C10 C++17 同窗口基线 | `f3c1681e` | `396/0/8`、416.48s；与 C++20 同集同 skip | `cpp20-c17-baseline-2026-12-02.md` §结果 |
| C13/C14 Windows/MSVC | `f455c0ed` / `8c3610e8` | 17/20 均 `0 error`（20 为 `100` warnings）；5 exe 合计 `1,287,393 checks / 0 failures`；ctest `0 tests`（未注册） | `cpp20-windows-msvc-2026-12-02.md` §结果/§ctest |
| U12 抖音全量回归 | `8455526f` | `341/0`、`17/17` EXIT=0、e2e `0/0/0` | `status-2026-12-02.md` §汇总 |
| U13 直播 HLS 本地演示 | `5d7937ba` / `a0a61e06`（验收 `2b438e04`） | `12/0`；明确「非真实推流」 | `douyin-live-hls-2026-12-02.md` §四 |
| C16 app/kv 示例 | `7895268e` | `checks=21 / 0`；examples 索引 +1 | 提交 `7895268e`；`examples/README.md` §单文件直编 |
| C11/C15 CI 双标准 + Windows job | `e3287106` / `4992114f` | matrix 17/20、windows-build 5 exe，**远程未验证** | `cpp20-ci-2026-12-02.md` §改动/§未验证 |
| 抖音黑盒十轮 | —（报告不入 commit） | 10 份（bugs `1/2/3/4a/5/6/7/8/9/10`）；末轮 `12/12` 通过；F1–F12（缺 F7，共 `11` 项）修复全验收 | `douyin-user-bugs-10-2026-12-02.md` §未完成项；`task-ledger-2026-12-01.md` F 行 |

## §3 遗留 / 未完成

| 项 | 状态 | 证据 |
|---|---|---|
| 真实推流（MediaMTX） | 未完成：无 mediamtx/srs、无免密 sudo、WSL GitHub 不可达、Windows 下载 240s 超时 | `douyin-live-phase2-2026-12-01.md` §一/§三 |
| C++20 默认切换 | 决策未下：默认仍 `GO2CPP_CXX_STD=17`，升级由用户决定 | `task-ledger-2026-12-01.md` 2026-12-02 行；`cpp20-c17-baseline-2026-12-02.md` §结论 |
| CI 远程验证 | 未验证：仅本地 YAML/configure 探测；`continue-on-error: true` 保留 | `cpp20-ci-2026-12-02.md` §未验证 |
| MSVC 396 全量 | 未验证：只跑 5 个测试 exe（默认测试集），ctest 未注册 | `cpp20-windows-msvc-2026-12-02.md` §限制 |
| 抖音 P3-4 产品决策 | 待定：第六轮「用户主页无举报入口」待产品确认；第七轮「已结束直播列表入口」未修 | `douyin-user-bugs-6-2026-12-01.md` §修复状态；`douyin-user-bugs-7-2026-12-01.md` §二·补 |
| 转译器退役状态 | 终止：不加 lowering、不修 missing、不扩 278 checks | `transpiler-retired-2026-12-01.md` §一/§四 |

## §4 下一步建议（按优先级）

1. **C++20 默认切换**：由用户拍板；若切，先补 MSVC 396 全量注册 + CI 首跑绿。
2. **CI 首跑**：push 触发 `cxx-matrix` / `windows-build`，按日志收紧依赖与超时；全绿后去掉 `continue-on-error`。
3. **抖音真实推流**：需先获授权从 Windows 导入 MediaMTX（按需启停、不常驻）；否则维持 HLS 本地演示口径。
4. **抖音 P3-4**：产品决策后（举报入口 / 已结束房间入口）再排期。
5. **examples 索引对齐**：标题列 12 模块、表内 14 行（compress/bufio 未列入标题），建议标题与表对齐。
6. **转译器**：保持退役，不新增开发；资源继续回流库 + 抖音。
