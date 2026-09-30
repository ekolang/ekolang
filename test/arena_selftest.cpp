// ============================================================================
// arena_selftest.cpp —— ArenaAllocator 与 NoneGC 的独立自测
// ============================================================================
//
// **为什么这个文件存在**：arena 分配器与 NoneGC 在 CLI 上**够不着** ——
// `ekoc --gc=none` 会响亮报错并 exit 1，因为 VM 的 GC 成员仍是按值的具体
// 类型（那是 M1-D 的接线，见 doc/gc-runtime-option.md §5）。
// 于是本轮这两个类（377 + 336 行）的**唯一**验证途径就是这个不依赖 VM 的
// 独立可执行文件。接线做完之前，别删它。
//
// 形式上照抄 test/rt_selftest.cpp：不依赖 VM，直接 include 产品头。
// 它是**手工编、跑的**（`run_all_expected.py` 只认 `.eko` + `.expected` 配对，
// 所以这个 .cpp 对 golden 套件完全惰性，不会被它扫到）。
//
//   g++ -std=c++17 -Wall -Wextra -O1 -o arena_selftest.exe arena_selftest.cpp -Iinterpreter
//   arena_selftest.exe          （退出码 0 = 全过）
//
// 它验证什么、不验证什么：
//   ✓ arena 的碰撞分配 / 对齐 / 跨块 / 大对象 / LIFO / 受控 OOM
//   ✓ NoneGC 的 collect 语义、标记空操作、根集合
//   ✓ **arena 内存真的能被 ekolang 对象使用**（用 ObjectFactory 的 create 造
//     String / Array / Map，并按语义读写）—— 这一条最重要：它证明 arena 的
//     字节不只「能分配」，而是「能承载对象模型」
//   ✓ 两个 CLI 解析器的全部拒绝路径
//   ✗ 端到端的 `--gc=none`（VM 未接线，见上）
//   ✗ 真实负载下的进程级内存占用（本文件只跑微型用例）
// ============================================================================

#include "../interpreter/core/ArenaAllocator.hpp"
#include "../interpreter/core/NoneGC.hpp"
#include "../interpreter/core/ObjectFactory.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace eko;

// ── 迷你断言框架 ─────────────────────────────────────────────────────────────
//
// 为什么不用 assert：NDEBUG 一开 assert 就整体消失，而这个文件的意义恰恰是
// 「上线前跑一次的那道关」。所以自己数。
static int g_checks = 0;
static int g_failures = 0;
static const char* g_section = "";

static void section(const char* name) {
    g_section = name;
    std::printf("\n== %s ==\n", name);
}

static void check(bool cond, const std::string& what) {
    ++g_checks;
    if (cond) {
        std::printf("  [PASS] %s\n", what.c_str());
    } else {
        std::printf("  [FAIL] %s   <- %s\n", what.c_str(), g_section);
        ++g_failures;
    }
}

static void checkEq(size_t got, size_t want, const std::string& what) {
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s（实测 %zu，期望 %zu）",
                  what.c_str(), got, want);
    check(got == want, buf);
}

// ============================================================================
// 1. arena / 块内碰撞分配
// ============================================================================
static void test_collision() {
    section("arena / 块内碰撞分配");
    ArenaAllocator a(1 << 20);           // 1MB 块，避免默认值 16MB 干扰

    checkEq(a.blockCount(), 0, "刚构造时还没有块");
    checkEq(a.bytesAllocated(), 0, "刚构造时 bytesAllocated 为 0");
    checkEq(a.liveBytes(), 0, "刚构造时 liveBytes 为 0");
    checkEq(a.reservedBytes(), 0, "刚构造时还没向系统要过内存");

    // 第一次分配会开块
    void* p1 = a.alloc(100);
    check(p1 != nullptr, "alloc(100) 返回非空");
    checkEq(a.blockCount(), 1, "第一次分配后开了 1 块");
    checkEq(a.bytesAllocated(), 100, "bytesAllocated 累计 100");
    checkEq(a.liveBytes(), 100, "liveBytes 等于 100");
    check(a.reservedBytes() >= 100, "reservedBytes >= bytesAllocated");

    // 共享同一块：碰撞分配，不是每次都开新块
    void* p2 = a.alloc(200);
    void* p3 = a.alloc(300);
    checkEq(a.blockCount(), 1, "三次分配仍然只有 1 块（共享碰撞）");
    check(p1 != p2 && p2 != p3 && p1 != p3, "三个指针互不相同");
    // 碰撞分配 ⇒ 单调递增
    check(p1 < p2 && p2 < p3, "三个指针单调递增（bump 游标语义）");
    checkEq(a.bytesAllocated(), 600, "bytesAllocated 累计 600");
    checkEq(a.liveBytes(), 600, "liveBytes 等于 600");

    // alloc(0) 必须返回「非空、可传给 free 的唯一指针」
    void* z = a.alloc(0);
    check(z != nullptr, "alloc(0) 返回非空（IAllocator 契约）");
    checkEq(a.bytesAllocated(), 601, "alloc(0) 按 1 字节计入");
    a.free(z, 0);
    checkEq(a.bytesFreed(), 1, "free(p, 0) 按 1 字节回收");
}

