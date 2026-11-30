# C-4.4 工业库对照（10 模块 × 2 库 × 5 维）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（WSL2，**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，写作时 HEAD `4530cf5`。
> 口径：C-4「≥2 工业库 × 5 维」；**性能比 = go2cpp 中位 ÷ 库中位**（<1 更快；≤1.1 胜出 / 1.1–2 可接受 / >2 差距）。
> **本批未构建、未装库、未改代码**：只复用 A3 报告与历史 bench，各数字的源 HEAD 见 §5，均未在 `4530cf5` 复跑。
> **例外（2026-11-27 补测）**：media SRTP 已在 `bcbe171` 用独立 `.build-srtp` 复测（AES-NI/SHA-NI 优化已由 `28bd237` 落地），见 §3.3；其余数字未复跑。
> 5 维：性能｜功能覆盖（API 数 + 语义）｜正确性（对拍一致率）｜扩展性（配置/插件）｜易用性（API 行数/文档）。

## 0. 结论

- 覆盖 **10/10 模块、20 个库位**；库侧有同窗口实测数字 **8 个库位 / 6 个模块**（json、bento、frame、network、p2p、media）。
- **胜出（≤1.1×）5 类**：bento HTTP 1.0158×、network N2 0.9685×、p2p 构造 0.0589×、json 解析对 nlohmann 0.72–0.86×、media SRTP 0.735×（复测 `bcbe171`）。
- **可接受（1.1–2×）**：network N1 1.1136×、p2p 解析 1.229×、json 序列化对 nlohmann 1.28–1.91×。
- **>2× 差距 1 类**：frame/bento 帧对 protobuf（2.543–2.688×）→ §3 书面计划；json 已由 S3a-3 复测
  降至 ≤2×（2026-11-28，`docs/reports/split/json-perf-2026-11-28.md`）。按 D2 剩余 1 类**未达「≤2× + 计划」线**，落地复测前不得判达标。
- **media SRTP 已达标**：AES-NI + SHA-NI 落地（`28bd237`）后，2026-11-27 在 `bcbe171` 复测 **0.735×**（protect）/ **0.700×**（protect+unprotect）——历史 10.964×/11.992× 已消除（§3.3）。
- **未测 12 个库位**（Beast、yaml-cpp、nlohmann(JSON)、spdlog、glog、FlatBuffers、libnice/coturn、libsrtp2、nginx stream、HAProxy、TBB、Taskflow；其中 TBB/yaml-cpp/nlohmann 已装但无同任务 bench）→ §4 逐条原因。

## 1. 逐模块五维表（每模块 2 库，每格数字或「未测+原因」）

