#ifndef NONE_GC_HPP
#define NONE_GC_HPP

// ============================================================================
// NoneGC —— 「不回收」GC 策略（规格书 §6.2 / §5.2）
// ============================================================================
//
// 语义一句话：**分配了就不还，程序结束时整块还给操作系统。**
// 由 `--gc=none` 打开。
//
// 为什么这个策略值得单独存在（§3.3 决策三 + §6.2）：C++ 迁移者要的是**内存
// 确定性** —— 想要「我 alloc 了 10MB，就一定占 10MB，没有 GC 停顿 unpredictably
// 地吃掉我的 CPU」。本策略给出的正是这个：分配是 O(1) 的指针碰撞，**没有任何
// 遍历，停顿为 0**；代价是必须自己保证不无限分配。
// 配套的语言级显式释放语法（`using` / `defer`，§6.3）本轮不做。
//
// ── 与 HeapGC 的关系：为什么**不**共享标记算法 ───────────────────────────
//
// 任务书明确要求「NoneGC 不应该和 HeapGC 共享标记算法 —— 它压根不需要标记」。
// 同意，而且这不只是风格问题，三条理由：
//
//   1. 共享就得共享 markObject / pushMarked / drainMark / markAll /
//      expandMarked 整套（HeapGC 里那一组私有成员及其 inline 定义）。
//      NoneGC 一个都不用。继承过来就是几十行死代码，而死代码会被后来的人
//      误读成「这条路径也会标记」。
//   2. `marked` 标志会变成**共享可变状态**：mark-sweep 在 `sweep()` 里靠
//      `if (obj->marked) { obj->marked = 0; ... }` 就地清标志。两个 GC 实例
//      交替作用于同一批对象时，清标志的时机不同会直接产生错标。markValue
//      只入标记不排空的「解法 A」（IGC.hpp 里那段设计说明）把这个窗口拉得更长。
//   3. 规格书 §5.5 明确「不要顺手优化，这轮只改分配器出口，不改算法」。
//      从 HeapGC 里抠方法出来继承，等于把这条禁令从内部绕过去了。
//
// **这一段刻意只写符号名、不写行号。** HeapGC.hpp / IGC.hpp 在本轮期间被另一条
// 线反复重写（类名 GarbageCollector → HeapGC，行号整体位移），写死的坐标必然
// 过期，而过期的坐标比没有坐标更坏：读者会照着搜一个不存在的位置，然后开始
// 怀疑这段说明是不是编的。核对方式：按符号搜（`grep -n 'drainMark' HeapGC.hpp`）。
//
// 真正该共享的是**簿记**，本文件照搬了三样（理由逐条给）：
//   · 对象链表形状：`Object* next` 头插（与 HeapGC 的 `registerObject` 同形）
//   · registerObject 的语义：头插 + objects_alive++（同上，同一个函数）
//   · 「分配与构造分成两步」：raw 内存由 alloc 给、对象由 create 填
//     （HeapGC 的 `allocateRaw` + ObjectFactory.hpp 里那四个 create(..., IGC*)），
//     理由**原文照抄**：将来换内存池时构造侧不用改。
//
// 为什么**不**继承 GarbageCollector / HeapGC 再把 mark 掏空：它的 `alloc`
// 里写着
//     if (bytes_allocated_ + size > next_gc_threshold_) { ... collect(); }
// 这一行在「不回收」策略下是纯粹的浪费，而且会把 gc_count 刷成一个毫无
// 意义的数字。继承它就得改它，一改就违反 §5.5。
//
// ── 对象工厂为什么不写在本文件里 ──────────────────────────────────────────
//
// Object.hpp 里那段说明已经把这件事分给 core/ObjectFactory.hpp 了：
//     「三个带 gc 参数的 create 重载**只在这里声明**，实现在
//      core/ObjectFactory.hpp……Object.hpp 是纯值/对象定义，不该知道 GC 的存在」
// 而 core/ObjectFactory.hpp 已落地（里面有四个 create(..., IGC*) 的 inline
// 定义，以及一个调 `gc.registerObjectLocked(obj)` 的 registerOnce）。
// 所以本文件**不再自带工厂** —— 那会是同一件事的第三份实现，而第三份一定
// 会变成没人更新的那一份。
//
// 连带一个规格书缺口（**已由对方补上，此处留档**）：曾一度**IGC 接口里没有
// 「登记对象」的方法**。当时的全部虚函数是 alloc/free/bytesAllocated/
// liveBytes/collectIfNeeded/addRoot×3/removeRoot×2/setRootTracer/markValue/
// collect/setThreshold/setMaxHeap/maxHeap/setCollectOnOOM/stats —— 没有任何
// 一个能把新对象挂进 GC 的对象链表。也就是说 ObjectFactory.hpp **无法只对着
// IGC 写出来**，它必须依赖某个具体实现。
//
// 这个判断不是我推测的：HeapGC 那边在同期也自己写了
//     「?? 规格书 IGC.hpp 目前**没有** registerObjectLocked
//      … 如果 ObjectFactory.hpp 不 include 头文件声明会失败」
// 两条线各自独立撞到同一堵墙上，墙是真的。对方随后在 IGC.hpp 里补上了纯虚
// `registerObjectLocked`，见本文件的实现。**§5.2 应当把这一条写进接口定义。**
//
// ── 根集合为什么不遍历 ─────────────────────────────────────────────────────
//
// `setRootTracer` 存回调并在 `collect()` 时调用。虽然 markValue 在 NoneGC 里
// 是空操作，但调用 tracer 保持语义一致：其他 GC 实现（如 HeapGC）在 collect
// 时会调用 tracer，NoneGC 也应如此，这样 VM 侧的 tracer 代码在两个策略下
// 行为一致。
//
// 根集合**照收不误**（addRoot / addRootRange 正常记录），只是 collect 时不读。
// 保持数据在手是有意的：§6.3 的 `using` 将来需要知道自己逃逸了什么，
// 那时不用重新加接口。
//
// 语义选择 A（IGC.hpp 里那段「解法 A」的设计说明：markValue 只入标记、
// 收敛交给 collect 末尾）对本类**完全无影响**：markValue 是空实现，
// collect 不排空，两边都不做事。
// 这一版解法选得对 —— 如果选的是 B（markValue 内部排空），本类也得在
// markValue 里写一个空的 drain，形状上就没这么干净了。
//
// ── 已知代价（§6.2 写了，这里给出可算的量）──────────────────────────────
//
// `test/gc_oom.eko` 造 10 万层嵌套数组：
//     var a = [1..10]  →  sizeof(ArrayObject)=24 + slotsFor(10)=24 槽 × 16
//                       = 24 + 384 = **408 字节/层**（408 这个数已被
//                       --max-heap 实测印证，见报告 §8）
//     10 万层          = **40,800,000 字节 ≈ 38.9 MiB**
//
// 但「arena 必然 OOM」这个预测**未必成立**，理由：mark-sweep 在这个用例里
// 也回收不到什么 —— 每层都被下一层的 `a[0] = chain` 串起来，整条链可达。
// 两种策略的差别只落在循环里的**临时垃圾**（mark-sweep 会收，arena 不会）。
// 本轮**无法实测**（接线被两个 VM 头文件里那个形如 `HeapGC gc;` 的**按值成员**
// 挡住，见报告 §5），所以这里只给算式，不给结论。
// ============================================================================

