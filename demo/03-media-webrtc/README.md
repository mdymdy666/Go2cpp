# demo 03 · WebRTC 媒体栈仪表盘（端口 30303）

一个**单进程、零 mock** 的 WebRTC 媒体栈实验台：6 个可独立运行的场景，全部真实调用
`src/media/**` 的 RTP/RTCP、SRTP/SRTCP、JitterBuffer、NACK/RTX、TWCC/GCC、delta-I420
编解码与真实 UDP socket。每张卡片可以改输入参数（丢包率 / 抖动 / RTT / 帧数 / 容量缩放），
「一键全跑」结束后在页面底部给出 **场景 / 输入 / 输出 / 耗时** 汇总表。

![demo03 仪表盘](screenshots/demo03-ui.png)

---

# A. 如何运行（保姆级）

## A.1 前置条件

| 项 | 要求 / 说明 |
|---|---|
| 真树 | `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本） |
| 系统 | WSL2 Ubuntu + g++（C++20）+ CMake ≥ 3.20；本机已验证 `-Wall -Wextra -Wpedantic` 0 warning |
| 基座 | `go2cpp_media` 必须已启用：配置输出应包含 `Media pipeline: ON`、`Media video codec: libavcodec ON`、`Media DTLS: libssl backend ON` |
| 端口 | **仅 30303**（绑定 `127.0.0.1`）。**不依赖** 30200/30201（那是 GMP demo 的端口）；不要占用 30080/39115 |
| 依赖 | 只依赖本仓 `go2cpp_media` / `go2cpp_network` / `Threads`，不访问外网、无 CDN、无 npm |
| 浏览器 | Chrome/Edge/Firefox 任一现代浏览器；页面无外部资源，离线可用 |

检查端口是否被占：

```bash
ss -ltnp | grep ':30303' || echo '30303 空闲'
```

## A.2 编译（完整可复制）

### 方式一：主构建 `.build-gmp`（验收用）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 第一次配置（已经配置过可跳过；关键是把 MEDIA 打开）
cmake -S . -B .build-gmp \
      -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_WITH_MEDIA=ON \
      -DGO2CPP_WITH_BENTO=ON \
      -DGO2CPP_BUILD_DEMOS=ON

# 编译 demo03（增量重编只用这一行）
cmake --build .build-gmp --target demo03_media -j4

# 确认产物
ls -l .build-gmp/demo03_media
```

期望：最后一行 `Built target demo03_media`，**0 error、0 warning**。

### 方式二：独立 demo 工程（不想动主构建时）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

cmake -S demo -B .build-demo03 -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_SOURCE_DIR=/UserData/CodexWorkSpace/Go2cpp
cmake --build .build-demo03 --target demo03_media -j8
```

产物：`.build-demo03/demo03_media`。

## A.3 运行 + 浏览器地址

```bash
cd /UserData/CodexWorkSpace/Go2cpp
./.build-gmp/demo03_media

# 或显式指定端口（演示固定 30303，一般不用改）
./.build-gmp/demo03_media --port 30303
```

启动日志会打印：

```text
[demo03] UI:      http://127.0.0.1:30303/
[demo03] 公网前缀: http://<host>/demo/03/
[demo03] API:     /api/status /api/run/{id} /api/run-all /api/reset
```

访问地址：

| 场景 | 地址 |
|---|---|
| 本机 | <http://127.0.0.1:30303/> |
| 公网（网关已把 `/demo/03/` 反代到本机 30303） | <https://8.148.80.173:30001/demo/03/> |
| 健康检查 | `curl -s http://127.0.0.1:30303/healthz` → `{"ok":true,"service":"go2cpp-demo03-media",...}` |
| 首页大小 | `curl -s http://127.0.0.1:30303/ \| wc -c` → **> 5000**（本机约 32 KB） |

公网前缀下页面使用相对路径 `./api/...`，因此 `/demo/03/` 与根路径行为一致；
`/demo/03`（无尾斜杠）会 302 到 `/demo/03/`。

## A.4 页面与每个按钮的预期

页面顶部是「一键全跑」「重置」「连接状态/时钟」；中间是 6 张卡片，每张卡片包含：

- **输入参数行**（数字输入框，可改，点「运行」后按新值执行；服务端会把越界值 clamp 到范围内）；
- **指标格**（实时数字，运行中每 500ms 刷新）；
- **曲线**（canvas，运行中逐步追加点）；
- **日志**（最近 6 条，含 `ok` / `warn` / `error` 颜色）；
- **底部结论 + 「运行」按钮**（运行中按钮禁用，重复 POST 返回 409）。

### 卡片 1：RTP / RTCP 编解码

