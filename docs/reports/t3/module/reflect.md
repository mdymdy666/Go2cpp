# 模块 reflect 三阶段审查

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（WSL），非 `E:\CodexWorkspace\Go2Cpp` 旧副本
- 分支 `feat/isolated`，HEAD `ef43dfc`（审查时 `git rev-parse --short HEAD` 实测）
- 代码规模：`src/reflect` 4 个 .cpp 共 1464 行；`include/go2cpp/reflect` 12 个头共 3584 行
- 审查时间：2026-11-18

> **时效（2026-11-26）**：本文为 2026-11-18 / `ef43dfc` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。
>
> **2026-11-29 重滚（阶段 1–5）**：@`929aa89`，见本文 **§12**（调研/差距矩阵/3 项架构/objdump/L1–L6/2 库×5 维）。§1–§11 的行号与结论按旧 HEAD 记录，引用以 §12 为准。

## 1. 默认配置

**有 CMake 开关，但实际恒 ON**：`option(GO2CPP_WITH_REFLECT ... ON)`（`cmake/Go2CppReflect.cmake:22`）；`=OFF` 不是静默降级而是直接 `FATAL_ERROR`，理由是 `go2cpp_config` 的文本编解码依赖 Reflect（`cmake/Go2CppReflect.cmake:50-56`，另见 `cmake/Go2CppModules.cmake:534-537,591`）。

**没有反射注册就没有序列化**，三层契约：

- `FieldList<T>` 主模板为空（`include/go2cpp/reflect/type.hpp:85-86`）；`kId` / `kName` **可选**，由 `ReflectMeta` 用 `void_t` 检测（`type.hpp:95-103`），缺省时 `TypeIdOf<T>()` 回退 `kUnknownType`（`type.hpp:42,45`），消息仍可按纯结构编解码，但无法做类型路由。
- `Fields(std::size_t&)` **必需**：`HasFieldList` 靠 `decltype(FieldList<T>::Fields(std::declval<std::size_t&>()))` 判定（`field.hpp:138`）；两者都没有时 `Serializer` 主模板直接 `static_assert`（`serializer_impl.hpp:556-557`），不会静默编成空。
- `FieldDescriptor` 六个字段全必填（`name/name_size/type_id/offset/size/ops`，`field.hpp:105-112`），由 `GO2CPP_REFLECT_FIELD` 一行生成（`field.hpp:213-253`）；`FieldOffset` 要求 `Class` 可默认构造（`field.hpp:125-127`）。

## 2. 扩展性

新增类型支持的改动点计数：

- **普通业务 struct：1 处**——在用户代码写 `FieldList<T>` 显式特化（`type.hpp:86`）+ 每字段一行宏（`field.hpp:213`），`src/reflect` 零改动。
- **新的内置标量类型：3 处**——`TypeId` 常量（`type.hpp:47-59`）、`TypeTraits` 偏特化（`type.hpp:116-166`）、`Serializer` 内置偏特化分支（`serializer_impl.hpp:579`）。
- **自定义编码：1 处**——显式特化 `Serializer<T>`（声明 `serializer.hpp:48`，主模板 `serializer_impl.hpp:553`）。
- **新增编码形态（如再加一种 wire 格式）：2 处**——扩 `FieldOps` 九个函数指针（`field.hpp:81-100`）+ 同步宏展开（`field.hpp:213`）。`Buffer` 是独立扩展点（`buffer.hpp:55`，`PutU8/GetU8/PutSignedVarint` 等原语），加原语不影响字段表。

结论：正常业务接入 1 处即可，是最优形态；仅「加基础类型」需动 3 处，可接受。

## 3. 性能

- **CMake 未注册该基准**：`bench_reflect_stage` 被明确排除，因为它依赖 `tests/bench/gen/tools_bench.pb.h` 与 protobuf（`cmake/Go2CppTests.cmake:1841-1847`）。`.build-bench` / `.build-p204` 内 `find -name 'bench_reflect*'` 均无产物，故按文件头注释直编（`tests/bench/bench_reflect_stage.cpp:2-4`）。
- **可复现命令**（实测耗时 4.14 s）：

  ```
  cd /UserData/CodexWorkSpace/Go2cpp
  g++ -O3 -DNDEBUG -std=c++17 -Iinclude -Itests/bench/gen \
      tests/bench/bench_reflect_stage.cpp tests/bench/gen/tools_bench.pb.cc \
      src/reflect/type.cpp src/reflect/json.cpp src/reflect/compress.cpp src/reflect/codec.cpp \
      -lprotobuf -pthread -o /tmp/bench_reflect_stage && /tmp/bench_reflect_stage
  ```

- **实测数字**（50 字节 LoginRequest，本机 WSL）：`bin_encode_compact 55.03 ns/op (1247.8 MiB/s)`、`bin_decode_full 53.67 ns/op (1279.5 MiB/s)`、`text_encode_full 72.87 ns/op (1963.0 MiB/s)`、`text_decode_full 151.40 ns/op (944.9 MiB/s)`；同场对照 `protobuf_serialize 80.63 ns/op`、`protobuf_parse 80.45 ns/op`——二进制路径比 protobuf 快约 1.5 倍，文本解码是最慢段（151 ns）。
- **回归阈值已内置**：`tests/reflect/test_reflect_codec.cpp:1332-1340` 设 `kBinaryMinOps=100000`、`kTextMinOps=10000` ops/s（sanitizer 构建放宽到 5000/2000），测试会打印 `[INFO] binary/text encode+decode: N ops/s`。

## 4. public API 面

`python3 scripts/scan_public_api.py`（该脚本无目录参数，全仓扫描后按 file 列过滤 `include/go2cpp/reflect/`）：

- 全仓 `public_methods=2969 tests_only=394`；reflect 过滤后 **8 条**。
- 候选清单：`MakeFrame`（`frame_codec.hpp`，test=125）、`PutU8`（`buffer.hpp`，15）、`PutSignedVarint`（`buffer.hpp`，8）、`GetSignedVarint`（`buffer.hpp`，6）、`GetBytes`（`buffer.hpp`，5）、`Unescape`（`json_direct.hpp`，3）、`GetU8`（`buffer.hpp`，2）、`ReadPosition`（`buffer.hpp`，1）。
- 判定：`MakeFrame` 是帧对接公开构造入口，测试用得多不等于生产不用，保留；`PutU8/GetU8/GetBytes/ReadPosition/PutSignedVarint/GetSignedVarint` 是 `Buffer` 原语（`buffer.hpp:55` 的公共方法），属于「测试与模板内联一起用」的正常面，不构成删减理由；`Unescape`（`json_direct.hpp`）偏内部工具，可作为后续收敛候选。**本次无必须删除项**。

## 5. 用法演示

- `tests/reflect` 2 个文件共 3161 行：`test_reflect_codec.cpp`（1571 行，358 处 CHECK）、`test_reflect_crossplatform.cpp`（1590 行，213 处 CHECK）；后者覆盖跨平台字节序/布局，是主要回归网。
- 唯一 reflect 示例：`examples/rpc/rpc_demo.cpp:85-140` 有 4 个 `FieldList` 特化（`EchoRequest`/`EchoReply`/`SubscribeRequest`/`Chunk`），配合 `GO2CPP_REFLECT_FIELD`，可作为注册范本。
- 注意 `examples/minimal/json` **不是 reflect 示例**：它只链 `go2cpp_json`（`main.cpp:7-9` 用 `go2cpp::json::Document`），证明 JSON 可裁剪。reflect 缺一个「最小可运行」示例，靠 `rpc_demo` 兼任。

## 6. 文档时效

