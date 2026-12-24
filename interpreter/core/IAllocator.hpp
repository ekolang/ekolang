#ifndef IALLOCATOR_HPP
#define IALLOCATOR_HPP

#include "Value.hpp"
#include "OutOfMemoryError.hpp"
#include <cstddef>

// IAllocator —— 内存供给接口（规格书 §3.3 决策三、§5.1）
//
// ── 为什么与 IGC 分离 ──────────────────────────────────────────────────────
//
// 拆分依据是「关注点」，不是「实现难度」：
//
//   IAllocator  只回答「这块内存从哪来、还给谁」。它不认识对象、不认识
//               可达性、不认识根。它甚至不需要知道 Value 是什么 —— 唯一
//               的耦合是本文件包含了 Value.hpp，为了让 IGC 能在同一棵树里
//               复用类型（见下方依赖图）。
//
//   IGC        在 IAllocator 之上回答「哪些内存还活着」。它认识对象图、
//               认识根集合、认识标记/清扫/分代。
//
// 拆开的直接收益是**实现成本的不对称**（§3.3 的核心论点）：
//
//   - arena + 手动生命周期（无 GC）：只需要实现 IAllocator 的 2 个纯虚
//     方法（alloc / free），collectIfNeeded 有默认空实现，4 个统计方法
//     走平凡实现。**不需要碰对象图。**
//   - 完全不回收（NoneGC，§6.2）：同样是 IAllocator 换成 arena，
//     IGC 全部空实现。**几十行代码。**
//
// 如果把两者合成一个 IGC，那么「只要内存、不要 GC」的实现者被迫实现
// 整套标记/清扫虚函数，哪怕一个都用不上 —— 这正是要避免的成本。
//
// ── 依赖图（单向无环，本文件位于第 2 层）──────────────────────────────────
//
//   core/Value.hpp              仅依赖 <cstdint> <cstring>，无项目依赖
//        │
//        ▼
//   core/OutOfMemoryError.hpp    仅依赖 <stdexcept> <string> <cstddef>
//        │                        （为切断 IAllocator → vm/GC.hpp 的环而拆出）
//        ▼
//   core/IAllocator.hpp   ◄── 本文件
//        │
//        ▼
//   core/IGC.hpp
//        │
//        ▼
//   core/HeapGC.hpp        实现（不属于本任务）
//        │
//        ▼
//   core/ObjectFactory.hpp
//
// 本文件**不得** include core/Object.hpp，也不得 include vm/GC.hpp。
// 前者会把对象模型拖到底层；后者会经 Object.hpp 绕回本文件形成环。
//
// ── 关于不返回 nullptr ─────────────────────────────────────────────────────
//
// alloc() 失败时抛 OutOfMemoryError，**不返回 nullptr**。理由：
//   1. 与现状一致 —— GarbageCollector::ensureCapacity（vm/GC.hpp:127-137）
//      已经是抛异常，VMOptimized.hpp:2796 也已经是 catch 异常。
//   2. 返回 nullptr 会强迫每个调用点写 `if (!p)` 分支，而实际上
//      eko 源码语言里没有 nil 指针的传播路径，VM 里也没有对应的 opcode
//      语义 —— 那些分支要么是死代码，要么会在真实 OOM 时给出
//      「空引用解引用」这种掩盖了根因的崩溃。
//
// ── 与现有 GC 的一处**已知不一致**（接线时必须处理）────────────────────
//
// 本接口把 bytesAllocated() 定义为**累计**分配量（单调不减），
// 而 GarbageCollector 的同名成员**不是**这个语义：它的 sweep()
// （vm/GC.hpp:272-274）在回收时同时执行
//     bytes_allocated     -= objSize;      // 成员：活着的字节数
//     stats.bytes_allocated -= objSize;    // 统计：也被减了
// 于是现有的 bytes_allocated 实际等于 liveBytes，stats.bytes_allocated
// 也被减成了一个「会下降的累计量」。
//
// 也就是说：**现有 GC 满足 liveBytes()，但不满足 bytesAllocated()。**
// 接线时二选一，不要蒙混：
//   (a) 给 GarbageCollector 补一个真正的累计计数器（推荐；
//       stats 增量的源头在 allocateRaw:297-298，那里的 `+=` 保留，
//       再把 sweep 里的 `stats.bytes_allocated -=` 去掉即可）。
//   (b) 放弃累计语义，把 bytesAllocated() 定义成 liveBytes() 的别名 ——
//       接口就退化成两个同义方法，没有意义。
//
// 选 (a) 的副作用：--gc-stats 的输出会变（Interpreter.hpp:814）。
// 实测该输出**没有被任何 .expected 钉住**（printGCStats 目前也没有任何
// .eko 用例触发），所以改动是安全的，但要在同一次提交里说明。
class IAllocator {
public:
    virtual ~IAllocator() = default;

