/**
 * @file test_debug_events.cpp
 * @brief 事件采集（EventBuffer / DebugEventCollector）的测试。
 *
 * 覆盖（按项目规范：压测 + 随机 + >=5 个真实场景）：
 *   场景 1 EventBuffer 的空/满语义与容量边界（含环形回绕）
 *   场景 2 满时丢弃并计数（dropped 增长、captured 不增长）
 *   场景 3 采集器接到真实调度器上：spawn 任务后被采集到 kTaskStarted 一类事件
 *   场景 4 小容量采集器在大量任务下必然丢弃（有界性）
 *   场景 5 Drain 语义：取走后 pending 归零；Peek 不改变内容
 *   场景 6 三种序列化输出可解析（json 用项目 json 解析回来）
 *   压测   100 万次 Push/Pop 往返
 *   随机   随机容量/事件数下 captured + dropped 与总推送量守恒
 */

#include "go2cpp/debug.hpp"
#include "go2cpp/json.hpp"
#include "go2cpp/scheduler.hpp"
#include "test_support.hpp"

#include <atomic>
#include <chrono>
#include <limits>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

using go2cpp::SchedulerEvent;
using go2cpp::SchedulerEventType;
using go2cpp::debug::DebugEventCollector;
using go2cpp::debug::EventBuffer;

SchedulerEvent MakeEvent(go2cpp::GId task_id, SchedulerEventType type) {
    SchedulerEvent event;
    event.type = type;
    event.task_id = task_id;
    event.machine_id = 1;
    event.processor_id = 0;
    event.timestamp = std::chrono::steady_clock::now();
    return event;
}

bool Contains(const std::string& h, const std::string& n) {
    return h.find(n) != std::string::npos;
}

}  // namespace

