# 大任务 2（WebRTC 专项）完成度审查

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 基线：WSL 真树 `/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated` @ `09b5ecc`（2026-11-27）；**只读**，未改源码/测试/其它文档。
- 判据：`docs/longrun/00-master-plan.md` §0（:45-50、:64）。方法：读文档/源码/报告/台账，**未重跑 ctest**，数字抄自出处。
- 口径：文档有≠功能有；单轮 5 次采样≠滚动两遍；本机回环≠公网穿透。

## 结论速览

| 步骤 | 判定 | 一句话 |
|---|---|---|
| 1 源码分析 | **完成** | 10 文件/4,531 行、6 领域全覆盖、7 篇两遍记录 |
| 2 复现 | **部分** | 组件级 8 项 ✅（DTLS 于 2026-11-28 T2-1 关闭）；VP8/H.264 逐帧/公网/互通未做 |
| 3 模块化+两遍 | **部分** | 模块化✅基准✅；性能两遍仅 SRTP；正确性两遍❌ |
| 4 检验 | **部分** | 全绿数字有；media 抽样 2/18、公网零测试 |

## 1. 步骤 1：源码分析（完成）

**产物**：`ls important_docs/webRTC/` = 01–09 + README，共 4,531 行（330/429/410/567/531/462/322/651/567/262）。

| 领域 | 覆盖证据 | 判定 |
|---|---|---|
| ICE/STUN/TURN | 02 全篇（:1）+ 09 本项目 TURN 路径 | ✅ |
| DTLS/SRTP | 03 全篇（:1，三问 :9-13） | ✅ |
| GCC/BWE | 05 标题（:1）+ §0 | ✅ |
| NACK/FEC/jitter | 04（:1）+ 05（:3-5 区分重排缓冲/抖动度量） | ✅ |
| 编解码 VP8/H.264/Opus | 07（:1 编码/解码接口与视频时序）+ 04 RTP 封装 | ✅ |
| pacer/pacing 交互 | 05 §Pacer + 04 反馈链 | ✅ |

**两遍证据**：7 篇有「第二遍复核记录（2026-11-12）」——`01:309`、`02:395`、`03:380`、`04:557`、`05:521`、`06:448`、`07:315`；README §3.2「v2 已完成」（`:59`）并纠正 v1 三处 404（`:69`、`:204`）；08 为 v4 收口（`:1`）；09 为新增 TURN 路径、无第二遍（`:567` v1）。瑕疵：`README.md:1` 标题仍「v1」，与 §3.2 矛盾。

**判定：完成**（6/6 覆盖，7/9 篇两遍）。

## 2. 步骤 2：复现（部分）

| 能力 | 证据 | 判定 |
|---|---|---|
| STUN/ICE/TURN/打洞 | `include/go2cpp/p2p/` 14 头 + `src/p2p/` 16 源；RFC 5766 子集、ICE 提名、TCP 打洞、候选切换（`p2p-nat-traversal.md:11-25`） | ✅ |
| DTLS 握手 | **2026-11-28 T2-1 已关闭**：`src/media/dtls_openssl.cpp` 用 libssl 做 DTLS 1.2 握手（PSK/证书），`SSL_export_keying_material("EXTRACTOR-dtls_srtp")` 导出 60 字节；无 OpenSSL 时回退 null 后端 | ✅ |
| SRTP/SRTCP | `srtp.cpp:6-8` AES-128-CM + HMAC-SHA1-80（AES-NI+回退）；密钥可由调用方注入，demo 已改为 DTLS exporter（见 §6.1） | ✅ |
| GCC/BWE | `twcc.hpp` + `gcc_controller.cpp` + `bento/net/bwe_gcc.cpp` 517 行（trendline/AIMD 有单测） | ✅ |
| NACK/RTX/FEC | `rtx.cpp`（RFC 4585/4588）+ `bento/net/fec.cpp` 466 行；XOR FEC 默认关、跨 SFU 未做 | ✅ |
| jitter buffer | 包级 `JitterBuffer` + `FrameJitterBuffer`；`MediaConfig::jitter=false` | ✅（默认关） |
| VP8 / H.264 / Opus | VP8 全库零命中 ❌；H.264 仅 ffmpeg 探测、逐帧封装未做 ⚠️（`webrtc-media.md` §10.6）；Opus dlopen ✅（`audio.cpp:730+`） | ❌/⚠️/✅ |
| 公网穿透 | p2p 默认仅 host 候选、同机回环（`module/p2p.md:269`）；09 自认公网端点证明不了 TURN（`09:386-399`）；无公网实测 | ❌ |
| 浏览器互通 | `webrtc-media.md` §9：「浏览器级互通与真实 DTLS/ICE 数据面仍未验证」 | ❌ |

