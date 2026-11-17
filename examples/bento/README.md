# examples/bento：最小可跑入口索引

bento 默认 **OFF**，本目录不提供独立可执行 demo（理由见文末），而是把「第一次接触
bento 该跑哪条路径」收敛成 3 条最短路径 + 对应可执行测试。

## 构建（一次）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-t3-bento -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_TLS=OFF
cmake --build .build-t3-bento -j12
# 58 个 bento 测试；单跑 omni：
ctest --test-dir .build-t3-bento -R 'bento_omni_server' --output-on-failure
```

## 路径 1：默认 HTTP（最短，零额外配置）

`OmniNetConfig` 的默认值就是 `kTcp + kHttp + kBlocking + kGmp + 127.0.0.1:0`
（`include/go2cpp/bento/net/omni_server.hpp:218-226`）：

```cpp
#include "go2cpp/bento/net/omni_server.hpp"
using namespace go2cpp::bento::omni;

OmniNetConfig cfg;                 // 默认 TCP + HTTP，端口 0 = 内核分配
cfg.bind = {"127.0.0.1", 0};
auto server = NetServer::Create(cfg);
server->AsHttpServer()->OnRequest([](const go2cpp::http::Request&) {
    go2cpp::http::Response r;
    r.body = "hello";
    return r;
});
server->Start();
// curl -s localhost:$(Port()) —— 用 server->Port() 取实际端口
server->Stop();                    // 终态；同一实例不能再次 Start
```

对应测试：`tests/bento/test_omni_server_m1.cpp`（13 用例 / 273 断言）；文档：
`docs/modules/bento-servers.md` §8。

## 路径 2：UDP Link 双端（可靠 + 不可靠同端口）

- 监听端：`LinkServer::Listen("0.0.0.0", 9000)` + `Start()`（或 `start_receiver_thread=false` 自己 `RunOnce`）；
- 对端：`LinkConfig.remote/peer_port` 指向监听端，`Open()` 后握手；
- 发送：`Send(peer, channel, data, bytes, LinkReliability::kReliable|kUnreliable)`；
- **加密默认开**：`LinkConfig::require_encryption = true`（`link.hpp:118`），必须配 32B PSK；
  Omni 的 UDP 路径则相反——`link_psk` 为空即明文（`omni_server.cpp:225`）。

对应测试：`tests/bento/test_link_loopback.cpp`、`test_link_server.cpp`、`test_omni_server_m1.cpp`
（`TestUdpRealLoopback`、`TestUdpPskEncryption`）。

## 路径 3：Relay 字节转发

`relay::Relay` 在两条 `ITransport` 之间做双向搬运（64 KiB 有界缓冲、半关闭、慢客户端超时），
`RelayOptions` 有 8 个可调字段（`include/go2cpp/bento/net/relay.hpp:124-151`）。
对应测试：`tests/bento/test_relay.cpp`；文档：`docs/modules/bento-transport.md` §3.6。

## 安全（默认策略）

- `Link`/`PeerHub` **默认要求加密**：没有 32B PSK 时 `Open`/`Connect` 返回
  `SecurityError::kEncryptionRequired`；旧端（无 X25519 公钥）默认拒绝。
- 迁移/回退步骤见 `docs/modules/bento-security.md` §3.6；0-RTT 票据 60 s、重放窗口 30 s。

## 为什么没有 `examples/bento/hello_omni.cpp`

- 独立 CMake 需要 `add_subdirectory` 主工程并链接 `go2cpp_bento_omni`，等价于把
  network/bento 全套重编一遍；
- `tests/bento` 已提供 58 个可直接运行、带断言的入口（比 demo 更能验证行为）；
- 若要加可执行 demo：在本目录建 `CMakeLists.txt`（`add_subdirectory(${GO2CPP_SOURCE_DIR} ...)`
  + `target_link_libraries(hello_omni PRIVATE go2cpp_bento_omni)`），源码可直接用上面路径 1
  的片段，构建命令与 `examples/network/CMakeLists.txt` 相同。
