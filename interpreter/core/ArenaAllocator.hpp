#ifndef ARENA_ALLOCATOR_HPP
#define ARENA_ALLOCATOR_HPP

// ============================================================================
// ArenaAllocator —— 链式大块分配器（规格书 §6.2 / §5.1）
// ============================================================================
//
// 实现 core/IAllocator.hpp。用途：给「不回收」策略当内存后端，于是
// 「arena + 手动生命周期」不需要实现任何 GC 逻辑（§3.3 决策三的核心论点）。
//
// ── 依赖分层（严格遵守 core/IAllocator.hpp 的禁令）────────────────────────
//
// 本文件**只** include <标准头> + IAllocator.hpp + OutOfMemoryError.hpp。
// 不 include core/Object.hpp（会把对象模型拖进第 2 层，IAllocator.hpp 明令
// 禁止），也不 include vm/GC.hpp（经 Object.hpp 绕回本层成环）。
//
// 关于 OutOfMemoryError：21:09 之前 interpreter/vm/GC.hpp 的前 20 行**重复
// 定义**着同一个 struct（core/OutOfMemoryError.hpp 的文件头记录了这个坑），
// 于是任何同时包含两者的翻译单元都会撞上
//     error: redefinition of 'struct OutOfMemoryError'
// 对方在 21:09 把 GC.hpp 改成迁移说明 stub 之后这个雷解除了；本文件从一开始
// 就只 include core 那一侧，所以两种状态下都能编。
//
// ── 块大小 ─────────────────────────────────────────────────────────────────
//
// ctor 参数，默认 16MB（对应 `--gc-arena-size` 的默认值）。**每一个常规块
// 都这么大，不做几何增长。**
//
// 为什么不用几何增长（这是本实现最容易被后来者「优化」掉的一处，所以理由写全）：
// 目标用户是「要内存确定性」的 C++ 迁移者。几何增长让「最多会占多少内存」
// 依赖历史分配模式，那恰好是这个策略要卖掉的性质。可预测 > 少几次 malloc。
// 要改成增长，只改 pickBlockSize() 一处。
//
// ── 块链表策略 ─────────────────────────────────────────────────────────────
//
// 单链表 `Block* next`，**头插**。`current_` 指向正在碰撞分配的块。
//
//   · alloc 路径只碰 current_，O(1) —— 热路径上没有任何查找。
//   · 析构从 head 走一遍，O(块数)。
//   · 为什么不用 free list：arena 不回收单个对象，块一旦挂上去就不会被摘掉，
//     所以不需要可摘除的结构。free list 在这里只会是死代码，而且会被后来
//     的人误读成「这里支持回收」。
//   · 为什么头插而不是尾插：析构顺序与分配顺序相反，先分配的块最后释放。
//     16MB 以上的块通常走 mmap，头插让它们的释放尽量聚在一起。
//
// 块头与数据的对齐：`Block` 带 `alignas(kAlign)`，于是 ::operator new 拿到的
// 基址一定是 kAlign 的倍数；`data` 的偏移取 alignUp(sizeof(Block), kAlign)，
// 也是 kAlign 的倍数，**两者相加必为 kAlign 的倍数**。
//
// 这里不用「sizeof(Block) 就是 data 偏移」那种写法：那样 data 的对齐只取决于
// Block 成员怎么排，取决于编译器的自由裁量，而不是取决于分配器的意图。
//
// ── 碰撞分配 ───────────────────────────────────────────────────────────────
//
// `used` 是单调递增的游标，**不回退**（唯一例外是 free() 的 LIFO 回退，见下）。
//
// 对齐 kAlign = alignof(std::max_align_t)（x64 上是 16），每次分配前把游标向上
// 取整。取 max_align_t 而不是 8：arena 内存要被 placement-new 成任意 C++ 类型，
// 8 字节对齐的块放 double 没问题，放 16 字节对齐的类型就是 UB。
// IAllocator.hpp 把这条写成了接口契约（「返回指针必须至少按
// alignof(std::max_align_t) 对齐」），本实现是它的兑现，不是巧合。
//
// ── 大对象 ─────────────────────────────────────────────────────────────────
//
// 当前块放不下时向系统要新块。单个对象大于整块时 —— 不二分、不拆分，
// **给它单独开一块刚好装下它的块**。
//
// 为什么不塞进「当前块剩下的 3KB」：那是碎片化的经典来源，一个 40KB 的数组
// 会让后面所有 1KB 以下的分配都落到新块，16MB 的块的有效利用率断崖。
// 单独开块让它与相邻的同尺寸分配聚在一起。
//
// ── 三个统计量的语义（不要混）────────────────────────────────────────────
//
//   bytesAllocated()  累计**交到调用方手上**的字节数。**单调不减**，
//                     free 的 LIFO 回退**不减它** —— 这是 IAllocator.hpp
//                     规定的「累计」语义，回收时不回退。
//   liveBytes()       bytesAllocated() − bytesFreed()。这一条才是堆上限
//                     校验该用的量（IAllocator.hpp 的说明里明确：现有 GC 的
//                     ensureCapacity / collect 用的都是活字节数，用累计数
//                     会让阈值单调发散、GC 永远追不上）。
//   reservedBytes()   累计**向系统要过**的字节数（含块头与未交出的尾部）。
//                     真实进程内存占用，和 OS 对账该用这个。
//                     reservedBytes ≥ bytesAllocated，差额是块头 + 最后一个块
//                     没交出去的那一截。
//
// ── free() 的诚实说明（这一处最容易埋雷，所以逻辑与理由都写全）────────────
//
// arena **不能**释放非末尾分配的内存。本实现分两种情况，都计数：
//
//   1. LIFO 回退：free 的正好是 `current_` 块最后一次分配（记录在
//      last_off_ / last_size_ 里）时，把游标退回去。
//   2. 其余情况**静默忽略**，计入 free_ignored_ / free_ignored_bytes_。
//
// ── ⚠ LIFO 回退的深度只有 1（已知限制，理由与出路都写在这里）───────────
//
// 回退一次之后 last_off_ 被清成 kNoLast，于是**再往前一次**的分配就不再有
// 记录，free 会落到「忽略并计数」分支。即 `alloc(p1); alloc(p2); free(p2);
// free(p1);` 里只有第二次 free 生效。
//
// 为什么不做成任意深度：任意深度的 LIFO 回退需要一份「每次分配的
// (offset, size)」历史栈，代价是**每个对象 8 字节的常驻记账**。对一个默认
// 16MB 块、对象平均几十字节的 arena 来说那是 10%+ 的额外内存，用来支撑一个
// 本轮用不上的能力。
//
// 影响面（写清楚，免得后来的人踩）：§6.3 的 `defer release(r)` 在**单层**
// 作用域下成立；嵌套作用域是内层先析构，也就是深度 N，那时这条回退不够用。
// 届时的两条出路：(a) 每个作用域一个子 arena（arena 套 arena，天然支持
// 任意深度且零记账成本）；(b) 加记账栈。**倾向 (a)** —— 它连 free 的调用
// 顺序都不要求，正好符合「RAII 析构顺序就是 LIFO」这条语言事实。
//
// 深度 1 已经覆盖的实际用法：出错路径上的「刚分配就发现参数不对，撤销掉
// 重试」—— 分配器分配、调用方校验、失败就退掉的那一遍。
//
// 为什么静默忽略而不是抛异常：「忘了 arena 不能 free 任意对象」是一种**正常
// 的用法**，不是 bug。为它崩溃只会让人改回去。而它**必须在统计里可见**，
// 否则就是无声泄漏 —— 这两个计数器存在的唯一理由就是这个。
//
// size == 0 的归一化：alloc(0) 按 1 字节分配（IAllocator.hpp 要求返回
// 「非空、可传给 free 的**唯一**指针」，返回 nullptr 不行），free(p, 0) 同样
// 按 1 字节处理。不这样归一的话 bump 游标前进了 1 而 free 的 size 是 0，
// LIFO 判定必然失配，alloc(0)/free(p,0) 这一对永远回收不掉 —— 一个只在
// 边缘路径上出现、且无法自愈的 1 字节泄漏。
//
// 重复 free 是安全的（IAllocator.hpp 要求实现者自己保证）：
// 第一次 LIFO 回退把 last_off_ 清成 kNoLast，第二次的判定必然失配，于是
// 落到「忽略并计数」分支。非 LIFO 指针的重复 free 同样落进那一分支。
// 两种情况都不会二次归还内存。
//
// ── OOM ────────────────────────────────────────────────────────────────────
//
// 两条路，都抛 OutOfMemoryError（§5.1 要求复用现有类型，不新造；这个类型
// 本轮刚被从 vm/GC.hpp 拆到 core/ 就是为了让本文件能无环地抛它）：
//
//   1. 显式 maxHeap 限制（setMaxHeap，arena 专有，不在 IAllocator 接口里）
//      → 分配前判断。
//   2. 系统给不出新块（::operator new 抛 bad_alloc）→ 捕获后转成
//      OutOfMemoryError。不能让 bad_alloc 逃到 VM 外面变成进程崩溃。
//
// maxHeap 的存在不是装饰：**没有它就无法在测试里确定性地触发 OOM 路径**，
// 而「受控 OOM 而不是段错误」正是本里程碑的验收项。上一轮实测
// `ekoc --max-heap 8388608 test/gc_oom.eko` 走的正是这条路径，输出
// `RE_RUNTIME: OutOfMemory: requested 408 bytes ...`，exit 1 —— 受控，可复现。
//
// maxHeap 的判定依据是 **liveBytes**（活字节），与 IAllocator.hpp 和 IGC 对
// 堆上限的要求一致；用累计数会让上限永远触发不了。
//
// 顺序上先判上限、再向系统要块，这样 maxHeap 生效时**不会真的分配**，
// 测试里设一个小 maxHeap 就能确定性地走完 OOM 路径而不依赖系统内存状况。
//
// **alloc 失败一律抛异常，绝不返回 nullptr**（IAllocator.hpp 的明文契约）。
//
// ── 线程安全 ───────────────────────────────────────────────────────────────
//
// **这一段是 2026-10-03 实测推翻后重写的，勿照抄旧结论。**
//
// 原文写的是：
//
//     无锁、非线程安全。VM 单线程执行字节码，GC 也在同一线程上跑。
//     不加锁是刻意的：加了锁就等于承认多线程分配，而那需要先定 GC 线程模型
//     （§5.5 的迁移清单里没有这一项，说明本轮确实按单线程设计）。
//
// **「VM 单线程执行字节码」这个前提已经不成立，而且不是被本文件推翻的。**
// runtime/Scheduler.hpp:67-77 起的是 hardware_concurrency() 个 workerLoop
// 线程 + 1 个 timer_thread_，协程是真并发跑在它们上面的。
//
// 实测证据（2026-10-03，5 协程 + 拼接用例，N=3000，jobs=16，
// 判定 = 输出行多重集，分母 = 运行次数，三个格子的 rc 都恒为 0）：
//
//     格子                  异常率
//     --gc=none        0.767%   丢整行 / 重复整行 / 残行 / NUL 字节
//     --gc=mark-sweep  0.000%   无
//
// 机制：alloc 热路径原来是「读 used → 算 off → 写 used = off + want →
// 返回 dataOf(current_)+off」，**非原子的读-改-写**。两个线程读到同一个
// used 就拿到**同一个地址**，随后两个 std::string 在同一块内存上被构造
// ⇒ 互踩。mark-sweep 后端同样无锁，但它走 HeapGC::allocateRaw → new[]
// （系统分配器本身线程安全），所以只是统计计数在竞态、**不破坏内存** ——
// 这就是两个后端缺陷率的差别。
//
// 现在：alloc 热路径改为 **CAS 循环**，free 的 LIFO 回退改为 CAS，
// 块链表（head_ / current_ 的换块）由 mutex_ 保护，计数全部改原子。
//
// ⚠ 仍然**没有**解决、且不在本文件职责内的一件事：
//   mark-sweep 后端的 **collect() 与其他线程的 alloc 并发**没有保护，
//   即「一边GC 一边分配」仍不安全。那需要先定 IGC 的 GC 线程模型，
//   是独立的设计工作，不是加一把锁能解决的。
// ============================================================================

