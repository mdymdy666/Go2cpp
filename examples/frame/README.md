# examples/frame

ench_frame.cpp：go2cpp::frame::FrameCodec 的微基准（T3 审查产物）。
测单帧 Encode() 与 Feed() 的平均成本（ns/帧），默认 CRC-32/IEEE 与生产一致，
--no-crc 可关校验做对照。

## 编译（真树根目录）

go2cpp_frame 是 STATIC 库，且公开依赖 go2cpp_hash（CRC-32），链接时两个都要给：



.build-t3-frame 可换成任意已构建过 go2cpp_frame 的目录（如 .build-p204），
只要其中有 libgo2cpp_frame.a 与 libgo2cpp_hash.so*。

## 运行（绑核，避免调度抖动）



参数：--payload N 载荷字节数（默认 1024）、--iters N 每轮迭代（默认 1e6）、
--rounds N 轮数（默认 5）、--no-crc 关闭校验和。

## 输出与口径

每轮一行：



- *_ns：单帧平均耗时，只含编解码本身，不含 IO/系统调用；
- *_Mfps：1000 / ns，每毫秒可处理的帧数；
- 每次迭代解码前 rames.clear()，Feed 的追加语义不累积内存；
- 结果是同一进程内 3 轮的中位值更稳；单轮受 CPU 频率与缓存状态影响 ±2%。

参考值（WSL2 / GCC 13 / -O2 / 1024 B / CRC 开 / 绑核）：encode ≈ 84 ns、
decode ≈ 91 ns（约 11.9 / 11.0 M 帧每秒）；小载荷（0–119 B）的压测见
docs/modules/frame-codec.md §6。
