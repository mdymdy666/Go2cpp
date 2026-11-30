#include "server/http_types.h"

#include <cctype>

namespace douyin {
namespace http {

namespace {

int HexValue(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

}  // namespace

std::string UrlDecode(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '+') {
            out += ' ';
        } else if (text[i] == '%' && i + 2 < text.size()) {
            const int hi = HexValue(text[i + 1]);
            const int lo = HexValue(text[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += static_cast<char>((hi << 4) | lo);
                i += 2;
            } else {
                out += text[i];
            }
        } else {
            out += text[i];
        }
    }
    return out;
}

std::string Request::query_value(std::string_view key) const {
    const std::string_view query = query_view();
    std::size_t begin = 0;
    while (begin <= query.size()) {
        const std::size_t amp = query.find('&', begin);
        const std::size_t stop = amp == std::string_view::npos ? query.size() : amp;
        const std::string_view pair = query.substr(begin, stop - begin);
        const auto eq = pair.find('=');
        const std::string_view name = eq == std::string_view::npos ? pair : pair.substr(0, eq);
        if (name == key) {
            return eq == std::string_view::npos
                       ? std::string{}
                       : UrlDecode(pair.substr(eq + 1));
        }
        if (amp == std::string_view::npos) {
            break;
        }
        begin = amp + 1;
    }
    return {};
}

}  // namespace http
}  // namespace douyin