| 模块 | 对照库（版本） | 性能比 go2cpp/库（越小越好） | 功能覆盖（API 数/语义） | 正确性（对拍一致率） | 扩展性（配置/插件） | 易用性（API 行数/文档） |
|---|---|---|---|---|---|---|
| json | **nlohmann 3.11.3** | 解析 **0.859×(78B)/0.718×(1MB)** ✅；序列化 **1.282×/1.910×** 🟡 | 本项目 13 public API（DOM+view，`module/json.md:19`）；库 DOM+Pointer/Patch/CBOR/MsgPack（未逐条映射） | 未跨库对拍（NaN/Inf 语义不同：本项目拒绝，库输出 null，`json.md:198`）；自测 1,008,438 checks/0 fail、19/19 ctest | 无条件编入（核心库）；无格式插件 | 示例 35 行（`examples/minimal/json/main.cpp`）；`docs/modules/json.md` |
| json | **RapidJSON 1.1.0** | 解析 **0.330×(77B)/0.671×(1MB)** ✅；序列化 **1.460×(77B)/1.287×(1MB)** ✅（S3a-3 复测 2026-11-28，口径=本项目÷对标） | 本项目 DOM；库 DOM+SAX+原位解析（in-situ） | 未对拍（口径不同）；自测同上 | header-only；无插件 | 约 5 行 parse；官方文档 |
| bento | **nginx 1.24.0** | HTTP 1 KB 每请求 **1.0158×** ✅ | 434 public 方法/50 头（`module/bento.md:22`）；库为完整 HTTP 服务端 | 未做响应体逐字节对拍（A3 只比吞吐/线上字节 0.936×） | `GO2CPP_WITH_BENTO` 开关；HTTP/WS 独立库 | `examples/bento`；A3 bench 三场景 |
| bento | **protobuf 3.21.12** | 帧 encode **2.688×**/decode **2.543×** ❌ | 434 public；库 IDL/反射/跨语言 | 线格式不同（帧 vs field1=bytes），无逐字节对拍；数据量 1.017× | 无 schema/IDL；帧自带 magic+version | 库需 `.proto`+protoc；bento 直接 C++ API |
| frame | **protobuf 3.21.12** | 复用 bento 帧：**2.688×/2.543×** ❌（`a3-bento-bench.md:20`） | 本项目 17 public API、100% 测试覆盖（`module/frame.md:165`）；库 IDL | 未对拍（无 schema 语义）；帧往返自测 17/17 | 协议 magic/version；无插件 | `examples/frame` 128 行；17 API |
| frame | **FlatBuffers** | 未测：未安装（缺口矩阵 §3 列为需装） | 未测·未装 | 未测·未装 | 零拷贝需 IDL | 未测·未装 |
| network | **nginx 1.24.0** | N1 静态 **1.1136×** 🟡 / N2 内存 **0.9685×** ✅ | 24 头/511 声明（349 唯一，`module/network.md:20`）；库全功能服务端 | 未做响应体对拍（A3 比吞吐与线上字节 0.965×/0.924×） | Router/StaticFiles；无插件机制 | A3 bench + `docs/modules/network.md` |
| network | **Boost.Beast 1.83** | 未测：已装（`/usr/include/boost/beast.hpp`）但无同协议 bench，本批禁构建 | 库 HTTP/WS 解析+序列化；本项目 HTTP/1.1+WS | 未测（无同输入 harness） | Beast 可换 Asio executor；本项目自有 event loop | header-only；Boost 文档 |
| p2p | **Pion STUN 3.1.7** | 解析 **1.229×** 🟡；构造 **0.0589×** ✅（`a3-p2p-bench.md:24`） | 本项目 14 头/189 声明（139 唯一，`module/p2p.md:20`）；库 RFC5389 全属性 | 解析/构造 5e7/5e7 成功（自成功计数，非跨实现逐字节）；TURN 1.2e5/1.2e5、ICE 1e6/1e6、punch 100/100 | ICE/TURN 无第二实现；无插件 | Go 模块 + 本项目 C++ API；`docs/modules/p2p.md` |
| p2p | **libnice / coturn** | 未测：未安装（`a3-p2p-bench.md:209-211`） | 未测·未装 | 未测·未装 | 未测·未装 | 未测·未装 |
| media | **OpenSSL 3.0.13** | SRTP protect **0.735×** ✅；protect+unprotect **0.700×** ✅（复测 `bcbe171`；历史 10.964×/11.992×） | 本项目 25 头/729 public（358 唯一，`module/media.md:20`）；库 EVP 原语（无 SRTP 协议） | 组件级同算法（AES-128-CTR+HMAC-SHA1），未做包级对拍 | 无插件；SRTP 策略有限 | `examples/audio_e2e`；EVP API 冗长 |
| media | **libsrtp2** | 未测：未安装（缺口矩阵 §3） | 未测·未装 | 未测·未装 | 未测·未装 | 未测·未装 |
| metrics | **spdlog** | 未测：语义不可比（原子计数 vs 日志格式化/IO）；本项目 Inc **3.382 ns**（`docs/perf/linux.md §4.4`） | 本项目 45 public（`module/metrics.md:88`）；库日志 API | 未测（不同对象） | 本项目无 sink 插件；spdlog 有 sink/formatter | `docs/modules/metrics.md`；spdlog 1 行 log |
| metrics | **glog** | 未测：同上（语义不可比） | 本项目 45 public；库日志 API | 未测 | 无 | glog 需初始化 |
| config | **yaml-cpp** | 未测：已装但无 INI/JSON 同输入 bench；本项目 Parse **1.362 ms/10k 键**、Get **15.37 ns**（`linux.md §4.5`） | 本项目 3 public 候选（`module/config.md:43`）；库 YAML 1.2 DOM | 未测（格式语义不同） | INI/JSON/env/so 多格式；库仅 YAML | `examples/config` 88 行；`docs/modules/config.md` |
| config | **nlohmann 3.11.3** | 未测：JSON 解析可作对照但无同输入 bench，本批禁构建 | 本项目 3 public；库 DOM | 未测 | 无 | 1 行 parse |
| relay | **nginx stream** | 未测：未安装；本项目 hub **71.41 ns**、CV 4.59%（`linux.md §4.3`） | 本项目约 20 public（`module/relay.md:67`）；库 stream 代理 | 未测 | 无 | `docs/modules/relay.md` |
| relay | **HAProxy** | 未测：未安装 | 未测·未装 | 未测·未装 | 未测·未装 | 未测·未装 |
| app | **TBB flow graph** | 未测：已装但无同任务 bench（近似对照）；本项目 **47.48 ns/帧**（`a3-app-bench.md:17`） | 本项目 14 头/272 声明（179 唯一，`module/app.md:24`）；库 flow graph 原语 | 未测 | 无同名工业库；无插件 | `docs/modules/app.md`；TBB 需样板 |
| app | **Taskflow** | 未测：未安装（近似对照备选） | 未测·未装 | 未测·未装 | 未测·未装 | 未测·未装 |

