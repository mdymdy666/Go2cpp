# Go2Cpp 项目交接文档（98-handoff）

> **给接手的 agent**：先读第 0 节，再按第 1→8 节顺序读。每节末尾有「引导点」，共 **96 个**，覆盖架构、模块状态、douyin 应用、demo 套件、验证基线、运行部署、已知坑、回复格式。
> 本文件只写「事实 + 指针」，不写感想；所有数字都可在仓库里用给出的命令复算。

---

## 0. 怎么用这份文档（6 点）

| # | 引导点 | 你要做什么 |
|---|---|---|
| 0.1 | 真树路径 | `/UserData/CodexWorkSpace/Go2cpp`（WSL2）。**不是** `E:\CodexWorkspace\Go2Cpp`（旧副本，无 `src/`） |
| 0.2 | 开工三步 | `cd <真树> && git log -1 --oneline && git status --short && ls src/ include/` |
| 0.3 | 分支 | `feat/isolated`（与 `main` 同步）。远端：GitHub `mdymdy666/Go2cpp`；课程仓库 `git.wpsit.cn/hzau-2028-cpp-tasks/mingdongyang`（`master`） |
| 0.4 | 构建目录 | `.build-gmp`（**唯一主构建**，勿删）。**并行 agent 必须用独立目录** `.build-<name>` |
| 0.5 | 本文档不替代 | `docs/longrun/task-ledger-2026-12-01.md`（流水台账，~2000 行）与 `docs/longrun/PROGRESS-*.md`（阶段快照） |
| 0.6 | 读的顺序 | 本文 → 台账最后 200 行 → `demo/README.md` → `docs/modules/*.md`（按需） |

---

## 1. 项目总览（10 点）

| # | 引导点 | 事实 |
|---|---|---|
| 1.1 | 项目是什么 | C++ 实现的「Go 运行时能力」基座：GMP 调度器 + Fiber + libc hook + bento 事件驱动 + 存储 + 网络 + 自研 WebRTC + 隧道 + MCP 框架 |
| 1.2 | 规模 | `src/` 216k 行 / 289 文件；`include/` 160k 行 / 478 文件；`tests/` 372k 行 / 678 文件；`mcp/` 18k 行 / 87 文件；`user/` 37k 行（含 douyin）；`demo/` 31k 行（6 个套件） |
| 1.3 | git | **2,554 commits**、**5,352 tracked files** |
| 1.4 | 构建 | CMake + Ninja，C++17 默认（C++20 有 CI 矩阵）；`.build-gmp` 为 Release |
| 1.5 | 入口 | `include/go2cpp/` 是公开头；`src/` 是 32 个模块实现 |
| 1.6 | 应用 | `user/modules/app/douyin/`（抖音演示）、`user/modules/app/bilibili/`（B 站演示） |
| 1.7 | 测试 | `tests/` 678 个测试源；`ctest` 可全跑（Linux/WSL2）；Windows MSVC 有单独验证轮 |
| 1.8 | 文档 | `docs/` 1,070 篇；模块文档在 `docs/modules/*.md` |
| 1.9 | 演示 | `demo/` 6 个套件（30301–30306）+ `examples/gmp_demo`（30200/30201，被 demo 复用为「GMP 指标源」） |
| 1.10 | 当前状态 | 6 个 demo 全部验收（31,043 行 / 425 项检查 / 6/6 公网 200）；douyin 公网服务**已按用户要求关闭**；`mingdongyang.zip`（视频+README）已交付 |

---

## 2. go2cpp 基座模块（32 个模块，按 loc 排序，25 点）

> 数据：`src/` + `include/` 合计 loc；「状态」= 有无测试/文档/被 douyin 或 demo 使用。