| 项 | 内容 |
|---|---|
| 输入 | `帧数 frames` 60–360（默认 180）；`每帧包数 packets_per_frame` 1–6（默认 3） |
| 点「运行」后看到 | 约 1 ms 跑完；RTP 包数 = 帧数 × 每帧包数（默认 **540**）；RTCP 块数默认 **108**；解析成功率 **100.0%**；CSRC/扩展包 **18/18**；REMB 带宽 **850000 bps** |
| 曲线 | 「RTP 平均包大小」「RTCP 复合包大小」两条，点数 ≥ 10 |
| 日志 | 每 10 帧生成一个 SR+SDES+NACK+RAW(REMB)+BYE 复合包；并打印 REMB 解析结果 |
| 失败路径 | 任一 RTP 字段（seq/timestamp/SSRC/PT/marker/payload）解析不一致，或 RTCP 块数/REMB 不符 → 卡片红色 `error` 并给出原因 |

### 卡片 2：SRTP 加解密与认证

| 项 | 内容 |
|---|---|
| 输入 | `往返包数 packets` 100–800（默认 300） |
| 点「运行」后看到 | 约 1 ms；往返 **300/300**；篡改拒绝 **50**（tag 30 + 密文 20）；截断拒绝 **15**；重放拒绝 **20/20**；窗口内乱序接受 **10/10**；SRTCP 往返 **1**；平均加密/解密耗时、吞吐（约 450 MiB/s） |
| 曲线 | 「每包加密耗时 (us)」「累计认证失败检出 (次)」「每包解密耗时 (us)」 |
| 失败路径（显式报错） | 翻转 tag、翻转密文、截断 tag 任一**没有被拒绝**，或重放未被拒绝 / SRTCP 往返失败 → 卡片 `error`，文案明确写出 `认证失败路径未全部拒绝（tag=x/y, payload=x/y, trunc=x/y）` 或 `重放未被全部拒绝`，不会静默吞掉 |
| 说明 | 这是「失败也必须正确失败」的负向测试：`Unprotect` 返回 `nullopt` 才说明 HMAC 校验真的生效 |

### 卡片 3：Jitter Buffer 重排

| 项 | 内容 |
|---|---|
| 输入 | `网络丢包 loss_pct` 0–30%（默认 8）；`额外晚到 late_pct` 0–30%（默认 10，额外 +60ms）；`到达抖动 jitter_ms` 0–40（默认 8，即 ±8ms） |
| 点「运行」后看到 | 约 1 ms；发送 **600**；网络丢失 **51**；到达 Buffer **549**；按序交付 **549**；重排 **44**；迟到补发 1；Buffer 判丢 **52**；抖动估计 **34.75 ms**；目标延迟 **94.5 ms**；无缓冲对照组乱序 **45** 次 |
| 曲线 | 「抖动估计 ms」「目标延迟 ms」「累计交付 包」三条 |
| 参数联动 | 把 `loss_pct` 改到 25%，网络丢失会升到约 150+，交付与重排明显变化（verify 会实测这一条） |
| 注意 | 「Buffer 判丢」统计的是序号空洞（含网络丢包造成的空洞），所以会出现 `交付 + 判丢 > 到达`；日志会打印「交付 + 判丢 + 迟到丢弃」的覆盖校验 |

### 卡片 4：NACK / RTX 重传

| 项 | 内容 |
|---|---|
| 输入 | `原始丢包 loss_pct` 0–30%（默认 8）；`RTX 丢包 rtx_loss_pct` 0–50%（默认 10）；`往返时延 rtt_ms` 20–200（默认 60） |
| 点「运行」后看到 | 约 1 ms；原始 **600** 包；网络丢失 **59**；恢复 **59**；恢复率 **100.0%**；NACK 请求 **78**；RTX 发送 **78**；RTX 再丢 **8**；缓存未命中 **0**；最终缺口 **0**；内容不一致 **0** |
| 曲线 | 「累计恢复率 %」「累计 NACK 个」 |
| 失败路径 | 恢复率 < 80% → 红色 `error`；RTX 还原包与原始包逐字节不一致 → 红色 `error` |
| 参数联动 | 把 `loss_pct` 改到 20%、`rtx_loss_pct` 改到 30%，恢复率仍约 95%（实测 95.2%），RTX 发送与再丢都会上升 |

### 卡片 5：TWCC / GCC 带宽估计

| 项 | 内容 |
|---|---|
| 输入 | `链路容量缩放 capacity_scale_pct` 50–200%（默认 100，三段容量曲线 220/900/150 KB/s） |
| 点「运行」后看到 | 6s 虚拟时间（实际约 1 ms）；发送 **1101** 包；到达 **968**；网络丢 **133**；TWCC 反馈 **117/117**（构建/解析成功）；GCC 样本 **959**；目标码率 **122–275 kbps**（最终 **122**）；平均丢包 **14.8%**；Pacer 发出 **1101**；入队拒绝 **960**；underuse **70**；排队延迟 **400.3 ms** |
| 曲线 | 「目标码率 kbps」「排队延迟 ms」「丢包率 %」三条 |
| 失败路径 | TWCC 反馈解析为 0 或 GCC 目标码率为 0 → 红色 `error` |
| 参数联动 | 把 `capacity_scale_pct` 调到 50%（更拥塞），丢包/目标码率都会变；调到 200% 则排队减少 |

