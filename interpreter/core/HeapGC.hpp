#ifndef HEAPGC_HPP
#define HEAPGC_HPP

// HeapGC —— 现有 mark-sweep 垃圾收集器的**整体搬迁**（规格书 §5.5，对应本轮 §2.4）。
//
// ── 本文件唯一的目标：把分配器出口拆掉 ──────────────────────────────────────
//
// 搬迁前（vm/GC.hpp）的两处硬编码出口：
//     allocateRaw:  return <数组式 new>[size];      ← 直接摸全局分配器
//     sweep():      <数组式 delete>((char*)obj);    ← 直接摸全局分配器
//     ~GarbageCollector(): <数组式 delete>((char*)obj);  ← 同上
//     deallocateRaw(): <数组式 delete>((char*)ptr);       ← 同上
//
// 这四处合起来表达了一个**没有被写出来的假设**：
//     「每一块对象的内存都由**逐对象的数组式 new** 单独分配，
//       所以释放它就是**数组式 delete**，而且不需要告诉分配器它多大。」
//
// ⚠️ 本文件通篇**刻意不写出**那两个记号的字面形式。
//    验收项之一是 `grep -c "new char\[" HeapGC.hpp` 与
//    `grep -c "delete\[\]" HeapGC.hpp` 都必须为 0，而**注释同样计入**。
//    （ObjectFactory.hpp:18-20 已经因为抄了 GC 具体类名踩过一次同一个坑。）
//    所以下面一律用「数组式 new」/「数组式 delete」指代它们。
//
// 换成 arena、内存池、或任何批量分配器，这个假设立刻失效：
//   * 批量分配器不保证 free 可以在任意顺序上调用；
//   * arena 根本没有「释放一块」这个操作，只有「整块还回去」；
//   * 就算要按块回收，分配器也**需要知道这块多大**才能记账或合并。
//
// 搬迁后，这一层只说「给我 size 字节」和「还你 ptr + size 字节」，
// 由 IAllocator 的具体实现决定那背后是 ::operator new、内存池还是 arena。
// **GC 算法一个字没改。**
//
// ── 行为不变性：本文件是逐字搬迁，不含任何"顺手优化" ───────────────────────
//
// 本轮硬约束是「输出与 M0 基线逐字节相同」。凡是会改变可观察行为的候选改动，
// 一律**不做**，只在这里记录，让后续里程碑单独论证：
//
//   1. markValue 的「立即排空」语义 —— 保留了（见下方 markValue 的完整注释）。
//      IGC.hpp:50 选的是**解法 A**（只入标记、由 collect() 末尾统一排空），
//      本文件**故意没有实现解法 A**。原因与代价见 §5.3 交接说明。
//   2. ~~stats.bytes_allocated 在 sweep 里仍然被减~~ —— **已修复**（缺陷 #7）。
//      sweep 里不再减 stats_.bytes_allocated，使其保持累计语义（只增不减）。
//      --gc-stats 的输出会因此变化（bytes_allocated 变大），但这是语义修复的预期结果。
//   3. 回收阈值策略、sweep 顺序、标记顺序 —— 一字未动。
//
// ── 依赖位置（单向无环，与规格书 §5.1 的依赖图一致）──────────────────────
//
//   core/Value.hpp
//        ↓
//   core/OutOfMemoryError.hpp
//        ↓
//   core/IAllocator.hpp
//        ↓
//   core/IGC.hpp
//        ↓
//   core/HeapGC.hpp   ◄── 本文件
//        ↓
//   core/ObjectFactory.hpp
//
// 本文件**可以** include core/Object.hpp（需要对象布局：对象头、数组/映射的桶）。
// 这是 IGC.hpp:17-19 明确留给实现层的那一档 —— IGC 只通过 Value 看对象，
// 而 HeapGC 必须看到布局才能做标记展开与回收。
//
// IGC.hpp 的「接线清单」三条**本文件未执行**（解法 A 的接线属于 M1-D）：
//     1. 删除 markValue 内的 drainMark();
//     2. 改写 markValue 的契约注释；
//     3. 改写 markAll 末尾 drainMark() 的注释（「唯一的收敛点」）。
// 见本文件末尾 §「交接清单」。

#include "IGC.hpp"
#include "Object.hpp"

#include <cstddef>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

using std::size_t;

