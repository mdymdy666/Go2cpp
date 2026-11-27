/**
 * @file asan_c41_stale_owner_repro.cpp
 * @brief C41（P1）ASan 独立复现：DebugEventCollector 销毁后同线程暂存槽 owner 悬垂。
 *
 * 本文件**不加入 ctest**（测试源由 cmake 显式列表管理，本文件不在其中），用于手工
 * ASan 验证；正式回归用例在 tests/debug/test_debug_events.cpp 的「场景 9（C41）」。
 *
 * 复现命令（仓库根目录）：
 *   g++ -std=c++17 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
 *       -I include tests/debug/asan_c41_stale_owner_repro.cpp \
 *       -o .build-dbgasan/asan_c41_stale_owner_repro
 *   ./.build-dbgasan/asan_c41_stale_owner_repro
 *
 * 期望：修复前 ASan 报 heap-use-after-free（写 A->m_buffer）；修复后输出 OK、退出码 0。
 */
#include "go2cpp/debug/debug_events.hpp"

#include <chrono>
#include <cstdio>

int main() {
    using go2cpp::SchedulerEvent;
    using go2cpp::SchedulerEventType;
    using go2cpp::debug::DebugEventCollector;

    SchedulerEvent a_event;
    a_event.type = SchedulerEventType::kTaskStarted;
    a_event.task_id = 1001;
    a_event.timestamp = std::chrono::steady_clock::now();

    SchedulerEvent b_event;
    b_event.type = SchedulerEventType::kTaskCompleted;
    b_event.task_id = 2002;
    b_event.timestamp = std::chrono::steady_clock::now();

    DebugEventCollector* a = new DebugEventCollector(64);
    a->SetFlushBatch(64);
    a->OnEvent(a_event);   // 写入线程局部暂存槽，未满批
    std::printf("staged_on_a=%zu\n", a->StagedOnThisThread());
    delete a;              // A 销毁：槽里仍记着 A

    DebugEventCollector b(64);   // 栈上实例，地址必然与堆上的 A 不同
    b.SetFlushBatch(64);
    b.OnEvent(b_event);          // 旧实现：刷旧槽 -> A->m_buffer.PushBatch -> UAF
    const std::size_t staged = b.StagedOnThisThread();
    const std::size_t pending = b.Pending();
    std::printf("staged_on_b=%zu pending_b=%zu\n", staged, pending);
    if (staged != 1 || pending != 1) {
        std::printf("FAIL: 旧暂存不得串入 B，且 B 的事件必须入队\n");
        return 1;
    }
    const auto events = b.Peek();
    if (events.size() != 1 || events[0].task_id != 2002) {
        std::printf("FAIL: B 的事件内容不正确\n");
        return 1;
    }
    std::printf("OK\n");
    return 0;
}