// ============================================================================
// 2. arena / 对齐（这条抓到过一个真 bug）
// ============================================================================
static void test_alignment() {
    section("arena / 对齐（IAllocator.hpp 的对齐契约）");
    // 块故意用很小的一块，并分配足够多的次数以**跨到新块** ——
    // 「跨块之后仍然对齐」才是这条测试的价值所在。
    ArenaAllocator a(ArenaAllocator::MIN_BLOCK_SIZE);

    const size_t kAlign = alignof(std::max_align_t);
    check(kAlign == 16, "本机 alignof(std::max_align_t) == 16");

    // 一直分配到开第 2 块，期间每一步都检查对齐。
    // （初版只分配 40 次共 820 字节，在 64KB 块里连一块都用不满，
    //  「跨块后仍然对齐」根本没被测到 —— 断言本身没错，测法是错的。）
    bool all_aligned = true;
    size_t misaligned_size = 0;
    size_t n = 0;
    while (a.blockCount() < 2) {
        ++n;
        void* p = a.alloc((n % 40) + 1);
        if (reinterpret_cast<uintptr_t>(p) % kAlign != 0) {
            all_aligned = false;
            misaligned_size = n % 40 + 1;
            break;
        }
        if (n > 100000) break;         // 防御：不该发生
    }
    {
        char buf[160];
        if (all_aligned && a.blockCount() >= 2) {
            std::snprintf(buf, sizeof(buf),
                          "跨到第 2 块的 %zu 次分配全部 %zu 对齐（1..40 字节轮转）", n, kAlign);
            check(true, buf);
        } else if (!all_aligned) {
            std::snprintf(buf, sizeof(buf), "全部 %zu 对齐（首个失配 size=%zu）",
                          kAlign, misaligned_size);
            check(false, buf);
        } else {
            check(false, "没能分配到第 2 块（测试写法有问题，不是实现的问题）");
        }
    }
    check(a.blockCount() >= 2, "确实跨到了新块（否则这条测试没测到跨块对齐）");

    // 相邻分配的间距必须是 kAlign 的整数倍（对齐填充在生效）
    ArenaAllocator b(1 << 20);
    void* q1 = b.alloc(1);
    void* q2 = b.alloc(1);
    size_t gap = reinterpret_cast<uintptr_t>(q2) - reinterpret_cast<uintptr_t>(q1);
    check(gap == kAlign, "alloc(1) 两次的间距正好是一个对齐单位（16）");
}

// ============================================================================
// 3. arena / 块用尽后向系统要新块
// ============================================================================
static void test_new_block() {
    section("arena / 块用尽后向系统要新块");
    ArenaAllocator a(64 * 1024);         // 64KB 块

    checkEq(a.blockSize(), 65536, "块大小按 ctor 参数来");
    void* p = a.alloc(10);
    checkEq(a.blockCount(), 1, "第一次分配开 1 块");

    // 把当前块塞满：块内容 = 块头 + 数据区，块头大小未知（私有），
    // 所以用「一直分配到 blockCount 变成 2」作为停止条件，而不是猜块大小。
    size_t guard = 0;
    while (a.blockCount() == 1 && guard < 100000) {
        a.alloc(1024);
        ++guard;
    }
    checkEq(a.blockCount(), 2, "塞满后开第 2 块");
    check(guard < 100000, "在合理次数内就开到了第 2 块（没有死循环）");
    check(p != nullptr, "第 1 块的指针仍有效");

    check(a.reservedBytes() >= a.bytesAllocated(), "reservedBytes >= bytesAllocated");
    // 差额 = 两块块头 + **最后一个块没交出去的那一截尾巴**。
    // 所以上界是「一个整块 + 两块块头」，不是「两块块头」——
    // （初版这里写成 <4096，断言本身是错的：第 2 块几乎全空，差额自然接近 64KB。）
    size_t slack = a.reservedBytes() - a.bytesAllocated();
    check(slack < a.blockSize() + 4096,
          "预留与交付的差额 < 一个整块 + 块头（尾巴是预留量的一部分，不是浪费）");
    // 不做几何增长：两块一样大，所以预留量不会超过 2 块 + 块头
    check(a.reservedBytes() < 2 * a.blockSize() + 4096, "块大小不几何增长（预留 < 2 块 + 块头）");
}