    // 分配 size 字节，返回**非空**且独占的指针。
    //
    // size == 0：必须返回一个**非空、可传给 free 的唯一指针**。
    // 不能返回 nullptr（见上），也不要求地址互不相同之外的其他性质 ——
    // 但「唯一」是必须的，否则 free(0 字节) 无从判断释放的是哪一块。
    //
    // 对齐：返回指针必须至少按 alignof(std::max_align_t) 对齐，
    // 因为它会被强转成 ArrayObject / MapObject / ClosureObject 等
    // 任意对象类型（现状 GarbageCollector::allocateRaw 用 new char[]，
    // 在本项目支持的平台上满足该要求）。若将来 M2 的 arena 无法保证，
    // 需要在本接口上补 allocAligned(size, align) 重载 —— 现在不加，
    // 是因为还没有第二个实现来证明这个需求真实存在。
    //
    // 失败：抛 OutOfMemoryError（见 OutOfMemoryError.hpp）。
    virtual void* alloc(std::size_t size) = 0;

    // 释放 alloc() 返回的指针，size 必须与当初申请时**一致**。
    // 要求携带 size 是为了兼容 bump/arena 分配器（O(1) 回退指针），
    // 也让「按字节记账」的统计不必再遍历对象图。
    // 传入未 alloc 过的指针是未定义行为；重复 free 同样是未定义行为
    // （现状由 GC 单调链表天然避免，实现者需在自己的分配器里保证）。
    virtual void free(void* ptr, std::size_t size) = 0;

    // 累计分配总量：进程/堆生命周期内**曾经**分配过的字节数之和。
    // 单调不减，回收时不回退。用于「总共为 GC 付出了多少」的记账。
    // 注意：与现有 GarbageCollector 的同名成员语义不一致，见上方说明。
    virtual std::size_t bytesAllocated() const = 0;

    // 当前仍然活着的字节数（已分配 - 已回收）。
    // 这是**堆上限校验与 GC 配速**唯一应该依据的量
    // （现状 ensureCapacity:128 与 collect():286 都用活字节数，
    //  不是累计数 —— 用累计数会让阈值单调发散，GC 永远追不上）。
    virtual std::size_t liveBytes() const = 0;

    // 「该回收就回收一次」。给无 GC 的分配器用：默认空实现即可，
    // 这正是「arena + 手动生命周期」不需要 IGC 的原因（§3.3）。
    // 语义是**建议性**的：实现可以什么都不做（没有垃圾可回收时）。
    // 调用方**不得**依赖它一定回收过任何东西。
    virtual void collectIfNeeded() {}

    // 析构钩子：在分配器释放底层内存之前调用，给实现一个执行逐对象
    // 析构的机会。默认空实现 —— ArenaAllocator 的块里当前全是平凡可析构
    // 的 Object 子类，不需要做任何事。
    //
    // 为什么需要这个钩子：ArenaAllocator 析构时直接 ::operator delete 整块
    // 内存，不调用块内对象的析构函数。当前安全是因为所有 Object 子类都是
    // 平凡可析构的，但这是前提而非保证。将来若某个子类加了 std::string /
    // std::vector 成员，就需要在此钩子里遍历释放。
    //
    // 与 IGC::collect() 的区别：IGC::collect() 是标记-清扫 GC 周期；本方法
    // 是内存释放前的析构通知。两者同名但语义不同 —— IGC 的纯虚声明会隐藏
    // 本方法，HeapGC/NoneGC 的 collect() override 同时覆盖两者。
    virtual void collect() {}
};

#endif
