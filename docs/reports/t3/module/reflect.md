# 模块 reflect 三阶段审查

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（WSL），非 `E:\CodexWorkspace\Go2Cpp` 旧副本
- 分支 `feat/isolated`，HEAD `ef43dfc`（审查时 `git rev-parse --short HEAD` 实测）
- 代码规模：`src/reflect` 4 个 .cpp 共 1464 行；`include/go2cpp/reflect` 12 个头共 3584 行
- 审查时间：2026-11-18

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