| # | 模块 | loc | 状态 | 说明 |
|---|---|---|---|---|
| 2.1 | `bento` | 38,232 | ✅ 测试+文档 | 跨平台事件驱动网络（HTTP/WS/QUIC/BWE），douyin 用它做对照 server |
| 2.2 | `concurrency` | 22,858 | ✅ 核心 | **GMP 调度器 + Fiber + channel + work-stealing**；`sync::Mutex/CondVar/WaitGroup/Future`；libc hook 在 `os`/`platform` 配合 |
| 2.3 | `network` | 21,398 | ✅ 测试+文档 | socket/HTTP/1.1/HTTP2/HTTP3/hook/io_uring/多路复用；douyin 118 条 API 全靠它 |
| 2.4 | `media` | 19,687 | ✅ 测试 | **自研 WebRTC**：RTP/RTCP/SRTP/DTLS-SRTP/RTX/NACK/TWCC/GCC/jitter buffer；**douyin 未用**，只在 `demo/03` 真实调用 |
| 2.5 | `os` | 18,259 | ✅ | 进程/文件/信号/系统监控；libc hook 的落点 |
| 2.6 | `tunnel` | 11,943 | ✅ 测试 | 反向隧道/TLS/Schannel；公网 30001/30003 靠它（脚本 `scripts/` 配合） |
| 2.7 | `debug` | 11,622 | ✅ 核心 | `/debug/scheduler|fibers|sync|events|resources|dump`；`DebugServer::RegisterScheduler` |
| 2.8 | `p2p` | 11,358 | ✅ 测试 | ICE/STUN/TURN/NAT 穿透；`demo/04` 用 |
| 2.9 | `storage` | 10,679 | ✅ 测试 | SQLite/KV/LevelDB 封装；**douyin 的 DB 全部走它**（0 处直接 sqlite3） |
| 2.10 | `app` | 8,754 | ✅ | 应用框架（KvTable、配置、中间件） |
| 2.11 | `distributed` | 4,766 | ✅ 测试 | 选主/租约/分布式锁/一致性/故障注入；`demo/05` 用 |
| 2.12 | `config` | 4,551 | ✅ | ini/env/分层配置 |
| 2.13 | `rd_net` | 4,170 | ✅ | RDMA/高性能网络（部分平台） |
| 2.14 | `rpc` | 3,872 | ✅ 测试 | RPC 框架 |
| 2.15 | `json` | 2,701 | ✅ | 手写 JSON（SAX/DOM）；douyin 请求/响应编解码 |
| 2.16 | `metrics` | 2,371 | ✅ | 指标采集 |
| 2.17 | `relay` | 2,396 | ✅ | 中继/转发 |
| 2.18 | `hash` | 1,721 | ✅ | MD5/SHA/CRC |
| 2.19 | `logging` / `log` | 1,798 / 224 | ✅ | 日志 |
| 2.20 | `encoding` | 1,524 | ✅ | base64/hex/url |
| 2.21 | `reflect` | 1,497 | ✅ | 反射辅助 |
| 2.22 | `frame` | 657 | ✅ | 帧同步/序列化 |
| 2.23 | `math` | 1,062 | ✅ | 数学/统计 |
| 2.24 | `platform` | 1,112 | ✅ | Linux/Windows 抽象（TLS、syscall） |
| 2.25 | `p2p`/`tunnel`/`relay` 的共用 | — | — | 公网穿透三件套，见第 6 节 |

**其余模块**（`bufio`/`cache`/`compress`/`container`/`core`/`detail`/`error`/`go`/`net`/`path`/`resilience`/`scheduler`/`sync`/`tools`）在 `include/go2cpp/` 下，多数是头文件级工具，被上面模块复用。

> **关键实现差异**：`concurrency` 是「自研 GMP + libc hook」；`bento` 是「事件驱动 + 线程池」；两者在 douyin 里**都有适配层**（`gmp_http_server.cpp` vs `bento_adapter.cpp`），可切换对照。

---

## 3. douyin 应用（15 点）

