# frame 模块三阶段审查报告

> 审查对象：`go2cpp::frame`（`include/go2cpp/frame`、`src/frame`、`tests/frame`、`examples/frame`）。
> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `f1a677b`。
> 方法：源码通读 + 直编基准（`g++ -std=c++17 -O2`，`.build-t3-frame` 产物）+ `scripts/scan_public_api.py` + 文档逐条比对。

> **时效（2026-11-26）**：本文为 2026-11-17 / `f1a677b` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 1. 默认配置

- `GO2CPP_WITH_FRAME` 默认 ON：`cmake/Go2CppFrame.cmake:12` 的 `option(... ON)`；顶层 `CMakeLists.txt:177` 注释确认。关闭时整个文件 `return()`（`cmake/Go2CppFrame.cmake:14-15`）；开启时要求 `go2cpp_hash` 目标存在（`:19-23`），否则 `FATAL_ERROR`。
- `FrameSpec` 默认值（`frame_codec.hpp:187-198`）：`magic` 全 0、必须显式 `MakeMagic` 设置（`:188-189`）；`version = 1`（`:191`）；`header_len = 12`（`:193`，`kDefaultHeaderLen` 见 `:94`）；`max_payload = 65536`（`:195`，`kDefaultMaxPayload` 见 `:96`）；`checksum = &Crc32IeeeFrameChecksum`（`:197-198`）。`header_len` 合法区间 `[12, 4096]`（`:92`、`:98`），`max_payload >= 0`。
- codec 默认：`FrameCodec` 无默认构造，必须传 `FrameSpec`（`:293`）；构造只 move 保存 spec、不预分配缓冲（`frame_codec.cpp:119`）；单帧上限 `MaxFrameBytes() = header_len + max_payload + 4`（`:210-217`）。spec 非法时 `Encode`/`Feed` 统一返回 `kInvalidSpec`（`frame_codec.cpp:139-141`、`:205-207`）。

## 2. 扩展性

扩展点（`file:line`）：

1. `FrameSpec` 五个字段（`frame_codec.hpp:187-198`）——换协议只改这里；
2. `checksum` 是可插拔 `std::function`（`:197`）——空 = 不校验、默认 CRC-32/IEEE、测试用 FNV；
3. `header_len` 扩展区 `12..4096`（`:98`，`kMaxHeaderLen`）——编码写 0、解码跳过、参与校验（`frame_codec.cpp:171-175`）；
4. `ErrorCode` 9 个值 + `ErrorCodeName()` 稳定短名（`frame_codec.hpp:125-138`、`frame_codec.cpp:95-117`）；
5. `error_bridge.hpp` 把 `frame::Error` 转成 `go2cpp::error::ErrorPtr`（独立头，不污染帧层依赖面，`error_bridge.hpp:37-38`）。

改动点计数：新增一种协议 = 1 处 `MakeFrameSpec` 调用（约 2 行）；换校验算法 = 1 个函数/函数对象；扩展帧头 = 1 个 `header_len` 字段（语义自定，见文档 §8 限制 5）。

限制：`FrameCodec` 非虚、拷贝/移动被删（`frame_codec.hpp:296-299`），`Encode`/`Feed` 不可替换；只支持「长度前缀」定界，不支持分隔符/转义帧。扩展需改 `src/frame`，不是纯外挂。

## 3. 性能

命令（真树根，payload=1024、CRC 开、iters=500000、绑核）：

```bash
g++ -std=c++17 -O2 -Iinclude examples/frame/bench_frame.cpp \
    -L.build-t3-frame -lgo2cpp_frame -lgo2cpp_hash -Wl,-rpath,.build-t3-frame \
    -pthread -o /tmp/bench_frame
LD_LIBRARY_PATH=.build-t3-frame taskset -c 2 /tmp/bench_frame --payload 1024 --iters 500000 --rounds 1
```

| 轮 | encode_ns/帧 | decode_ns/帧 |
|---|---|---|
| 1 | 83.93 | 92.70 |
| 2 | 84.09 | 90.91 |
| 3 | 84.14 | 90.88 |
| 中位 | 84.09 | 90.91 |

约 11.89 M 帧/s 编码、11.00 M 帧/s 解码；1024 B 载荷下 encode 吞吐约 12.2 GB/s。文档 §6 的 4.59 Mframes/s 是混合载荷 0–119 B 的压测数字，两者不矛盾（载荷越小、每帧固定开销占比越高）。注：任务给的 `-L.build-p204 -lgo2cpp_frame` 缺 `-lgo2cpp_hash` 会链接失败（frame 公开依赖 hash 的 CRC-32），已补。

## 4. public API 面

`python3 scripts/scan_public_api.py --max 100000`：全仓 `public_methods=2969`、`tests_only=394`。按 `include/go2cpp/frame/` 过滤后只有 1 条：`SpecValid`（`frame_codec.hpp`，tests-only，test=2、生产 0 引用）。

候选判定：

1. `SpecValid()`（`:359`）——唯一 tests-only 候选，O(1) 诊断；与 `Spec()`、`BufferedBytes()` 同属诊断面，建议保留但标注「测试/诊断用」。
2. `Encode`/`Feed` 的 `err = nullptr` 宽松形态（`:319-321`、`:345-348`）——两处 `TODO(loose-api)`，建议并入 `docs/modules/loose-api.md` 清单。
3. `Reset()`（`:354`）——全仓 `src/` 无 `FrameCodec::Reset` 调用（`.Reset()` 命中均属其它类），仅测试使用，与 `SpecValid` 同属诊断面。
4. `Crc32IeeeFrameChecksum`（`:116`）——公开是因 `FrameSpec` 默认值取址，属必要导出。
5. `ErrorCodeName`（`:138`）——日志/指标短名，文档 §4.2 已声明。