**判定：部分**——RTP/RTCP/SRTP/DTLS 1.2/NACK/RTX/GCC/Pacer/jitter/SDP/SFU 到「单元+回环」；VP8、H.264 逐帧、公网、浏览器互通未落地。

## 3. 步骤 3：模块化 + 各两遍（部分）

- **模块化 ✅**：四层（include/src/tests/cmake）分模块；`GO2CPP_WITH_MEDIA`/`P2P` 独立开关；media 自带 `go2cpp_media_bento_core` 子集（`Go2CppMedia.cmake:37-52`）。
- **基准 ✅ 6 份**：`docs/reports/a3-{app,bento,media,network,p2p}-bench.md`（182/270/221/256/295 行）+ `kv-a3-benchmark.md`（90 行）。注：不在 `t3/` 子目录。
- **性能两遍：仅 SRTP 成立**。第一遍 `a3-media-bench.md`（2026-11-14 @`22601a1`）SRTP protect **10.964× 慢**于 OpenSSL；优化 `28bd237`（2026-11-14，AES-NI+SHA-NI，位级一致）→ 第二遍 `module/media.md:19,155,207`（2026-11-17 @`77ba83b`）**0.739×（更快）**，`final-acceptance.md:151` 记位级一致 1000/1000。未做第二遍：jitter 1.873×、STUN parse 1.229×、bento frame 2.688×。
- **正确性两遍 ❌**：media 19 ctest/542,359 checks 单轮（`module/media.md` §11）；network v2 只跑 p2p 2 个目标（`module-audit-network-v2.md:22-23,28`）；2026-11-27 仅抽样 media 2/18（`five-dim-acceptance-2026-11-27.md:56`）；p2p relay_stop 的 30 轮/变异（`ISSUES-LEDGER.md` C37）是单缺陷回归强化，非全模块两遍。

**判定：部分**。

## 4. 步骤 4：正确性与性能检验（部分）

| 范围 | 实测 | 出处 |
|---|---|---|
| media | 19/19 PASS，542,359 checks，10.03 s | `module/media.md` §11（@`77ba83b`） |
| p2p | 10 ctest 全过，45.15 s，1,041,108 checks | `module/p2p.md:21` |
| bento | 59 条：58 passed/0 failed/1 skipped，97.38 s | `five-dim-app-bento-frame.md:16` |
| network 子集 | 33 项：10 passed/21 Not Run/2 Failed（最小目标，非产品失败） | `module-audit-network-v2.md:28` |

**已知 P1/P2**：tunnel 明文 token（P1，需协议 v2，`five-dim:85`、`tunnel-security.md` S-04）；bento_netem 常态 SKIP（P1，`Go2CppBento.cmake:858-859,882`）；media 抽样 2/18（B 级，`five-dim-media-leveldb-distributed.md:22`）；C21 tunnel 挂起待复现；C37 p2p relay_stop 已真修（`src/p2p/transport.cpp:96-107`）；性能未达标 bento frame 2.688×、STUN parse 1.229×。

