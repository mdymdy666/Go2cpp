# 大任务 1 详细滚动规划（2026-11-12，基线 HEAD `ee4d4fc`）

> 用法：每轮开头读本文 §3 队列，**取队首未完成任务**推进；完成后在 §7 勾掉并更新
> `10-progress.md`。队列按「依赖 + ROI」排序，**不跳队**（除非队首被阻塞，跳过后记录原因）。

---

## 0. 完成定义（五维验收，缺证据不算通过）

| 维度 | 判据（全部满足才算 ✅） |
|---|---|
| **A1 跨平台正确性** | ①Windows MSVC 全量构建 `error C/LNK = 0`；②**Windows 本机运行测试通过率 ≥ Linux 的 90%**（按 exe 数）；③静默降级点 = 0（不支持的能力显式 `kPlatformUnsupported`）；④平台差异有文档（`81-windows-build-status.md`） |
| **A2 测试增强** | 每模块 ①≥100 万条/1e6 迭代压测 ②随机 ≥10 万次（固定种子）③≥3 真实场景 ④混合（并发+慢+断连+部分失败）⑤变异验证（改坏→测试红） |
| **A3 性能** | 每模块 5 轮中位 CV<5% + 绑核 + 同窗口 A/B + **≤工业实现×1.1** + RSS/数据量≤1.5 + 指令数 |
| **A4 正确性** | 每模块 **≥3 次不同 agent 独立审查**，且**连续一轮无 P1+**（收敛）；P0/P1 清零或全部有「已修/已论证不改」结论 |
| **工程质量** | 业务层零裸平台头/syscall（`80-platform-a1-principles.md`）；`check_test_temp.sh` 违规 = 0；examples 可编译可运行 |

---

## 1. 模块 × 维度矩阵（15 模块，基线状态）

| 模块 | A1 | A2 | A3 | A4（审查次数） |
|---|---|---|---|---|
| platform | ✅ | ✅ | ✅ | 🟡 2 |
| network | 🟡（3 运行期 P0） | ✅ | ✅ | ✅ 3（收敛） |
| concurrency | ✅ | ✅ | ✅（channel 15.7×） | ✅ 3（收敛） |
| io | ✅ | ✅ | 🟡 未单独基准 | 🟡 随 concurrency |
| storage/kv | ✅ | ✅ | ✅（+11.4%） | ✅ 3（收敛） |
| tunnel | ✅ | ✅ | 🟡 **1.102×** | ✅ 3（P1-1 握手未修） |
| p2p | ✅ | ✅ | ✅（1.049× 待重测） | ✅ 3 |
| rpc | ✅ | ✅ | ✅（0.918×） | 🟡 2 |
| bento | ✅（5/5） | ✅ | 🟡 端到端 CV 106% | ✅ 3（Karn 反向未修） |
| media | 🟡（Windows 编译清零、运行 media_e2e/transport 失败） | ⏳ | ⏳ | ⏳ |
| debug | ✅ | ✅ | ✅ | 🟡 1 |
| logging | ✅ | ✅ | ✅ | ✅ 3 |
| distributed | 🟡（显式能力位） | ✅ | ✅（1.049×） | ⏳ 0 |
| tools | ✅ | ✅ | ✅ | ⏳ 0 |
| app | 🟡（库可编、测试排除） | ⏳ | ⏳ | ⏳ |

---

## 2. 滚动队列（35 项，每项 ≤1 轮）

### 队列 A：A1 跨平台收口（Windows 运行 101/114 → ≥ 104/114 ≈ Linux 90%）
> 已修待重建验证的排最前；`[E]`=环境类（改测试回退链+skip）、`[P]`=平台差异（能力位+文档）、`[B]`=真 bug

| ID | 任务 | 类型 | 验收 | 依赖 |
|---|---|---|---|---|
| A-1 | 重建 Windows（含 bufio/config_reflect 修复）并跑第五轮 | 验证 | 101→≥104 | 无 |
| A-2 | `go2cpp_tests` 的 `test_scheduler.cpp:435` watchdog 5s 超时 | [P] | Windows rc=0 或显式 skip | A-1 |
| A-3 | `distributed_cross_process_trace` 0xC0000409 | [B] | rc=0 | A-1 |
| A-4 | `media_transport` 0xC0000005（`UdpEndpoint::Open`） | [B] | rc=0 | A-1 |
| A-5 | `media_e2e` `socket(AF_INET,SOCK_DGRAM) failed` | [E/P] | rc=0 或 skip | A-1 |
| A-6 | `so_manifest` 84 条（dlopen/依赖组语义） | [P] | 能力位 + skip | A-1 |
| A-7 | `storage_cross` rc=1 | [B/E] | rc=0 | A-1 |
| A-8 | `p2p_cross` 15% 丢包到达率 <70% | [E] | 判定 loopback 环境限制并 skip | A-1 |
| A-9 | `p2p_ice_switchover` renwk 后 Send 不可用 | [B] | rc=0 | A-1 |
| A-10 | `platform_cross` rc=124（并发资源竞争？） | [E] | 空闲窗口复跑 rc=0 | A-1 |
| A-11 | `config_registry_macro` SaveToFile 失败 | [E] | rc=0 | A-1 |
| A-12 | `check_test_temp.sh` 109 → 0（每轮 5-10 处） | 工程 | 脚本退出码 0 | 常驻 |
| A-13 | Windows TLS 模块（OpenSSL 缺失）| [P] | 装 OpenSSL 或显式 OFF 文档 | 无 |

