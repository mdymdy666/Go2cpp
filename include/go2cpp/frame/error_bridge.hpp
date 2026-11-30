#pragma once

/**
 * @file error_bridge.hpp
 * @brief `frame::Error`（值类型）→ `go2cpp::error::ErrorPtr`（统一错误接口）的桥接层。
 *
 * @details 帧层刻意保持「零依赖字节层」：`frame_codec.hpp` 只依赖标准库，
 *          `Error` 是不带 vptr 的值类型（`ErrorCode` + `std::string`），
 *          每次失败不产生堆分配。但上层模块（RPC / Tunnel）统一用
 *          `go2cpp::error::ErrorPtr` 传播错误，需要把帧层错误并入该体系。
 *
 *          本文件是**兼容层**：不改 `frame::Error` 的类型与语义，不改任何
 *          调用点，只在两者之间提供一个 `inline` 转换函数。只有需要跨体系
 *          传播错误的 TU 才 include 本文件，帧层自身的依赖面不变（这也是
 *          转换函数放在独立头文件、而不是塞进 `frame_codec.hpp` 的原因）。
 *
 *          **生产消费者：0（截至 2026-11-30）**。`src/rpc`、`src/tunnel` 目前
 *          都直接消费 `frame::Error`，`src/` 内没有任何 `ToErrorPtr` 调用；
 *          唯一的调用点在 `tests/frame/test_frame_codec.cpp`。因此本桥接属于
 *          **未被生产验证的设计预留层**，不要把它当成「唯一错误入口」；
 *          在出现首个生产调用点之前，改映射规则只需要跑 frame 单测。
 *
 * ## 有损转换的边界（重要）
 *
 * `frame::ErrorCode`（9 个值，其中 `kNone` 是成功）与
 * `go2cpp::error::ErrorCode`（24 个内置码，`kOk=0` … `kPlatformUnsupported=23`）
 * 不是一一对应关系，因此本桥接按**语义最近**映射，并保证**原始码名不丢**：
 * 生成的消息形如 `frame(kChecksumMismatch): checksum 0x1a2b3c4d != 0x5e6f7a8b`，
 * 调用方既能从 `Code()` 拿到统一码做程序化判断，也能从 `Message()` 读回
 * 帧层的原始码名与原文。这是对旧写法 `go2cpp::NewError(err.message)`
 * （只留文本、丢掉错误码）的修正。
 *
 * 三类「畸形帧」刻意细分：magic / version 归 `kFormatError`（协议不识别的
 * 字节流），校验和不匹配归 `kCorruption`（字节流本身被破坏）——后者与
 * `error::ErrorCode::kCorruption` 的既有定义（「校验和不符、截断、非法编码」）
 * 逐字吻合，比笼统的 `kUnknown` 更有价值。逐条理由见下方映射函数的注释。
 *
 * @author go2cpp contributors
 * @date 2026-11-10
 * @copyright MIT License
 */

#include "go2cpp/error/error.hpp"
#include "go2cpp/frame/frame_codec.hpp"

#include <string>
#include <utility>

