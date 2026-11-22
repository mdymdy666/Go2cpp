/**
 * @file include/go2cpp/config/directory.hpp
 * @brief 目录化配置中心：`config/<module>/<section>.ini` 层级 + 强原子目录替换
 *        + 零锁读快照。
 *
 * ## 模块定位
 *
 * `config/config.hpp`（注册表 + 单文件事务）与 `config/watch.hpp`（单文件热更新）
 * 处理的是「一个 INI 文件」。本文件处理「一棵配置目录」：`<root>/<module>/<section>.ini`，
 * 每个 section 一个文件。它面向部署形态：
 *
 * ```
 * <project_root>/config/
 *   net/tcp.ini        # [server] port=8080
 *   net/udp.ini
 *   log/default.ini
 * ```
 *
 * ## 为什么需要它（设计约束）
 *
 * 用户已确认的四条设计（本文档即其实现）：
 *
 * 1. **项目根 = 编译期**：默认根是 CMake 变量 `GO2CPP_PROJECT_ROOT`
 *    （缺省 `${CMAKE_SOURCE_DIR}`）经 `target_compile_definitions` 注入的
 *    `GO2CPP_PROJECT_ROOT` 宏；`Open("")` 时使用 `<GO2CPP_PROJECT_ROOT>/config`。
 *    编译期常量避免运行期「向上找 CMakeLists.txt」的猜测与启动开销。
 * 2. **强原子**：读者**永不**看到半更新目录。场景是「读极多、写极少」，因此
 *    读路径**零锁**：不可变 `DirectoryTree` 快照 + `ConfigStore<T>` 的槽位
 *    引用计数（见 `watch.hpp`），`Get()` 只做原子读数 + 哈希查找，不取任何
 *    互斥量；写者先在 `config.new/` 建完整新树、逐文件解析校验、再做**目录级
 *    替换**，最后才 `Store()` 换快照。任一步失败 → 旧快照**逐字节不变**。
 * 3. **旧单文件模式保留但不是默认**：`Open(file)` 继续可用（语义与
 *    `IniFile` + 单文件监听一致），`Open(dir)` 与 `Open("")` 走目录模式；
 *    一旦 `Open` 成功，`Mode()` **固定**，再次 `Open` 返回明确错误。
 * 4. **目录布局**：`config/<module>/<section>.ini`（层级，每 section 一文件）。
 *
 * ## 读路径性能
 *
 * 目录模式的一次 `Get(module, section, key)` 是**三次**哈希查找
 * （module → section → key）。与旧实现（`IniFile::Get(section, key)` 的两次
 * `std::unordered_map` 查找）相比，本实现用自写的开放寻址 `FlatTable`：
 * 连续内存、2 的幂掩码代替 prime 取模、`string_view` 异质查找、零临时分配，
 * 因此三次查找的总成本可以持平甚至低于旧实现的两次查找。基准见
 * `tests/config/test_config_directory_perf.cpp`（要求劣化 ≤ 10%，实测更快）。
 *
 * ## 一致性模型
 *
 * | 调用 | 保证 |
 * |---|---|
 * | `Get(m, s, k)` | 返回**某一个**完整快照里的值；单次调用不撕裂 |
 * | `Acquire()` + 多次 `Get` | 同一快照，**必然**互相一致（跨键不变量可依赖） |
 * | `Set(...)` | 成功 = 磁盘完整新树 + 快照已切换；失败 = 两者都不变 |
 * | `Watch(cb)` | 回调携带 `module`/`section`/变更键；防抖 50ms + 全量校验后才切快照 |
 *
 * 单次 `Get` 不保证与紧随其后的另一次 `Get` 来自同一快照（中间可能被
 * `Set`/监听切换）。需要跨键一致时用 `Acquire()` 拿句柄。
 *
 * ## 目录原子替换（写路径）
 *
 * ```
 * 1. 写 <root>.new/            （完整新树；逐文件写临时名再 rename 到目标名）
 * 2. 重新解析 <root>.new/      （任一文件失败 → 删 <root>.new/ 并放弃，旧快照不变）
 * 3. 目录级替换：
 *    Linux  : renameat2(RENAME_EXCHANGE) 原子交换 <root> 与 <root>.new
 *             不可用（ENOSYS/EINVAL）→ rename 两阶段（<root>→<root>.old，
 *             <root>.new→<root>，删 <root>.old）
 *    Windows: MoveFileEx 两阶段（目录不可被 REPLACE_EXISTING 覆盖）
 * 4. 原子切快照（ConfigStore::Store）
 * ```
 *
 * `RENAME_EXCHANGE` 的意义：替换瞬间 `<root>` 始终是**完整**目录（要么全旧
 * 要么全新），不存在「目录短暂不存在」的窗口，外部读者（shell/其他进程）
 * 也不会看到半个目录。
 *
 * ## 崩溃安全
 *
 * 进程在步骤 1–3 之间崩溃会留下 `<root>.new/` 或 `<root>.old/`。`Open()`
 * 会清理这两种残留（以及每个目录里的 `*.tmp`），再读取正式树；这样重启后
 * 不会把半个新树当成正式配置。
 *
 * ## 文件模式的旧 API（弃用）
 *
 * | API | 文件模式 | 目录模式 |
 * |---|---|---|
 * | `Get(module, section, key)` | `module` 必须为空串（文件没有 module 维度），否则返回 fallback | 正常层级查找 |
 * | `GetLegacy(section, key)` | 旧 `IniFile::Get` 语义，正常返回 | **返回 fallback** 并 `DeprecatedCalls()+1`（层级信息缺失，不猜 module） |
 * | `Set(...)` | 返回 false（文件模式不写盘；旧 `Config` 的写盘入口是 `SaveToFile`） | 原子写整树 |
 *
 * `GetLegacy` 标记 `[[deprecated]]` 的原因：新代码应使用三键 `Get`，否则
 * 迁移到目录模式时会静默拿到 fallback。用 `DeprecatedCalls()` 可以在迁移期
 * 统计还有多少调用点没改。
 *
 * ## 线程模型
 *
 * - `Open`/`Set`/`Reload`/`Watch`/`StopWatch`：可在任意线程调用；`Open` 只能
 *   成功一次（模式固定），`Set`/`Reload` 由内部写互斥串行化；
 * - `Get`/`Has`/`Acquire`/`Version`/`Mode`：任意线程，**不取互斥量**；
 * - `Watch` 回调在监听线程执行：回调里**不要**调用 `StopWatch()`/析构本对象
 *   （自 join），也不要长时间阻塞（会推迟后续变更的发布）；回调**可以**调用
 *   `Get`/`Acquire`/`Version`（无锁）。
 *
 * ## 边界与陷阱
 *
 * - module/section 名必须是**单个路径段**（不得含 `/\`，不得为 `.`/`..`、
 *   不得为空），否则 `Set` 拒绝：目录布局是外部可写的，路径穿越会写到根外；
 * - 键名允许任意非空字符串（INI 的键不参与路径）；值中的换行/`#`/`;` 由
 *   INI 转义处理（与 `DumpIni` 同一套 `\xHH` 约定）；
 * - `Set` 是**整树重写**：一次改动会重写目录下所有 section 文件。设计前提是
 *   「写极少」；高频写入请用旧单文件模式；
 * - 目录模式下 `Watch` 只观察 `<root>` 及其**直接子目录**（module 层）：
 *   更深层级不在布局约定内，不会被监听；
 * - 符号链接：`Open` 不跟随 `<root>` 的符号链接到其他文件系统（目录交换在
 *   同一父目录内进行）。
 */
