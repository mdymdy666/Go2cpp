# 全项目阶段总览（2026-12-02）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；HEAD `7e109170`（U22 脚本；U21 验收 `80842ec7`；F13 验收 `d8e00c87`）。
> 口径：汇总现有报告、台账与 C22 Linux 全量复核；数字均为各报告/台账在其时点的实测值（U15–U17 见 `douyin-live-http-2026-12-02.md`；U20 见 §2 F13 行；U21/U22 见 §1 抖音行与 §2）。
> 阅读顺序：§1 总表 → §2 里程碑 → §3 遗留 → §4 下一步。

## §1 总表

| 线 | 状态 | 关键数字 | 证据 |
|---|---|---|---|
| 库侧 | 绿：Linux 双标准就绪；Windows (MSVC) ctest 已注册全绿 | Linux ctest `396/0/8`（C++17 同窗，C++20 同集；C22 复核 `396/0/8`、395.36s）；Windows (MSVC) 构建 0 error；ctest `211 tests / 208 passed / 3 skipped / 0 failed`（332s）；examples 单文件直编 `14` 示例（标题索引 `12` 模块） | `cpp20-c17-baseline-2026-12-02.md` §结果；`cpp20-windows-msvc-2026-12-02.md` §ctest；C22 ctest summary；`examples/README.md` §单文件直编 |
| 抖音 | 绿（新）：**20 脚本 415 checks / 0 failures**（U29 403 + verify_f20 12；U30 首轮 1 例 verify_live 时序抖动，F21 修中）+ 11 轮黑盒 + 直播 HLS/MediaMTX + 真实摄像头 WHIP→HLS（U25 10/0）+ 多用户并发（U26 28/0）；A/B/C 用户测试的 2 P1 + 6 P2 已由 F14/F15/F16/F19/F20 修复并回归；公网 http://8.148.80.173:30001 可用（摄像头开播需 HTTPS+UDP，缺 TURN） | `355 checks / 0 failures`、`18/18` 脚本 EXIT=0（U20，F13 后）；直播 L1–L6 `10/15/14/17/17/21` checks 全 0 失败；HLS 演示 `12/0`；MediaMTX `16/0`、`4.72s`（U17 3 轮中位）、`1710ms`（U21 LL 3 轮中位，1559–3518）；U22 正常网 `3065ms`（3 轮中位）、弱网每轮冻结约 `2.5s`/6s 仅前进 `3.5s`、`hls_latency 2.87s`、`waiting 2/2/2`、`stalled 0`、`checks=23 failures=2` | `status-2026-12-02.md` §汇总；U20 全量回归（本文档 §2 F13 行）；`douyin-user-bugs-11-2026-12-02.md` §A–D；`douyin-live-2026-12-01.md` §六；`douyin-live-hls-2026-12-02.md` §四；`douyin-live-http-2026-12-02.md` §3.2/§四/§六；`task-ledger-2026-12-01.md` U15–U22 行 |
| 转译器 | 已退役（终止，非完成）：代码保留、不扩展 | `278` golden checks 保留可跑（早期基线 `205`） | `transpiler-retired-2026-12-01.md` §一/§三 |

## §2 关键里程碑

