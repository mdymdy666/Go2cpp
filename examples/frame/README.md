# examples/frame

本目录有两个互相独立的示例：

- `frame_demo.cpp`：最小可跑的 `FrameSpec` + `Encode`/`Feed` 往返，以及 payload /
  帧尾校验和篡改的失败路径断言；
- `bench_frame.cpp`：`FrameCodec` 微基准（T3 审查产物），打印每轮 encode/decode 的
  单帧平均耗时，不注册 ctest。

## 依赖：frame **不是** header-only

`include/go2cpp/frame/frame_codec.hpp` 只有声明与小工具（`MakeMagic`、
`MakeFrameSpec`、`FrameSpec::Valid` 等 inline 函数）；`FrameCodec` 的
`Encode`/`EncodeInto`/`Feed`/`Reset`、`ParseFrameHeader`/`SplitFrames`/
`VerifyFrame`，以及默认校验和 `Crc32IeeeFrameChecksum`，全部定义在
`src/frame/frame_codec.cpp`，后者再调用 `src/hash/crc32.cpp` 的
`Crc32::ChecksumIEEE`。

CMake 侧同样不是 INTERFACE：`cmake/Go2CppFrame.cmake:25-26` 是
`add_library(go2cpp_frame STATIC src/frame/frame_codec.cpp)`，并
`target_link_libraries(go2cpp_frame PUBLIC go2cpp_hash)`。因此下面所有直编命令都
显式带上这两个 `.cpp`，不能只写 `-Iinclude`。

## frame_demo：编译并运行（仓库根目录，无需 CMake）

```bash
mkdir -p .build-example-frame && g++ -std=c++17 -O2 -Wall -Wextra -Werror -Iinclude \
  examples/frame/frame_demo.cpp src/frame/frame_codec.cpp src/hash/crc32.cpp \
  -pthread -o .build-example-frame/frame_demo
./.build-example-frame/frame_demo
```

期望输出（逐字，退出码 0）：

```text
spec: magic=GFMM version=1 header_len=12 max_payload=65536 checksum=crc32
encoded: 27 bytes
roundtrip: type=1 flags=0 payload="hello frame"
tamper payload byte[12] 0x68 -> 0x69: error=checksum-mismatch (7)
tamper checksum last byte 0x69 -> 0x68: error=checksum-mismatch (7)
OK
```

`27 = 12 字节帧头 + 11 字节 payload + 4 字节 CRC`。示例依次验证：

1. `FrameSpec{magic="GFMM", version=1, header_len=12, max_payload=65536,
   checksum=CRC-32/IEEE}` 合法，编码后线上 magic/version 与 spec 逐字节一致；
2. `Frame{type=1, flags=0, payload="hello frame"}` 经 `Encode` → `Feed` 往返后
   type/flags/payload 全部相等，`consumed == wire.size()`；
3. 篡改 payload 第 1 个字节（`'h'` → `'i'`）后，CRC 重新计算不匹配，`Feed`
   返回 `false`、错误码 `kChecksumMismatch`（`ErrorCodeName` 为
   `checksum-mismatch`，枚举值 7），且不产出帧；
4. 篡改帧尾 CRC 自身的最后一个字节，同样返回 `kChecksumMismatch`。

任一条断言失败都会打印 `MISMATCH: <原因>`，`main` 返回 1；全部通过才打印 `OK`
并返回 0。

## 变异：magic 不匹配（红/绿）

把 `frame_demo.cpp:109` 解码器的 magic 从 `GFMM` 改成 `GFMN`（编码器仍用
`GFMM`，模拟「另一份 FrameSpec」）：

```bash
sed -i 's/FrameCodec decoder(MakeFrameSpec(MakeMagic("GFMM")/FrameCodec decoder(MakeFrameSpec(MakeMagic("GFMN")/' examples/frame/frame_demo.cpp
```

重新编译运行后，`Feed` 返回 `kBadMagic`，输出 3 行 `MISMATCH`（Feed / consumed /
帧数），**没有** `OK`，退出码 1：

```text
MISMATCH: Feed 应成功解出一帧
MISMATCH: consumed 应等于整帧字节数
MISMATCH: 应恰好解出一帧
```

把 `GFMN` 改回 `GFMM`（或 `git diff` 还原）后重新编译，输出恢复为上面的期望输出、
退出码 0。

## bench_frame：编译并运行（绑核，避免调度抖动）

```bash
mkdir -p .build-example-frame && g++ -std=c++17 -O3 -DNDEBUG -Iinclude \
  examples/frame/bench_frame.cpp src/frame/frame_codec.cpp src/hash/crc32.cpp \
  -pthread -o .build-example-frame/bench_frame
taskset -c 2 ./.build-example-frame/bench_frame --payload 1024 --iters 1000000 --rounds 5
```

参数：`--payload N` 载荷字节数（默认 1024）、`--iters N` 每轮迭代（默认 1e6）、
`--rounds N` 轮数（默认 5）、`--no-crc` 关闭校验和做对照。每轮一行：

```text
round=1 payload=1024 crc=1 encode_ns=... decode_ns=... encode_Mfps=... decode_Mfps=...
```

`*_ns` 是单帧平均耗时，只含编解码本身，不含 IO/系统调用；`*_Mfps = 1000 / ns`。
每次迭代解码前 `frames.clear()`，`Feed` 的追加语义不会累积内存。参考值（WSL2 /
GCC 13 / `-O2` / 1024 B / CRC 开 / 绑核）见 `docs/modules/frame-codec.md` §6 与
`docs/reports/t3/five-dim-app-bento-frame.md`：encode ≈ 84 ns、decode ≈ 91 ns
（约 11.9 / 11.0 M 帧每秒）；实际数字随机器与负载波动，以本机输出为准。