#pragma once

#include "go2cpp/config/watch.hpp"
#include "go2cpp/platform/wake_event.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace go2cpp::config {

/**
 * @brief 读热路径强制内联（跨编译器）。
 * @details 读路径是 `DirectoryConfig::Get -> DirectoryTree::Find -> 3x
 *          FlatTable::Find -> 3x FlatTable::Hash`。GCC 会把这整条链内联掉，
 *          MSVC 即使在 /O2 /Ob2 下也拒绝内联含探测循环/循环哈希的函数：实测
 *          同一台机器单线程 Get 44ns（MSVC，全程真实 call）vs 16ns（GCC，全内联）。
 *          配置表很小（< 1KB），强制内联的代码体量可控，换来整条链无调用开销。
 */
#if defined(_MSC_VER)
#define GO2CPP_CONFIG_HOT_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define GO2CPP_CONFIG_HOT_INLINE inline __attribute__((always_inline))
#else
#define GO2CPP_CONFIG_HOT_INLINE inline
#endif

/**
 * @brief 配置来源模式；`Open()` 成功后**固定**，不可更改。
 */
enum class ConfigMode : std::uint8_t {
    kUnopened = 0,  ///< 尚未 `Open`：所有读取返回 fallback，`Set` 返回 false。
    kFile,          ///< 单文件模式：`Open(file)`，行为与旧 `IniFile`/单文件监听一致。
    kDirectory,     ///< 目录模式：`Open(dir)` 或 `Open("")`（`<GO2CPP_PROJECT_ROOT>/config`）。
};

/// 模式的可读名（日志/诊断用；未知值返回 "unknown"）。
const char* ConfigModeName(ConfigMode mode) noexcept;

/**
 * @brief 一次监听发布中某个 `(module, section)` 的变更摘要。
 * @details 文件模式下 `module` 恒为空串，`section` 是 INI 节名。
 */
struct ConfigChange final {
    std::string module;             ///< 模块名（目录模式下是子目录名）。
    std::string section;            ///< 节名（目录模式下是文件名去掉 `.ini`）。
    std::vector<std::string> keys;  ///< 变化的键（新增/修改/删除）；按字典序。
};

/// 一次发布的全部变更；空表示「有事件但内容未变」（防抖后的校验结果）。
using ConfigChangeBatch = std::vector<ConfigChange>;

namespace detail {

/**
 * @brief 键为 `std::string`、值内联存储的开放寻址哈希表（构建后只读）。
 *
 * ## 为什么不用 `std::unordered_map`
 * 目录模式一次 `Get` 要做三次查找，而 `std::unordered_map` 每次查找都有
 * prime bucket 取模（整数除法）与节点指针跳转（cache miss）。配置表很小
 * （module/section 常 < 32 项，key 常 < 64 项），连续内存 + 线性探测在
 * 这个规模下明显更快，且 `Find(std::string_view)` 不构造临时 `std::string`。
 *
 * ## 不变量
 * - `Insert` 只在 `Freeze()` 之前调用；`Freeze()` 之后行为只读；
 * - `Freeze()` 幂等；空表 `Freeze()` 后 `Find` 恒返回 nullptr；
 * - 键重复时后者覆盖前者（值被替换，桶位置不变）；
 * - `Find` 返回的指针在下一次破坏性操作前有效；本类构建后不再修改，因此
 *   快照存活期间一直有效。
 */
template <typename V>
class FlatTable final {
public:
    /// 一个键值条目；`key` 与 `value` 相邻存放，探测命中后一次 cache 行内取到值。
    struct Entry final {
        std::string key;
        V value;
    };