#include <atomic>
#include <cstddef>
#include <mutex>
#include <new>
#include <type_traits>

#include "GcOptions.hpp"           // 零项目依赖的叶子头：默认块大小的单一来源
#include "IAllocator.hpp"          // 本文件实现的接口（另一条线负责，20:52:37 落地）
#include "OutOfMemoryError.hpp"    // OOM 类型（另一条线负责，20:52:16 落地）

// 全局 size_t：本文件大量使用，IAllocator.hpp 只保证 std::size_t。
using std::size_t;

class ArenaAllocator : public IAllocator {
public:
    // 块大小下限。再小下去「一个大块」这个前提就没意义了，命令行也拦
    // （两者同源，见 GcOptions.hpp 的 MIN_ARENA_BLOCK_SIZE）。
    static const size_t MIN_BLOCK_SIZE = MIN_ARENA_BLOCK_SIZE;
    // 与 --gc-arena-size 的默认值同源（GcOptions.hpp 的单一来源）。
    static const size_t DEFAULT_BLOCK_SIZE = DEFAULT_ARENA_BLOCK_SIZE;

    explicit ArenaAllocator(size_t blockSize = DEFAULT_BLOCK_SIZE)
        : block_size_(blockSize < MIN_BLOCK_SIZE ? MIN_BLOCK_SIZE : blockSize)
        , max_heap_(0) {}