### 卡片 6：P2P 媒体经 ICE 通道

| 项 | 内容 |
|---|---|
| 输入 | `帧数 frames` 5–60（默认 25）；`UDP 丢包 drop_pct` 0–30%（默认 5） |
| 点「运行」后看到 | 约 140 ms（**真实 UDP socket 回环**）；ICE RTT（真实 ping/pong）；候选对 host 127.0.0.1:A → 127.0.0.1:B；RTP 包 **465**；SRTP 认证失败 **0**；RTP 解析失败 **0**；完整帧 **19**；解码帧 **19**；checksum 一致 **10**；媒体吞吐约 2.3 MiB/s |
| 曲线 | 「每帧收包」「每帧编码字节」「ICE RTT ms」 |
| 说明 | 丢包会打断 delta-I420 的差分参考链，所以「内容不一致」计数 > 0 是预期现象，日志会 `warn` 说明；不是 SRTP/RTP 失败 |
| 失败路径 | UDP 绑定失败、SRTP Protect/Unprotect 失败、编码器创建失败 → 红色 `error` |

### 顶部按钮

| 按钮 | 行为 | 预期 |
|---|---|---|
| **一键全跑** | 依次读取 6 张卡片当前输入，逐个 `POST /api/run/{id}`；全部启动后显示底部汇总表 | 6 张卡片依次 `running` → `done`；底部表格 6 行，列为 场景 / 输入（本次实际值）/ 输出（前 4 项指标）/ 耗时 / 状态；失败行红色 |
| **重置** | 停止所有运行并清空结果 | 6 张卡片回到 `idle`；汇总表隐藏；日志清空 |
| 单卡 **运行** | 只跑当前卡片，使用该卡片输入 | 运行中按钮变「运行中…」且禁用；完成后 footer 显示结论/错误 |

### 汇总表（「一键全跑」后）

- 位于 6 张卡片下方，标题「一键全跑 · 汇总」；
- **输入列**来自后端 `ScenarioState.inputs`（本次实际生效值，已 clamp），不是前端猜测；
- **输出列**取每个场景前 4 个指标（label + value + unit）；
- **耗时列**来自后端 `duration_ms`；
- **状态列**：`running` / `done` / `error`；`error` 整行红色，可直接看到失败原因（卡片日志/结论里也有）。

## A.5 停止 / 清理 / 常见问题

停止：

```bash
# 前台运行时 Ctrl+C 即可（SIGINT/SIGTERM 都会优雅退出）
# 后台运行时按 pid 停止：
kill <pid>
# 查看 pid：
ss -ltnp | grep ':30303'
```

**不要** `pkill -x demo03_media`（可能误杀同机其它 demo/agent 的进程）。

清理：demo 本身不写数据库、不写缓存、不生成临时文件；唯一产物是 `screenshots/` 下两张 UI 截图。
重置只会清空内存中的场景状态，不会杀进程。

常见问题：

| 现象 | 原因 / 处理 |
|---|---|
| `ListenTCP(127.0.0.1:30303) 失败` | 30303 被占：`ss -ltnp \| grep ':30303'`，先停旧进程（不要 pkill -x） |
| 首页白屏 / 一直「连接失败」 | 确认 30303 是本服务：`curl -s localhost:30303/healthz` 的 `service` 必须是 `go2cpp-demo03-media`；不是则说明端口被 demo03_concurrency 等占用 |
| 编译报找不到 `go2cpp/media/*.hpp` | 主构建没开 `-DGO2CPP_WITH_MEDIA=ON`；重新执行 A.2 的 cmake 配置 |
| 编译 0 目标 / 未生成 demo03_media | 根 `CMakeLists.txt` 的 demo 注册要求目录里同时存在 `CMakeLists.txt` 与 `main.cpp`；确认没有半成品目录 |
| 点「运行」返回 409 | 该场景正在运行（按钮也会禁用）；等它结束或点「重置」 |
| P2P 显示「内容不一致」> 0 | 5% UDP 丢包打断差分参考链，属预期；`srtp` / `rtp_fail` 仍应为 0 |
| 曲线一直是「等待数据…」 | 先点「运行」；曲线点由场景线程追加，运行结束才有完整形状 |
| 公网地址 404 / 502 | 公网反代由网关维护；本 demo 只监听 127.0.0.1:30303，/demo/03/ 前缀由网关转发 |

---

# B. 讲解意义（给面试官 / 评委）

## B.1 这个 demo 展示了基座的什么能力