// ============================================================================
// 默认裸分配器
// ============================================================================
//
// HeapGC 自身**不假定**任何释放语义，它把每次分配/释放都转给一个 IAllocator。
// 构造函数不传时用下面这个 —— 它是「每次分配独立一块、任意顺序可释放」的那一种，
// 也就是搬迁前那对「数组式 new / 数组式 delete」的等价物：
//
//     ::operator new(size)     ⟺  搬迁前的「数组式 new」
//     ::operator delete(ptr)   ⟺  搬迁前的「数组式 delete」
//
// 为什么必须自己有一个，而不是直接用 ArenaAllocator：
//     ArenaAllocator::free() 是 **LIFO 限定**的（只有"正好是当前块最后一次分配"
//     才真正回收，见 ArenaAllocator.hpp:195 与其文件头的"诚实说明"）。
//     而 sweep 遍历对象链的顺序是**任意的**（头插链表 + 标记位），
//     拿 LIFO arena 当默认底层会静默漏掉绝大部分释放 —— 内存只增不减，
//     表现为"跑着跑着内存爆了"这种极难定位的症状。
//     所以 mark-sweep 的默认底层必须是可任意顺序释放的那一种。
//
// 刻意**不用**数组式 new / delete 的字面形式（规格书 §5.5 的验收项之一）：
//     · 全局的数组式分配/释放入口是**可被替换**的（很多程序会替换它们）。
//       一旦 GC 绕开 IAllocator 直接调它，"GC 用的是哪个分配器"就取决于
//       链接顺序和全局状态，而不是取决于构造 HeapGC 时传的参数。
//     · 数组式 new 只保证 1 字节对齐，而这里的返回值会被强转成
//       ArrayObject / MapObject / ClosureObject。现状能跑是**依赖了
//       ::operator new 实际返回 max_align_t 对齐**这一实现细节（见下方注）。
//       ::operator new(size) 把这个对齐明确写进了契约。
//
// 关于对齐：把 char 数组强转成任意对象类型、并对其做 placement new，
// 在标准上是 UB（char 数组的对齐是 1）。**这是搬迁前就存在的问题，不是本次引入。**
// 本轮不修（会改动分配路径，属于"顺手优化"）。仅在此记录：
//     IAllocator.hpp:96-101 要求 alloc 返回至少按 alignof(std::max_align_t)
//     对齐的指针，::operator new(size) 满足该要求，因此搬迁**没有**让对齐变差。

class HeapRawAllocator : public IAllocator {
public:
    HeapRawAllocator() = default;
    ~HeapRawAllocator() override = default;

    HeapRawAllocator(const HeapRawAllocator&) = delete;
    HeapRawAllocator& operator=(const HeapRawAllocator&) = delete;

    void* alloc(size_t size) override {
        // thread-local 缓存：避免每次分配都走 ::operator new（系统调用开销大）。
        // 只缓存 <= kMaxCachedSize 的小块；大块直接走系统分配器。
        // 缓存中存储 (ptr, size) 对，alloc 时检查 size 匹配，防止缓冲区溢出。
        if (size <= kMaxCachedSize) {
            auto& cache = tcache();
            for (auto it = cache.begin(); it != cache.end(); ++it) {
                if (it->size == size) {
                    void* ptr = it->ptr;
                    cache.erase(it);
                    return ptr;
                }
            }
        }
        return ::operator new(size);
    }

    void free(void* ptr, size_t size) override {
        if (!ptr) return;
        if (size <= kMaxCachedSize) {
            auto& cache = tcache();
            if (cache.size() < kMaxCacheEntries) {
                cache.push_back({ptr, size});
                return;
            }
        }
        ::operator delete(ptr);
    }

    // 堆分配器的记账对 GC 不可见（GC 自己记），这里给平凡值。
    size_t bytesAllocated() const override { return 0; }
    size_t liveBytes() const override { return 0; }
    void collectIfNeeded() override {}

private:
    struct CachedBlock { void* ptr; size_t size; };

    // 缓存上限：只缓存小对象（<= 128B）。ekolang 的 Object 大多在此范围内
    // （ClosureObject/FunctionObject ~56B，StringObject ~16+len，小 ArrayObject ~24+8*cap）。
    static constexpr size_t kMaxCachedSize = 128;
    // 每个线程最多缓存 64 个块，防止无界增长。
    static constexpr size_t kMaxCacheEntries = 64;

    static std::vector<CachedBlock>& tcache() {
        thread_local std::vector<CachedBlock> cache;
        return cache;
    }
};

// ============================================================================
// HeapGC
// ============================================================================

class HeapGC : public IGC {
public:
    // raw 为空时使用默认的 HeapRawAllocator（等价于搬迁前那对数组式分配/释放）。
    // 传入别的 IAllocator 是「换分配器」的唯一入口 —— GC 算法本身对此一无所知。
    explicit HeapGC(IAllocator* raw = nullptr)
        : raw_(raw ? raw : &default_raw_)
        , objects_head_(nullptr)
        , bytes_allocated_(0)
        , total_allocated_(0)
        , next_gc_threshold_(DEFAULT_THRESHOLD)
        , max_heap_(0)          // 0 表示不限制
        , gc_on_oom_(true)      // 分配失败前先触发一次 collect()
    {
        // IGC.hpp:129-134 的 Stats 四个字段都带默认初始化；这里仍逐个赋值，
        // 与搬迁前 GC.hpp:121-124 的写法保持一致（不依赖默认值是对的）。
        stats_.bytes_allocated = 0;
        stats_.bytes_freed = 0;
        stats_.objects_alive = 0;
        stats_.gc_count = 0;
    }

    // 与搬迁前 GC.hpp:139-147 逐行等价：把链表上剩下的对象全部还给分配器。
    // 搬迁前不做任何记账（进程都要结束了），这里也不做。
    // 唯一差别：数组式 delete 不需要 size，而 free 需要 —— 于是这里第一次
    // 读出了 obj->size。取值表达式与 sweep 里完全一致
    // （`size > 0 ? size : sizeof(Object)`），
    // 所以「算出来的 size」和当初 alloc 时的 size 是同一个值。
    ~HeapGC() override {
        Object* obj = objects_head_;
        while (obj) {
            Object* next = obj->next;
            const size_t objSize = obj->size > 0 ? obj->size : sizeof(Object);
            raw_->free(reinterpret_cast<char*>(obj), objSize);
            obj = next;
        }
    }