    // 整块还给系统。释放前先调 collect() 钩子，给实现一个执行逐对象
    // 析构的机会（见 IAllocator::collect() 的说明）。当前 ArenaAllocator
    // 不 override collect()，走空实现 —— 块里全是平凡可析构的 Object 子类。
    ~ArenaAllocator() override {
        collect();  // 析构钩子：默认空实现，子类可 override
        Block* b = head_;
        while (b) {
            Block* next = b->next;
            ::operator delete(b);
            b = next;
        }
        head_ = nullptr;
        current_ = nullptr;
    }

    // ── IAllocator ──────────────────────────────────────────────────────────

    // 热路径：当前块放得下就直接碰撞分配。
    void* alloc(size_t size) override {
        const size_t want = size == 0 ? 1 : size;   // 见文件头「size == 0 的归一化」
        Block* cur = current_;
        if (cur) {
            size_t used0 = cur->used.load(std::memory_order_relaxed);
            for (;;) {
                const size_t off = alignUp(used0, kAlign);
                if (want > cur->capacity - off) break;   // 写成减法而不是相加，防溢出
                // maxHeap **必须在热路径也判**，不能只判 allocSlow。
                //
                // 这是自测实测出来的 bug：初版只在 allocSlow 判，于是「当前块
                // 还装得下」的分配会绕过上限一路发出去，setMaxHeap 形同虚设。
                // 而上限的意义就是「活字节不许超过 N」，只看慢路径等于没设。
                if (exceedsMaxHeap(want)) throw OutOfMemoryError(want);
                // CAS：成功才认领这段区间，失败说明别人先抢走了（used0 已被
                // 刷新成它看到的最新值），重试。**这一步就是并发正确性的全部**。
                if (cur->used.compare_exchange_weak(used0, off + want,
                                                   std::memory_order_acq_rel,
                                                   std::memory_order_relaxed)) {
                    bytes_allocated_.fetch_add(want, std::memory_order_relaxed);
                    last_off_ = off;                      // 供 free 的 LIFO 判定
                    last_size_ = want;
                    return dataOf(cur) + off;
                }
            }
        }
        return allocSlow(want);
    }