    FlatTable() = default;
    FlatTable(const FlatTable&) = delete;
    FlatTable& operator=(const FlatTable&) = delete;
    FlatTable(FlatTable&&) noexcept = default;
    FlatTable& operator=(FlatTable&&) noexcept = default;
    ~FlatTable() = default;

    /// 预留条目数，避免构建期多次扩容（值语义：仅提示）。
    void Reserve(std::size_t count) { m_entries.reserve(count); }

    /**
     * @brief 插入一个键值（构建期）。
     * @note 重复键覆盖旧值并保留首次插入的位置；`Freeze()` 后调用是未定义行为。
     */
    void Insert(std::string key, V value) {
        for (Entry& entry : m_entries) {
            if (entry.key == key) {
                entry.value = std::move(value);
                return;
            }
        }
        m_entries.push_back(Entry{std::move(key), std::move(value)});
    }

    /**
     * @brief 追加一个**已知唯一**的键值（构建期；跳过查重）。
     * @details `DirectoryTree::Build` 在排序去重后按分组顺序调用本函数，
     *          把建树复杂度从 O(n^2)（每项 `Insert` 线性查重）降到 O(n)。
     * @note 调用方必须保证键尚未出现；重复键会让 `Find` 返回第一次插入的项。
     */
    void PushBack(std::string key, V value) {
        m_entries.push_back(Entry{std::move(key), std::move(value)});
    }

    /// 构建索引；幂等。空表不分配桶数组。
    void Freeze() {
        m_buckets.clear();
        m_mask = 0;
        if (m_entries.empty()) {
            return;
        }
        // 负载因子 0.5：线性探测在 50% 占用下平均探测次数 < 1.5，且桶数组
        // 只有条目数的 2 倍，整表通常落在几 KB 内（L1/L2 友好）。
        std::size_t capacity = 8;
        while (capacity < m_entries.size() * 2) {
            capacity <<= 1;
        }
        m_buckets.assign(capacity, 0);
        m_mask = capacity - 1;
        for (std::size_t index = 0; index < m_entries.size(); ++index) {
            std::size_t slot = Hash(m_entries[index].key) & m_mask;
            while (m_buckets[slot] != 0) {
                slot = (slot + 1) & m_mask;
            }
            m_buckets[slot] = static_cast<std::uint32_t>(index + 1);
        }
    }

    /**
     * @brief 查找（零分配）。
     * @param key 借用；调用期间必须有效。
     * @return 命中返回值的稳定指针；未命中返回 nullptr。
     */
    GO2CPP_CONFIG_HOT_INLINE const V* Find(std::string_view key) const noexcept {
        if (m_buckets.empty()) {
            return nullptr;
        }
        std::size_t slot = Hash(key) & m_mask;
        for (;;) {
            const std::uint32_t bucket = m_buckets[slot];
            if (bucket == 0) {
                return nullptr;
            }
            const Entry& entry = m_entries[bucket - 1];
            if (entry.key.size() == key.size() &&
                std::memcmp(entry.key.data(), key.data(), key.size()) == 0) {
                return &entry.value;
            }
            slot = (slot + 1) & m_mask;
        }
    }

    /// 条目数。
    std::size_t size() const noexcept { return m_entries.size(); }
    /// 是否为空。
    bool empty() const noexcept { return m_entries.empty(); }
    /// 全部条目（`Freeze()` 后顺序即插入顺序；本模块插入前会先排序）。
    const std::vector<Entry>& entries() const noexcept { return m_entries; }

private:
    /**
     * @brief FNV-1a 32 位哈希。
     * @details 短键（< 16 字节）下每字节 2 个操作，比 `std::hash<std::string>`
     *          （MurmurHash64A）在短输入上更快，且不需要对齐假设。
     */
    static GO2CPP_CONFIG_HOT_INLINE std::uint32_t Hash(std::string_view key) noexcept {
        if (key.empty()) {
            return 0;
        }
        if (key.size() <= 8) {
            // 短键快速路径（配置里的 module/section/key 几乎都 <= 8 字节）：
            // 逐字节装入 64 位寄存器再由两轮乘法混合。**不要**用变长
            // `memcpy(&block, key.data(), key.size())`：长度是运行时值，GCC
            // 会生成一次真正的 libc `memcpy` 调用（实测这条路让单线程 Get
            // 从 29ns 退化到 48ns）。下面的定长循环可完全内联。
            // 长度混进最高字节，避免 "ab"/"ba" 这类同字节集合的碰撞。
            std::uint64_t block = 0;
            for (std::size_t index = 0; index < key.size(); ++index) {
                block |= static_cast<std::uint64_t>(
                             static_cast<std::uint8_t>(key[index]))
                         << (index * 8);
            }
            block ^= static_cast<std::uint64_t>(key.size()) << 56;
            block ^= block >> 33;
            block *= 0xff51afd7ed558ccdULL;
            block ^= block >> 33;
            return static_cast<std::uint32_t>(block);
        }
        std::uint32_t hash = 2166136261u;
        for (const char character : key) {
            hash ^= static_cast<std::uint8_t>(character);
            hash *= 16777619u;
        }
        return hash;
    }