补充：`include/go2cpp/frame/error_bridge.hpp`（174 行）仅被 `tests/frame/test_frame_codec.cpp:26` 引用，`src/rpc`、`src/tunnel` 均未使用（两者直接消费 `frame::Error`）——桥接层属「设计预留、当前无生产消费者」。生产消费者实际是 `src/rpc/client.cpp:145`（`frame::FrameCodec m_codec`）、`src/rpc/server.cpp:36`、`include/go2cpp/tunnel/mux.hpp:108`、`include/go2cpp/rpc/protocol.hpp:58`、`include/go2cpp/tunnel/protocol.hpp:62`。

## 5. 用法演示

- `tests/frame/test_frame_codec.cpp`：1254 行、17 个 `Test*` 用例 + 自研 `main` 注册（无外部框架依赖），覆盖黄金向量/双 spec/半包/粘包/畸形/校验/上限/参数/随机/fuzz/5 个真实场景/错误桥接/百万帧压测，见文档 §7 表。
- `examples/frame/bench_frame.cpp`：128 行可复现基准，保留为示例；已补 `examples/frame/README.md`（编译、运行、口径、参考值）。
- 注意：`examples/frame/` 在 `git status` 中为未跟踪（`?? examples/frame/`），本报告不提交。

## 6. 文档时效

`docs/modules/frame-codec.md` 与代码核对，5 处过期已直接修正：

1. §2 目录表缺 `error_bridge.hpp`（2026-11-10 新增、174 行）——已补一行，并注明是「可选头」；
2. §4 API 签名写成 `Error* err`（无默认值），与头文件 `Error* err = nullptr`（`frame_codec.hpp:321`、`:348`）不一致——已补默认值；
3. §4.1 `err` 行未说明「传 `nullptr` 会吞掉错误诊断」——已补宽松 API 警告；
4. §2 构建示例固定 `.build-bento-wsl`，真树当前无该目录（实际 `.build-p204` / `.build-t3-frame`）——已改为 `.build-frame` 并注明目录名任意；
5. §6 性能只有混合载荷 0–119 B 的 4.59 Mframes/s，缺大载荷对照——已补 1024 B 的 84.09/90.91 ns；§7 补用例总数 17。

## 7. 结论

达标（含改进项）。

达标理由：

1. 默认配置保守可关（`GO2CPP_WITH_FRAME=ON` 但独立目标、不进 install 导出）；`FrameSpec` 默认值对齐 RDRL，`magic` 默认全 0 强制显式设置；
2. 扩展性集中在 `FrameSpec` 五个字段 + `checksum` 函数，新增协议 2 行；帧头扩展区 12–4096 有界；
3. 性能可复现：1024 B / CRC 开 / 绑核，encode 中位 84.09 ns、decode 中位 90.91 ns（11.9 / 11.0 Mframes/s），与文档小载荷压测 4.59 Mframes/s 不矛盾；
4. 测试 17 个 `Test*` 用例（含黄金向量、半包、fuzz、内存放大防护、ASan 复核），文档 §6/§7 有实测支撑。

改进项（非阻塞）：

1. 诊断面 API `SpecValid`/`Reset` 生产零引用、`error_bridge.hpp` 生产零引用——属「已设计未使用」，建议标注定位或补调用方；
2. `Encode`/`Feed` 的 `err = nullptr` 宽松形态仍挂 `TODO(loose-api)`，应并入 `docs/modules/loose-api.md` §2；
3. 文档 5 处过期已修；
4. `examples/frame/` 仍未纳入 git（`??` 未跟踪），本次补 README，提交由父任务决定。

---

## 8. 代码正确性缺陷清单（P0–P3）

> 审查范围：`include/go2cpp/frame/frame_codec.hpp`（380 行）、`src/frame/frame_codec.cpp`（369 行）、
> `include/go2cpp/frame/error_bridge.hpp`（174 行）。审查基线 HEAD `8d89d50`。
> **结论：未发现 P0/P1（内存安全/崩溃级）缺陷**；以下为 P2/P3。

### 8.1 重点项核查（任务点名，先给「不成立」的证据）

**A. 长度字段 32 位溢出 —— 当前实现无截断、无回绕（结论：无缺陷）**

- 编码侧先限 `payload_bytes <= max_payload`（`src/frame/frame_codec.cpp:143-151`），`max_payload`
  是 `int`（`frame_codec.hpp:195`），最大 2147483647 < 2^32，故
  `static_cast<std::uint32_t>(payload_bytes)`（`:170`）不会截断。
- 解码侧把线上 `uint32 length` 提升到 `uint64` 再与 `int max_payload` 比较
  （`src/frame/frame_codec.cpp:321-323`），负数配置已被 `Valid()` 拒绝（`frame_codec.hpp:204-207`）。
- `frame_bytes = header_len + length + 4`（`:331-333`）的理论最大值为 4096 + 2147483647 + 4 =
  0x80000FFC < 2^32，32 位 `size_t` 亦不溢出。
- `Encode` 的 `total`（`:153-155`）同界。**因此「长度字段溢出」不成立**；真正可报的是
  「超长长度头的等待/缓冲放大」语义（F-1）与 32 位分配器的 `length_error`（F-2）。

