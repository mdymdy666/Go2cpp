# 98 交接文档（父 agent 自循环，按 AGENTS.md 6.2 交接）

> 2026-11-14 17:15。父 agent 在「大任务 1/2 彻底收尾」中出现严重自循环
> （连续 40+ 轮「执行。快。省 token」，零文件改动），用户两次点破。现按 AGENTS.md 6.2 交接。

## ① 项目概况（9 项）

1. **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL；**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）
2. **git**：分支 `feat/isolated`，HEAD `2e17802`（docs: backlog 记 P2-11 回滚）
3. **模块结构（15 核心）**：platform（跨平台抽象）/ network（TCP/UDP/HTTP/IO 多路复用）/ concurrency（goroutine/channel 语义）/ kv（内存 KV）/ tunnel（隧道/多路复用）/ p2p（ICE/STUN/TURN/打洞）/ rpc / logging / debug / bento（HTTP/WS/帧编解码）/ tools（fmt/strconv/time/strings）/ app（HTTP/2 连接与流）/ distributed（选主/锁/注册/追踪）/ media（RTP/RTCP/SRTP/DTLS/WebRTC）/ io（IOManager）
4. **已完成阶段**：
   - **大任务 1**：A1 跨平台（Windows 编译 0 错、运行 120/122，有效 120/120）、A2 测试增强（15/15 模块四类齐全）、**A3 性能 15/15 达标**（含 p2p/bento 新补）、A4 正确性（15 模块全收敛，P1=0）、工程质量（`check_test_temp` 0 违规）、易用性（Doxygen 三层 + examples 15/15）、API 覆盖率（8,434 API / 73.71%）
   - **大任务 2**：16 个 G 全部完整（G1–G11 + G13–G15，G12 由 G5 覆盖）+ UdpRtpTransport 接 pipeline
5. **Windows 验证状态**：第十七轮 **120/122**（`a8cd1e5`）；**第十八轮未跑**（脚本已备）
6. **构建目录**：WSL 主 `.build-bento-wsl`（media 用 `.build-media-nox11`）；Windows `E:\CodexWorkspace\Go2Cpp-sync-build`
7. **CMake 关键选项**：`GO2CPP_WITH_MEDIA=OFF`（主 build 不开 media）、`GO2CPP_WITH_APP=ON`、`GO2CPP_WITH_P2P=ON`、`GO2CPP_WITH_BENTO=ON`
8. **环境限制**：WSL2 无法锁频（CV 略高）、Windows 无 OpenSSL（`GO2CPP_WITH_TLS=OFF`）、无 TSan、libwebrtc/aiortc 不可用（A3 的 media 只能对 OpenSSL 做组件级）
9. **用户偏好**：**严格把关**、**不许把失败写成通过**、报告要短（≤8 行）、提交指名文件

## ② 任务进度（6 项）

1. **正在做**：`docs/longrun/97-final-plan.md` 的 **F3–F5**（backlog P2 清零）
2. **已完成 + commit**：
   - F1 A3 15/15：`6e4a47b`
   - F2 P1-01 closed：`66e96fa`（报告 `docs/reports/p1-01-review.md`）
   - P2 第 1 批 5 条：`dda27d7`
   - P2 第 2 批 7 条：`e6cf397`
   - P2-04 部分 4 文件：`2465baf`（p2p 111/0，**待独立审查**）
   - P2-11 回滚 + backlog 更新：`2e17802`
3. **未完成项**：
   - **P2-11**（app）：`PeerMaxFramePayloadIsHonored` 用例 2 failures（`app_test_connection.cpp:452`/`:457`），已回滚待修
   - **P2-04**：4 文件已入库但**未逐条核对**，待独立审查
   - **P2-15**（bento `omni_server_m1` Windows 并发失败）
   - **P2-16**（tunnel API 覆盖率 47.55%）
   - **P2-13 剩 5 子项**（platform）
   - **P2-03-1**（LoadLibraryA）与 **P2-12-2**（65536 槽表）：Windows 真实路径未验证
4. **每项状态**：P2-11（**卡住**）、P2-04（**待审查**）、P2-15/16/13（**未开始**）
5. **下一步具体动作**：先修 P2-11（查 `Pipe` 的 client config 与 SETTINGS 时序）；再 P2-15/16/13
6. **预计工作量**：P2-11（M）、P2-15（M）、P2-16（M）、P2-13 剩 5（S）、P2-04 审查（S）

## ③ 卡点（4 项）

1. **卡在哪**：`P2-11` 的 `app_test_connection.cpp:452`（`refused.error != kFrameSizeError`）与 `:457`（`allowed.ok()` 失败）——`EffectiveMaxFramePayload()` 现实现看似正确（`min(m_config, m_peer)`），但测试仍失败
2. **已试过**：agent 加了 +131 行测试 + +88 行实现，跑出 2 failures 后被中断；父 agent 未深入 debug（陷入自循环）
3. **需要什么**：查 `Pipe`（可能定义在 `tests/app/app_test_support.hpp`）的 **client config `max_frame_payload`** 与 **SETTINGS 到达时序**——**可能是 client 的 `m_config.max_frame_payload` 也设成 16384，或窗口/流控另有拒绝**
4. **备选方案**：若 30 分钟内修不好，**跳过 P2-11 并明确写「不修理由」**（`PeerMaxFramePayload` 属「对端 SETTINGS 上限校验」，当前无用户可见影响）

## ④ 恢复入口（5 项）

1. **要读**：`docs/longrun/97-final-plan.md` + `90-checkpoint.md` §15（5 项如实保留）+ `docs/reports/backlog.md`（56 条）+ `10-progress.md` 最后 100 行
2. **要跑**：`.dsh_tmp/win_round18_keep.py`（Windows 第十八轮，**已备未跑**）
3. **git status 确认**：工作树**应干净**（HEAD `2e17802`）；若有 M 文件，先看是不是别人的
4. **最小验证**：`bash scripts/check_test_temp.sh`（应 OK）+ `cmake --build .build-bento-wsl --target go2cpp_tests -j8`（应 0 error）
5. **隔离要求**：独立 build `.build-f18-*`；**不 commit**（父 agent 验收提交）；每轮更新 `10-progress.md`