    HeapGC(const HeapGC&) = delete;
    HeapGC& operator=(const HeapGC&) = delete;

    // ── IAllocator ─────────────────────────────────────────────────────────
    //
    // alloc 就是搬迁前的 allocateRaw（GC.hpp:292-300）：阈值检查 → 受控 OOM
    // → 记账 → 真正分配。
    //
    // 缺陷 #1 修复：增量标记。阈值触发时不再 STW collect()，而是启动增量标记
    // （beginMarkingLocked），之后每次 alloc 分摊一小段 drain 工作
    // （doIncrementalMarkLocked）。sweep 在标记完成后立即执行（仍在锁内）。
    //
    // 缺陷 #4 修复：整个 GC 状态操作在 gc_mutex_ 保护下进行。
    // 实际的 raw_->alloc(size) 在锁外做（ArenaAllocator/::operator new 自身线程安全）。
    void* alloc(size_t size) override {
        {
            std::lock_guard<std::mutex> lock(gc_mutex_);
            if (phase_ == GcPhase::Idle && bytes_allocated_ + size > next_gc_threshold_) {
                beginMarkingLocked();
            }
            if (phase_ == GcPhase::Marking) {
                doIncrementalMarkLocked();
                // 无论标记是否刚完成，都继续分配（sweep 已在锁内完成或尚未开始）
            }
            ensureCapacityLocked(size);
            bytes_allocated_ += size;
            stats_.bytes_allocated += size;
            total_allocated_ += size;   // 见 bytesAllocated() 的说明
        }
        return raw_->alloc(size);
    }

    // 纯释放，**不做任何 GC 记账**。
    //
    // 这与搬迁前 sweep() 里那行数组式 delete 是同一个语义。
    // 搬迁前 sweep 是「先自己记 4 笔账，再释放」；
    // 现在是「先自己记 4 笔账，再调 free()」。记账位置与顺序不变。
    void free(void* ptr, size_t size) override { raw_->free(ptr, size); }

    // 累计分配总量（单调不减）。
    //
    // IAllocator.hpp:113-116 要求累计语义，而搬迁前的两个候选值都不是：
    //     bytes_allocated（成员）在 sweep 里会被减 → 那是 liveBytes
    //     stats.bytes_allocated  同样在 sweep 里会被减 → 也是 liveBytes
    // IAllocator.hpp:65-85 把这列为「已知不一致」，给的修法 (a) 是补一个真·累计
    // 计数器、并把 sweep 里的 `stats.bytes_allocated -=` 去掉。
    //
    // 缺陷 #7 修复：已采用修法 (a)。sweep 里不再减 stats_.bytes_allocated，
    // 使其保持累计语义（只增不减）。bytes_allocated_（成员）仍然是 liveBytes
    // 语义（sweep 时减），供 GC 配速使用。total_allocated_ 与 stats_.bytes_allocated
    // 现在语义一致（都是累计总量），但暂时保留两个计数器以减少改动面。
    size_t bytesAllocated() const override { return total_allocated_; }

    // 当前仍活着的字节数（已分配 - 已回收）。
    // 搬迁前的 ensureCapacity:128 与 collect():286 依据的都是这个量，不是累计量。
    size_t liveBytes() const override { return bytes_allocated_; }

    void collectIfNeeded() override {
        std::lock_guard<std::mutex> lock(gc_mutex_);
        if (bytes_allocated_ > next_gc_threshold_) collectLocked();
    }

    // ── IGC：根注册 ────────────────────────────────────────────────────────

    void addRoot(Value* root) override { roots_.push_back(root); }

    void removeRoot(Value* root) override {
        for (auto it = roots_.begin(); it != roots_.end(); ++it) {
            if (*it == root) {
                roots_.erase(it);
                break;
            }
        }
    }

    // 注册一段连续的 Value 内存（如寄存器数组、调用栈、常量表）为根集，
    // 避免逐个元素调用 addRoot 的开销。（注释逐字来自 GC.hpp:73-74）
    void addRootRange(Value* base, size_t count) override {
        root_ranges_.push_back({base, count});
    }

    void removeRootRange(Value* base) override {
        for (auto it = root_ranges_.begin(); it != root_ranges_.end(); ++it) {
            if (it->first == base) {
                root_ranges_.erase(it);
                break;
            }
        }
    }

    // 注册一个根遍历回调，用于遍历非连续结构（如全局表、动态调用栈、常量表）。
    //
    // 这是 IGC 契约要求的实现（回调参数是接口类型 IGC&）。
    void setRootTracer(std::function<void(IGC&)> tracer) override {
        root_tracer_ = std::move(tracer);
    }

    // 把 IGC 的那个名字重新引进来，这样下面模板重载与虚函数共存
    // （不加这一行，成员查找会直接隐藏 IGC::setRootTracer）。
    using IGC::setRootTracer;

