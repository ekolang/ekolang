// GC 压力测试（8.1 / 8.2 / 8.5）
// 直接驱动 GarbageCollector：验证标记-清除、受控 OOM 与内存上限。
// 构建：cmake --build build --target gc_stress
//
// 说明：用例 1~3 用 GC 的受管分配路径 gc.allocate<T>() 验证标记-清除与受控 OOM；
// 用例 4~5 直接驱动 8.3 的 VM 对象工厂（ArrayObject::create(cap, &gc)），
// 验证运行期数组对象经 GC 回收且内容完好，并受 max_heap 约束触发受控 OOM。

#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>
#include "vm/GC.hpp"
#include "core/Value.hpp"
#include "core/Object.hpp"

// 受 GC 管理的测试对象：继承 Object（默认 ctor 设 type=STRING, size=0）。
struct GCObj : Object {
    int tag = 0;
};

int main() {
    // --- 用例 1：大量短生命周期对象 + 一个长生命周期对象，触发多次 GC ---
    {
        GarbageCollector gc;

        std::vector<Value> survivorSlot(1);
        gc.addRootRange(survivorSlot.data(), survivorSlot.size());
        GCObj* survivor = gc.allocate<GCObj>();
        survivor->tag = 42;
        survivorSlot[0] = Value::fromObject(static_cast<void*>(survivor));

        const int rounds = 20;
        const int perRound = 5000;
        for (int r = 0; r < rounds; ++r) {
            for (int i = 0; i < perRound; ++i) {
                GCObj* n = gc.allocate<GCObj>();  // 短生命周期：无根引用 -> 可回收
                n->tag = i;
            }
            gc.collect();
        }

        const auto& s = gc.getStats();
        std::printf("[case1] 存活对象=%zu  累计分配=%zu  累计释放=%zu  GC次数=%zu\n",
                    s.objects_alive, s.bytes_allocated, s.bytes_freed, s.gc_count);
        if (s.objects_alive != 1) {
            std::printf("FAIL: 期望仅 1 个存活对象（survivor），实际 %zu\n", s.objects_alive);
            return 1;
        }
        std::printf("[case1] PASS\n");
    }

    // --- 用例 2：内存上限 + 受控 OOM（8.5 / 8.2）---
    {
        GarbageCollector gc2;
        gc2.setMaxHeap(256 * 1024);  // 256 KB 上限
        std::vector<Value> retained;
        gc2.setRootTracer([&](GarbageCollector&) {
            for (Value& v : retained) gc2.markValue(v);
        });

        bool gotOOM = false;
        try {
            for (int i = 0; i < 100000; ++i) {
                GCObj* a = gc2.allocate<GCObj>();
                retained.push_back(Value::fromObject(static_cast<void*>(a)));
                gc2.collect();  // 全部保留，回收不掉 -> 必然触顶
            }
        } catch (const OutOfMemoryError& e) {
            gotOOM = true;
            std::printf("[case2] 受控 OOM 触发: %s\n", e.what());
        } catch (const std::bad_alloc&) {
            std::printf("[case2] FAIL: 抛出 std::bad_alloc（非受控），进程可能崩溃\n");
            return 1;
        }
        if (!gotOOM) {
            std::printf("[case2] FAIL: 未触发受控 OOM\n");
            return 1;
        }
        std::printf("[case2] PASS\n");
    }

    // --- 用例 3：受控 OOM 后释放引用、回收可继续分配 ---
    {
        GarbageCollector gc3;
        gc3.setMaxHeap(128 * 1024);
        std::vector<Value> buf;
        gc3.setRootTracer([&](GarbageCollector&) {
            for (Value& v : buf) gc3.markValue(v);
        });
        bool oom = false;
        try {
            for (int i = 0; i < 200000; ++i) {
                GCObj* a = gc3.allocate<GCObj>();
                buf.push_back(Value::fromObject(static_cast<void*>(a)));
            }
        } catch (const OutOfMemoryError&) { oom = true; }
        if (!oom) {
            std::printf("[case3] FAIL: 小上限下未触发 OOM\n");
            return 1;
        }
        buf.clear();
        gc3.collect();
        try {
            GCObj* a = gc3.allocate<GCObj>();
            (void)a;
            std::printf("[case3] 回收后重新分配成功，存活=%zu\n", gc3.getStats().objects_alive);
        } catch (const OutOfMemoryError&) {
            std::printf("[case3] FAIL: 回收后仍 OOM\n");
            return 1;
        }
        std::printf("[case3] PASS\n");
    }

    // --- 用例 4：8.3 VM 数组对象经 GC 工厂分配，受 collect() 回收且内容完好 ---
    {
        GarbageCollector gc4;
        gc4.setMaxHeap(2 * 1024 * 1024);

        std::vector<Value> liveSlot(1);
        gc4.addRootRange(liveSlot.data(), liveSlot.size());

        const int rounds = 50, perRound = 2000;
        for (int r = 0; r < rounds; ++r) {
            for (int i = 0; i < perRound; ++i) {
                // 真实 VM 对象经 8.3 的 GC 感知工厂分配
                ArrayObject* arr = ArrayObject::create(10, &gc4);
                for (uint32_t k = 0; k < 10; ++k) arr->elements[k] = Value::fromInt((int64_t)k);
                // 上一轮数组失去唯一引用 -> 下次 collect 可回收
                liveSlot[0] = Value::fromObject(static_cast<void*>(arr));
            }
            gc4.collect();
        }

        Object* live = static_cast<Object*>(liveSlot[0].getObject());
        ArrayObject* la = static_cast<ArrayObject*>(live);
        bool ok = la && la->capacity == 10 && la->elements[3].getInt() == 3;
        std::printf("[case4] 存活数组 capacity=%u elem[3]=%lld bytes=%zu\n",
                    la ? la->capacity : 0,
                    la ? (long long)la->elements[3].getInt() : -1,
                    gc4.getStats().bytes_allocated);
        if (!ok) { std::printf("[case4] FAIL: 存活 VM 数组内容被破坏\n"); return 1; }
        if (gc4.getStats().bytes_allocated > 4 * 1024 * 1024) {
            std::printf("[case4] FAIL: 堆未受回收约束 bytes=%zu\n", gc4.getStats().bytes_allocated);
            return 1;
        }
        std::printf("[case4] PASS（VM 数组经 GC 回收，内容完好）\n");
    }

    // --- 用例 5：8.3 VM 数组受 max_heap 约束，全保留时触发受控 OOM（非崩溃）---
    {
        GarbageCollector gc5;
        gc5.setMaxHeap(256 * 1024);
        std::vector<Value> retained;
        gc5.setRootTracer([&](GarbageCollector&) {
            for (Value& v : retained) gc5.markValue(v);
        });
        bool gotOOM = false;
        try {
            for (int i = 0; i < 100000; ++i) {
                ArrayObject* arr = ArrayObject::create(10, &gc5);  // 8.3 路径
                for (uint32_t k = 0; k < 10; ++k) arr->elements[k] = Value::fromInt((int64_t)k);
                retained.push_back(Value::fromObject(static_cast<void*>(arr)));
                gc5.collect();  // 全保留 -> 必然触顶
            }
        } catch (const OutOfMemoryError& e) {
            gotOOM = true;
            std::printf("[case5] VM 对象受控 OOM: %s\n", e.what());
        } catch (const std::bad_alloc&) {
            std::printf("[case5] FAIL: 抛出 std::bad_alloc（非受控，进程可能崩溃）\n");
            return 1;
        }
        if (!gotOOM) { std::printf("[case5] FAIL: 未触发受控 OOM\n"); return 1; }
        std::printf("[case5] PASS（VM 数组受 max_heap 约束触发受控 OOM）\n");
    }

    std::printf("ALL GC STRESS TESTS PASSED\n");
    return 0;
}