#include <functional>
#include <utility>
#include <vector>

#include "ArenaAllocator.hpp"
#include "GcOptions.hpp"      // 策略枚举与两个解析器（main.cpp 只 include 它，不碰本文件）
#include "IGC.hpp"            // 本类实现的接口（另一条线负责，20:53:18 落地）
#include "Object.hpp"         // 只有本文件这一层合法地看到对象模型（见上面的 §5.2 缺口）

using std::size_t;

// GcStrategy / GcOptions / parseGcStrategy / parseByteSize / gcOptions
// 全部在 GcOptions.hpp 里定义，本文件只使用、不重复声明。
// 拆出去的理由见 GcOptions.hpp 的文件头：**main.cpp 不能 include 本文件**。
// 这条约束在 21:09 之前是**真实的**：那时 interpreter/vm/GC.hpp 的第 12-20 行
// 还重复定义着 OutOfMemoryError，而 main.cpp 经 Interpreter.hpp 必然包含它，
// 于是同时引入 core/OutOfMemoryError.hpp 就是 redefinition 硬错误。
// （21:09 对方把 GC.hpp 改成 65 行的迁移说明 stub，那份重复定义随之删掉，
//  约束解除了；但依赖它的分层是好的，所以保留 GcOptions.hpp 这个叶子头。）