基座 `src/media/**` 是一套**自研 WebRTC 媒体栈**，demo 03 把它拆成四层逐一演示，并在第 6 个
场景里做端到端串联：

| 层 | 能力 | 本 demo 的验证点 |
|---|---|---|
| RTP 层 | RTP 固定头 / CSRC / one-byte 扩展 / padding 的零拷贝解析与编码；RTCP SR/RR/SDES/BYE/NACK/REMB 的复合包与解析 | 540 个 RTP 包逐字段对拍；108 个 RTCP 块；18 个 CSRC+扩展包；REMB 850000 |
| 加密层 | SRTP `AES-CM + HMAC-SHA1-80`、ROC 推断、64 位重放窗口；SRTCP 控制包加密 | 300 包往返逐字节一致；tag/密文/截断篡改全部拒绝；重放 20/20 拒绝；SRTCP index=1 往返 |
| 抗丢包层 | `JitterBuffer` 乱序重排、自适应目标延迟、迟到/空洞统计；`NackGenerator` + `RtxCache` + RFC 4588 RTX | 600 包 8% 丢包/10% 晚到；重排 44；NACK 78 次、恢复率 100%；RTX 内容逐字节一致 |
| 拥塞控制层 | `TwccFeedbackBuilder` 接收端反馈、`GccCongestionController` 延迟梯度 + 丢包兜底、`Pacer` 预算发送 | 6s 反馈环；目标码率 122–275 kbps；排队延迟/丢包率曲线；Pacer 平滑 |
| 端到端 | 真实 UDP socket + ICE host 候选 + delta-I420 编解码 + SRTP + RTP 分片/组帧 | ICE RTT 实测；25 帧编解码；SRTP 认证失败 0 |

关键点：**所有数字来自真实类调用**，没有用「假数据/随机数」冒充指标；demo 只负责构造网络模型
（丢包/抖动/容量）与展示，RTP 解析、SRTP 加解密、jitter 重排、NACK/RTX、TWCC/GCC 都走
`src/media` 的真实实现。

## B.2 `src/media` 对应表（能力 → 文件:行 → 作用 → demo 调用点）

> 行号以当前 HEAD 为准；`file:line` 可用 `sed -n '<行号>p' <文件>` 复核。