**判定：部分**——数字可复跑、缺陷有闭环，但 media 无全量第二轮、公网零测试、bench 未进门禁。

## 5. 总结论与未完成清单

| 步骤 | 判定 |
|---|---|
| 1 源码分析 | **完成** |
| 2 复现 | **部分** |
| 3 模块化+两遍 | **部分** |
| 4 检验 | **部分** |

**分开评**：文档侧 9 篇覆盖扎实、7 篇滚了两遍；代码侧只到「RTP/RTCP/SRTP/NACK/RTX/GCC/Pacer/jitter 单元+本机回环」；「VP8/H.264 逐帧、公网 ICE/TURN、浏览器互通」三件未做（真实 DTLS 已于 T2-1 关闭）（`webrtc-media.md` §9/§10 自认）。

**未完成清单（可执行；第 5、6、7 项已于 2026-11-28 关闭，见 §6）**：
1. ~~DTLS 握手：`dtls_transport.hpp` 接 libssl 或自研，替换 null 后端；`media_test_dtls` 加握手用例。~~ **✅ 2026-11-28 T2-1 完成**：`src/media/dtls_openssl.cpp` + `tests/media/test_dtls_handshake.cpp`（PSK/证书握手、错误 PSK/篡改/指纹不符、双端 60B 导出一致；91 checks / 0 failures）。
2. VP8 编解码 + H.264 逐帧封装（当前仅探测，`webrtc-media.md` §10.6）。
3. 公网 ICE/TURN 实测（需 VPS/凭据；`09:386-399` 自认未证明）。
4. 性能第二遍：jitter/STUN parse/bento frame 各优化+复测（模板 `28bd237`）。
5. 正确性全量第二轮：media 19 ctest 全量、p2p 10 ctest 在最新 HEAD 复跑。
6. 门禁：`bento_netem` 改可降级；a3 bench 纳入 ctest 标签。
7. 文档收尾：`README.md:1` v1→v2；09 补一轮复核。

> 证据边界：未重跑测试/基准；数字均来自上述报告与台账。审查期间工作区仅未跟踪 `scripts/run_tunnel_pair.py`（他人文件，未动）。

## 6. T2-5/6/7 收尾更新（2026-11-28，HEAD f1edeeb）

> 本节关闭 §5「未完成清单」第 5/6/7 项；基线为独立构建 `.build-t267`（Release，`GO2CPP_WITH_MEDIA=ON`/`P2P=ON`），命令可复跑。

| 项 | 原判定 | 现状 | 证据 |
|---|---|---|---|
| 5 正确性全量第二轮 | 未做 | **完成（子集）** | media `^media_` 20/20、4.02 s；p2p 11/11、8.27 s；首轮 media_capture 的 WSLg XWayland flaky 已定位（5 次复跑全绿）→ `t2-5-correctness-round2.md` |
| 6 门禁：netem 可降级 | 未做 | **已有并验证** | `tests/bento/test_netem.sh` 6 条 `exit 77` 降级路径 + `Go2CppBento.cmake:894` `SKIP_RETURN_CODE 77`；`ctest -R netem` → `***Skipped`（no root/CAP_NET_ADMIN），0 failed |
| 6 门禁：a3 bench 入标签 | 未做 | **完成** | `cmake/Go2CppTests.cmake:2367-2396` 新增 4 条 `LABELS bench` + `EXCLUDE_FROM_ALL`；`ctest -L bench -N` = 4，`ctest -L bench` 4/4（5.32 s）；裸 `ctest` 不跑 |
| 7 文档收尾 | 未做 | **完成** | `README.md:1` v1→v2；`09-turn-relay-impl.md` 补「第二遍复核记录（2026-11-28）」 |