// ── NoneGC 本体 ────────────────────────────────────────────────────────────

class NoneGC : public IGC {
public:
    explicit NoneGC(size_t arenaBlockSize = ArenaAllocator::DEFAULT_BLOCK_SIZE)
        : arena_(arenaBlockSize) {
        // IGC.hpp:126-134 的 Stats 四个字段都带默认初始化，不依赖构造函数赋值。
        // 这里显式写一遍是为了让「bytes_freed 恒为 0」这件事在代码里可见，
        // 而不是靠读者去推。
        stats_.bytes_freed = 0;   // 恒为 0：本策略永不释放
    }

    // 不释放任何对象。arena 的块在 ArenaAllocator 析构时整块还给系统。
    ~NoneGC() override = default;

    // ── IAllocator ──────────────────────────────────────────────────────────

    void* alloc(size_t size) override { return arena_.alloc(size); }

    // 转发给 arena。只有「正好是当前块最后一次分配」才真正生效（LIFO 回退），
    // 其余忽略并计数 —— 理由见 ArenaAllocator.hpp 文件头「free() 的诚实说明」。
    void free(void* ptr, size_t size) override { arena_.free(ptr, size); }

    size_t bytesAllocated() const override { return arena_.bytesAllocated(); }
    size_t liveBytes() const override { return arena_.liveBytes(); }
    void collectIfNeeded() override {}

    // ── IGC ─────────────────────────────────────────────────────────────────

    void addRoot(Value* root) override { if (root) roots_.push_back(root); }

    void removeRoot(Value* root) override {
        for (auto it = roots_.begin(); it != roots_.end(); ++it) {
            if (*it == root) { roots_.erase(it); return; }
        }
    }

    void addRootRange(Value* base, size_t count) override {
        if (base && count) root_ranges_.emplace_back(base, count);
    }

    void removeRootRange(Value* base) override {
        for (auto it = root_ranges_.begin(); it != root_ranges_.end(); ++it) {
            if (it->first == base) { root_ranges_.erase(it); return; }
        }
    }

    // 存下来并在 collect() 时调用。
    // 虽然 markValue 在 NoneGC 里是空操作，但调用 tracer 保持语义一致：
    // 其他 GC 实现（如 HeapGC）在 collect 时会调用 tracer，NoneGC 也应如此，
    // 这样 VM 侧的 tracer 代码在两个策略下行为一致。
    void setRootTracer(std::function<void(IGC&)> tracer) override {
        root_tracer_ = std::move(tracer);
    }

    // 什么都不做。这不是「还没写」，是**语义上就该什么都不做**：没有标记就没有
    // 可达性，也就没有「标记一个对象」这个动作。保留它是为了满足 IGC 契约，
    // 让 VM 侧的 root tracer 代码在两个策略下能一字不改地跑（IGC 的
    // `markValue(Value&)` 取值引用，是为了给压缩型 GC 留回写转发指针的路，
    // 不是给本类用的）。
    void markValue(Value& val) override { (void)val; }

    // 只更新统计。**这是本策略的全部。**
    void collect() override {
        // gc_count 记的是 collect() 的**调用次数**，不是「真的回收了几次」。
        // 它在报告/--gc-stats 里必须换个名字呈现（collect 请求数），否则会
        // 显示一个不反映任何内存变化的 gc_count，看起来像 bug。
        collect_requests_++;
        // 这里**刻意不刷新** bytes_allocated / objects_alive —— stats() 自己
        // 会刷（见下）。放在这里刷等于让「stats() 返回陈旧值」这件事只在
        // 刚 collect 过的时候不发生，那是最容易漏测的形状。
        
        // 调用 root_tracer（如果已设置）。
        // 虽然 markValue 在 NoneGC 里是空操作，但调用 tracer 保持语义一致：
        // 其他 GC 实现（如 HeapGC）在 collect 时会调用 tracer，NoneGC 也应如此，
        // 这样 VM 侧的 tracer 代码在两个策略下行为一致。
        if (root_tracer_) {
            root_tracer_(*this);
        }
    }

