// Task.hpp — eko 协程执行上下文
//
// 这是「可增长调用栈」和「协程」两项能力的共同根基。
//
// 【为什么需要它】
// 改造前 VMOptimized 把执行状态放在 VM 对象自身的成员里：
//     Value registers[256];   // 固定大小
//     std::vector<CallFrame> frames;
//     bool running;
// 这带来两个问题：
//   1) 帧深写死 MAX_FRAMES=64，递归超过就 "Call stack overflow"；
//   2) CallFrame 里存 std::vector<Value> savedRegs，每次调用把 256 个寄存器
//      全量拷贝到堆上（4KB + 一次独立堆分配），返回时再拷回来。
//      帧结构本身因此有 4KB+，且每次调用都是 O(256) 而非 O(1)。
//
// 另外，由于状态在 VM 上，一个 VM 实例只能跑一个执行流，op_go 只能
// 「复制出一个全新的 VM 实例 + 开 std::thread」，协程之间全局变量不共享。
//
// 【本文件的做法】
// 把「寄存器堆 / 调用栈 / pc / 调度状态」整体搬进 EkoTask：
//   - 寄存器改成「单一 vector + 每帧开窗 + 基址偏移寻址」，
//     进帧/出帧只改一个整数 reg_base，不再拷贝任何寄存器（O(1)）；
//   - frames 是 std::vector，没有深度上限，只保留一个很高的兜底上限防爆栈；
//   - 任务之间共享字节码/常量表/函数表/全局表，只隔离执行状态。

#ifndef EKO_RUNTIME_TASK_HPP
#define EKO_RUNTIME_TASK_HPP

#include "../core/Value.hpp"
#include "../core/Object.hpp"
#include <vector>
#include <string>
#include <cstdint>
#include <atomic>
#include <unordered_map>

namespace eko {

// 协程的调度状态
enum class TaskState : uint8_t {
    NEW = 0,       // 已创建，尚未入运行队列
    RUNNABLE = 1,  // 可运行，排队等 CPU
    RUNNING = 2,   // 正在某个工作线程上执行
    BLOCKED = 3,   // 阻塞在 fd / channel 上，已把 OS 线程让出去
    DONE = 4,      // 执行结束
};

// 调用帧。相比旧的 VMOptimized::CallFrame 去掉了 savedRegs（整窗快照）。
struct EkoFrame {
    uint8_t* return_ip = nullptr;  // 返回地址
    size_t   frame_pointer = 0;     // 实参在 call_stack 中的基址（绝对索引）
    uint8_t  dst_reg = 0;           // 返回值写入哪个寄存器
    uint8_t  nlocals = 0;           // 该函数局部槽数量
    size_t   reg_base = 0;          // 本帧自己的寄存器窗口基址
    // 调用者的窗口基址。OP_CALL 时在切换窗口「之前」记录。
    //
    // 为什么不能靠 reg_base 反推（reg_base/WINDOW - 1）：协程有根帧、主程序没有。
    // 主程序首层调用拿窗口 1、回退到 0；而协程本身占窗口 0、其内首层调用
    // 拿窗口 2，若仍按 -1 推算就会退到窗口 1（一个谁也没用的空窗口），
    // 于是协程内的递归/嵌套调用读错寄存器。显式记录调用者基址可避开这个歧义。
    size_t   caller_reg_base = 0;
    struct ClosureObject* closure = nullptr;

    // 本帧的 defer 栈。**按注册顺序**排列，退出时从末尾往前取 → LIFO
    // （与 Go 一致：后注册的先执行）。
    //
    // 带实参是因为 `defer f(a, b)` 的实参要在 **defer 语句处**求值并保存，
    // 而 f 要等到函数返回时才被调用。两者之间 a、b 指向的变量可能已被改写。
    // 只存函数索引（原来的做法）就必然在执行时丢掉全部实参。
    struct DeferredCall {
        // 函数表下标：uint16_t（VERSION 7，字节码里是双字节）。从
        // op_defer_push 的 readShort() 直接搬过来，不在这里再收窄。
        uint16_t fn_idx = 0;
        std::vector<Value> args;
    };
    std::vector<DeferredCall> deferred_fns;