namespace go2cpp::frame {
namespace detail {

/**
 * @brief `frame::ErrorCode` → 稳定短名（编译期表，与 `ErrorCodeName()` 同义）。
 *
 * @details 不直接调用 `ErrorCodeName()` 的原因：它声明在 `frame_codec.hpp`、
 *          定义在 `src/frame/frame_codec.cpp`，在 header 里调用会让本桥接
 *          引入对 `go2cpp_frame` 的链接依赖，破坏 header-only 定位。
 *
 * @param code [in] 帧层错误码；任意枚举值（含越界强转值）。
 * @return 不带空格的稳定短名，静态存储期，**不**需要调用方释放；
 *         越界值返回 `"UNKNOWN"`。
 */
constexpr const char* BridgeCodeName(ErrorCode code) noexcept {
    // 刻意不写 default：将来给 frame::ErrorCode 新增枚举值时，-Wswitch 会让
    // 这里编译失败（本项目开 -Werror），强制同步更新映射，避免静默漏码。
    switch (code) {
        case ErrorCode::kNone:
            return "kNone";
        case ErrorCode::kInvalidArgument:
            return "kInvalidArgument";
        case ErrorCode::kInvalidSpec:
            return "kInvalidSpec";
        case ErrorCode::kPayloadTooLarge:
            return "kPayloadTooLarge";
        case ErrorCode::kLengthExceeded:
            return "kLengthExceeded";
        case ErrorCode::kBadMagic:
            return "kBadMagic";
        case ErrorCode::kBadVersion:
            return "kBadVersion";
        case ErrorCode::kChecksumMismatch:
            return "kChecksumMismatch";
        case ErrorCode::kOutOfMemory:
            return "kOutOfMemory";
    }
    return "UNKNOWN";
}

/**
 * @brief `frame::ErrorCode` → `go2cpp::error::ErrorCode`（语义最近映射）。
 *
 * @param code [in] 帧层错误码；任意枚举值。
 * @return 统一错误码；越界值返回 `kUnknown`（消息里仍保留原始码名）。
 */
constexpr go2cpp::error::ErrorCode BridgeErrorCode(ErrorCode code) noexcept {
    switch (code) {
        // 成功：error 体系里 kOk 与「空 ErrorPtr」同义。
        case ErrorCode::kNone:
            return go2cpp::error::ErrorCode::kOk;
        // 调用方给的配置/出参非法 —— 重试无用，必须改调用。
        case ErrorCode::kInvalidArgument:
        case ErrorCode::kInvalidSpec:
            return go2cpp::error::ErrorCode::kInvalidArgument;
        // 长度约束被违反（载荷过大 / 帧头声明长度过大）—— 属于取值越界，
        // 不是系统资源耗尽：此刻**没有**发生分配失败，调用方应改小数据。
        case ErrorCode::kPayloadTooLarge:
        case ErrorCode::kLengthExceeded:
            return go2cpp::error::ErrorCode::kOutOfRange;
        // 字节流不构成「本协议的一帧」—— 协议识别失败，按格式错误归类。
        case ErrorCode::kBadMagic:
        case ErrorCode::kBadVersion:
            return go2cpp::error::ErrorCode::kFormatError;
        // 校验和不符 = 内容被破坏（截断/翻转/篡改），与 kCorruption 定义吻合。
        case ErrorCode::kChecksumMismatch:
            return go2cpp::error::ErrorCode::kCorruption;
        // 缓冲分配失败 —— 真正的资源耗尽。
        case ErrorCode::kOutOfMemory:
            return go2cpp::error::ErrorCode::kResourceExhausted;
    }
    return go2cpp::error::ErrorCode::kUnknown;
}

}  // namespace detail

/**
 * @brief 把帧层的值类型错误转成统一错误接口，供上层按统一码分支处理。
 *
 * @param err [in] 帧层错误（`ErrorCode` + 面向人的文本）；**借用**，只读，
 *            函数内复制所需文本，返回后 `err` 可任意修改/销毁。
 *
 * @return
 * - `err.Ok()`（`kNone`）：返回**空指针**——`go2cpp::error` 体系里空 `ErrorPtr`
 *   即 `kOk`（见 `Code()` 约定），为「成功」分配一个堆对象没有意义；
 *   调用方用 `if (ptr)` / `if (!ptr)` 判断失败即可；
 * - 其余：**非空** `ErrorPtr`，`Code()` 为映射后的统一码，`Message()` 形如
 *   `"frame(<原始码名>): <原文>"`，**原始码名与原文都可读回**——调用方
 *   必须按统一码分支处理，需要帧层细节时解析 `Message()` 前缀或直接用
 *   `err.code`（转换前判断更可靠）。
 *
 * @note **有损**：`frame::ErrorCode` 的 9 个值映射到 8 个统一码（多对一，
 *       理由见 `detail::BridgeErrorCode()` 的逐条注释）。若调用方需要区分
 *       `kBadMagic` 与 `kBadVersion`，必须在转换前看 `err.code`，
 *       不能只依赖统一码。
 *
 * ## 定位
 * 本函数是帧层错误并入 `go2cpp::error` 体系的**唯一入口**，不改变帧层的
 * 值语义与零分配定位。写错了的后果：错误分类失真会让上层误判可重试性
 * （如把 `kOutOfMemory` 当参数错误），进而漏掉重连或盲目重试。
 *
 * ## 步骤
 * step1. `kNone` 直接返回空指针，且不分配任何对象；
 * step2. 先取原始码名（编译期表），拼出 `frame(<码名>): <原文>`，
 *        保证丢失统一码精度的场景下信息仍可回溯；
 * step3. 用映射表取统一码，`NewError` 生成不可变错误节点。
 *
 * ## 并发/失败语义
 * - 调用约束：无状态，可在任意线程并发调用（只读入参）；
 * - 原子性：无共享状态；内部分配一次字符串 + 一个错误节点；
 * - 失败语义：不吞异常——内存不足时 `std::bad_alloc` 由调用方处理
 *   （与本体系其它 `NewError` 调用一致）；
 * - 不变量：返回非空指针时 `Code() != kOk`；返回空指针时入参必然 `Ok()`。
 */
inline go2cpp::error::ErrorPtr ToErrorPtr(const Error& err) {
    // step1: 成功不建对象——error 体系用空指针表达 kOk。
    if (err.Ok()) {
        return nullptr;
    }

    // step2: 保留原始码名，杜绝「只剩一句文本」的信息丢失。
    std::string message("frame(");
    message.append(detail::BridgeCodeName(err.code));
    message.append("): ");
    message.append(err.message);

    // step3: 映射为统一码后交给不可变错误节点。
    return go2cpp::error::NewError(std::move(message),
                                   detail::BridgeErrorCode(err.code));
}

}  // namespace go2cpp::frame