void run_debug_events_tests() {
    go2cpp_tests::announce("debug scheduler event capture (P2)");
    using namespace go2cpp::debug;

    // P2-09：线程 churn 期间 Snapshot/CurrentCursor 不得读到已释放的 ThreadRing
    // （shared_ptr 保活）。离线/正常构建都跑，asan 构建下可检出 UAF。
    {
        std::atomic<bool> stop{false};
        std::atomic<int> snapshots{0};
        std::thread reader([&] {
            while (!stop.load(std::memory_order_acquire)) {
                const std::vector<EventRecord> events = EventRing::Snapshot(0);
                (void)EventRing::CurrentCursor();
                (void)events;
                snapshots.fetch_add(1, std::memory_order_relaxed);
            }
        });
        for (int round = 0; round < 60; ++round) {
            std::vector<std::thread> workers;
            workers.reserve(8);
            for (int index = 0; index < 8; ++index) {
                workers.emplace_back([] {
                    for (int i = 0; i < 50; ++i) {
                        EventRing::Record(SchedEventCode::kUnknown, 1, 0);
                    }
                    // 拉长 ring 存活时间，放大 reader 与线程退出的交叠窗口。
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                });
            }
            for (std::thread& worker : workers) {
                worker.join();
            }
        }
        stop.store(true, std::memory_order_release);
        if (reader.joinable()) {
            reader.join();
        }
        GO2CPP_CHECK(snapshots.load() > 0);
    }


    // 场景 1：空/满/回绕语义
    {
        EventBuffer buffer(4);   // 实际可存 4 个
        GO2CPP_CHECK(buffer.Capacity() == 4);
        GO2CPP_CHECK(buffer.Size() == 0);
        SchedulerEvent out;
        GO2CPP_CHECK(!buffer.Pop(&out));      // 空 -> Pop 失败

        for (int i = 0; i < 4; ++i) {
            GO2CPP_CHECK(buffer.Push(MakeEvent(static_cast<go2cpp::GId>(i + 1),
                                               SchedulerEventType::kTaskStarted)));
        }
        GO2CPP_CHECK(buffer.Size() == 4);
        GO2CPP_CHECK(!buffer.Push(MakeEvent(99, SchedulerEventType::kTaskStarted)));  // 满
        // FIFO 顺序
        for (int i = 0; i < 4; ++i) {
            GO2CPP_CHECK(buffer.Pop(&out));
            GO2CPP_CHECK(out.task_id == static_cast<go2cpp::GId>(i + 1));
        }
        GO2CPP_CHECK(!buffer.Pop(&out));
        // 回绕：再写满一次仍正确
        for (int round = 0; round < 3; ++round) {
            for (int i = 0; i < 4; ++i) {
                GO2CPP_CHECK(buffer.Push(MakeEvent(static_cast<go2cpp::GId>(round * 10 + i),
                                                   SchedulerEventType::kTaskCompleted)));
            }
            GO2CPP_CHECK(buffer.Size() == 4);
            for (int i = 0; i < 4; ++i) {
                GO2CPP_CHECK(buffer.Pop(&out));
            }
        }
        GO2CPP_CHECK(buffer.Size() == 0);
    }

    // 场景 2：满时丢弃并计数
    {
        EventBuffer buffer(2);
        for (int i = 0; i < 10; ++i) {
            (void)buffer.Push(MakeEvent(static_cast<go2cpp::GId>(i), SchedulerEventType::kTaskStarted));
        }
        GO2CPP_CHECK(buffer.Pushed() == 2);      // 只有 2 个入队成功
        GO2CPP_CHECK(buffer.Dropped() == 8);     // 其余 8 个被丢弃
        GO2CPP_CHECK(buffer.Size() == 2);
        GO2CPP_CHECK(buffer.Pushed() + buffer.Dropped() == 10);   // 守恒
    }

    // 场景 3：接真实调度器，能采到事件
    {
        go2cpp::SchedulerConfig config;
        config.processor_count = 2;
        config.max_workers = 2;
        config.min_workers = 2;
        go2cpp::Scheduler scheduler(config);
        auto collector = std::make_shared<DebugEventCollector>(4096);
        scheduler.set_observer(collector);
        scheduler.start();

        std::vector<std::shared_ptr<go2cpp::Task>> tasks;
        for (int i = 0; i < 50; ++i) {
            tasks.push_back(scheduler.spawn([] {}));
        }
        for (auto& task : tasks) {
            task->wait();
        }
        scheduler.shutdown();

        const auto events = collector->Peek();
        GO2CPP_CHECK(collector->Captured() > 0);
        GO2CPP_CHECK(!events.empty());
        // 至少应看到任务级事件
        bool saw_task_event = false;
        bool saw_worker_event = false;
        for (const auto& event : events) {
            if (event.type == SchedulerEventType::kTaskStarted ||
                event.type == SchedulerEventType::kTaskCompleted ||
                event.type == SchedulerEventType::kTaskFailed) {
                saw_task_event = true;
            }
            if (event.type == SchedulerEventType::kWorkerStarted ||
                event.type == SchedulerEventType::kWorkerStopped) {
                saw_worker_event = true;
            }
        }
        GO2CPP_CHECK(saw_task_event);
        GO2CPP_CHECK(saw_worker_event);
        // 事件类型名映射对已知值必须给出具体名字
        for (const auto& event : events) {
            GO2CPP_CHECK(std::string(EventTypeName(event.type)) != "Unknown");
        }
    }

    // 场景 4：小容量采集器在大负载下必然丢弃（证明有界性，不假装无损）
    {
        go2cpp::SchedulerConfig config;
        config.processor_count = 4;
        config.max_workers = 4;
        config.min_workers = 4;
        go2cpp::Scheduler scheduler(config);
        auto collector = std::make_shared<DebugEventCollector>(8);   // 极小容量
        scheduler.set_observer(collector);
        scheduler.start();
        std::vector<std::shared_ptr<go2cpp::Task>> tasks;
        for (int i = 0; i < 300; ++i) {
            tasks.push_back(scheduler.spawn([] {}));
        }
        for (auto& task : tasks) {
            task->wait();
        }
        scheduler.shutdown();
        GO2CPP_CHECK(collector->Captured() + collector->Dropped() > 0);
        GO2CPP_CHECK(collector->Dropped() > 0);       // 一定丢（容量只有 8）
        GO2CPP_CHECK(collector->Pending() <= collector->Capacity());
    }

    // 场景 5：Drain 与 Peek 语义
    {
        DebugEventCollector collector(64);
        for (int i = 0; i < 10; ++i) {
            collector.OnEvent(MakeEvent(static_cast<go2cpp::GId>(i), SchedulerEventType::kTaskStarted));
        }
        GO2CPP_CHECK(collector.Pending() == 10);
        const auto peeked = collector.Peek();
        GO2CPP_CHECK(peeked.size() == 10);
        GO2CPP_CHECK(collector.Pending() == 10);     // Peek 不消耗
        const auto taken = collector.Drain(4);
        GO2CPP_CHECK(taken.size() == 4);
        GO2CPP_CHECK(collector.Pending() == 6);
        const auto rest = collector.Drain();
        GO2CPP_CHECK(rest.size() == 6);
        GO2CPP_CHECK(collector.Pending() == 0);
        GO2CPP_CHECK(collector.Drain().empty());
        // 空采集器的序列化也要可用
        collector.Clear();
        GO2CPP_CHECK(Contains(collector.DumpText(), "(no events captured)"));
    }

    // 场景 6：三种序列化
    {
        DebugEventCollector collector(128);
        for (int i = 0; i < 5; ++i) {
            collector.OnEvent(MakeEvent(static_cast<go2cpp::GId>(i + 1), SchedulerEventType::kTaskStarted));
        }
        const std::string text = collector.DumpText();
        GO2CPP_CHECK(Contains(text, "[events]"));
        GO2CPP_CHECK(Contains(text, "capacity="));
        GO2CPP_CHECK(Contains(text, "silence != no blocking"));
        GO2CPP_CHECK(Contains(text, "NOT cross-machine comparable"));
        GO2CPP_CHECK(Contains(text, "kTaskStarted"));

        const std::string ini = collector.DumpIni();
        GO2CPP_CHECK(Contains(ini, "[events]"));
        GO2CPP_CHECK(Contains(ini, "[event.0]"));
        GO2CPP_CHECK(Contains(ini, "snapshot_consistency=per_call"));

        const std::string json = collector.DumpJson();
        GO2CPP_CHECK(Contains(json, "\"schema\": \"go2cpp.dump.events/1\""));
        bool parsed = false;
        try {
            const auto view = go2cpp::ParseJsonView(json);
            const auto value = view.document().Root();
            const auto events = value.Find("events");
            parsed = view.ok() && !events.IsNull() && !value.Find("dropped").IsNull() &&
                     events.IsArray() && events.Size() == 5;
            if (parsed) {
                parsed = events.At(0).Find("type").AsText() == "kTaskStarted";
            }
        } catch (...) {
            parsed = false;
        }
        GO2CPP_CHECK(parsed);
    }

    // 压测：100 万次 Push/Pop 往返
    {
        EventBuffer buffer(1024);
        constexpr int kOps = 1000000;
        const auto t0 = std::chrono::steady_clock::now();
        std::uint64_t checksum = 0;
        SchedulerEvent out;
        for (int i = 0; i < kOps; ++i) {
            (void)buffer.Push(MakeEvent(static_cast<go2cpp::GId>(i), SchedulerEventType::kTaskStarted));
            if (buffer.Pop(&out)) {
                checksum += out.task_id;
            }
        }
        const auto t1 = std::chrono::steady_clock::now();
        std::clog << "  [压测] EventBuffer Push/Pop x" << kOps << ": "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count()
                  << " ms (checksum=" << checksum << ")" << std::endl;
        GO2CPP_CHECK(checksum > 0);
    }

    // 随机：captured + dropped 与推送总量守恒
    {
        std::mt19937 rng(20261016);
        std::uniform_int_distribution<std::size_t> cap_dist(1, 64);
        std::uniform_int_distribution<std::size_t> count_dist(0, 500);
        bool ok = true;
        for (int round = 0; round < 200; ++round) {
            const std::size_t capacity = cap_dist(rng);
            const std::size_t count = count_dist(rng);
            EventBuffer buffer(capacity);
            for (std::size_t i = 0; i < count; ++i) {
                (void)buffer.Push(MakeEvent(static_cast<go2cpp::GId>(i + 1),
                                            SchedulerEventType::kTaskStarted));
            }
            ok = ok && (buffer.Pushed() + buffer.Dropped() == count);
            ok = ok && buffer.Size() <= buffer.Capacity();
            ok = ok && buffer.Size() == buffer.Pushed();
        }
        GO2CPP_CHECK(ok);
    }

    // FollowEvents（第 20 轮，--follow 的底层实现）
    {
        // 1) 有事件 + 上限 1 批：应取走全部并返回 1
        DebugEventCollector collector(256);
        for (int i = 0; i < 5; ++i) {
            SchedulerEvent event;
            event.type = SchedulerEventType::kTaskStarted;
            event.task_id = static_cast<go2cpp::GId>(i + 1);
            event.timestamp = std::chrono::steady_clock::now();
            collector.OnEvent(event);
        }
        GO2CPP_CHECK(collector.Pending() == 5);
        std::size_t received = 0;
        const auto batches = FollowEvents(
            collector,
            [&received](const std::vector<SchedulerEvent>& events) {
                received += events.size();
                return true;
            },
            std::chrono::milliseconds(1), 1, std::chrono::milliseconds(20));
        GO2CPP_CHECK(batches == 1);
        GO2CPP_CHECK(received == 5);
        // Drain 是消耗性的：跟随之后缓冲应归零
        GO2CPP_CHECK(collector.Pending() == 0);

        // 2) 空采集器 + 上限 1：返回 0（不产生空批）
        DebugEventCollector empty_collector(16);
        const auto zero = FollowEvents(empty_collector, [](const std::vector<SchedulerEvent>&) {
            return true;
        }, std::chrono::milliseconds(1), 1, std::chrono::milliseconds(20));
        GO2CPP_CHECK(zero == 0);

        // 3) sink 返回 false 应提前停止
        DebugEventCollector stopping(64);
        for (int round = 0; round < 3; ++round) {
            SchedulerEvent event;
            event.type = SchedulerEventType::kTaskCompleted;
            event.task_id = static_cast<go2cpp::GId>(round + 1);
            event.timestamp = std::chrono::steady_clock::now();
            stopping.OnEvent(event);
            std::size_t calls = 0;
            const auto stopped = FollowEvents(
                stopping,
                [&calls](const std::vector<SchedulerEvent>&) {
                    ++calls;
                    return false;   // 第一批后就要求停止
                },
                std::chrono::milliseconds(1), 0, std::chrono::milliseconds(20));
            GO2CPP_CHECK(stopped == 1);
            GO2CPP_CHECK(calls == 1);
        }

        // 4) 压测：1000 批（每批 1 个事件）
        DebugEventCollector bench(2048);
        constexpr int kBatches = 1000;
        std::size_t sink_count = 0;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kBatches; ++i) {
            SchedulerEvent event;
            event.type = SchedulerEventType::kTaskStarted;
            event.task_id = static_cast<go2cpp::GId>(i + 1);
            event.timestamp = std::chrono::steady_clock::now();
            bench.OnEvent(event);
            (void)FollowEvents(bench, [&sink_count](const std::vector<SchedulerEvent>& events) {
                sink_count += events.size();
                return true;
            }, std::chrono::milliseconds(0), 1, std::chrono::milliseconds(200));
        }
        const auto t1 = std::chrono::steady_clock::now();
        std::clog << "  [压测] FollowEvents x" << kBatches << " 批: "
                  << std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count()
                  << " us (sink=" << sink_count << ")" << std::endl;
        GO2CPP_CHECK(sink_count == static_cast<std::size_t>(kBatches));

        // 5) 随机：随机事件数与随机上限，批数不得超过上限
        std::mt19937 rng(20261016);
        // 从 1 开始：若事件数为 0，FollowEvents 会一直等到超时；
        // 50 组 x 500ms 曾把 ctest 拖到 Timeout（实测），故这里既保证有事件、
        // 又把超时压到 20ms。
        std::uniform_int_distribution<int> count_dist(1, 40);
        std::uniform_int_distribution<int> limit_dist(1, 5);
        bool ok = true;
        for (int round = 0; round < 50; ++round) {
            const int events_count = count_dist(rng);
            const auto limit = static_cast<std::size_t>(limit_dist(rng));
            DebugEventCollector random_collector(128);
            for (int i = 0; i < events_count; ++i) {
                SchedulerEvent event;
                event.type = SchedulerEventType::kTaskStarted;
                event.task_id = static_cast<go2cpp::GId>(i + 1);
                event.timestamp = std::chrono::steady_clock::now();
                random_collector.OnEvent(event);
            }
            const auto made = FollowEvents(random_collector,
                                           [](const std::vector<SchedulerEvent>&) { return true; },
                                           std::chrono::milliseconds(0), limit, std::chrono::milliseconds(20));
            ok = ok && made <= limit;
            ok = ok && random_collector.Pending() == 0;
        }
        GO2CPP_CHECK(ok);
    }

    // 场景 7（P1）：多生产者并发提交 —— 不得读到同一 head 并覆盖同一槽位。
    // 8 线程各推 8000 条、task_id 全局唯一；无锁实现会丢事件或让同一 id 出现两次。
    {
        constexpr int kProducers = 8;
        constexpr int kPerProducer = 8000;
        constexpr std::size_t kBatch = 32;
        EventBuffer buffer(static_cast<std::size_t>(kProducers) * kPerProducer);
        std::vector<std::thread> producers;
        producers.reserve(kProducers);
        for (int t = 0; t < kProducers; ++t) {
            producers.emplace_back([&buffer, t] {
                std::vector<SchedulerEvent> batch(kBatch);
                for (int i = 0; i < kPerProducer; i += static_cast<int>(kBatch)) {
                    for (std::size_t k = 0; k < kBatch; ++k) {
                        batch[k] = MakeEvent(
                            static_cast<go2cpp::GId>(t * kPerProducer + i +
                                                     static_cast<int>(k)),
                            SchedulerEventType::kTaskStarted);
                    }
                    buffer.PushBatch(batch.data(), batch.size());
                }
            });
        }
        for (auto& producer : producers) {
            producer.join();
        }
        GO2CPP_CHECK(buffer.Pushed() ==
                     static_cast<std::uint64_t>(kProducers) * kPerProducer);
        std::vector<bool> seen(static_cast<std::size_t>(kProducers) * kPerProducer, false);
        std::size_t popped = 0;
        SchedulerEvent event;
        while (buffer.Pop(&event)) {
            const auto id = static_cast<std::size_t>(event.task_id);
            GO2CPP_CHECK(id < seen.size());
            GO2CPP_CHECK(!seen[id]);  // 覆盖会表现为同一 id 出现两次
            seen[id] = true;
            ++popped;
        }
        GO2CPP_CHECK(popped == seen.size());
    }

    // 场景 8（P3 #8）：极端容量参数不得除零/回绕。
    {
        EventBuffer zero(0);
        GO2CPP_CHECK(zero.Capacity() >= 1);
        GO2CPP_CHECK(zero.Push(MakeEvent(1, SchedulerEventType::kStarted)));
        EventBuffer huge(std::numeric_limits<std::size_t>::max());
        GO2CPP_CHECK(huge.Capacity() >= 1);
        GO2CPP_CHECK(huge.Capacity() <= (std::size_t{1} << 18));
        GO2CPP_CHECK(huge.Push(MakeEvent(2, SchedulerEventType::kStarted)));
    }

    // 场景 9（C41，P1）：实例销毁后，同线程暂存槽不得解引用已析构的 owner。
    // 复现路径：A 上 OnEvent 一次（事件留在未满批的线程局部暂存槽）→ 销毁 A →
    // 创建 B → 同线程 B.OnEvent。旧实现会把旧槽刷进 A->m_buffer（UAF，ASan 必红）；
    // 修复后 A 的实例 ID 已从存活表注销，旧暂存直接丢弃，事件只进 B。
    {
        SchedulerEvent a_event = MakeEvent(1001, SchedulerEventType::kTaskStarted);
        SchedulerEvent b_event = MakeEvent(2002, SchedulerEventType::kTaskCompleted);

        DebugEventCollector* a = new DebugEventCollector(64);
        a->SetFlushBatch(64);   // 保证事件留在暂存槽里，不随批提交
        a->OnEvent(a_event);
        GO2CPP_CHECK(a->StagedOnThisThread() == 1);
        delete a;               // 槽里仍记着 A：修复前是悬垂裸指针

        DebugEventCollector b(64);   // 栈上分配，地址必然与堆上的 A 不同
        b.SetFlushBatch(64);
        b.OnEvent(b_event);          // 旧实现：刷旧槽 → A->m_buffer.PushBatch → ASan UAF
        GO2CPP_CHECK(b.StagedOnThisThread() == 1);
        GO2CPP_CHECK(b.Pending() == 1);   // 事件必须进 B，且旧暂存不得串入
        const auto events = b.Peek();
        GO2CPP_CHECK(events.size() == 1);
        if (events.size() == 1) {
            GO2CPP_CHECK(events[0].task_id == 2002);
        }
        GO2CPP_CHECK(b.Captured() == 1);
    }

}