    // 「共享单元」表，与本帧的局部槽**平行**：下标就是槽号。
    //
    // 只有被嵌套闭包捕获过的槽才非空 —— 其余槽的读写照旧走
    // call_stack[frame_pointer + slot]。判据统一是 cells 为空或该槽为 nullptr，
    // 所以没用到闭包的函数（绝大多数）零额外成本。
    //
    // 单元的生命周期**故意长于本帧**：帧返回时 call_stack 被 resize 掉，
    // 而闭包还握着那些单元（Go 的闭包捕获要能活过定义它的函数）。所以
    // 单元由 new 分配、只被引用不被释放，闭包销毁时不回收。
    std::vector<Upvalue*> cells;
};

// 一次被 defer 挂起的「返回」，等该帧的 defer 全部跑完后再兑现。
//
// 为什么需要它：`defer f()` 要在**函数返回的那一刻**才执行 f，而解释器遇到
// OP_RETURN 时已经把返回值放进寄存器、正准备跳回调用者了 —— 没有地方插进去
// 跑一个普通调用。唯一的办法是把这次返回**存起来挂起**，先跳去跑 defer，
// defer 自己返回时再回来兑现。
//
// 字段与 VMOptimized::op_call 建帧的约定一一对应（这是能正确恢复的前提）：
//   frame_pointer  : call_stack 恢复到哪（实参/局部量所在的绝对索引）
//   caller_reg_base: leaveFrameBase 回到哪一层寄存器窗口
//   dst_reg        : 返回值最终写进调用者的哪个寄存器
//   return_ip      : 跳回调用者的哪条指令；nullptr = 原本就是根帧/主程序的末尾返回
struct PendingDeferReturn {
    Value     ret;                 // 原 OP_RETURN 算出的返回值
    uint8_t*  return_ip = nullptr;
    size_t    frame_pointer = 0;
    uint8_t   dst_reg = 0;
    size_t    caller_reg_base = 0;
    // 该帧还没跑的 defer，按注册顺序。**从末尾往前取 = LIFO**，与 Go 一致：
    // 后注册的后执行。
    std::vector<EkoFrame::DeferredCall> remaining;
};

// 一个 eko 协程 = 一个可独立挂起/恢复的执行上下文。
//
// 生命周期：NEW -> RUNNABLE -> (RUNNING <-> BLOCKED)* -> DONE
// 关键性质：BLOCKED 时整个 EkoTask 原封不动地留在内存里（不占 OS 线程），
// 由 Scheduler / NetPoller 在条件满足时改回 RUNNABLE 并重新入队。
struct EkoTask {
    // 每帧的寄存器窗口大小。编译器把寄存器号编成 0..255 的绝对下标，
    // 因此窗口不能小于 256；寻址时统一加上 reg_base 变成堆内绝对下标。
    static constexpr size_t WINDOW = 256;

    // ---- 寄存器堆：单一 vector，所有帧的窗口首尾相接 ----
    // frames[k].reg_base == k * WINDOW（简化模型：每帧一个定宽窗口）
    std::vector<Value> reg_window;   // renamed from regs (avoid macro clash)
    size_t reg_base = 0;            // 当前帧窗口基址

    // ---- 调用栈（局部变量 + 实参）：可增长 ----
    std::vector<Value> loc_stack;   // renamed from stack

    // ---- 调用帧：可增长 ----
    std::vector<EkoFrame> call_frames;  // renamed from frames

    // ---- 程序计数器 ----
    uint8_t* pc = nullptr;          // renamed from ip

    // ---- 解释器运行开关（halt / 错误时置 false） ----
    bool is_running = true;      // renamed from running

    // ---- 调度 / 阻塞状态 ----
    TaskState state = TaskState::NEW;