- `docs/modules/` 共 66 个模块文档，**无 reflect 专属文档**（`ls docs/modules | grep -i reflect` 为空）；reflect 仅散见于 `docs/audit/audit-error-reflect.md`、`docs/reports/asm-reflect.md`、`docs/modules/rpc.md` 等非模块文档。
- 处理：**新建 `docs/modules/reflect.md`**（约 40 行），内容为最小用法（`FieldList` 特化 + `ReflectCodec::Encode/Decode`）与反射注册要求（`kId`/`kName` 可选、`Fields` 必需、静态数组生命周期、默认构造、链接 `go2cpp_reflect`）。

## 7. 结论

**达标（含 1 项已改进）**：

- 达标：开关默认 ON 且 OFF 有明确报错而非静默退化；三处契约（`FieldList`/`Fields`/`FieldDescriptor`）都有编译期检测与 `static_assert`；性能有可跑基准（本报告实测 55/54/73/151 ns）与测试内阈值双保险。
- 已改进：新建 `docs/modules/reflect.md`，补上模块文档缺口。
- 明确不修：scan 出的 8 条 public API 候选保留（`Buffer` 原语与 `MakeFrame` 属公共基础面，删了会破坏模板内联与帧对接）；`bench_reflect_stage` 不接入 CMake（依赖 protobuf/生成代码，按现有约定继续手工直编）。

## 8. 正确性缺陷清单（FieldList / TypeRegistry / 编解码）
> **C 组收尾（2026-11-30）**：逐条状态与 commit（`feat/isolated`）。


| ID | 级别 | 状态 | commit |
|---|---|---|---|
| D1 name 或 id 任一相同即通过 | P2 | 已修（name 为唯一身份） | 8ec354f |
| D2 紧凑快路径跳过 name | P2 | 已修（零分配 string_view 比较） | 8ec354f |
| D3 紧凑字段号=声明下标 | P2 | 未修（需稳定字段号/ schema 版本，协议变更） | — |
| D4 文本直读接受重复键 | P2 | 已修（已见键位图，重复即拒绝） | 8ec354f |
| D5 缺字段静默取默认值 | P2 | 未修（required/optional 需 FieldDescriptor API 变更） | — |
| D6 空 payload null 不对称 | P3 | 已修（编码改 {}） | 8ec354f |
| D7 Fields count 无编译期强制 | P3 | 未修（需宏生成 count） | — |
| D8 RegisterWithId 同名不同 id | P3 | 未修（文档已提醒） | — |
| D9 非最短 varint 被接受 | P3 | 未修（兼容性决策） | — |
| D10 Find 临时 string | P3 | 未修（C++20 异构查找优化项） | — |
| D11 WriteJsonReflect 缺上限 | P3 | 未修（编译期字段表可控） | — |


> 方法：`src/reflect` 与 `include/go2cpp/reflect` 只读审查（HEAD `8d89d50`），缺陷以 `tests/reflect/test_reflect_audit.cpp` 固化现状（`checks=5139 failures=0`）。P0/P1 未发现；下列 P2/P3 均**未修**（`src/` 只读），补测把当前行为钉住，修缺陷时需同步改断言。

| # | P | 缺陷 | file:line 证据 | 影响 | 建议 |
|---|---|---|---|---|---|
| D1 | P2 | 类型校验用「name 或 id 任一相同」即通过，与文档「名字是跨进程真正身份，id 只做快速校验」矛盾 | `include/go2cpp/reflect/codec.hpp:114-119`（`if (envelope.type_name == local_name) ok; if (id == local_id) ok;`）；文档 `codec.hpp:9-11` | 两个不同结构体共用同一 `TypeId`（跨进程动态 id 碰撞、或复制粘贴 `kId`）时，name 不同仍解成功，静默类型混淆。补测：`AuditTypeA` 消息解成 `AuditTypeB` 返回 `kOk` 且 `v=42`（`tests/reflect/test_reflect_audit.cpp:476` `TestWireTypeConsistency`） | 跨进程解码要求 name 精确匹配；id 仅用于同进程快路径且必须同时校验 name，或校验 `TypeRegistry` 的 id→name 映射 |
| D2 | P2 | 二进制紧凑快路径只比 type_id，type_name 直接跳过不校验 | `codec.hpp:157-169`（只判 `type_id != TypeIdOf<Value>()`，`cursor += name_length` 跳过名字） | 与 D1 同源且更隐蔽：即使修好 `CheckWireType`，快路径仍可接受「id 对、名字错」的消息。补测：`MakeWire(403,"AuditTypeB")` 解 `AuditTypeA` 返回 `kOk`（`test_reflect_audit.cpp:492-501`） | 快路径对 name 做 `memcmp`（长度已读，零分配）；不匹配返回 `kUnsupportedEncoding` 交通用路径 |
| D3 | P2 | 紧凑格式「字段号 = 声明下标」，schema 演进（调序/中间插入）静默错位 | 编码 `serializer_impl.hpp:303-319`（`CompactFieldPrefix` 用 `index` 当 tag）；注释承认 `serializer_impl.hpp:322-325`；解码 `serializer_impl.hpp:376-387`（只校验递增与 `< local_count`） | 两版 schema 同 `kId/kName`、字段类型相同但顺序不同时，旧消息被写进错误字段，无任何错误码。补测：`OrderAB{a=1,b=2}` 解成 `OrderBA{a=2,b=1}` 且 `kOk`（`test_reflect_audit.cpp:333-338`） | 紧凑格式引入显式稳定字段号（宏第二参数/`kFieldId`），或消息头带 schema 哈希；至少禁止在已发布 schema 中间插字段并写入文档 |
| D4 | P2 | 文本直读快路径接受重复对象键，严格解析器拒绝同一输入 | `codec.hpp:275-329`（`DecodeTextDirect` 循环无已见键检查，后一个 `payload` 覆盖前一个）；`src/reflect/json.cpp:186-189`（`duplicate object key` 直接失败） | 同一字节串两条路径语义相反：`ReflectCodec::Decode` 返回 `kOk`，`JsonParser::Parse` 返回 false。可用于绕过解码侧对账/审计（重复键走私）。补测：`test_reflect_audit.cpp:503-511`（`DecodeText` == kOk 而 `Parse` == false） | 直读路径用 4 位掩码记录 `v/id/type/payload` 已见键，重复即 `kUnsupportedEncoding` 交建树路径，保证单一语义 |
| D5 | P2 | 缺字段被静默接受并取默认值，与「解码是全量校验」的文档承诺不一致 | 文档 `codec.hpp:31-32`；文本 `serializer_impl.hpp:423-427`（缺字段 `continue`）；二进制 `serializer_impl.hpp:186-190`（只解 wire 中 count 个字段） | 截断/旧版本消息把「未发送」与「发送了默认值」混为一谈；若必填字段是 token/权限位，缺字段=默认空可能造成鉴权弱化。补测：文本 `{"a":5}` 解 `Pair` 得 `b=0`、紧凑 1 字段消息同样 `b=0`（`test_reflect_audit.cpp:513-528`） | 区分 required/optional（`FieldDescriptor` 增 flag），required 缺失返回 `kBadPayload`；或文档明确「缺字段=默认值」并让调用方自行校验 |
| D6 | P3 | 空 payload 文本编码写 `null`，解码却要求 object（detail 层不对称死分支） | 编码 `src/reflect/codec.cpp:301-302`（`payload.empty()` → `"null"`）；解码 `codec.cpp:176-179`（`payload` 非 `kObject` → `kBadText`） | `detail::EncodeEnvelope(..., empty payload, kText)` 产出的消息无法被 `detail::DecodeEnvelope` 解回；公开 `ReflectCodec::Encode` 文本路径总会生成 `{...}`，故当前不可达，属未来回归/内部 API 陷阱。 | 编码空 payload 写 `{}`，或解码把 `null` 当空对象；二选一并加往返测试 |
| D7 | P3 | `Fields(std::size_t&)` 的 count 契约无编译期强制 | `field.hpp:138`（`HasFieldList` 只检测签名）、`field.hpp:149-157`（`FieldCount` 初值 0）、`serializer_impl.hpp:107-119`（`WireFieldTable` 依赖 count） | 用户特化 `Fields` 忘记写 `count` 时静默得到空字段表，编码为空消息且无 `static_assert`；返回非静态数组则悬空（`field.hpp:209-210` 仅注释提醒）。 | 提供 `GO2CPP_REFLECT_FIELDS_END` 宏自动生成 count/数组；或首次调用时校验 count>0 并断言指针落静态区不可行，至少补负向测试 |
| D8 | P3 | `RegisterWithId` 同名不同 id 静默返回旧 id | `src/reflect/type.cpp:85-89`（同名命中直接返回 `name_it->second`，不报错） | 调用方若假设返回值==传入 id 会绑定错误类型；文档已提醒（`type.hpp:243-244`），但无 `[[nodiscard]]`/错误码。补测确认返回 5000 而非 5001（`test_reflect_audit.cpp:257`） | 返回 `std::pair<TypeId, bool>` 或对不一致返回 `kUnknownType`；至少 `[[nodiscard]]` |
| D9 | P3 | 非最短 varint 编码被接受（消息可塑性） | `buffer.hpp:269-291`（`GetVarint` 只查第 10 字节高位，不查冗余 `0x80 0x00`）；`codec.cpp:40-60`（`ReadVarintRaw` 同规则） | 同一数值有多个合法字节串，按字节做的签名/去重/审计会漏判；不是内存安全缺陷。补测见 `test_reflect_audit.cpp:463-467`（越界高位拒绝已覆盖） | 解码要求「末字节非 0x80 或长度==1」的规范形式，或文档声明接受非规范 varint |
| D10 | P3 | `TypeRegistry::Find` 每次查询构造临时 `std::string` | `src/reflect/type.cpp:102-104`（`m_by_name.find(std::string(name))`） | 热路径按名字查类型会堆分配；功能无错。 | C++20 异构查找或 `unordered_map<string_view,TypeId>` 指向稳定节点；低优先 |
| D11 | P3 | `WriteJsonReflect` 缺字段数上限检查（与二进制 `SerializeReflect` 不对称） | `serializer_impl.hpp:396-409`（无 `count > kMaxReflectFields`）；对照 `serializer_impl.hpp:127-129` | 仅编译期字段表可控，理论风险；维护一致性。 | 补同样的上限检查并返回 false |