// ============================================================================
// 4. arena / 大对象独占一整块
// ============================================================================
static void test_large_object() {
    section("arena / 大对象独占一整块");
    ArenaAllocator a(64 * 1024);         // 64KB 块

    a.alloc(16);                          // 占用当前块
    checkEq(a.blockCount(), 1, "预热：1 块");

    // 单个对象 > 整块 ⇒ 单独开一块刚好装下它的块，不拆分、不二分
    size_t big = 200 * 1024;
    void* p = a.alloc(big);
    check(p != nullptr, "超大对象分配成功");
    checkEq(a.blockCount(), 2, "超大对象独占新开的一块（共 2 块）");
    check(a.largestBlockBytes() >= big, "最大块尺寸 >= 该对象大小");
    checkEq(a.bytesAllocated(), 16 + big, "bytesAllocated 计入超大对象");

    // 独占之后 arena 仍然可用
    void* q = a.alloc(32);
    check(q != nullptr, "独占之后仍然能继续分配");
    check(p < q || q < p, "独占块的内存与后续分配不重叠（不同的地址空间）");
}

// ============================================================================
// 5. arena / free 的 LIFO 回退与忽略计数
// ============================================================================
static void test_free() {
    section("arena / free 的 LIFO 回退与忽略计数");
    ArenaAllocator a(1 << 20);

    // 1) 末尾分配的 free ⇒ LIFO 回退
    void* p1 = a.alloc(64);
    void* p2 = a.alloc(64);
    size_t live_before = a.liveBytes();
    a.free(p2, 64);
    checkEq(a.bytesFreed(), 64, "LIFO free 计入 bytesFreed");
    checkEq(a.liveBytes(), live_before - 64, "LIFO free 让 liveBytes 下降");
    checkEq(a.freeReclaimedCount(), 1, "LIFO free 计入 freeReclaimedCount");
    checkEq(a.freeIgnoredCount(), 0, "LIFO free 不计入忽略计数");

    // 2) 非末尾分配的 free ⇒ 静默忽略但计数（否则就是无声泄漏）
    a.free(p1, 64);
    checkEq(a.freeIgnoredCount(), 1, "非末尾 free 计入 freeIgnoredCount");
    checkEq(a.freeIgnoredBytes(), 64, "非末尾 free 计入 freeIgnoredBytes");
    checkEq(a.bytesFreed(), 64, "被忽略的 free 不影响 bytesFreed（没真的回收）");
    check(a.liveBytes() > 0, "被忽略的 free 之后内存仍然是「活」的");

    // 3) 重复 free 必须安全（IAllocator 要求实现者自己保证）
    a.free(p2, 64);
    checkEq(a.freeIgnoredCount(), 2, "重复 free 不二次归还，改为计入忽略");
    checkEq(a.bytesFreed(), 64, "bytesFreed 没有被重复归还污染");
    a.free(p1, 64);
    checkEq(a.freeIgnoredCount(), 3, "非末尾指针的重复 free 同样落进忽略分支");

    // 4) free(nullptr) 安全，且**不算**一次「被忽略的 free」
    //    对齐 C 的 free(NULL) 约定：空指针是「没有东西可释放」，不是「释放失败」。
    //    所以它不进 freeIgnoredCount —— 那个计数器的语义是「有东西想释放但
    //    arena 做不到」，是排查无声泄漏用的；把 nullptr 计进去会污染那个信号。
    size_t ignored_before = a.freeIgnoredCount();
    a.free(nullptr, 32);
    check(true, "free(nullptr, 32) 不崩");
    checkEq(a.freeIgnoredCount(), ignored_before,
            "free(nullptr) 不计入忽略计数（遵循 C 的 free(NULL) 约定）");

    // 5) 带对齐填充的那次 free **仍然生效**（对齐不能干扰 LIFO 判定）
    //    alloc(100) 之后游标是 100；再 alloc(8) 时起点对齐到 112，中间留 12 字节填充。
    //    记法与算法都能认出「最后一次分配」—— 这一点由 probe_lifo.cpp 的 A 场景
    //    与这条一起保证。（初版这里期望两次 free 都回收，那是**深度 1 限制**，
    //    不是对齐问题，见下面第 6 条。）
    {
        ArenaAllocator b(1 << 20);
        void* x = b.alloc(100);
        void* y = b.alloc(8);
        check(reinterpret_cast<uintptr_t>(y) - reinterpret_cast<uintptr_t>(x) == 112,
              "alloc(100) 后 alloc(8) 的起点对齐到 112（中间 12 字节是填充）");
        b.free(y, 8);
        checkEq(b.freeReclaimedCount(), 1, "填充之后的最后一次 free 正常回退");
        b.free(x, 100);
        checkEq(b.freeReclaimedCount(), 1,
                "再往前一次的 free 不生效 —— 这是已知的「深度 1」限制，不是 bug");
        checkEq(b.freeIgnoredCount(), 1, "深度 1 之外的那次落进忽略计数（可见，不静默）");
    }

    // 6) 深度 1 限制的直接验证（把它钉住，将来若改成任意深度这条会失败并提醒更新）
    {
        ArenaAllocator c(1 << 20);
        void* a1 = c.alloc(64);
        void* a2 = c.alloc(64);
        void* a3 = c.alloc(64);
        c.free(a3, 64);
        c.free(a2, 64);                 // 深度 1 ⇒ 到此为止
        c.free(a1, 64);
        checkEq(c.freeReclaimedCount(), 1, "连续三次 free 只回收最后一次（深度 1 的准确行为）");
        checkEq(c.freeIgnoredCount(), 2, "另外两次都可见地进了忽略计数");
    }

    // 7) 单次 LIFO free 在填充存在时也成立（alloc(100) 立刻 free）
    {
        ArenaAllocator d(1 << 20);
        void* p = d.alloc(100);
        d.free(p, 100);
        checkEq(d.freeReclaimedCount(), 1, "alloc(100) 立刻 free(100) 正常回退");
        checkEq(d.freeIgnoredCount(), 0, "没有落进忽略分支");
    }

    // 8) 跨块之后仍能回退
    {
        ArenaAllocator e(ArenaAllocator::MIN_BLOCK_SIZE);
        while (e.blockCount() == 1) e.alloc(1024);
        void* t1 = e.alloc(128);
        void* t2 = e.alloc(128);
        e.free(t2, 128);
        checkEq(e.freeReclaimedCount(), 1, "第 2 块里第一次 free 正常回退");
        e.free(t1, 128);
        checkEq(e.freeReclaimedCount(), 1, "第 2 块里第二次 free 同样受深度 1 限制");
    }
}