    // 阻塞在某个 fd 上：Scheduler 阻塞读/写时登记，NetPoller 就绪时唤醒
    int  wait_fd = -1;
    short wait_events = 0;          // POLLIN / POLLOUT 位掩码

    // 唤醒票据。注册 fd 之后、真正进入 BLOCKED 之前，fd 可能已经就绪；
    // NetPoller 会自增该任务票据，任务据此判断「有没有被抢先唤醒过」。
    //
    // atomic：该计数器被两个线程、在**两把不同的锁**下访问 ——
    //   NetPoller.hpp（poller 线程，持 NetPoller::mu_）自增，
    //   Scheduler.hpp（worker 线程，持 Scheduler::mu_）读/自增。
    // 普通的 uint64_t 在这里按标准是 data race（UB）。x86-64 上 64 位对齐
    // 读写不会撕裂、且单调递增，所以实际是良性的；改成 atomic 只为消 UB，
    // 不改变行为（wake 的最终送达由 makeRunnable 在 Scheduler::mu_ 下完成）。
    std::atomic<uint64_t> wake_ticket{0};

    // 阻塞在 channel 上（收发）。用指针是因为 ChannelObject 由 GC 拥有。
    ChannelObject* wait_chan = nullptr;
    bool wait_chan_recv = false;    // true=等待接收 false=等待发送
    // select 的多路等待（非空表示在等这一组 channel 里任意一个可读/可写）。
    // 与 wait_chan 互斥使用：select 用这个，单路 <- / <- 用上面那个。
    std::vector<ChannelObject*> wait_chans;

    // 本次 park 是因为超时而非 fd 就绪（由 Scheduler 的定时器置位）
    bool timed_out = false;

    // 本次 park 等待的协程（join 用）。Scheduler 在目标转 DONE 时唤醒本任务。
    EkoTask* join_target = nullptr;

    // ---- 诊断信息 ----
    uint64_t id = 0;
    std::string name;               // 便于调试：go 出来的协程名
    std::string error_message;
    Value panic_value;
    bool has_panic = false;

    // ---- 协程局部存储（06 号报告 L9）----
    //
    // context：协程局部键值表，`set_context(k, v)` / `get_context(k)` 建立在
    // 这上。之前语言里只有全局变量（Program::globals 全体协程共享），
    // 没有「随某个协程生命周期存亡」的存储，请求级别的上下文传递
    // （请求 ID、取消信号）做不了。放开到 EkoTask 上正好补缺。
    //
    // 生命周期随任务：EkoTask 活多久，表里的键值就活多久（值可能持有
    // GC 对象，VMOptimized::markTaskValues 会把表里的值一起标活）。
    //
    // 不用锁：本表只在**持有执行权的那个线程**上读写 —— 一个任务同一
    // 时刻只会在一个 worker 上跑（Scheduler::makeRunnable 的 RUNNING 守卫
    // 保证不会并发同跑），gc tracer 跨任务读它属于既有「标记阶段读容器」
    // 的同类豁免（与 loc_stack 同等待遇）。
    std::unordered_map<std::string, Value> context;

    // ---- 协作式取消（06 号报告 L10）----
    //
    // cancel 标志。`cancel(t)` 只**置位**；目标协程到 `is_cancelled()` 自查
    // （轮询式协作取消，与 Go 的 context.Done() 同一轮廓）。
    //
    // 已明示的不做：阻塞挂起中的目标不会因 cancel 而提前醒。要打破
    // channel / fd 等待，得给每条等待路径塞「取消即是事件」的结果语义
    // （动 CHAN_SEND/RECV 的唤醒协议与 finalizePark 的票据判定），
    // 超出本次收敛范围，见 06 号报告回复说明。
    //
    // atomic：置位来自别的线程（cancel 内建所在的协程），读取来自目标
    // 自己的 worker 线程，两边受的锁不同（mu_ 不是可靠的同步机制 ——
    // is_cancelled 的读路径根本不持锁）。
    std::atomic<bool> cancel_requested{false};

