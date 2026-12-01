# hash 最小示例

验证 `go2cpp::hash::Sha256` 的两条路径：`Sha256::Digest(ByteSpan)` 一次性摘要，和
`Write/Sum` 流式摘要；结果与 FIPS 180-4 标准向量 `SHA-256("abc")` 逐字节对拍。

## 命令（仓库根目录）

```bash
mkdir -p .build-example-hash && g++ -std=c++17 -O2 -Iinclude \
  examples/hash/sha256_demo.cpp src/hash/sha256.cpp src/hash/hash.cpp \
  -pthread -o .build-example-hash/sha256_demo
./.build-example-hash/sha256_demo
```

## 期望输出

```
sha256("abc") = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
streaming hex = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
OK
```

退出码 0；任一摘要与向量不一致会打印 `MISMATCH` 并返回 1。
