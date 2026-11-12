# SIMDVector / SoA 原型（02 文档配套）

本目录是 `important_docs/simd/02-vector-and-cache.md` 第 5 节的最小原型，**不进入主构建**，
只用于复现 A/B 数字。所有命令在本目录执行，`taskset -c 2` 绑核。

## 1. `SIMDVector<Point>` SoA vs AoS

```bash
g++ -O3 -march=native -fno-tree-vectorize -std=c++17 \
    simdvector_soa_bench_v2.cpp -o soa_bench
taskset -c 2 ./soa_bench --n 65536 --rounds 9
taskset -c 2 ./soa_bench --n 2097152 --rounds 7
```

- `-fno-tree-vectorize` 关闭 GCC 自动向量化，保证「标量」基线是真标量；手写 intrinsics 不受影响。
- 输出每轮 `aos_add / soa_scalar_add / soa_sse2 / soa_avx2 / soa_avx512`、
  `aos_fs / soa_fs / soa_fs_avx2 / aos_fs_avx2`、`aos_g / soa_g` 的 ns/元素，
  以及中位/CV（跨轮）。
- 期望（干净窗口）：n=65536 时 add 约 0.54→0.20 ns（2.6×），field-sum 约 0.20→0.066 ns（3.1×），
  gather 约 0.59 vs 0.85 ns（SoA 慢 1.4×）。

## 2. 正确性对拍

```bash
g++ -O2 -march=native -fno-tree-vectorize -std=c++17 soa_check.cpp -o soa_check
taskset -c 2 ./soa_check        # 期望：mismatches=0
```

n=10007（非 16 倍数），覆盖 SSE2/AVX2/AVX-512 的尾部与 `v[i]` gather。

## 3. cache-miss / 指令数（perf）

```bash
g++ -O3 -march=native -fno-tree-vectorize -std=c++17 cache_probe.cpp -o cache_probe
taskset -c 2 perf stat -e cache-misses,cache-references,instructions \
    ./cache_probe --op soa_fieldsum --n 8388608 --rounds 3
taskset -c 2 perf stat -e cache-misses,cache-references,instructions \
    ./cache_probe --op aos_gather --n 8388608 --rounds 3
```

`--op` 可选：`none/aos_add/soa_add/aos_fieldsum/soa_fieldsum/soa_fieldsum_avx2/
aos_gather/soa_gather`。`none` 是初始化基线，用来把分配/初始化从计数里扣掉。
本机 WSL 不支持 `LLC-load-misses`，用 `cache-misses/cache-references` 近似。

## 4. 缓存层次带宽/延迟

```bash
g++ -O2 -march=native -std=c++17 bw_probe_v2.cpp -o bw_probe
taskset -c 2 ./bw_probe
```

输出 16 KB/256 KB/8 MB/256 MB 四档的顺序读、memcpy、随机指针追逐。