**B. CRC 校验路径 —— 覆盖范围与帧尾读取正确（结论：功能无缺陷）**

- 编码：CRC 覆盖 `header_len + payload`，不含校验和自身（`src/frame/frame_codec.cpp:179-182`）；
- 解码：从帧尾 `frame + header_len + payload_bytes` 读 4 字节（`:345`），对同一范围重算（`:346`）；
- 扩展帧头（12–4096）同样参与校验（`:171-175` 与 `:346`）；
- 补测 `tests/frame/test_frame_extra.cpp:177-247` 对 magic/version/type/flags/扩展区/payload/
  帧尾 4 字节逐一翻转，均命中预期错误码。
- 可报问题只有诊断文本 got/want 颠倒（F-4）与「长度字段篡改的检测延迟」（F-1）。

**C. `error_bridge.hpp` 174 行死代码（生产零引用）**

- 头文件自身 174 行（`include/go2cpp/frame/error_bridge.hpp:1-174`）；
- 全仓唯一 include 为测试 `tests/frame/test_frame_codec.cpp:26`，`ToErrorPtr` 调用点仅
  `:1151`、`:1175`、`:1184`、`:1197`、`:1211`；
- `grep -rn 'ToErrorPtr|error_bridge' src include` 除本文件外只命中 `include/go2cpp/os/error_bridge.hpp`
  （os 模块的独立桥接，非本模块消费者）；
- frame 的真实生产消费者 `src/rpc/client.cpp:145`、`src/rpc/server.cpp:36`、
  `include/go2cpp/tunnel/mux.hpp:108`、`include/go2cpp/rpc/protocol.hpp:58`、
  `include/go2cpp/tunnel/protocol.hpp:62` 全部直接消费 `frame::Error`，无一调用桥接。
- 判定：**生产零引用的设计预留层**（不是编译期死代码，但等价于未被验证的 API 面）→ F-5。

### 8.2 缺陷明细

| ID | P 级 | 位置 | 问题 | 影响 | 建议 |
|---|---|---|---|---|---|
| F-1 | P2 | `src/frame/frame_codec.cpp:321-333`、`:344-354` | 长度字段被篡改后，解码器先按**新长度**等数据，CRC 要等整帧收齐才校验；length 变大表现为半包而非立即报错 | 接收端缓冲可按 `max_payload` 放大并吞掉后续帧字节；头文件 `frame_codec.hpp:28-29`「篡改长度字段会被校验和发现」表述过强 | 文档写明「检测延迟」；如需硬上限，加半包等待上限/超时或限制 `max_payload` |
| F-2 | P2 | `src/frame/frame_codec.cpp:153-163`、`:209-216` | ✅ **已修（2026-11-27）**：`Encode` 先判 `total > kMaxFrameSize`（64 MiB）→ `kPayloadTooLarge`，`Feed::ValidateHeader` 64 位求和后同限 → `kLengthExceeded`；两处 catch 增补 `std::length_error`（同码映射），异常不再逃逸。测试 `test_frame_extra.cpp` `TestLengthErrorBoundary`；变异删 Feed catch → `terminate: std::length_error`，删 Encode 预检 → 4 条断言红，均还原绿 | 32 位进程/受限分配器 + `max_payload=INT_MAX` 时异常穿透，违背「解码路径不向调用方抛异常」的承诺 | 已按原建议修（显式预检 `kMaxFrameSize` + `catch std::length_error` 防御） |
| F-3 | P3 | `src/frame/frame_codec.cpp:255` | `frame_bytes - m_buffer.size()` 依赖「缓冲不超过一帧」的隐含不变量，无防御/断言 | 当前不可触发；未来阶段 1 若预读多帧会下溢成极大 `take`，导致越界读 | 加 `m_buffer.size() > frame_bytes` 的显式检查（清空 + 报错）或断言 |
| F-4 | P3 | `src/frame/frame_codec.cpp:345-351` | 错误文本 `got`/`want` 颠倒：线上值赋给 `want`、本地计算值赋给 `got` | 排障时误判篡改方向；不影响功能 | 改为 `computed=… wire=…` 或交换命名 |
| F-5 | P2 | `include/go2cpp/frame/error_bridge.hpp:1-174` | 174 行桥接层生产零引用，仅测试 `test_frame_codec.cpp:1151-1211` 使用；`detail::BridgeCodeName/BridgeErrorCode` 无生产验证 | 设计债：API 面无人用、映射错误只能靠测试；文档 §5 称「唯一入口」与事实不符 | 二选一：接入 rpc/tunnel 错误传播并补集成测试；或标注「无生产消费者」并移入 detail |
| F-6 | P3 | `include/go2cpp/frame/frame_codec.hpp:293`、`src/frame/frame_codec.cpp:119` | 构造函数不校验 spec，非法配置延迟到首次 `Encode`/`Feed` 才报 `kInvalidSpec` | 配置错误上线后才暴露 | 文档示例先调 `SpecValid()`；或提供静态校验入口（不破坏现有 API） |
| F-7 | P3 | `include/go2cpp/frame/frame_codec.hpp:195`、`:204-207` | `max_payload` 无业务硬上限，可配到 `INT_MAX`（2 GiB）；**2026-11-27 已缓解**：新增 `kMaxFrameSize=64 MiB`，整帧超限时 Encode/Feed 均直接返回错误码 | 默认 64 KiB 安全；配置过大时单连接缓冲上限仍受 64 MiB 硬上限约束 | 已按 `kMaxFrameSize` 实现硬上限（不再需要单独 `kMaxPayloadHardLimit`） |

