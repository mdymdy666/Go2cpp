# RPC 示例

演示 `go2cpp::rpc` 的最小端到端：

1. **消息类型**：普通 struct（`EchoRequest`/`EchoReply`），由反射自动序列化；
2. **服务**：`EchoService::Echo(request, reply*)` + `GO2CPP_RPC_SERVICE(EchoService, Echo)`
   声明方法表；
3. **服务端**：`Server::Register("Echo", &service)` + `Listen("127.0.0.1:0")`（随机端口）+
   `port()`；
4. **客户端**：`Client("127.0.0.1:<port>")` + `Call<EchoReply>("Echo.Echo", EchoRequest{...})`。

## 运行

```bash
BUILD_DIR=.build-p204 examples/rpc/build_and_run.sh
```

预期输出：

```
server listening on 127.0.0.1:<port>
reply = echo: hello
```

> 说明：示例用 `127.0.0.1:0` 让内核分配端口，避免端口冲突；生产代码通常固定端口并处理错误。
