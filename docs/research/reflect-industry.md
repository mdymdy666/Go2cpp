# reflect 工业源码调研（阶段 1）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `258889f`。抓取时间 2026-11-29。
> 取证方式：**读真源码**。本地 `/usr/local/go/src/reflect`（go1.27.1）、`/usr/include/boost/pfr`（Boost 1.83）；
> serde 无本地副本，读 GitHub master 同文件（链接即文件）。行号对应当次抓取版本。
> 只回答三件事：**工业实现用什么结构 / 我们抄什么 / 不抄什么**。

## 1. Rust serde + serde_derive（派生宏）

| 文件:函数 | 机制（读到的源码事实） | URL |
|---|---|---|
| `serde_derive/src/de.rs` `Deserializer::deserialize_struct` / `deserialize_map` / `field_identifier` | derive 生成 `__Field` 枚举 + `__FieldVisitor::visit_str`：wire 名字 `match` 到枚举，再 `match` 到字段 setter。名字比较是**编译期字符串常量匹配**，不建 map、不分配。 | https://github.com/serde-rs/serde/blob/master/serde_derive/src/de.rs |
| `serde_derive/src/ser.rs` `serialize_struct(name, len)` / `serialize_field` | 字段数 `len` 由 derive 时 `fields.len()` 写成常量，序列化按声明顺序展开；运行期没有字段遍历、没有按名查找。 | https://github.com/serde-rs/serde/blob/master/serde_derive/src/ser.rs |
| `serde/src/private/de.rs` `MapAccess` / `value::BorrowedStr`；`serde/src/de/mod.rs` `#[serde(borrow)]` | 反序列化优先借 `&'de str`，能借就不复制；零拷贝是**显式生命周期契约**，不是隐式 string_view 表。 | https://github.com/serde-rs/serde/blob/master/serde/src/private/de.rs |
| `serde_derive/src/internals/attr.rs` `Rename` / `rename_all` | 名字映射（snake/camel/rename）在编译期算好，运行期只剩字面量。 | https://github.com/serde-rs/serde/blob/master/serde_derive/src/internals/attr.rs |

**抄**：① 字段名/字段数在编译期定死（我们是 `FieldList` 特化 + 宏，等价）；② 名字分派用**常量表**而非逐字符比较；③ 零拷贝要有显式契约（borrow/string_view 指向字面量）；④ 按声明顺序编码，不做运行期排序。
**不抄**：proc-macro 代码生成（我们是 C++17 模板/宏）；Rust 所有权与生命周期参数；serde 没有运行期反射，而我们需要运行期按名查找 + TypeId 路由。

## 2. boost.pfr（聚合体反射）

| 文件:函数 | 机制（读到的源码事实） | URL |
|---|---|---|
| `detail/fields_count.hpp:30 ubiq_lref_constructor` + `:132/:153` | 用「可转换成任意引用的构造器」做聚合初始化 `T{ubiq_lref_constructor{0},...}`，以 `sizeof`/`is_constructible` 探测字段数——**纯编译期，无需注册/宏**。 | https://github.com/boostorg/pfr/blob/develop/include/boost/pfr/detail/fields_count.hpp |
| `detail/core17.hpp` `tie_as_tuple`；`core.hpp:48 get<I>` | 聚合体转 `tuple<引用...>`；`get<I>` 编译期下标直接取引用，无运行期偏移表。 | https://github.com/boostorg/pfr/blob/develop/include/boost/pfr/core.hpp |
| `core.hpp:223 for_each_field` + `detail/for_each_field_impl.hpp:34` | `std::index_sequence` + 折叠表达式逐字段展开 lambda；零运行期元数据、零分配。 | https://github.com/boostorg/pfr/blob/develop/include/boost/pfr/detail/for_each_field_impl.hpp |
| `detail/config.hpp` 限制 | 只支持聚合体/简单结构体；无字段名、无类型 id、无运行期字段数，偏移只在编译期。 | https://github.com/boostorg/pfr/blob/develop/include/boost/pfr/detail/config.hpp |