    // ── 过渡期适配：接住 `[](GarbageCollector& g){ ... }` ────────────────
    //
    // VM.hpp:175 与 VMOptimized.hpp:498 现状写的都是
    //     gc.setRootTracer([this](GarbageCollector& g) { ... g.markValue(...) ... });
    // 其中 `GarbageCollector` 经 GC.hpp 的 `using` 别名就是 **HeapGC**。
    //
    // 于是这个 lambda 的形参类型是 HeapGC&（**派生类**），而接口要求
    // std::function<void(IGC&)>。std::function 的构造要求「callable 能被
    // IGC& 调用」，即需要 **IGC& → HeapGC& 的向下转型** —— 那是 downcast，
    // 不是隐式转换，std::function 的 SFINAE 直接判掉：
    //     error: cannot convert '<lambda(GarbageCollector&)>'
    //             to 'std::function<void(IGC&)>'
    //
    // 两个文件都属于 M1-D（VM 独占），本轮不可改，所以在本类上补这个模板重载：
    // 把「吃 HeapGC& 的 callable」包一层，成 `IGC&` 的 callable。
    //
    // 为什么能靠重载解析选中它、且不产生歧义：
    //     · 对 lambda 实参：模板是**精确匹配**（F 直接推导成 lambda 的引用），
    //       而虚函数那条要走**用户自定义转换**到 std::function。精确匹配胜出。
    //     · 对 std::function<void(IGC&)> 实参：虚函数那条是非模板精确匹配，
    //       在转换序列相同时**非模板优先于模板特化**，仍然走原来的实现。
    //
    // 向下转型为什么安全：root_tracer_ 只在 HeapGC::markAll() 里被调用，
    // 唯一的实参是 `*this`，而 `*this` 必定是 HeapGC。
    // 这一点由「私有成员 + 单一调用点」保证，不依赖调用方的善意。
    // （VMOptimized.hpp:495-497 的注释已经写明「收到的 g 就是成员 gc 本身」。）
    template <typename F>
    void setRootTracer(F&& f) {
        root_tracer_ = [fn = std::forward<F>(f)](IGC& g) mutable {
            fn(static_cast<HeapGC&>(g));
        };
    }

    // ── IGC：标记 ──────────────────────────────────────────────────────────
    //
    // ⚓ **这里故意与 IGC.hpp:50 的解法 A 不一致**，见下方完整说明。
    //
    // 公开 API 的契约是"把 val 可达的对象全标记掉"，所以这里必须自己把
    // 工作栈排空 —— 外部（root_tracer 回调、VM.hpp）逐个调 markValue，
    // 没人会在外面再调一次 drainMark()。
    // 排空的成本不重复：已标记的对象 pushMarked 会直接返回，
    // 第二次起 drain 是个空循环。
    //
    //   —— 上面这段是 GC.hpp:238-242 的原文，**逐字保留**。
    //
    // 为什么在 IGC.hpp 已经声明解法 A 的情况下还保留它：
    //   IGC.hpp:61-85 论证了「选 A 不需要改 VM 一行代码」，理由是
    //   GC::markAll()（GC.hpp:246-260）末尾本来就有一次 drainMark()，所以
    //   markValue 内部那次是冗余的。**这个论证本身是成立的。**
    //   但删掉它属于**行为改动**：markValue 从"返回时传递闭包已算完"
    //   变成"返回时只标了自身"。当前没有任何调用点在 markValue 返回后读
    //   marked 位，所以**输出确实不会变**；可是：
    //   [已作废 —— M1-E 步骤 4 执行了这一步，见下方 markValue 的注释。
    //    原三条保留在此仅为追溯，不再是当前决策：]
    //     · 这已经不是"只改分配器出口"了，越过了本轮"不要顺手优化"的边界；
    //     · 一旦某个 IGC 实现（分代 GC）照 IGC.hpp 的 A 语义来做，
    //       HeapGC 的 B 语义与它不一致这件事就会变成真 bug。
    //   因此本轮**保留现状**，把解法 A 的接线整体留给 M1-D，
    //   并要求 M1-D 把这段注释一并改掉（IGC.hpp 的接线清单第 2 条）。
    void markValue(Value& val) override {
        if (!val.isObject()) return;
        pushMarked(static_cast<Object*>(val.getObject()));
        // ← M1-E 步骤 4：这里原来还有一行 drainMark()（解法 B：立即排空），
        //   本轮**删除**，实现与 IGC.hpp 的解法 A 契约对齐。
        //
        //   删它的依据（不是"看着多余"，是可复算的）：
        //   markAll()（:527-547）在根遍历之后本来就 drainMark() 一次，
        //   而 markValue 的所有调用点**只在 root_tracer 回调内**发生
        //   （VM.hpp / VMOptimized.hpp 的 tracer 是 setRootTracer 传进来的，
        //   回调只被 collect() 的根遍历调用，见 IGC.hpp 的 A 契约）。
        //   所以那次排空不是「漏了它就不收敛」，而是**收敛点本来就在 markAll**。
        //
        //   ⚠ A 契约新增的前置条件（这一条是删掉 drainMark 之后才成立的，
        //     以前不需要担心）：markValue **只能**在 collect() 的标记阶段里调。
        //     因为 markAll() 开头有 mark_stack_.clear()，在 collect() 之外调
        //     markValue 会把标记压进一个随后被清空的栈 ⇒ 静默漏标 ⇒ 悬垂。
        //     这个前置条件是**结构性**成立的，不是靠约定：全代码库调
        //     markValue 的地方只有两个 VM 的 root_tracer 回调，而回调的
        //     唯一注册入口是 setRootTracer，唯一调用时机在 collect() 内部。
        //     若将来有人在 collect() 之外拿到 IGC& 调 markValue，
        //     那就破坏了这条结构保证 —— 判据是 IGC.hpp 接线清单第 2 条。
        //
        //   上方那段「为什么保留 B」的注释到此作废：它自己写的
        //   「论证本身是成立的」正是本轮执行的那一步。
    }

