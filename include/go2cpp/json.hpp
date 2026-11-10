#pragma once

// 模块入口转发头：`json` 的真身位于 `go2cpp/json/` 子目录。
// 与其余模块「根路径转发头 + 子目录真身」的布局保持一致；本文件不含任何定义。
#include "go2cpp/json/document.hpp"
#include "go2cpp/json/json_build.hpp"
#include "go2cpp/json/parser.hpp"
#include "go2cpp/json/value.hpp"
#include "go2cpp/json/view.hpp"
#include "go2cpp/json/writer.hpp"

/**
 * ## 模块定位
 *
 * 根路径入口，只为让 `#include "go2cpp/json.hpp"` 这种与其它模块一致的写法可用；
 * 真实实现分散在 `include/go2cpp/json/` 下的 parser / document / value / writer /
 * json_build / view 六个文件（各自有完整的契约注释）。
 *
 * ## 本文件定义什么
 *
 * 不定义任何符号：只有转发 `#include`。
 *
 * ## 阅读建议
 *
 * - 只读解析：`json/view.hpp`（`ParseJsonView`，返回 `Document`，零拷贝）；
 * - 遍历/取值：`json/document.hpp` + `json/value.hpp`；
 * - 从零构造 JSON：`json/json_build.hpp`（`JsonBuilder`，流式写）；
 * - 序列化：`json/writer.hpp`（`Write`）。
 *
 * ## 边界与陷阱
 *
 * 旧的 DOM 树实现（`tools/json.hpp`）已删除：解析产物是只读的
 * `Document` + 16 B `Value` 句柄，**不再支持** `j["k"] = v` 这种写入；
 * 需要构造 JSON 时用 `JsonBuilder` 顺序写。
 *
 * 不要把实现加到这里 —— 转发头的存在意义就是保持「根路径入口 + 子目录真身」的
 * 布局；在转发头里加代码会让两条包含路径产生不同定义。
 */
