# bufio 最小示例

验证 `go2cpp::bufio` 的两条逐行读路径，输入都是自带的 `MemorySource`
（只实现 `Read(char*, size_t)`，不碰真实文件）：

- `Reader<MemorySource>::ReadLine`：CRLF 去掉 `\r`、空行保留、末尾换行后读到 EOF；
- `Scanner<MemorySource>`：默认 `ScanLines`，空行也是合法 token。

## 命令（仓库根目录）

```bash
mkdir -p .build-example-bufio && g++ -std=c++17 -O2 -Iinclude \
  examples/bufio/reader_demo.cpp src/bufio/bufio.cpp src/error/legacy.cpp -pthread \
  -o .build-example-bufio/reader_demo
./.build-example-bufio/reader_demo
```

## 期望输出

```
ReadLine count=3 lines=name=douyin||port=30080|
Scanner count=4 tokens=alpha//beta/gamma/ err=0
OK
```

退出码 0；任一计数、行内容或 `Err` 不符会打印 `MISMATCH` 并返回 1。
