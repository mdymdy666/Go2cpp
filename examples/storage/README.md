# storage 示例

| 示例 | 依赖 | 演示 |
|---|---|---|
| `examples/kv/kv_demo.cpp` | 自研 KV（`GO2CPP_WITH_KV` 默认 ON） | `Open` / `Put` / `Get` / 迭代 / `Delete` |
| `examples/storage/lsm_features_demo.cpp` | 自研 KV（默认 ON） | Watch 同步回调、Queue `Append/Consume/Ack`、MemCache TTL + 写穿 |

两个示例都不依赖 SQLite / LevelDB 可选后端，默认构建即可运行。

## 构建与运行

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-t3-storage -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-storage --target go2cpp_kv -j

# KV 基础
g++ -std=c++17 -O2 -I include examples/kv/kv_demo.cpp \
    -L .build-t3-storage -lgo2cpp_kv -pthread \
    -Wl,-rpath,$PWD/.build-t3-storage -o /tmp/kv_demo
/tmp/kv_demo        # 期望 4 行输出，rc=0

# KV + Watch + Queue + MemCache
g++ -std=c++17 -O2 -I include examples/storage/lsm_features_demo.cpp \
    -L .build-t3-storage -lgo2cpp_kv -pthread \
    -Wl,-rpath,$PWD/.build-t3-storage -o /tmp/lsm_features_demo
/tmp/lsm_features_demo   # 期望 6 行输出（含 events=2），rc=0
```

## 可选后端（不进入默认示例）

这两条路径依赖外部库，构建时用单独开关打开；用法以对应测试为入口
（`tests/storage/*.cpp` 本身就是完整、可运行的用法）：

```bash
# LevelDB 对照后端（POSIX + libleveldb.a）
cmake -B .build-t3-storage -DGO2CPP_WITH_LEVELDB=ON -DGO2CPP_BUILD_TESTS=ON
cmake --build .build-t3-storage --target go2cpp_leveldb_kv_test -j
.build-t3-storage/go2cpp_leveldb_kv_test --bench --n=1000000

# SQLite SQL 层 + ORM
cmake -B .build-t3-storage -DGO2CPP_WITH_SQLITE=ON -DGO2CPP_BUILD_TESTS=ON
cmake --build .build-t3-storage --target go2cpp_storage_orm_test go2cpp_storage_orm_bench -j
.build-t3-storage/go2cpp_storage_orm_test
.build-t3-storage/go2cpp_storage_orm_bench 1000000
```