| 能力 | 头文件:行 | 实现文件:行 | demo 调用点 | 作用 |
|---|---|---|---|---|
| RTP 解析 | `include/go2cpp/media/rtp_packet.hpp:112` | `src/media/rtp_packet.cpp:10` | `demo/03-media-webrtc/scenario_rtp.cpp:118`；`scenario_p2p.cpp:287` | RFC 3550 固定头 + CSRC + 扩展 + padding 零拷贝解析 |
| RTP 头编码 | `include/go2cpp/media/rtp_packet.hpp:118` | 头文件 inline | `scenario_common.cpp:72` | 12B 固定头序列化，供所有 RTP/RTX 包复用 |
| RTCP 单块编解码 | `include/go2cpp/media/rtcp_packet.hpp:250` / `:329` | `src/media/rtcp_packet.cpp:279` / `:437` | `scenario_rtp.cpp:269` | SR/RR/SDES/BYE/未知块（REMB）线格式 |
| RTCP 复合包 | `include/go2cpp/media/rtcp_packet.hpp:268` / `:360` | `src/media/rtcp_packet.cpp:291` / `:543` | `scenario_rtp.cpp:224` / `:226` | 多块串联、逐块长度校验、未知块原样保留 |
| NACK（RTCP FB） | `include/go2cpp/media/rtcp_packet.hpp:286`；`rtx.hpp:151` | `src/media/rtcp_packet.cpp:303`；`src/media/rtx.cpp:154` | `scenario_rtp.cpp:197` / `:199` | RFC 4585 PT=205/FMT=1，PID+BLP 位图 |
| SRTP 主密钥 | `include/go2cpp/media/srtp.hpp:441` | `src/media/srtp.cpp:849` | `scenario_srtp.cpp:47` | RFC 3711 §4.3 初始 KDF（AES-CM） |
| SRTP 加密 | `include/go2cpp/media/srtp.hpp:496` / `:532` | `src/media/srtp.cpp:901` / `:919` | `scenario_srtp.cpp:80` | AES-CM 加密 + HMAC-SHA1-80 tag |
| SRTP 解密/认证 | `include/go2cpp/media/srtp.hpp:520` / `:566` | `src/media/srtp.cpp:910` / `:1038` | `scenario_srtp.cpp:82` | 先验 tag 再解密；失败返回 `nullopt` |
| 重放窗口 | `include/go2cpp/media/srtp.hpp:348` / `:588` | `src/media/srtp.cpp:1100` | `scenario_srtp.cpp:164` | 64 位窗口 + ROC 推断；重复包拒绝 |
| SRTCP | `include/go2cpp/media/srtcp.hpp:151` / `:250` / `:296` | `src/media/srtcp.cpp:261` / `:310` | `scenario_srtp.cpp:234` / `:239` | RTCP 控制包加密 + E-flag/index |
| Jitter Push | `include/go2cpp/media/jitter_buffer.hpp:182` | `src/media/jitter_buffer.cpp:89` | `scenario_jitter.cpp:125` | 乱序插入、容量/迟到判定 |
| Jitter Pop/PopFlush | `include/go2cpp/media/jitter_buffer.hpp:188` / `:191` | `src/media/jitter_buffer.cpp:176` / `:180` | `scenario_jitter.cpp:142` / `:174` | 按目标延迟交付、空洞跳过、排空 |
| Jitter 统计 | `include/go2cpp/media/jitter_buffer.hpp:230` | `src/media/jitter_buffer.cpp:385` | `scenario_jitter.cpp:186` | reordered/lost/late/jitter（RFC 3550 EWMA） |
| NACK 生成 | `include/go2cpp/media/rtx.hpp:425` | `src/media/rtx.cpp:414` | `scenario_nack.cpp:187` / `:204` | 缺口检测、RTT 重问、最大重试 |
| RTX 缓存 | `include/go2cpp/media/rtx.hpp:302` / `:327` | `src/media/rtx.cpp:321` / `:342` | `scenario_nack.cpp:199` / `:141` | 原始包短期缓存；NACK 命中生成 RTX |
| RTX 封装 | `include/go2cpp/media/rtx.hpp:229` / `:259` | `src/media/rtx.cpp:225` / `:254` | `scenario_nack.cpp:148` / `:176` | RFC 4588：RTX PT/SSRC/OSN |
| TWCC 扩展 | `include/go2cpp/media/twcc.hpp:143` / `:178` | `src/media/twcc.cpp:263` | `scenario_rtp.cpp:155` | 读/写 transport-cc one-byte 扩展 |
| TWCC 反馈 | `include/go2cpp/media/twcc.hpp:333` / `:361` | `src/media/twcc.cpp:619` | `scenario_twcc.cpp:102` / `:160` | 接收端 `OnPacket` → `Build` 反馈包 |
| GCC 控制器 | `include/go2cpp/media/gcc_controller.hpp:198` / `:220` / `:225` | `src/media/gcc_controller.cpp:168` / `:179` / `:346` | `scenario_twcc.cpp:104` / `:112` | TWCC 进、目标码率出；延迟梯度 + 丢包兜底 |
| Pacer | `include/go2cpp/media/pacer.hpp:208` / `:281` | `src/media/pacer.cpp:116` / `:161` | `scenario_twcc.cpp:76` / `:112` | 按目标码率做 5ms 预算平滑发送 |
| 编解码工厂 | `include/go2cpp/media/codec.hpp:164` / `:167` | `src/media/codec.cpp:448` / `:462` | `scenario_p2p.cpp:178` / `:179` | `CreateEncoder/CreateDecoder`（delta-I420） |
| 媒体头/帧 | `include/go2cpp/media/codec.hpp:93` / `:96`；`frame.hpp:138` / `:149` | `src/media/codec.cpp`；`src/media/frame.cpp` | `scenario_p2p.cpp` | 32B 媒体头、I420 帧 Reset/Checksum |
| 真实 UDP 链路 | — | `demo/03-media-webrtc/p2p_link.cpp`（demo 自己的 socket 封装） | `scenario_p2p.cpp` | ICE host 候选、ping/pong RTT、UDP 收发 |

## B.3 技术难点与设计取舍

### B.3.1 SRTP 认证失败：先验 tag，再解密

- **做法**：`Protect` = RTP 明文 + AES-CM 加密 + HMAC-SHA1-80 tag；`Unprotect` **先用 HMAC 校验
  整个包（含密文与 tag），再解密**。tag 不对直接返回 `nullopt`，不产生任何明文。
- **为什么**：这是 encrypt-then-MAC 的标准顺序，避免 padding oracle / 把未认证明文交给上层；
  截断 tag（长度检查）与翻转密文都必须在认证阶段被拒绝。
- **demo 怎么证明**：300 个正常包全部往返一致；30 次 tag 翻转、20 次密文翻转、15 次截断全部
  返回 `nullopt`；重放 20 次全部拒绝；窗口内乱序 10/10 接受。任何一项失败都会让场景 `error`。
- **取舍**：demo 用固定 master key（`DemoKeys()`），没有做 DTLS 握手；生产中 master key 应由
  DTLS-SRTP 导出（见 D 节未做项）。

### B.3.2 Jitter Buffer：重排 vs 直接丢弃