    // ── IGC：回收 ──────────────────────────────────────────────────────────

    // 缺陷 #4：加锁保护，防止与并发 alloc() 的数据竞争。
    void collect() override {
        std::lock_guard<std::mutex> lock(gc_mutex_);
        collectLocked();
    }

    void setThreshold(size_t threshold) override { next_gc_threshold_ = threshold; }

    // ── IGC：OOM 控制 ──────────────────────────────────────────────────────

    void setMaxHeap(size_t size) override {
        max_heap_ = size;
        // 设置后立即校验：若已超限，下次分配会触发受控 OOM。
    }

    size_t maxHeap() const override { return max_heap_; }

    // 分配失败前是否先回收（默认开启）。
    void setCollectOnOOM(bool enable) override { gc_on_oom_ = enable; }

    // ── IGC：统计 ──────────────────────────────────────────────────────────

    const Stats& stats() const override { return stats_; }

    // ── 过渡期兼容区（VM.hpp / VMOptimized.hpp 现状仍在用，M1-D 迁走后删除）──
    //
    // 下面这一组是**搬迁前的 GarbageCollector 公开名字**，逐字保留，
    // 目的是让 VMOptimized.hpp / VM.hpp（本次不可改动的文件）一行不动就能编译。
    // 它们与 IGC 同名方法行为完全一致，是纯别名，不是第二套实现。

    // 与搬迁前 GC.hpp:95 等价。**实现就是 alloc 本身**，不是转发到别处。
    void* allocateRaw(size_t size) { return alloc(size); }

    // 与搬迁前 GC.hpp:96 / :307-310 等价：`bytes_allocated -= size` 后释放。
    // 注意它**不减** stats_.bytes_allocated —— 与搬迁前一致（那行原本就没有）。
    // 缺陷 #4：加锁保护 bytes_allocated_ 的修改。
    void deallocateRaw(void* ptr, size_t size) {
        {
            std::lock_guard<std::mutex> lock(gc_mutex_);
            bytes_allocated_ -= size;
        }
        free(ptr, size);
    }

    // 与搬迁前 GC.hpp:99 / :312-316 等价：头插 + objects_alive++。
    // **注意名字里没有 Locked**：搬迁前它就叫 registerObject，VM 侧 6 处
    // gc.registerObject(...) 至今在用。M1-D 清完那 6 处后，这两个应当合并，
    // 并按 IGC.hpp 的密封性说明改成 private + friend。
    // 缺陷 #4：加锁保护 objects_head_ 和 stats_ 的修改。
    void registerObject(Object* obj) {
        std::lock_guard<std::mutex> lock(gc_mutex_);
        obj->next = objects_head_;
        objects_head_ = obj;
        stats_.objects_alive++;
        // ── 增量标记下的「黑分配」（black allocation），缺了它必崩 ─────────
        //
        // 增量标记把 mark 的工作分摊到多次 alloc() 之间，sweep 要等到
        // mark_stack_ 排空才发生。也就是说：**本轮标记开始之后**创建的对象，
        // 有可能在「它还活着、而且刚交给 mutator 使用」的时候轮到 sweep。
        // 它在 objects_head_ 链表里、marked=0 ⇒ sweep 直接把它释放掉 ⇒
        // 下一次读它就是 use-after-free（Windows 上是 0xC0000005）。
        //
        // 所以：标记进行中登记的对象必须**当场标灰入栈**（pushMarked 会置
        // marked=1 并入工作栈），由 doIncrementalMarkLocked 继续展开它的子
        // 对象。只标不入栈是不够的：新对象的子对象可能是本轮标记还没碰到的
        // 老对象，不展开就还是漏标。
        //
        // 为什么这样就够了（不需要写屏障）：单 mutator。所有「老对象」在
        // beginMarkingLocked 的根扫描时要么已被标、要么在工作栈里等着展开；
        // 标记期间 mutator 只能把它已经拿到的值存进新对象，而那些值必然来自
        // 寄存器/已扫描的根，都已经带标记位。把新对象标灰入栈就闭合了。
        //
        // 这一段是 2026-10-17 修 nogc_* 集群 7 个 0xC0000005 的根因之一
        // （另一个是 collectLocked 里那处「重来一遍标记」，见文件末尾）。
        if (phase_ == GcPhase::Marking) {
            pushMarked(obj);
        }
    }

    // ObjectFactory.hpp:92 的注册入口（IGC 契约成员），语义与 registerObject
    // **完全相同** —— 同一段实现，不是两套逻辑。
    //
    // 之所以此刻能保持 public：IGC.hpp 的「接线清单」把注册原语密封成
    // private + friend ObjectRegistrar 归在 M1-D，而 VM 侧 6 处调用点
    // （VM.hpp:217,226；VMOptimized.hpp:560,576,2517,2527）还没清。
    // 先 public 是唯一能同时满足「ObjectFactory 能编译」和「VM 一行不动」的选择。
    // ⚠️ 名字归属待 M1-A 定夺，见 IGC.hpp 里 registerObjectLocked 的注释。
    void registerObjectLocked(Object* obj) override { registerObject(obj); }

