// minimal_net_addr —— 证明地址层（`go2cpp_net_addr`）可以单独使用：
// 只链接它，不拖 network / fiber / scheduler / log。
//
// 验证「真的可裁剪」：
//   ldd /tmp/mna/minimal_net_addr | grep -c 'libgo2cpp_network\|libgo2cpp_fiber\|libgo2cpp_scheduler\|libgo2cpp_log'   # 必须是 0
//   nm -C /tmp/mna/minimal_net_addr | grep -c 'Scheduler\|BlockingRegion\|LogLine'                                     # 必须是 0
#include <cstdio>
#include <cstdint>
#include <string>

#include "go2cpp/network/address.hpp"
#include "go2cpp/network/byte_array.hpp"
#include "go2cpp/network/endian.hpp"

int main() {
  // 1) 地址解析 + 格式化（IPv4 / IPv6 带 scope）
  auto v4 = go2cpp::net::IPv4Address::Create("192.168.1.10", 8080);
  auto v6 = go2cpp::net::IPv6Address::Create("2001:db8::1%3", 443);
  if (!v4 || !v6) { std::fputs("parse failed\n", stderr); return 1; }
  std::printf("v4=%s v6=%s\n", v4->to_string().c_str(), v6->to_string().c_str());

  // 2) 子网运算（掩码位运算，纯函数）
  const auto net = v4->network_address(24);
  const auto bcast = v4->broadcast_address(24);
  if (!net || !bcast) return 2;
  std::printf("net=%s bcast=%s\n", net->to_string().c_str(), bcast->to_string().c_str());

  // 3) 字节序往返（BE16 写读 + ByteArray 大端 u32）
  std::uint8_t raw[2]{};
  go2cpp::net::WriteBE16(raw, 0x1234);
  const bool be_ok = raw[0] == 0x12 && raw[1] == 0x34 &&
                     go2cpp::net::ReadBE16(raw) == 0x1234;
  go2cpp::net::ByteArray bytes;
  bytes.write_fuint32(0xdeadbeefU);
  bytes.set_position(0);
  const bool ba_ok = bytes.read_fuint32() == 0xdeadbeefU;
  if (!be_ok || !ba_ok) return 3;
  return net->to_string() == "192.168.1.0:8080" && bcast->to_string() == "192.168.1.255:8080" ? 0 : 4;
}
