# RPC 示例

演示 `go2cpp::rpc` 的四个场景（同一进程内 server + client，127.0.0.1）：

1. **unary 调用**：`Client::Call<EchoReply>("Echo.Echo", ...)`，失败抛 `RpcError`；
2. **错误路径**：`TryCall` 调用未注册方法，返回 `NOT_FOUND`（不抛异常）；
3. **异步取消**：`AsyncCall` + `PendingCall::Cancel()`，`Wait` 返回 `CANCELLED`；
4. **服务端流**：`OpenStream("Echo.Watch", ...)` + `ClientStream::Next` 逐条接收，
   流正常结束后 `status.ok()`。

要点：

- 消息类型是普通 struct，用 `go2cpp::reflect::FieldList` 特化注册字段；
- `GO2CPP_RPC_SERVICE(EchoService, Echo, Slow, Watch)` 必须放在**服务类型所在
  的命名空间**（`AddService` 用 ADL 找方法表）；
- 服务端 `Listen("127.0.0.1:0")` 让内核分配端口，`server.port()` 读回，避免端口冲突。

## 运行

```bash
# 先构建 RPC 目标（任意构建目录；示例只链接 rpc/frame/reflect/log/platform/hash）
cmake -B .build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
cmake --build .build --target go2cpp_rpc -j

BUILD_DIR=.build examples/rpc/build_and_run.sh
```

预期输出（端口随机）：

```
server listening on 127.0.0.1:<port>
call: reply = echo: hello
error: code = NOT_FOUND
cancel: code = CANCELLED
stream: seq = 0, text = chunk-0
stream: seq = 1, text = chunk-1
stream: seq = 2, text = chunk-2
stream: end code = OK
```

> 说明：`Slow` 方法睡 200 ms，示例在 20 ms 时 `Cancel`，因此稳定命中取消路径；
> 生产代码通常固定端口并根据 `Status::code` 做重试/降级。
