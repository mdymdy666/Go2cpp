/**
 * @file deflate_huffman.hpp
 * @brief 动态 Huffman（RFC 1951 BTYPE=10）码表构建：长度受限 canonical 码 +
 *        码长序列的 RLE 编码。
 *
 * @details 为什么需要它：固定 Huffman 的码长分布是按「英文文本」统计设计的，
 *   对本项目的结构化日志（大量数字、`status=`、`worker-` 等重复片段）并非最优；
 *   把实测符号频率反馈到码长上通常能省 15–25% 的输出位。这是压比 1.34×
 *   短板（只发固定 Huffman 块）的根因修复。
 *
 * 本文件只做纯计算，不接触位流：
 *   1. `BuildHuffmanCodes`：由频率数组构造**长度受限**（≤ max_bits）的
 *      canonical Huffman 码；超长时用 zlib 的 overflow 修复算法把叶子
 *      下移，保持 Kraft 和 = 1（否则解码端会判定为非法码表）。
 *   2. `RunLengthEncodeCodeLengths`：把码长序列压成 16/17/18 三种 RLE 记号，
 *      这是 DEFLATE 动态块头部的标准编码方式。
 *
 * @note 只被 `deflate_writer.hpp` 包含，不属于公开 API；无动态分配
 *       （全部数组按 RFC 上界开在栈上/调用方缓冲里）。
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace go2cpp::compress::detail {

/// RFC 1951 的字母表上界。
inline constexpr int kLitLenSymbolCount = 286;  ///< 0..285（含长度码）
inline constexpr int kDistSymbolCount = 30;     ///< 0..29
inline constexpr int kCodeLengthSymbolCount = 19;
inline constexpr int kMaxHuffmanBits = 15;      ///< 动态块码长上限
inline constexpr int kMaxCodeLengthBits = 7;    ///< 码长码的码长上限
inline constexpr int kMaxHuffmanNodes = 2 * 288;

/// 码长码在动态块头部里的发送顺序（RFC 1951 3.2.7）：先发短码长对应的符号。
inline constexpr int kCodeLengthOrder[kCodeLengthSymbolCount] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

/// 一个 Huffman 码：`code` 已按位流顺序反转（LSB-first 传输）。
struct HuffmanCode {
    std::uint32_t code{0};
    std::uint8_t bits{0};
};

/// 反转低 `bits` 位（DEFLATE 码字 MSB-first 定义、LSB-first 传输）。
inline std::uint32_t ReverseHuffmanBits(std::uint32_t value, int bits) noexcept {
    std::uint32_t reversed = 0;
    for (int index = 0; index < bits; ++index) {
        reversed = (reversed << 1U) | (value & 1U);
        value >>= 1U;
    }
    return reversed;
}

/**
 * @brief 由频率数组构建长度受限的 canonical Huffman 码。
 *
 * @param freq     符号频率（0 表示该符号不出现）；读取 `count` 项。
 * @param count    字母表大小（≤ 288）。
 * @param max_bits 允许的最大码长（15 用于 litlen/dist，7 用于码长码）。
 * @param codes    输出：下标为符号，写入反转后的码字与位长。
 * @return 参与编码的叶子数；出错（无法构造合法树）返回 0，调用方须回退。
 *
 * @note 只有 1 个符号时补一个 dummy 叶子：Kraft 和必须为 1，否则 zlib 等
 *       严格解码器会拒绝「incomplete code」。树构建用二叉堆（O(n log n)），
 *       每 32 KiB 块只调用 3 次，不构成压缩热路径瓶颈。
 */