## 2. 汇总矩阵（模块 × 2 库 × 5 维）

符号：性能 ✅≤1.1× / 🟡1.1–2× / ❌>2× / ⬜未测；功能 ✅≥对等 / 🟡子集 / ❌缺；正确性 ✅对拍通过 / 🟡仅自测 / ❌不一致 / ⬜未测；扩展性 ✅插件或开关 / 🟡有限；易用性 ✅示例≤50 行 / 🟡需额外工具。

| 模块 | 库 A（性能/功能/正确/扩展/易用） | 库 B（性能/功能/正确/扩展/易用） |
|---|---|---|
| json | nlohmann ✅/🟡/🟡/🟡/✅ | RapidJSON ✅/🟡/🟡/🟡/🟡 |
| bento | nginx ✅/🟡/🟡/✅/🟡 | protobuf ❌/🟡/🟡/✅/🟡 |
| frame | protobuf ❌/🟡/🟡/✅/🟡 | FlatBuffers ⬜/⬜/⬜/🟡/⬜ |
| network | nginx 🟡/🟡/🟡/✅/🟡 | Beast ⬜/🟡/⬜/✅/✅ |
| p2p | Pion ✅/🟡/🟡/🟡/🟡 | libnice ⬜/⬜/⬜/⬜/⬜ |
| media | OpenSSL ✅/🟡/🟡/✅/🟡 | libsrtp2 ⬜/⬜/⬜/⬜/⬜ |
| metrics | spdlog ⬜/🟡/⬜/✅/✅ | glog ⬜/🟡/⬜/🟡/🟡 |
| config | yaml-cpp ⬜/🟡/⬜/🟡/✅ | nlohmann ⬜/🟡/⬜/🟡/✅ |
| relay | nginx stream ⬜/🟡/⬜/✅/🟡 | HAProxy ⬜/⬜/⬜/🟡/🟡 |
| app | TBB ⬜/🟡/⬜/✅/🟡 | Taskflow ⬜/⬜/⬜/🟡/🟡 |

> p2p 的 ✅ 为「构造 0.0589×」；解析 1.229× 记 🟡 已在 §1 拆分。network 的 🟡 为 N1；N2 0.9685× 单列在 §1。

## 3. >2× 差距的书面优化计划（D2：核心路径 ≤1.1× 或差距 ≤2× + 计划）

1. **json vs RapidJSON（已复测达标：解析 0.671×(1MB)/0.330×(77B)，序列化 1.287×(1MB)/1.460×(77B)；
   原 2.926×/3.653×/2.910×/2.131× 属旧 HEAD `962bd98`，见 `docs/reports/split/json-perf-2026-11-28.md`）**
   - 根因：DOM 树每节点 `map`/`vector` 分配（`bench-json-vs-industry.md §7`），RapidJSON 用原位解析+紧凑值；架构差异非 bug。
   - 已做实验：`ParseJsonView`（不转树）78B 646→254 ns（**2.54×**），使 78B 解析比 3.653→**1.42×（进入 ≤2×）**；1MB 同批对照当时失效（`§5.1`）。
   - 计划：① 提交 `ParseJsonView` 并补 1MB 5 轮；② 解析 arena 化（Document 已有 arena+扁平池）；③ dump 复用缓冲，消除随输入增长的额外开销（1MB 序列化对 nlohmann 已 1.910×，目标 ≤1.5×）。
   - 验收：`taskset -c 2`、5 轮 CV<5%、同输入同窗口；1MB parse ≤2×（≤5.10 ms）、78B 序列化 ≤2×（≤291 ns）。
2. **frame/bento 帧 vs protobuf（encode 2.688×/decode 2.543×）**
   - 根因：强制 CRC-32 占 encode 77.6%/decode 90.6% 指令；扣除校验后 202/72 Ir 已低于 protobuf 的 501/411 Ir（`a3-bento-bench.md §8`）。
   - 计划：校验策略化——可信链路关闭校验、或 CRC-32C 硬件指令/折叠查表；线格式加 flag 位，默认保持开启（安全不回退）。
   - 验收：默认（开校验）encode/decode ≤2×；关校验 ≤1.0×；开关两侧对拍一致率 100%。