- **做法**：`JitterBuffer::Push` 按到达顺序入队，`Pop` 按目标延迟交付；`deliver_late=true` 时
  迟到包仍补发，`late_tolerance` 之外的迟到包丢弃；`Snapshot()` 给出 reordered/lost/late/jitter。
- **为什么**：VoIP/视频会议里，直接按到达顺序播放会把乱序当丢包（本 demo 对照组 45 次乱序），
  重排能把已到达的包救回来；代价是增加端到端延迟，所以目标延迟要自适应。
- **取舍**：延迟换连续性的平衡点由 `base_delay_ns`/`min_delay_ns`/`max_delay_ns` 控制；demo
  固定参数以便复算，没有做真实网络的自适应调参。

### B.3.3 NACK 与 RTX 的代价

- **做法**：接收端 `NackGenerator::OnPacket` 发现缺口 → 发 NACK（PID+BLP）→ 发送端
  `RtxCache::OnNack` 命中缓存 → `EncodeRtxPacket` 生成 RTX（独立 PT/SSRC + OSN）→ 接收端
  `ParseRtxPacket` 还原原包并 `OnPacket(seq)` 撤销缺口。
- **为什么**：NACK 只在丢包时产生少量上行带宽，适合零散丢包；代价是一个 RTT 的恢复延迟，
  且 RTX 自己也可能丢（demo 默认 10%），需要重试上限（`max_retries=3`）。
- **取舍**：没有做 FEC。FEC 对连续丢包更稳，但有固定冗余开销；NACK 更适合低丢包、低延迟场景。
  demo 的 10 包突发就是为了展示「连续丢包时 NACK 也会连续重问」。
- **可复算**：二次丢包率 q、最多重试 3 次时，理论剩余丢包率 ≈ q³；q=10% → 0.1%，与 demo 的
  恢复率 100%（或参数化 30% 时 95.2%）一致。

### B.3.4 TWCC → GCC 的反馈环

- **做法**：发送端给每个包分配 transport-wide seq，`Pacer` 按目标码率发出；接收端
  `TwccFeedbackBuilder::OnPacket(seq, arrival_us)` 记录到达时间，周期性 `Build` 成 TWCC 反馈；
  发送端 `GccCongestionController::FeedTwcc` 解析反馈，计算「到达时间差 − 发送时间差」的延迟
  梯度，过载时降码率、欠载时升码率，并用丢包率做兜底；输出 `TargetBitrate` 回灌 `Pacer`。
- **为什么**：TWCC 把「拥塞信号」从接收端搬到发送端，发送端能拿到每个包的到达时间，适合
  GCC 这类基于延迟的算法；Pacer 避免瞬时 burst 把队列打爆，让延迟梯度更可信。
- **取舍**：demo 的链路模型是确定性的三段容量（220/900/150 KB/s，可缩放），GCC 是基座实现
  的简化版（delay-based + loss-based 组合），不是 libwebrtc 的全量 GCC；但反馈环、码率收敛、
  Pacer 接线都是真实的。
- **可复算**：容量 100% 时最终目标码率 122 kbps（范围 122–275）；把容量缩放到 50% 会更早
  进入拥塞、丢包率上升；缩放到 200% 则排队延迟下降。

## B.4 与工业界对标（同 / 异）

| 模块 | libwebrtc | Pion（Go） | mediasoup（C++） | 本基座（demo 03） |
|---|---|---|---|---|
| RTP/RTCP | `modules/rtp_rtcp`（RTP 解析、RTCP 复合、NACK/RTX、REMB） | `pion/rtp`、`pion/rtcp` | `worker/src/RTC/Rtp*`（SFU 侧） | `src/media/rtp_packet.cpp`、`rtcp_packet.cpp`、`rtx.cpp`；同 RFC 3550/4585/4588，**自研纯 C++20**，不依赖 libwebrtc |
| SRTP | 依赖 libsrtp + BoringSSL（DTLS-SRTP 导出密钥） | `pion/srtp`（纯 Go） | 依赖 libsrtp | `src/media/srtp.cpp` / `srtcp.cpp`：**自研 AES-CM + HMAC-SHA1-80**，OpenSSL 提供 AES/HMAC；密钥目前由 demo 固定注入（未做 DTLS 握手） |
| Jitter Buffer | `modules/video_coding/jitter_buffer`（帧级、自适应） | `pion/interceptor` + 应用层 | SFU 不缓存媒体，靠消费者侧 | `jitter_buffer.cpp`：包级 + 帧级两套；demo 用包级 |
| NACK/RTX | `rtp_rtcp` 的 NACK 模块 + RTX | `pion/interceptor/pkg/nack` | `RtpStreamSend` 的 NACK 缓存 | `rtx.cpp`：NackGenerator + RtxCache + RFC 4588 封装 |
| TWCC/GCC | `modules/congestion_controller/goog_cc` + `Pacer` | `pion/interceptor/pkg/twcc` + GCC | `TransportCongestionControl*`（server-side BWE） | `twcc.cpp` + `gcc_controller.cpp` + `pacer.cpp`：**反馈环完整，GCC 为简化版** |
| 端到端 | PeerConnection（ICE+DTLS+SRTP+媒体） | `pion/webrtc` | SFU（Router/Transport/Producer） | demo 自己做 host 候选 + 真实 UDP 回环；**不是**完整 PeerConnection，也没有 TURN/SFU |