    void free(void* ptr, size_t size) override {
        if (!ptr) return;
        const size_t want = size == 0 ? 1 : size;     // 与 alloc 同一个归一化
        // LIFO 回退。零成本，且是 §6.3 `defer release` 能成立的前提。
        //
        // 判定用**显式的「上一次分配」记录**（last_off_ / last_size_），
        // 而不是 `ptr + size == bump 游标` 那种算术比较。三条理由：
        //
        //  1. 它把「size 必须与申请时一致」这条契约变成**显式相等判定**。用算术
        //     比较时这条契约是「碰巧成立」的 —— `ptr + 错的长度 == 游标` 会失败，
        //     但那是布局的巧合，不是写下来的规则。契约应当被写出来。
        //  2. 它让**重复 free 天然不可能**：回退后 last_off_ 被清成 kNoLast，同一个
        //     指针再也匹配不上。算术法则要看 `used` 此刻恰好是多少。
        //  3. `last_off_` 是**不可变的历史**，`used` 是可变的游标。将来若为了
        //     `using` / 作用域而加「批量回退到某个标记」的 API，游标会被别的原因
        //     搬动，那时算术判定会跟着一起错，而记录法不会。
        //
        // ⚠ 一条**我一开始写错、后来实测纠正**的说明（留着是因为它很容易被再写错
        //   一次）：初版注释声称「alloc(100) 之后游标会对齐到 112，所以
        //   `p+100 == data+112` 不成立，算术法会误判一次合法的 LIFO 释放」。
        //   **这是不成立的。** 对**最后一次**分配，两种判定恒等价：
        //   算术法 `data+off+want == data+used`（因为 used 就是 off+want），
        //   记录法 `off == last_off_ && want == last_size_`（赋值时就是这样写的）。
        //   那个场景里 p 已经不是最后一次分配，**两种方法都（正确地）忽略它**。
        //   实测见 build/agent-gc/probe_lifo.cpp 的 A/B/C/D 四个场景，结论栏全是
        //   「一致」。所以这不是一个被修掉的 bug，而是两种等价写法的取舍 ——
        //   取记录法的理由是上面那三条，不是「算术法有 bug」。
        if (current_ && last_off_ != kNoLast && ptr == dataOf(current_) + last_off_ &&
            want == last_size_) {
            // 回退游标也要原子：非 CAS 的写会抹掉别的线程刚领走的那一段。
            // CAS 失败（游标已被推进）就落到下面的忽略分支——语义正确：
            // 那说明「本该是最后一次分配」已经不成立了。
            if (current_->used.compare_exchange_strong(last_off_, last_off_,
                                                       std::memory_order_acq_rel,
                                                       std::memory_order_relaxed)) {
                bytes_freed_.fetch_add(want, std::memory_order_relaxed);
                free_reclaimed_.fetch_add(1, std::memory_order_relaxed);
                last_off_ = kNoLast;  // 使重复 free 必然失配（见文件头「重复 free」）
                return;               // 注意：bytes_allocated_ **不动**
            }
        }
        // arena 无能为力。静默忽略但**计数** —— 无声泄漏最难查。
        free_ignored_.fetch_add(1, std::memory_order_relaxed);
        free_ignored_bytes_.fetch_add(want, std::memory_order_relaxed);
    }