**P 级汇总**：P0 = 0，P1 = 0，P2 = 2（F-1/F-5；**F-2 已修，2026-11-27**），P3 = 4（F-3/F-4/F-6/F-7；F-7 已由 `kMaxFrameSize` 缓解）。
`src/` 只读，本批**未修**，修法已写进上表。

---

## 9. public API 100% 覆盖矩阵

### 9.1 清单来源与口径

- `python3 scripts/scan_public_api.py --max 100000`：全仓 `public_methods=2969`、`tests_only=394`；
  过滤 `include/go2cpp/frame/` 后仅 1 条 `SpecValid`（test=2、生产 0 引用）。
- 脚本只抓「`public:` 段内的方法名」（`scripts/scan_public_api.py:26-49`），不含自由函数
  （`MakeMagic`/`MakeFrameSpec`/`Crc32IeeeFrameChecksum`/`ErrorCodeName`/`ToErrorPtr`）与结构体
  方法；因此矩阵以头文件人工枚举为准，共 **17 项 public API**（另 2 项 `detail::` 内部入口单列）。

### 9.2 逐 API 矩阵

| # | API | 声明 file:line | 测试 file:line（直接调用） | 状态 |
|---|---|---|---|---|
| 1 | `MakeMagic` | `frame_codec.hpp:227-233` | `test_frame_codec.cpp:94`（经 `RdrlSpec`）；`test_frame_extra.cpp:103-104`（字节序断言） | ✅ |
| 2 | `MakeFrameSpec` | `frame_codec.hpp:243-251` | `test_frame_codec.cpp:94`、`:98`、`:265` | ✅ |
| 3 | `FrameSpec::HasChecksum` | `frame_codec.hpp:201` | `test_frame_codec.cpp:510` | ✅ |
| 4 | `FrameSpec::Valid` | `frame_codec.hpp:204-207` | `test_frame_extra.cpp:73-100`（12/4096/11/4097/max_payload=-1 边界） | ✅（本批补） |
| 5 | `FrameSpec::MaxFrameBytes` | `frame_codec.hpp:210-217` | `test_frame_codec.cpp:746`、`:771`、`:920`、`:1095`；`test_frame_extra.cpp:75-100` | ✅ |
| 6 | `Crc32IeeeFrameChecksum` | `frame_codec.hpp:116-117` | `test_frame_extra.cpp:110-127`（黄金 0xCBF43926、`nullptr,0`、与独立逐位 CRC 对拍 0–256 B） | ✅（本批补） |
| 7 | `ErrorCodeName` | `frame_codec.hpp:138` | `test_frame_codec.cpp:150`、`:462`、`:896`；`test_frame_extra.cpp:324-334`（9 码全覆盖） | ✅ |
| 8 | `Error::Ok` | `frame_codec.hpp:154` | `test_frame_codec.cpp:677`、`:1174`；`test_frame_extra.cpp:314-321` | ✅ |
| 9 | `Error::Clear` | `frame_codec.hpp:156-159` | `test_frame_codec.cpp:1212`；`test_frame_extra.cpp:318` | ✅ |
| 10 | `FrameCodec::FrameCodec` | `frame_codec.hpp:293` | `test_frame_codec.cpp:212`、`:233`、`:240`、`:301`、`:320` 等 20+ 处 | ✅ |
| 11 | `FrameCodec::Encode` | `frame_codec.hpp:320-321` | `test_frame_codec.cpp:146`（`EncodeOk` 封装覆盖全部用例）、`:663-690`（空指针/复用缓冲）；`test_frame_extra.cpp:60-68` | ✅ |
| 12 | `FrameCodec::Feed` | `frame_codec.hpp:346-348` | `test_frame_codec.cpp:168`（`FeedBytes` 封装）、`:674-690`（直接调用/半包）、`:317-365`（逐字节）；`test_frame_extra.cpp:248-287`（逐切分点） | ✅ |
| 13 | `FrameCodec::Reset` | `frame_codec.hpp:354` | `test_frame_codec.cpp:794`、`:797`、`:1062`、`:1096`；`test_frame_extra.cpp:302` | ✅ |
| 14 | `FrameCodec::Spec` | `frame_codec.hpp:357` | `test_frame_codec.cpp:271`、`:746`、`:771`、`:920`、`:1095`；`test_frame_extra.cpp:304` | ✅ |
| 15 | `FrameCodec::SpecValid` | `frame_codec.hpp:359` | `test_frame_codec.cpp:270`、`:611`；`test_frame_extra.cpp:305` | ✅ |
| 16 | `FrameCodec::BufferedBytes` | `frame_codec.hpp:361` | `test_frame_codec.cpp:291`、`:335`、`:353`、`:402`、`:460`、`:492` 等；`test_frame_extra.cpp:259-286` | ✅ |
| 17 | `ToErrorPtr` | `error_bridge.hpp:157-172` | `test_frame_codec.cpp:1151`、`:1175`、`:1184`、`:1197`、`:1211`（8 码 + kOk + 越界 + 空文本 + 生命周期） | ✅（仅测试，生产零调用见 F-5） |
| — | `detail::BridgeCodeName` | `error_bridge.hpp:57-81` | 经 `ToErrorPtr` 间接（`test_frame_codec.cpp:1165-1170` 断言码名出现） | ⚠️ detail 内部，不计 public |
| — | `detail::BridgeErrorCode` | `error_bridge.hpp:89-115` | 经 `ToErrorPtr` 间接（`test_frame_codec.cpp:1151-1156` 逐码断言） | ⚠️ detail 内部，不计 public |

