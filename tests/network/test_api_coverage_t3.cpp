/**
 * @file test_api_coverage_t3.cpp
 * @brief T3 network public API 补测（独立 main，不并入 go2cpp_tests 聚合）。
 *
 * 覆盖此前 tests/network 未直接调用的 API：
 * - Address: IPv4Address::set_port / broadcast_address / network_address / subnet_mask
 * - ByteArray: 定长/变长/长度前缀字符串/字节序/iovec
 * - http::Request::path_view / query / add_cookie；Response::set_cookie / redirect
 * - http2::DynamicTable::SetMaxSize / Get / FindRelative
 * - http2::Encoder::SetTableSize / FindDynamicIndex / Table
 * - http2::Decoder::SetMaxTableSize / DecodeBlock
 */
#include "go2cpp/network/address.hpp"
#include "go2cpp/network/byte_array.hpp"
#include "go2cpp/network/http.hpp"
#include "go2cpp/network/http2/hpack.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#if defined(__linux__)
#include <sys/uio.h>
#endif

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "[api-t3] FAILED: %s\n", what);
        ++g_failures;
    }
}

void TestAddress() {
    auto ip = go2cpp::net::IPv4Address::Create("192.168.1.10", 8080);
    Check(ip != nullptr, "IPv4Address::Create");
    if (!ip) return;
    Check(ip->port() == 8080, "IPv4Address::port");
    ip->set_port(9090);
    Check(ip->port() == 9090, "IPv4Address::set_port");

    const auto broadcast = ip->broadcast_address(24);
    Check(broadcast != nullptr, "IPv4Address::broadcast_address");
    if (broadcast) {
        Check(broadcast->to_string().find("192.168.1.255") != std::string::npos,
              "broadcast_address value");
    }
    const auto network = ip->network_address(24);
    Check(network != nullptr, "IPv4Address::network_address");
    if (network) {
        Check(network->to_string().find("192.168.1.0") != std::string::npos,
              "network_address value");
    }
    const auto mask = ip->subnet_mask(24);
    Check(mask != nullptr, "IPv4Address::subnet_mask");
    if (mask) {
        Check(mask->to_string().find("255.255.255.0") != std::string::npos,
              "subnet_mask value");
    }
    Check(ip->broadcast_address(33) == nullptr, "prefix_len > 32 returns null");
}

void TestByteArray() {
    go2cpp::net::ByteArray buffer;
    Check(buffer.size() == 0, "ByteArray initial size");
    buffer.write_fuint8(0xAB);
    buffer.write_fint8(-7);
    buffer.write_fuint16(0x1234);
    buffer.write_fint16(-1234);
    buffer.write_fuint32(0xDEADBEEF);
    buffer.write_fint32(-123456);
    buffer.write_fuint64(0x0102030405060708ULL);
    buffer.write_fint64(-987654321LL);
    buffer.write_float(1.5F);
    buffer.write_double(-2.25);
    buffer.write_string_f16("f16");
    buffer.write_string_f32("f32");
    buffer.write_string_vint("vint");
    buffer.write_string_without_length("raw");
    buffer.write_varuint32(300U);
    buffer.write_varuint64(70000ULL);
    buffer.write_varint32(-5);
    buffer.write_varint64(-9000000000LL);

    buffer.set_position(0);
    Check(buffer.read_fuint8() == 0xAB, "read_fuint8");
    Check(buffer.read_fint8() == -7, "read_fint8");
    Check(buffer.read_fuint16() == 0x1234, "read_fuint16");
    Check(buffer.read_fint16() == -1234, "read_fint16");
    Check(buffer.read_fuint32() == 0xDEADBEEFU, "read_fuint32");
    Check(buffer.read_fint32() == -123456, "read_fint32");
    Check(buffer.read_fuint64() == 0x0102030405060708ULL, "read_fuint64");
    Check(buffer.read_fint64() == -987654321LL, "read_fint64");
    Check(buffer.read_float() == 1.5F, "read_float");
    Check(buffer.read_double() == -2.25, "read_double");
    Check(buffer.read_string_f16() == "f16", "read_string_f16");
    Check(buffer.read_string_f32() == "f32", "read_string_f32");
    Check(buffer.read_string_vint() == "vint", "read_string_vint");
    Check(buffer.read_string_without_length(3) == "raw", "read_string_without_length");
    Check(buffer.read_varuint32() == 300U, "read_varuint32");
    Check(buffer.read_varuint64() == 70000ULL, "read_varuint64");
    Check(buffer.read_varint32() == -5, "read_varint32");
    Check(buffer.read_varint64() == -9000000000LL, "read_varint64");
    Check(buffer.readable_size() == 0, "readable_size after full read");
    Check(buffer.order() == go2cpp::net::ByteOrder::Little, "default byte order");

    buffer.clear();
    buffer.set_little_endian(false);
    Check(!buffer.little_endian(), "set_little_endian(false)");
    buffer.write_fuint16(0x0102);
    buffer.set_position(0);
    Check(buffer.read_fuint16() == 0x0102, "big endian round trip");

    buffer.clear();
    buffer.write_string_f16("hex");
    Check(!buffer.to_hex_string().empty(), "to_hex_string");

#if defined(__linux__)
    buffer.clear();
    buffer.write("abcd", 4);
    buffer.set_position(0);
    std::vector<iovec> read_buffers(4);
    Check(buffer.get_read_buffers(read_buffers, 4) >= 1, "get_read_buffers");
    std::vector<iovec> write_buffers(4);
    Check(buffer.get_write_buffers(write_buffers, 16, 4) >= 1, "get_write_buffers");
#endif
}