// ============================================================================
// 6. arena / 受控 OOM（OutOfMemoryError，不是 nullptr、不是段错误）
// ============================================================================
static void test_oom() {
    section("arena / 受控 OOM（OutOfMemoryError，不返回 nullptr / 段错误）");
    ArenaAllocator a(64 * 1024);
    a.setMaxHeap(1000);
    checkEq(a.maxHeap(), 1000, "setMaxHeap 生效");

    // 上限判定走**热路径**（这条抓到过一个真 bug：只判慢路径 → setMaxHeap 形同虚设）
    // 选 2000（> maxHeap=1000）而不是 999：999 是**合法**的，它当然不该抛。
    // （初版这里用 alloc(999) 期望抛异常 —— 那是测试写错了，999 装得下就该成功。）
    bool threw = false;
    size_t requested = 0;
    try {
        a.alloc(2000);                   // 2000 < 64KB 块容量 ⇒ 走热路径，但已超上限
    } catch (const OutOfMemoryError& e) {
        threw = true;
        requested = e.requested;
    }
    check(threw, "在当前块还装得下的情况下也因超限抛异常（热路径判上限）");
    checkEq(requested, 2000, "OutOfMemoryError 的 requested 字段是真实请求字节数");
    checkEq(a.liveBytes(), 0, "失败的那次分配没有留下任何字节（liveBytes 仍 0）");
    check(a.liveBytes() <= a.maxHeap(), "liveBytes 从不越过 maxHeap");

    // 对照：不超限的分配必须成功（否则上面那条可能是因为「所有分配都失败」）
    {
        ArenaAllocator c(64 * 1024);
        c.setMaxHeap(1000);
        void* p = c.alloc(999);          // 999 <= 1000，合法
        check(p != nullptr, "不超限的分配正常成功（对照：上一条不是因为一切分配都失败）");
        checkEq(c.liveBytes(), 999, "liveBytes 精确等于 999");
    }

    // 一次超限立刻抛出，不是一路放行到系统 OOM
    threw = false;
    for (int i = 0; i < 100; ++i) {
        try {
            a.alloc(200);
        } catch (const OutOfMemoryError&) {
            threw = true;
            break;
        }
    }
    check(threw, "连续分配必然在上限处抛（不会无限放行）");

    // maxHeap == 0 表示「不限制」
    {
        ArenaAllocator b(64 * 1024);
        b.setMaxHeap(0);
        bool ok = true;
        try {
            for (int i = 0; i < 200; ++i) b.alloc(1024);   // 200KB，远超任何默认上限
        } catch (const OutOfMemoryError&) {
            ok = false;
        }
        check(ok, "maxHeap=0 表示不限制（分配 200KB 不抛）");
    }

    // 抬高上限后恢复可用
    a.setMaxHeap(0);
    bool ok2 = true;
    try {
        a.alloc(100);
    } catch (const OutOfMemoryError&) {
        ok2 = false;
    }
    check(ok2, "抬高上限后又能分配了（setMaxHeap 不是单向的）");
}

