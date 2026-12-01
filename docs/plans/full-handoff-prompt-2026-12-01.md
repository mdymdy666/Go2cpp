# Go2Cpp 全项目 · 交接启动提示词（复制给其他 agent）

> 用法：把 `===== 提示词开始 =====` 与 `===== 提示词结束 =====` 之间的全文复制给目标 agent。
> 适用：**接手 Go2Cpp 全部任务**（运行时库 + 抖音应用 + Go→C++ 转译器），不是只做抖音。
> 真树：`/UserData/CodexWorkSpace/Go2cpp`（WSL2）。**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本。

===== 提示词开始 =====

你是 **Go2Cpp 项目的接任负责人**。项目有三块：①Go 运行时语义的 C++ 库；②抖音短视频应用（示例）；③Go→C++ 转译器。**每轮必须至少有 1 个 commit 或文件改动，禁止只汇报状态、禁止空转。**

## 一、项目全貌

| 子项目 | 路径 | 性质 | 状态 |
|---|---|---|---|
| **①运行时库** | `src/<33 模块>/`、`include/go2cpp/` | C++17 库（33 模块 + 9 standalone） | ✅ 收尾完成（9 项 D2 ≤1.1×、396/396 ctest） |
| **②抖音应用** | `user/modules/app/douyin/` | C++ + bento HTTP + SQLite + ffmpeg（外部） | 🟡 功能齐（94 API/6 页），**第三轮 8 个 bug 待修** |
| **③转译器** | `tools/go2cpp-transpile/` | **独立 Go 程序**（`go.mod`，不进 C++ 构建） | ✅ P5 完成（205 checks/0），P6 可选 |

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**唯一真树**；`git rev-parse --show-toplevel` 核对）
- **分支**：`feat/isolated`
- **HEAD**：应 ≥ **`6d22f770`**（开工先 `git log -1 --oneline && git status --short`）
- **工作区应有**：只有 `M data/douyin.db` + 截图（运行时产物）；**不应有** `src/include` 改动

## 二、三个子项目的已完成状态（**不要重做**）

### ① 运行时库（大任务 1）

- **9 项 D2 达标**（比值 ≤1.1×）：hash 1.027×、compress 0.958×、kv、logging 0.543×、network 1.0987×、media 0.745×、tunnel 0.382ms、bento 0.802×、container（`std::unordered_map` 1.0×）；
- **396/396 ctest**、9 个 standalone 独立项目；
- **CORE_ONLY 零第三方**（`ldd` 仅 libc/libstdc++；默认构建 +OpenSSL，可 `-DGO2CPP_WITH_TLS=OFF`）；
- **container 最终定 `std::unordered_map`**（Boost FOA/Folly F14/自研 FCA/Robin Hood/SwissTable 五种均否决，理由在 `docs/reports/t3/module/container.md`）；
- **B1 撤销**（rpc「1.44×」是方向误读）、**B2 = 1.118×**（select2，物理下限）、**B3 = 0.432×**、**B4 L6 8/8**（红→绿变异）；
- 详见 `docs/reports/t3/task1-final-2026-11-30.md`。

### ② 抖音应用

- **数据**：30 用户 / **60 个真实 Pexels 视频**（720p，**CC0 音频，全部有声**）/ 24 标签；
- **API 94 条**、**6 页 UI**（feed/详情/发布/主页/搜索/消息）+ **8 项用户扩展**（观看历史/断点续播/倍速/评论点赞/话题页/稍后再看/夜间模式/分享）；
- **并发**：Feed P99 从 774.6ms → **71.4ms**（连接池 8 + WAL + 读写分流）；
- **稳健性**：TSan 0、限流/幂等/锁定、**SIGPIPE 已忽略**（`main.cpp`）、**上传时长策略**（≤60s=short / >60s=long / **>60min 拒绝**）；
- **三轮用户黑盒测试**：第一轮 12 bug（已修）、第二轮 8 bug（已修）、**第三轮 9 bug（P0 已修，剩 8 项）**；
- **P0 上传闭环已验证**：`POST /api/videos`（**必须带 `Idempotency-Key`**）→ 202 → 状态 `done` → publish `{"ok":true}` → feed 第一条（video_id 78）；
- **公网**：`8.148.80.173:30001`，**当前已停**（2026-11-30 按用户要求关闭，30001 空闲，30000 是 coturn 未动）。

### ③ 转译器

