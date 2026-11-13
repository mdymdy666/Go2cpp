/**
 * @file context.hpp
 * @brief Context 与 DoneSignal：取消传播的基础设施。
 *
 * ## 模块定位
 *
 * `Context` 是 Go 里 `context.Context` 的对应物，解决的是**"一个任务链条上的
 * 所有等待方如何同时被叫停"**：超时、显式取消、上游失败，都需要沿着调用链
 * 传播到所有正在等待的 Fiber。
 *
 * 它位于**同步原语之上、业务代码之下**：不参与调度决策，但它的 `Done()`
 * 信号会被 `Future`、`Channel`、`Timer` 等设施用来注册唤醒回调。
 *
 * ## 本文件定义什么
 *
 * - `Context`：不可变的取消树节点（WithCancel / WithTimeout / WithDeadline
 *   派生出子节点，父取消会级联到全部子节点）；
 * - `DoneSignal`：完成信号，支持注册回调（`AddCallback`）与批量通知。
 *   这是 Fiber 等待取消的挂载点；
 * - 一组取消原因错误（`CanceledError` / `DeadlineExceededError`），
 *   比较时按错误身份而非文本，避免把不同来源的取消混为一谈。
 *
 * ## 一个容易踩的点
 *
 * `DoneSignal` 的回调在**通知线程**上同步执行，所以回调里不能做阻塞操作 ——
 * 典型写法是在回调里只 `Notify()` 一个等待原语，把真正的处理留给被唤醒方。
 */
#pragma once

#include "go2cpp/error.hpp"