### 8.1 字段枚举契约（重点）

- **可枚举的前提**：`FieldList<T>::Fields(std::size_t&)` 存在（`field.hpp:138`），且返回**静态存储**数组；`FieldDescriptor` 六字段全必填（`field.hpp:105-112`）。
- **名称查找**：`FindField` 用 `std::string_view == const char*`（`field.hpp:176`），忽略预计算的 `name_size`，每次比较走 `strlen`——正确但非热路径最优；字段名重复时只返回首个，后续同名字段在自描述解码中会被映射到第一个（无重复检测，`FindField` 语义）。
- **偏移计算**：`FieldOffset` 用临时对象 `Class probe{}` 取差（`field.hpp:123-131`），要求默认构造（`static_assert` `field.hpp:125-126`）；不支持位域/引用成员（成员指针无法形成），宏对私有成员不可用（`&Class::member` 在类外），这些是**未文档化的使用边界**（P3，建议补到 `docs/modules/reflect.md`）。
- **二进制契约**：自描述格式每字段携带 name+TypeId（`serializer_impl.hpp:110-120`），紧凑格式只有 tag+值（`serializer_impl.hpp:322-325`）；tag 稳定性缺陷见 D3。

### 8.2 类型注册表并发与生命周期（重点）

- 单例用函数内 static（`type.cpp:22-27`），C++11 magic static 保证首次并发构造一次；构造期 `AddBuiltin` 不加锁（`type.cpp:29-47`）安全，因为构造函数私有且只被 magic static 调用。
- 全部公开读写都持同一把 `m_mutex`：`Register` `type.cpp:53`、`RegisterWithId` `type.cpp:83`、`Find` `type.cpp:103`、`Name` `type.cpp:113`、`Describe` `type.cpp:125`、`Contains` `type.cpp:137`、`Size` `type.cpp:142`。
- `Name` 返回的 `string_view` 指向 `m_by_id` 节点内 `std::string`；`unordered_map` rehash 不失效节点引用，且本类无删除接口（`type.cpp:112-122` 注释+实现）。补测：取视图后注册 200 个新类型，视图仍等于快照（`test_reflect_audit.cpp:280-290`）；8 线程 ×100 次同名注册得到同一 id（`test_reflect_audit.cpp:259-278`）。
- 动态 id 分配：`m_next` 线性探测跳过已占用 id（`type.cpp:60-66`），到 `uint32_t` 上限返回 `kUnknownType` 且不再推进（`type.cpp:62-64`）；实际不可达。`Register` 拒绝空名/0 长/超 64 字节/`size==0`（`type.cpp:50-52`）。

### 8.3 编解码边界（重点）

- 消息头：`size < 4` → `kTruncated`；magic 比较（`codec.cpp:69-74`）；version≠1 → `kBadVersion`；未知 flags 位 → `kBadVersion`（`codec.cpp:87-89`）。
- 长度：type_name ≤64（`codec.cpp:105-107`）、payload ≤64MiB（`codec.cpp:115-120`），且都先与 `end-cursor` 比较（`codec.cpp:101-104,118-120`），不会先分配再截断。
- RLE：仅当压缩后更小才置标志（`codec.cpp:252-261`）；解压有 `max_output=kMaxBufferBytes` 上限（`codec.cpp:124-127`）。
- 载荷：紧凑 count ≤4096（`serializer_impl.hpp:362-364`）、tag 严格递增且 `< local_count`（`serializer_impl.hpp:382`）；自描述未知字段/类型不符在任何成员写入前拒绝（`serializer_impl.hpp:166-185`）；尾部多余字节拒绝（`codec.hpp:398-400`）。
- 文本：严格解析 + 深度 64 / 元素 4096 / 字符串 16MiB（`json.hpp:33-39`，`json.cpp:119,178,221,258`）；`payload` 必须是 object（`codec.cpp:176-179`）。
- 补测实测：`count=4097` → `kBadPayload`；tag 倒序 → `kBadPayload`；int8 装 zigzag(1000) → `kBadPayload`；10 字节 varint 第 10 字节=2 → `GetVarint` false；失败后目标对象保持不变（`test_reflect_audit.cpp:341-474`）。

## 9. public API 覆盖矩阵（逐 API）

**扫描口径**：`python3 scripts/scan_public_api.py` 全仓 `public_methods=2977 tests_only=437`；该脚本只输出「src 未引用、tests 引用」的候选，过滤 `include/go2cpp/reflect/` 后**仅 1 条**：`MakeFrame include/go2cpp/reflect/frame_codec.hpp test=125`。脚本不是全量清单，故矩阵按头文件 public 区段人工枚举（12 个头），逐项给声明与测试 `file:line`。

