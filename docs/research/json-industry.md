# json 工业实现调研（①，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 /UserData/CodexWorkSpace/Go2cpp（不是 E:\CodexWorkspace\Go2Cpp 旧副本），分支 feat/isolated，HEAD 37ed83a。
> 只读调研，未改代码。三库均本机可核：simdjson 3.6.4（deb 解包）、RapidJSON 1.1.0（apt）、nlohmann 3.11.3（apt）。

## 1. simdjson 3.6.4 — stage1 SIMD 结构分类器

- 文件:函数：src/generic/stage1/json_structural_indexer.h → json_structural_indexer::scan() / classify()；src/generic/stage1/json_scanner.h → json_scanner::next()；src/generic/stage1/utf8_lookup4_algorithm.h。
- URL：https://github.com/simdjson/simdjson/blob/master/src/generic/stage1/json_structural_indexer.h
- 做法：一次 64 B（AVX2）载入，用 _mm256_shuffle_epi8 查表把 { } [ ] : , 归类；同时算 quote/backslash 掩码并用 clmul 前缀异或（prefix_xor）清除字符串内伪结构字符；输出结构索引数组 + UTF-8 校验。
- 抄什么：16 B/32 B 块分类 + 伪结构清除 + 结构索引数组。本项目已在 include/go2cpp/json/parser.hpp 的 ScanPlainRun（SSE2，16 B，7 条指令）与独立 include/go2cpp/json/scan.hpp（AVX2）落地；索引数组供 stage2 消费的思路与 scan.cpp 一致。
- 不抄什么：64 B 块尾部 padding（要求输入后补 SIMDJSON_PADDING，对只读 string_view 入参必须整份拷贝，违背零拷贝）；两阶段惰性 DOM（stage1 全量索引 + stage2 on-demand，内存/延迟模型与本项目 arena DOM 不同，且 simdjson 不支持原地修改/序列化）。本项目 parse 已快于 RapidJSON（0.328×/0.697×），引入两阶段无收益。

## 2. RapidJSON 1.1.0 — SAX/DOM 与 in-situ

- 文件:函数：include/rapidjson/reader.h:466 GenericReader::ParseValue（递归下降）；:806 ParseString；:147 kParseInsituFlag；include/rapidjson/document.h GenericDocument::ParseStream + GenericValue（16 B 标签联合）。
- URL：https://github.com/Tencent/rapidjson/blob/master/include/rapidjson/reader.h
- 做法：模板化 SAX 事件流；kParseInsituFlag 直接把输入缓冲的 \uXXXX/转义原地解码（零分配）；数字用 internal::Strtod 快路径；DOM 每值 16 B，对象成员连续存储。
- 抄什么：in-situ 原位解码的零拷贝思想（本项目用 core::Text::Borrow 实现「无转义借用输入」等价效果）；数字快路径（已在 ParseNumber 实现 15 位内定长 + SWAR 8 位）。
- 不抄什么：递归下降（本项目显式帧栈，支持 10 万层不爆栈）；16 B/值的固定标签联合（本项目 arena 池化 + NodeKind，4 KiB 内零堆分配）；DOM 与 writer 紧耦合（本项目 Value 句柄 + 迭代 Write）。

## 3. nlohmann/json 3.11.3 — DOM 与 SAX 分层

- 文件:函数：single_include/nlohmann/json.hpp:97 class basic_json；:4082 basic_json::sax_parse；detail::parser::parse（递归下降，默认构造 std::map/std::vector）。
- URL：https://github.com/nlohmann/json/blob/develop/single_include/nlohmann/json.hpp
- 做法：每个 JSON 值一个 basic_json 对象（默认 std::map 有序对象，3.x），字符串 std::string 深拷贝；sax_parse 可把事件喂给用户 SAX；异常/std::error_code 双通道。
- 抄什么：SAX 与 DOM 分层（本项目 sax.hpp 的 ParseSax 与 parser.hpp 的 DOM 解析并存，事件回调 string_view 零拷贝）；严格错误定位（line/column，本项目 JsonError 同口径）。
- 不抄什么：每值堆分配 + std::map 有序对象（1 MB 输入分配数万次，本项目单 arena）；递归下降（深嵌套爆栈）；模板实例化膨胀（本项目 BasicParser<Policy> 只两套实例）。

## 4. 对本项目的结论

1. parse 已领先：RapidJSON 0.328×/0.697×、vs simdjson 1.85× 慢是「DOM vs 两阶段惰性」架构差，不追。
2. dump 是唯一超线项：1.292×/1.304×（>1.1×），根因在 src/json/writer.cpp WriteString 逐字节 push_back（RapidJSON 用 PutUnsafe 批量写 + 扫描跳段）。下一步改 SSE2 批量扫描 + 整段 append。
3. SAX 已零拷贝：ParseStringToken 无转义返回输入视图、有转义才用 scratch；但仍是逐字节扫描，可用 SSE2 加速（NDJSON 长字符串）。
4. DOM 内存池已成体系：document.hpp 五池共用一块 arena + 4 KiB 内联区，小文档零堆分配；只需补所有权/借用契约文档（② 缺口）。