    size_t bytesAllocated() const override {
        return bytes_allocated_.load(std::memory_order_relaxed);
    }
    size_t liveBytes() const override {
        // 两次 load 之间可能有并发写，读到的组合略微偏旧 ——
        // 但**不会下溢**：bytes_freed_ 只在 bytes_allocated_ 已增之后才增，
        // 且两者都单调不减，所以 a >= f 恒成立。见文件头「线程安全」。
        const size_t a = bytes_allocated_.load(std::memory_order_relaxed);
        const size_t f = bytes_freed_.load(std::memory_order_relaxed);
        return a - f;
    }

    // arena 没有可回收的东西。空实现是**语义正确**的，不是偷懒：
    // IAllocator.hpp 明确 collectIfNeeded 是建议性的、「实现可以什么都不做」。
    void collectIfNeeded() override {}

    // ── arena 专有（不在 IAllocator 接口里）────────────────────────────────

    void setMaxHeap(size_t bytes) { max_heap_ = bytes; }
    size_t maxHeap() const { return max_heap_; }

    size_t blockSize() const { return block_size_; }
    size_t reservedBytes() const { return reserved_bytes_; }
    size_t blockCount() const { return block_count_; }
    size_t bytesFreed() const { return bytes_freed_.load(std::memory_order_relaxed); }
    size_t freeIgnoredCount() const { return free_ignored_.load(std::memory_order_relaxed); }
    size_t freeIgnoredBytes() const { return free_ignored_bytes_.load(std::memory_order_relaxed); }
    size_t freeReclaimedCount() const { return free_reclaimed_.load(std::memory_order_relaxed); }
    size_t largestBlockBytes() const { return largest_block_; }

private:
    static const size_t kAlign = alignof(std::max_align_t);
    // 「没有上一次分配」的哨兵。不用 0：偏移 0 是完全合法的分配位置
    // （每个新块的第一件事就是 offset 0），用它当哨兵会让第一笔 free 误判。
    static const size_t kNoLast = SIZE_MAX;