统计：**public API 51 项 / 已覆盖 51 / 覆盖率 100%**（直接调用 45 项 + 经宏/内部钩子间接 6 项）。新增 `tests/reflect/test_reflect_audit.cpp`（`go2cpp_reflect_audit_test`，`reflect_audit`）补齐了原先 0 直接调用的 `RegisterType/HasFields/FieldOffset/JsonParser/WriteJsonValue/JsonNumberTo*/EscapeJsonString/MakeArray/JsonWriter 全方法/Buffer::Skip/GetStringView/ReadPosition`。

| # | API | 声明 file:line | 测试 file:line | 状态 |
|---|---|---|---|---|
| 1 | `TypeRegistry::Instance` | `type.hpp:230` | `test_reflect_audit.cpp:236` | ✅ |
| 2 | `TypeRegistry::Register` | `type.hpp:235` | `test_reflect_audit.cpp:251` | ✅ |
| 3 | `TypeRegistry::RegisterWithId` | `type.hpp:245` | `test_reflect_audit.cpp:254` | ✅ |
| 4 | `TypeRegistry::Find` | `type.hpp:248` | `test_reflect_audit.cpp:236` | ✅ |
| 5 | `TypeRegistry::Name` | `type.hpp:251` | `test_reflect_audit.cpp:240` | ✅ |
| 6 | `TypeRegistry::Describe` | `type.hpp:254` | `test_reflect_audit.cpp:244` | ✅ |
| 7 | `TypeRegistry::Contains` | `type.hpp:257` | `test_reflect_audit.cpp:248` | ✅ |
| 8 | `TypeRegistry::Size` | `type.hpp:260` | `test_reflect_codec.cpp:448` | ✅ |
| 9 | `RegisterType<T>` | `type.hpp:286` | `test_reflect_audit.cpp:231` | ✅ |
| 10 | `TypeIdOf<T>` | `type.hpp:178` | `test_reflect_codec.cpp:421` | ✅ |
| 11 | `TypeNameOf<T>` | `type.hpp:191` | `test_reflect_codec.cpp:431` | ✅ |
| 12 | `IsBuiltinType<T>` | `type.hpp:204` | `test_reflect_codec.cpp:438` | ✅ |
| 13 | `FieldOffset` | `field.hpp:124` | `test_reflect_audit.cpp` TestApiSurface | ✅ |
| 14 | `HasFields<T>` | `field.hpp:143` | `test_reflect_audit.cpp:300` | ✅ |
| 15 | `FieldCount<T>` | `field.hpp:149` | `test_reflect_audit.cpp:302` | ✅ |
| 16 | `FindField<T>` | `field.hpp:166` | `test_reflect_audit.cpp:306` | ✅ |
| 17 | `Buffer::PutU8` | `buffer.hpp:132` | `test_reflect_codec.cpp:351` | ✅ |
| 18 | `Buffer::PutBytes` | `buffer.hpp:141` | `test_reflect_audit.cpp:449` | ✅ |
| 19 | `Buffer::PutString` | `buffer.hpp:163` | `test_reflect_codec.cpp:354` | ✅ |
| 20 | `Buffer::PutVarint` | `buffer.hpp:175` | `test_reflect_audit.cpp:449` | ✅ |
| 21 | `Buffer::PutSignedVarint` | `buffer.hpp:189` | `test_reflect_codec.cpp:533` | ✅ |
| 22 | `Buffer::GetU8` | `buffer.hpp:198` | `test_reflect_crossplatform.cpp:634` | ✅ |
| 23 | `Buffer::GetBytes` | `buffer.hpp:208` | `test_reflect_crossplatform.cpp:615` | ✅ |
| 24 | `Buffer::GetStringView` | `buffer.hpp:227` | `test_reflect_audit.cpp:452` | ✅ |
| 25 | `Buffer::GetString` | `buffer.hpp:244` | `test_reflect_codec.cpp:584` | ✅ |
| 26 | `Buffer::GetVarint` | `buffer.hpp:269` | `test_reflect_audit.cpp:465` | ✅ |
| 27 | `Buffer::GetSignedVarint` | `buffer.hpp:294` | `test_reflect_codec.cpp:553` | ✅ |
| 28 | `Buffer::Skip` | `buffer.hpp:304` | `test_reflect_audit.cpp` TestApiSurface | ✅ |
| 29 | `Buffer::Reserve/Clear/Remaining/ReadPosition/size/data/ok/Fail` | `buffer.hpp:102/95/75/80/65/115/85/90` | `test_reflect_audit.cpp` TestApiSurface | ✅ |
| 30 | `ReflectCodec::Encode`（vector 重载） | `codec.hpp:445,452` | `test_reflect_codec.cpp:312` | ✅ |
| 31 | `ReflectCodec::Decode`（vector 重载） | `codec.hpp:465,470` | `test_reflect_codec.cpp:321` | ✅ |
| 32 | `ReflectCodec::Peek` | `codec.hpp:473` | `test_reflect_audit.cpp:530` | ✅ |
| 33 | `ReflectCodec::PeekType` | `codec.hpp:479` | `test_reflect_audit.cpp:537` | ✅ |
| 34 | `RleCompress` | `compress.hpp:60` | `test_reflect_audit.cpp:469` | ✅ |
| 35 | `RleDecompress` | `compress.hpp:70` | `test_reflect_audit.cpp:472` | ✅ |
| 36 | `EscapeJsonString` | `json.hpp:42` | `test_reflect_audit.cpp` TestApiSurface | ✅ |
| 37 | `JsonValue::Find/MakeObject/MakeArray` | `json.hpp:63/66/68` | `test_reflect_audit.cpp:567` + TestApiSurface | ✅ |
| 38 | `JsonWriter::BeginObject/EndObject/BeginArray/EndArray/Key` | `json.hpp:84/86/88/90/92` | `test_reflect_audit.cpp` TestApiSurface | ✅ |
| 39 | `JsonWriter::String/Int/Uint/Double/NumberLiteral/Bool/Null/ok/Fail` | `json.hpp:94/96/98/100/102/104/106/109/114` | `test_reflect_audit.cpp` TestApiSurface | ✅ |
| 40 | `WriteJsonValue` | `json.hpp:134` | `test_reflect_audit.cpp:566` | ✅ |
| 41 | `JsonParser::Parse` | `json.hpp:147` | `test_reflect_audit.cpp:503` | ✅ |
| 42 | `JsonNumberToInt64` | `json.hpp:152` | `test_reflect_audit.cpp:581` | ✅ |
| 43 | `JsonNumberToUint64` | `json.hpp:155` | `test_reflect_audit.cpp:584` | ✅ |
| 44 | `JsonNumberToDouble` | `json.hpp:158` | `test_reflect_audit.cpp:590` | ✅ |
| 45 | `CodecStatusName` | `status.hpp:43` | `test_reflect_crossplatform.cpp:73` | ✅ |
| 46 | `MakeFrame` | `frame_codec.hpp:88` | `test_reflect_codec.cpp:1037` | ✅ |
| 47 | `EncodeFrame` | `frame_codec.hpp:84` | `test_reflect_codec.cpp:1074` | ✅ |
| 48 | `DecodeFrame` | `frame_codec.hpp:110` | `test_reflect_codec.cpp:1049` | ✅ |
| 49 | `Serialize/Deserialize/SerializeCompact/DeserializeCompact`（钩子） | `serializer.hpp:48`、`field.hpp:50-65` | `test_reflect_crossplatform.cpp:1274`（经宏/直接） | ✅ 间接 |
| 50 | `WriteJson/ReadJson/EstimateJson/AppendJson/ReadJsonDirect`（钩子） | `field.hpp:56-73` | `test_reflect_audit.cpp:594`（EstimateJson）+ 文本往返 `test_reflect_audit.cpp:599` | ✅ 间接 |
| 51 | `Serializer<T>` 主模板/内置偏特化 | `serializer_impl.hpp:553/579` | `test_reflect_codec.cpp:338/340` | ✅ |