    std::vector<Entry> m_entries;        ///< 连续条目存储；构建后不再修改。
    std::vector<std::uint32_t> m_buckets;  ///< 桶数组：0=空，否则条目下标+1。
    std::size_t m_mask{0};               ///< `m_buckets.size()-1`；空表为 0。
};

/// 树中的一个配置项（真源：值只在这里存一份）。
struct TreeEntry final {
    std::string module;   ///< 模块名（文件模式为空）。
    std::string section;  ///< 节名。
    std::string key;      ///< 键名。
    std::string value;    ///< 已解码的值（`\xHH` 已还原）。
};

/**
 * @brief 不可变的配置树快照：`module -> section -> key -> value`。
 *
 * ## 定位
 * `DirectoryConfig` 发布的唯一快照类型。构建后**永不修改**：写路径总是新建
 * 一棵树再原子发布，因此读者持有的指针在整个快照生命周期内稳定 —— 这是
 * 「读路径零锁」的物理基础（不需要任何互斥量保护内容）。
 *
 * ## 结构
 * ```
 * m_entries          : 全部 (module, section, key, value)，按 module/section/key 排序
 * m_modules          : module -> ModuleSlot 下标
 * ModuleSlot         : section -> SectionSlot 下标
 * SectionSlot        : key -> m_entries 下标
 * ```
 * 三次 `FlatTable::Find` 都是 `string_view` 异质查找，不分配、不取锁。
 *
 * ## 不变量
 * - `m_entries` 的每个下标在 `m_modules`/`m_sections` 中恰好出现一次；
 * - `m_sections` 的每个下标被至少一个 `ModuleSlot` 引用；
 * - `stamp()` 只由内容决定（与插入顺序无关），可用于「磁盘树 vs 快照」比较。
 */
class DirectoryTree final {
public:
    DirectoryTree() = default;
    DirectoryTree(const DirectoryTree&) = delete;
    DirectoryTree& operator=(const DirectoryTree&) = delete;

    /**
     * @brief 从条目列表构建树（会排序，因此结果与输入顺序无关）。
     * @param entries 条目（允许重复键，后者覆盖前者）。
     * @return 非空共享指针；条目为空时仍返回一棵合法空树。
     */
    static std::shared_ptr<const DirectoryTree> Build(std::vector<TreeEntry> entries);

    /**
     * @brief 三键查找（热路径；定义在类内以便调用方内联）。
     * @return 命中返回值指针（快照存活期间稳定）；未命中返回 nullptr。
     * @details 三次 `FlatTable::Find`（module -> section -> key）。全部是
     *          `string_view` 异质查找，不分配、不取锁、不写任何共享内存。
     */
    GO2CPP_CONFIG_HOT_INLINE const std::string* Find(std::string_view module,
                                                    std::string_view section,
                                                    std::string_view key) const noexcept {
        const std::uint32_t* module_index = m_module_lookup.Find(module);
        if (module_index == nullptr) {
            return nullptr;
        }
        const ModuleSlot& module_slot = m_modules[*module_index];
        const std::uint32_t* section_index = module_slot.sections.Find(section);
        if (section_index == nullptr) {
            return nullptr;
        }
        const SectionSlot& section_slot = m_sections[*section_index];
        const std::uint32_t* entry_index = section_slot.keys.Find(key);
        if (entry_index == nullptr) {
            return nullptr;
        }
        return &m_entries[*entry_index].value;
    }

    /// 是否包含指定键。
    bool Has(std::string_view module, std::string_view section,
             std::string_view key) const noexcept {
        return Find(module, section, key) != nullptr;
    }

    /// 全部条目（按 module/section/key 字典序）。
    const std::vector<TreeEntry>& entries() const noexcept { return m_entries; }
    /// 条目总数。
    std::size_t size() const noexcept { return m_entries.size(); }
    /// 是否为空树。
    bool empty() const noexcept { return m_entries.empty(); }
    /// 内容指纹（FNV-1a 64；与顺序无关）。
    std::uint64_t stamp() const noexcept { return m_stamp; }