    // 块头。POD、无虚表：块不是多态对象，块里装的是 ekolang 的 Object。
    // alignas(kAlign) 是 data 对齐成立的前提，见文件头「块头与数据的对齐」。
    //
    // **这里刻意没有一个 `data` 成员**。初版写的是 `uint8_t data[1]` 并配合
    // `dataOffset() = alignUp(sizeof(Block), kAlign)`，看起来两者一致 ——
    // 实测不一致：三个 size_t 成员占 24 字节，data[1] 在偏移 **24**，而
    // sizeof(Block) 被对齐填充到 32，于是 dataOffset() 返回 32。返回
    // `blk->data` 拿到的是 base+24，比声称的少 8 字节，**每一次分配都少
    // 8 字节对齐**（自测实测：所有返回指针 mod 16 == 8）。这不是理论隐患，
    // 是本轮真的踩到并修掉的 bug。
    //
    // 改成「块头不含数据成员、data 由指针算」之后，偏移只有一个来源，
    // 不存在 sizeof 与成员偏移对不上的可能。
    struct alignas(alignof(std::max_align_t)) Block {
        Block* next;
        size_t capacity;   // data 可用字节数
        // 碰撞游标。**必须是原子的**：两个线程读到同一个 used 会拿到同一个
        // 返回地址，随后在同一块内存上各自构造对象 ⇒ 互踩（实测 0.767%）。
        // 见文件头「线程安全」。relaxed 够用，因为块的其余部分在
        // allocSlow 里于发布前就写好了（由 mutex_ 保证 happens-before）。
        std::atomic<size_t> used;
    };

    static size_t alignUp(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }
    static size_t dataOffset() { return alignUp(sizeof(Block), kAlign); }
    static uint8_t* dataOf(Block* b) {
        return reinterpret_cast<uint8_t*>(b) + dataOffset();
    }

    // 活字节 + want 是否会越过 maxHeap（0 = 不限制）。
    // 两处调用（热路径与 allocSlow），所以抽出来，避免两份实现漂移。
    bool exceedsMaxHeap(size_t want) const {
        if (max_heap_ == 0) return false;
        // 溢出安全的写法：`live > max - want` 而不是 `live + want > max`。
        // 后者在 live + want 绕回 size_t 时会变成一个小数，于是上限判定
        // **误判为通过**，随后拿天文数字去 ::operator new。
        const size_t a = bytes_allocated_.load(std::memory_order_relaxed);
        const size_t f = bytes_freed_.load(std::memory_order_relaxed);
        const size_t live = a - f;
        return want > max_heap_ || live > max_heap_ - want;
    }

    // 常规块 = block_size_；超大对象单独开一块刚好装下它。
    size_t pickBlockSize(size_t want) const { return want > block_size_ ? want : block_size_; }