    // 置位。从任意线程调用都安全。
    void requestCancel() { cancel_requested.store(true, std::memory_order_release); }

    // 自查。目标协程自己的执行线程读。
    bool isCancelled() const { return cancel_requested.load(std::memory_order_acquire); }

    // defer 跨函数返回时挂起的返回记录。**每层一个**：defer 本身也可以有 defer，
    // 于是 A 的 defer 里 return 时会再挂一层，栈而不是单个槽。
    //
    // 放在这里而不是 VMOptimized 的成员上，是因为 registers / ip / frames /
    // call_stack 都已经按协程隔离了（宏重定向到 cur->xxx）。defer 状态留在
    // VM 上就会是全 VM 共享的一个值：两个协程各自 defer 会互相覆盖对方，
    // 表现为「A 的 defer 在 B 的函数返回时被执行」，且只在并发时偶发。
    std::vector<PendingDeferReturn> defer_pending;

    // try/catch 的 handler 栈。每进入一层 try 压一个，正常离开 try 弹一个。
    // 运行期错误发生时从栈顶找最近 handler：按帧展开到注册它的那一帧，
    // 把错误消息写进 err_slot，然后跳到 catch 块。
    //
    // 与 defer_pending 同理放在任务上：协程各自独立，不能让 A 的 catch
    // 接住 B 的错误。
    struct TryHandler {
        uint8_t* catch_ip = nullptr;   // catch 块首地址
        uint8_t  err_slot = 0;         // 错误消息写入的局部槽号
        size_t   frame_depth = 0;      // 注册时的 frames.size()
    };
    std::vector<TryHandler> try_handlers;

    // 「正在补跑 defer」的重入深度标记。op_return 用它区分
    // 「这是 defer 调用自己的返回」与「源码里真正的 return」——
    // 两者都走同一条 OP_RETURN，取指上一模一样，只能靠这个状态区分。
    int defer_depth = 0;

    EkoTask() {
        // 给根帧分配一个窗口
        reg_window.assign(WINDOW, Value::fromNil());
    }

    // 当前帧的寄存器窗口首地址。
    // VM 里所有 registers[i] 都会经宏展开成 regBase()[i]，
    // 于是「绝对寄存器号」自动变成「堆内绝对下标」，进帧/出帧无需搬运数据。
    Value* regBase() { return reg_window.data() + reg_base; }
    const Value* regBase() const { return reg_window.data() + reg_base; }

    // 为 depth 层调用帧准备寄存器空间（按需扩容，不做拷贝）
    void ensureWindow(size_t depth) {
        size_t need = (depth + 1) * WINDOW;
        if (reg_window.size() < need) {
            reg_window.resize(need, Value::fromNil());
        }
    }

    // 进帧：把 depth 层窗口清零并切换过去。
    // 只清零「将要进入的那一层」，不动调用者的窗口（这正是旧实现必须
    // 全量快照 savedRegs 的原因 —— 有了开窗模型就不再需要快照）。
    void enterFrame(size_t depth) {
        ensureWindow(depth);
        reg_base = depth * WINDOW;
        Value nil = Value::fromNil();
        std::fill(reg_window.begin() + reg_base, reg_window.begin() + reg_base + WINDOW, nil);
    }

    // 出帧：切回 depth 层窗口。O(1)。
    void leaveFrame(size_t depth) {
        ensureWindow(depth);
        reg_base = depth * WINDOW;
    }

    // 出帧：直接切回调用者记录下来的窗口基址。O(1)，且不依赖帧深算术，
    // 因此对「有根帧的协程」和「无根帧的主程序」都正确。
    void leaveFrameBase(size_t base) {
        ensureWindow(base / WINDOW);
        reg_base = base;
    }

    // ---- 阻塞原语：把当前任务摘出运行队列，让出 OS 线程 ----
    void park() {
        state = TaskState::BLOCKED;
    }
    void unpark() {
        state = TaskState::RUNNABLE;
    }
};

}  // namespace eko

#endif  // EKO_RUNTIME_TASK_HPP