相同点：RFC 线格式、失败语义（认证失败必须拒绝）、NACK/RTX/TWCC 的分层与反馈方向一致。
不同点：本基座是**单进程、可复算的离线实验台**，不做浏览器互操作、不做 DTLS 握手、不做 SFU；
它证明的是「媒体数据面的每个算法都有真实实现，且可独立观测」，而不是「替代 libwebrtc」。

## B.5 可复算的数字（输入 → 输出）

所有数字来自本机 `HEAD` 上的 `./.build-gmp/demo03_media`（同一输入 + 确定性 RNG，可复跑；
P2P 的 ICE RTT/吞吐受调度影响会有少量波动）。默认输入即页面初始值。

| 场景 | 输入（默认） | 输出（实测） | 关系 / 公式 |
|---|---|---|---|
| RTP/RTCP | 180 帧 × 3 包 | 540 RTP；108 RTCP 块；解析 100%；CSRC/扩展 18/18；REMB 850000 | 包数 = 帧数 × 每帧包数；每 10 帧一个扩展包（18 个）；每帧 1 个复合包 |
| SRTP | 300 包 | 300/300 往返；tag 30/30；密文 20/20；截断 15/15；重放 20/20；乱序 10/10；SRTCP 1 | 篡改包必须 `Unprotect == nullopt`；正常包逐字节一致 |
| Jitter | 8% 丢包；10% 晚到；±8ms | 发送 600；丢失 51（≈8.5%）；到达 549；交付 549；重排 44；判丢 52；抖动 34.75ms；目标延迟 94.5ms | 丢包≈600×8% + 突发；jitter 为 RFC 3550 EWMA；目标延迟由 buffer 自适应 |
| NACK/RTX | 8% 原始丢包；10% RTX 丢包；RTT 60ms | 丢失 59；恢复 59；恢复率 100%；NACK 78；RTX 78；再丢 8；缺口 0 | 恢复率 = recovered / lost_originals；3 次重试下剩余≈q³ |
| TWCC/GCC | 容量 100% | 发送 1101；到达 968；丢 133；反馈 117/117；样本 959；目标 122–275 kbps（最终 122）；平均丢包 14.8% | 延迟梯度触发 overuse → 降码率；丢包兜底；Pacer 5ms 预算 |
| P2P | 25 帧；5% UDP 丢包 | RTP 465；丢 34；SRTP 失败 0；RTP 解析失败 0；完整帧 19；checksum 一致 10；吞吐 2.32 MiB/s；ICE RTT ~0.01ms | 丢包打断差分链 → 部分帧 checksum 不一致（预期）；SRTP/RTP 层仍 0 失败 |

**参数化实测（证明「改输入数字要变」）**：

| 操作 | 结果 |
|---|---|
| Jitter：`loss_pct=25, late_pct=20, jitter_ms=20` | 网络丢失从 51 → **约 150**；重排/交付/抖动全部变化（verify 断言 `tuned_lost > default_lost × 1.5`） |
| Jitter：`loss_pct=20, late_pct=20, jitter_ms=20` | 丢失 **127**、交付 **473**、重排 **117**、抖动 **67.32ms** |
| NACK：`loss_pct=20, rtx_loss_pct=30, rtt_ms=120` | 丢失 **126**、恢复率 **95.2%**、RTX 发送 **236**、RTX 再丢 **71** |
| SRTP：`packets=99999` | 服务端 clamp 到 **800**，场景仍 `done`（越界不崩） |

复跑方式：页面改输入 → 点该卡「运行」；或直接 curl：

```bash
curl -s -X POST http://127.0.0.1:30303/api/run/jitter \
     -H 'Content-Type: application/json' \
     -d '{"loss_pct":20,"late_pct":20,"jitter_ms":20}'
sleep 1
curl -s http://127.0.0.1:30303/api/scenario/jitter
```

---

