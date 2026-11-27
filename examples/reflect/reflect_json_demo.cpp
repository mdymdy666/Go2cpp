/**
 * @file examples/reflect/reflect_json_demo.cpp
 * @brief reflect 模块最小可运行示例：字段反射枚举 + JSON 文本编解码往返。
 *
 * 运行输出：
 *   1. 字段表（名字/TypeId/字节大小）；
 *   2. `ReflectCodec::Encode(..., Encoding::kText)` 生成的 JSON-like 消息；
 *   3. 解码后的字段值；退出码 0 表示编码/解码均为 `kOk`。
 */
#include "go2cpp/reflect/reflect.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

/// 示例业务结构体：普通聚合，无需基类或宏标注。
struct ServiceConfig {
    std::string name;
    std::int32_t port{0};
    bool tls{false};
};

namespace go2cpp::reflect {

/// 声明反射字段表（类型 id 取示例保留段，避开内置类型）。
template <>
struct FieldList<ServiceConfig> {
    static constexpr TypeId kId = 61001;
    static constexpr const char *kName = "ServiceConfig";
    static const FieldDescriptor *Fields(std::size_t &count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(ServiceConfig, name),
            GO2CPP_REFLECT_FIELD(ServiceConfig, port),
            GO2CPP_REFLECT_FIELD(ServiceConfig, tls),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

}  // namespace go2cpp::reflect

int main() {
    using go2cpp::reflect::CodecStatus;
    using go2cpp::reflect::Encoding;
    using go2cpp::reflect::ReflectCodec;
    using go2cpp::reflect::FieldList;

    std::size_t field_count = 0;
    const auto *fields = FieldList<ServiceConfig>::Fields(field_count);
    std::printf("fields=%zu:", field_count);
    for (std::size_t i = 0; i < field_count; ++i) {
        std::printf(" %s(type=%u,size=%zu)", fields[i].name, fields[i].type_id,
                    fields[i].size);
    }
    std::printf("\n");

    ServiceConfig config{"gateway", 8080, true};
    std::vector<std::uint8_t> text;
    CodecStatus status = ReflectCodec::Encode(config, text, Encoding::kText);
    if (status != CodecStatus::kOk) {
        std::printf("encode failed: status=%d\n", static_cast<int>(status));
        return 1;
    }
    std::printf("json: %s\n", std::string(text.begin(), text.end()).c_str());

    ServiceConfig restored;
    status = ReflectCodec::Decode(text, restored);
    if (status != CodecStatus::kOk) {
        std::printf("decode failed: status=%d\n", static_cast<int>(status));
        return 1;
    }
    std::printf("decoded: name=%s port=%d tls=%d\n", restored.name.c_str(),
                restored.port, restored.tls ? 1 : 0);
    return 0;
}