inline int BuildHuffmanCodes(const std::uint32_t* freq, int count, int max_bits,
                             HuffmanCode* codes) noexcept {
    if (freq == nullptr || codes == nullptr || count <= 0 ||
        count > kLitLenSymbolCount || max_bits < 1 || max_bits > 15) {
        return 0;
    }
    // 1. 收集非零叶子；0 或 1 个叶子时补 dummy 保证树合法。
    std::array<std::uint64_t, kLitLenSymbolCount> weight{};
    std::array<int, 288> leaf{};
    std::array<int, 288> leaf_node{};
    int leaf_count = 0;
    for (int symbol = 0; symbol < count; ++symbol) {
        weight[static_cast<std::size_t>(symbol)] = freq[symbol];
        if (freq[symbol] != 0) {
            leaf[static_cast<std::size_t>(leaf_count++)] = symbol;
        }
    }
    if (leaf_count == 0) {
        // 全零频率：给符号 0 一个 1 位码（调用方通常不会走到这里）。
        codes[0] = HuffmanCode{0U, 1U};
        return 1;
    }
    if (leaf_count == 1) {
        const int dummy = (leaf[0] + 1) % count;
        weight[static_cast<std::size_t>(dummy)] = 1U;
        leaf[static_cast<std::size_t>(leaf_count++)] = dummy;
    }

    // 2. 二叉堆建树：叶子节点 = 符号下标，内部节点依次追加。
    std::array<std::uint64_t, kMaxHuffmanNodes> node_weight{};
    std::array<int, kMaxHuffmanNodes> parent{};
    std::array<int, kMaxHuffmanNodes> node_symbol{};
    parent.fill(-1);
    std::array<int, kMaxHuffmanNodes> heap{};
    int heap_size = 0;
    int node_count = 0;
    for (int index = 0; index < leaf_count; ++index) {
        const int id = node_count++;
        const int symbol = leaf[static_cast<std::size_t>(index)];
        leaf_node[static_cast<std::size_t>(symbol)] = id;
        node_weight[static_cast<std::size_t>(id)] =
            weight[static_cast<std::size_t>(symbol)];
        node_symbol[static_cast<std::size_t>(id)] = symbol;
        heap[static_cast<std::size_t>(heap_size++)] = id;
    }
    const auto heap_cmp = [&](int lhs, int rhs) {
        const std::uint64_t lw = node_weight[static_cast<std::size_t>(lhs)];
        const std::uint64_t rw = node_weight[static_cast<std::size_t>(rhs)];
        if (lw != rw) {
            return lw > rw;  // greater：小顶堆
        }
        return node_symbol[static_cast<std::size_t>(lhs)] >
               node_symbol[static_cast<std::size_t>(rhs)];
    };
    std::make_heap(heap.begin(), heap.begin() + heap_size, heap_cmp);
    while (heap_size > 1) {
        std::pop_heap(heap.begin(), heap.begin() + heap_size, heap_cmp);
        const int lhs = heap[static_cast<std::size_t>(--heap_size)];
        std::pop_heap(heap.begin(), heap.begin() + heap_size, heap_cmp);
        const int rhs = heap[static_cast<std::size_t>(--heap_size)];
        const int merged = node_count++;
        node_weight[static_cast<std::size_t>(merged)] =
            node_weight[static_cast<std::size_t>(lhs)] +
            node_weight[static_cast<std::size_t>(rhs)];
        node_symbol[static_cast<std::size_t>(merged)] = -1;
        parent[static_cast<std::size_t>(lhs)] = merged;
        parent[static_cast<std::size_t>(rhs)] = merged;
        heap[static_cast<std::size_t>(heap_size++)] = merged;
        std::push_heap(heap.begin(), heap.begin() + heap_size, heap_cmp);
    }
    const int root = heap[0];

    // 3. 叶子深度 = 码长；超过上限的**先截断到 max_bits** 并计入 overflow
    //    （zlib gen_bitlen 的做法：bl_count 只统计 1..max_bits，否则后面的
    //    修复会访问到负计数，产出 Kraft 和不完整的非法码表）。
    std::array<int, kMaxHuffmanNodes> bl_count{};
    int max_depth = 0;
    int overflow = 0;
    for (int index = 0; index < leaf_count; ++index) {
        const int symbol = leaf[static_cast<std::size_t>(index)];
        int depth = 0;
        for (int node = leaf_node[static_cast<std::size_t>(symbol)];
             node != root && parent[static_cast<std::size_t>(node)] >= 0;
             node = parent[static_cast<std::size_t>(node)]) {
            ++depth;
        }
        if (depth > max_bits) {
            depth = max_bits;
            ++overflow;
        }
        ++bl_count[static_cast<std::size_t>(depth)];
        max_depth = std::max(max_depth, depth);
    }
    if (max_depth == 0) {
        max_depth = 1;
        bl_count[1] = leaf_count;
    }

    // 4. 长度受限修复（zlib gen_bitlen）：把超长叶子下移，保持总叶子数与
    //    Kraft 和不变。每次循环净转移 2 个单位的容量。
    if (overflow > 0) {
        while (overflow > 0) {
            int bits = max_bits - 1;
            while (bits > 0 && bl_count[static_cast<std::size_t>(bits)] == 0) {
                --bits;
            }
            if (bits == 0) {
                return 0;  // 无法修复：让调用方回退到固定 Huffman。
            }
            --bl_count[static_cast<std::size_t>(bits)];
            bl_count[static_cast<std::size_t>(bits + 1)] += 2;
            --bl_count[static_cast<std::size_t>(max_bits)];
            overflow -= 2;
        }
    }

    // 5. Kraft 和校验：不完整的码表会被严格解码器判定为 corrupt，宁可返回
    //    失败让调用方回退到固定块，也绝不输出非法流。
    std::uint64_t kraft = 0;
    for (int bits = 1; bits <= max_bits; ++bits) {
        kraft += static_cast<std::uint64_t>(bl_count[static_cast<std::size_t>(bits)])
                 << (max_bits - bits);
    }
    if (kraft != (std::uint64_t{1} << max_bits)) {
        return 0;
    }

    // 6. 按「频率升序 → 码长从长到短」分配：低频符号得到长码，符合最优性直觉。
    std::array<int, 288> order = leaf;
    std::sort(order.begin(), order.begin() + leaf_count, [&](int lhs, int rhs) {
        if (weight[static_cast<std::size_t>(lhs)] !=
            weight[static_cast<std::size_t>(rhs)]) {
            return weight[static_cast<std::size_t>(lhs)] <
                   weight[static_cast<std::size_t>(rhs)];
        }
        return lhs < rhs;
    });
    std::array<int, 288> length{};
    length.fill(0);
    int used = 0;
    for (int bits = max_bits; bits >= 1; --bits) {
        for (int repeat = bl_count[static_cast<std::size_t>(bits)]; repeat > 0;
             --repeat) {
            if (used >= leaf_count) {
                break;
            }
            length[static_cast<std::size_t>(order[static_cast<std::size_t>(used++)])] =
                bits;
        }
    }
    if (used != leaf_count) {
        return 0;  // 修复后数目不一致：宁可不发动态块，也不发非法码表。
    }

    // 7. canonical 码：按码长递增、同长按符号升序分配连续码字。
    std::array<int, 16> next_code{};
    std::uint32_t code = 0;
    for (int bits = 1; bits <= max_bits; ++bits) {
        code = (code + static_cast<std::uint32_t>(bl_count[static_cast<std::size_t>(bits - 1)]))
               << 1U;
        next_code[static_cast<std::size_t>(bits)] = static_cast<int>(code);
    }
    for (int index = 0; index < leaf_count; ++index) {
        const int symbol = leaf[static_cast<std::size_t>(index)];
        const int bits = length[static_cast<std::size_t>(symbol)];
        if (bits == 0) {
            return 0;
        }
        const std::uint32_t assigned =
            static_cast<std::uint32_t>(next_code[static_cast<std::size_t>(bits)]++);
        codes[symbol] = HuffmanCode{ReverseHuffmanBits(assigned, bits),
                                    static_cast<std::uint8_t>(bits)};
    }
    return leaf_count;
}

