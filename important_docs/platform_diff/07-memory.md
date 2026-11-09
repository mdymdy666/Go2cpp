# 07 · 内存映射与保护

> **覆盖**：`mmap` / `mprotect` / `munmap` / `madvise` / `mlock` / `shm_open` / 大页 / 栈保护（NX）
> **判定标准**：见 [`00-method.md`](00-method.md)
> **本项目最痛的坑**：`mprotect` 在 Windows 上**只能改已提交内存**，对 `MEM_RESERVE` 直接返回
> `ERROR_INVALID_ADDRESS`——`fiber.cpp` 的 growable stack 踩过（已修）

---

## 0. 一页结论

| Linux | Windows | 判定 |
|---|---|---|
| `mmap(anon, private)` | `VirtualAlloc`（**两段式**：RESERVE → COMMIT） | **近似等价**（Linux 一步、Windows 两步） |
| `mprotect` | `VirtualProtect` | **近似等价**，但**必须先 `MEM_COMMIT`**（§2） |
| `munmap` | `VirtualFree(addr, 0, MEM_RELEASE)` | **等价**（前提 `dwSize=0`；与 Linux `munmap(addr,len)` 的整段释放一致） |
| `MAP_SHARED`（匿名） | `CreateFileMapping(INVALID_HANDLE_VALUE)` + `MapViewOfFile` | **近似等价** |
| `MAP_SHARED`（文件） | `CreateFileMapping(hFile)` + `MapViewOfFile` | **等价** |
| `madvise(MADV_DONTNEED)` | `VirtualFree(MEM_DECOMMIT)` | **不可能等价**（语义相反，§5） |
| `mlock` | `VirtualLock` | **近似等价**（有工作集配额） |
| 透明大页（`MADV_HUGEPAGE`） | `MEM_LARGE_PAGES` | **近似等价**（需 `SeLockMemoryPrivilege` 特权） |
| 栈 NX | `PAGE_NOACCESS` + `PAGE_READWRITE` | **等价** |

---

## 1. `mmap` → `VirtualAlloc` 的**两段式**

### 1.1 语义差异

| 平台 | 一次调用的效果 |
|---|---|
| **Linux `mmap`** | **地址空间 + 物理页**一次到位（`mmap` 返回即可读写）；物理页**按需分配**（首次访问缺页） |
| **Windows `VirtualAlloc`** | `MEM_RESERVE` **只保留地址空间**（不可访问）；`MEM_COMMIT` 才**分配物理页**；也可 `RESERVE|COMMIT` 一步 |

### 1.2 两种用法

```cpp
// 用法 A：一步（简单，但失去「按需提交」能力）
void* p = ::VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);

// 用法 B：两段式（对应 mmap 的「保留地址 + 按需缺页」）
void* base = ::VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS);   // 只保留
// 需要时逐段提交：
::VirtualAlloc(base, chunk, MEM_COMMIT, PAGE_READWRITE);
```

**什么时候必须用 B**：实现「可增长的栈/arena」时——先保留一大段地址（避免后续找不到连续空间），
再按需提交。这正是本项目 `fiber.cpp` 的 growable stack 的做法。

### 1.3 `mmap` 参数映射

| `mmap` 参数 | Windows 对应 |
|---|---|
| `PROT_NONE` | `PAGE_NOACCESS` |
| `PROT_READ` | `PAGE_READONLY` |
| `PROT_READ\|PROT_WRITE` | `PAGE_READWRITE` |
| `PROT_EXEC` | `PAGE_EXECUTE` / `PAGE_EXECUTE_READ` / `PAGE_EXECUTE_READWRITE` |
| `MAP_PRIVATE \| MAP_ANONYMOUS` | `MEM_RESERVE\|MEM_COMMIT` + `PAGE_READWRITE`（无文件句柄） |
| `MAP_SHARED \| MAP_ANONYMOUS` | `CreateFileMapping(INVALID_HANDLE_VALUE, ...)` + `MapViewOfFile` |
| `MAP_SHARED`（文件） | `CreateFileMapping(hFile, ...)` + `MapViewOfFile` |
| `MAP_FIXED` | `VirtualAlloc(addr, ...)`（**地址可能被拒**，必须检查返回值） |

---

## 2. `mprotect` 的陷阱（本项目踩过）

### 2.1 为什么会失败

| 平台 | `mprotect(PROT_NONE → PROT_READ\|WRITE)` |
|---|---|
| Linux | ✅ 生效（**物理页已存在**，只改页表权限位） |
| Windows | ❌ `VirtualProtect` 对 `MEM_RESERVE`（未提交）的内存返回 **`ERROR_INVALID_ADDRESS`** |

**根本原因**：Windows 的「保留」和「提交」是**两个独立状态**；`VirtualProtect` 只能改**已提交**内存的保护。

### 2.2 正确做法