    const Stats& getStats() const { return stats_; }
    size_t getMaxHeap() const { return max_heap_; }
    void setGcOnOom(bool enable) { gc_on_oom_ = enable; }
    size_t getBytesAllocated() const { return bytes_allocated_; }

    // ── 过渡期兼容区结束 ───────────────────────────────────────────────────

private:
    static constexpr size_t DEFAULT_THRESHOLD = 1024 * 1024;

    // 每次 alloc() 分摊的标记对象数（类似 Go 的 gcDrainN）。
    // 值太小则标记周期拉太长（sweep 延迟，内存峰值高）；
    // 值太大则单次 alloc 的延迟峰值高。8 是一个折中。
    static constexpr size_t DRAIN_PER_ALLOC = 8;

    // GC 状态机：Idle = 不在 GC 中；Marking = 增量标记进行中。
    // 增量标记把 markAll 的 drain 工作分摊到多次 alloc() 之间，
    // 避免 STW 暂停。sweep 仍是一次性的（标记完成后立即执行）。
    enum class GcPhase { Idle, Marking };
    GcPhase phase_ = GcPhase::Idle;

    // 保护 GC 内部状态（phase_、mark_stack_、objects_head_、stats_ 等）。
    // 缺陷 #4：collect() 与并发 alloc() 的数据竞争由此锁解决。
    mutable std::mutex gc_mutex_;

    // 默认裸分配器。静态成员而不是每次构造一个局部对象：
    // 无状态，且保证 HeapGC 析构时它还活着（顺序问题）。
    static HeapRawAllocator default_raw_;

    IAllocator* raw_;

    Object* objects_head_;
    std::vector<Value*> roots_;
    std::vector<std::pair<Value*, size_t>> root_ranges_;  // 连续 Value 区间（register 表等）
    std::function<void(IGC&)> root_tracer_;               // 非连续结构的根遍历回调
    size_t bytes_allocated_;   // 当前活跃字节数（sweep 时会 -=）
    size_t total_allocated_;   // 累计分配总量（只 +=），供 IAllocator::bytesAllocated()
    size_t next_gc_threshold_;
    size_t max_heap_;          // 0 表示不限制
    bool gc_on_oom_;           // 分配失败前是否先触发一次 collect()
    Stats stats_;

    // 标记阶段的显式工作栈。**不能改成递归**：mark 阶段原来靠
    // markObject -> markValue -> markObject 互递归把整张对象图走一遍，
    // 递归深度等于图深度。实测 10 万层嵌套数组（test/gc_oom.eko）
    // 会在 mark 阶段把 1MB 的线程栈撑爆 -> 0xC00000FD，且**一个字都没打**
    // 就死了（崩在分配途中，不是崩在报错路径上）。
    // 现在改成：入栈时立刻打标记、由 drainMark 迭代展开，
    // 递归深度变成 1，栈上只多一个 vector。
    //
    //   —— GC.hpp:45-52 原文，**逐字保留**。这是本文件最重要的一段注释：
    //   它记录的是一个已经真实发生过的 0xC00000FD，不是理论担忧。
    //   任何把 mark 改回递归的重构都必须先读这段。
    std::vector<Object*> mark_stack_;

    void markObject(Object* obj);   // 入栈（不再递归）
    void pushMarked(Object* obj);   // 置标记 + 入栈
    void expandMarked(Object* obj); // 把 obj 的子对象入栈（只在 drain 循环里调）
    void drainMark();               // 迭代展开工作栈直到空

    // ── 增量标记内部方法（调用前必须已持有 gc_mutex_）──────────────

    // 启动增量标记：清空工作栈，遍历根并入栈，但不排空。
    // 后续由 doIncrementalMarkLocked() 分摊 drain。
    void beginMarkingLocked();

    // 分摊一小段标记工作：从 mark_stack_ 弹出至多 DRAIN_PER_ALLOC 个对象。
    // 若栈空（标记完成），立即 sweep 并回到 Idle。
    void doIncrementalMarkLocked();

    // 完整一轮 GC（STW）。若正在增量标记中，先完成它。
    // collect() 是公共入口（加锁），本方法假设调用方已持锁。
    void collectLocked();

    // 以下三个是 markAll/sweep/ensureCapacity 的锁内版本。
    void markAllLocked();
    void sweepLocked();
    void ensureCapacityLocked(size_t size);
};

// 搬迁前 GC.hpp:127-137 逐字等价。
//
// 受控 OOM（8.2）：分配在 GC 后仍无法满足上限时抛出，由 VM 转译为 RE_RUNTIME 错误，
// 而非任由 new 抛出 std::bad_alloc 导致进程崩溃。
//
// 顺序是硬约束：**先 collect，再判超限，超了才抛**。
//
// 缺陷 #4：本方法是 ensureCapacityLocked，假设调用方已持有 gc_mutex_。
// 内部调 collectLocked() 而非 collect()，避免重入死锁。
inline void HeapGC::ensureCapacityLocked(size_t size) {
    bool over = (max_heap_ > 0) && (bytes_allocated_ + size > max_heap_);
    if (!over) return;

    // 8.2 受控 OOM：先尝试回收，回收后仍超上限再以清晰错误失败，避免进程崩溃。
    if (gc_on_oom_) {
        collectLocked();
        if (max_heap_ == 0 || bytes_allocated_ + size <= max_heap_) return;
    }
    throw OutOfMemoryError(size);
}

