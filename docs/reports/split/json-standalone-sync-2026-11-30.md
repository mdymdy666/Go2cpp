# json-standalone 同步主仓 6f00001（2026-11-30）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated` @ `13385f4`
- 来源 commit：`6f00001` `perf(json): dump 走池直读 + 分块整段写，1.296x 超线项落地`
- 目标：`/UserData/CodexWorkSpace/json-standalone`（非 git，`g2cjson` 命名空间）

## 同步内容

| 文件 | 动作 | 说明 |
|---|---|---|
| `src/json/writer.cpp` | 整文件替换（585 行） | 池直读 `SerializeAccess` + 256 B 转义表 + 8 KiB `ChunkSink` + `std::to_chars` + 32 帧内联；仅改 `go2cpp::json`→`g2cjson`、include→`json/...` |
| `include/json/document.hpp` | +39 行 | `SerializeAccess` 前向声明、`Document` 友元、池基址访问器定义 |
| `include/json/sax.hpp` | 无改动 | 主仓版本转换命名空间后逐字节一致 |
| `include/json/plugins.hpp` | 无改动 | 同上 |
| `include/json/type_id.hpp` | 保留 | standalone 固定 `uint32_t` 回退版，不引入 reflect |

## 验证（干净 build，GCC 13.3 / C++17 / Release）

```bash
rm -rf build && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DJSON_BUILD_TESTS=ON -DJSON_BUILD_EXAMPLES=ON
cmake --build build -j4                      # 0 error
ctest --test-dir build --output-on-failure   # 5/5 passed, 0 failed
```

- `test_cross_check`：`docs=100000 checks=230000 diffs=0`，`[result] PASS（三方语义一致）`
- `./build/examples/parse_demo` / `./build/examples/dump_demo`：rc=0（产物在 `examples/` 子目录）
- 圆整性：同一输入（转义、`\ud83d\ude00`、Decimal、`1e300`、深嵌套）两侧
  compact+pretty 输出 635 B **逐字节一致**（`cmp` 通过，两进程 rc=0）

## 与主仓一致性 / 差异

- writer/document 语义与主仓 `6f00001` 一致；仅命名空间与 include 前缀按 standalone 约定改写。
- 有意差异：`type_id.hpp` 为无 reflect 的独立回退；`error` 为 header-only 子集。

## 指针

- 主仓：改动来源 `6f000016c4917ddd04db1955ddc267b5eb82f89d`；同步时 HEAD `13385f4`；
  验证期间 HEAD 前进到 `0230fa7`（仅 `docs/reports/t3/module/container.md`，json 源码 0 diff）
- standalone：非 git；落盘时间 2026-11-29 晚，记录见 `PROGRESS.md §8`