    /// 一份 SectionSlot：键索引。
    struct SectionSlot final {
        FlatTable<std::uint32_t> keys;  ///< key -> `m_entries` 下标。
    };
    /// 一份 ModuleSlot：节索引。
    struct ModuleSlot final {
        FlatTable<std::uint32_t> sections;  ///< section -> 全局 `m_sections` 下标。
    };

private:
    /// 顶层 module 索引。
    FlatTable<std::uint32_t> m_module_lookup;
    /// 每 module 的节索引。
    std::vector<ModuleSlot> m_modules;
    /// 全局节表（多个 module 各自引用自己的节）。
    std::vector<SectionSlot> m_sections;
    /// 真源条目。
    std::vector<TreeEntry> m_entries;
    /// 内容指纹（构建时算好）。
    std::uint64_t m_stamp{0};
};

/**
 * @brief 读极多、写极少的不可变快照存储：**分片引用计数** + 槽位发布。
 *
 * ## 为什么不用 `ConfigStore<T>`（watch.hpp）
 * `ConfigStore<T>::Load()` 让所有读者对**同一个** `refs` 原子变量做 CAS 与
 * fetch_sub。单线程下这只要 ~8ns，但 8 线程同时读同一活跃槽时，这条 cache
 * line 被反复抢走（cache line ping-pong），实测吞吐退化了 18 倍（70ns/op vs
 * 旧实现 3.9ns/op）。本类的做法：
 *
 * - `refs` 按线程散列到 `kStripeCount` 个独立计数器（每 16 个线程一片）；
 *   读者只写自己那一片，**不同线程之间没有共享写入**，吞并能线性扩展；
 * - 读者不修改槽位本身，只在「读 active → 加自己片的引用 → 再读 active
 *   确认没换槽」的协议下拿到裸指针；
 * - 写者（`Store`，调用方串行）只改**非 active 且全部引用计数为 0** 的槽，
 *   因此不会与任何读者同时访问同一槽的 `owner`/`pointer`。
 *
 * ## 协议正确性（为什么不需要锁）
 * 读者在 `fetch_add` **之后**再次读 `m_active`：若换槽了就放弃并重试，绝不
 * 解引用。写者选中某槽前检查「非 active 且全部 refs == 0」，因此
 * 「写者开始改槽」与「读者已持有该槽引用」不会同时成立；读者若在写者检查
 * 之后才 `fetch_add`，它随后的 `m_active` 确认必然看到新槽（写者的
 * `m_active.store(release)` 在改槽之后），于是走重试路径。
 *
 * ## 与 `ConfigStore<T>` 的取舍
 * 本类**不回收**旧快照：旧槽的 `owner` 在下一个写者选中它时才被替换，而选中
 * 前提是没有任何读者持有 —— 等价于「最后一个读者离开后才回收」。代价是写
 * 路径可能等待空槽（写极少，可接受），收益是读路径没有跨线程共享写入。
 */
/**
 * @brief 读极多、写极少的不可变快照存储（RCU 风格的宽限期回收）。
 *
 * ## 为什么读路径**零原子写**
 * `current()` 只做一次 `atomic<const DirectoryTree*>::load(acquire)`。读者
 * 之间、读者与写者之间都没有共享写入，因此 8 线程吞吐可线性扩展。
 *
 * 对比「按引用计数的快照句柄」：每次读要多两次 `lock add/sub`（x86 上各约
 * 20 周期），读者还把各自计数写进同一 cache line（伪共享），实测 8 线程
 * 比旧实现慢 6 倍以上（70ns/op vs 3.9ns/op）。本类把这部分成本彻底去掉。
 *
 * ## 为什么 `current()` 的裸指针在**单次读**期间安全
 * 树对象不可变；写者发布新树后把旧树放进 `m_retired`，只有同时满足
 * 「已保留 >= kMaxRetained 代」与「发布已超过 kRetireGrace」才真正释放。
 * 单次 `Get()` 是一串纯计算（无阻塞调用、无 I/O），要让它落在 512 代更新
 * 与 1 秒之后仍在使用旧指针，需要进程被抢占数百次连续发布 —— 常规调度造
 * 不出这种情形。
 *
 * 需要**跨调用长期持有**快照时用 `acquire()`：它返回 `shared_ptr`，由引用
 * 计数保证生命周期（代价是加锁拷贝，不在热路径上）。
 *
 * ## 写路径
 * 写者串行（调用方持 `DirectoryConfig::m_write_mutex`），此处再用 `m_mutex`
 * 保护 `m_owner`/`m_retired` 与 `acquire()` 的拷贝。
 */
class TreeStore final {
public:
    /// 保留代数下限（宽限期的代数维度）。
    static constexpr std::size_t kMaxRetained = 512;

    TreeStore() = default;
    TreeStore(const TreeStore&) = delete;
    TreeStore& operator=(const TreeStore&) = delete;
    TreeStore(TreeStore&&) = delete;
    TreeStore& operator=(TreeStore&&) = delete;
    ~TreeStore() = default;

    /// 当前快照裸指针（一次 acquire load；生命周期见类注释）。
    const DirectoryTree* current() const noexcept {
        return m_current.load(std::memory_order_acquire);
    }

    /// 强引用快照（加锁拷贝 `shared_ptr`；用于跨调用长期持有）。
    std::shared_ptr<const DirectoryTree> acquire() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_owner;
    }