| # | 引导点 | 事实 |
|---|---|---|
| 3.1 | 位置 | `user/modules/app/douyin/`（31 文件 / **16,560 行 C++**） |
| 3.2 | 服务端 | `server/gmp_http_server.cpp`（638 行）用 `go2cpp::http::Server` + `Scheduler`；`handlers.cpp` 5,700 行（118 条路由） |
| 3.3 | 并发 | 所有请求跑在 Fiber 上；`sync::Mutex` 40 处、`CondVar` 2 处（`/debug/sync` 的 `fiber_waiters` 可证） |
| 3.4 | 存储 | `store/` 用 `go2cpp::storage::DB`（SQLite + WAL）；`schema.sql` 建表；**0 处直接 `sqlite3_*`** |
| 3.5 | 鉴权 | `server/auth.h`（JWT-ish + session），登录/注册/封禁 |
| 3.6 | 前端 | `static/app.js`（**289 KB 原生 JS，无框架**）+ `styles.css` 52 KB + `index.html`；`vendor/hls.min.js` |
| 3.7 | 竖屏模式 | `static/portrait.js`（40 KB）+ `portrait.css`（14 KB）；设置里切换，`localStorage douyin_ui_mode`；verify 29 项 |
| 3.8 | 直播 | **MediaMTX v1.15.5（Go 外部二进制，47.9 MB）** + `/whip` `/whep` `/hls` 路由；**媒体不是 go2cpp** |
| 3.9 | 公网 | SSH 隧道 → 30081 TLS 代理（`scripts/tls_proxy.py`）→ 30080/8888/8889；自签 CA `static/douyin-ca.crt` |
| 3.10 | 调试 | `/debug/scheduler` 等由 `go2cpp::debug::DebugServer` 提供（`GO2CPP_DEBUG_HTTP_PORT=39115`） |
| 3.11 | go2cpp 占比 | 后端链路 **~87.6% 代码量 / 100% 运行时**；能力面 **4/6**；媒体/前端 **0%**（见 3.12） |
| 3.12 | 占比口径 | 别只给一个数：代码量 87.6%、能力面 66.7%、运行时 100%、系统整体（含媒体/前端）≈65% |
| 3.13 | 已知短板 | 直播媒体靠 MediaMTX；前端无框架；公网穿透靠 SSH 隧道（非 wireguard） |
| 3.14 | 历史事故 | 生产 DB 被直接写坏过（`SQLITE_CORRUPT`）→ **禁止 agent 碰 `data/douyin.db`**；恢复方式见台账 |
| 3.15 | 启动 | `bash scripts/restart_stack.sh`（18 项验证到 `STACK OK`）；关闭：按 PID `SIGTERM`（见第 6 节） |

---

## 4. 6 个 demo 套件（10 点）

| # | demo | 端口 | 行数 | verify | 能力 |
|---|---|---|---|---|---|
| 4.1 | `01-gmp` | 30301 | 6,018 | 69/0 | GMP 调度/Fiber/sync 原语/std::mutex 对比/GMP vs bento |
| 4.2 | `02-mcp-monitor` | 30302 | 5,428 | 49/0 | **C++ MCP**（`mcp_core`）+ API-key + tools/call + `-32001` |
| 4.3 | `03-media-webrtc` | 30303 | 5,214 | 87/0 | RTP/RTCP/SRTP/jitter/NACK-RTX/TWCC-GCC |
| 4.4 | `04-p2p` | 30304 | 4,761 | 60/0 | STUN/候选/打洞/TURN/NAT |
| 4.5 | `05-distributed` | 30305 | 5,060 | 49/0 | 选主/租约/锁/一致性/故障注入 |
| 4.6 | `06-network-storage` | 30306 | 4,562 | 111/0 | HTTP 压测/SQLite 索引/事务/KV compaction |
| 4.7 | 总目录 | — | — | — | `demo/README.md`（编译/启动/验收/公网地址/停止） |
| 4.8 | 公网 | — | — | — | `https://8.148.80.173:30001/demo/0N/`（`tls_proxy.py` 的 `/demo/0N` 路由） |
| 4.9 | 视频 | — | — | — | `docs/demos/demo-videos/*.mp4`（6 段 1920×1080/25fps/≥24s） |
| 4.10 | 约束 | — | — | — | 只占 30301–30306；不碰 30080/39115/30200/30201（30201 只读） |

---

## 5. 验证与质量基线（15 点）