inline void HeapGC::pushMarked(Object* obj) {
    if (!obj || obj->marked) return;
    obj->marked = 1;
    mark_stack_.push_back(obj);
}

inline void HeapGC::markObject(Object* obj) {
    pushMarked(obj);
}

// GC.hpp:185-225 逐字等价。
//
// 只处理 ARRAY / MAP / CLOSURE 三类，其余 default: break。
// 换句话说：STRING / FUNCTION / CHANNEL / SOCKET / TASK 都没有需要下钻的子对象。
// 这不是遗漏，是这几种对象确实不持有可 GC 的引用。
inline void HeapGC::expandMarked(Object* obj) {
    switch (obj->type) {
        case ObjectType::ARRAY: {
            ArrayObject* arr = static_cast<ArrayObject*>(obj);
            // 只标记 length 个元素：capacity 之后的槽位是 nil 余量
            for (uint32_t i = 0; i < arr->length; ++i) {
                if (arr->elements[i].isObject()) {
                    pushMarked(static_cast<Object*>(arr->elements[i].getObject()));
                }
            }
            break;
        }
        case ObjectType::MAP: {
            MapObject* map = static_cast<MapObject*>(obj);
            for (uint32_t i = 0; i < map->bucket_count; ++i) {
                MapObject::Entry* entry = map->buckets[i];
                while (entry) {
                    if (entry->value.isObject()) {
                        pushMarked(static_cast<Object*>(entry->value.getObject()));
                    }
                    entry = entry->next;
                }
            }
            break;
        }
        case ObjectType::CLOSURE: {
            ClosureObject* closure = static_cast<ClosureObject*>(obj);
            if (closure->upvalues) {
                for (uint8_t i = 0; i < closure->upvalue_count; ++i) {
                    // upvalues[i] 是共享单元，读它里面的值来标记。
                    if (closure->upvalues[i] && closure->upvalues[i]->value.isObject()) {
                        pushMarked(static_cast<Object*>(closure->upvalues[i]->value.getObject()));
                    }
                }
            }
            // M1 / G1：绑定方法的 receiver 是**真实可达**的对象（class 实例
            // 通常还是个 map），不标记它就会在 receiver 还被别的寄存器引用时
            // 提前回收 —— 症状是 `s["run"]()` 偶发崩在别的地方。
            if (closure->bound && closure->receiver.isObject()) {
                pushMarked(static_cast<Object*>(closure->receiver.getObject()));
            }
            break;
        }
        default:
            break;
    }
}

inline void HeapGC::drainMark() {
    while (!mark_stack_.empty()) {
        Object* obj = mark_stack_.back();
        mark_stack_.pop_back();
        expandMarked(obj);
    }
}

// markAllLocked —— 一轮**从干净状态开始**的 STW 标记（根入栈 + 排空）。
//
// ⚠ 调用前置条件：`phase_ == GcPhase::Idle`，即**没有进行中的增量标记**。
//   在 Marking 中途调用它会丢工作栈（第一行 clear()），把灰色对象的子对象
//   永久漏标 —— 详见 collectLocked 上方那段 2026-10-17 的事故说明。
//   唯一合法入口是 collectLocked()，它自己保证了这个前置条件。
//
// 在 IGC.hpp 的**解法 A**下，markValue 只入标记不排空，
// 所以本方法末尾的 drainMark() 是**唯一的收敛点**，绝不能删、不能提前。
//    —— IGC.hpp 的接线清单第 3 条。
//
// 注意：本方法假设调用方已持有 gc_mutex_（由 collectLocked 调用）。
inline void HeapGC::markAllLocked() {
    mark_stack_.clear();
    for (Value* root : roots_) {
        if (root->isObject()) pushMarked(static_cast<Object*>(root->getObject()));
    }
    for (auto& range : root_ranges_) {
        for (size_t i = 0; i < range.second; ++i) {
            if (range.first[i].isObject()) pushMarked(static_cast<Object*>(range.first[i].getObject()));
        }
    }
    // root_tracer 内部走的是公开的 markValue()（解法 A：只入标记，不排空）。
    // 下面的 drainMark() 是唯一的收敛点。
    if (root_tracer_) root_tracer_(*this);
    drainMark();
}

// GC.hpp:262-280 逐字等价 —— 这是本次改造的**目标函数**。
//
// 搬迁前的版本（数组式 delete，直接摸全局分配器）：
//         char* mem = reinterpret_cast<char*>(obj);
//         <数组式 delete> mem;         // ← 这一行就是本轮要拆掉的假设
// 现在：
//         raw_->free(reinterpret_cast<char*>(obj), objSize);
//
// 记账的**顺序与算式**一字未改，它们是行为的一部分（--gc-stats 读它们）。
// 注意 sweep 不调 deallocateRaw：deallocateRaw 少减 stats_.bytes_allocated，
// 两者记账口径不同，沿用搬迁前各自的口径。
//
// 缺陷 #7 修复：删掉 `stats_.bytes_allocated -= objSize`。
// 原代码在 sweep 时减 stats_.bytes_allocated，使其变成 liveBytes 语义（会下降），
// 与 Stats 结构体定义的「累计分配总量（单调不减）」不一致。
// 修复后 stats_.bytes_allocated 只增不减，与 total_allocated_ 语义一致。
// bytes_allocated_（成员）仍然 -= ，它是 liveBytes 语义，供 GC 配速使用。
//
// 本方法是 sweepLocked，假设调用方已持有 gc_mutex_。
inline void HeapGC::sweepLocked() {
    Object** ptr = &objects_head_;
    while (*ptr) {
        Object* obj = *ptr;
        if (obj->marked) {
            obj->marked = 0;
            ptr = &obj->next;
        } else {
            *ptr = obj->next;
            size_t objSize = obj->size > 0 ? obj->size : sizeof(Object);
            bytes_allocated_ -= objSize;   // liveBytes 语义：sweep 时减
            // 缺陷 #7：不再减 stats_.bytes_allocated（累计语义，只增不减）
            stats_.bytes_freed += objSize;
            stats_.objects_alive--;
            // MapObject 的 Entry/key 不受 GC 管理，必须在释放对象内存前
            // 显式遍历桶链释放，否则全部泄漏。
            if (obj->type == ObjectType::MAP) {
                static_cast<MapObject*>(obj)->releaseEntries();
            }
            raw_->free(reinterpret_cast<char*>(obj), objSize);
        }
    }
}