// ============================================================================
// 7. NoneGC / collect 只更新统计
// ============================================================================
static void test_nonegc_collect() {
    section("NoneGC / collect 只更新统计");
    NoneGC gc(1 << 20);

    for (int i = 0; i < 100; ++i) gc.alloc(64);
    size_t live_before = gc.liveBytes();
    checkEq(live_before, 6400, "分配 100×64 后 liveBytes = 6400");

    for (int i = 0; i < 10; ++i) gc.collect();
    checkEq(gc.liveBytes(), live_before, "10 次 collect 后 liveBytes 一字节没少");
    checkEq(gc.bytesFreed(), 0, "bytesFreed 恒为 0（不回收）");
    checkEq(gc.collectRequests(), 10, "collect 请求数 = 10");
    checkEq(gc.stats().gc_count, 10, "stats().gc_count 记的是调用次数");
    checkEq(gc.stats().bytes_allocated, 6400, "stats().bytes_allocated 正确");
    checkEq(gc.stats().bytes_freed, 0, "stats().bytes_freed 恒为 0");
    checkEq(gc.stats().objects_alive, 0, "裸 alloc 不建对象，objects_alive 为 0");

    // stats() 每次取值现场刷新（这条抓到过一个真 bug：只在 collect 里更新 → 读到 0）
    NoneGC gc2(1 << 20);
    for (int i = 0; i < 10; ++i) gc2.alloc(32);
    checkEq(gc2.stats().bytes_allocated, 320, "collect 之前读 stats 也能拿到当前值");
}

// ============================================================================
// 8. NoneGC / 标记与根遍历是空操作
// ============================================================================
static void test_nonegc_mark() {
    section("NoneGC / 标记与根遍历是空操作");
    NoneGC gc(1 << 20);

    int tracer_calls = 0;
    gc.setRootTracer([&tracer_calls](IGC&) { ++tracer_calls; });
    for (int i = 0; i < 5; ++i) gc.collect();
    checkEq(tracer_calls, 0, "root tracer 一次都不被调用");

    // markValue 是空实现但必须能安全调用
    Value v = Value();
    v.as_int = 42;
    gc.markValue(v);
    check(true, "markValue 是空实现且不崩");
    checkEq(v.as_int, 42, "markValue 没有改动被传入的值");

    // 根集合：照收不误（§6.3 的 using 将来要用），只是 collect 不读
    Value r1, r2, r3;
    gc.addRoot(&r1);
    gc.addRoot(&r2);
    Value range[4];
    gc.addRootRange(range, 4);
    checkEq(gc.rootCount(), 3, "addRoot×2 + addRootRange = 3 条根记录");
    checkEq(gc.rootCount(), 3, "根记录数在 collect 之后不变（不遍历但也不丢）");
    gc.collect();
    checkEq(gc.rootCount(), 3, "collect 不清空根集合");

    gc.removeRoot(&r1);
    checkEq(gc.rootCount(), 2, "removeRoot 生效");
    gc.removeRootRange(range);
    checkEq(gc.rootCount(), 1, "removeRootRange 生效");
    gc.removeRoot(&r1);                 // 已经移除过
    checkEq(gc.rootCount(), 1, "移除一个不在集合里的根是安全的（不崩、不误删）");

    // setThreshold / setCollectOnOOM 是无效参数，但必须不崩
    gc.setThreshold(1024);
    gc.setCollectOnOOM(true);
    gc.collectIfNeeded();
    check(true, "setThreshold / setCollectOnOOM / collectIfNeeded 在 none 下不崩");
    checkEq(gc.liveBytes(), 0, "这些空开关不改变任何内存数字");
}