## 10. 安全审计（6 项）

| # | 检查项 | 结论 | file:line + 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | **无问题**（1 条 P3 可塑性见 D9） | `buffer.hpp:314-320` 写入上限用 `count > m_limit || m_data.size() > m_limit - count`，先判大再减，无下溢；`PutSignedVarint` 用无符号移位+`value >> 63` 实现 zigzag，不依赖有符号左移（`buffer.hpp:189-193`）；varint 第 10 字节只允许 ≤1（`buffer.hpp:278-281`、`codec.cpp:49-51`）；窄化解码先做范围检查（`serializer_impl.hpp:238-241`、`617-625`）；`EncodeTextFast` 的加法有 `payload_estimate > kMaxBufferBytes` 与减法保护（`codec.hpp:208-213`）。 |
| 2 | 数组/缓冲区越界 | **无问题** | 所有 `Get*` 先查 `Remaining()`/`end-cursor`（`buffer.hpp:198-224,227-266`、`serializer_impl.hpp:261-294`）；`RleDecompress` 边解边查 `max_output` 与原始长度（`compress.cpp` 解码循环，`compress.hpp:67-71`）；JSON 元素/深度/字符串上限（`json.cpp:119,178,221,258`）；`DeserializeReflect` 的栈上 32 槽仅在 `count<=32` 时使用，否则堆分配（`serializer_impl.hpp:155-165`）；`DeserializeCompactReflect` 的 `tags[index]` 与 `fields[tags[index]]` 都有界（`serializer_impl.hpp:382-392`）。 |
| 3 | 生命周期（悬垂/双重释放/UAF） | **无问题（有 1 条文档化约束）** | `Name` 视图指向不删除、rehash 不移动的 map 节点（`type.cpp:112-122`；补测 `test_reflect_audit.cpp:280-290`）；`FieldList` 要求静态数组（`field.hpp:199-210`），无编译期强制（D7）；`FieldOps` 全为无捕获函数指针，不持有对象（`field.hpp:78-99`）；解码用局部 `temp` 成功后 move/assign，失败不触碰目标（`codec.hpp:371-401`、`codec.hpp:179-188`）。 |
| 4 | 未定义行为 | **无已证实 UB** | `FieldOffset` 在同一对象内部取两个地址相减（`field.hpp:127-130`），未用 `offsetof`，不触发 `-Winvalid-offsetof`；double 编解码用 `memcpy` 到 `uint64_t` 再按小端展开（`serializer_impl.hpp:41-65`），无严格别名问题，且与主机字节序无关；`std::memcpy` 源/目标不重叠；JSON 数字解析用 `from_chars`/显式路径（`json.cpp`）。注意 D3/D5 是契约问题，不是 UB。 |
| 5 | 输入验证（长度/深度/嵌套上限） | **大体到位，1 条 P2 + 1 条 P3** | 长度：type_name≤64、payload≤64MiB（`codec.cpp:101-120`）；容器：count≤4096（`serializer_impl.hpp:150-152,362-364`）；JSON：depth≤64/元素≤4096/字符串≤16MiB（`json.hpp:33-39`）；重复键仅在建树路径拒绝（D4，`json.cpp:186-189` vs `codec.hpp:275-329`）；非规范 varint 接受（D9）。补测：70 层嵌套、4097 元素数组、`{\"a\":1,\"a\":2}` 均被 `JsonParser` 拒绝（`test_reflect_audit.cpp:545-560`）。 |
| 6 | 错误处理（吞错/断言/资源泄漏） | **无吞错（1 条 P3 不对称）**；无断言式终止 | `Buffer::Fail` 粘性（`buffer.hpp:85-92`），失败后 `ok()` 持续 false；`DeserializeReflect` 先完整读字段表并校验，再写成员，避免部分写入（`serializer_impl.hpp:166-190`）；`DecodeEnvelopeValue` 校验 `in.Remaining()==0`（`codec.hpp:398-400`）；`EncodeEnvelope` 对 `bad_alloc` 返回 `kTooLarge`（`codec.cpp:263-268`）；`WireFieldTable` 失败返回空并由 `SerializeReflect` 转 false（`serializer_impl.hpp:107-135`）。P3：`WriteJsonReflect` 无 count 上限（D11）。全模块无 `assert`/`abort`/`exit` 调用（`grep -n 'assert\|abort\|exit(' src/reflect include/go2cpp/reflect` 仅注释）。 |

### 10.1 补充证据（补测与验收）

- 新增 `tests/reflect/test_reflect_audit.cpp`（纯 ASCII，726 行）+ `cmake/Go2CppReflectTests.cmake` 新 target `go2cpp_reflect_audit_test` / ctest `reflect_audit`。
- 实测：`./.build-t4-reflect/go2cpp_reflect_audit_test` → `checks=5139 failures=0`（含 5000 次固定种子 fuzz，失败路径均校验目标对象不变）。
- 验收：`ctest --test-dir .build-t4-reflect -R reflect --output-on-failure` → `100% tests passed, 0 tests failed out of 6`（`reflect_codec`、`reflect_crossplatform`、`reflect_audit` + 3 个依赖 reflect 的 config/json 测试）。
- 变异说明：本节只追加文档与测试、`src/` 只读，无可变异的生产代码改动；补测的「红/绿」替代证据为 D1–D5 的现状断言（若修缺陷，对应断言必须翻转）。构建在 HEAD `8d89d50` + 本批工作区改动（未 commit）上完成。

## 11. B4 阶段补测（2026-11-27，HEAD `5162afa`）

> 标准：`docs/longrun/00-master-plan.md:30-36`。本轮只改 `tests/reflect/**` 与本报告；`src/`、`include/`、`cmake/` 未改。

| 类别 | 状态 | 证据（命令 + 数字） |
|---|---|---|
| ① 1e6 压测 | ✅ | 复用 `tests/reflect/test_reflect_crossplatform.cpp:1296` 的 1e6 固定种子随机往返；本轮 `.build-b4/reflect_cross` 实跑 **checks=29654 failures=0**（0.04s）。 |
| ② 10 万随机 | ✅ | 同上 1e6 随机 > 10 万门槛，固定种子可复现。 |
| ③ ≥3 场景 | ✅ | `tests/reflect/test_reflect_codec.cpp` 6 个真实场景（注册/往返/压缩/文本/帧对接/错误族）；crossplatform 另有 5 组场景断言。 |
| ④ 混合+变异 | ✅ | 新增 `tests/reflect/test_reflect_b4.cpp`：4 编码线程 × 25,000 = **100,000** 条消息，容量 256 有界队列背压；慢解码每 100 条 sleep 50µs；每 1000 条注入 2 条坏消息（截断/magic），**200/200 全部拒绝且失败时目标对象保持不变**；另 8 线程 80,000 条两条消息串接、`consumed` 精确对拍。实测 **checks=6 failures=0，wall=530ms**。 |

- 复跑命令：`g++ -O2 -std=c++17 -pthread -Iinclude tests/reflect/test_reflect_b4.cpp src/reflect/*.cpp src/bento/net/frame.cpp src/hash/crc32.cpp src/hash/hash.cpp -o .build-b4/reflect_b4 && ./.build-b4/reflect_b4`
- 变异：本模块未改 `src/`；B4 的 2 条变异由 metrics（Counter::Inc no-op）与 math（Modf ±Inf）承担，见对应报告。
- 未做：link/帧层混合压测（reflect 无网络层，混合以编解码并发 + 坏消息部分失败表达）。

## 12. 九阶段重滚（阶段 1–5，2026-11-29，HEAD `929aa89`）

