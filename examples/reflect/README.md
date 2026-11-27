# reflect 最小示例：字段反射 + JSON 编解码

`reflect_json_demo.cpp` 用 `GO2CPP_REFLECT_FIELD` 给结构体声明字段表，遍历
`FieldList<T>::Fields()` 打印字段名/TypeId/大小，再走 `ReflectCodec::Encode(..., kText)`
生成 JSON-like 消息并解码回结构体。

## 编译运行（单文件直编，不加入根 CMake）

```bash
cd /UserData/CodexWorkSpace/Go2cpp   # 仓库根目录
mkdir -p .build-example-reflect
g++ -std=c++17 -O2 -Iinclude examples/reflect/reflect_json_demo.cpp \
  src/reflect/type.cpp src/reflect/json.cpp src/reflect/compress.cpp \
  src/reflect/codec.cpp -pthread \
  -o .build-example-reflect/reflect_json_demo
./.build-example-reflect/reflect_json_demo
```

期望输出（rc=0）：

```
fields=3: name(type=...,size=...) port(type=...,size=4) tls(type=...,size=1)
json: {"v":1,"id":61001,"type":"ServiceConfig","payload":{"name":"gateway","port":8080,"tls":true}}
decoded: name=gateway port=8080 tls=1
```