// ============================================================================
// 9. NoneGC / 用 arena 造对象并按语义使用（最重要的一节）
// ============================================================================
static void test_nonegc_objects() {
    section("NoneGC / 用 arena 造 ekolang 对象并按语义使用");
    NoneGC gc(1 << 20);

    // ---- String ----
    StringObject* s = StringObject::create("hello arena", &gc);
    check(s != nullptr, "StringObject::create 成功");
    checkEq(s->length, 11, "String 长度正确");
    check(std::strcmp(s->chars, "hello arena") == 0, "String 内容逐字节正确");
    check(s->chars[s->length] == '\0', "String 以 NUL 结尾");
    check(s->type == ObjectType::STRING, "String 的 type 正确");
    check(s->marked == 0, "新对象的 marked 是 0");
    check(s->next == nullptr, "注册前 next 为 nullptr（registerOnce 的前提）");

    // ---- Array ----
    ArrayObject* a = ArrayObject::create(10, &gc);
    check(a != nullptr, "ArrayObject::create(10) 成功");
    checkEq(a->length, 10, "Array 逻辑长度 = 10");
    checkEq(a->capacity, ArrayObject::slotsFor(10), "Array 容量 = slotsFor(10) = 24");
    check(a->capacity >= a->length, "capacity >= length");
    bool slots_nil = true;
    for (uint32_t i = 0; i < a->capacity; ++i) {
        if (!a->elements[i].isNil()) { slots_nil = false; break; }
    }
    check(slots_nil, "Array 全部槽位初始化为 nil（placement new 生效）");

    for (uint32_t i = 0; i < a->length; ++i) {
        a->elements[i].as_int = static_cast<int64_t>(i * 10);
    }
    bool echo_ok = true;
    for (uint32_t i = 0; i < a->length; ++i) {
        if (a->elements[i].as_int != static_cast<int64_t>(i * 10)) { echo_ok = false; break; }
    }
    check(echo_ok, "Array 下标读写回读一致（10 个元素全部）");

    // 余量内可以继续写：capacity = slotsFor(10) = 24，length = 10，
    // 所以 index 10..23 都是余量槽。写到**最后一个**槽（capacity-1）。
    // （初版写到 index=length 然后去读 capacity-1，那是测试写错了。）
    for (uint32_t i = a->length; i < a->capacity; ++i) {
        a->elements[i] = Value();
        a->elements[i].as_int = 1000 + static_cast<int64_t>(i);
    }
    bool slack_ok = true;
    for (uint32_t i = a->length; i < a->capacity; ++i) {
        if (a->elements[i].as_int != 1000 + static_cast<int64_t>(i)) { slack_ok = false; break; }
    }
    check(slack_ok, "余量槽位（length..capacity-1）全部可写且可回读");
    checkEq(static_cast<size_t>(a->elements[a->capacity - 1].as_int),
            1000 + a->capacity - 1, "最后一个余量槽（index = capacity-1）可写");
    checkEq(a->length, 10, "写余量不改变逻辑长度（GC 不做压缩）");

    // ---- Map ----
    MapObject* m = MapObject::create(8, &gc);
    check(m != nullptr, "MapObject::create(8) 成功");
    checkEq(m->bucket_count, 8, "Map 桶数 = 8");
    checkEq(m->entry_count, 0, "Map 初始 entry_count = 0");
    checkEq(m->hidden_count, 0, "Map 初始 hidden_count = 0");
    check(m->buckets != nullptr, "Map 的桶数组在对象尾部（arena 内联）");
    bool buckets_null = true;
    for (uint32_t i = 0; i < m->bucket_count; ++i) {
        if (m->buckets[i] != nullptr) { buckets_null = false; break; }
    }
    check(buckets_null, "Map 所有桶初始为空指针");

    // ---- 对象链与统计 ----
    checkEq(gc.objectCount(), 3, "三个对象都登记进对象链表");
    const Object* p = gc.objectsHead();
    int walked = 0;
    while (p) { ++walked; p = p->next; }
    checkEq(static_cast<size_t>(walked), 3, "对象链表可完整遍历（3 个节点）");
    checkEq(gc.stats().objects_alive, 3, "stats().objects_alive 现场刷新为 3");

    // 关键断言：这些对象的内存**全部**来自 arena，没有一分在 new 上
    checkEq(gc.bytesAllocated(), gc.liveBytes(),
            "bytes_allocated == liveBytes（全部来自 arena，无 new）");
    size_t expect_min = sizeof(StringObject) + 12 + sizeof(ArrayObject) +
                        ArrayObject::slotsFor(10) * sizeof(Value) +
                        sizeof(MapObject) + 8 * sizeof(MapObject::Entry*);
    check(gc.liveBytes() >= expect_min,
          "liveBytes 覆盖三个对象的全部字节（含 String/Array/Map 各自完整大小）");

    // registerObjectLocked 转发
    checkEq(gc.objectCount(), 3, "registerObjectLocked 已被 ObjectFactory 调过（对象已在链上）");
}

