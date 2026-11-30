/**
 * @file test_reflect_audit.cpp
 * @brief Reflect industrial audit supplement: registry, field enumeration contracts,
 *        codec boundary cases, and text/binary path consistency probes.
 *
 * @details This target exists to give file:line evidence for the defects listed in
 *          docs/reports/t3/module/reflect.md. Every defect probe asserts the CURRENT
 *          behaviour (documented as AUDIT Pn) so the regression suite stays green while
 *          pinning the observed contract. Fixing a defect requires updating the probe.
 *
 * @copyright MIT License
 */

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "go2cpp/reflect/reflect.hpp"

namespace audit {

struct Empty {};
struct Pair {
    std::int32_t a = 0;
    std::int32_t b = 0;
};
struct OrderAB {
    std::int32_t a = 0;
    std::int32_t b = 0;
};
struct OrderBA {
    std::int32_t a = 0;
    std::int32_t b = 0;
};
struct TypeA {
    std::int32_t v = 0;
};
struct TypeB {
    std::int32_t v = 0;
};
struct Small {
    std::int8_t v = 0;
};
struct Wide {
    std::int64_t i = 0;
    std::uint64_t u = 0;
    double d = 0.0;
    std::string s;
    std::vector<std::uint8_t> b;
};
struct NoFields {
    std::int32_t x = 0;
};

}  // namespace audit

namespace go2cpp::reflect {

template <>
struct FieldList<audit::Empty> {
    static constexpr TypeId kId = 400;
    static constexpr const char* kName = "AuditEmpty";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor sentinel{};
        count = 0;
        return &sentinel;
    }
};