```cpp
// 把一段「已保留但未提交」的内存区域改成可读写
bool MakeWritable(void* addr, size_t size) {
    // step1: 先提交（若尚未提交）
    void* committed = ::VirtualAlloc(addr, size, MEM_COMMIT, PAGE_READWRITE);
    if (!committed) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_ALREADY_COMMITTED) {
            // 已提交：只改保护
        } else {
            return false;
        }
    }
    // step2: 改保护（对已提交内存才有效）
    DWORD old = 0;
    return ::VirtualProtect(addr, size, PAGE_READWRITE, &old) != 0;
}
```

**本项目 `fiber.cpp:54-66` 就是这样处理的**（`VirtualProtect` 后补 `VirtualAlloc(MEM_COMMIT)` 的差异）。

### 2.3 `mprotect` 的另一个差异：**不释放物理页**

| 操作 | Linux | Windows |
|---|---|---|
| `mprotect(PROT_NONE)` | 页表权限改掉，**物理页仍在**（不释放） | `VirtualProtect(PAGE_NOACCESS)` 同样**不释放** |
| 想真正释放 | `madvise(MADV_DONTNEED)` 或 `munmap` | `VirtualFree(MEM_DECOMMIT)` |

**一致**：两者 `mprotect`/`VirtualProtect` 都**不释放**内存。

---

## 3. `munmap` → `VirtualFree`

```cpp
// Linux
munmap(addr, len);

// Windows：dwSize 必须为 0（MEM_RELEASE 要求整个区域）
::VirtualFree(addr, 0, MEM_RELEASE);
```

**三个注意点**：
1. **`dwSize` 必须 0**——传非 0 会返回 `ERROR_INVALID_PARAMETER`；
2. **必须释放整个 `VirtualAlloc` 返回的区域**（不能只释放一部分）；
3. 部分释放用 `MEM_DECOMMIT`（保留地址，只还物理页）。

---

## 4. 共享内存：`shm_open` / `mmap(MAP_SHARED)` → `CreateFileMapping`

| 平台 | 匿名共享内存 | 命名共享内存 | 文件映射 |
|---|---|---|---|
| Linux | `mmap(MAP_SHARED\|MAP_ANONYMOUS)` | `shm_open("/name")` + `mmap` | `open` + `mmap(MAP_SHARED)` |
| Windows | `CreateFileMapping(INVALID_HANDLE_VALUE, ...)` | `CreateFileMapping(INVALID_HANDLE_VALUE, ..., L"name")` | `CreateFileMapping(hFile, ...)` |

**命名空间的差异**（**重要**）：

| 项 | Linux | Windows |
|---|---|---|
| 命名空间 | `/dev/shm/name`（全局） | `Local\name`（**会话内**）/ `Global\name`（**全系统**） |
| 权限 | 文件权限 | **安全描述符**（`SECURITY_ATTRIBUTES`） |
| 生命周期 | 手动 `shm_unlink` | **最后一个句柄关闭时自动销毁** |

