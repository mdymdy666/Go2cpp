#include "server/security.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <vector>

namespace douyin {

namespace {

constexpr std::array<std::uint32_t, 64> kK = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

inline std::uint32_t Rotr(std::uint32_t value, int bits) {
    return (value >> bits) | (value << (32 - bits));
}

void Sha256Block(const unsigned char* block, std::array<std::uint32_t, 8>* state) {
    std::array<std::uint32_t, 64> w{};
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
               (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const std::uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const std::uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto& h = *state;
    std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    std::uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        const std::uint32_t s1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
        const std::uint32_t ch = (e & f) ^ (~e & g);
        const std::uint32_t temp1 = hh + s1 + ch + kK[i] + w[i];
        const std::uint32_t s0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = s0 + maj;
        hh = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

std::array<unsigned char, 32> Sha256Raw(std::string_view data) {
    std::array<std::uint32_t, 8> state = {0x6a09e667, 0xbb67ae85, 0x3c6ef372,
                                          0xa54ff53a, 0x510e527f, 0x9b05688c,
                                          0x1f83d9ab, 0x5be0cd19};
    const std::size_t full = data.size() / 64;
    const auto* bytes = reinterpret_cast<const unsigned char*>(data.data());
    for (std::size_t i = 0; i < full; ++i) {
        Sha256Block(bytes + i * 64, &state);
    }
    std::array<unsigned char, 128> tail{};
    const std::size_t rest = data.size() - full * 64;
    for (std::size_t i = 0; i < rest; ++i) {
        tail[i] = bytes[full * 64 + i];
    }
    tail[rest] = 0x80;
    const std::size_t tail_len = rest < 56 ? 64 : 128;
    const std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    for (int i = 0; i < 8; ++i) {
        tail[tail_len - 1 - i] = static_cast<unsigned char>((bits >> (8 * i)) & 0xFF);
    }
    for (std::size_t offset = 0; offset < tail_len; offset += 64) {
        Sha256Block(tail.data() + offset, &state);
    }
    std::array<unsigned char, 32> digest{};
    for (int i = 0; i < 8; ++i) {
        digest[i * 4] = static_cast<unsigned char>((state[i] >> 24) & 0xFF);
        digest[i * 4 + 1] = static_cast<unsigned char>((state[i] >> 16) & 0xFF);
        digest[i * 4 + 2] = static_cast<unsigned char>((state[i] >> 8) & 0xFF);
        digest[i * 4 + 3] = static_cast<unsigned char>(state[i] & 0xFF);
    }
    return digest;
}

std::string ToHex(const unsigned char* data, std::size_t size) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        out.push_back(digits[(data[i] >> 4) & 0xF]);
        out.push_back(digits[data[i] & 0xF]);
    }
    return out;
}

}  // namespace

std::string Sha256Hex(std::string_view data) {
    const auto digest = Sha256Raw(data);
    return ToHex(digest.data(), digest.size());
}

std::string HmacSha256Hex(std::string_view key, std::string_view data) {
    constexpr std::size_t kBlock = 64;
    std::array<unsigned char, kBlock> normalized{};
    if (key.size() > kBlock) {
        const auto digest = Sha256Raw(key);
        for (std::size_t i = 0; i < digest.size(); ++i) {
            normalized[i] = digest[i];
        }
    } else {
        for (std::size_t i = 0; i < key.size(); ++i) {
            normalized[i] = static_cast<unsigned char>(key[i]);
        }
    }
    std::string inner;
    std::string outer;
    inner.reserve(kBlock + data.size());
    outer.reserve(kBlock + 32);
    for (std::size_t i = 0; i < kBlock; ++i) {
        inner.push_back(static_cast<char>(normalized[i] ^ 0x36));
        outer.push_back(static_cast<char>(normalized[i] ^ 0x5c));
    }
    inner.append(data.data(), data.size());
    const auto inner_digest = Sha256Raw(inner);
    outer.append(reinterpret_cast<const char*>(inner_digest.data()), inner_digest.size());
    const auto outer_digest = Sha256Raw(outer);
    return ToHex(outer_digest.data(), outer_digest.size());
}

std::string RandomHex(std::size_t bytes) {
    std::vector<unsigned char> buffer(bytes);
    bool filled = false;
    std::ifstream urandom("/dev/urandom", std::ios::binary);
    if (urandom) {
        urandom.read(reinterpret_cast<char*>(buffer.data()),
                     static_cast<std::streamsize>(buffer.size()));
        filled = urandom.gcount() == static_cast<std::streamsize>(buffer.size());
    }
    if (!filled) {
        std::random_device device;
        for (auto& byte : buffer) {
            byte = static_cast<unsigned char>(device() & 0xFF);
        }
    }
    return ToHex(buffer.data(), buffer.size());
}

bool ConstantTimeEquals(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    unsigned char diff = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        diff |= static_cast<unsigned char>(left[i] ^ right[i]);
    }
    return diff == 0;
}