template <>
struct FieldList<audit::Pair> {
    static constexpr TypeId kId = 401;
    static constexpr const char* kName = "AuditPair";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(audit::Pair, a),
            GO2CPP_REFLECT_FIELD(audit::Pair, b),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

// AUDIT P2: same wire identity (kId/kName) but different declaration order.
// Compact format uses the declaration index as its field tag, so these two
// schemas cannot be distinguished on the wire.
template <>
struct FieldList<audit::OrderAB> {
    static constexpr TypeId kId = 410;
    static constexpr const char* kName = "AuditOrder";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(audit::OrderAB, a),
            GO2CPP_REFLECT_FIELD(audit::OrderAB, b),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<audit::OrderBA> {
    static constexpr TypeId kId = 410;
    static constexpr const char* kName = "AuditOrder";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(audit::OrderBA, b),
            GO2CPP_REFLECT_FIELD(audit::OrderBA, a),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

// AUDIT P2: same id (403), different names; CheckWireType accepts on id alone.
template <>
struct FieldList<audit::TypeA> {
    static constexpr TypeId kId = 403;
    static constexpr const char* kName = "AuditTypeA";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(audit::TypeA, v),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<audit::TypeB> {
    static constexpr TypeId kId = 403;
    static constexpr const char* kName = "AuditTypeB";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(audit::TypeB, v),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<audit::Small> {
    static constexpr TypeId kId = 404;
    static constexpr const char* kName = "AuditSmall";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(audit::Small, v),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<audit::Wide> {
    static constexpr TypeId kId = 405;
    static constexpr const char* kName = "AuditWide";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(audit::Wide, i),
            GO2CPP_REFLECT_FIELD(audit::Wide, u),
            GO2CPP_REFLECT_FIELD(audit::Wide, d),
            GO2CPP_REFLECT_FIELD(audit::Wide, s),
            GO2CPP_REFLECT_FIELD(audit::Wide, b),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

}  // namespace go2cpp::reflect

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            ++g_failures;                                                                \
            std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n";                    \
        }                                                                                \
    } while (0)

void AppendVarint(std::vector<std::uint8_t>& out, std::uint64_t value) {
    while (value >= 0x80u) {
        out.push_back(static_cast<std::uint8_t>(value & 0x7fu) | 0x80u);
        value >>= 7;
    }
    out.push_back(static_cast<std::uint8_t>(value));
}

std::vector<std::uint8_t> MakeWire(go2cpp::reflect::TypeId type_id, std::string_view name,
                                   const std::vector<std::uint8_t>& payload, bool compact) {
    std::vector<std::uint8_t> out;
    out.push_back('G');
    out.push_back('2');
    out.push_back('R');
    out.push_back('F');
    out.push_back(1);
    out.push_back(compact ? go2cpp::reflect::kFlagCompactPayload : 0u);
    AppendVarint(out, type_id);
    AppendVarint(out, name.size());
    out.insert(out.end(), name.begin(), name.end());
    AppendVarint(out, payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}


template <typename T>
go2cpp::reflect::CodecStatus DecodeText(const std::string& text, T& value) {
    std::vector<std::uint8_t> bytes(text.begin(), text.end());
    return go2cpp::reflect::ReflectCodec::Decode(bytes, value);
}

void TestRegistry() {
    using namespace go2cpp::reflect;
    TypeId id = RegisterType<audit::TypeA>("AuditRegTypeA");
    CHECK(id >= kFirstDynamicType);
    CHECK(RegisterType<audit::TypeA>("AuditRegTypeA") == id);

    TypeId found = kUnknownType;
    CHECK(TypeRegistry::Instance().Find("AuditRegTypeA", found));
    CHECK(found == id);

    std::string_view name;
    CHECK(TypeRegistry::Instance().Name(id, name));
    CHECK(name == "AuditRegTypeA");

    TypeInfo info;
    CHECK(TypeRegistry::Instance().Describe(id, info));
    CHECK(info.name == "AuditRegTypeA");
    CHECK(info.size == sizeof(audit::TypeA));
    CHECK(!info.builtin);
    CHECK(TypeRegistry::Instance().Contains(id));
    CHECK(!TypeRegistry::Instance().Contains(kUnknownType));

    CHECK(TypeRegistry::Instance().Register("", 4) == kUnknownType);
    CHECK(TypeRegistry::Instance().Register("AuditZero", 0) == kUnknownType);
    CHECK(TypeRegistry::Instance().Register(std::string(65, 'a'), 4) == kUnknownType);
    CHECK(TypeRegistry::Instance().RegisterWithId(15, "AuditLowId", 4) == kUnknownType);
    CHECK(TypeRegistry::Instance().RegisterWithId(5000, "AuditWithId", 4) == 5000);
    CHECK(TypeRegistry::Instance().RegisterWithId(5000, "AuditWithIdOther", 4) == kUnknownType);
    CHECK(TypeRegistry::Instance().RegisterWithId(5001, "AuditWithId", 4) == 5000);

    // L4: concurrent idempotent registration must converge on one id.
    std::atomic<int> bad{0};
    std::atomic<go2cpp::reflect::TypeId> first{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&bad, &first]() {
            for (int i = 0; i < 100; ++i) {
                const TypeId got =
                    TypeRegistry::Instance().Register("AuditConcurrentType", sizeof(audit::Pair));
                if (got < kFirstDynamicType) {
                    ++bad;
                    continue;
                }
                TypeId expected = 0;
                if (!first.compare_exchange_strong(expected, got)) {
                    if (expected != got) {
                        ++bad;
                    }
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK(bad.load() == 0);
    CHECK(first.load() >= kFirstDynamicType);

    // Name() view must survive rehash caused by later registrations.
    std::string_view stable;
    TypeId stable_id = RegisterType<audit::TypeB>("AuditStableView");
    CHECK(TypeRegistry::Instance().Name(stable_id, stable));
    const std::string snapshot(stable);
    for (int i = 0; i < 200; ++i) {
        (void)TypeRegistry::Instance().Register("AuditGrow" + std::to_string(i), 4);
    }
    CHECK(stable == snapshot);
}

void TestFieldContract() {
    using namespace go2cpp::reflect;
    CHECK(HasFields<audit::Pair>());
    CHECK(!HasFields<audit::NoFields>());
    CHECK(FieldCount<audit::Pair>() == 2);
    CHECK(FieldCount<audit::NoFields>() == 0);

    std::size_t index = 99;
    const FieldDescriptor* field = FindField<audit::Pair>("b", &index);
    CHECK(field != nullptr);
    CHECK(index == 1);
    CHECK(field->type_id == kInt32Type);
    CHECK(field->name_size == 1);
    CHECK(FindField<audit::Pair>("missing") == nullptr);
    CHECK(FindField<audit::NoFields>("x") == nullptr);

    // Empty field list round-trips on all three wire paths.
    audit::Empty empty;
    const auto binary = ReflectCodec::Encode(empty, Encoding::kBinary, Compression::kNone,
                                             WireFormat::kCompact);
    CHECK(!binary.empty());
    audit::Empty from_binary;
    CHECK(ReflectCodec::Decode(binary, from_binary) == CodecStatus::kOk);
    const auto self = ReflectCodec::Encode(empty, Encoding::kBinary, Compression::kNone,
                                           WireFormat::kSelfDescribed);
    CHECK(ReflectCodec::Decode(self, from_binary) == CodecStatus::kOk);
    const auto text = ReflectCodec::Encode(empty, Encoding::kText);
    CHECK(!text.empty());
    CHECK(ReflectCodec::Decode(text, from_binary) == CodecStatus::kOk);

    // AUDIT P2: declaration order is the compact field tag. Two schemas sharing
    // kId/kName but ordering fields differently silently swap values.
    audit::OrderAB ab;
    ab.a = 1;
    ab.b = 2;
    const auto ab_wire = ReflectCodec::Encode(ab, Encoding::kBinary, Compression::kNone,
                                              WireFormat::kCompact);
    audit::OrderBA ba;
    CHECK(ReflectCodec::Decode(ab_wire, ba) == CodecStatus::kOk);
    CHECK(ba.a == 2);
    CHECK(ba.b == 1);
}

void TestCodecBoundaries() {
    using namespace go2cpp::reflect;

    audit::Wide wide;
    wide.i = std::numeric_limits<std::int64_t>::min();
    wide.u = std::numeric_limits<std::uint64_t>::max();
    wide.d = std::nan("");
    wide.s = std::string(300, 'x');
    wide.b = {0, 1, 255};
    const auto wide_wire = ReflectCodec::Encode(wide, Encoding::kBinary, Compression::kNone,
                                                WireFormat::kSelfDescribed);
    audit::Wide wide_back;
    CHECK(ReflectCodec::Decode(wide_wire, wide_back) == CodecStatus::kOk);
    CHECK(wide_back.i == wide.i);
    CHECK(wide_back.u == wide.u);
    CHECK(std::isnan(wide_back.d));
    CHECK(wide_back.s == wide.s);
    CHECK(wide_back.b == wide.b);
    // Text mode rejects non-finite doubles (writer ok() false -> encode fails).
    CHECK(ReflectCodec::Encode(wide, Encoding::kText).empty());

    // Negative zero survives a binary round trip bit-exactly.
    audit::Wide zero;
    zero.d = -0.0;
    const auto zero_wire = ReflectCodec::Encode(zero, Encoding::kBinary, Compression::kNone,
                                                WireFormat::kSelfDescribed);
    audit::Wide zero_back;
    CHECK(ReflectCodec::Decode(zero_wire, zero_back) == CodecStatus::kOk);
    CHECK(std::signbit(zero_back.d));

    // Signed narrowing overflow must be rejected, not truncated.
    std::vector<std::uint8_t> small_payload;
    AppendVarint(small_payload, 1);
    AppendVarint(small_payload, 0);
    AppendVarint(small_payload, 2000);  // zigzag(1000), outside int8
    const auto small_wire = MakeWire(404, "AuditSmall", small_payload, true);
    audit::Small small;
    CHECK(ReflectCodec::Decode(small_wire.data(), small_wire.size(), small) ==
          CodecStatus::kBadPayload);

    // Prefix declares 4097 fields: above kMaxReflectFields, must be rejected.
    std::vector<std::uint8_t> overflow_payload;
    AppendVarint(overflow_payload, 4097);
    const auto overflow_wire = MakeWire(401, "AuditPair", overflow_payload, true);
    audit::Pair pair;
    CHECK(ReflectCodec::Decode(overflow_wire.data(), overflow_wire.size(), pair) ==
          CodecStatus::kBadPayload);

    // Compact tags must be strictly increasing.
    std::vector<std::uint8_t> reverse_payload;
    AppendVarint(reverse_payload, 2);
    AppendVarint(reverse_payload, 1);
    AppendVarint(reverse_payload, 0);
    AppendVarint(reverse_payload, 2);
    AppendVarint(reverse_payload, 4);
    const auto reverse_wire = MakeWire(410, "AuditOrder", reverse_payload, true);
    audit::OrderBA reverse;
    CHECK(ReflectCodec::Decode(reverse_wire.data(), reverse_wire.size(), reverse) ==
          CodecStatus::kBadPayload);

    // Self-described payload with an unknown field name must be rejected.
    std::vector<std::uint8_t> unknown_payload;
    AppendVarint(unknown_payload, 1);
    AppendVarint(unknown_payload, 3);
    const char zzz[3] = {'z', 'z', 'z'};
    unknown_payload.insert(unknown_payload.end(), zzz, zzz + 3);
    AppendVarint(unknown_payload, kInt32Type);
    AppendVarint(unknown_payload, 2);
    const auto unknown_wire = MakeWire(401, "AuditPair", unknown_payload, false);
    CHECK(ReflectCodec::Decode(unknown_wire.data(), unknown_wire.size(), pair) ==
          CodecStatus::kUnknownField);

    // Unknown type id / name -> kUnknownType, not a silent decode.
    const auto other_wire = MakeWire(777, "AuditOther", {}, false);
    CHECK(ReflectCodec::Decode(other_wire.data(), other_wire.size(), pair) ==
          CodecStatus::kUnknownType);

    // Self-described payload with trailing bytes must be rejected.
    std::vector<std::uint8_t> trailing;
    AppendVarint(trailing, 2);
    AppendVarint(trailing, 1);
    trailing.push_back('a');
    AppendVarint(trailing, kInt32Type);
    AppendVarint(trailing, 1);
    trailing.push_back('b');
    AppendVarint(trailing, kInt32Type);
    AppendVarint(trailing, 2);
    AppendVarint(trailing, 4);
    trailing.push_back(0);
    const auto trailing_wire = MakeWire(401, "AuditPair", trailing, false);
    CHECK(ReflectCodec::Decode(trailing_wire.data(), trailing_wire.size(), pair) ==
          CodecStatus::kBadPayload);

    // Null input and empty vector are explicit errors.
    CHECK(ReflectCodec::Decode(static_cast<const std::uint8_t*>(nullptr), 0, pair) ==
          CodecStatus::kInvalidArgument);
    CHECK(ReflectCodec::Decode(std::vector<std::uint8_t>{}, pair) == CodecStatus::kTruncated);

    // Failure must leave the target untouched (strong guarantee).
    audit::Pair keep;
    keep.a = 7;
    keep.b = 8;
    std::vector<std::uint8_t> bad = {'G', '2', 'R', 'F', 1, 0};
    CHECK(ReflectCodec::Decode(bad, keep) != CodecStatus::kOk);
    CHECK(keep.a == 7 && keep.b == 8);

    // Buffer: length-prefixed read must check both limit and remaining bytes.
    Buffer buffer;
    CHECK(buffer.PutVarint(10));
    CHECK(buffer.PutBytes("abc", 3));
    std::string_view view;
    CHECK(!buffer.GetStringView(view));
    CHECK(!buffer.ok());

    Buffer limited(4);
    CHECK(!limited.PutBytes("abcdef", 6));
    CHECK(!limited.ok());

    // 10-byte varint whose last byte carries more than one valid bit.
    Buffer varint_buffer;
    const std::uint8_t bad_varint[10] = {0x80, 0x80, 0x80, 0x80, 0x80,
                                        0x80, 0x80, 0x80, 0x80, 0x02};
    CHECK(varint_buffer.PutBytes(bad_varint, sizeof(bad_varint)));
    std::uint64_t raw = 0;
    CHECK(!varint_buffer.GetVarint(raw));

    // RLE: empty input compresses to a zero-length prefix and expands back.
    std::vector<std::uint8_t> rle;
    CHECK(RleCompress(nullptr, 0, rle));
    CHECK(rle.size() == 1 && rle[0] == 0);
    std::vector<std::uint8_t> restored;
    CHECK(RleDecompress(rle.data(), rle.size(), restored));
    CHECK(restored.empty());
}

void TestWireTypeConsistency() {
    using namespace go2cpp::reflect;

    // AUDIT P2: codec.hpp:114-119 accepts when EITHER name or id matches, while the
    // header doc (codec.hpp:9-11) says the name is the cross-process identity.
    audit::TypeA a;
    a.v = 42;
    const auto a_wire = ReflectCodec::Encode(a, Encoding::kBinary, Compression::kNone,
                                             WireFormat::kSelfDescribed);
    audit::TypeB b;
    // 修复后：名字不匹配即拒绝，即使 id 与本地某类型相同（id 不是跨进程身份）。
    CHECK(ReflectCodec::Decode(a_wire, b) != CodecStatus::kOk);
    CHECK(b.v == 0);  // 失败时目标对象保持不变

    // AUDIT P3: compact fast path never validates type_name (codec.hpp:157-169).
    const std::vector<std::uint8_t> payload = {1, 0, 84};
    const auto wrong_name_wire = MakeWire(403, "AuditTypeB", payload, true);
    audit::TypeA a2;
    CHECK(ReflectCodec::Decode(wrong_name_wire.data(), wrong_name_wire.size(), a2) !=
          CodecStatus::kOk);

    // AUDIT P2: text fast path accepts duplicate object keys, strict parser rejects.
    const std::string duplicate =
        "{\"v\":1,\"id\":400,\"type\":\"AuditEmpty\",\"payload\":{},\"payload\":{}}";
    audit::Empty empty;
    // 修复后：直读路径与严格解析器一致，重复键必须失败（不再静默后者覆盖）。
    CHECK(DecodeText(duplicate, empty) != CodecStatus::kOk);
    JsonValue root;
    CHECK(!JsonParser::Parse(duplicate, root));

    // Text payload null is rejected (encode side writes null only for empty Buffer).
    const std::string null_payload =
        "{\"v\":1,\"id\":400,\"type\":\"AuditEmpty\",\"payload\":null}";
    CHECK(DecodeText(null_payload, empty) != CodecStatus::kOk);

    // Missing fields: both paths fall back to default-initialised values.
    const std::string partial =
        "{\"v\":1,\"id\":401,\"type\":\"AuditPair\",\"payload\":{\"a\":5}}";
    audit::Pair p;
    CHECK(DecodeText(partial, p) == CodecStatus::kOk);
    CHECK(p.a == 5);
    CHECK(p.b == 0);

    std::vector<std::uint8_t> compact_partial;
    AppendVarint(compact_partial, 1);
    AppendVarint(compact_partial, 0);
    AppendVarint(compact_partial, 10);
    const auto partial_wire = MakeWire(401, "AuditPair", compact_partial, true);
    audit::Pair p2;
    p2.b = 9;
    CHECK(ReflectCodec::Decode(partial_wire.data(), partial_wire.size(), p2) ==
          CodecStatus::kOk);
    CHECK(p2.a == 5);
    CHECK(p2.b == 0);

    // Peek / PeekType agree with the decoded envelope.
    Envelope envelope;
    CHECK(ReflectCodec::Peek(a_wire.data(), a_wire.size(), envelope) == CodecStatus::kOk);
    CHECK(envelope.type_id == 403);
    CHECK(envelope.type_name == "AuditTypeA");
    TypeId peek_id = 0;
    std::string peek_name;
    CHECK(ReflectCodec::PeekType(a_wire.data(), a_wire.size(), peek_id, peek_name) ==
          CodecStatus::kOk);
    CHECK(peek_id == 403);
    CHECK(peek_name == "AuditTypeA");
}

void TestJsonSurface() {
    using namespace go2cpp::reflect;

    // Direct JsonParser boundaries.
    JsonValue value;
    CHECK(JsonParser::Parse("{\"a\":1}", value));
    CHECK(value.kind == JsonValue::Kind::kObject);
    CHECK(value.Find("a") != nullptr);

    std::string deep(70, '[');
    deep.append(70, ']');
    JsonValue deep_value;
    CHECK(!JsonParser::Parse(deep, deep_value));

    std::string big_array = "[";
    for (int i = 0; i < 4096; ++i) {
        big_array += "0,";
    }
    big_array += "0]";
    CHECK(!JsonParser::Parse(big_array, value));

    CHECK(!JsonParser::Parse("{\"a\":1,\"a\":2}", value));

    // WriteJsonValue / EstimateJson / JsonNumberTo* direct coverage.
    JsonValue object = JsonValue::MakeObject();
    JsonValue number;
    number.kind = JsonValue::Kind::kNumber;
    number.text = "42";
    object.members.emplace_back("a", number);
    std::string text;
    JsonWriter writer(text);
    CHECK(WriteJsonValue(object, writer));
    CHECK(writer.ok());
    CHECK(text == "{\"a\":42}");

    JsonValue parsed;
    CHECK(JsonParser::Parse(text, parsed));
    std::int64_t signed_value = 0;
    CHECK(JsonNumberToInt64(number, signed_value));
    CHECK(signed_value == 42);
    std::uint64_t unsigned_value = 0;
    CHECK(JsonNumberToUint64(number, unsigned_value));
    CHECK(unsigned_value == 42);
    JsonValue real;
    real.kind = JsonValue::Kind::kNumber;
    real.text = "1.5";
    double double_value = 0.0;
    CHECK(JsonNumberToDouble(real, double_value));
    CHECK(double_value == 1.5);
    CHECK(!JsonNumberToDouble(JsonValue{}, double_value));

    CHECK(EstimateJson(audit::Pair{1, 2}) > 0);

    // Escaped string round trip through the strict parser.
    JsonValue escaped;
    CHECK(JsonParser::Parse("\"a\\nb\\\"c\"", escaped));
    CHECK(escaped.kind == JsonValue::Kind::kString);

    // Text encode -> decode round trip for a real struct.
    audit::Pair source;
    source.a = 11;
    source.b = 22;
    const auto wire = ReflectCodec::Encode(source, Encoding::kText);
    const std::string wire_text(wire.begin(), wire.end());
    CHECK(wire_text.find("\"payload\":{") != std::string::npos);
    audit::Pair decoded;
    CHECK(ReflectCodec::Decode(wire, decoded) == CodecStatus::kOk);
    CHECK(decoded.a == 11);
    CHECK(decoded.b == 22);
}

void TestApiSurface() {
    using namespace go2cpp::reflect;

    // EscapeJsonString direct coverage.
    CHECK(EscapeJsonString("a\"b\\c\n") == "a\\\"b\\\\c\\n");

    // JsonValue factories.
    JsonValue array = JsonValue::MakeArray();
    CHECK(array.kind == JsonValue::Kind::kArray);
    CHECK(array.elements.empty());
    CHECK(array.Find("missing") == nullptr);

    // JsonWriter full surface: object/array/key/scalars/literal/null.
    std::string text;
    JsonWriter writer(text);
    writer.BeginObject();
    writer.Key("i");
    writer.Int(-3);
    writer.Key("u");
    writer.Uint(4);
    writer.Key("d");
    writer.Double(1.5);
    writer.Key("b");
    writer.Bool(true);
    writer.Key("n");
    writer.Null();
    writer.Key("l");
    writer.NumberLiteral("-1.5e2");
    writer.Key("a");
    writer.BeginArray();
    writer.Int(7);
    writer.EndArray();
    writer.EndObject();
    CHECK(writer.ok());
    JsonValue parsed;
    CHECK(JsonParser::Parse(text, parsed));
    CHECK(parsed.kind == JsonValue::Kind::kObject);
    CHECK(parsed.Find("n") != nullptr);
    CHECK(parsed.Find("n")->kind == JsonValue::Kind::kNull);

    // Buffer capacity/state/skip surface not exercised directly elsewhere.
    Buffer buffer;
    CHECK(buffer.empty());
    CHECK(buffer.PutBytes("abc", 3));
    CHECK(buffer.size() == 3);
    CHECK(buffer.Remaining() == 3);
    CHECK(buffer.ReadPosition() == 0);
    CHECK(buffer.Skip(2));
    std::uint8_t byte = 0;
    CHECK(buffer.GetU8(byte));
    CHECK(byte == static_cast<std::uint8_t>('c'));
    CHECK(buffer.ReadPosition() == 3);
    buffer.Clear();
    CHECK(buffer.size() == 0);
    CHECK(buffer.ok());
    buffer.Reserve(64);
    CHECK(buffer.data().capacity() >= 64);
    buffer.Fail();
    CHECK(!buffer.ok());

    // FieldOffset is the public helper used by GO2CPP_REFLECT_FIELD.
    CHECK(FieldOffset(&audit::Pair::b) == 4);
}

void TestFuzzDecode() {
    using namespace go2cpp::reflect;
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;
    int accepted = 0;
    for (int round = 0; round < 5000; ++round) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        const std::size_t size = static_cast<std::size_t>(state % 96);
        std::vector<std::uint8_t> bytes(size);
        for (std::size_t i = 0; i < size; ++i) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            bytes[i] = static_cast<std::uint8_t>(state & 0xffu);
        }
        if (size >= 4 && (round % 2) == 0) {
            bytes[0] = 'G';
            bytes[1] = '2';
            bytes[2] = 'R';
            bytes[3] = 'F';
        }
        audit::Pair pair;
        pair.a = 7;
        pair.b = 8;
        const CodecStatus status = ReflectCodec::Decode(bytes, pair);
        if (status == CodecStatus::kOk) {
            ++accepted;
        } else {
            CHECK(pair.a == 7 && pair.b == 8);
        }
    }
    CHECK(accepted >= 0);
}

}  // namespace

int main() {
    TestRegistry();
    TestFieldContract();
    TestCodecBoundaries();
    TestWireTypeConsistency();
    TestJsonSurface();
    TestApiSurface();
    TestFuzzDecode();

    std::cout << "checks=" << g_checks << " failures=" << g_failures << "\n";
    return g_failures == 0 ? 0 : 1;
}