**建议**：跨进程共享用 `Global\` 前缀（但需要权限）；同会话用 `Local\`（默认，更安全）。

---

## 5. `madvise` 的差异（**不可能等价**）

| `madvise` 建议 | Linux 语义 | Windows 等价 | 判定 |
|---|---|---|---|
| `MADV_DONTNEED` | **提示**内核可丢弃（下次访问：匿名页→零页；文件映射→**重新从文件读**） | `VirtualFree(MEM_DECOMMIT)` | **不可能等价**：Windows 是**立即释放**，且文件映射**不会重新读** |
| `MADV_WILLNEED` | 预读 | `PrefetchVirtualMemory`（Win8+） | **近似等价**（Win8+；Win7 无） |
| `MADV_SEQUENTIAL` / `MADV_RANDOM` | 访问模式提示 | 无 | **不可能等价**（无等价物） |
| `MADV_HUGEPAGE` | 透明大页 | `MEM_LARGE_PAGES` | **近似等价**（需特权，§6） |

**`MADV_DONTNEED` 的关键差异**（本项目 WAL/快照可能用到）：

- Linux：`madvise(MADV_DONTNEED)` 对 **文件映射** 的语义是「丢弃缓存页，下次访问重新读文件」——
  **内容不会丢**；
- Windows：`VirtualFree(MEM_DECOMMIT)` 会**丢掉内容**（对匿名页变零页；对文件映射视图需要 `FlushViewOfFile` 后再解除映射）。

**正确的 Windows 等价**：
- 想「丢弃缓存但保留内容」→ 无直接等价；
- 最接近：`FlushViewOfFile` + `UnmapViewOfFile` + `MapViewOfFile`（重新映射，代价大）；
- **建议**：本项目**不用 `MADV_DONTNEED` 做「清缓存」**——Linux 上它只是提示，行为不保证。

---

## 6. 大页（`MADV_HUGEPAGE` → `MEM_LARGE_PAGES`）

| 平台 | 方式 | 要求 |
|---|---|---|
| Linux | `madvise(MADV_HUGEPAGE)`（透明大页，**自动**） | 内核 `CONFIG_TRANSPARENT_HUGEPAGE` |
| Windows | `VirtualAlloc(..., MEM_LARGE_PAGES, ...)` | **`SeLockMemoryPrivilege` 特权**（默认只有管理员） |
| Windows（大页大小） | `GetLargePageMinimum()` | 通常 2 MB |

**关键差异**：Linux 是**建议**（内核可拒绝）；Windows 是**强制**（拿不到特权就失败）。

**本项目该做**：**不依赖大页**——需要时探测 `GetLargePageMinimum()`，失败则退普通页，**不要**要求特权。

---

## 7. 栈保护（NX / guard page）

| 机制 | Linux | Windows |
|---|---|---|
| 栈不可执行（NX） | 默认（`PROT_READ\|WRITE`，无 `PROT_EXEC`） | 默认（`PAGE_READWRITE`，无 `PAGE_EXECUTE`） |
| 栈溢出检测 | guard page（内核自动） | guard page（`PAGE_GUARD`，`CreateThread` 的栈自动带） |
| growable stack | `mprotect` 按需放开 | `VirtualAlloc(MEM_COMMIT)` 按需提交 |
| **栈溢出异常** | `SIGSEGV` + `sigaltstack` | `EXCEPTION_STACK_OVERFLOW`（**需要 `AddVectoredExceptionHandler`**） |

**本项目现状**：`fiber.cpp:35,1177` 明确**报错关闭 growable stack**（Windows 上），
因为需要 `SIGSEGV` + `sigaltstack`（Windows 无等价）。

> 这是 `08-signals.md` 的主题：Windows 的异常处理（SEH/VEH）与 POSIX 信号**不可能等价**。

---

## 8. Win7 影响

| 能力 | 最低版本 | Win7 |
|---|---|---|
| `VirtualAlloc`/`VirtualProtect`/`VirtualFree` | WinNT 3.1 | ✅ |
| `CreateFileMapping`/`MapViewOfFile` | WinNT 3.1 | ✅ |
| `VirtualLock` | WinNT 3.1 | ✅（配额受限） |
| `MEM_LARGE_PAGES` | **Win2003 SP1** | ✅（需特权） |
| `PrefetchVirtualMemory` | **Win8** | ❌（`MADV_WILLNEED` 无等价） |
| `DiscardVirtualMemory` | **Win8.1** | ❌ |

**结论**：内存映射与保护在 Win7 上**全部可用**（除两个 Win8+ 的优化类 API）。

---

## 9. 本项目现状（2026-11-09）

| 项 | 现状 | 判定 |
|---|---|---|
| `fiber.cpp:31-90` | `mmap/mprotect/munmap` → `VirtualAlloc/VirtualProtect/VirtualFree` shim | ✅ **正确**（`VirtualProtect` 后补 `MEM_COMMIT` 的差异已在 `:54-66` 处理） |
| growable stack | Windows 上**关闭**（`fiber.cpp:35,1177`），走固定栈 | ✅ **诚实**（SIGSEGV + sigaltstack 无等价） |
| `os/shm.cpp` | Windows 空 TU | **未实现**（需 `CreateFileMapping`） |
| 大页 | 未使用 | ✅ 不依赖 |
| `madvise` | 未使用 | ✅ 不依赖 |

**结论**：内存这一层**本项目已经做对了**（`fiber.cpp` 是全文最好的范例），
剩下的只是 `os/shm.cpp` 未实现。

---

## 10. 参考项目索引

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| **SQLite** | `src/os_win.c`（WAL 相关） | `CreateFileMappingW` + `MapViewOfFile`（WAL 的 shm 实现） |
| SQLite | `src/os_unix.c:4233,4415-4418` | Unix 侧 `<db>-shm` + `mmap(MAP_SHARED)` |
| SQLite | `src/os_win.c:2593-2607` | `Truncate` 遇 `ERROR_USER_MAPPED_FILE` 视为成功并缩小 mmapSize |
| **libuv** | `src/win/fs.c:fs__read_filemap` | `UV_FS_O_FILEMAP` 路径（文件映射读） |
| libuv | `src/win/thread.c` | 线程栈大小（`STACK_SIZE_PARAM_IS_A_RESERVATION`） |
| **CPython 3.8** | `Objects/obmalloc.c` | 内存分配器（可参考其平台分支） |

---

## 11. 本章状态

| 节 | 状态 |
|---|---|
| §0 结论 | ✅ |
| §1 `mmap` 两段式 | ✅（含参数映射表） |
| §2 `mprotect` 陷阱 | ✅（**必须先 COMMIT** + 本项目 `fiber.cpp` 的处理） |
| §3 `munmap` | ✅（`dwSize` 必须 0） |
| §4 共享内存 | ✅（命名空间 `Local\` vs `Global\`） |
| §5 `madvise` | ✅（`MADV_DONTNEED` **不可能等价**，语义相反） |
| §6 大页 | ✅（Windows 需特权，Linux 是建议） |
| §7 栈保护 / NX | ✅（指向 `08-signals.md`） |
| §8 Win7 | ✅（全部可用，两个 Win8+ 优化 API 除外） |
| §9 本项目现状 | ✅（**这一层已做对**，`fiber.cpp` 是范例） |
| §10 索引 | ✅ |
