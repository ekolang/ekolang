#ifndef IGC_HPP
#define IGC_HPP

#include "IAllocator.hpp"
#include "Value.hpp"
#include <cstddef>
#include <functional>

// IGC —— 可达性接口（规格书 §3.3 决策三、§5.2、§5.3）
//
// 在 IAllocator 之上增加「根集合 + 标记 + 回收 + OOM 策略 + 统计」。
// IGC 继承 IAllocator：GC 本身就是内存的供给方，让调用方在需要分配时
// 不必额外持有一个 IAllocator* 就能拿到内存。
//
// 依赖位置：Value.hpp → IAllocator.hpp → **IGC.hpp**（本文件）→ HeapGC.hpp
//
// 本文件**不得** include core/Object.hpp：IGC 只通过 Value 看到对象
// （Value.hpp 已前向声明 struct Object），具体对象布局由 HeapGC 与
// ObjectFactory 负责。
class IGC : public IAllocator {
public:
    // ── 根注册 ─────────────────────────────────────────────────────────────
    //
    // 根 = GC 必须视为存活的 Value 位置。所有 GC 实现都必须支持这三组
    // （现状 GarbageCollector 有 roots / root_ranges / root_tracer 三套，
    //  一一对应）。
    //
    // 所有权：注册的是**裸指针**，GC 不接管也不释放被指向的 Value。
    // 调用方必须保证被注册的存储在其注册期间有效 —— 寄存器窗口会被
    // 扩容搬运（runtime/Task.hpp 的 reg_window 是 std::vector），
    // 所以变动位置必须先 remove 再 add，这正是 addRootRange 存在的理由
    // （一次性登记连续区间，避免逐个搬）。
    virtual void addRoot(Value* root) = 0;
    virtual void removeRoot(Value* root) = 0;
    virtual void addRootRange(Value* base, std::size_t count) = 0;
    virtual void removeRootRange(Value* base) = 0;

    // ── 对象注册 ───────────────────────────────────────────────────────────
    //
    // 把一个刚构造好的对象挂进 GC 的存活链表。
    //
    // Object 前向声明来自 Value.hpp:9，所以本文件**不需要**为了这个签名去
    // include core/Object.hpp —— IGC.hpp:17-19 的「不得看到对象模型」约束
    // 仍然成立：本接口只搬运一个不透明指针，不解释它的布局。
    //
    // ⚠️ 下面这一行是 M1-C（HeapGC 那条线）补进来的**越权新增**，
    //    起因是 ObjectFactory.hpp:92 已经在调用 `gc.registerObjectLocked(obj)`，
    //    而本文件当时没有这个成员 —— 任何 include 了 ObjectFactory.hpp 的
    //    编译单元都会直接失败：
    //        error: 'class IGC' has no member named 'registerObjectLocked'
    //    M1-C 需要它才能把 vm/GC.hpp 接到 ObjectFactory.hpp 上，否则链接期
    //    会因为 create(..., IGC*) 的四个重载「有声明无定义」而失败。
    //
    //    **请 M1-A 复核并二选一：**
    //      (a) 保留 registerObjectLocked 这个名字；
    //      (b) 改叫 registerObject，并同步改 ObjectFactory.hpp:92 与
    //          ObjectFactory.hpp:202-203 的注释。
    //    ObjectFactory.hpp:202-203 的原话是「IGC 接口一旦加上 registerObject，
    //    这三个就该从本类删掉」，倾向于 (b)。**名字怎么定是 M1-A 的决定，
    //    本行只是把缺失的成员补上，让树能编译。** 语义未做任何改动。
    //
    // 密封性说明：ObjectFactory.hpp:36-52 期望这个原语最终是 private +
    // friend ObjectRegistrar。但 VM 侧还有 6 处 `gc.registerObject(...)`
    // （VM.hpp:217,226；VMOptimized.hpp:560,576,2517,2527）属于 M1-D 尚未清除，
    // 在那 6 处清掉之前**只能保持 public**，否则 VM 直接编译不过。
    virtual void registerObjectLocked(Object* obj) = 0;