std::string Base64UrlEncode(std::string_view data) {
    static const char* alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve((data.size() + 2) / 3 * 4);
    std::size_t i = 0;
    while (i + 2 < data.size()) {
        const std::uint32_t chunk =
            (static_cast<std::uint32_t>(static_cast<unsigned char>(data[i])) << 16) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(data[i + 1])) << 8) |
            static_cast<std::uint32_t>(static_cast<unsigned char>(data[i + 2]));
        out.push_back(alphabet[(chunk >> 18) & 0x3F]);
        out.push_back(alphabet[(chunk >> 12) & 0x3F]);
        out.push_back(alphabet[(chunk >> 6) & 0x3F]);
        out.push_back(alphabet[chunk & 0x3F]);
        i += 3;
    }
    if (i + 1 == data.size()) {
        const std::uint32_t chunk =
            static_cast<std::uint32_t>(static_cast<unsigned char>(data[i])) << 16;
        out.push_back(alphabet[(chunk >> 18) & 0x3F]);
        out.push_back(alphabet[(chunk >> 12) & 0x3F]);
    } else if (i + 2 == data.size()) {
        const std::uint32_t chunk =
            (static_cast<std::uint32_t>(static_cast<unsigned char>(data[i])) << 16) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(data[i + 1])) << 8);
        out.push_back(alphabet[(chunk >> 18) & 0x3F]);
        out.push_back(alphabet[(chunk >> 12) & 0x3F]);
        out.push_back(alphabet[(chunk >> 6) & 0x3F]);
    }
    return out;
}

std::string Base64UrlDecode(std::string_view text) {
    auto value_of = [](char ch) -> int {
        if (ch >= 'A' && ch <= 'Z') return ch - 'A';
        if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
        if (ch >= '0' && ch <= '9') return ch - '0' + 52;
        if (ch == '-') return 62;
        if (ch == '_') return 63;
        return -1;
    };
    std::string out;
    std::uint32_t buffer = 0;
    int bits = 0;
    for (const char ch : text) {
        const int value = value_of(ch);
        if (value < 0) {
            return {};
        }
        buffer = (buffer << 6) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
        }
    }
    return out;
}

std::string MakePasswordHash(std::string_view password) {
    const std::string salt = RandomHex(16);
    const std::string message = salt + std::string(password);
    return "sha256$" + salt + "$" + Sha256Hex(message);
}

bool VerifyPassword(std::string_view password, std::string_view stored) {
    const auto first = stored.find('$');
    if (first == std::string_view::npos) {
        return false;
    }
    const auto second = stored.find('$', first + 1);
    if (second == std::string_view::npos) {
        return false;
    }
    const std::string_view scheme = stored.substr(0, first);
    const std::string_view salt = stored.substr(first + 1, second - first - 1);
    const std::string_view expected = stored.substr(second + 1);
    if (scheme != "sha256" || salt.empty() || expected.size() != 64) {
        return false;
    }
    const std::string actual = Sha256Hex(std::string(salt) + std::string(password));
    return ConstantTimeEquals(actual, expected);
}

std::int64_t NowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

namespace {

std::string TrimAdminName(std::string text) {
    const auto is_space = [](unsigned char ch) {
        return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
    };
    while (!text.empty() && is_space(static_cast<unsigned char>(text.front()))) {
        text.erase(text.begin());
    }
    while (!text.empty() && is_space(static_cast<unsigned char>(text.back()))) {
        text.pop_back();
    }
    return text;
}

}  // namespace

std::vector<std::string> AdminUsernames() {
    const char* raw = std::getenv("DOUYIN_ADMIN_USERS");
    // BUG-6：安全默认——不配置就没有管理员，避免普通演示账号 user01 默认拿到
    // 审核后台权限。需要后台能力时显式设置 DOUYIN_ADMIN_USERS=userXX。
    const std::string list = (raw != nullptr && *raw != '\0') ? raw : "";
    std::vector<std::string> names;
    std::size_t begin = 0;
    while (begin <= list.size()) {
        const auto comma = list.find(',', begin);
        const auto stop = comma == std::string::npos ? list.size() : comma;
        std::string item = TrimAdminName(list.substr(begin, stop - begin));
        if (!item.empty()) {
            names.push_back(item);
        }
        if (comma == std::string::npos) {
            break;
        }
        begin = comma + 1;
    }
    return names;
}

bool IsAdminUsername(std::string_view username) {
    for (const std::string& name : AdminUsernames()) {
        if (name == username) {
            return true;
        }
    }
    return false;
}

}  // namespace douyin
