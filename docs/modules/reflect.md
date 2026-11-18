# reflect：字段反射与二进制/文本序列化

一句话：给普通 struct 写一个 `FieldList<T>` 特化，就能用 `ReflectCodec` 做二进制紧凑编码或 JSON 文本编解码，无需继承基类、无需运行期注册。

## 最小用法

```cpp
#include <vector>
#include "go2cpp/reflect/reflect.hpp"

struct LoginRequest {
    std::string user;
    std::string token;
    std::int64_t timestamp = 0;
};

template <>
struct go2cpp::reflect::FieldList<LoginRequest> {
    static constexpr go2cpp::reflect::TypeId kId = 100;          // 可选
    static constexpr const char* kName = "LoginRequest";          // 可选
    static const go2cpp::reflect::FieldDescriptor* Fields(std::size_t& count) {
        static const go2cpp::reflect::FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(LoginRequest, user),
            GO2CPP_REFLECT_FIELD(LoginRequest, token),
            GO2CPP_REFLECT_FIELD(LoginRequest, timestamp),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

// 编码 / 解码
LoginRequest req{"alice", "token", 1700000000};
std::vector<std::uint8_t> bytes;
auto st = go2cpp::reflect::ReflectCodec::Encode(req, bytes);             // kBinary
LoginRequest out;
st = go2cpp::reflect::ReflectCodec::Decode(bytes, out);                  // 完整消息解码
```

文本编码传 `Encoding::kText`：`ReflectCodec::Encode(req, bytes, Encoding::kText)`；帧对接用 `go2cpp/reflect/frame_codec.hpp` 的 `ReflectFrameCodec`。

## 反射注册要求

- `Fields(std::size_t&)` **必需**，且必须返回**静态存储**的 `FieldDescriptor` 数组——`FindField` 与编解码会保存其中的指针，返回局部数组会悬空。
- `kId` / `kName` **可选**：不写时 `TypeIdOf<T>()` 返回 `kUnknownType`，消息仍能按纯结构编解码，但解码端无法按类型路由。动态 id 从 `kFirstDynamicType=16` 起，类型名上限 `kMaxTypeNameBytes=64`。
- 被反射的结构体必须**可默认构造**（`FieldOffset` 用临时探针取成员偏移），网络消息类型通常满足。
- 字段宏 `GO2CPP_REFLECT_FIELD(Class, member)` 展开处要能看到 `Serialize`/`Deserialize`/`WriteJson`/`ReadJson` 模板，因此先 `#include "go2cpp/reflect/reflect.hpp"`（聚合头已按依赖顺序包含）。
- 自定义类型若不想走字段表，可显式特化 `go2cpp::reflect::Serializer<T>`，提供 `Serialize`/`Deserialize`。
- 链接目标 `go2cpp_reflect`；CMake 开关 `GO2CPP_WITH_REFLECT` 默认 ON，OFF 会直接报错（config 依赖 Reflect）。

## 参考

- 测试：`tests/reflect/test_reflect_codec.cpp`、`tests/reflect/test_reflect_crossplatform.cpp`
- 示例：`examples/rpc/rpc_demo.cpp`（4 个 `FieldList` 特化 + 帧收发）
- 基准：`tests/bench/bench_reflect_stage.cpp`（需 protobuf，手工直编，见文件头注释）