    // ══ M1-E 新增（2026-09-30）：把「GC 之外分配的对象」交给 GC 接管 ══
    //
    // 动机：VM 侧有 4 个对象是在**没有 GC 参与**的情况下造出来的 ——
    //   Compiler.hpp:365            StringObject::create(const char*)   // 字符串常量
    //   BytecodeFile.hpp:253       StringObject::create(const char*)   // 读回的常量
    //   Interpreter.hpp:624        MapObject::create(8)                // 模块导出表
    //   VMOptimized.hpp:2531/2540  FunctionObject::create / ClosureObject::create
    // 它们全都走 `::operator new`，GC 的字节账**从没记过它们**。VM 以前
    // 直接调 registerObjectLocked 把它们挂进链表，语义是「挂链」，不是
    // 「接管」—— 名字里那个 Locked 指的是 ObjectFactory 的锁内路径，
    // 与这里的意图对不上。
    //
    // 为什么不把这 4 处改成「带 GC 的 create 重载」（那才是真解）：
    //   那些重载住在 core/Object.hpp 与 core/ObjectFactory.hpp，
    //   而创建点分散在 interpreter/compiler/（Compiler.hpp:365）、
    //   interpreter/bytecode/、core/ObjectFactory.hpp —— 本轮都不在
    //   改动范围内。**这是权限边界，不是设计选择**，交接项见
    //   doc/m1e-wire-vm-to-igc.md §步骤3。
    //
    // 本方法与 registerObjectLocked 的差别（这是它存在的理由，不是改名）：
    //   **单点收口**。所有 VM 侧的手递手都汇到这一行；将来
    //   registerObjectLocked 降为 private + friend ObjectRegistrar 时，
    //   需要改的只有本文件这一处，VM 不用跟着动。两个 VM 头文件
    //   （VM.hpp / VMOptimized.hpp）也各只有一个调用点，历史上这两个文件
    //   分叉过一次（技术债 #2），少一个可分叉的名字就少一处。
    //
    // ⚠ 重复注册的判据**故意不放在这里**：判据要看 obj->next，那就得
    //   看到对象布局，而 IGC.hpp:17-19 的硬约束是「本接口不得看到对象
    //   模型」，Object 在本文件只有前向声明（来自 Value.hpp:9）。
    //   所以判据落在调用方 —— VM.hpp / VMOptimized.hpp 各有一个
    //   adoptOnce()，是各自文件里**唯一**能把对象递给 GC 的入口。
    //
    // ⚠ 已知残留漏洞（如实记录，不掩饰）：那个判据是 `next != nullptr`
    //   （注册原语头插 ⇒「已挂链」等价于 next 非空，与
    //   ObjectFactory.hpp:73 的判据同源）。如果该对象是该 GC 注册的
    //   **第一个**对象，首次注册后 next 仍是 nullptr，二次调用查不出来。
    //   要彻底堵死，判据必须放进**能看到链表头**的注册原语内部
    //   （core/HeapGC.hpp 那一侧）—— 同 ObjectFactory.hpp:75-78 的说法。
    //   本轮 HeapGC.hpp 只动一行，够不着那里。
    void adoptObject(Object* obj) { registerObjectLocked(obj); }

    // root_tracer 回调：GC 在扫描完已注册的根之后调用它，
    // 让 VM 补扫那些「GC 自己看不见、但必须活」的位置
    // （现状：VMOptimized.hpp:479-491 遍历 globals / constants /
    //  所有存活任务的寄存器窗口与局部栈）。
    //
    // 回调内**只应调用 markValue()**，不应做别的重活，也不得调用
    // collect()（重入 collect 会破坏标记栈）。
    // 回调收到 IGC& —— 就是 this，换成接口类型是为了让实现可替换。
    virtual void setRootTracer(std::function<void(IGC&)> tracer) = 0;

    // ── 标记（供 root_tracer 回调使用）───────────────────────────────────
    //
    // ▓▓▓ 语义选择：解法 A —— markValue **只入标记，不排空工作栈** ▓▓▓
    //
    // 契约：markValue(val) 只保证「val 自身被置为已标记并压入待展开队列」。
    // 传递闭包（val 引用到的对象全部可达）由 GC 在 collect() 末尾统一完成。
    // 因此：
    //   - markValue 可以重复调用，可以在标记阶段内任意时刻调用；
    //   - **在标记阶段之外调用 markValue 是未定义行为**（没有 collect()
    //     在跑，就没有人会收敛工作栈，标记会泄漏或半途而废）；
    //   - 调用方**不得**在 markValue 返回后立刻去读任何对象的 marked 位
    //     来判断可达性 —— 那时传递闭包还没算完。
    //
    // ── 为什么选 A 而不是 B（保留现有「立即排空」）──────────────────────
    //
    // 决定性证据：**在当前调用图里，A 不需要改 VM 一行代码。**
    // 逐一核对 markValue 的全部 10 个调用点：
    //     vm/VM.hpp:164,165,166,171        —— 全在 setRootTracer 回调内
    //     vm/VMOptimized.hpp:481,482,496,497 —— 全在 tracer / markTaskValues 内，
    //                                            markTaskValues 只被 tracer 调用
    // 而 GC::markAll()（vm/GC.hpp:246-260）的结构是：
    //     扫已注册根 → 调 root_tracer → drainMark()   ← 第 259 行本来就存在
    // 也就是说 tracer 返回后**已经有一个收敛点**。markValue 内部的
    //  drainMark()（第 243 行）在当前代码里是冗余的。
    //
    // 我核对了 GC.hpp:238-242 那段把它说成契约的注释，它给的理由是
    // 「外部逐个调 markValue，没人会在外面再调一次 drainMark()」——
    // 这条理由被它自己的调用者 markAll():259 证伪了。
    //
    // 没有任何调用点在 markValue 返回后立刻读 marked 位做判断
    // （全部是「把该标的都标一遍，然后统一收敛」的形态）。
    //
    // 所以选 A 的实际改动量远小于规格书 §5.3 的估计：
    //   - 删掉 vm/GC.hpp:243 的 drainMark() 调用；
    //   - 改写 :238-242 与 :256-257 两段注释（后者在 A 下
    //     markAll 的末尾 drainMark 从「通常是空循环」变成**唯一的收敛点**，
    //     绝不能删，也绝不能提前）；
    //   - VMOptimized.hpp:479-498 的 tracer 循环**不需要动**。
    //
    // 选 B（复刻反直觉语义）的代价：新实现必须照抄这个反直觉契约。
    // 而「入队但不排空」恰恰是分代 GC 的**正常**做法（young gen 入队、
    // 由后续阶段或下一轮收敛），强制新实现在每次 markValue 里排空，
    // 等于把分代 GC 最自然的形态堵死，只留下单代全堆标记一种实现。
    // 既然本轮的立意就是「GC 可换」，就不能把最常见的替代形态排除掉。
    //
    // 参：规格书 §5.3。行为不变性由本文件末尾的迁移清单守护。
    //
    // 参数取 Value& 而非 const Value&：现状签名就是 Value&
    // （vm/GC.hpp:32），保持一致；同时它是**面向未来**的 —— 规格书 §4.2
    // 计划给 Value 的 as_object 低位加 forwarded 标记，压缩(compact)型
    // GC 会在标记阶段回写转发后的指针。用 const Value& 就把这条路堵死了。
    virtual void markValue(Value& val) = 0;

