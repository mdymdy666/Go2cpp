#pragma once

/**
 * @file json_util.hpp
 * @brief 极简 JSON 构造器（只服务本 demo 的状态快照，不追求通用性）。
 *
 * @details 为什么不直接用基座的 `go2cpp::json`：
 *          - demo 04 刻意只链接 `go2cpp_p2p`，不牵入 runtime / bento 依赖链；
 *          - 状态快照是「已知结构、只写一次」的树，手写构造器比通用 DOM
 *            少一层对象分配，也更容易保证字段顺序稳定（方便 verify 脚本
 *            和浏览器 diff）。
 *
 *          语义与 JSON 对齐：
 *          - 字符串统一转义控制字符与 `"`/`\`，非 ASCII（中文）按 UTF-8 原样
 *            输出（HTTP 响应头已声明 charset=utf-8）；
 *          - 数字只输出有限值，NaN/Inf 退化为 `null`（JSON 不支持）；
 *          - 容器自动处理逗号，调用方只管 Begin/Key/Value/End。
 *
 * @author go2cpp demo suite
 * @date 2026-12-04
 * @copyright MIT License
 */

#include <cmath>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace demo04 {

/// 把任意 UTF-8 文本转成 JSON 字符串字面量（含两侧引号）。
inline std::string JsonQuote(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 16);
    out.push_back('"');
    for (const unsigned char ch : text) {
        switch (ch) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (ch < 0x20U) {
                    std::ostringstream code;
                    code << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                         << static_cast<unsigned>(ch);
                    out += code.str();
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

/**
 * @brief 流式 JSON 构造器。
 *
 * @code{.cpp}
 *   JsonWriter w;
 *   w.BeginObject();
 *   w.Key("ok"); w.Bool(true);
 *   w.Key("items"); w.BeginArray();
 *   w.String("a"); w.Int(1);
 *   w.EndArray();
 *   w.EndObject();
 * @endcode
 */
class JsonWriter {
public:
    JsonWriter() { m_out.reserve(4096); }

    void BeginObject() {
        BeforeValue();
        m_out.push_back('{');
        m_stack.push_back(Level{false, true});
    }

    void EndObject() {
        m_out.push_back('}');
        Pop();
    }

    void BeginArray() {
        BeforeValue();
        m_out.push_back('[');
        m_stack.push_back(Level{true, true});
    }

    void EndArray() {
        m_out.push_back(']');
        Pop();
    }

    void Key(std::string_view key) {
        if (!m_stack.empty() && !m_stack.back().array) {
            if (!m_stack.back().first) {
                m_out.push_back(',');
            }
            m_stack.back().first = false;
        }
        m_out += JsonQuote(key);
        m_out.push_back(':');
        m_key_pending = true;
    }

    void String(std::string_view value) {
        BeforeValue();
        m_out += JsonQuote(value);
    }

    void Int(std::int64_t value) {
        BeforeValue();
        m_out += std::to_string(value);
    }

    void UInt(std::uint64_t value) {
        BeforeValue();
        m_out += std::to_string(value);
    }

    void Number(double value, int precision = 3) {
        BeforeValue();
        if (!std::isfinite(value)) {
            m_out += "null";
            return;
        }
        std::ostringstream out;
        out << std::fixed << std::setprecision(precision) << value;
        m_out += out.str();
    }

    void Bool(bool value) {
        BeforeValue();
        m_out += value ? "true" : "false";
    }

    void Null() {
        BeforeValue();
        m_out += "null";
    }

    /// 直接拼接一段已经合法的 JSON（调用方负责正确性）。
    void Raw(std::string_view json) {
        BeforeValue();
        m_out.append(json.data(), json.size());
    }

    const std::string& str() const { return m_out; }
    std::string Take() { return std::move(m_out); }

private:
    struct Level {
        bool array;
        bool first;
    };

    void BeforeValue() {
        if (m_key_pending) {
            m_key_pending = false;
            return;
        }
        if (!m_stack.empty()) {
            Level& level = m_stack.back();
            if (level.array) {
                if (!level.first) {
                    m_out.push_back(',');
                }
                level.first = false;
            }
        }
    }

    void Pop() {
        if (!m_stack.empty()) {
            m_stack.pop_back();
        }
    }

    std::string m_out;
    std::vector<Level> m_stack;
    bool m_key_pending = false;
};

}  // namespace demo04