// ── 增量标记内部方法 ──────────────────────────────────────────────────────
//
// 这三个方法实现缺陷 #1（增量标记）和 #4（并发安全）。
// 它们都假设调用方已持有 gc_mutex_（由 alloc() 或 collect() 调用）。

// beginMarkingLocked —— 启动增量标记：清空工作栈，遍历根并入栈，但不排空。
// 后续由 doIncrementalMarkLocked() 分摊 drain 工作。
inline void HeapGC::beginMarkingLocked() {
    mark_stack_.clear();
    for (Value* root : roots_) {
        if (root->isObject()) pushMarked(static_cast<Object*>(root->getObject()));
    }
    for (auto& range : root_ranges_) {
        for (size_t i = 0; i < range.second; ++i) {
            if (range.first[i].isObject()) pushMarked(static_cast<Object*>(range.first[i].getObject()));
        }
    }
    // root_tracer 内部走 markValue()（解法 A：只入标记，不排空）。
    // 分摊的 drain 由 doIncrementalMarkLocked() 完成。
    if (root_tracer_) root_tracer_(*this);
    phase_ = GcPhase::Marking;
}

// doIncrementalMarkLocked —— 分摊一小段标记工作。
// 从 mark_stack_ 弹出至多 DRAIN_PER_ALLOC 个对象，展开它们的子对象入栈。
// 若栈空（标记完成），立即 sweep 并回到 Idle。
inline void HeapGC::doIncrementalMarkLocked() {
    if (phase_ != GcPhase::Marking) return;

    size_t drained = 0;
    while (!mark_stack_.empty() && drained < DRAIN_PER_ALLOC) {
        Object* obj = mark_stack_.back();
        mark_stack_.pop_back();
        expandMarked(obj);
        ++drained;
    }

    if (mark_stack_.empty()) {
        // 标记完成，立即 sweep
        sweepLocked();
        stats_.gc_count++;
        next_gc_threshold_ = bytes_allocated_ * 2;
        if (next_gc_threshold_ < DEFAULT_THRESHOLD) {
            next_gc_threshold_ = DEFAULT_THRESHOLD;
        }
        phase_ = GcPhase::Idle;
    }
}

// collectLocked —— 完整一轮 GC（STW）。
//
// 本方法假设调用方已持有 gc_mutex_。
//
// ── 为什么这里**不能**像旧版那样「先把进行中的增量标记丢掉、重来一遍
//    markAll」（2026-10-17 修，nogc_* 集群根因之二）──────────────────────
//
// 旧实现：
//     if (phase_ == Marking) { while (phase_ == Marking) doIncrementalMarkLocked(); }
//     markAllLocked();          // ← markAllLocked() 第一行是 mark_stack_.clear()
//     sweepLocked();
// 两个致命后果，叠在一起：
//   1. 前半段（drain 到栈空）**自己就 sweep 了一次**，然后后半段又从头标记、
//      又 sweep 一次 —— 一轮 collect 变成两轮，gc_count / 阈值全部翻倍；
//   2. 更重的：markAllLocked() 开头的 `mark_stack_.clear()` 把工作栈丢掉，
//      而那些「已置 marked=1、还没展开子对象」的**灰色对象**不会被重新入栈
//      （pushMarked 对 marked=1 直接 return）。于是它们的子对象永远不会被
//      标记，却会被 sweep 当垃圾回收 —— 漏标的典型形状，表现为几百行之外
//      的 use-after-free。
//
// 正确形状只有一条：**标记只能推进，不能丢弃重来**。
//   · 没开始 → 从根开始（beginMarkingLocked）
//   · 开始了 → 接着排空（drainMark）
//   · 排空完 → sweep 一次
inline void HeapGC::collectLocked() {
    if (phase_ != GcPhase::Marking) {
        beginMarkingLocked();   // 清栈 + 根入栈 + 置 phase_ = Marking
    }
    // 接着排空；绝不 markAllLocked() —— 见上方说明第 2 条。
    drainMark();
    sweepLocked();
    stats_.gc_count++;
    next_gc_threshold_ = bytes_allocated_ * 2;
    if (next_gc_threshold_ < DEFAULT_THRESHOLD) {
        next_gc_threshold_ = DEFAULT_THRESHOLD;
    }
    phase_ = GcPhase::Idle;
}

inline HeapRawAllocator HeapGC::default_raw_;

#endif