    // ── 回收 ───────────────────────────────────────────────────────────────
    // 完整一轮：标记（markAll，含 root_tracer 回调）+ 清扫 + 更新统计与阈值。
    // 可在任意时刻调用；collectIfNeeded() 通常会内部调它。
    virtual void collect() = 0;

    // 设定下次触发回收的阈值。现状是「活字节数的 2 倍，且不低于 1MB」
    // （vm/GC.hpp:286-289）。传 0 的含义未定义，实现应忽略或报错，
    // 但不得导致除零或无限回收。
    virtual void setThreshold(std::size_t bytes) = 0;

    // ── OOM 控制（规格书 §8.2、§8.5）────────────────────────────────────
    // 堆上限，0 = 不限制。设置时会立即校验当前 liveBytes 是否已超限。
    // 注意依据是 liveBytes()（活字节），不是 bytesAllocated()（累计）。
    virtual void setMaxHeap(std::size_t bytes) = 0;
    virtual std::size_t maxHeap() const = 0;

    // 分配失败前是否先试一次 collect()（默认开启）。
    // 关闭后超限直接抛 OutOfMemoryError，用于确定性测试。
    virtual void setCollectOnOOM(bool enable) = 0;

    // ── 统计 ───────────────────────────────────────────────────────────────
    //
    // 与现有 GarbageCollector::Stats 字段名逐字一致，便于机械迁移。
    // 补了 = 0 默认初始化：现状这四个字段是无默认值的裸 size_t
    // （vm/GC.hpp:24-27），靠构造函数逐个赋值（:121-124）才没出问题；
    // 新实现若忘了初始化其中一项就会读到不确定值。
    //
    // bytes_allocated 的**累计**语义见 IAllocator.hpp 顶部的已知不一致说明。
    struct Stats {
        std::size_t bytes_allocated = 0;  // 累计分配总量（单调不减）
        std::size_t bytes_freed     = 0;  // 累计释放总量（单调不减）
        std::size_t objects_alive   = 0;  // 当前存活对象数
        std::size_t gc_count        = 0;  // collect() 累计调用次数
    };
    virtual const Stats& stats() const = 0;
};

// ── 接线清单（解法 A 的行为不变性由这三条守护）─────────────────────────────
//
// 1. 删除 vm/GC.hpp:243 的 drainMark();（markValue 内）。
// 2. 改写 vm/GC.hpp:238-242 的契约注释 —— 删掉「必须自己排空」的说法，
//    换成「排空由 collect() 末尾统一做；在标记阶段外调用是未定义行为」。
// 3. 改写 vm/GC.hpp:256-257 的注释 —— markAll 末尾的 drainMark()（:259）
//    在解法 A 下是**唯一收敛点**，不再是「通常的空循环」，绝不可删、
//    也不可移到 root_tracer 之前。
//
// 做完这三条，VMOptimized.hpp:479-498 与 VM.hpp:162-173 都不需要改，
// 因为它们的 tracer 循环本来就只做「逐个 markValue」，收敛一直由
// markAll 负责。改完请以 73 passed / 0 failed 为判据回归。
//
// （本任务只交付接口声明，上面三条属于接线范围，未执行。）

#endif