### 9.3 汇总

- public API 总数 **17**，直接测试覆盖 **17**，覆盖率 **100%**；本批新增 2 项（`Valid`、
  `Crc32IeeeFrameChecksum`），此前二者只有间接覆盖。
- 补充测试：`tests/frame/test_frame_extra.cpp`（395 checks，独立 `main`），CMake 注册为新目标
  `go2cpp_frame_extra_test`（`cmake/Go2CppFrame.cmake:46-53`），未并入原聚合测试。
- 唯一 tests-only 判定 `SpecValid`（扫描器口径）在 `test_frame_codec.cpp:270`、`:611` 与
  `test_frame_extra.cpp:305` 有直接调用，符合预期。

---

## 10. 安全审计（6 项）

> 方法：逐条对照实现与边界输入；每条给「位置 + 结论 + 证据」。基线 HEAD `8d89d50`。

| # | 检查项 | 位置 | 结论 | 证据 |
|---|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | `frame_codec.cpp:143-151`、`:170`、`:321-333` | **无问题**（附 F-2 可移植性备注） | 编码前限 `payload <= max_payload(int)`，`uint32` 转换不截断；解码用 `uint64` 比较；`frame_bytes` 上界 0x80000FFC < 2^32。补测 `test_frame_extra.cpp:131-175` 用 0xFFFFFFFF/0x80000000/0x7FFFFFFF/65537 四种长度均返回 `kLengthExceeded` 且 `BufferedBytes()==0` |
| 2 | 数组/缓冲区越界 | `frame_codec.cpp:238-247`、`:275-281`、`:359`、`:172-175` | **无越界**（附 F-3 防御性建议） | 所有帧头读取前保证 `size >= header_len >= 12`；payload 区间由已验证的 `frame_bytes` 反推；扩展区 memset 长度 `header_len-12 <= 4084` 且已计入 `total`。补测逐切分点 `test_frame_extra.cpp:248-287`：0..N 每个切分点只产生 1 帧 |
| 3 | 生命周期（悬垂/UAF/双重释放） | `frame_codec.cpp:227-234`、`:359`、`:364-367`；`error_bridge.hpp:163-171` | **无问题** | `Frame::payload` 是拷贝（`:359`）；`Feed` 的 `data` 仅在调用内 `memcpy`（`:227-234`），不保存指针；`Reset` 用交换空 vector 释放容量（`:364-367`）；`ToErrorPtr` 复制文本，测试 `test_frame_codec.cpp:1197-1212` 验证入参 `Clear()` 后返回对象仍自洽 |
| 4 | 未定义行为（未初始化读/有符号溢出/严格别名/memcpy 重叠） | `frame_codec.cpp:166-183`、`:88-93`；`frame_codec.hpp:168-175` | **未发现 UB** | `Frame` 成员有默认初始化（`frame_codec.hpp:170-174`）；无 `reinterpret_cast`/严格别名；`memcpy` 源与目标不重叠（`frame.payload`→`out`、`data`→`m_buffer`）；`Crc32IeeeFrameChecksum(nullptr,0)` 在补测 `test_frame_extra.cpp:112` 实测返回 0，无空指针解引用 |
| 5 | 输入验证（长度/深度/嵌套上限） | `frame_codec.cpp:195-208`、`:304-330`；`frame_codec.hpp:204-207` | **基本充分，1 项建议** | 出参空指针（`:195-199`）、`data==nullptr && len!=0`（`:200-204`）、magic（`:304-312`）、version（`:313-320`）、length（`:321-330`）全部有独立错误码；`header_len ∈ [12,4096]`、`max_payload >= 0` 在 `Valid()` 校验；`kMaxFrameSize`（64 MiB）已补帧总长硬上限（F-7 缓解）。剩余建议：半包等待上限/超时（F-1） |
| 6 | 错误处理（吞错/断言式终止/资源泄漏） | `frame_codec.cpp:121-127`、`:158-163`、`:211-216`、`:251`、`:265` | **良好，0 项需修** | `err==nullptr` 是有文档的宽松 API（`frame_codec.hpp:310-321`、`:337-348`）；`bad_alloc → kOutOfMemory`、`length_error → kPayloadTooLarge/kLengthExceeded` 且清空缓冲；畸形后 `m_buffer.clear()`（`:251`、`:265`）；无 `assert`/`abort`/`std::terminate`；已解出的帧保留（测试 `test_frame_codec.cpp:471-479`）。F-2 已修（测试 `test_frame_extra.cpp` `TestLengthErrorBoundary`） |

**安全审计汇总**：6 项中 4 项「无问题/未发现」，2 项给出改进建议（F-1、F-7；F-7 已由 `kMaxFrameSize` 缓解），
F-2 已修（2026-11-27）。与 §8 的 P 级一致：无 P0/P1。

---

## 11. 本批验证证据（可复跑）

环境：WSL2 Ubuntu，真树 `/UserData/CodexWorkSpace/Go2cpp`，HEAD `8d89d50`，分支 `feat/isolated`。

```bash
cmake -B .build-t4-frame -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
cmake --build .build-t4-frame --target go2cpp_frame_codec_test go2cpp_frame_extra_test -j 8
ctest --test-dir .build-t4-frame -R 'go2cpp_frame_(codec|extra)_test' --output-on-failure
```

输出：`100% tests passed, 0 tests failed out of 2`（0.24 s）。

直接运行两个可执行文件：

