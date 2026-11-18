# frame 模块三阶段审查报告

> 审查对象：`go2cpp::frame`（`include/go2cpp/frame`、`src/frame`、`tests/frame`、`examples/frame`）。
> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `f1a677b`。
> 方法：源码通读 + 直编基准（`g++ -std=c++17 -O2`，`.build-t3-frame` 产物）+ `scripts/scan_public_api.py` + 文档逐条比对。

## 1. 默认配置

- `GO2CPP_WITH_FRAME` 默认 ON：`cmake/Go2CppFrame.cmake:12` 的 `option(... ON)`；顶层 `CMakeLists.txt:177` 注释确认。关闭时整个文件 `return()`（`cmake/Go2CppFrame.cmake:14-15`）；开启时要求 `go2cpp_hash` 目标存在（`:19-23`），否则 `FATAL_ERROR`。
- `FrameSpec` 默认值（`frame_codec.hpp:187-198`）：`magic` 全 0、必须显式 `MakeMagic` 设置（`:188-189`）；`version = 1`（`:191`）；`header_len = 12`（`:193`，`kDefaultHeaderLen` 见 `:94`）；`max_payload = 65536`（`:195`，`kDefaultMaxPayload` 见 `:96`）；`checksum = &Crc32IeeeFrameChecksum`（`:197-198`）。`header_len` 合法区间 `[12, 4096]`（`:92`、`:98`），`max_payload >= 0`。
- codec 默认：`FrameCodec` 无默认构造，必须传 `FrameSpec`（`:293`）；构造只 move 保存 spec、不预分配缓冲（`frame_codec.cpp:119`）；单帧上限 `MaxFrameBytes() = header_len + max_payload + 4`（`:210-217`）。spec 非法时 `Encode`/`Feed` 统一返回 `kInvalidSpec`（`frame_codec.cpp:139-141`、`:205-207`）。

## 2. 扩展性

扩展点（`file:line`）：

1. `FrameSpec` 五个字段（`frame_codec.hpp:187-198`）——换协议只改这里；
2. `checksum` 是可插拔 `std::function`（`:197`）——空 = 不校验、默认 CRC-32/IEEE、测试用 FNV；
3. `header_len` 扩展区 `12..4096`（`:98`，`kMaxHeaderLen`）——编码写 0、解码跳过、参与校验（`frame_codec.cpp:171-175`）；
4. `ErrorCode` 9 个值 + `ErrorCodeName()` 稳定短名（`frame_codec.hpp:125-138`、`frame_codec.cpp:95-117`）；
5. `error_bridge.hpp` 把 `frame::Error` 转成 `go2cpp::error::ErrorPtr`（独立头，不污染帧层依赖面，`error_bridge.hpp:37-38`）。

改动点计数：新增一种协议 = 1 处 `MakeFrameSpec` 调用（约 2 行）；换校验算法 = 1 个函数/函数对象；扩展帧头 = 1 个 `header_len` 字段（语义自定，见文档 §8 限制 5）。

限制：`FrameCodec` 非虚、拷贝/移动被删（`frame_codec.hpp:296-299`），`Encode`/`Feed` 不可替换；只支持「长度前缀」定界，不支持分隔符/转义帧。扩展需改 `src/frame`，不是纯外挂。

## 3. 性能

命令（真树根，payload=1024、CRC 开、iters=500000、绑核）：

```bash
g++ -std=c++17 -O2 -Iinclude examples/frame/bench_frame.cpp \
    -L.build-t3-frame -lgo2cpp_frame -lgo2cpp_hash -Wl,-rpath,.build-t3-frame \
    -pthread -o /tmp/bench_frame
LD_LIBRARY_PATH=.build-t3-frame taskset -c 2 /tmp/bench_frame --payload 1024 --iters 500000 --rounds 1
```

| 轮 | encode_ns/帧 | decode_ns/帧 |
|---|---|---|
| 1 | 83.93 | 92.70 |
| 2 | 84.09 | 90.91 |
| 3 | 84.14 | 90.88 |
| 中位 | 84.09 | 90.91 |

约 11.89 M 帧/s 编码、11.00 M 帧/s 解码；1024 B 载荷下 encode 吞吐约 12.2 GB/s。文档 §6 的 4.59 Mframes/s 是混合载荷 0–119 B 的压测数字，两者不矛盾（载荷越小、每帧固定开销占比越高）。注：任务给的 `-L.build-p204 -lgo2cpp_frame` 缺 `-lgo2cpp_hash` 会链接失败（frame 公开依赖 hash 的 CRC-32），已补。

## 4. public API 面