# C. 验收（可复跑）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 行数（≥ 3000）
wc -l demo/03-media-webrtc/*.cpp demo/03-media-webrtc/*.hpp | tail -1
# 当前约 5214 行

# 2) 编译（0 error / 0 warning）
cmake --build .build-gmp --target demo03_media -j4

# 3) 运行 + 首页大小
./.build-gmp/demo03_media &
sleep 1
curl -s http://127.0.0.1:30303/ | wc -c        # > 5000（约 26 KB）
curl -s http://127.0.0.1:30303/healthz         # service=go2cpp-demo03-media

# 4) 端到端验收（87 项）
python3 scripts/verify_demo03.py
# 最后一行：checks=87 failures=0
```

`scripts/verify_demo03.py` 覆盖：源码行数与 14 个 media 符号、首页/卡片/暗色/输入控件/汇总表、
`/demo/03/` 前缀、未知路径 404、6 场景全部 `done`、各场景关键指标、SRTP 认证失败路径、
NACK 恢复率、TWCC 曲线非空、jitter 统计、参数化联动（25% 丢包 → 丢失数上升）、越界参数
clamp、导出与重置。

UI 截图（Playwright 无头 Chromium，1680×1200）：

```bash
python3 - <<'PY'
from playwright.sync_api import sync_playwright
with sync_playwright() as p:
    b = p.chromium.launch(headless=True)
    page = b.new_page(viewport={"width": 1680, "height": 1200})
    page.goto("http://127.0.0.1:30303/", wait_until="domcontentloaded")
    page.wait_for_timeout(1500)
    page.click("#run-all")
    page.wait_for_timeout(8000)
    page.screenshot(path="demo/03-media-webrtc/screenshots/demo03-ui.png", full_page=True)
    b.close()
PY
```

---

# D. 未做项与理由

| 未做项 | 理由 |
|---|---|
| **DTLS-SRTP 全握手** | `src/media` 有 `dtls_transport.cpp` / `dtls_srtp.cpp`（OpenSSL 后端），但完整握手需要证书、角色（client/server）、DTLS 状态机与 ICE 联动，代码量与调试成本远大于媒体数据面；demo 用固定 master key 直接验证 SRTP 的 KDF/加密/认证/重放/失败路径，**数据面全部真实**。README 与 UI 都明确标注「密钥为演示固定值，不能用于生产」。 |
| ICE 只有 host 候选 + 回环 UDP | `p2p_link.cpp` 用真实 UDP socket 做 ping/pong 与媒体收发，但不做 STUN/TURN/真实 NAT 穿透；公网穿透由网关/部署层负责，不属于本 demo 的可复算范围。 |
| 无 FEC | 只演示 NACK/RTX 路径；FEC 是另一条抗丢包路线（固定冗余 vs 按需重传），加入会让「恢复率」口径混杂。已在 B.3.3 说明取舍。 |
| 无完整 GCC（仅基座简化版） | `GccCongestionController` 是基座的 delay-based + loss-based 组合实现，不是 libwebrtc goog_cc 的全量移植；demo 验证的是「TWCC 反馈 → GCC → Pacer」的闭环与可观测性。 |
| 无摄像头/FFmpeg 编码采集 | P2P 用合成 I420 + delta-I420 编码，避免设备/编解码器依赖，保证在任何机器上可复跑；`CreateEncoder` 是真实 media 工厂调用。 |
| REMB 不是 media 的正式 API | `src/media` 未实现 REMB 编码器；demo 按 RFC 4585/REMB draft 手工构造字节，再用 `ParseRtcpPacket` 验证「未知块原样保留」，并在 UI 显示 850000。 |
| 浏览器不播放视频 | 页面只画指标/曲线，不做 WebRTC 接收端；浏览器互操作需要 DTLS/ICE/信令全链路，超出本 demo 目标。 |
| 公网反向代理不在 demo 内 | `/demo/03/` 前缀由网关配置；demo 只保证根路径与相对 API 在两种前缀下都工作。 |

---

## 附：文件结构

```text
demo/03-media-webrtc/
├── CMakeLists.txt          # 独立 target，链接 go2cpp_media/go2cpp_network
├── main.cpp                # 127.0.0.1:30303 + 4 worker 连接池
├── http_api.cpp/.hpp       # 路由：/ /healthz /api/status /api/meta /api/run/{id} /api/run-all /api/reset /api/export
├── demo_engine.cpp/.hpp    # 6 场景槽、线程调度、参数模型、JSON 序列化
├── scenario_common.cpp/.hpp# 确定性 RNG、RTP 构造、SRTP 密钥、REMB
├── scenario_rtp.cpp        # 场景 1：RTP/RTCP
├── scenario_srtp.cpp       # 场景 2：SRTP/SRTCP + 失败路径
├── scenario_jitter.cpp     # 场景 3：JitterBuffer
├── scenario_nack.cpp       # 场景 4：NACK/RTX
├── scenario_twcc.cpp       # 场景 5：TWCC/GCC/Pacer
├── scenario_p2p.cpp        # 场景 6：真实 UDP + delta-I420 + SRTP
├── p2p_link.cpp/.hpp       # 回环 UDP socket 封装
├── web_ui.cpp/.hpp         # 内嵌暗色仪表盘（无外部依赖）
├── README.md               # 本文件
└── screenshots/            # Playwright 截图
```