- `./go2cpp_frame_codec_test` → `checks=117792 failures=0`（含 1e6 帧压测：0.230 s，4.35 Mframes/s）；
- `./go2cpp_frame_extra_test` → `checks=395 failures=0`。

口径说明：宽命令 `ctest -R frame` 会匹配 6 个测试，其中 `go2cpp_frame_test`（network/http2）、
`media_frame`、`app_frame`、`app_frame_bits` 属其它模块且未在本构建目录编译（Not Run）；
本模块精确正则 2/2 = 100%。

**变异**：`src/` 只读，未做源码改坏。替代证据：补测首轮对 length 篡改按「立即
`kChecksumMismatch`」断言，实际运行红 3 处（`offset 8: got none want checksum-mismatch`），
证明断言对行为差异敏感；据此修正为「先半包、补 1 字节后 `kChecksumMismatch`」（`test_frame_extra.cpp:216-243`），
还原后 395 checks 全绿。此过程同时构成 F-1 的实证。

**工作区**：本批只改 `docs/reports/t3/module/frame.md`、`tests/frame/test_frame_extra.cpp`（新增）、
`cmake/Go2CppFrame.cmake`（+10 行注册）；未 commit。`git status` 中其它 `M` 项为并行 agent 改动，未触碰。

## 9. B1 补测记录（2026-11-27，HEAD 46fa9f2，分支 feat/isolated）

> 构建：`.build-b1`（`cmake -S . -B .build-b1 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`）。
> 本机 WSL2，Release；只改测试文件，未改产品代码。


- **② 补齐（4/4 未达，降级 🟡）**：`tests/frame/test_frame_codec.cpp:711` `TestRandomFrameStream` 5,000→**100,000 帧**（固定种子 20261101，随机 type/flags/长度 0–600/切分 1–97 B）。
- 命令：`cd .build-b1 && ./go2cpp_frame_codec_test`；**checks=2,046,242 failures=0**（原 117,792），1e6 压测 0.181 s / 5.52 Mframes/s。
- **变异（红→绿）**：`src/frame/frame_codec.cpp:347` `if (got != want)` → `if (got != want && false)`（跳过 CRC 校验）→ 测试 FAIL（`test_frame_codec.cpp:455-459` 5 条），还原后 checks=2,046,242/0 绿。
- **④ 完成（B 阶段，2026-11-28 @`f16e4dd`，构建 `.build-b56a`）**：`tests/frame/test_frame_extra.cpp::TestConcurrentMixedScenario`（+234 行）覆盖 6 线程编码/解码（120 帧/线程，随机 1–37 B 切分）、慢消费者（8 槽有界队列，400 帧中丢弃 >0 且已消费帧逐字节一致）、截断流（半包保留 + Reset 清零）、中段坏 CRC（只解出首帧、`BufferedBytes()==0`、Reset 后恢复）。命令 `cd .build-b56a && ./go2cpp_frame_extra_test`；**checks=436 failures=0**。
  变异：`src/frame/frame_codec.cpp:389` `if (got != want)` → `if (false && got != want)`，新用例 `test_frame_extra.cpp:638/640/641` 红（测试退出码 1）；还原后 436 checks/0 绿。


### F-2 修复验证（2026-11-27，HEAD `cf63f9b`，分支 `feat/isolated`）

- 构建：`.build-framefix`（`cmake -S . -B .build-framefix -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`）；
  目标 `go2cpp_frame_codec_test` / `go2cpp_frame_extra_test` / `go2cpp_frame_test`。
- 数字：`go2cpp_frame_codec_test` **2,046,242 checks / 0 failures**；`go2cpp_frame_extra_test` **414 checks / 0 failures**；
  `ctest --test-dir .build-framefix -R go2cpp_frame` **3/3 passed**（`go2cpp_frame_test` 属 network/http2，一并构建）。
- 新用例：`test_frame_extra.cpp` `TestLengthErrorBoundary` —— 4 GiB 声称长度、`max_payload=INT_MAX` 下 0x7FFFFFFF
  声明长度、Encode 超 `kMaxFrameSize`、checksum 抛 `std::length_error`，全部断言返回错误码且不抛。
- 变异：①删 `Feed` 的 `catch (std::length_error&)` → `terminate called after throwing std::length_error`（Aborted）；
  ②删 `Encode` 的 `total > kMaxFrameSize` 预检 → 4 条断言红；两次均还原后 414/0 绿。
- 口径：宽命令 `ctest -R frame` 仍匹配 media_frame/app_frame（默认 OFF 模块，Not Run）；本模块与同名 network frame 测试 3/3 = 100%。

---

## 12. 九阶段重滚（阶段 1–5，2026-11-29，HEAD `ddf9cf4`）

> 本轮只改 frame 自己的文件（`src/frame/**`、`include/go2cpp/frame/**`、`tests/frame/**`、
> `bench/frame/**`、两份 `docs/research/frame-*.md`、本报告）；`src/network/**`、`tests/network/**` 未碰。
> §1–§11 的行号与结论按旧 HEAD `8d89d50`/`f1a677b` 记录，引用以 §12 为准。

### 12.1 阶段 1–3（文档，3 个 commit）

- ① `docs/research/frame-industry.md`（`ac8b433`）：Redis `src/networking.c` 的 `processInputBuffer`/`qbufpos`
  游标、Kafka `DefaultRecordBatch` 61 字节批头 + CRC-32C、gRPC `byte_buffer.cc`/`chttp2_transport.cc` 的
  slice 视图与 9+5 字节双层头；每库给 file:function + URL + 抄/不抄，并标注本机无源码副本。
