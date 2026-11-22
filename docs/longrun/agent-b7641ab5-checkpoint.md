# agent-b7641ab5 检查点（大任务 4 性能定稿）

- 时间：2026-11-22 22:40（Asia/Shanghai）；真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）。
- 分支 `feat/isolated`，HEAD `93701c4`（22:40 docs 提交）；开工时 `89cd52c`；`0a57af9..HEAD` 仅 docs 提交，`src/include/tests/bench` **零差异**。
- 工作树：39 项未提交（`git diff --stat` 27 files +378/−161，含上一轮 05-PERF/task4 的定稿修改与 warning 修复）；**未提交、未改 src/include/cmake**。

## 已完成
1. 读 05-PERF §8（37 项 p0 基线）/§9（A 类最终）/§10（P1）/§11（37 项统计）/§12（v2 已存在）、task4-phase3-report §3、tunnel-stress-v2.md、tunnel-tls-coroutine-impl.md。
2. **37 项统计重算**（`.dsh_tmp/recount_37.py` 解析 §11.2 表）：n=37，**≤10%=6 / >10%=31 / ≤2×=33 / >2×=4**；分类 A7+A\*1+C4+D19+达标6；表中 ≤2× 列与计算**零不一致**。>2×：fiber cap0 3.11×、Spsc Try 2.73×、fast cap64 2.30×、fiber cap64 2.15×。
3. 构建：`.build-perf-final2`（Release+Ninja+TLS ON，g++ 13.3.0）`bench_math` 22:19:01、`go2cpp_fast_channel_bench` 22:19:01（-j2）、`go2cpp_relay_bench` 21:54:31（up-to-date，`libgo2cpp_relay.so` 未变）。
4. **试跑（单轮，非统计，仅验证二进制/解析）**：`bench_math` exp **260.23 Mops/s**、log **290.90**（sqrt 未记录，`failures=0`）；`fast_channel` fiber-fast-cap0 **186.03**、fiber-fast-cap64 **11.21**、fiber-fast-cap1024 **7.00**、fiber-spsc-cap64 **10.82**、spsc-try-1T **1.27**、fast-try-1T **4.69** ns/msg，`bad=0`。
5. 驱动脚本 `.dsh_tmp/bench_final.py`：每轮 loadavg 门禁 1.5 + `taskset` + `timeout 180`，跨轮 median/CV/p99，输出 `summary.{json,md}` + `raw/`。

## 未完成（正式 n=15 三组 bench 全部未跑）
- 原因：窗口内另一 agent 的全量 `ctest .build-p204`（369 项、900 s 超时）占 22:16–22:31，随后 tunnel 单测到 22:40；为保干净环境未开跑。22:40 复查 `bench_/go2cpp_` 残留进程 **0**、loadavg 1.11。
- **下一步命令**（真树根目录，逐条、已带 timeout/taskset）：
  - `python3 /mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/bench_final.py --bench math  --rounds 15 --cpu 10`
  - `python3 /mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/bench_final.py --bench relay --rounds 15 --cpu 10`
  - `python3 /mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/bench_final.py --bench fast  --rounds 15 --cpu 10,11`
  - 产物：`tests/bench/results/perf-final-v3-<UTC>/{summary.json,summary.md,raw/}`。
- 之后：05-PERF §9 新增“干净复核 @93701c4”、§11 重算确认、§12 HEAD 更新（lease 0.947× 作者窗口 / 1.026× 复跑）；同步 task4-phase3-report §3；删两个临时脚本；复查 bench 进程 0。

## 已核验事实（下次直接引用）
- A 类：fast cap0 **1.90×**（≤2× 达标）、lease renew **0.947×**（作者窗口）/ **1.026×**（复跑，≤10% 达标）、hub 单线程 **1.241×**（未收敛）、fiber cap0 **3.11×**（emutls 硬约束）。
- 37 项跨平台数字来自 `0a57af9` 干净 Windows 窗口（15 轮）；与 HEAD 代码一致（仅 docs 变化）。
- 本轮窗口有并行 ctest/tunnel 干扰，Linux 绝对值只作“稳定可测”证据，不改写跨平台比值。
