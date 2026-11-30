# D 阶段第三批 6 模块审计汇总（2026-11-27）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `9b78edb`。
- 范围：app / bufio / compress / config / container / distributed；每模块 3 视角（缺陷猎手 / 标准对照 / 对抗性）。
- 只读审查；未改代码/测试/CMake；tunnel 未触碰。18 份明细：`audit-<module>-r{1,2,3}.md`。

## 收敛判定

| 模块 | P0 | P1 | P2/P3 | 测试证据 | 收敛 |
|---|---|---|---|---|---|
| app | 0 | **1**（`realtime_room.cpp:94-105` 自线程 Stop 不 join/detach → `~std::thread` terminate） | 1 P2 + 1 P3 | 11/12（1 个为可执行缺失，非断言失败）；`app_test_a2` 4/4 | **否** |
| bufio | 0 | 0（历史 C-1/C-2/C-3/C-10 全修） | 2 P2 + 2 P3 | 4/4 | **是** |
| compress | 0 | 0（历史 D1/D2 全修） | 3 P3 | 3/3 | **是** |
| config | 0 | **1**（`config.cpp:894-898` 自线程 detach → 双线程 + UAF，无修复提交） | 2 P2 + 1 P3 | 12/12 | **否** |
| container | 0 | 0（历史 D1/D2 已由 `41fc04d` 真修） | 2 P3 + 3 未复核 | 1/1（42 段） | **代码是，报告否**（§0/§1/§8 过期） |
| distributed | 0 | 0（§8.1/8.2/8.3 三个 P1 已由 `c5ca331` 真修） | 1 证据 P2 + 2 P3 | 1 通过 + **13 未运行（二进制缺失）** | **代码是，证据否** |

## 历史「已修」核验（重点）

- **container Map 拷贝 UAF**：真修。`consistent_hash.hpp:105-107` 禁拷贝，`:130-160` `Clone()` 重绑，commit `41fc04d`（ASan/UBSan + mutation red）。报告 `module/container.md` 仍写「P1 未修」→ **报告过期**。
- **config 监听线程 detach UAF**：**未修**。`config.cpp:894-898` 仍 `detach`，无 generation/退出握手；`git log -3 -- src/config` 无相关提交。报告 §8 D-01 写「未修」与代码一致；任何「已修」声称均与代码矛盾。
- **bufio C-1/C-2/C-3**：真修（`7954f17`、`4503d5f`），代码有注释与校验。
- **compress D1/D2**：真修（`c7578b6`），存储块分块 + 64 位流位置。
- **distributed 三个 P1**：真修（`c5ca331`），回滚快照 + 回调 try/catch。

## 报告矛盾

1. container：报告 §0「不达标（1 P1+3 P2）、均未修」vs 代码已修。
2. distributed：报告「13/13 ctest」vs 当前构建仅 1 个可执行、13 个 Not Run。
3. config：报告 §8 自称「全部未修」，但 §B2/§11 之后的汇总若声称已修则矛盾（本批未读到该声称）。
4. app：报告 §7.1 声称线程安全，未覆盖 R1-A1；§8 缺陷清单缺该条。

## 测试环境说明

- 复用 `.build-t4-<module>` 既有构建（非本次新建）；`ctest` 未重新编译，结论对应构建产物时间戳未知，**不声称对应 `9b78edb` 源码**。
- app/distributed 的「失败」均为 `Could not find executable`，非断言失败，已分别标注。

## 下一步（按优先级）

1. config K1：改为「自线程置退出标志 + StartWatcher 等旧线程结束」，补「回调内 Stop→Start」用例（P1）。
2. app A1：`Stop` 自线程分支 `detach` 或沿用 `directory.cpp:1250-1262` 的 move-then-join 模式（P1）。
3. distributed：修复 13 个测试目标的构建/注册，重跑 13/13（证据缺口）。
4. container：按 `41fc04d` 重写报告 §0/§1/§6/§8。
5. app/compress/bufio/config/distributed：按当前 HEAD 复跑 5 轮性能 + CV。