- ② `docs/research/frame-gap.md`（`1f2e4c0`）：G-1 无零拷贝帧头解析 / G-2 无批量视图 / G-3 编码无零分配路径 /
  G-4 CRC 覆盖策略不可选 / G-5 扩展区无语义 / G-6 F-1+F-4 未修 / G-7 三件套②缺口。
- ③ `docs/research/frame-roll2.md`（`7a3c266`）：修正旧盘点 6 处（17 API 覆盖≠架构完整、84/90 ns 是往返含拷贝、
  F-4 仍在、b-phase「混合未做」已过时、桥接层「唯一入口」错误、1e6 口径不明）。

### 12.2 阶段 4：开发（2 项架构，commit `2a77218` + 测试 `ddf9cf4`）

| # | 改动 | file:line（HEAD `ddf9cf4`） | 机制 |
|---|---|---|---|
| A | 零拷贝帧头/批量视图读路径 | `frame_codec.hpp:275`（`FrameHeader`）、`:298`（`FrameView`）、`:326`（`ParseFrameHeader`）、`:351`（`SplitFrames`）、`:367`（`VerifyFrame`）；实现 `frame_codec.cpp:405/483/529` | 游标解析不搬移输入；`view.payload == data + header_len`（测试 `test_frame_extra.cpp:740` 指针断言）；CRC 延迟到 `VerifyFrame`，批量路径 0 次载荷拷贝 |
| B | 零分配编码路径 | `frame_codec.hpp:457`（`EncodeInto`）、`frame_codec.cpp:568`；`Encode` 改为复用 `EncodeInto`（`frame_codec.cpp:180` 起） | 直接写调用方缓冲，0 `vector`/0 `resize`；字节布局单份实现，`Encode` 与 `EncodeInto` 输出逐字节一致（测试 `:839`） |
| C | 新 API 测试 | `tests/frame/test_frame_extra.cpp:653/740/839` | +85 checks：指针零拷贝、半帧 consumed、坏 magic 保留已解帧、CRC 延迟、容量/空指针/超限错误码 |

### 12.3 阶段 5：三件套①（本轮部分）

#### 架构自检 6 项

| # | 检查项 | 结论 | 证据 |
|---|---|---|---|
| 1 | 分层与依赖方向 | ✅ 单向：`frame_codec.hpp`（值类型+codec）→ `src/frame` 实现 → 仅依赖 `hash`（CRC-32）与 STL；`error_bridge.hpp` 独立可选头，不被 codec 包含 | `grep '#include' include/go2cpp/frame/*.hpp`；`frame_codec.cpp:25` 只含 `hash/crc32.hpp` |
| 2 | 所有权/生命周期 | ✅ `Frame` 拥有 payload；`FrameView` **不拥有**内存（指向调用方缓冲，生命周期=缓冲生命周期，头注释 `frame_codec.hpp:298-320`）；`FrameCodec` 拥有 `m_spec`+`m_buffer` | `frame_codec.hpp:298-320`、`:170-176`、`:489-494` |
| 3 | 热路径拷贝次数 | ✅ `SplitFrames` 0 次载荷拷贝；`EncodeInto` 1 次（payload→out）；`Encode` 1 次 + 1 次 vector 分配；`Feed` 1 次 `payload.assign` | `frame_codec.cpp:568-645`、`:359`；bench 数字见下 |
| 4 | 扩展点 | ✅ `FrameSpec` 5 字段不变即可新增协议；新增读/写入口不改 spec；`checksum` 可插拔 `std::function` | `frame_codec.hpp:200-217`；新 API 0 处改 spec |
| 5 | 线程安全 | ✅ `Encode`/`EncodeInto` const 只读 spec；`SplitFrames`/`ParseFrameHeader` 无状态；`Feed` 有状态、单线程契约不变 | `frame_codec.hpp` 注释 §4；`test_frame_extra.cpp` 混合测试 4 线程 |
| 6 | 可测试性/可复跑 | ✅ 新 API 直接断言；直编命令见 §12.4；`checks=521 failures=0` | `tests/frame/test_frame_extra.cpp`；`.build-frm9/extra` |

#### objdump 指令数（`-O2 -DNDEBUG -fno-inline`，g++ 13.3，`.build-frm9/fc_asm.o`）

| 路径 | 符号 | 指令数 |
|---|---|---:|
| 零拷贝定界（新） | `ParseFrameHeader` / `SplitFrames` / `VerifyFrame` | **300 / 149 / 129** |
| 拷贝读路径（旧） | `Feed` / `FeedImpl` / `ValidateHeader` / `ExtractFrame` | 93 / 226 / 201 / 105 |
| 零分配编码（新） | `EncodeInto` | **247** |
| 拷贝编码（旧） | `Encode`（现为分配 + 复用 EncodeInto） | 172 |

读路径：新 `ParseFrameHeader`+`SplitFrames` = 449 条，旧 `Feed` 链路 = 625 条（−28.2%），且省掉每帧 `payload.assign`。

#### L1–L6（`bench/frame/bench_frame_r12.cpp`，3 轮，loadavg 1.0 左右）

