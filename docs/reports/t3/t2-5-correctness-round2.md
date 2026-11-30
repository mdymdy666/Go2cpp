# T2-5 正确性二轮：media / p2p 全量复跑

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 基线：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本），`feat/isolated` @ `f1edeeb`。
- 构建：独立 `.build-t267`（Ninja，Release，`GO2CPP_BUILD_TESTS=ON`，`GO2CPP_WITH_MEDIA=ON`，`GO2CPP_WITH_P2P=ON`，CMake 3.28.3）。
- 命令：`ctest --test-dir .build-t267 -R '^media_' -j4`；`ctest --test-dir .build-t267 -R '^p2p_' -j4`。
- 口径：本报告数字均为 2026-11-28 本轮实测；「19/10」是 2026-11-27 审计口径，当前 HEAD 实际注册 20/11。

## 1. 运行结果

| 套件 | 注册 | passed | failed | skipped | 耗时（-j4） | checks |
|---|---:|---:|---:|---:|---:|---:|
| media（`^media_`） | 20 | 20 | 0 | 0 | 4.02 s | 542,428 |
| p2p（`^p2p_`） | 11 | 11 | 0 | 0 | 8.27 s | 6,977+（9 项显式输出 checks） |

- media checks 求和：`40+491+281+2056+359+31800+4553+17476+184+555+250+271+70511+2504+69+1318+13+409355+282+60 = 542,428`；比 `module/media.md` §5.1 的 542,359 多 69（即 `media_t4_audit`）。
- media **首轮** `-R 'media' -j4` 出现 **1 failed**：`media_capture` 1,318 checks / 204 failures，输出 `[SKIP] WSLg XWayland rejects XGetImage on root window (BadMatch)`；随后 5 次复跑（3 次单跑 + 2 次 `-j4` 全量）全部 **PASS**。归因：WSLg XWayland 的 `XGetImage` 状态敏感（首轮冷启动），非产品代码回归；`DISPLAY=` 时 0.01 s SKIP。该测试「`Skip()` 只打印不中断」是已知测试侧环境适配缺陷，不在本轮可改范围（`tests/media/**` 只读）。
- p2p 11/11：`stun 2341`、`p2p 112`、`tcp_punch 1`、`interprocess 4`、`ice_switchover 3938`、`relay_refresh 46`、`turn_allocate 254`、`turn_permission 248`、`public_api_surface 33`；`peer_validation` / `relay_stop` 无 checks 行但 PASS。

## 2. 逐文件覆盖核对（对照 `module/media.md` §10.3 四类矩阵）

> 四类口径：①配置/统计 struct 字段（脚本误报）②访问器/getter ③同名重载/构造/工厂 ④低层/平台分支。
> 「已覆盖」= 该文件对核心 API 有直接调用断言；「抽样」= 只经管线间接或少量断言；「未覆盖」= 无断言/仅特征化。

| 测试文件 | checks | 已覆盖 | 抽样 | 未覆盖 |
|---|---:|---|---|---|
| `test_audio.cpp` | 409,355 | 音频格式/G.711 穷举/PCM 1e5 帧/Opus 往返/RTP 分片/抖动/UDP 回环/1e7 压测 | PulseAudio smoke（无设备时 SKIP） | Opus PLC 深度、真实采集设备时序（④平台分支） |
| `test_jitter_buffer.cpp` | 17,476 | `Push/Pop/FrameJitterBuffer/MissingSeqs/OnNackSent`、回绕/迟到/1e6 帧 | 访问器（`queue_size` 等）随行为断言 | D3 重锚仅特征化；D9 32 位转换（②访问器） |
| `test_srtp.cpp` | 250 | RFC 3711 B.2/B.3、FIPS-197、RFC 2202、篡改/重放/ROC、G6 密钥衔接 | `SetMasterKey` 多路径 | D1 ROC 下溢（特征化在 `t4_audit`）；真实 DTLS 协商（D7，③工厂 `CreateDtls`） |
| `test_sfu.cpp` | 31,800 | 9 个 `SfuRouter` API、生命周期/级联/1e6 帧 | 统计访问器 | D6 异常路径（仅 `t4_audit` 特征化） |
| `test_e2e.cpp` | 359 | 8 场景（静止/拖动/滚动/噪声/raw 兜底/丢片恢复） | 真实 X11 采集（无 DISPLAY SKIP） | 1080p（WSL UDP rmem 208KB 限制，环境） |
| `test_t4_media_audit.cpp` | 69 | 6 类缺陷特征化（SRTP replay/ROC、jitter 重锚/截断、SFU 生命周期、DTLS） | — | 无（缺陷锁存：修 D1/D3/D4 后须翻断言） |
| 其余 14 个 | 8,500+ | frame/codec/transport/render/signaling/degradation/dtls/rtx/rtcp/pacer/capture/h264/cross/a2_mixed | — | capture 平台分支（④）为环境 SKIP 语义 |

## 3. 结论

- **正确性二轮完成**：media 20/20、p2p 11/11（复跑稳定）；media 首轮 1 次 XWayland flaky 已定位并记录，未写成「全绿」。
- **未做**：全量 378+ 未跑（本轮只跑受影响子集 media/p2p；bench 单独 `-L bench` 4/4）；DTLS 握手、VP8/H.264 逐帧、公网 TURN 不在本轮范围（他人负责/无凭据）。
- 复跑命令见首段；本轮未触碰 `src/`，工作区改动仅本报告与 `tests/bento/**`、`cmake/Go2CppTests.cmake`、两份文档。