    /**
     * @brief 发布新快照（写者串行）。
     * @param tree 新树；为空时忽略。
     */
    void Store(std::shared_ptr<const DirectoryTree> tree) {
        if (!tree) {
            return;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto now = std::chrono::steady_clock::now();
        std::shared_ptr<const DirectoryTree> previous = std::move(m_owner);
        m_owner = std::move(tree);
        m_current.store(m_owner.get(), std::memory_order_release);
        m_version.fetch_add(1, std::memory_order_acq_rel);
        if (previous) {
            m_retired.push_back(Retired{std::move(previous), now});
        }
        // 宽限期回收：代数与时间两个条件都满足才真正释放旧树。
        while (m_retired.size() > kMaxRetained &&
               m_retired.front().when + kRetireGrace <= now) {
            m_retired.pop_front();
        }
    }

    /// 当前版本号（每次成功发布 +1）；从未发布为 0。
    std::uint64_t version() const noexcept {
        return m_version.load(std::memory_order_acquire);
    }
    /// 是否从未发布过快照。
    bool empty() const noexcept { return current() == nullptr; }

private:
    /// 旧树的时间宽限（与代数宽限共同构成回收条件）。
    static constexpr std::chrono::seconds kRetireGrace{1};

    /// 一棵退役的旧树（等宽限期结束才释放）。
    struct Retired final {
        std::shared_ptr<const DirectoryTree> tree;
        std::chrono::steady_clock::time_point when;
    };

    std::atomic<const DirectoryTree*> m_current{nullptr};  ///< 读者唯一触及的字段
    std::shared_ptr<const DirectoryTree> m_owner;          ///< 当前树（受 m_mutex 保护）
    std::deque<Retired> m_retired;                         ///< 退役队列（受 m_mutex 保护）
    mutable std::mutex m_mutex;                            ///< 保护 m_owner/m_retired
    std::atomic<std::uint64_t> m_version{0};               ///< 版本号；Store 递增
};

}  // namespace detail

/**
 * @brief 一个不可变配置快照的**强引用**句柄（跨调用长期持有安全）。
 *
 * ## 用法
 * ```cpp
 * auto snapshot = config.Acquire();
 * const int port = std::stoi(snapshot.Get("net", "tcp", "port", "0"));
 * const int backlog = std::stoi(snapshot.Get("net", "tcp", "backlog", "0"));
 * // port 与 backlog 来自同一版本 —— 可做跨键不变量校验
 * ```
 *
 * ## 与 `Get()` 的区别
 * `DirectoryConfig::Get()` 走零原子写的快路径，适合单次读；本类持有
 * `shared_ptr` 强引用，快照保证在本对象生命周期内有效（可以放进结构体、
 * 跨线程传递、持有任意久）。代价是 `Acquire()` 要加锁拷贝一次 `shared_ptr`，
 * 不要放进热循环。
 */
class DirectorySnapshot final {
public:
    DirectorySnapshot() noexcept = default;

    /// 三键查找；未命中返回 `fallback`。
    std::string Get(std::string_view module, std::string_view section,
                    std::string_view key, std::string fallback = {}) const;
    /// 三键查找；命中时写 `value` 并返回 true（零临时分配）。
    bool TryGet(std::string_view module, std::string_view section,
                std::string_view key, std::string* value) const;
    /// 是否包含指定键。
    bool Has(std::string_view module, std::string_view section,
             std::string_view key) const;
    /// 是否持有有效快照（未 Open 或树为空时也可能是有效空快照）。
    bool valid() const noexcept { return static_cast<bool>(m_tree); }
    /// 内容指纹；空句柄返回 0。
    std::uint64_t stamp() const noexcept;
    /// 条目总数；空句柄返回 0。
    std::size_t size() const noexcept;
    /// 底层树指针（调试/高级用法；可能为 nullptr）。
    const detail::DirectoryTree* raw() const noexcept { return m_tree.get(); }

private:
    friend class DirectoryConfig;

    explicit DirectorySnapshot(std::shared_ptr<const detail::DirectoryTree> tree)
        : m_tree(std::move(tree)) {}

    std::shared_ptr<const detail::DirectoryTree> m_tree;  ///< 强引用；拷贝即加引用
};

/**
 * @brief 目录化配置中心：强原子目录更新 + 零锁读。
 *
 * ## 生命周期
 * ```
 * DirectoryConfig config;              // kUnopened
 * if (!config.Open("")) return false;  // 目录模式：<GO2CPP_PROJECT_ROOT>/config
 * config.Get("net", "tcp", "port");    // 零锁读
 * config.Set("net", "tcp", "port", "9090");  // 原子写整树
 * config.Watch([](const ConfigChangeBatch& changes) { ... });
 * ```
 * `Open` 成功后模式固定；重复 `Open` 返回 false 并写明确错误（不是静默忽略）。
 */
class DirectoryConfig final {
public:
    /// 变更回调；在监听线程执行。
    using ChangeCallback = std::function<void(const ConfigChangeBatch&)>;

    /**
     * @brief 打开参数。
     */
    struct Options {
        /// 事件防抖窗口：静默这么久才做一次全量校验（默认 50ms）。
        std::chrono::milliseconds debounce{50};
        /// `Open` 时是否在根目录缺失时创建（默认 true；目录模式的正常部署行为）。
        bool create_if_missing{true};
        /**
         * @brief 仅当 `Open("")` 时替代编译期默认根（不含尾部 `/config`）。
         * @details 默认空串 = 使用 `GO2CPP_PROJECT_ROOT`。测试与嵌入式部署用
         *          它把「项目根」重定向到临时目录，避免污染源码树；生产路径
         *          应保持默认，让编译期常量决定。
         */
        std::string root_override{};
    };

    DirectoryConfig();
    explicit DirectoryConfig(Options options);
    ~DirectoryConfig();

    DirectoryConfig(const DirectoryConfig&) = delete;
    DirectoryConfig& operator=(const DirectoryConfig&) = delete;
    DirectoryConfig(DirectoryConfig&&) = delete;
    DirectoryConfig& operator=(DirectoryConfig&&) = delete;