    // 无效参数但**必须实现**（IGC 的 `setThreshold` 契约）。什么都不做，因为
    // 触发条件不存在。不静默糊过去：调用方（VM）传了 threshold，说明它以为
    // 自己在控制回收节奏，需要知道这个假设在 none 策略下不成立 —— 这一点写
    // 在这里，接线那一行的人会读到。
    void setThreshold(size_t bytes) override { (void)bytes; }

    void setMaxHeap(size_t bytes) override { arena_.setMaxHeap(bytes); }
    size_t maxHeap() const override { return arena_.maxHeap(); }

    // 同上：none 策略没有「OOM 前先回收」这回事，回收是空操作，所以这个开关
    // 没有可观察的效果（arena 的上限判定本来就不做回收）。
    void setCollectOnOOM(bool enable) override { (void)enable; }

    // **每次调用都从 arena 与对象计数刷新**，不返回陈旧值。
    //
    // 这是实测修掉的一个 bug：初版只在 collect() 里更新 stats，于是
    // 「分配 100 个对象之后、collect 之前」读 stats().bytes_allocated 拿到
    // 的还是 0。调用方（VM 的 --gc-stats，以及任何按 stats 决策的地方）会
    // 理所当然地以为它是当前值 —— GarbageCollector 的 stats() 就是随取随新的，
    // 接口形状一样而新鲜度不一样，比没有 stats 更危险。
    // 所以把「刷新」放进取值这个动作本身，而不是放进某个变更路径。
    const Stats& stats() const override {
        stats_.bytes_allocated = arena_.bytesAllocated();
        stats_.bytes_freed = arena_.bytesFreed();
        stats_.objects_alive = object_count_;
        stats_.gc_count = collect_requests_;
        return stats_;
    }

    // collect 请求数的直读版本（不经过 Stats）。给 --gc-stats 用 ——
    // 那个输出里必须叫「collect 请求数」而不是「GC 次数」，否则读的人
    // 会以为内存变过。
    size_t collectRequests() const { return collect_requests_; }

    // ── 对象接入点（见文件头「对象工厂为什么不写在本文件里」）────────────
    //
    // registerObject 是**本类的自有方法**（不在 IGC 接口里，接口只要求
    // registerObjectLocked）。保留它是因为「把对象挂进链表」这件事两个策略
    // 都要做，而把它抽到 IGC 之外的公共基类属于 M1-D 的重构范围。

    // 与 HeapGC 的 `allocateRaw` 等价：只给原始内存。
    // 「分配」与「构造」刻意分成两步（理由见 ObjectFactory.hpp 文件头里那段
    // 说明：将来换内存池时构造侧不用改），
    // arena 下没有 delete[]，但仍然分开，这样这段代码在换回 mark-sweep 时
    // 一字不用改。
    void* allocateRaw(size_t size) { return arena_.alloc(size); }

    // arena 永不归还；转发过去让 LIFO 回退与计数照常工作。
    void deallocateRaw(void* ptr, size_t size) { arena_.free(ptr, size); }

    // 与 HeapGC 的 `registerObject` 逐行等价：头插 + 计数。
    // 链表在 none 策略下**只用于诊断**（枚举对象、数对象），析构时**不遍历
    // 它做 delete[]** —— 内存由 arena 整块释放（ArenaAllocator.hpp 的
    // 「析构契约」说明了为什么可以不跑析构函数）。
    void registerObject(Object* obj) {
        if (!obj) return;
        obj->next = objects_head_;
        objects_head_ = obj;
        object_count_++;            // stats_.objects_alive 由 stats() 现场刷新
    }