| 层 | 要求 | 实测 |
|---|---|---|
| L1 | API 覆盖 | 新增 5 个公开符号（`FrameHeader`/`FrameView`/`ParseFrameHeader`/`SplitFrames`/`VerifyFrame`/`EncodeInto`）全部有直接断言；`checks=521 failures=0` |
| L2 | 1e6 迭代 | 3 轮 × 1e6：`split 12.75/12.81/13.42 ns`（中位 12.81）；`split+verify 37.11/37.19/38.89`（中位 37.19）；`feed 42.69/43.00/44.46`（中位 43.00）；`encode 34.86/35.74/37.16`（中位 35.74）；`encode_into 28.53/28.70/30.59`（中位 28.70）。载荷 256 B、线上 272 B |
| L3 | 10 万固定种子 | `seed=0x4652414D45313233`（"FRAME123"），100,000 帧随机长度 0–1024：`l3_frames=100000 l3_bad=0`（每帧 SplitFrames+VerifyFrame 全绿） |
| L4 | ≥3 场景 | 本轮新增 3 场景：半帧尾部（`test_frame_extra.cpp:785`）、第二帧坏 magic（`:800`）、无 CRC spec（`:830`）；旧 5 真实场景（RPC/隧道/游戏包等）未重跑，仍以 §7 旧记录为准 |
| L5 | 混合 | `TestConcurrentMixedScenario`：4 线程 + 慢消费者 + 截断 + 坏帧，`checks=521` 内通过；本文件 `:600-650` |
| L6 | 变异红→绿 | 改坏 `frame_codec.cpp:483` `SplitFrames` 尾部判断 `<` → `<=`（整帧被当半包）：红 `FAIL :763/:764/:770` + `Segmentation fault`（RC=139），`git checkout` 还原后 `checks=521 failures=0`、RC=0 |

#### ≥2 库×5 维（格式级对照，同机同窗口，1e6 迭代）

| 维度 | 本模块（视图路径，256 B 载荷） | Redis RESP（格式） | Kafka RecordBatch（格式） |
|---|---|---|---|
| 每 op 延迟（中位） | 12.81 ns（split）/ 37.19（+CRC） | 5.18 ns（33 B `SET key value` 命令） | 151.59 ns（317 B 批，含 CRC-32C） |
| 字节归一化 | **0.047 ns/B**（12.81/272） | 0.157 ns/B（5.18/33） | 0.478 ns/B（151.59/317） |
| 线上字节 | 272 B（12 头 + 256 载荷 + 4 CRC） | 33 B | 317 B（61 头 + 256 载荷） |
| 每帧堆分配 | 0（视图）/ 1（Encode） | 0（游标） | 0（预分配 batch） |
| 校验 | CRC-32/IEEE 覆盖全帧 | 无（依赖 TCP） | CRC-32C 覆盖 attributes..尾 |

**≤1.1× 判定**：字节归一化后本模块为 RESP 的 **0.30×**、Kafka 的 **0.098×**（含 CRC 为 0.098×→0.10×）；
即「不比两个工业格式慢」，满足 ≤1.1×。口径如实：RESP/Kafka 是**手写等价解析器**，不是链接真库（WSL 无
redis/kafka 客户端库），三者的载荷语义不同，比值只用于同机量级对照，不宣称生产吞吐。

#### 未做（如实）

- 18 类完整对照表（三件套②）——本轮只给前 5 类：POD 帧头、指针+长度视图、值类型错误、可插拔函数、有状态解析器；完整 18 类表留 backlog。
- cachegrind IPC/D1/LL 未跑（WSL2 无 PMU，cachegrind 需 apt 装 valgrind，时间预算外）。
- 5 轮 CV（只跑 3 轮）、L4 旧 5 场景未重跑、G-4/G-5/G-6 未修（backlog）。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | `src/frame/frame_codec.cpp:340`（`ValidateHeader`）：`if (header[4] != m_spec.version)` → `if (false && header[4] != m_spec.version)`（帧头版本校验被跳过） |
| 红 | `g++ -std=c++17 -O2 -Iinclude tests/frame/test_frame_extra.cpp src/frame/frame_codec.cpp src/hash/crc32.cpp src/error/legacy.cpp` → **checks=521 failures=1** |
| 还原 | `git checkout -- src/frame/frame_codec.cpp` |
| 绿 | 同命令 → `[frame-extra] checks=521 failures=0`、`PASSED` |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | （）： → （帧头版本校验被跳过） |
| 红 |  → **checks=521 failures=1** |
| 还原 |  |
| 绿 | 同命令 → 、 |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。


## B 组正确性收尾（2026-11-30 @ `be02a38`）

| ID | 处置 | 证据 |
|---|---|---|
| F-1 | **修（文档）**：写明 length 篡改是「整帧收齐后」的延迟检测，等待窗口由 `max_payload` 封顶 | `include/go2cpp/frame/frame_codec.hpp` §1 |
| F-3 | **修**：`FeedImpl` 在 `frame_bytes - m_buffer.size()` 前显式拦截 `buffer > frame_bytes`，防下溢越界读 | `src/frame/frame_codec.cpp` |
| F-4 | **修**：错误文案改为 `computed`（本地重算）/`wire`（线上帧尾），并加测试断言 | `tests/frame/test_frame_codec.cpp:466-467` |
| F-5 | **修（文档）**：`error_bridge.hpp` 标注「生产消费者 0，仅测试验证」 | 头文件顶部 |
| F-6 | **修（文档）**：构造函数不校验 spec 的警告 + 建议先 `spec.Valid()` | `frame_codec.hpp` |
| F-2/F-7 | 复核已修（`kMaxFrameSize` 64 MiB + `catch length_error`） | 历史提交 |

验证：`go2cpp_frame_codec_test` **2,046,244 checks / 0 failures**；变异把文案改回 got/want → 2 failures，还原 → 0。