#include <any>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace go2cpp
{

    class Context;
    using ContextPtr = std::shared_ptr<Context>;
    using ContextTimePoint = std::chrono::steady_clock::time_point;
    using ContextDuration = std::chrono::steady_clock::duration;
    using CancelFunc = std::function<void()>;
    using CancelCauseFunc = std::function<void(ErrorPtr)>;

    namespace detail
    {
        struct DoneSignalAccess;
        struct ContextBlock;
        struct ContextFactory;
    }

    /**
     * 只关闭一次、可复制的完成通知。
     *
     * 依赖：内部共享状态和 ParkingCondition；Context 以它表示 Done 信号。
     * 对上层提供等待、截止时间等待及一次性回调注册，复制对象共享同一
     * 信号状态；回调始终在信号锁外执行。
     */
    class DoneSignal
    {
    public:
        using CallbackId = std::uint64_t;

        struct State;

        /** @brief 创建未完成的通知信号。 */
        DoneSignal();
        // 拷贝会把「借用」状态提升为持有：副本自己撑住 Context 所在块，
        // 因此 ctx->Done() 的副本可以在 Context 句柄销毁后继续安全使用
        // （Context 内部的 m_done 保持借用、不持有，避免自引用环）。
        DoneSignal(const DoneSignal &other) noexcept;
        /// @brief 赋值运算符：复制/移动内部状态。
        DoneSignal &operator=(const DoneSignal &other) noexcept;
        DoneSignal(DoneSignal &&) noexcept = default;
        DoneSignal &operator=(DoneSignal &&) noexcept = default;
        /** @brief 释放信号状态。 */
        ~DoneSignal();

        // 无限等待信号关闭。
        /** @brief 无限等待信号完成。 */
        void Wait() const;
        // 最多等待 timeout；返回 true 表示已经关闭。
        /** @brief 等待相对时长。@return 已完成返回 true。
         * @param timeout [in] 相对等待时长（ContextDuration，纳秒精度）；<=0 表示不等待、只做一次状态检查。
         */
        bool WaitFor(ContextDuration timeout) const;
        // 等待到单调时钟 deadline；返回 true 表示已经关闭。
        /** @brief 等待到绝对截止时间。@return 已完成返回 true。
         * @param deadline [in] 绝对截止时刻（steady_clock 时间轴）；已过期时立即返回当前状态。
         */
        bool WaitUntil(ContextTimePoint deadline) const;
        // 查询信号是否已关闭，不阻塞。
        /** @brief 返回信号是否已经完成。
         *  @details 快路径：只做一次 acquire 原子读，不取 State::mutex。
         *           m_done_flag 指向 State::done，生命周期由 m_state 保证；
         *           复制 DoneSignal 会一并复制该指针，因此副本观察同一信号。
         * @return true 表示信号已完成，等待者可直接返回；false 仅是当前快照，之后仍可能完成。
         */
        bool IsDone() const noexcept
        {
            return m_done_flag->load(std::memory_order_acquire);
        }

        /// @brief 等待。
        bool wait_for(ContextDuration timeout) const { return WaitFor(timeout); }
        /// @brief 等待。
        bool wait_until(ContextTimePoint deadline) const { return WaitUntil(deadline); }
        /// @brief 判断 done。
        bool is_done() const noexcept { return IsDone(); }

        // 注册最多执行一次且在信号锁外调用的回调。若回调捕获了自身的最后
        // owner，应先调用 RemoveCallback；信号无法推断回调的对象所有权。
        /** @brief 添加完成回调并返回回调 ID。
         * @param callback [in] 完成时调用的回调；不得为空，所有权移交给信号，至多执行一次。
         * @return 回调 ID（>0）；调用方需用它 RemoveCallback 注销；返回 0 表示回调为空或信号已完成、回调已同步执行。
         */
        CallbackId AddCallback(std::function<void()> callback) const;
        /** @brief 删除指定完成回调。
         * @param id [in] AddCallback 返回的回调 ID；0 或未知 ID 为无操作，可在任意线程调用。
         */
        void RemoveCallback(CallbackId id) const;

    private:
        // 借用标签：状态由外部所有者（Context::State）持有，本句柄不参与
        // 所有权、不分配任何内存。Context 用它零成本暴露内嵌的完成信号。
        struct BorrowTag final
        {
        };

        // 借用构造：只允许状态所有者（Context / Context::State）使用。
        // state 必须存活到本句柄（及其全部副本）销毁为止；由所有者保证。
        DoneSignal(BorrowTag, State *state) noexcept;

        // 统一访问器：拥有模式解引用 m_state，借用模式解引用 m_borrowed。
        State &state() const noexcept;

        // 通知的内部状态，多份 DoneSignal 句柄共享同一份。
        // - 保护：State::mutex（见 .cpp）；本句柄自身无锁。
        // - 不变式：拥有模式下非空；借用模式下为空，改由 m_borrowed 指出状态。
        // - 复制语义：默认复制三个成员，副本因此与源指向同一份状态。
        std::shared_ptr<State> m_state;

        // 借用模式的状态指针。Context::State 内嵌完成状态后，Context 的
        // Done() 只需一个裸指针，不再为每个 Context 额外分配一份状态。
        // - 保护：指针构造后不变；指向的对象由所有者（Context::State）维持。
        // - 不变式：与 m_state 互斥使用；任一时刻只有一个非空。
        State *m_borrowed{nullptr};

        // 借用副本的保活句柄：指向 Context 所在块（由 weak 提升而来）。
        // - 只有「拷贝了借用句柄」的副本才非空；Context 内部的 m_done 恒为空，
        //   否则 Context 会持有自己的控制块，引用计数永远不归零。
        // - 保护：指针本身构造后不变；提升只在拷贝/赋值时发生一次。
        std::shared_ptr<void> m_owner;

        // 无锁完成标志的地址，等于 &state().done。**不是**独立存储：它只是
        // 让头文件内联的 IsDone() 不必接触不完整类型 State。
        // - 保护：指针本身构造后不变；*m_done_flag 是 atomic<bool>。
        // - 不变式：只要状态存活就有效；复制/赋值必须与状态一起复制。
        std::atomic<bool> *m_done_flag{nullptr};

        CallbackId AddCallbackImpl(std::function<void()> callback,
                                   bool internal) const;
        void Signal() const noexcept;
        friend class Context;
        friend struct detail::DoneSignalAccess;
    };

    /**
     * Context 的类型化身份键。复制键保持同一身份，不同键不会碰撞。
     * 依赖：shared_ptr 锚点维持键身份；Context 通过 Identity 查找值。
     * 对上层提供类型安全的 Value 查询，Name 仅用于调试元数据。
     */
    template <typename T>
    class ContextKey
    {
    public:
        /** @brief 创建匿名类型安全键。 */
        ContextKey();
        /** @brief 创建带诊断名称的类型安全键。 */
        explicit ContextKey(std::string name);

        /** @brief 返回键名。
         * @return 键名常量引用（仅诊断用）；生命周期与 ContextKey 相同，键销毁后不得继续持有。
         */
        const std::string &Name() const noexcept { return m_name; }
        /** @brief 返回键的身份地址。
         * @return 键身份指针；只可用于相等比较、不可解引用；不同键必然不同，副本共享同一身份。
         */
        const void *Identity() const noexcept { return m_token.get(); }
        // Context 节点在类型化值存在期间保留此锚点，避免分配器复用地址让
        // 后续键发生碰撞。
        std::shared_ptr<const std::uint64_t> Anchor() const noexcept
        {
            return m_token;
        }

    private:
        // 键的身份载体。**身份取的是这个堆对象的地址**（Identity() 返回
        // m_token.get()），而不是它保存的数值——数值只是用 this 填充的占位。
        // - 保护：无锁。构造后 m_token 不再改变（const），拷贝共享同一对象。
        // - 不变式：只要本键存活，该堆地址就被占用，因此不会被分配器复用给
        //   别的键；不同 ContextKey 实例必然拿到不同地址，故身份永不碰撞。
        //   Context 侧另存一份锚点（typed_key_anchors）把这一保证延伸到
        //   "值仍然存在"的整个期间。
        std::shared_ptr<const std::uint64_t> m_token;

        // 仅用于诊断与日志的键名。**不参与身份匹配**——类型化查询只比较
        // m_token.get()，否则父链中同名的无关键会互相命中。
        std::string m_name;
    };

    /**
     * 可取消的父子上下文。
     *
     * 依赖：DoneSignal 负责通知，Error 表示取消原因，steady_clock 提供截止
     * 时间，ContextRollback 可把临时子上下文和局部补偿动作绑定。
     * 对上层提供 Background/TODO、WithCancel、WithDeadline、WithTimeout、
     * WithValue、Done/Err/Cause/Value。Context 只管理取消树和值的生命周期，
     * 不拥有 Scheduler、Fiber 或用户资源；取消是幂等的，子节点只能从父节点
     * 继承取消而不能反向取消父节点。
     */
    class Context final
    {
    public:
        using Clock = std::chrono::steady_clock;
        using NowFunction = std::function<ContextTimePoint()>;
        struct State;

        // 返回永不自动取消的根上下文；Background 用于正式运行，TODO 用于
        // 尚未确定父级的占位。
        /** @brief 创建永不取消的根 Context。
         * @return 永不自动取消的根 Context；非空、可跨线程共享，用于正式运行。
         */
        static ContextPtr Background();
        /** @brief 创建用于占位的根 Context。
         * @return 占位根 Context；非空，语义同 Background，用于父级尚未确定的场景。
         */
        static ContextPtr TODO();

        /** @brief 创建可取消子 Context 和取消函数。
         * @param parent [in] 父 Context；必须非空，子节点只继承父的取消、不能反向取消父。
         * @return {子 Context, 取消函数}；子 Context 非空，取消函数幂等可重复调用。
         */
        static std::pair<ContextPtr, CancelFunc> WithCancel(const ContextPtr &parent);
        /** @brief 创建支持 Cause 的可取消子 Context。
         * @param parent [in] 父 Context；必须非空。
         * @return {子 Context, 带原因取消函数}；取消原因可由子 Context 的 Cause() 读取。
         */
        static std::pair<ContextPtr, CancelCauseFunc> WithCancelCause(
            const ContextPtr &parent);
        /** @brief 创建带绝对截止时间的子 Context。
         * @param parent [in] 父 Context；必须非空。
         * @param deadline [in] 绝对截止时刻；早于当前时刻时子 Context 立即到期。
         * @return {子 Context, 取消函数}；到期或手动取消都会唤醒 Done() 的等待者。
         */
        static std::pair<ContextPtr, CancelFunc> WithDeadline(
            const ContextPtr &parent, ContextTimePoint deadline);
        /** @brief 创建带相对超时的子 Context。
         * @param parent [in] 父 Context；必须非空。
         * @param timeout [in] 相对超时（ContextDuration）；<=0 时子 Context 立即到期。
         * @return {子 Context, 取消函数}；调用取消函数可提前终止超时。
         */
        static std::pair<ContextPtr, CancelFunc> WithTimeout(
            const ContextPtr &parent, ContextDuration timeout);

        /** @brief 创建携带类型安全值的子 Context。
         * @param parent [in] 父 Context；必须非空。
         * @param key [in] 类型化键；必须比返回的 Context 存活更久（Context 内部借用其身份锚点）。
         * @param value [in] 值；按值复制进子 Context，之后修改原值不影响已存入的值。
         * @return 携带该键值的新子 Context；非空，同一键重复设置时覆盖旧值。
         */
        template <typename T>
        static ContextPtr WithValue(const ContextPtr &parent,
                                    const ContextKey<T> &key, T value)
        {
            return MakeValueContext(parent, key.Identity(), key.Name(),
                                    key.Anchor(),
                                    std::any(std::move(value)));
        }

        // 字符串键用于动态转译代码；优先使用类型化键，因为其身份不会意外
        // 与父链中的其他键碰撞。
        /// @brief 按 Value 取得关联对象。
        static ContextPtr WithValue(const ContextPtr &parent, std::string key,
                                    std::any value);

        // 返回只读 Done 信号；取消发生后所有等待者都会被唤醒。
        /** @brief 返回取消完成通知信号。
         * @return 完成信号常量引用；生命周期与 Context 相同，取消后所有等待者被唤醒。
         */
        const DoneSignal &Done() const noexcept { return m_done; }
        /** @brief 返回可供内部注册回调的完成信号。 */
        DoneSignal &Done() noexcept { return m_done; }
        // 查询是否已取消；返回值是当前快照。
        /** @brief 返回 Context 是否已取消或到期。@details 无锁原子读。
         * @return true 表示已取消或到期（无锁原子读）；返回值是当前快照，之后仍可能变为 true。
         */
        bool IsDone() const noexcept { return m_done.IsDone(); }
        // 返回标准取消错误；未取消时返回空。
        /** @brief 返回标准 Canceled/DeadlineExceeded 错误。
         * @return Canceled/DeadlineExceeded 错误；未取消时返回空指针，调用方需按空判分支。
         */
        ErrorPtr Err() const;
        // 返回最初取消原因；未取消时返回空。
        /** @brief 返回取消时记录的原始 Cause。
         * @return 取消时记录的原始原因；未取消或未记录原因时返回空。
         */
        ErrorPtr Cause() const;
        // 返回截止时间；没有截止时间时为空。
        /** @brief 返回截止时间；没有截止时间时返回空值。
         *  @details 截止时间在 Context 发布后不再改变，故直接读不可变缓存，
         *           不再为每次查询取 State::mutex。
         * @return 绝对截止时刻；未设置截止时间时为 std::nullopt。
         */
        std::optional<ContextTimePoint> Deadline() const { return m_deadline; }
        // 查询是否设置了截止时间。
        /** @brief 判断 Context 是否设置了截止时间。
         * @return true 表示设置了截止时间（包括已经过期的截止时间）。
         */
        bool HasDeadline() const noexcept { return m_deadline.has_value(); }

        /** @brief 使用字符串键查询类型擦除值。
         * @param key [in] 字符串键；不存在时返回空 std::any，不抛异常。
         * @return 类型擦除值；未找到时为空，调用方需先 has_value() 再取。
         */
        std::any Value(const std::string &key) const;

        template <typename T>
        std::optional<T> Value(const ContextKey<T> &key) const
        {
            // 类型化查询只比较 Identity；字符串名称只是元数据，不能让无关
            // 的键在父链中发生碰撞。
            const std::any value = LookupValue(key.Identity(), {});
            if (!value.has_value())
            {
                return std::nullopt;
            }
            const auto *converted = std::any_cast<T>(&value);
            if (converted == nullptr)
            {
                return std::nullopt;
            }
            return *converted;
        }

        // 取消操作幂等；cause 为空时映射为 CanceledError()。
        // 幂等取消当前上下文及其子树；cause 为空时使用 CanceledError。
        /** @brief 取消当前 Context 并向全部子节点传播。
         * @param cause [in] 取消原因；可为空（默认 CanceledError()）。仅第一次取消生效，重复调用幂等。
         */
        void Cancel(ErrorPtr cause = {});
        // 以 DeadlineExceededError 取消当前上下文及其子树。
        /** @brief 以 DeadlineExceeded 原因取消当前 Context。 */
        void CancelDeadline();

        // 测试和嵌入方可以注入单调时钟以创建超时；已经创建的定时器仍保留
        // 原先计算出的截止时间。
        /** @brief 注入测试时钟函数。
         * @param now [in] 时钟函数；传入空函数对象恢复默认 steady_clock；仅测试注入用，不改变已创建定时器的截止时间。
         */
        static void SetNowFunctionForTesting(NowFunction now);
        /** @brief 恢复默认 steady_clock。 */
        static void ResetNowFunctionForTesting();
        /** @brief 读取当前上下文时钟。
         * @return 当前上下文时钟时刻；默认 steady_clock::now()，测试注入后返回注入值。
         */
        static ContextTimePoint Now();

    private:
        // state 指向本 Context 所属的共享块内状态；生命周期由 ContextPtr
        // 持有的块控制块保证（Context 与 State 同块，见 context.cpp）。
        explicit Context(State *state);
        // 把内嵌完成状态包装成借用型 DoneSignal（状态类型不完整，故放 .cpp）。
        static DoneSignal MakeBorrowedDone(DoneSignal::State *state);
        // 返回与 State 共享同一控制块的句柄，供取消函数/父链/timer 保活。
        std::shared_ptr<State> StateHandle() const;
        static ContextPtr MakeChild(const ContextPtr &parent);
        static ContextPtr MakeValueContext(const ContextPtr &parent,
                                           const void *token,
                                           const std::string &name,
                                           std::shared_ptr<const std::uint64_t>
                                               token_anchor,
                                           std::any value);
        std::any LookupValue(const void *token, const std::string &name) const;
        DoneSignal::CallbackId AddBeforeDoneCallback(
            std::function<void()> callback);
        void RemoveBeforeDoneCallback(DoneSignal::CallbackId id) const noexcept;

        // 取消树的节点状态，与 Context 对象位于同一块分配（单次分配方案）。
        // - 保护：State 自带 mutex（见 .cpp 中 State 定义），本指针本身只读。
        // - 不变式：非空、构造后不改指；Context 与 State 同属 ContextBlock，
        //   只要还有任一 ContextPtr / CancelFunc 存活，块就存活，指针即有效。
        // - 为什么是裸指针：若这里持有 shared_ptr，就会形成
        //   "Context -> 控制块 -> ContextBlock -> Context" 的自引用环，
        //   引用计数永远不归零；同块布局让裸指针天然获得生命周期保证。
        State *m_state;

        // **镜像成员**：值是 m_state->done 的拷贝。DoneSignal 复制时共享内部
        // State，所以它与 m_state->done 实际是同一个信号，不会出现两份状态。
        // - 存在理由：State 是 .cpp 内的不完整类型，头文件无法写出
        //   "const DoneSignal&" 的返回；这里放一份完整类型成员，让 Done()
        //   能在头文件内联返回引用。
        // - 不变式：必须与 m_state 同步构造（见 Context 构造函数初始化列表），
        //   且此后再不重新赋值。
        DoneSignal m_done;

        // **不可变缓存**：创建时从 State 继承、WithDeadline 在返回前覆盖。
        // - 保护：只在 Context 尚未发布给其他线程时写入（构造函数 / WithDeadline
        //   返回前），发布后只读，因此 Deadline()/HasDeadline() 无需加锁。
        // - 不变式：与 m_state->deadline 保持一致；State 侧的值仍用于派生子节点。
        std::optional<ContextTimePoint> m_deadline;

        friend ContextPtr Background();
        friend ContextPtr TODO();
        friend std::pair<ContextPtr, CancelFunc> WithCancel(const ContextPtr &);
        friend std::pair<ContextPtr, CancelCauseFunc> WithCancelCause(
            const ContextPtr &);
        friend std::pair<ContextPtr, CancelFunc> WithDeadline(
            const ContextPtr &, ContextTimePoint);
        friend std::pair<ContextPtr, CancelFunc> WithTimeout(const ContextPtr &,
                                                             ContextDuration);
        friend class ContextRollback;
        friend struct detail::ContextFactory;
    };

    // ContextRollback 把一个临时子 Context 和一组局部补偿动作绑定在一起。
    // 它只回滚尚未提交的本地状态，不恢复父 Context，也不跳过 C++ 析构函数。
    class ContextRollback final
    {
        struct State;

    public:
        enum class Status
        {
            kActive,
            kRollingBack,
            kCommitted,
            kRolledBack,
            kFailed,
        };

        using UndoAction = std::function<void()>;

        /**
         * @brief 可接收回滚原因的补偿动作。
         * @details cause 是触发本次回滚的原因：显式 Rollback(cause) 时为该 cause；
         *          父级取消或 deadline 到期触发的自动回滚时为 nullptr（原因可从
         *          context()->Err() 取得）；RollbackTo() 局部回滚与析构回滚时
         *          同样为 nullptr。
         */
        using UndoActionWithCause = std::function<void(const ErrorPtr &cause)>;

        class Savepoint final
        {
        public:
            Savepoint() = default;

            /// @brief 返回是否有效。
            bool valid() const noexcept;

        private:
            std::weak_ptr<State> m_state;
            std::size_t m_depth{0};
            std::uint64_t m_generation{0};

            friend class ContextRollback;
        };

        // rollback_on_cancel 为 true 时，child Context 被父级取消或 deadline
        // 取消后，尚未提交的 undo 会在 child Done 已线性化后由触发取消的
        // 线程执行；普通 Done 观察回调会在内部 undo 之后运行。
        // parent 只在构造期用于派生 child，按 const 引用传入避免一次
        // shared_ptr 拷贝（调用方随后仍可正常释放自己的句柄）。
        explicit ContextRollback(const ContextPtr &parent,
                                 bool rollback_on_cancel = true);
        ~ContextRollback() noexcept;

        ContextRollback(const ContextRollback &) = delete;
        ContextRollback &operator=(const ContextRollback &) = delete;
        ContextRollback(ContextRollback &&other) noexcept;
        /// @brief 赋值运算符：复制/移动内部状态。
        ContextRollback &operator=(ContextRollback &&other) noexcept;

        /// @brief 返回上下文对象。
        ContextPtr context() const noexcept { return m_context; }

        // 成功返回 true。动作应幂等、短小、非阻塞，最好声明为 noexcept。
        // reason 可选；失败时写入可读原因（动作为空 / 事务已结束 /
        // child Context 已被取消而转入回滚）。
        /// @brief 记录一次 Undo。
        bool RecordUndo(UndoAction action, std::string *reason = nullptr);
        /// @brief 返回是否记录回滚动作。
        bool record_undo(UndoAction action, std::string *reason = nullptr)
        {
            return RecordUndo(std::move(action), reason);
        }

        /**
         * @brief 登记一个会在回滚时收到「回滚原因」的补偿动作。
         * @details 语义与 RecordUndo 完全一致，唯一区别是执行时会把本次回滚的
         *          原因作为参数传入，便于按超时/取消/业务失败做不同处置。
         *          两种动作共用同一条 LIFO 队列，可以混用。
         * @param action [in] 补偿动作；所有权移交给事务，回滚时按 LIFO 以本次回滚原因调用。
         * @param reason [out] 可为 nullptr；失败时写入可读原因，成功时不修改。
         * @return true 表示登记成功；false 表示事务已结束或 child Context 已取消转入回滚。
         */
        bool RecordUndoWithCause(UndoActionWithCause action,
                                 std::string *reason = nullptr);
        /// @brief 返回是否记录带原因的回滚。
        bool record_undo_with_cause(UndoActionWithCause action,
                                    std::string *reason = nullptr)
        {
            return RecordUndoWithCause(std::move(action), reason);
        }

        /// @brief 把当前状态记录为一个回滚保存点。
        Savepoint Mark() const noexcept;
        /// @brief 保存。
        Savepoint savepoint() const noexcept { return Mark(); }

        // 只撤销 mark 之后登记的动作，事务通常仍保持 active；并发完整回滚
        // 或取消可能把请求升级为完整回滚。一次成功的局部回滚会使已有
        // Savepoint 全部失效，调用方应重新创建令牌。
        /// @brief 回滚。
        bool RollbackTo(const Savepoint &mark) noexcept;
        /// @brief 回滚。
        bool rollback_to(const Savepoint &mark) noexcept
        {
            return RollbackTo(mark);
        }

        // 显式回滚会取消 child Context，并按 LIFO 执行全部剩余动作。
        // 已经完成回滚时重复调用仍返回 true；已提交则返回 false。
        bool Rollback(ErrorPtr cause = {}) noexcept;
        /// @brief 回滚本次提交。
        bool rollback(ErrorPtr cause = {}) noexcept
        {
            return Rollback(std::move(cause));
        }

        // 提交只丢弃 undo，不取消 child Context；调用方可以继续把 context()
        // 交给下游。提交和回滚竞争时，以先完成状态转换者为准。
        /// @brief 提交。
        bool Commit() noexcept;
        /// @brief 提交。
        bool commit() noexcept { return Commit(); }

        /// @brief 返回状态码。
        Status status() const noexcept;
        /// @brief 返回是否活跃。
        bool active() const noexcept;

        /** @brief 返回尚未执行（或被领取执行）的补偿动作数量。
         * @return 尚未执行（或被领取执行）的补偿动作数量；无锁快照，仅用于诊断。
         */
        std::size_t pending_undo_count() const noexcept;
        /**
         * @brief 返回全部补偿动作抛出的异常，按发生顺序。
         * @details 与 failure() 的区别：failure() 只给第一个（历史行为，保持不变），
         *          本接口给出全部，便于完整诊断。
         * @return 全部补偿动作抛出的异常，按发生顺序；无异常时为空 vector。
         */
        std::vector<std::exception_ptr> failures() const;
        /**
         * @brief 返回本次回滚的原因。
         * @details 显式 Rollback(cause) 返回该 cause；自动回滚（父取消/deadline）
         *          返回 context()->Err()；尚未回滚或无法确定时返回空。
         * @return 本次回滚的原因；尚未回滚或无法确定时返回空。
         */
        ErrorPtr rollback_cause() const noexcept;
        /** @brief 返回状态名称；未知值返回 "unknown"。
         * @param status [in] 任意 Status 值；越界值不会触发未定义行为。
         * @return 静态字符串（进程生命周期有效、不需释放）；未知值返回 "unknown"。
         */
        static const char *StatusName(Status status) noexcept;
        /**
         * @brief 把事务状态翻译成具体含义与调用方处置建议。
         * @param status [in] 任意 `Status` 值。
         * @return 静态字符串（进程生命周期有效，不需释放）；未知值返回
         *         "unknown ContextRollback status"。
         * @note `noexcept` 且无分配；诊断接口，不参与控制流。与 StatusName
         *       的分工：Name 给稳定枚举名，Message 给「能不能继续记 undo、
         *       能否等待 RollbackDone」的动作建议。
         */
        static const char *StatusMessage(Status status) noexcept
        {
            switch (status)
            {
            case Status::kActive:
                return "事务进行中，可继续 RecordUndo/记录 savepoint；"
                       "提交或回滚尚未发生";
            case Status::kRollingBack:
                return "回滚已开始、补偿动作正在按 LIFO 执行；调用方应等待 "
                       "RollbackDone，不要再登记新的 undo（会被拒绝）";
            case Status::kCommitted:
                return "事务已提交，undo 队列被丢弃、child Context 未被取消；"
                       "调用方把 context() 交给下游，不要再回滚";
            case Status::kRolledBack:
                return "事务已完整回滚，补偿动作执行完毕；调用方按失败路径"
                       "收尾，重复回滚是幂等成功，不要重试业务操作";
            case Status::kFailed:
                return "回滚过程有补偿动作抛异常，异常已聚合在 failures()；"
                       "调用方应记录全部异常并判定资源可能残留";
            }
            return "unknown ContextRollback status";
        }
        /// @brief 返回状态名。
        const char *status_name() const noexcept { return StatusName(status()); }
        /// @brief 提交。
        bool committed() const noexcept;
        /// @brief 返回是否已回滚。
        bool rolled_back() const noexcept;
        /// @brief 返回是否发生过失败。
        bool had_failure() const noexcept;
        /// @brief 返回任务失败时的异常指针；未失败为空。
        std::exception_ptr failure() const noexcept;

        // 与 child Context 的 Done 分离：该信号表示 commit 或完整 rollback
        // 的补偿动作已经执行完毕。需要等待 undo 完成时使用它。undo 不得
        // 等待自身的 RollbackDone，也不应在回调中阻塞或再次取得外部锁。
        /// @brief 回滚。
        DoneSignal RollbackDone() const;
        /// @brief 回滚。
        DoneSignal rollback_done() const { return RollbackDone(); }

    private:
        // 补偿事务的内部状态（savepoint 栈、undo 队列、失败聚合），
        // 由 Savepoint 与本对象共享。
        // - 保护：State 自带 mutex（见 .cpp）。
        // - 不变式：构造后再不改指；Savepoint 持有它的 weak_ptr，因此
        //   ContextRollback 销毁后旧 savepoint 会自动失效（valid() 为假），
        //   不会访问已释放的状态。
        std::shared_ptr<State> m_state;

        // 本事务绑定的子 Context（由工厂创建的临时子节点）。
        // - 保护：只读，构造后不再改变。
        // - 不变式：用于对外暴露 context() 以及从 context()->Err() 取回
        //   自动回滚时的原因（此时 UndoActionWithCause 收到的是 nullptr）。
        ContextPtr m_context;

        // 保护下面两个回调 ID 的注销动作。
        // - 为何需要独立一把锁：DisarmCallback() 可能在析构路径上被调用，
        //   而它要修改本对象；若复用 State 的锁，会与"回调在锁外执行"
        //   的约定冲突（回调里可能再次触发 DisarmCallback）。
        // - mutable 的原因：DisarmCallback() 语义上不改变事务状态，
        //   仅解除登记，故可在 const 语境下调用。
        mutable std::mutex m_callback_mutex;

        // 注册在父/自身 DoneSignal 上的取消回调 ID；0 表示"未登记"，
        // 与 DoneSignal 用 0 作为无效 ID 的约定一致。DisarmCallback()
        // 会把它清零，因此"是否为 0"就是"回调是否仍然armed"的判定依据。
        DoneSignal::CallbackId m_callback_id{0};
        DoneSignal::CallbackId m_before_callback_id{0};

        void DisarmCallback() noexcept;
    };

    using RollbackScope = ContextRollback;

    /// @brief 基于父上下文创建可回滚子上下文；取消时按 rollback_on_cancel 决定是否回滚。
    ContextRollback WithRollback(const ContextPtr &parent,
                                 bool rollback_on_cancel = true);

    /** @brief 创建 Background 根 Context。
     * @return 同 Context::Background()；永不取消的根 Context，非空。
     */
    ContextPtr Background();
    /** @brief 创建 TODO 根 Context。
     * @return 同 Context::TODO()；占位根 Context，非空。
     */
    ContextPtr TODO();
    /** @brief 创建可取消子 Context。
     * @param parent [in] 父 Context；必须非空。
     * @return {子 Context, 取消函数}；等价于 Context::WithCancel。
     */
    std::pair<ContextPtr, CancelFunc> WithCancel(const ContextPtr &parent);
    /** @brief 创建可记录 Cause 的可取消子 Context。
     * @param parent [in] 父 Context；必须非空。
     * @return {子 Context, 带原因取消函数}；等价于 Context::WithCancelCause。
     */
    std::pair<ContextPtr, CancelCauseFunc> WithCancelCause(
        const ContextPtr &parent);
    /** @brief 创建带截止时间的子 Context。
     * @param parent [in] 父 Context；必须非空。
     * @param deadline [in] 绝对截止时刻；已过期则子 Context 立即到期。
     * @return {子 Context, 取消函数}；等价于 Context::WithDeadline。
     */
    std::pair<ContextPtr, CancelFunc> WithDeadline(const ContextPtr &parent,
                                                   ContextTimePoint deadline);
    /** @brief 创建带超时的子 Context。
     * @param parent [in] 父 Context；必须非空。
     * @param timeout [in] 相对超时；<=0 立即到期。
     * @return {子 Context, 取消函数}；等价于 Context::WithTimeout。
     */
    std::pair<ContextPtr, CancelFunc> WithTimeout(const ContextPtr &parent,
                                                  ContextDuration timeout);

    /// @brief 基于父上下文派生出携带 key→value 的子上下文。
    template <typename T>
    ContextPtr WithValue(const ContextPtr &parent, const ContextKey<T> &key, T value)
    {
        return Context::WithValue(parent, key, std::move(value));
    }

    /** @brief 创建携带字符串键值的子 Context。
     * @param parent [in] 父 Context；必须非空。
     * @param key [in] 字符串键；优先用类型化键，避免与父链同名键碰撞。
     * @param value [in] 任意类型擦除值；按值复制。
     * @return 携带该键值的新子 Context；非空。
     */
    ContextPtr WithValue(const ContextPtr &parent, std::string key, std::any value);

    /** @brief 返回标准 Canceled 错误。
     * @return 标准 Canceled 错误对象；每次返回新的共享指针，调用方持有引用即可、不需释放。
     */
    ErrorPtr CanceledError();
    /** @brief 返回标准 DeadlineExceeded 错误。
     * @return 标准 DeadlineExceeded 错误对象；可直接作为 Cancel 的原因参数。
     */
    ErrorPtr DeadlineExceededError();
    /// @brief 返回取消错误值（Go 风格别名）。
    inline ErrorPtr ErrCanceled() { return CanceledError(); }
    /// @brief 返回截止时间已过错误值（Go 风格别名）。
    inline ErrorPtr ErrDeadlineExceeded() { return DeadlineExceededError(); }
    /// @brief 返回取消错误值。
    inline ErrorPtr Canceled() { return CanceledError(); }
    /// @brief 返回截止时间已过错误值。
    inline ErrorPtr DeadlineExceeded() { return DeadlineExceededError(); }

    template <typename T>
    ContextKey<T>::ContextKey()
        : m_token(std::make_shared<const std::uint64_t>(
              reinterpret_cast<std::uintptr_t>(this))) {}

    template <typename T>
    ContextKey<T>::ContextKey(std::string name)
        : m_token(std::make_shared<const std::uint64_t>(
              reinterpret_cast<std::uintptr_t>(this))),
          m_name(std::move(name)) {}

} // namespace go2cpp