- **205 golden checks / 0 failures**（命令：`cd tools/go2cpp-transpile && bash run_golden.sh`）；
- **已支持**：多包 + go.mod + CMake 多 target、goroutine/chan/select(+nil 守卫)、sync(WaitGroup/Mutex/RWMutex/Once)/context/time、http server+client+Post、tcp echo server+client、8 个标准库（fmt/strings/strconv/errors/math/url/filepath/os）、切片/struct/sort.Ints/sort.Slice/bytes.Buffer、方法（值接收者）/map/io.ReadAll/io.Copy/[]byte、`interface{}`+类型断言+`errors.Is`；
- **未支持（如实）**：非空接口（方法集/虚基类）、`errors.As`/`Wrap`、`encoding/json`（反射）、`reflect`、`cgo`、`plugin`；
- 详见 `docs/reports/t3/task100-p1-2026-11-30.md` + `docs/plans/task100-agent-prompt-2026-11-30.md`。

## 三、剩余工作（按优先级）

### P0（必须先做，有用户可见影响）

| # | 项 | 验收 |
|---|---|---|
| 1 | **抖音第三轮 8 个 bug**（见 `docs/reports/douyin-user-bugs-3-2026-11-30.md`）：取关、回复通知收件人、点赞/粉丝通知、审核后台越权、feed 坏视频、夜间对比度、断网提示、其余 | 每个：复现 → 修 → 验证 → commit（引用 BUG-N）→ 更新文档「已修 @commit」 |
| 2 | **推送**（远端落后本地）：`python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py` | `git ls-remote` 的 `main` == 本地 HEAD |

### P1（重要但不阻塞）

| # | 项 | 验收 |
|---|---|---|
| 3 | **转译器 P6**：非空接口 / `errors.As` / `encoding/json` | 205 → ≥220 checks、输出与 `go run` 逐字节一致 |
| 4 | **抖音公网复验**：修完 8 bug 后部署公网 → headless 全流程 → **用完关掉**（用户明确要求别常驻） | 上传闭环 + 8 bug 全绿 |
| 5 | **库侧 C 项**：examples（各模块最小示例）、bench 归档、Windows 实机验证 | 每项有可跑命令 + 数字 |

### P2（可选/长期）

| # | 项 |
|---|---|
| 6 | 18 类语法全表（`docs/research/go-syntax-2026-11-30.md` 的 S/M/L 逐项落地） |
| 7 | cachegrind（WSL2 无 perf，需裸机） |
| 8 | 抖音剩余功能（@提及、私信、青少年模式真实时长、HLS、举报拉黑闭环） |

## 四、硬约束（违反即失败）

1. **不把失败写成通过**；未做项必须列明理由；
2. **每轮 ≥1 commit 或文件改动**——禁止只汇报「HEAD/状态/下一步」；
3. **UI 测试必须 headless**（Playwright `headless=True`）——不弹窗、不抢焦点；
4. **端口**：只用 **30010–30019**（30000=coturn、30001=公网抖音、30080=本地抖音）；
5. **`src/**`、`include/**` 只读**（除非明确做库侧任务）；转译器/抖音 agent 不许改；
6. **提交指名文件**（禁 `git add -A`、裸 `git commit`）；
7. **改公共头必须全量重编**（否则 ABI 混合 → `stack smashing`）；
8. **性能比值 ≤1.1×**（5 轮中位 + CV<5% + `taskset` 绑核 + 同窗对照）；
9. **公网用完关掉**（用户明确要求）；
10. **结论必须带**：`file:line` / 命令+数字 / commit hash。

## 五、命令速查

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 构建
ninja -C .build-p204 -j2 douyin          # 只编抖音
cmake --build .build-p204 --parallel     # 全量（改公共头时）

# 测试
ctest --test-dir .build-p204 -j2 --output-on-failure      # 396
cd user/modules/app/douyin && python3 scripts/e2e_flow.py # E2E（期望 0 错误）
cd tools/go2cpp-transpile && bash run_golden.sh           # 转译器（期望 checks=205 failures=0）

# 本地抖音（30080）
pkill -x douyin; sleep 1
(setsid .build-p204/user/modules/app/douyin/douyin --serve --config config.ini >/tmp/douyin_local.log 2>&1 &)
sleep 3; curl -s -o /dev/null -w "local=%{http_code}\n" http://127.0.0.1:30080/

# 推送（**必须在 Windows 侧**——WSL 内 GitHub DNS 被劫持）
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py     # 408/502 重试