> §1–§11 是 2026-11-18 @`ef43dfc` / 2026-11-27 @`5162afa` 的记录，行号以旧 HEAD 为准；
> 本节所有 `file:line` 以 `929aa89` 实测为准。§8 的 D1–D11 未在本轮修复，仍是开放缺陷。
> 本轮只改 reflect 自己的文件（`src/reflect/**`、`include/go2cpp/reflect/**`、`tests/reflect/**`、
> `bench/reflect/**`、两份 `docs/research/reflect-*.md`、本报告、矩阵 reflect 行）；
> `tools/cli/**`、`src/hash/**` 只读未碰。

### 12.1 阶段 1：工业源码调研（`docs/research/reflect-industry.md`，54 行）

| 库 | 读到的关键机制 | 我们抄了什么 |
|---|---|---|
| Rust serde / serde_derive | derive 生成 `__Field` 枚举 + `visit_str` 常量 `match`；`serialize_struct(name, len)` 的 `len` 是编译期常量；`#[serde(borrow)]` 是显式零拷贝契约 | 字段名/字段数编译期定死；名字用常量表分派；零拷贝写进类型契约 |
| C++ boost.pfr | `detail/fields_count.hpp:30 ubiq_lref_constructor` 聚合初始化探测字段数；`core.hpp:223 for_each_field` + `index_sequence` 折叠展开；零运行期元数据 | 编译期字段数（`FieldList<T>::kFieldCount`）；`ForEachField` 作为运行期枚举入口，与 pfr 编译期路径分开比较 |
| Go reflect | `type.go:1167 structType.Field(i)` 复制 `StructField`（`Index` 在 i≥256 才分配）；`:1345 FieldByName` 线性扫；`:725 Name()` 走 `nameOff` 惰性成串；`value.go:1264 Value.Field` 直接 `ptr+offset` | offset 预计算直接寻址；名字 `string_view` 指向字面量（比 Go 更彻底）；按名查找做哈希索引（Go 是线性，我们可更好） |

**不抄**：serde 的 proc-macro、pfr 的 `unsafe_declval` UB 技巧、Go 的 interface 装箱/`[]int` 索引分配/线性按名查找。

### 12.2 阶段 2/3：差距矩阵与二次滚动（`docs/research/reflect-gap.md`，56 行）

二次滚动修正了盘点/旧报告的 6 处过时或误判：

1. ⑤ 旧 `asm-reflect.md` 是 2026-10 归档、非当前 HEAD → 本轮重编 bench 做前后 objdump，归档不复用。
2. ⑬ 旧报告「`src/` 只读，无可变异」是审查期约束 → 本轮已授权，改实现（索引漏字段）而非改断言。
3. ⑭ `tests/bench/bench_reflect.cpp` 有 samples=5 的 CV 逻辑，但**未注册 CMake**（`cmake/Go2CppTests.cmake:2136` 注释排除）→ 本轮直编跑出数字。
4. ⑮ 旧对照是 protobuf（编解码库，不是反射库）→ 本轮补 boost.pfr + Go reflect 真头文件/真运行时。
5. ⑨ 旧 1e6 是「随机往返」不是「字段遍历」→ 本轮单列 1e6 遍历 + 1e6 按名查找。
6. ⑫ `test_reflect_b4.cpp` 存在但未注册 ctest → 本轮 r9 内置混合段并给出直编命令。

### 12.3 阶段 4：开发（3 项架构 + 1 条热路径，4 个 commit）

| # | 改动 | 文件:line（HEAD `929aa89`） | 机制 | commit |
|---|---|---|---|---|
| A | 字段名零拷贝表 + 开放寻址哈希查找 | `include/go2cpp/reflect/field_index.hpp:49`（FNV-1a 64）、`:66`（`FieldIndex<T>`）、`:96`（`Find`）；`field.hpp:192`（`FindFieldLinear` 基线）、`field_index.hpp:178`（`FindFieldFast`） | 首次构建把 `const char*`+`name_size` 转成 `string_view` 表（不复制字符串），容量 ≥2×字段数；比较先比长度再 `memcmp`，不再每字段 `strlen`；平均 ~1 次探测 | `17f5f2f` |
| B | 类型 id 稳定化 | `type.hpp:81`（`StableTypeId`）、`:267`（`RegisterStable`）、`:296`（独立 registry 构造）、`:327`（`StableTypeIdOf`）、`:344`（`RegisterTypeStable`）；`src/reflect/type.cpp:102-134` | FNV-1a 32 + 最高位置 1，名字相同 → id 相同；冲突确定性线性探测；内置 1..8 固定不变；独立 registry 支持双端模拟 | `44d2649` |
| C | 编译期字段计数 | `field.hpp:157`（`CompileTimeFieldCount`）、`:168`（`FieldCount` 优先用常量） | `FieldList<T>::kFieldCount` 可选；有常量时 `FieldCount<T>()` 不再调用 `Fields()`；`FieldIndex` 构建时 Debug 断言常量 == 真实 count | `17f5f2f` |
| D | JSON 解码热路径切快查找 | `serializer_impl.hpp:178,418` | `FindField` → `FindFieldFast`；自描述消息每字段按名匹配从线性变哈希 | `17f5f2f` |

**零拷贝边界**：`FieldIndex::NameAt()` 返回的 `string_view.data()` 与 `FieldDescriptor::name` 字面量地址相同（r9 测试 `:204` 断言指针相等）；索引本身只在首次 `Get()` 时分配一次（`std::vector`），之后查找零分配。
**偏移语义不变**：仍用 `FieldOffset` 临时探针（`field.hpp:123-131`），未引入 `offsetof`；新增的 `kFieldCount` 只影响计数，不改变字段表与线上格式。

### 12.4 阶段 5：三件套①（本轮部分）

#### 12.4.1 架构自检 6 项

| # | 检查项 | 结论 | 证据 |
|---|---|---|---|
| 1 | 分层图 + 依赖方向 | ✅ 五层单向：`buffer.hpp`（字节原语）→ `type.hpp`（TypeId/FieldList/Registry）→ `field.hpp`（FieldDescriptor/宏）→ `field_index.hpp`（名字索引）→ `serializer_impl.hpp`/`json*`（编解码）→ `codec.hpp`（信封）→ `frame_codec.hpp`（帧）。反向依赖 0：`field.hpp` 不包含 `serializer_impl.hpp`，`type.hpp` 不包含 `field.hpp` | 头文件 include 图 `grep -n '#include' include/go2cpp/reflect/*.hpp`；`reflect.hpp:23-35` 的包含顺序注释 |
| 2 | 所有权/生命周期 | ✅ 表见下；新增 `FieldIndex` 静态对象进程级、`string_view` 指向字面量/静态表，均不随调用失效 | `field_index.hpp:66-160`；`type.cpp:112-122` 的 map 节点稳定性 |
| 3 | 热路径拷贝次数 | ✅ 量化：`FindFieldFast` 0 堆分配/0 字符串拷贝（仅 1 遍名字哈希）；`Serialize` 标量每字段 1 次写入 `vector` 扩容（摊还），字符串 1 次 `memcpy`；`Deserialize` 字符串 1 次 `assign`；JSON 建树路径每个键/值各 1 次 `std::string` 拷贝，`json_direct` 路径 0 建树 | `field_index.hpp:96-118`；`buffer.hpp:163-170`；`serializer_impl.hpp:271`；`json.hpp:53`（JsonValue 持有 string） |
| 4 | 扩展点（新增一个反射类型要改几处） | ✅ 业务 struct **1 处**（写 `FieldList<T>` 特化 + 每字段一行宏，`src/reflect` 0 改动）；新增内置标量 **3 处**（TypeId 常量、TypeTraits 偏特化、Serializer 分支）；新增编码形态 **2 处**（`FieldOps` 9 指针 + 宏展开）。`kFieldCount` 是可选优化，不增加必改点 | `type.hpp:85-103`、`field.hpp:105-112`、`field.hpp:213-253`、`field_index.hpp:13-16` |
| 5 | 线程安全 | ✅ `TypeRegistry` 全部公开操作同一把锁（`type.cpp:53-151`）；`FieldIndex` 用 magic static 一次构建、之后只读；r9 L5 4 线程编解码 + 并发注册 200 类型 failures=0 | `test_reflect_r9.cpp:467-520` |
| 6 | 可测试性/可复跑 | ✅ 新 API 全部有 file:line 断言（r9 1193 checks）；bench 与 Go 对照均有文件头直编命令；旧 audit 5139 checks 复跑仍绿 | 本节 12.4.3/12.4.5 |