void TestHttpConvenience() {
    go2cpp::http::Request request;
    request.target = "/a/b?x=1";
    Check(request.path_view() == "/a/b", "Request::path_view");
    Check(request.query() == "x=1", "Request::query");
    request.add_cookie("a", "1");
    request.add_cookie("b", "2");
    Check(request.header.get("Cookie") == "a=1; b=2", "Request::add_cookie");

    go2cpp::http::Response response;
    response.set_cookie("sid", "abc", "Path=/");
    Check(response.header.get("Set-Cookie") == "sid=abc; Path=/", "Response::set_cookie");
    response.redirect("/next");
    Check(response.status == go2cpp::http::Status::Found, "Response::redirect status");
    Check(response.header.get("Location") == "/next", "Response::redirect location");
    Check(response.to_string().find("Location: /next") != std::string::npos,
          "Response::to_string carries Location");
}

void TestHpack() {
    using namespace go2cpp::net::http2;
    DynamicTable table(128);
    Check(table.Add("x-a", "1"), "DynamicTable::Add");
    Check(table.Add("x-b", "2"), "DynamicTable::Add second");
    Check(table.FindRelative("x-b", "2") == 1, "DynamicTable::FindRelative newest");
    Check(table.FindRelative("x-miss", "0") == 0, "DynamicTable::FindRelative miss");
    Check(table.Get(1) != nullptr && table.Get(1)->name == "x-b", "DynamicTable::Get");
    Check(table.Get(0) == nullptr, "DynamicTable::Get(0) null");
    table.SetMaxSize(0);
    Check(table.Count() == 0 && table.Size() == 0, "DynamicTable::SetMaxSize evicts");

    Encoder encoder(4096);
    std::vector<HeaderField> fields{{":method", "GET"}, {":path", "/"}};
    std::vector<std::uint8_t> encoded;
    Check(encoder.EncodeBlock(fields, &encoded) == HpackStatus::kOk, "Encoder::EncodeBlock");
    Check(!encoded.empty(), "Encoder output non-empty");
    encoder.SetTableSize(1024);
    Check(encoder.Table().MaxSize() <= 1024, "Encoder::SetTableSize shrinks");
    (void)encoder.FindDynamicIndex(":method", "GET");

    Decoder decoder;
    decoder.SetMaxTableSize(2048);
    Check(decoder.Table().MaxSize() == 2048, "Decoder::SetMaxTableSize");
    const std::vector<std::uint8_t> block{0x82};
    std::vector<HeaderField> decoded;
    Check(decoder.DecodeBlock(block.data(), block.size(), &decoded) == HpackStatus::kOk,
          "Decoder::DecodeBlock static index");
    Check(decoded.size() == 1 && decoded[0].name == ":method" && decoded[0].value == "GET",
          "DecodeBlock value");
}

}  // namespace

int main() {
    TestAddress();
    TestByteArray();
    TestHttpConvenience();
    TestHpack();
    if (g_failures != 0) {
        std::fprintf(stderr, "[api-t3] %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("[api-t3] all checks passed\n");
    return 0;
}