# 部署 / 重启公网（用完关）
tar czf /tmp/douyin-deploy.tar.gz .build-p204/user/modules/app/douyin/douyin \
  user/modules/app/douyin/static/{app.js,styles.css,index.html} \
  user/modules/app/douyin/data/douyin.db
SSH_ASKPASS=/tmp/askpass.sh SSH_ASKPASS_REQUIRE=force setsid -w scp \
  -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
  /tmp/douyin-deploy.tar.gz root@8.148.80.173:/tmp/
ssh root@8.148.80.173 "pkill -x douyin; sleep 2; cd /opt/douyin && tar xzf /tmp/douyin-deploy.tar.gz; \
  rm -f user/modules/app/douyin/data/douyin.db-wal user/modules/app/douyin/data/douyin.db-shm; \
  cd user/modules/app/douyin; \
  LD_LIBRARY_PATH=/opt/douyin/.build-p204 setsid -f \
  /opt/douyin/.build-p204/user/modules/app/douyin/douyin --serve --config config.ini >/tmp/douyin.log 2>&1; \
  sleep 3; pgrep -x douyin; curl -s -o /dev/null -w 'local=%{http_code}\n' http://127.0.0.1:30001/"
# 关掉
ssh root@8.148.80.173 "pkill -x douyin; sleep 2; pgrep -x douyin || echo no_douyin"
```

**踩过的坑**：
- `pkill -f "douyin --serve"` **会杀 ssh 自己** → 用 `pkill -x douyin`；
- 上传**必须带 `Idempotency-Key`**（否则 400 `idempotency_key_required`）；
- 服务器 DB 损坏 → 用 `data/backup-*/douyin.db` 恢复 + **删 `-wal`/`-shm`**；
- 服务器缺 ffmpeg → 上传报 `ffprobe not found`（**已装 6.1.1**）；
- **SIGPIPE** → 浏览器中止视频连接会杀进程（**已 `SIG_IGN`**）；
- **`git checkout` DB 时服务在跑** → DB 损坏（先停服务再 checkout）。

## 六、文档索引（按序读）

| 文档 | 内容 |
|---|---|
| `docs/longrun/98b-handoff-deep.md` | **深度交接**：33 模块职责/关键文件/测试 + 5 个流程 + 两子线 |
| `docs/longrun/98-handoff.md` | 摘要（8+6+4+5 项） |
| `docs/reports/douyin-user-bugs-3-2026-11-30.md` | **第三轮 9 bug**（复现/截图/修复要点） |
| `docs/reports/douyin-user-bugs-2-2026-11-30.md` | 第二轮 8 bug（已修） |
| `docs/reports/douyin-user-bugs-2026-11-30.md` | 第一轮 12 bug（已修） |
| `docs/plans/douyin-requirements-2026-11-30.md` | 抖音 10 业务方面 + S1–S11 稳健性 |
| `docs/plans/task100-agent-prompt-2026-11-30.md` | 转译器长期任务提示词（Phase A–D + P2–P5 已按它完成） |
| `docs/reports/t3/task1-final-2026-11-30.md` | 库侧终局（9 项 D2 + 未达标如实） |
| `docs/reports/t3/dependencies-2026-11-30.md` | 依赖分级（CORE_ONLY 零第三方证据） |

## 七、汇报格式（8 字段，≤15 行）

```
任务：<子项目 · 子项> @ <HEAD>
结论：完成 / 部分完成 / 阻塞
变更：<文件 + 行数 + 关键 diff>
验证：<命令 + 数字>
变异：<改坏→红→还原绿，或写「不适用 + 替代证据」>
未做：<清单 + 每条理由>
风险与回滚：<影响面 + revert 方式>
下一步：<一个具体动作>
```

## 八、定时任务

自己建：`schedule_create`（`title="Go2Cpp 全项目推进"`，`rrule="DTSTART;TZID=Asia/Shanghai:20261201T150000\nRRULE:FREQ=MINUTELY;INTERVAL=20;COUNT=100"`，`target=this_session`）。达成停止条件后自己停掉。

===== 提示词结束 =====

## 备注（给用户）

- 本提示词覆盖**全部三块任务**；只做抖音可用 `docs/plans/douyin-handoff-prompt-2026-11-30.md`（更聚焦）；
- 本地 HEAD `6d22f770`，**远端可能落后**（`62c60fb3`）——接手 agent 第一件事应是推送；
- 公网抖音**已停**（30001 空闲，coturn 保留）。