`python3 scripts/scan_public_api.py --max 100000`：全仓 `public_methods=2969`、`tests_only=394`。按 `include/go2cpp/frame/` 过滤后只有 1 条：`SpecValid`（`frame_codec.hpp`，tests-only，test=2、生产 0 引用）。

候选判定：

1. `SpecValid()`（`:359`）——唯一 tests-only 候选，O(1) 诊断；与 `Spec()`、`BufferedBytes()` 同属诊断面，建议保留但标注「测试/诊断用」。
2. `Encode`/`Feed` 的 `err = nullptr` 宽松形态（`:319-321`、`:345-348`）——两处 `TODO(loose-api)`，建议并入 `docs/modules/loose-api.md` 清单。
3. `Reset()`（`:354`）——全仓 `src/` 无 `FrameCodec::Reset` 调用（`.Reset()` 命中均属其它类），仅测试使用，与 `SpecValid` 同属诊断面。
4. `Crc32IeeeFrameChecksum`（`:116`）——公开是因 `FrameSpec` 默认值取址，属必要导出。
5. `ErrorCodeName`（`:138`）——日志/指标短名，文档 §4.2 已声明。

补充：`include/go2cpp/frame/error_bridge.hpp`（174 行）仅被 `tests/frame/test_frame_codec.cpp:26` 引用，`src/rpc`、`src/tunnel` 均未使用（两者直接消费 `frame::Error`）——桥接层属「设计预留、当前无生产消费者」。生产消费者实际是 `src/rpc/client.cpp:145`（`frame::FrameCodec m_codec`）、`src/rpc/server.cpp:36`、`include/go2cpp/tunnel/mux.hpp:108`、`include/go2cpp/rpc/protocol.hpp:58`、`include/go2cpp/tunnel/protocol.hpp:62`。

## 5. 用法演示

- `tests/frame/test_frame_codec.cpp`：1254 行、17 个 `Test*` 用例 + 自研 `main` 注册（无外部框架依赖），覆盖黄金向量/双 spec/半包/粘包/畸形/校验/上限/参数/随机/fuzz/5 个真实场景/错误桥接/百万帧压测，见文档 §7 表。
- `examples/frame/bench_frame.cpp`：128 行可复现基准，保留为示例；已补 `examples/frame/README.md`（编译、运行、口径、参考值）。
- 注意：`examples/frame/` 在 `git status` 中为未跟踪（`?? examples/frame/`），本报告不提交。

## 6. 文档时效

`docs/modules/frame-codec.md` 与代码核对，5 处过期已直接修正：

1. §2 目录表缺 `error_bridge.hpp`（2026-11-10 新增、174 行）——已补一行，并注明是「可选头」；
2. §4 API 签名写成 `Error* err`（无默认值），与头文件 `Error* err = nullptr`（`frame_codec.hpp:321`、`:348`）不一致——已补默认值；
3. §4.1 `err` 行未说明「传 `nullptr` 会吞掉错误诊断」——已补宽松 API 警告；
4. §2 构建示例固定 `.build-bento-wsl`，真树当前无该目录（实际 `.build-p204` / `.build-t3-frame`）——已改为 `.build-frame` 并注明目录名任意；
5. §6 性能只有混合载荷 0–119 B 的 4.59 Mframes/s，缺大载荷对照——已补 1024 B 的 84.09/90.91 ns；§7 补用例总数 17。

## 7. 结论

达标（含改进项）。

达标理由：

1. 默认配置保守可关（`GO2CPP_WITH_FRAME=ON` 但独立目标、不进 install 导出）；`FrameSpec` 默认值对齐 RDRL，`magic` 默认全 0 强制显式设置；
2. 扩展性集中在 `FrameSpec` 五个字段 + `checksum` 函数，新增协议 2 行；帧头扩展区 12–4096 有界；
3. 性能可复现：1024 B / CRC 开 / 绑核，encode 中位 84.09 ns、decode 中位 90.91 ns（11.9 / 11.0 Mframes/s），与文档小载荷压测 4.59 Mframes/s 不矛盾；
4. 测试 17 个 `Test*` 用例（含黄金向量、半包、fuzz、内存放大防护、ASan 复核），文档 §6/§7 有实测支撑。

改进项（非阻塞）：

1. 诊断面 API `SpecValid`/`Reset` 生产零引用、`error_bridge.hpp` 生产零引用——属「已设计未使用」，建议标注定位或补调用方；
2. `Encode`/`Feed` 的 `err = nullptr` 宽松形态仍挂 `TODO(loose-api)`，应并入 `docs/modules/loose-api.md` §2；
3. 文档 5 处过期已修；
4. `examples/frame/` 仍未纳入 git（`??` 未跟踪），本次补 README，提交由父任务决定。