**所有权/生命周期表**

| 对象 | 所有者 | 有效期 | 借用规则 |
|---|---|---|---|
| `FieldDescriptor[]` | 用户 `FieldList<T>::Fields()` 内 `static` 数组 | 进程生命周期 | 只读；返回指针/引用可长期持有 |
| `FieldDescriptor::name` | 字符串字面量 | 进程生命周期 | `string_view` 只读，不释放 |
| `FieldOps` 9 个函数指针 | 无捕获 lambda（编译期生成） | 进程生命周期 | 不持有对象；`object` 由调用方保证有效 |
| `FieldIndex<T>` | 函数内 `static`（`Get()`） | 进程生命周期 | 只读；`NameAt/At` 视图不失效 |
| `TypeRegistry::Entry` | `unordered_map` 节点（只增不删） | 进程生命周期 | `Name()` 的 `string_view` 指向节点内 `std::string`；rehash 不移动节点 |
| `FieldList<T>::kFieldCount` | 编译期常量 | 编译期 | 仅用于计数优化，Debug 下与真实表断言一致 |

#### 12.4.2 objdump 指令数（`-O2 -DNDEBUG -fno-inline`，g++ 13.3）

命令：`g++ -O2 -DNDEBUG -fno-inline -std=c++17 -Iinclude bench/reflect/bench_reflect_r9.cpp src/reflect/type.cpp src/reflect/json.cpp src/reflect/compress.cpp src/reflect/codec.cpp -pthread -o .build-ref9/bench_reflect_asm`，再按 `nm -S -C` 地址区间 `objdump -d` 计数。

| 路径 | 符号 | 字节 | 指令数 | 运行期 |
|---|---|---:|---:|---:|
| 字段遍历（运行期表） | `asm_probe_traversal` + `ForEachField` + lambda | 101 + 61 + 18 | **29 + 20 + 6** | 0.42 ns/field |
| 旧按名查找（线性，基线） | `FindFieldLinear<R9Message>` | 210 | **64** | 13.40 ns/op |
| 新按名查找（哈希） | `FieldIndex<R9Message>::Find` | 257 | **78** | 4.76 ns/op |
| 新查找入口 | `FindFieldFast<R9Message>`（含 `Get()` 调用） | 80 | **29** | — |

**结论**：哈希路径静态指令数 **+47.9%**（64 → 78+29，含一次 `Get()` 入口），但每 op 时间 **−64.5%**（13.40 → 4.76 ns）；线性路径 8 字段 × 2 次字符串比较的分支/`strlen` 成本在静态字节数里看不到，却在执行时占主导。字段遍历本体 20 条指令，循环展开后每字段约 1.2 cycle，接近物理下限（见 12.4.4）。**权衡如实记录：以代码体积换查找延迟。**

#### 12.4.3 L1–L6 证据（`tests/reflect/test_reflect_r9.cpp`，1193 checks / 0 failures）

| 层 | 要求 | 实测 | 证据 |
|---|---|---|---|
| L1 | API 覆盖 | 新增 13 个 API 全部有断言；旧 51 项矩阵仍见 §9；合计 `checks=1193` | `test_reflect_r9.cpp:545-556`（API 列表）、`:195-303`（快照/查找/遍历/注册） |
| L2 | 1e6 次 | **1,000,000 次遍历（8,000,000 字段访问）+ 1,000,000 次按名查找**；最终 run（loadavg 2.24）：遍历 0.38 ns/visit、哈希查找 5.15 ns/op、线性 13.23 ns/op（ratio 0.390） | `test_reflect_r9.cpp:307-366`；输出 `[L2]` |
| L3 | 10 万固定种子 | `seed=0x52394C4F47474943`，**100,000** 次随机命中/未命中查找，哈希与线性结果 **mismatches=0**，hits=50,066 | `test_reflect_r9.cpp:374-407`；输出 `[L3]` |
| L4 | ≥3 场景 | ① 二进制 `Serialize/Deserialize` 往返（含 string/bytes/bool）；② JSON `WriteJson`→`JsonParser::Parse`→`ReadJson` 往返 + 未知字段拒绝且目标不变；③ 双 registry 反序注册 → 同一 name 同一 id → `Name(id)` 路由成功 | `test_reflect_r9.cpp:411-464`；输出 `[L4] binary=ok json=ok registry=ok` |
| L5 | 混合（并发编解码+并发注册+截断拒绝） | 4 线程 ×25,000 = **100,000** 条消息编解码；并发 registrar 注册 200 类型；每 256 条注入截断消息（约 390 条）全部拒绝且目标保持 123456；`produced=100000 consumed=100000 failures=0` | `test_reflect_r9.cpp:467-520`；输出 `[L5]` |
| L6 | 变异红→绿 | **改坏点**：`field_index.hpp` 建表循环 `position < m_count` → `position + 1 < m_count`（索引漏最后一个字段 `blob`）。红：`checks=1193 failures=15`（8 类断言：零拷贝指针/名字、快查命中、L2 found、JSON blob 等），日志 `/tmp/r9_mut3.log`；还原：`cp` 回原文件重编 → `checks=1193 failures=0` | 补丁：`field_index.hpp:150` 的循环上界；红/绿见本节命令 |

**变异补丁（可复现）**

```diff
- for (std::size_t position = 0; position < m_count; ++position) {
+ for (std::size_t position = 0; position + 1 < m_count; ++position) {
```

**CV/同窗口 A/B**：bench 在同一进程内交替跑哈希/线性（同窗口），5 轮中位 4.76 vs 13.40 ns（ratio 0.355），进程内 CV 0.13–2.40%（1 次冷启动 21.16% 已剔除）；跨 5 个进程中位 4.763 ns，极差 5.8%，loadavg 1.70–2.24。

#### 12.4.4 18 类对照（前 5 类 + 物理下限）

| # | 类别 | 本模块落点 | 证据/量化 |
|---|---|---|---|
| 1 | 分支消除/分支预测 | 名字查找从「8 字段 × 长度+内容两次比较」降为「哈希 + 1 次探测 + 长度/内容比较」；未命中在空桶提前返回 | 13.40 → 4.76 ns/op（−64.5%），objdump 64 → 78+29 条 |
| 2 | 查表 | `FieldIndex::m_slots` 开放寻址表（容量 ≥2N），`FieldDescriptor` 静态表按偏移直接读 | `field_index.hpp:96-118`；元数据读 0.55 ns/op |
| 3 | 位运算/哈希 | 字段名 FNV-1a 64（`0x100000001b3`）；稳定类型 id FNV-1a 32 + 高位段 | `field_index.hpp:49-57`、`type.hpp:81-93`；1,000 名字 id 唯一 |
| 4 | 指令替换/向量化 | **我们的弱项**：pfr `for_each_field` 对连续 int32 值做 8 路展开/SIMD，0.14 ns/field；我们的元数据 AoS（112 B/项）无法向量化，0.42 ns/field，**2.96×** | 见 12.4.5 dim4；根因是 AoS 布局，不是实现懒惰 |
| 5 | 数据布局（AoS→SoA） | 若把 `offset[]/type_id[]/name_size[]` 拆成 SoA，遍历可向量化到 ~0.14 ns/field；代价是 `FieldDescriptor` API 变更，**本轮不做**，列入后续 | 结构性建议，未实现 |