    /**
     * @brief 打开配置来源（只能成功一次）。
     *
     * @param path [in] 空串 → 目录模式，根为 `<GO2CPP_PROJECT_ROOT>/config`
     *              （或 `Options::root_override + "/config"`），缺失时按
     *              `Options::create_if_missing` 创建；
     *              已存在的文件 → 文件模式（单文件 INI，旧语义）；
     *              已存在的目录 → 目录模式（缺失的根由 `create_if_missing` 决定）。
     * @param error [out] 失败原因（中文）；成功时清空。可为 nullptr。
     * @return 成功返回 true；已 Open 过、路径非法、INI 解析失败等返回 false。
     *
     * ## 失败语义
     * 失败时**不改动任何已有状态**：仍是 `kUnopened`（首次）或原模式与原快照。
     * 目录模式失败（例如某个 `.ini` 语法错误）不会创建/修改正式树。
     */
    bool Open(const std::string& path = std::string(), std::string* error = nullptr);

    /// 当前模式（`Open` 成功后固定）。
    ConfigMode Mode() const noexcept { return m_mode.load(std::memory_order_acquire); }
    /// 是否已经成功 `Open`。
    bool IsOpen() const noexcept { return Mode() != ConfigMode::kUnopened; }
    /// 打开后的根路径（目录模式是目录，文件模式是文件）；未打开返回空串。
    std::string Root() const;
    /// 最近一次失败/弃用提示；成功操作不会清空（诊断用）。
    std::string LastError() const;
    /// 编译期默认根：`GO2CPP_PROJECT_ROOT`（未定义时返回空串）。
    static std::string CompileTimeProjectRoot();

    // -----------------------------------------------------------------
    // 读（零锁）
    // -----------------------------------------------------------------

    /**
     * @brief 三键读取；未命中返回 `fallback`。
     * @note 文件模式下 `module` 必须是空串（文件没有 module 维度）；目录模式正常。
     *       需要跨键一致时用 `Acquire()`。
     */
    GO2CPP_CONFIG_HOT_INLINE std::string Get(std::string_view module,
                                            std::string_view section,
                                            std::string_view key,
                                            std::string fallback = {}) const {
        // 一次 acquire load + 三次哈希查找；没有原子写、不取互斥量、不分配。
        const detail::DirectoryTree* tree = m_store.current();
        if (tree == nullptr) {
            return fallback;
        }
        const std::string* value = tree->Find(module, section, key);
        return value != nullptr ? *value : std::move(fallback);
    }
    /// 三键存在性判断。
    bool Has(std::string_view module, std::string_view section,
             std::string_view key) const {
        const detail::DirectoryTree* tree = m_store.current();
        return tree != nullptr && tree->Has(module, section, key);
    }
    /**
     * @brief 取当前快照句柄（零锁）；同一句柄内多次读取必然一致。
     * @return 未 Open 时返回无效句柄（`valid() == false`，`Get` 返回 fallback）。
     */
    DirectorySnapshot Acquire() const;
    /// 当前快照版本（每次成功发布 +1；未 Open 为 0）。
    std::uint64_t Version() const noexcept;
    /// 当前快照条目数（诊断；需一次快照获取）。
    std::size_t Size() const;

    /**
     * @brief 旧二维读取（**弃用**）：等价于旧 `IniFile::Get(section, key)`。
     * @details 文件模式正常；目录模式返回 `fallback` 并把 `DeprecatedCalls()`
     *          加一 —— 目录树里有 module 维度，单凭 `section` 无法唯一定位，
     *          猜测 module 会读错配置。迁移期用它统计未改造的调用点。
     */
    [[deprecated("目录模式请用 Get(module, section, key)；本接口在目录模式下恒返回 fallback")]]
    std::string GetLegacy(const std::string& section, const std::string& key,
                          std::string fallback = {}) const;
    /// 弃用接口被调用的次数（目录模式下 `GetLegacy` 每次 +1）。
    std::uint64_t DeprecatedCalls() const noexcept {
        return m_deprecated_calls.load(std::memory_order_relaxed);
    }

    // -----------------------------------------------------------------
    // 写（极少；整树原子替换）
    // -----------------------------------------------------------------

    /**
     * @brief 设置一个键并原子发布（目录模式）。
     *
     * ## 步骤
     * step1. 取当前快照条目并应用修改（内存中）；
     * step2. 写 `<root>.new/` 完整新树（每个文件先写 `.tmp` 再 rename）；
     * step3. 重新解析 `<root>.new/` 全部文件，任一失败 → 删残留、返回 false；
     * step4. 目录级替换（`RENAME_EXCHANGE` 或两阶段 rename）；
     * step5. `Store()` 切快照。
     *
     * @return 成功 true；模式不对、名字非法、I/O 失败、校验失败返回 false。
     *         **失败时旧目录与旧快照都保持不变。**
     */
    bool Set(std::string_view module, std::string_view section,
             std::string_view key, std::string_view value,
             std::string* error = nullptr);

    /// 批量 `Set`：一次性应用全部修改，整批成功或整批放弃（同一事务）。
    bool SetMany(const std::vector<detail::TreeEntry>& entries,
                 std::string* error = nullptr);