- **口径修正**：任务书的「media 19 项 / p2p 10 项」是 11-27 数字；当前 HEAD 注册为 20/11（media 增 `media_t4_audit`；p2p 增 `p2p_test_relay_stop`）。
- **仍未做**：VP8/H.264 逐帧、公网 TURN 数据面、性能第二遍（jitter/STUN/bento frame）。
  （DTLS 握手已于 2026-11-28 T2-1 关闭；demo 的 PSK 占位也已在 §6.1 换成真实 DTLS。）

## 6. 端到端 demo 骨架（2026-11-28，P0 增补）

- 触发：用户最高优先「简单版等价实现，端到端可跑」；本节只记录新增 demo/测试，不改变 §1–§5 的审查判定。
- 产物：
  - `examples/webrtc_min/main.cpp`（CLI，`--role=offerer|answerer`）、`webrtc_min.hpp`（管线实现）、`run_demo.sh`（双进程复跑）；
  - `tests/webrtc_e2e/test_min_e2e.cpp`（双线程 e2e）；
  - `docs/reports/t3/webrtc-equivalent-design.md`（设计，80 行内）。
- 管线（占位版历史，已被 §6.1 取代）：JSON-over-TCP 信令 → host 候选（`p2p::Candidate`）→ DTLS 占位（PSK + HMAC-SHA1 派生，`TODO(T2-1)`）
  → SRTP（`media::SrtpSession`，AES128_CM_HMAC_SHA1_80）→ 8 kHz/16-bit PCM 正弦 → RTCP NACK/PLI
  （`media::EncodeNackRtcp` + 裸 PLI 块）→ 固定码率 128 kbps + 丢包降级打印。
- 验证（占位版，独立 `.build-webrtc`，`GO2CPP_WITH_TLS=OFF`，HEAD `f1edeeb`，2026-11-28）：
  - `ctest -R webrtc` → **1/1 passed**（`webrtc_e2e`，checks=17 failures=0，0.79 s）；
  - demo 基线（50 帧）：两端 exit 0，`decoded 50/50, mismatches=0, mse=0.000000`，PLI sent/recv=1/1；
  - demo 丢包（drop=2）：answerer `NACK sent for 1 seq(s): 1002`，offerer `retransmit seq=1002`，最终 10/10；
  - 变异：answerer `--psk=wrong-psk` → `decoded=0, srtp-failures=10, result FAIL`（红）；默认 PSK → 10/10（绿）。
- 判定（占位版）：**端到端 demo 骨架完成**（简化版）；真实 DTLS 握手、公网 ICE、浏览器互通仍未做。

## 6.1 demo 升级：PSK 占位 → 真实 DTLS 1.2 + RFC 5764 密钥导出（2026-11-28，HEAD `8c109f3`）

- 变更：删除 `DerivePlaceholderKeys`（PSK + HMAC-SHA1）与全部 `TODO(T2-1)`；新增
  `Session::RunDtlsHandshake()`——用 `media::DtlsTransport`（libssl memory BIO）在 UDP 媒体通道上跑
  DTLS 1.2，offerer = DTLS client（`a=setup:active`）、answerer = server（`setup:passive`），PSK 模式
  （identity 固定，key 取 `--psk` 字节）。握手完成后 `ExportKeyingMaterial("EXTRACTOR-dtls_srtp")`
  取 60 字节，按 RFC 5764 §4.2 切 client_key/server_key/client_salt/server_salt（段长由 profile 计算），
  装进两个 `SrtpSession`。新增 `dtls-ready` TCP barrier（server 也完成握手后才发首帧）并交换两端
  导出材料前 8 字节做 `memcmp`；媒体阶段把 DTLS 记录（version `0xFE**`）交给 `DtlsTransport::Receive`，
  不再计入 `srtp_failures`。