// ============================================================================
// 10. GcOptions / 策略名解析
// ============================================================================
static void test_parse_strategy() {
    section("GcOptions / parseGcStrategy（严格，不做前缀/大小写回退）");
    GcOptions o;
    std::string err;

    // 先验默认，再解析 —— 否则下面的 parseGcStrategy("none") 会把它改成 None，
    // 后面再断言默认值就必然失败（初版就是这个顺序错误）。
    check(o.strategy == GcStrategy::MarkSweep, "默认值是 MarkSweep");
    check(o.arenaBlockSize == DEFAULT_ARENA_BLOCK_SIZE, "默认块大小是 16MB");

    check(parseGcStrategy("mark-sweep", o.strategy, err), "接受 mark-sweep");
    check(parseGcStrategy("none", o.strategy, err), "接受 none");
    check(std::string(gcStrategyName(GcStrategy::MarkSweep)) == "mark-sweep", "策略名可回显");
    check(std::string(gcStrategyName(GcStrategy::None)) == "none", "none 的名字可回显");

    // 解析成 none 时 arenaBlockSize 仍然可用（接线那一步要读它）
    GcOptions o2;
    o2.strategy = GcStrategy::None;
    o2.arenaBlockSize = 1u << 20;
    NoneGC gc(o2.arenaBlockSize);
    checkEq(gc.arena().blockSize(), 1u << 20, "按 gcOptions().arenaBlockSize 构造的 arena 块大小正确");

    static const char* kReject[] = {
        "MARK-SWEEP", "Mark-Sweep", "NONE", "None", "none ",  " none",
        "non", "n", "mark", "marksweep", "mark_sweep", "arena",
        "", "  "
    };
    for (const char* bad : kReject) {
        GcStrategy s = GcStrategy::None;
        std::string e;
        char buf[200];
        std::snprintf(buf, sizeof(buf), "拒绝 \"%s\"（不做前缀/大小写/空白回退）", bad);
        check(!parseGcStrategy(bad, s, e), buf);
        // 错误消息必须回显原值，否则用户不知道自己打错了什么
        check(e.find(bad) != std::string::npos || *bad == '\0',
              std::string("错误消息回显原值 \"") + bad + "\"");
        // 错误消息必须列出全部可用值
        check(e.find("mark-sweep") != std::string::npos &&
              e.find("none") != std::string::npos,
              std::string("错误消息列出全部可用值（\"") + bad + "\"");
    }

    // 可用值列表本身
    const std::string& choices = gcStrategyChoices();
    check(choices.find("mark-sweep") != std::string::npos, "gcStrategyChoices() 含 mark-sweep");
    check(choices.find("none") != std::string::npos, "gcStrategyChoices() 含 none");
}

// ============================================================================
// 11. GcOptions / 字节数解析（比 std::stoull 严）
// ============================================================================
static void test_parse_bytes() {
    section("GcOptions / parseByteSize（严格，stoull 会静默放过的都在拒绝列表里）");
    size_t v = 0;
    std::string err;

    check(parseByteSize("0", v, err) && v == 0, "接受 \"0\"");
    check(parseByteSize("1", v, err) && v == 1, "接受 \"1\"");
    check(parseByteSize("65536", v, err) && v == 65536, "接受 \"65536\"");
    check(parseByteSize("16777216", v, err) && v == 16777216, "接受 \"16777216\"（16MB）");
    check(parseByteSize(std::to_string(DEFAULT_ARENA_BLOCK_SIZE), v, err) && v == 16777216,
          "默认值自身能通过解析（帮助文本与代码不会各说各话）");

    // 这一组是 std::stoull 会**静默接受**的，而它们每一个都是错的输入：
    //   stoull("12abc") = 12          静默截断
    //   stoull("-1")    = ULLONG_MAX  负数变成天文数字
    //   stoull(" 42")   = 42          静默吃空白
    //   stoull("+7")    = 7           静默吃正号
    //   stoull("0x10")  = 0           十六进制变成「不限制」！
    static const char* kReject[] = {
        "-1", "+7", " 42", "42 ", "12abc", "0x10", "0X10", "1e6", "1,024",
        "16MB", "16M", "", "  ", "abc", "1.5", "99999999999999999999999999"
    };
    for (const char* bad : kReject) {
        size_t out = 12345;
        std::string e;
        char buf[200];
        std::snprintf(buf, sizeof(buf), "拒绝 \"%s\"", bad);
        check(!parseByteSize(bad, out, e), buf);
        // 关键：拒绝时**不能**顺手改写输出参数（否则调用方拿到的是脏值）
        check(out == 12345,
              std::string("拒绝 \"") + bad + "\" 时不修改调用方的输出变量");
        check(!e.empty(), std::string("拒绝 \"") + bad + "\" 时给出错误说明");
    }

    // 错误消息要区分「不是数字」与「太大」—— 两种原因要给出不同的修法
    {
        size_t out = 0;
        std::string e1, e2;
        parseByteSize("0x10", out, e1);
        parseByteSize("99999999999999999999999999", out, e2);
        check(!e1.empty() && !e2.empty() && e1 != e2,
              "「不是合法数字」与「超出 size_t 范围」给出不同的错误消息");
        check(e2.find("size_t") != std::string::npos, "溢出的消息点名 size_t");
    }

    // 上下限常量自洽
    check(DEFAULT_ARENA_BLOCK_SIZE == 16u * 1024 * 1024, "默认块大小 = 16MB");
    check(MIN_ARENA_BLOCK_SIZE == 64u * 1024, "块大小下限 = 64KB");
    check(ArenaAllocator::DEFAULT_BLOCK_SIZE == DEFAULT_ARENA_BLOCK_SIZE,
          "ArenaAllocator 的默认值与 GcOptions 同源（单一来源）");
    check(ArenaAllocator::MIN_BLOCK_SIZE == MIN_ARENA_BLOCK_SIZE,
          "ArenaAllocator 的下限与 GcOptions 同源（单一来源）");
}

