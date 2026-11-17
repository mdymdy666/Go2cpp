# examples/p2p：最小本地闭环（60 秒内可跑通）

`local_handshake.cpp` 是 P2P 模块的**最小用法演示**，不是应用级 p2p 服务示例：

- 同进程两个 `P2PChannel`，`bind_endpoint = 127.0.0.1:0`，只收集 host 候选；
- 用 `LoopbackSignaling::CreatePair()` 交换候选（真实部署换成 IM / WebSocket / RPC，
  接口只有 `Send` / `Recv`）；
- 双线程同时 `Connect()`（打洞必须双方同时发包），然后 `Send` / `Recv` 一次数据；
- **不需要公网 STUN、TURN、root、双进程或额外网络配置**，回环即可。

`tests/p2p` 覆盖的是同一套 API 的完整矩阵（111 个 `test_p2p` 断言 + 模拟 NAT /
跨进程 / 中继续租 / TURN / ICE 热切换等 9 个测试二进制），本示例只保留最短路径，
方便第一次接触模块的人确认「库能链接、双端能连通、数据能收发」。

## 构建与运行（实测 < 1 秒）

在真树根目录执行（`/UserData/CodexWorkSpace/Go2cpp`）：

```bash
# 1) 先构建 p2p 库（任意已有构建目录均可；这里用 t3 独立目录）
cmake -B .build-t3-p2p -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-p2p --target go2cpp_p2p -j

# 2) 直接编译示例（链接同一构建目录下的 libgo2cpp_p2p.so）
g++ -std=c++17 -O2 -I include examples/p2p/local_handshake.cpp \
    -L .build-t3-p2p -lgo2cpp_p2p -pthread -o /tmp/p2p_local_handshake

# 3) 运行（用 LD_LIBRARY_PATH 指向构建目录，避免 rpath 绑死绝对路径）
LD_LIBRARY_PATH=.build-t3-p2p /tmp/p2p_local_handshake
```

预期输出（端口 / SessionId 每次不同）：

```
[OK] A connect: state=connected peer=127.0.0.1:48852 session=11090150968132402196
[OK] B recv 9 字节: hello p2p (session=11090150974830574613, relayed=false)
[OK] stats: sent=1 bytes=9 recv=0 rtt=0.000ms
```

## 边界

- 回环环境**没有 NAT**：`connected` 只证明「候选交换 + 打洞检查 + 数据面」路径可用，
  不能外推到公网 NAT 穿透率（见 `docs/modules/p2p-nat-traversal.md` §6）；
- 需要 srflx / relay / 对称 NAT / 热切换时看 `tests/p2p` 对应测试，那里用
  `MockNat`、`RelayServer`、`StunServer` 在进程内构造这些条件；
- `rtt=0` 是因为示例只发了 1 个数据包、没跑 keepalive；`Stats().rtt_ms` 由 keepalive
  往返填充。