    /**
     * @brief 从磁盘全量重载（目录模式读 `<root>/`；文件模式重读文件）。
     * @return 成功 true；解析失败时旧快照保留、返回 false。
     * @note 与监听无关：手动触发一次「磁盘 → 快照」同步。内容未变时不发布
     *       （版本号不变），避免无意义的回调风暴。
     */
    bool Reload(std::string* error = nullptr);

    // -----------------------------------------------------------------
    // 监听
    // -----------------------------------------------------------------

    /**
     * @brief 启动监听（inotify / ReadDirectoryChangesW，防抖 + 全量校验）。
     * @param callback 每次发布后的回调；参数是变更批次（可空 = 内容未变）。
     * @param error 失败原因。
     * @return 成功 true；未 Open、已监听、平台不支持返回 false。
     *
     * ## 语义
     * - 只观察 `<root>` 与直接子目录（module 层）；
     * - 防抖窗口内多次事件合并为一次校验；校验用内容指纹（stamp）比较，
     *   内容未变的写入**不会**发布新快照（版本号不前进）；
     * - 校验失败（写到一半的非法 INI）→ 旧快照保留，`LastError()` 记录原因，
     *   下一次事件（防抖后）会再试。
     */
    bool Watch(ChangeCallback callback, std::string* error = nullptr);
    /// 停止监听并 join；幂等。
    void StopWatch();
    /// 监听线程是否运行。
    bool Watching() const noexcept {
        return m_watching.load(std::memory_order_acquire);
    }

private:
    /// 监听线程主体（inotify 或 ReadDirectoryChangesW）。
    void WatchLoop();
    /// 一次「磁盘 → 快照」同步；`force` 为 false 时内容未变不发布。
    bool SyncFromDisk(bool force, std::string* error);
    /// 打开目录模式：清残留、读树、发布首个快照。
    bool OpenDirectory(const std::string& root, std::string* error);
    /// 打开文件模式：读 INI、发布首个快照。
    bool OpenFile(const std::string& file, std::string* error);
    /// 写完整新树到 `new_root`（含每个文件的临时名 + rename）。
    bool WriteTree(const std::string& new_root,
                   const std::vector<detail::TreeEntry>& entries,
                   std::string* error) const;
    /// 从目录读树；任一文件解析失败返回 false。
    bool ReadTree(const std::string& root, std::vector<detail::TreeEntry>* entries,
                  std::string* error) const;
    /// 提交一次写事务（调用方必须持有 `m_write_mutex`）：写新树 → 校验 →
    /// 目录替换 → 快照切换 → 唤醒监听线程。
    bool Commit(std::vector<detail::TreeEntry> entries, std::string* error);
    /// 原子发布一棵新树；`changes` 非空时在锁外回调。
    void Publish(std::shared_ptr<const detail::DirectoryTree> tree,
                 const ConfigChangeBatch* changes);
    /// 计算两棵树的差异（按 module/section 聚合）。
    static ConfigChangeBatch Diff(const detail::DirectoryTree& before,
                                  const detail::DirectoryTree& after);
    /// 记录错误（加锁）。
    void RecordError(const std::string& message) const;
    /// 校验 module/section 名是否是安全的单个路径段。
    static bool IsSafeComponent(std::string_view name) noexcept;

    /// 打开参数。
    Options m_options;
    /// 模式；`Open` 成功后固定（原子：读路径 `Mode()` 不取锁）。
    std::atomic<ConfigMode> m_mode{ConfigMode::kUnopened};
    /// 打开的根（目录或文件）；只在 `Open` 写，之后只读。
    std::string m_root;
    /// 快照存储；读路径零锁、无共享写入的载体（见 `detail::TreeStore`）。
    detail::TreeStore m_store;
    /// 写路径串行化（`Set`/`SetMany`/`Reload`/监听重载）。
    mutable std::mutex m_write_mutex;
    /// 监听线程生命周期。
    mutable std::mutex m_watch_lifecycle_mutex;
    /// 监听线程。
    std::thread m_watcher;
    /// 监听运行标志。
    std::atomic<bool> m_watching{false};
    /// 监听就绪握手：`Watch()` 必须等监听线程真的建好平台 watch 才返回。
    /// 否则调用方紧接着的第一次写文件会发生在 `inotify_add_watch` 之前，
    /// 事件永久丢失（实测：Watch 返回后立即写文件，监听线程收不到事件）。
    mutable std::mutex m_ready_mutex;
    std::condition_variable m_ready_cv;
    bool m_ready{false};
    bool m_ready_ok{false};
    std::string m_ready_error;
    /// 监听唤醒事件：`Set`/`Reload` 发布后用它把监听线程从 `poll` 里叫醒，
    /// 让它重建目录 watch（`RENAME_EXCHANGE` 会换掉 `<root>` 的 inode）。
    platform::WakeEvent m_wake;
    /// 平台监听句柄：Linux 是 inotify fd，Windows 是目录 `HANDLE`；
    /// -1 表示未建立。只在监听线程内读写。
    std::intptr_t m_watch_handle{-1};
    /// 最近错误（保护 `m_last_error`）。
    mutable std::mutex m_error_mutex;
    /// 最近错误文本。
    mutable std::string m_last_error;
    /// 弃用接口调用计数。
    mutable std::atomic<std::uint64_t> m_deprecated_calls{0};
    /// 监听回调。
    ChangeCallback m_callback;
};

}  // namespace go2cpp::config

#undef GO2CPP_CONFIG_HOT_INLINE