/// 码长序列的 RLE 记号：`symbol` 为码长码符号（0..18），携带可选额外位。
struct CodeLengthItem {
    std::uint8_t symbol{0};
    std::uint8_t extra_bits{0};
    std::uint16_t extra_value{0};
};

/**
 * @brief 把码长序列压成 DEFLATE 规定的 16/17/18 RLE 记号。
 *
 * @param lengths  码长序列（litlen 段 + dist 段拼接）。
 * @param total    序列长度。
 * @param items    输出缓冲，容量至少 total（最坏情况逐字节展开）。
 * @param capacity 输出缓冲容量。
 * @return 写出的记号数；容量不足返回 -1。
 *
 * @note 规则：0 连续 3..10 → 17（+3 位），11..138 → 18（+7 位）；
 *       非零值重复 3..6 → 16（+2 位，重复前一个码长）。超过上限时分段。
 */
inline int RunLengthEncodeCodeLengths(const std::uint8_t* lengths, int total,
                                      CodeLengthItem* items, int capacity) noexcept {
    if (lengths == nullptr || items == nullptr || total < 0) {
        return -1;
    }
    int count = 0;
    int index = 0;
    const auto push = [&](std::uint8_t symbol, std::uint8_t extra_bits,
                          std::uint16_t extra_value) {
        if (count >= capacity) {
            return false;
        }
        items[count++] = CodeLengthItem{symbol, extra_bits, extra_value};
        return true;
    };
    while (index < total) {
        const std::uint8_t value = lengths[index];
        int run = 1;
        while (index + run < total && lengths[index + run] == value) {
            ++run;
        }
        index += run;
        if (value == 0) {
            while (run >= 11) {
                const int take = std::min(run, 138);
                if (!push(18, 7, static_cast<std::uint16_t>(take - 11))) {
                    return -1;
                }
                run -= take;
            }
            if (run >= 3) {
                if (!push(17, 3, static_cast<std::uint16_t>(run - 3))) {
                    return -1;
                }
                run = 0;
            }
            while (run > 0) {
                if (!push(0, 0, 0)) {
                    return -1;
                }
                --run;
            }
        } else {
            if (!push(value, 0, 0)) {
                return -1;
            }
            --run;
            while (run >= 3) {
                const int take = std::min(run, 6);
                if (!push(16, 2, static_cast<std::uint16_t>(take - 3))) {
                    return -1;
                }
                run -= take;
            }
            while (run > 0) {
                if (!push(value, 0, 0)) {
                    return -1;
                }
                --run;
            }
        }
    }
    return count;
}

} // namespace go2cpp::compress::detail