- 验证（独立 `.build-webrtc2`，Release，HEAD `8c109f3` + 本次工作区改动）：
  - `ctest -R webrtc` → **1/1 passed**（3.48 s），`webrtc_e2e` **checks=38 failures=0**（占位版 17）；
  - demo 基线 50 帧（`bash examples/webrtc_min/run_demo.sh .build-webrtc2 28501 50`）：两端 exit 0，
    `received 50, decoded 50/50, mismatches=0, srtp-failures=0, mse=0.000000`；
    两端 `dtls: connected=1 rounds=2`，导出材料前 8 字节均为 `4a9075247fb98274`
    （DTLS random 每次不同，该值仅记录本次运行），日志 `both sides exported identical keying material (memcmp==0)`；
  - 变异：answerer `--psk=bad` → 双方 `dtls handshake timeout after 3000ms`、`connected=0`、0 帧、
    exit=1（红）；默认 PSK 还原 → 50/50（绿）。
- 判定：demo 的 DTLS 已从占位变为**真实握手 + RFC 5764 导出**；原「真实 DTLS 未做」一项关闭。
  仍未做：公网 ICE 数据面、浏览器互通、SRTCP/GCC。

## 7. T2-3 公网 TURN 实测（2026-11-28，验证基线 f1edeeb；期间他人提交 5ea2320（webrtc demo），未触及 p2p/turn）

- 服务器 `8.148.80.173:7443`（coturn 4.6.1，只读使用）自测 `turnutils_uclient` 20/20；客户端 `TurnClient::Allocate` 连公网返回 400 的缺陷已定位并修复。
- 根因：配置 realm 后首包即带 M-I 但缺 NONCE，coturn 对「有 M-I 无 NONCE」回 **400**（非 401/438）；改为 REALM 与 NONCE 齐备才签名（`src/p2p/turn_rfc.cpp:2196`），首包裸请求 → 401 学习 → 带 M-I 重发。
- 证据：probe → `ALLOCATE_OK relayed=8.148.80.173:55792 ... lifetime=600` + `REFRESH_OK` + `RELEASE_OK`；`.build-turn` 下 `ctest -R 'p2p|turn'` **12/12**；两项变异（key 少冒号 → 401 红；恢复旧 `can_sign` → 400 红）均还原绿。
- **数据面补测（2026-11-28 @ ed0f2f5）**：`CreatePermission(172.18.0.83:19001)` → `SendTo` → 服务器本机 UDP echo 原样回显 → `RecvFrom` 收到同一 19 B 载荷（`ROUNDTRIP_OK`），peer 日志确认源为本次 relay 端口；变异 permission 目标改 `172.18.0.99` → `RECV_FAIL n=0`（红），还原 → 绿。**T2-3 数据面往返完成**；300 s 过期与 ChannelBind 未测。
- 详见 `docs/reports/t3/t2-3-public-turn-2026-11-28.md`；§6「仍未做：公网 TURN」一项关闭（数据面公网连通已由本轮补测验证）。

## 8. T2-4 性能第二遍（2026-11-28，基线 af9bd64）

> 独立 `.build-t24`；`taskset -c 2`、n=5、每项 3 次取中位；详见 `t2-4-perf-round2-2026-11-28.md`。

| 项 | 历史 | 本轮 | 处理 |
|---|---|---|---|
| jitter | 1.873× | 1.849× → 试验 1.835×（Ir -0.89%） | 改善 <5%，**回退**，代码 0 变更 |
| STUN parse | 1.229× | 端到端 **1.054×**（CV 0.54%），历史不复现（RTT 量级差 17×） | 已 ≤1.1×，不改 |
| bento frame | 2.688×/2.543× | **2.685×/2.530×** | 与历史一致；强制 CRC 口径差（决策保留），不改 |

- 变异：`jitter_buffer.cpp` `occupied=1`→`0` → 7 FAIL（exit 1）；还原 17476 checks OK。
- 结论：三项均无 ≥5% 可摘收益，§5 未完成清单第 4 项以「实测+回退+归因」关闭；生产代码 0 变更。
- 遗留：jitter 比值受 bench 口径（go2cpp 每包 Push+Pop vs naive 仅 memcpy）影响，非实现质量差。
