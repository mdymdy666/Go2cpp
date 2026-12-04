/**
 * @file web_ui.hpp
 * @brief 内嵌 Web UI 的 HTML 入口。
 */
#pragma once

#include <string_view>

namespace demo03 {

/// @brief 返回完整的内嵌 HTML（暗色仪表盘，6 卡片，500ms 自刷新）。
std::string_view IndexHtml();

}  // namespace demo03