| 里程碑 | commit | 数字 / 结果 | 来源 |
|---|---|---|---|
| C9 C++20 原生修复 | `aaabcbe2` / `2c9e17e3` | `396/0/8`、429.26s；两处 `-Werror` 告警源码修复 | `cpp20-test-matrix-2026-12-02.md` §6 |
| C10 C++17 同窗口基线 | `f3c1681e` | `396/0/8`、416.48s；与 C++20 同集同 skip | `cpp20-c17-baseline-2026-12-02.md` §结果 |
| C13/C14 Windows/MSVC | `f455c0ed` / `8c3610e8` | 17/20 均 `0 error`（20 为 `100` warnings）；5 exe 合计 `1,287,393 checks / 0 failures`；ctest `0 tests`（未注册） | `cpp20-windows-msvc-2026-12-02.md` §结果/§ctest |
| U12 抖音全量回归 | `8455526f` | `341/0`、`17/17` EXIT=0、e2e `0/0/0` | `status-2026-12-02.md` §汇总 |
| U13 直播 HLS 本地演示 | `5d7937ba` / `a0a61e06`（验收 `2b438e04`） | `12/0`；明确「非真实推流」 | `douyin-live-hls-2026-12-02.md` §四 |
| U15 MediaMTX 真实推流落地 | `e0446f7e` | v1.15.5 直链 HTTP `200`（`23,695,207 B`）、二进制 `47,961,311 B`；m3u8 首片 `8.28s`；ffprobe h264；仅 `127.0.0.1` | `douyin-live-http-2026-12-02.md` §一/§二；台账 U15 行 |
| U16 前端接入 MediaMTX HLS | `ed436d13` / `bf7faea2` / `1f3cde67`（验收 `6f21fd9b`） | 房间页 `hls_url` + 失败回退 MP4；MediaMTX 验收 `15/0`（master+首片 `200`/1.84MB、`currentTime 2.51`）；`verify_hls.py` `12/0` | `douyin-live-http-2026-12-02.md` §四；台账 U16 行 |
| U17 低延迟 HLS | `ec02271a` / `b424f9f1`（验收 `362d7e8c`） | 1s GOP 重编码 + LL-HLS：稳态中位 `4.72s`（U16 `18–19s`，降约 4 倍）、复跑 `LATENCY_MS 2572`；首帧 `8.15s`（LL-HLS ≥7 段占位）；`16/0` | `douyin-live-http-2026-12-02.md` §3.2/§3.4；台账 U17 行 |
| U21 前端 LL 开关 | `b3ee9d0d`（验收 `80842ec7`） | `lowLatencyMode=true` / `liveSyncDurationCount=1` / `maxLiveSyncPlaybackRate=1.5`；`LATENCY_MS` 中位 `1710ms`（1710/3518/1559，3 轮）；`checks=20/0`；`waiting 1 / stalled 0`、1.5s 前进 1.50–1.52s | `douyin-live-http-2026-12-02.md` §四；台账 U21 行 |
| U22 弱网复跑 | `7e109170` | `--throttle`（CDP 100ms/1.5Mbps/512kbps，默认关闭）；正常网 5 轮中位 `3065ms`（2779/3065/3476/1586/3223）；弱网 3 轮：每轮冻结约 `2.5s`、6s 仅前进 `3.5s`、起播 `5837/5947/5846ms`、`hls_latency 2.87s`、`waiting 2/2/2`、`stalled 0`、`readyState` 最低 2（无永久断流）、`checks=23 failures=2`；关 `--throttle` 复跑 `1586ms`/`freezes=0` | `douyin-live-http-2026-12-02.md` §六 |
| C16 app/kv 示例 | `7895268e` | `checks=21 / 0`；examples 索引 +1 | 提交 `7895268e`；`examples/README.md` §单文件直编 |
| C11/C15 CI 双标准 + Windows job | `e3287106` / `4992114f` | matrix 17/20、windows-build 5 exe，**远程未验证** | `cpp20-ci-2026-12-02.md` §改动/§未验证 |
| 抖音黑盒十轮 | —（报告不入 commit） | 10 份（bugs `1/2/3/4a/5/6/7/8/9/10`）；末轮 `12/12` 通过；F1–F12（缺 F7，共 `11` 项）修复全验收 | `douyin-user-bugs-10-2026-12-02.md` §未完成项；`task-ledger-2026-12-01.md` F 行 |
| U19 抖音黑盒十一轮 | `edf261cb`（子 agent `f185308f`） | A/B/C/D 四组 `15/15` 通过；报告 82 行、截图 12；唯一 P3-1（举报校验提示常驻）交 F13 | `douyin-user-bugs-11-2026-12-02.md` §A–D；台账 U19 行 |
| F13 举报校验 toast 生命周期 | `53f3a987` | 2.8s 后 `visibility:hidden` + 清空文本；`verify_f13 12/0`；U20 全量 `355/0`、`18/18` EXIT=0 | 同上 §附；U20 回归（2026-12-02，`scripts/verify_f13.py`） |
| C19 MSVC ctest 注册 | `b9768d4c` | `213 tests / 206 passed / 7 failed`（4 target 编译失败，3 个 Not Run）；419.27s | `cpp20-windows-msvc-2026-12-02.md` §ctest |
| C20 MSVC 编译修复 | `1aa60b9e` | `0 error`；4 类 target 修复；213→211（2 个 POSIX-only 移除）；`211 tests / 206 passed / 3 skipped / 2 failed`；372.58s | 同上 §C20 修复/§ctest |
| C21 MSVC 运行期修复 | `0b8b2f2a` | `211 tests / 208 passed / 3 skipped / 0 failed`；332.10s；replay 3.6s / config 8.14s | 同上 §C21 |
| C22 Linux 全量复核 | 本文档（未 commit） | `396 tests / 0 failed / 8 skipped`、395.36s（wall 406.01s）；8 skip 与 C10 名单逐条一致；C21 两目标 Passed（replay 0.34s / config 3.39s） | 本文档 §1；`.build-p204` ctest summary |