    // IGC 的纯虚 `registerObjectLocked`，起因是 ObjectFactory.hpp 在调
    // `gc.registerObjectLocked(obj)`。
    //
    // 「Locked」在 HeapGC 里意味着「别在持有对象链表锁的时候调」
    // （那边的实现直接转调 registerObject）。**本类没有任何锁**，
    // 单线程执行字节码，所以这个后缀在这里不携带语义 —— 于是直接转调即可，
    // 而且这是唯一诚实的实现：假装它锁了什么会误导后来的读者。
    //
    // ⚠ 名字这件事 IGC.hpp 里的设计说明明确交给 M1-A 定：倾向从
    // registerObjectLocked 改成 registerObject。本类两个都实现了，
    // 所以无论怎么定，改名都不需要动我这边。
    void registerObjectLocked(Object* obj) override { registerObject(obj); }

    // raw 内存 + placement new + 挂链表。与 HeapGC 的 `allocate<T>()` 同形。
    template <typename T>
    T* allocate() {
        void* mem = allocateRaw(sizeof(T));
        T* obj = new (mem) T();
        registerObject(obj);
        return obj;
    }

    // ── arena 专有统计（供 --gc-stats / 报告 / 测试用）─────────────────────

    const ArenaAllocator& arena() const { return arena_; }
    size_t reservedBytes() const { return arena_.reservedBytes(); }
    size_t blockCount() const { return arena_.blockCount(); }
    size_t bytesFreed() const { return arena_.bytesFreed(); }
    size_t freeIgnoredCount() const { return arena_.freeIgnoredCount(); }
    size_t freeIgnoredBytes() const { return arena_.freeIgnoredBytes(); }
    size_t freeReclaimedCount() const { return arena_.freeReclaimedCount(); }
    size_t objectCount() const { return object_count_; }
    size_t rootCount() const { return roots_.size() + root_ranges_.size(); }

    // 诊断用：枚举当前所有对象。**返回的是内部链表**，调用方不得改写。
    const Object* objectsHead() const { return objects_head_; }

private:
    ArenaAllocator arena_;

    Object* objects_head_ = nullptr;                              // 诊断用
    size_t object_count_ = 0;                                   // 与 objects_head_ 同步递增
    std::vector<Value*> roots_;                                   // 收下不遍历
    std::vector<std::pair<Value*, size_t>> root_ranges_;          // 收下不遍历
    std::function<void(IGC&)> root_tracer_;                      // 收下并在 collect() 时调用

    // mutable 是**接口逼出来的**，不是「为了图省事」：
    // IGC 的 `stats()` 返回类型是 `const Stats&`，即返回**引用**。
    // 返回引用就意味着「这个对象的生命周期由我管」，所以调用方拿着它不会
    // 立刻看到值的变化 —— 想让它随取随新，只能在取值时原地改。
    // （若改成返回 Stats 值就随便改了，但接口不是这么定的，也不能改 ——
    //  那是另一条线的文件。）
    // 所以：stats() 每次调用时原地刷新，返回的引用始终指向当前真值。
    mutable Stats stats_{};
    size_t collect_requests_ = 0;   // collect() 被请求的次数（= stats().gc_count）
};

// ── 对齐自检 ────────────────────────────────────────────────────────────────
//
// ArenaAllocator 保证 arena 内存按 alignof(std::max_align_t) 对齐
// （IAllocator.hpp 里「返回值保证按分配请求的类型对齐」那条契约，allocator
// 实现是兑现）。而 arena 内存要被 placement-new 成 ekolang 的对象，所以
// 「arena 对齐 ≥ 对象对齐」是必须在编译期成立的不变量 —— 编译器的静态断言，
// 而不是文档里的一句话。
//
// 实测（本轮 g++ / x64）：alignof(std::max_align_t)=16，alignof(Object)=8，
// alignof(Value)=8，alignof(StringObject)=8，alignof(ArrayObject)=8，
// alignof(MapObject)=8，alignof(ClosureObject)=8。
// 所以这条断言当前是 16 ≥ 8，恒成立。**它是为了挡住将来某个对象类型变成
// 16+ 字节对齐时把 arena 打穿**，不是描述现状。
static_assert(alignof(std::max_align_t) >= alignof(Object),
              "arena 块对齐必须够 Object 用（IAllocator.hpp 的对齐契约）");
static_assert(alignof(std::max_align_t) >= alignof(Value),
              "arena 块对齐必须够 Value 用（Value 会被 placement-new 进 arena）");

#endif  // NONE_GC_HPP