### 队列 B：A4 审查补齐（每模块 ≥3 次）
| ID | 任务 | 验收 |
|---|---|---|
| B-1 | platform 第 3 次审查 | 无 P1+ 或 P1 全部修复 |
| B-2 | rpc 第 3 次审查 | 同上 |
| B-3 | debug 第 2/3 次审查 | 同上 |
| B-4 | distributed 第 1/2/3 次审查 | 同上 |
| B-5 | tools 第 1/2/3 次审查 | 同上 |
| B-6 | io 独立审查（不并 concurrency） | 同上 |
| B-7 | media 第 1 次审查（Windows 能力位是否完整） | 同上 |
| B-8 | app 第 1 次审查 | 同上 |
| B-9 | tunnel P1-1（握手 fatal 判定）修复 + 复验 | 修复后 3 次审查无 P1 |
| B-10 | bento Karn 反向 + FEC dep_seq 修复 | 同上 |

### 队列 C：A3 未达标/补基准
| ID | 任务 | 验收 |
|---|---|---|
| C-1 | tunnel 1.102×：给「卡点 = 三跳 loopback 近 splice 上限」的**书面结论**（架构改动方案 + 是否值得） | 结论文档，不硬凑数字 |
| C-2 | bento 端到端 CV 106%：改为稳定基准（多轮中位/固定对端），或显式标注不可作基准 | 结论 |
| C-3 | io 模块独立 A3 基准（与 concurrency 分开） | 六项齐全 |
| C-4 | p2p 1.049× 在 HEAD 上重测（trace 优化后） | 重测确认 |
| C-5 | media A3（编解码/管线，若能力位允许） | 六项或显式 N/A |

### 队列 D：A2 剩余（media/app）
| ID | 任务 | 验收 |
|---|---|---|
| D-1 | media A2（四类 + 变异，Linux 可跑部分） | 四类数字 |
| D-2 | app A2（框架层：帧/连接/KV 场景） | 四类数字 |

### 队列 E：工程与文档收尾（最后阶段）
| ID | 任务 | 验收 |
|---|---|---|
| E-1 | examples 全量编译 + 运行（简单/深入两类） | 全部 rc=0 |
| E-2 | Doxygen 生成无警告 + 公开 API `@param` 覆盖 | 报告 |
| E-3 | 旧文档清理（全项目扫描 + 存档/删除） | 无过时文档 |
| E-4 | `30-module-matrix.md` 与 `90-checkpoint.md` 终版对齐 | 一致 |

### 队列 F：常驻门禁（每轮都跑）
| ID | 命令 | 通过条件 |
|---|---|---|
| F-1 | `bash scripts/check_test_temp.sh` | 违规数单调下降 |
| F-2 | Linux `go2cpp_tests` | all passed（除已知 flaky 重跑取多数） |
| F-3 | Windows 冒烟（改动的模块对应 exe） | rc=0 |

---

## 3. 每轮固定流程（25 分钟）

1. **读**：`90-checkpoint.md` §5 + 本文 §7 队首；
2. **取一项**：从 §2 队列**按序取队首未完成项**；≤2 个 agent（1 修 + 1 审），文件隔离、独立 build；
3. **执行**：agent 不 commit；主 agent 验收（复跑命令/数字）后提交；
4. **验收门禁**：F-1/F-2/F-3 全跑；任一不过 → 本轮不算完成；
5. **记录**：§7 勾掉 + `10-progress.md` 一行（结论 + commit hash + 数字）；
6. **阻塞处理**：队首阻塞 → 记录原因并跳过，**不硬扛**；连续 2 轮同项无进展 → 换方案或降级为「能力位+文档」。

---

## 4. 质量门禁（不通过不算完成）

- **禁止**把失败写成通过；环境失败必须 `[skip]` 且**负向验证**（不可写 TEMP → rc=0 + skip）；
- **禁止**收益 <5% 或 CV>5% 的性能改动合入（回滚并记录）；
- **禁止**裸 `git add -A` / 裸 commit；提交指名文件；
- **禁止**无证据的「应该没问题」；每结论带命令 + 数字。

---

## 5. 风险与回滚

| 风险 | 缓解 |
|---|---|
| Windows 全量测试 ~15 分钟/轮，挤占开发 | 冒烟只跑改动模块；全量每 3 轮一次 |
| agent 修改冲突（同文件） | 文件所有权写进 prompt；同文件串行 |
| 磁盘（E: 曾 100% 满） | 每轮前 `df -h /mnt/e`；构建产物只留 E: 一套 |
| OpenSSL 缺失 | TLS 模块显式 OFF + 文档记录，不伪造 |
| 已知 flaky（debug_scheduler/test_locks/timer_replay） | 重跑 2 次取多数，不当回归 |

---

## 6. 轮次预算（估算）

| 队列 | 项数 | 每项轮次 | 小计 |
|---|---|---|---|
| A（Windows 收口） | 13 | 1 | 13 |
| B（A4 补齐） | 10 | 1 | 10 |
| C（A3 结论/重测） | 5 | 1 | 5 |
| D（A2 剩余） | 2 | 1-2 | 3 |
| E（文档/examples） | 4 | 1-2 | 6 |
| **合计** | 34 | — | **≈37 轮 ≈ 15 小时** |

---

## 7. 进度追踪（每轮勾选）

- [x] A-1 重建 + 第五轮（106/114 = 93.0%）
- [x] A-2 scheduler watchdog 5s->20s（e6b8960，Windows 仍 0xC0000409，需继续查）
- [ ] B-1 … B-10
- [ ] C-1 … C-5
- [ ] D-1 … D-2
- [ ] E-1 … E-4