## §3 遗留 / 未完成

| 项 | 状态 | 证据 |
|---|---|---|
| 真实推流（MediaMTX） | 已本地打通；公网/常驻/多码率未做：二进制放 `/tmp`（不入库）、仅 `127.0.0.1`、无 systemd | `douyin-live-http-2026-12-02.md` §3.4；台账 U15–U17 行 |
| C++20 默认切换 | 决策未下：默认仍 `GO2CPP_CXX_STD=17`，升级由用户决定 | `task-ledger-2026-12-01.md` 2026-12-02 行；`cpp20-c17-baseline-2026-12-02.md` §结论 |
| CI 远程验证 | 未验证：仅本地 YAML/configure 探测；`continue-on-error: true` 保留 | `cpp20-ci-2026-12-02.md` §未验证 |
| Windows 全量（211） | 已验证：ctest `211 tests / 208 passed / 3 skipped / 0 failed`（332s）；213→211 因 2 个 POSIX-only 用例条件移除 | `cpp20-windows-msvc-2026-12-02.md` §ctest；commit `0b8b2f2a` |
| 抖音 P3-4 产品决策 | 待定：第六轮「用户主页无举报入口」待产品确认；第七轮「已结束直播列表入口」未修 | `douyin-user-bugs-6-2026-12-01.md` §修复状态；`douyin-user-bugs-7-2026-12-01.md` §二·补 |
| 转译器退役状态 | 终止：不加 lowering、不修 missing、不扩 278 checks | `transpiler-retired-2026-12-01.md` §一/§四 |

## §4 下一步建议（按优先级）

1. **C++20 默认切换**：由用户拍板；MSVC 全量 ctest 已注册（`211/208/0`），若切需 CI 首跑绿。
2. **CI 首跑**：push 触发 `cxx-matrix` / `windows-build`，按日志收紧依赖与超时；全绿后去掉 `continue-on-error`。
3. **抖音直播**：公网部署（需用户授权）、多码率（ABR）未做；前端 LL 开关已开（U21），弱网下 `sync=1` 明显劣化（U22），**待前端/产品决定是否慢网降级 `sync=2`**（只给建议，未改代码）。
4. **抖音 P3-4**：产品决策后（举报入口 / 已结束房间入口）再排期。
5. **examples 索引**：已对齐（C17：`check_index.py` → `OK direct=14 link=13 total=27`；`694cf5e7`/`493a54cd`），无需再动。
6. **转译器**：保持退役，不新增开发；资源继续回流库 + 抖音。