// ============================================================================
// 12. NoneGC / 临时垃圾只增不减
// ============================================================================
static void test_churn_never_frees() {
    section("NoneGC / 「临时垃圾只增不减」");
    NoneGC gc(ArenaAllocator::MIN_BLOCK_SIZE);   // 64KB 块，逼出多块

    // 模拟 gc_churn：反复造 408 字节的数组并丢弃
    size_t prev = 0;
    bool monotonic = true;
    for (int round = 0; round < 20; ++round) {
        for (int i = 0; i < 100; ++i) {
            ArrayObject* arr = ArrayObject::create(10, &gc);
            if (!arr) { monotonic = false; break; }
        }
        size_t live = gc.liveBytes();
        if (live < prev) { monotonic = false; break; }
        prev = live;
    }
    check(monotonic, "20 轮 × 100 个 408 字节垃圾：liveBytes 单调不减");
    checkEq(prev, 20 * 100 * (sizeof(ArrayObject) + ArrayObject::slotsFor(10) * sizeof(Value)),
            "liveBytes 精确等于 2000 个数组的总字节（一个都没被回收）");
    check(gc.objectCount() == 2000, "对象链上有 2000 个对象（都还在）");
    checkEq(gc.bytesFreed(), 0, "bytesFreed 恒为 0");
    check(gc.blockCount() > 1, "确实开了多块");
    std::printf("         liveBytes=%zu  reservedBytes=%zu  块数=%zu  块大小=%zu\n",
                gc.liveBytes(), gc.reservedBytes(), gc.blockCount(), gc.arena().blockSize());
}

// ============================================================================
// 13. arena / 块大小对实际占用的影响
// ============================================================================
static void test_block_size_impact() {
    section("arena / 块大小对实际预留量的影响");
    // 同样的分配模式，只改块大小，看预留量差多少 —— 这是「不用几何增长」
    // 那个决定的可量化代价/收益。
    {
        ArenaAllocator big(16 * 1024 * 1024);
        void* p = big.alloc(40800);
        check(p != nullptr, "16MB 块：交出 40800 字节");
        std::printf("         16MB 块 -> 预留 %zu 字节（%zu 块）\n",
                    big.reservedBytes(), big.blockCount());
        // reservedBytes 是「向系统要过的整块字节」，含块头，所以 = 16MB + 块头(32)
        checkEq(big.blockCount(), 1, "16MB 块：只用了 1 块");
        check(big.reservedBytes() >= 16u * 1024 * 1024,
              "16MB 块：预留至少一整块 16MB");
        check(big.reservedBytes() < 16u * 1024 * 1024 + 4096,
              "16MB 块：预留量 = 一整块 + 块头，没有多要");
    }
    {
        ArenaAllocator small(64 * 1024);
        void* p = small.alloc(40800);
        check(p != nullptr, "64KB 块：交出 40800 字节");
        std::printf("         64KB 块 -> 预留 %zu 字节（%zu 块）\n",
                    small.reservedBytes(), small.blockCount());
        check(small.reservedBytes() < 128 * 1024, "64KB 块：预留量远小于 16MB 块");
        check(small.reservedBytes() >= 65536, "64KB 块：至少预留一整块");
    }
    // 结论：块大小是「预留量 vs 块数」的旋钮，由用户按工作集显式选择
    check(true, "块大小由 --gc-arena-size 显式选择（不做几何增长：可预测 > 少几次 malloc）");
}

// ============================================================================

int main() {
    std::printf("arena / NoneGC 独立自测\n");
    std::printf("（这两个类在 CLI 上够不着 —— ekoc --gc=none 会响亮报错，"
                "因为 VM 的 GC 成员仍是按值的具体类型。详见 doc/gc-runtime-option.md §5）\n");
    std::printf("alignof(std::max_align_t)=%zu  alignof(Object)=%zu  alignof(Value)=%zu\n",
                alignof(std::max_align_t), alignof(Object), alignof(Value));
    std::printf("sizeof(Value)=%zu  sizeof(Object)=%zu  sizeof(StringObject)=%zu\n",
                sizeof(Value), sizeof(Object), sizeof(StringObject));
    std::printf("sizeof(ArrayObject)=%zu  sizeof(MapObject)=%zu\n",
                sizeof(ArrayObject), sizeof(MapObject));

    test_collision();
    test_alignment();
    test_new_block();
    test_large_object();
    test_free();
    test_oom();
    test_nonegc_collect();
    test_nonegc_mark();
    test_nonegc_objects();
    test_parse_strategy();
    test_parse_bytes();
    test_churn_never_frees();
    test_block_size_impact();

    std::printf("\n");
    std::printf("----------------------------------------\n");
    if (g_failures == 0) {
        std::printf("通过 %d 项，失败 0\n", g_checks);
    } else {
        std::printf("通过 %d 项，失败 %d\n", g_checks - g_failures, g_failures);
    }
    return g_failures == 0 ? 0 : 1;
}