| # | 引导点 | 事实/命令 |
|---|---|---|
| 5.1 | 编译 | `cmake --build .build-gmp --target <t> -j8`，0 error 0 warning 是门槛 |
| 5.2 | 单元测试 | `ctest --test-dir .build-gmp`（678 测试源；Linux 全绿；Windows 有单独轮次） |
| 5.3 | demo 验收 | `python3 scripts/verify_demo0X.py` → `checks=N failures=0`（合计 **425 项**） |
| 5.4 | douyin 冒烟 | `bash scripts/verify_stack.sh`（18 项 → `STACK OK`） |
| 5.5 | 多用户 | `scripts/verify_multi_user_20_scenarios.py`（**必须隔离实例**，别打生产） |
| 5.6 | 稳定性 | 10 套件 415/0、RSS +0.00%、FD +0%、healthz 30/30 |
| 5.7 | 性能基线 | WHEP 延迟 223ms vs HLS 2030ms；100 房间 P99 198.8ms；API P99 0.6–1.0ms；feed P99 1.94ms |
| 5.8 | GMP 实测 | 100 并发：runnable 0→56、每 P queued [15,14,14,13]、park/wake +15999、steal +424、fiber_waiters=3 |
| 5.9 | 媒体实测 | SRTP 往返 300/300、篡改拒绝 50、重放拒绝 20/20、NACK 恢复率 95.2% |
| 5.10 | 存储实测 | SQLite 事务 vs 逐条 17.14x；索引前后 2.49x；KV compaction 5 次 |
| 5.11 | 变异要求 | 修复/新增接口必须「改坏→红→还原→绿」 |
| 5.12 | 证据标准 | 每个结论给 `file:line` / 命令+数字 / commit hash；禁止「应该没问题」 |
| 5.13 | 失败纪律 | **失败必须写成失败**；未做项必须列明 |
| 5.14 | 提交纪律 | 指名 `git add <path>` + `git commit -m ... -- <path>`；**禁止 `git add -A` / 裸 commit** |
| 5.15 | 推送 | Windows 侧 `python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py`（WSL 的 `git push` 因 DNS 不可用） |

---

## 6. 运行 / 部署 / 运维（12 点）

| # | 引导点 | 命令/事实 |
|---|---|---|
| 6.1 | 起全栈 | `bash scripts/restart_stack.sh`（douyin 30080 + 代理 30081 + MediaMTX 8888/8889/1935 + 双隧道 30001/30003） |
| 6.2 | 验证 | `bash scripts/verify_stack.sh` → `STACK OK` |
| 6.3 | 关全栈 | 按 PID `SIGTERM`；**不要 `pkill -x`** |
| 6.4 | 公网入口 | `https://8.148.80.173:30001`（自签 CA）；`/whep` `/whip` → 8889；`/hls` → 8888；`/demo/0N` → 3030N；其余 → 30080 |
| 6.5 | TCP ICE | 30003 隧道（`webrtcAdditionalHosts` 含 `8.148.80.173`） |
| 6.6 | GMP 指标源 | `GO2CPP_DEBUG_HTTP_PORT=30201 ./.build-gmp/gmp_demo`（30200 业务 / 30201 debug），demo 01/02/06 读它 |
| 6.7 | MCP 演示 | `MCP_API_KEY=demo-key ./.build-gmp/demo02_mcp --port 30302 --no-stdio` |
| 6.8 | 竖屏 UI | douyin 设置 →「界面模式 → 竖屏模式」；`localStorage douyin_ui_mode=portrait` |
| 6.9 | 数据库 | `user/modules/app/douyin/data/douyin.db`（WAL）；**agent 禁止直接写**；备份用 `VACUUM INTO` |
| 6.10 | 隔离实例 | 端口 30196–30199、`/var/tmp/douyin-*`、`cp -al data/media`；需 `DOUYIN_ADMIN_USERS=user01` |
| 6.11 | 课程仓库 | `https://git.wpsit.cn/hzau-2028-cpp-tasks/mingdongyang` → `ClassExamProject/go2cpp/`（`master`，4,361 文件） |
| 6.12 | 交付包 | `D:\Users\m\Downloads\mingdongyang.zip`（62.7 MB：`douyin-today.mp4` + `README.md`） |

---

## 7. 已知问题与纪律（15 点）