**抄**：① 编译期字段计数（我们改为 `FieldList<T>::kFieldCount` 可选常量，避免 pfr 的探测技巧）；② `for_each_field` 折叠展开作为零开销遍历路径；③ 编译期下标 `get<I>` 的静态寻址。
**不抄**：`unsafe_declval` 之类 UB 技巧；pfr 放弃运行期反射——按名查找/TypeId/跨进程路由必须我们自建。

## 3. Go reflect（运行期反射的工业基线）

| 文件:函数 | 机制（读到的源码事实） | URL |
|---|---|---|
| `src/reflect/type.go:1065 StructField` + `:1167 structType.Field(i)` | 元数据预计算在 `structType.Fields []structField`（nameOff/type/offset）；`Field(i)` 复制成 `StructField`。`Index` 对 `i<256` 用 `staticuint64s` 静态切片**避免分配**，否则 `[]int{i}` 分配（源码注释：接口里唯一分配）。 | https://github.com/golang/go/blob/master/src/reflect/type.go |
| `src/reflect/type.go:1345 structType.FieldByName` | **线性扫** `t.Fields`，逐字段 `tf.Name.Name() == name` 字符串比较；无哈希索引；有嵌入字段才走 `FieldByNameFunc` 递归。 | 同上 |
| `src/reflect/type.go:725 rtype.Name` + `nameOff` | 名字以 length-prefixed 字节存只读段（`name{bytes *byte}`），`Name()` 才 `resolveNameOff` 成 string；未取名字前零分配。 | 同上 |
| `src/reflect/value.go:1264 Value.Field(i)` / `:1354 FieldByName` | `unsafe.Pointer(v.ptr) + field.offset` 直接寻址；`FieldByName` 先线性找索引再 `Field(i)`；`Value` 带 flag/typ 装箱。类型身份是 `*rtype` 指针，**无稳定跨进程 id**。 | https://github.com/golang/go/blob/master/src/reflect/value.go |

**抄**：① offset 预计算 + 直接寻址；② 名字存字节表、取用时才成 string（我们直接存 `string_view` 指向字面量，更彻底）；③ 元数据只读静态、不随对象分配；④ 按名查找应提供哈希索引（Go 是线性，我们可做得更好）。
**不抄**：interface 装箱/`Value` 复制；`[]int` 索引分配；线性按名查找；GC 与 unsafe。

## 4. 横向结论（直接喂差距矩阵）

| 机制 | serde | boost.pfr | Go reflect | 我们现状 | 本轮动作 |
|---|---|---|---|---|---|
| 编译期字段数 | ✅ `serialize_struct(len)` | ✅ 聚合探测 | ❌ `NumField()` 运行期 | ❌ `FieldCount()` 调 `Fields()` | 补 `kFieldCount` 可选常量 |
| 字段名零拷贝 | ✅ 字面量 match | ❌ 无名字 | ✅ nameOff 惰性 | 🟡 有 `name_size` 但比较时 `strlen` | `string_view` 名字表 |
| 按名查找 | ✅ 编译期 match | ❌ | ❌ 线性 | ❌ 线性 + 每字段 strlen | 哈希索引 O(1) |
| 稳定类型 id | ✅ 编译期类型 | ✅ 编译期类型 | ❌ 运行期指针 | 🟡 进程内递增 id | name-hash 稳定 id |
| 运行期元数据成本 | 0 | 0 | `StructField` 复制 | 静态 `FieldDescriptor` 表 | 保持只读静态 |

**本轮要抄的三条**：① 编译期字段数 + 折叠遍历（serde/pfr）；② 名字常量表 + 零拷贝视图（serde/Go）；③ 运行期按名查找给哈希索引，而不是抄 Go 的线性扫描。