**物理下限**（3 GHz、4-wide、L1 命中）：

- 遍历 8 字段：8×(3 次 load + 2 次 add) = 40 uops ≈ 10 cycle/对象 ≈ **3.3 ns/对象（0.42 ns/field）**；实测 0.42 ns/field → **≈1.0× 下限**。
- 按名查找（8 字节名字）：FNV 8×2 uops + 探测 ~5 load/compare ≈ 25 uops ≈ 7 cycle ≈ **2.3 ns/op**；实测 4.76 ns → **≈2.1× 下限**（分支/间接 load 未完全填满流水线）。
- pfr 值遍历：8 load + 8 add = 16 uops ≈ 4 cycle ≈ 1.3 ns/对象（0.17 ns/field）；实测 0.14 ns/field → 已贴下限（编译器向量化）。

#### 12.4.5 ≥2 库 × 5 维 + ≤1.1×（真链接/真运行）

环境：WSL2 Ubuntu 24.04、g++ 13.3、Go 1.27.1、Boost 1.83（`/usr/include/boost/pfr.hpp`）；C++ `taskset -c 2`，Go 未绑核；每维 1e6 次 × 5 轮取中位。命令见 12.4.6。

| 维 | 指标 | 我们 | Go reflect | 比值（我们/Go） | boost.pfr | 比值（我们/pfr） | ≤1.1× |
|---|---|---|---:|---:|---:|---:|---:|:-:|
| 1 | 运行期字段枚举 ns/field | 0.42 | 13.26 | **0.032×** | N/A（无运行期枚举） | — | ✅ |
| 2 | 按名查找 ns/op | 4.76 | 35.54 | **0.134×** | N/A（无字段名） | — | ✅ |
| 3 | 元数据读取 ns/op | 0.55 | 16.20 | **0.034×** | N/A | — | ✅ |
| 4 | 编译期/值遍历 ns/field | 0.42（运行期元数据） | 2.30（`Value.Field`+取值） | **0.183×** | 0.14（纯值展开） | **2.96× ❌** | ❌（pfr） |
| 5 | 每字段元数据字节 | 112 | 104 | **1.077×** | 0（编译期） | N/A | ✅ |

**判定（不粉饰）**：5 维中 4 维对 Go ≤1.1×（且大幅更快）；对 pfr，dim4 是 **2.96× 慢**，原因是语义不同——pfr 是编译期展开直接读值，我们是运行期元数据表（AoS 112 B/项，不能 SIMD）；dim5 我们比 Go 多 8 B/字段（112 vs 104，1.077×，仍 ≤1.1×）。**⑮ 记 🟡（2 库×5 维已做，但 ≤1.1× 未全达标），不写成 ✅。**

Go 原始数字：`enum=13.262`、`lookup=35.544`、`metadata=16.204`、`value=2.304`、`name=10.700` ns/op，CV 0.31–7.97%；`sizeof(reflect.StructField)=104`、每类型元数据 832 B。

#### 12.4.6 复跑命令（全部可一键）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# r9 证据测试（L1–L5）
g++ -O3 -DNDEBUG -std=c++17 -Iinclude tests/reflect/test_reflect_r9.cpp \
    src/reflect/type.cpp src/reflect/json.cpp src/reflect/compress.cpp src/reflect/codec.cpp \
    -pthread -o .build-ref9/reflect_r9_test && ./.build-ref9/reflect_r9_test
# 期望：checks=1193 failures=0

# 旧回归（audit 5139 checks）
g++ -O2 -DNDEBUG -std=c++17 -Iinclude tests/reflect/test_reflect_audit.cpp \
    src/reflect/type.cpp src/reflect/json.cpp src/reflect/compress.cpp src/reflect/codec.cpp \
    -pthread -o .build-ref9/reflect_audit_test && ./.build-ref9/reflect_audit_test
# 期望：checks=5139 failures=0

# 基准（C++，5 轮进程内 CV；外层再跑 5 次取跨进程中位）
g++ -O2 -DNDEBUG -std=c++17 -Iinclude bench/reflect/bench_reflect_r9.cpp \
    src/reflect/type.cpp src/reflect/json.cpp src/reflect/compress.cpp src/reflect/codec.cpp \
    -pthread -o .build-ref9/bench_reflect_r9
taskset -c 2 ./.build-ref9/bench_reflect_r9

# objdump（-fno-inline 保证一个路径一个符号）
g++ -O2 -DNDEBUG -fno-inline -std=c++17 -Iinclude bench/reflect/bench_reflect_r9.cpp \
    src/reflect/type.cpp src/reflect/json.cpp src/reflect/compress.cpp src/reflect/codec.cpp \
    -pthread -o .build-ref9/bench_reflect_asm
nm -S -C .build-ref9/bench_reflect_asm | grep -E 'asm_probe|FindField'

# Go reflect 五维
cd bench/reflect/go_reflect_bench && go run main.go
```

### 12.5 结论与剩余缺口

- **本轮关闭**：① 分层图/依赖方向；② 所有权表；③ 拷贝计数；⑤ objdump 前后；⑬ 真变异红→绿；⑭ 5 轮 CV + 同窗口 A/B；⑨ 1e6 遍历/查找；⑩ 10 万固定种子；⑧ 新 API 覆盖；⑪ 三场景；⑫ 混合并发。
- **部分**：⑦ 18 类只做前 5 类 + 物理下限（🟡，13 类未做）；⑮ 2 库×5 维真跑，但 pfr 遍历维 2.96× 未达 ≤1.1×（🟡）。
- **仍缺**：⑥ cachegrind/IPC（WSL2 `perf_event` 受限，本轮时间未跑）；§8 D1–D11 的 P2/P3 正确性缺陷未修（不在本轮阶段 1–5 范围）。
- **缺口估计**：8.5 → **约 2.0**（⑥1 + ⑦0.5 + ⑮0.5），其余项有本轮数字/产物支撑。**未达 0，不宣称达标。**

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | `include/go2cpp/reflect/field_index.hpp:100`（`FieldIndex::Find`）：`slot = FieldNameHash(name) & m_mask` → `(FieldNameHash(name) + 1) & m_mask`（查找起点与建表哈希错位） |
| 红 | `g++ -O3 -DNDEBUG -std=c++17 -Iinclude tests/reflect/test_reflect_r9.cpp src/reflect/{type,json,compress,codec}.cpp src/error/legacy.cpp -pthread` → **checks=1193 failures=28** |
| 还原 | `git checkout -- include/go2cpp/reflect/field_index.hpp` |
| 绿 | 同命令 → `checks=1193 failures=0` |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。注：只改 FNV 乘数不破坏查找（建表/查找同函数），必须改查找起点才红，见 2026-11-30 首轮试错记录。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | （）： → （查找起点与建表哈希错位） |
| 红 |  → **checks=1193 failures=28** |
| 还原 |  |
| 绿 | 同命令 →  |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。注：只改 FNV 乘数不破坏查找（建表/查找同函数），必须改查找起点才红，见 2026-11-30 首轮试错记录。