| # | 引导点 | 内容 |
|---|---|---|
| 7.1 | **P0 历史** | 生产 DB 损坏（agent 直接写 `data/douyin.db`）→ 恢复=备份+`seed_comments_real.py --apply`；**禁止再直接写** |
| 7.2 | **P1 未修** | H55：被封禁用户的内容仍在 feed/详情可见（`handlers.cpp:1827` BanGate 只拦 token） |
| 7.3 | **并行 agent** | 每 agent 独立 build 目录 `.build-<name>`；**禁止共用 `.build-gmp`**（会清掉主 target，曾导致 douyin 二进制丢失、生产 502） |
| 7.4 | **文件所有权** | 派单必须写「可改 / 只读 / 禁止」；共享文件（根 `CMakeLists.txt`、公共头）同一时刻只 1 个 agent |
| 7.5 | **端口隔离** | 每个 agent 独占端口段（demo 用 30301–30306）；禁止复用 |
| 7.6 | **不中断写代码的 agent** | 用户明确批评过：**先等交付再派审查**（教训已入台账） |
| 7.7 | **生产禁区** | agent 不许碰 `data/douyin.db`、不许 kill/重启 30080、不许 `pkill -x` |
| 7.8 | **30000/30002** | 属于别人（turnserver/relayd），**永远不杀** |
| 7.9 | **超时纪律** | 子 agent 80% 时间点主动汇报；连续 2 次失败换方案（三击规则） |
| 7.10 | **汇报格式** | 完成/部分完成/阻塞三选一；每个结论带 file:line 或命令+数字或 commit |
| 7.11 | **禁止空转** | 禁止「执行。快。省 token」式输出；每轮必须有工具调用或文件改动 |
| 7.12 | **验证真实性** | 「重启了」≠「生效了」：要比 `mtime`/`/proc/<pid>/exe`/版本号 |
| 7.13 | **视频规范** | 1920×1080、`viewport=record_video_size`、`dsf=2`、**`-r 25`**（源 25fps，补 30 会卡）、4M ABR、每段 ≥20s |
| 7.14 | **桌面录制** | 会抢用户鼠标键盘；用户在场时**先问**再操作 |
| 7.15 | **凭据** | 课程仓库凭据**不落盘**（不写仓库/不写台账/不写 commit） |

---

## 8. 回复格式标准与自由（10 点）

| # | 引导点 | 规则 |
|---|---|---|
| 8.1 | **状态块**（首选） | `已完成 / 新增 / 下一步` 三行；下一步必须是**一个具体动作或一个具体问题** |
| 8.2 | **交付报告**（8 字段） | 任务 @ HEAD / 结论（完成·部分完成·阻塞）/ 变更 / 验证（命令+数字）/ 变异 / 未做+理由 / 风险与回滚 / 下一步 |
| 8.3 | **数字必须可复算** | 给命令与输出，不只给结论；如 `checks=49 failures=0` |
| 8.4 | **保留自由** | 8.1/8.2 是最小集；可以加**表格、截图、mermaid、命令块**，但**不得删掉「验证证据」与「未做项」** |
| 8.5 | **简洁** | 默认 ≤25 行；用户要细节时再展开（用户明确嫌啰嗦时**先给一个数**） |
| 8.6 | **中文** | 思考与汇报一律简体中文；代码/路径/API 保留原文 |
| 8.7 | **不辩解** | 被指出问题时：承认→修→给证据 |
| 8.8 | **不夸大** | 外部件（MediaMTX/SQLite/前端）不算 go2cpp 能力；占比要**说清口径** |
| 8.9 | **失败即失败** | 未跑通就写「未跑通」+ 原因 + 下一步；禁止把失败写成通过 |
| 8.10 | **交接时** | 若要交接：写 `99-handoff.md`（同本文格式），用 `subagent`（**不要 `subagent_fork`**，会传染上下文） |

---

## 附：96 个引导点索引

- 0 节：0.1–0.6（6）
- 1 节：1.1–1.10（10）
- 2 节：2.1–2.25（25）
- 3 节：3.1–3.15（15）
- 4 节：4.1–4.10（10）
- 5 节：5.1–5.15（15）
- 6 节：6.1–6.12（12）
- 7 节：7.1–7.15（15）
- 8 节：8.1–8.10（10）

**合计 96 点**（≥40，≤100）。

> 最后更新：2026-12-05，HEAD `8c18e80d`（feat/isolated）。
> 维护者：当前 agent。下一任交接时请更新 HEAD 与差异。