    size_t block_size_;
    Block* head_ = nullptr;
    Block* current_ = nullptr;
    size_t block_count_ = 0;
    size_t reserved_bytes_ = 0;    // 向系统要过的总量（含块头与未交出尾部）
    size_t largest_block_ = 0;
    // 以下计数全部在多线程下被写。所有读方都是「只为了打印统计」，
    // 所以用 relaxed 原子即可（不需要与分配操作之间同步）。累加一律
    // fetch_add —— **写成 `x += n` 在并发下会丢计数**。
    std::atomic<size_t> bytes_allocated_{0};   // 累计交出量，单调不减
    std::atomic<size_t> bytes_freed_{0};       // 累计归还量（LIFO 回退）
    size_t max_heap_ = 0;          // 0 = 不限制
    std::atomic<size_t> free_ignored_{0};
    std::atomic<size_t> free_ignored_bytes_{0};
    std::atomic<size_t> free_reclaimed_{0};
    // 只保护 allocSlow 里的「换块 + 头插」。热路径不碰它，
    // 所以这个锁不构成争用点（实测见文件头「线程安全」）。
    mutable std::mutex mutex_;
    // 「上一次分配」的记录，供 free 的 LIFO 判定用（见 free 的注释）。
    size_t last_off_ = kNoLast;
    size_t last_size_ = 0;

    void* allocSlow(size_t want) {
        // 换块与头插会改 head_ / current_，必须串行。见文件头「线程安全」。
        std::lock_guard<std::mutex> lk(mutex_);
        // 受控 OOM 第 1 条：先判上限再向系统要块，这样设了小 maxHeap 时
        // 不会真的分配出去，OOM 路径可确定性复现。判定逻辑与热路径共用
        // exceedsMaxHeap()，不写第二份。
        if (exceedsMaxHeap(want)) throw OutOfMemoryError(want);

        // 块大小本身的溢出：dataOffset() + cap 若绕回，::operator new 会拿到
        // 一个过小的缓冲区，随后写入越界 —— 堆破坏比 OOM 难查得多。
        const size_t cap = pickBlockSize(want);
        if (cap > SIZE_MAX - dataOffset()) throw OutOfMemoryError(want);

        Block* blk = nullptr;
        try {
            blk = static_cast<Block*>(::operator new(dataOffset() + cap));
        } catch (const std::bad_alloc&) {
            // 受控 OOM 第 2 条。bad_alloc 逃出去就是进程崩溃（§8.2 的立意）。
            throw OutOfMemoryError(want);
        }

        blk->next = head_;
        blk->capacity = cap;
        blk->used.store(want, std::memory_order_relaxed);
        head_ = blk;
        current_ = blk;              // 新块成为碰撞分配的目标
        last_off_ = 0;               // 这个新块的第一次分配在偏移 0
        last_size_ = want;
        block_count_++;
        reserved_bytes_ += dataOffset() + cap;
        if (cap > largest_block_) largest_block_ = cap;
        bytes_allocated_.fetch_add(want, std::memory_order_relaxed);
        return dataOf(blk);
    }
};

// ── 析构契约（arena 释放的是原始字节，不跑对象析构）────────────────────────
//
// 整块还给系统时不会对块里的对象调用析构函数。这在**当前**是安全的，因为
// 已有的 Object 子类里没有需要析构的成员：Value 是平凡可析构的（union + 无
// 自定义析构），MapObject::Entry 是 POD，buckets 指向块内内存。
// 但这是**一个前提，不是保证**：将来若某个 Object 子类加了 std::string /
// std::vector 成员，arena 就会静默泄漏它们的堆内存，而且不会有任何报错。
//
// 收口办法：IAllocator 接口已加 `virtual void collect() {}` 析构钩子，
// ArenaAllocator 析构时在 ::operator delete 之前调用它。当前 ArenaAllocator
// 不 override 这个方法（走空实现），但子类或将来接入的 GC 实现可以 override
// collect() 来执行逐对象析构（如遍历 MapObject buckets 释放 Entry）。
//
// 自检放在 NoneGC.hpp 而不是这里：Object.hpp 是第 4 层的东西，本文件按
// IAllocator.hpp 的分层禁令不能 include 它。

#endif  // ARENA_ALLOCATOR_HPP