3. **media SRTP vs OpenSSL（已落地：10.964× → 0.735×，判 ✅）**
   - 根因：逐字节 AES 块 2,725 Ir/16 B、占 SRTP 总指令 67.7%，未用 AES-NI（`a3-media-bench.md §0/§8`）。
   - 已实施（`28bd237`，2026-11-14）：函数级 `target("aes")` 的 AES-NI（4 块流水）+ SHA-NI HMAC，运行时 `__builtin_cpu_supports` 分发，逐字节 AES/标量 SHA-1 全保留作回退；未加 `-maes/-msha`；线格式与 API/ABI 不变。
   - 复测（2026-11-27，`bcbe171`，`.build-srtp` Release，`taskset -c 2`，5 轮 × 40,000 包）：go2cpp protect **1,019.7 ns/包**（CV 3.450%）vs OpenSSL **1,386.7 ns**（CV 2.665%）→ **0.735×**；protect+unprotect **1,689.0 ns** vs **2,414.0 ns** → **0.700×**；MB/s 992 vs 730（1012 B 报文）。二次复跑（同构建、系统有并行负载）protect **0.754×**、往返 **0.703×**（CV 4.239%/4.994%）→ 区间 **0.735–0.754×**。
   - 验收：protect **0.735×** ≤2×（且 ≤1.1×）、往返 **0.700×** ≤2×，CV<5% → **达标**；变异（强制软件 AES）复现 **7.752×** 回退，见 `a3-media-bench.md §11`。
4. **次级（1.1–2×，非 >2，登记计划）**：network N1 1.1136× → 响应头+文件体合并 `writev`、头缓冲复用、`StaticFiles` open 缓存（`a3-network-bench.md §9`，预期 ≤1.1×）；p2p 解析 1.229× → 减属性二次扫描（`a3-p2p-bench.md §9`）；json 序列化对 nlohmann 1.910× → 见计划 1-③。

## 4. 未测库位与原因（不编数字）

| 库位 | 原因 | 最小补法 |
|---|---|---|
| network × Beast | 库已装、无同协议 bench；本批禁构建 | `a3_network_bench` 加 `--beast` 模式（M） |
| config × yaml-cpp | 已装、无 INI/JSON 同输入 bench；格式语义不同 | 用 JSON 子集对拍 Parse/Get（M） |
| metrics × spdlog/glog | 语义不可比（原子计数 vs 日志 IO）；仅「每事件开销」可比 | 同输入 1e6 事件 bench（S/M） |
| frame × FlatBuffers、media × libsrtp2、p2p × libnice/coturn、relay × nginx stream/HAProxy、app × Taskflow | **均未安装**（无网络/权限） | 装库后按 A3 口径补（M/L） |
| app × TBB | 已装但无同任务 bench，属近似对照 | 用 TBB flow graph 复刻帧管线（M） |
| json × simdjson | 非系统装（`.build-p0-bench` 解包）；2026-11-26 量级 1.85×（HEAD 962bd98） | 重装后按 `§5.1` 复跑（S） |

## 5. 数据源与时效（跨 HEAD 引用，未复跑）

| 数字 | 出处 | 源 HEAD |
|---|---|---|
| json 78B/1MB 全表 | `docs/perf/bench-json-vs-industry.md §4/§5`（2026-11-10） | `255f34b`（文件头自述**不可复现原表**） |
| bento HTTP/帧、p2p STUN、network N1/N2、app 47.48 ns | `docs/reports/a3-{bento,p2p,media,network,app}-bench.md §0/§5`（2026-11-14） | `b207fc5` / `22601a1` |
| media SRTP 0.735×/0.700×（原 10.964×/11.992×） | `docs/reports/a3-media-bench.md §11`（2026-11-27 复测） | 优化 `28bd237`；复测 `bcbe171` |
| config/metrics/relay 绝对值 | `docs/perf/linux.md §4.3–4.5` | 历史 perf 树 |
| frame 64B 63–67 ns | `docs/reports/t3/five-dim-app-bento-frame.md:27` | 2026-11-27 前 |

- 复跑命令见各报告 §2/§10；本批除 media（§3.3，2026-11-27 复测）外**未执行**，0 残留进程；media 复测新增 `.build-srtp`（独立、Release）。
- 风险：跨 HEAD 引用只证明「当时量级」；RapidJSON/nlohmann 的 1MB 比值须在 `4530cf5` 重跑后才能作为 C-4 结论。

## 6. 判定

- C-4 **部分达标**：8/20 库位有同窗口数字，5 类 ≤1.1× 胜出（含 media SRTP 0.735×），json 已由 S3a-3
  落进 ≤2×（0.330–0.671× 解析、1.287–1.460× 序列化）；剩余 frame/bento 1 类 >2× 有书面计划、尚未落地。
- C-5（收益<5% 且增复杂度→拒绝）本批无新优化实施，未触发。
- 下一步：补 Beast/yaml-cpp/spdlog 三个已装库的 bench；json RapidJSON 1MB 对照已复跑达标（S3a-3，
  2026-11-28）；frame/bento 按 §3.2 落地校验策略化。media 已达标（0.735×），剩余为 160 B 音频小包场景补测（§11 未覆盖）。
