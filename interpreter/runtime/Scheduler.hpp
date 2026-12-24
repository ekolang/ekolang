// Scheduler.hpp — 协程调度器（eko 版的 G-M 简化模型）
//
// 解决三件事：
//   1) op_go 不再「深拷贝整个 VM + 开 OS 线程」。协程共享字节码/常量/函数表/
//      全局表，只隔离执行状态（EkoTask）。
//   2) 阻塞的协程把 OS 线程还回去。一个任务阻塞时，interpret() 直接 return，
//      工作线程立刻去跑队列里的下一个任务。
//   3) 唤醒方（NetPoller / channel 另一端 / 定时器）把任务状态改回 RUNNABLE
//      并重新入队，由任一空闲工作线程接着从 t.ip 继续执行。
//
// 模型对比 Go：
//   Go      : G(协程) <- M(线程) <- P(逻辑处理器)，G 自己会阻塞在 netpoll 上
//   本实现  : EkoTask <- OS 线程池，EkoTask 阻塞时让出线程（协作式 + 事件唤醒）
// 差别在于 Go 的调度器在 runtime 内、能感知抢占；这里是「只在阻塞点和显式
// 调度点让出」，因此长 CPU 循环会独占一个线程。后续可以在解释循环里加
// 协作式让出点来改善。

#ifndef EKO_RUNTIME_SCHEDULER_HPP
#define EKO_RUNTIME_SCHEDULER_HPP

#include "Task.hpp"
#include "NetPoller.hpp"
#include "../vm/VMBase.hpp"   // Program::functions 用到 VMBase::FunctionEntry
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <algorithm>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace eko {

// 协程共享的程序镜像（只读）
struct Program {
    std::vector<uint8_t> bytecode;
    std::vector<Value> constants;
    std::vector<VMBase::FunctionEntry> functions;
    // 全局变量表由所有协程共享（指针），因此一个协程的写入对其他协程可见。
    // 这修复了旧 op_go 「复制 globals 导致写不回去」的问题。
    // 注意：eko 目前没有数据竞争检测，这里与 Go 一样需要用户自行同步。
    std::unordered_map<std::string, Value>* globals = nullptr;
};

class Scheduler {
public:
    // 解释一个任务的回调：由 VM 提供，语义是「一直跑到任务阻塞或结束」。
    using RunFn = std::function<void(EkoTask&)>;

    static Scheduler& instance() {
        static Scheduler s;
        return s;
    }

    // ---- 生命周期 ----

    // 启动工作线程池。run_fn 由 VM 注入（VM 负责实际解释执行）。
    void start(const Program* prog, RunFn run_fn, int worker_count = 0) {
        std::lock_guard<std::mutex> lk(mu_);
        if (running_) return;
        prog_ = prog;
        run_fn_ = std::move(run_fn);
        running_ = true;

        unsigned hw = std::thread::hardware_concurrency();
        int n = worker_count > 0 ? worker_count
                                 : static_cast<int>(hw == 0 ? 4 : hw);
        // 至少 2 个：主 goroutine 也可能 park 在等 I/O，需要有人能唤醒它
        if (n < 2) n = 2;

        workers_.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            workers_.emplace_back([this] { workerLoop(); });
        }
        timer_thread_ = std::thread([this] { timerLoop(); });

        // poller 线程：就绪的 fd -> 把对应协程放回运行队列
        NetPoller::instance().start([this](EkoTask* t) {
            // 自测需要一个「被唤醒」的观测点；正常运行时 wake_observer_ 为空。
            // 注意不能在持锁状态下调用它：观测者多半会回调 makeRunnable，
            // 那会把同一把 mu_ 再锁一次。
            std::function<void(EkoTask*)> obs;
            {
                std::lock_guard<std::mutex> lk(mu_);
                obs = wake_observer_;
            }
            if (obs) obs(t);
            makeRunnable(t);
        });
    }

    // 注册「协程被 I/O 就绪唤醒」的观察者（供运行时自测断言唤醒数量）。
    // 应在 start() 之后、任何 I/O 发生之前调用。
    void setWakeObserver(std::function<void(EkoTask*)> fn) {
        std::lock_guard<std::mutex> lk(mu_);
        wake_observer_ = std::move(fn);
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!running_) return;
            running_ = false;
        }
        cv_.notify_all();
        NetPoller::instance().stop();
        for (auto& w : workers_) {
            if (w.joinable()) w.join();
        }
        workers_.clear();
        if (timer_thread_.joinable()) timer_thread_.join();
    }

    // ---- 任务创建与调度 ----

    // 创建一个新协程，入口是函数表里的 entry 号，实参放在 call_stack 底部。
    // fn_index 是 uint16_t（VERSION 7，与 op_go / op_task_spawn 读出的位宽一致）。
    std::shared_ptr<EkoTask> spawn(const std::string& name,
                                   uint16_t fn_index,
                                   std::vector<Value> args,
                                   uint8_t dst_reg) {
        auto task = std::make_shared<EkoTask>();
        {
            std::lock_guard<std::mutex> lk(mu_);
            task->id = ++id_seq_;
            task->name = name;
        }
        if (prog_ && fn_index < prog_->functions.size()) {
            const auto& fn = prog_->functions[fn_index];
            // 实参进栈，其余局部槽补 nil
            //
            // frame_pointer 必须在补 nil **之前** 记下：它指的是「实参区起始
            // 下标」，函数体里 OP_LOAD_LOCAL slot 读的是
            // loc_stack[frame_pointer + slot]。若在补齐之后再用
            // `size() - argc` 反推，指针会落在补出来的 nil 之后，
            // 于是读参数读到 nil（协程版 OP_CALL 是先记 frame_pointer
            // 再补 nil，两边必须一致）。
            const size_t arg_base = task->loc_stack.size();
            for (auto& a : args) task->loc_stack.push_back(a);
            size_t argc = args.size();
            for (uint8_t i = static_cast<uint8_t>(argc); i < fn.nlocals; ++i) {
                task->loc_stack.push_back(Value::fromNil());
            }
            EkoFrame frame;
            frame.return_ip = nullptr;          // 协程根帧没有返回地址
            frame.frame_pointer = arg_base;
            frame.dst_reg = dst_reg;
            frame.nlocals = fn.nlocals;
            frame.closure = nullptr;
            // 协程自己占窗口 0，根帧的调用者基址就是 0。
            // 协程体内再调用函数时 depth = frames.size()+1 = 2（窗口 1 空着），
            // 返回时靠 caller_reg_base 精确回到 0，不会退到空窗口 1。
            frame.reg_base = 0;
            frame.caller_reg_base = 0;
            task->call_frames.push_back(frame);
            // 字节码在 Program 里是只读存储，这里用 const_cast 拿到可写指针：
            // EkoTask::ip 是 uint8_t*（沿用 VMBase 的既有约定），
            // 实际解释过程只读取、不修改字节码。
            task->pc = const_cast<uint8_t*>(prog_->bytecode.data()) + fn.entry;
            task->reg_base = 0;
            task->reg_window.assign(EkoTask::WINDOW, Value::fromNil());
        } else {
            task->state = TaskState::DONE;
            task->error_message = "spawn: bad function index";
            return task;
        }
        makeRunnable(task.get());
        return task;
    }

    // 把任务放回运行队列（幂等：已 DONE 的忽略）。
    //
    // 【RUNNING 守卫 —— 2026-10-04 arm() 票据修复的一半】
    // fd 就绪回调可能在一个任务「已 arm、尚未 park」的窗口内到达。此刻该任务
    // 的 state 仍是 RUNNING（正跑在某个 worker 上），若照旧置 RUNNABLE 并入队，
    // 第二个 worker 会立刻取出、与第一个 worker **并发执行同一个 EkoTask** ——
    // pc 因此成为共享可变量，park 回退 `pc -= N` 变成跨线程竞争写，最终 dispatch
    // 读进分发表空洞、jmp NULL、`@0x0`。见 doc/ek-crash-origin-0x07-20261004.md。
    //
    // 正确做法：RUNNING 说明任务还没真正挂起，**绝对不能入队**；只自增票据把
    // 「已就绪」记下来，由该任务在 runTask 返回后用 finalizePark() 自行发现。
    void makeRunnable(EkoTask* t) {
        if (!t) return;
        std::lock_guard<std::mutex> lk(mu_);
        if (t->state == TaskState::DONE) return;
        if (t->state == TaskState::RUNNABLE) return;   // 已在队列里
        if (t->state == TaskState::RUNNING) {
            // 任务仍在执行：只加票据，不入队（否则会被并发跑）。
            ++t->wake_ticket;
            return;
        }
        t->state = TaskState::RUNNABLE;
        runq_.push_back(t);
        cv_.notify_one();
    }

    // ---- select 的多路 channel 等待（原子登记）----
    //
    // 为什么放调度器：登记「等哪些 channel」必须和「唤醒方扫描等待表」用
    // 同一把锁。否则会出现「尝试分支失败 → 尚未登记 → 发送方 wake → 我们
    // 登记后永久睡」的丢唤醒窗口。epoch 票据在锁内校验，覆盖登记前的所有变化。
    bool parkOnChannels(EkoTask* t, uint32_t expectedEpoch) {
        if (!t) return false;
        std::lock_guard<std::mutex> lk(mu_);
        if (eko_chan_epoch_ticket() != expectedEpoch) return false;
        for (ChannelObject* c : t->wait_chans) wait_map_[c].push_back(t);
        t->state = TaskState::BLOCKED;
        return true;
    }

    // 把 t 从所有等待表里摘掉（调用方必须已持有 mu_）。
    void removeChannelWaitLocked(EkoTask* t) {
        for (auto it = wait_map_.begin(); it != wait_map_.end(); ) {
            std::vector<EkoTask*>& v = it->second;
            v.erase(std::remove(v.begin(), v.end(), t), v.end());
            if (v.empty()) it = wait_map_.erase(it);
            else ++it;
        }
    }

    void cancelChannelWait(EkoTask* t) {
        std::lock_guard<std::mutex> lk(mu_);
        removeChannelWaitLocked(t);
        t->wait_chans.clear();
        if (t->state == TaskState::BLOCKED) {
            t->state = TaskState::RUNNABLE;
            runq_.push_back(t);
            cv_.notify_one();
        }
    }

    // channel 状态变化：唤醒所有等它的任务（一个任务可能同时等多个 channel）。
    bool wakeChannelWaiters(ChannelObject* c) {
        std::vector<EkoTask*> wake;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = wait_map_.find(c);
            if (it == wait_map_.end() || it->second.empty()) return false;
            wake.swap(it->second);
            wait_map_.erase(it);
            for (EkoTask* t : wake) {
                removeChannelWaitLocked(t);   // 还登记在别的 channel 上
                if (t->state == TaskState::BLOCKED) {
                    t->state = TaskState::RUNNABLE;
                    runq_.push_back(t);
                }
            }
        }
        cv_.notify_all();
        return true;
    }

    bool hasChannelWaiter(ChannelObject* c) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = wait_map_.find(c);
        return it != wait_map_.end() && !it->second.empty();
    }

    // ---- 阻塞原语（由 VM 的阻塞 opcode 调用）----
    //
    // wait_read/wait_write 的标准时序，避免丢唤醒：
    //
    //   1) arm() 向 poller 登记兴趣，拿到唤醒票据；
    //   2) requestParkUnlessWoken() 读票据并登记延迟挂起：
    //        - 票据已变（fd 在登记与挂起之间就绪）→ **不挂起**，返回 false；
    //          调用方重试系统调用（opcode 不回退 pc）。
    //        - 票据未变 → 登记 pending，返回 true，调用方立即退出解释循环；
    //          真正的 BLOCKED 推迟到 runTask 返回后的 finalizePark()。
    //
    // 为什么挂起必须「延迟」而不是当场置 BLOCKED：opcode 在本函数返回之后才做
    // `cur->pc -= N` 的 PC 回退；若当场 BLOCKED，poller 的 makeRunnable 会立刻
    // 入队，另一个 worker 就会拿「尚未回退的 pc」并发跑同一任务，本线程的回退
    // 随后落在对方推进过的 pc 上（0x07 崩溃的残留窗口）。延迟到 finalizePark()
    // 时回退已完成，配合 makeRunnable 的 RUNNING 守卫，彻底没有并发同跑窗口。
    //
    // 返回值语义：true = 已登记挂起（调用方必须退出解释循环）；false = 未挂起
    //             （fd 已就绪，调用方应重试）。不再是「恒为 true」。
    bool waitReadable(RawFd fd, int timeout_ms = -1) {
        EkoTask* t = currentTask();
        if (!t) return false;
        uint64_t ticket = NetPoller::instance().arm(fd, kReadable, t);
        if (timeout_ms >= 0) armTimeout(timeout_ms);
        t->wait_fd = fd;
        t->wait_events = kReadable;
        if (!requestParkUnlessWoken(t, ticket)) return false;   // fd 已就绪
        return true;   // true = 已挂起，调用方必须退出解释循环
    }

    bool waitWritable(RawFd fd, int timeout_ms = -1) {
        EkoTask* t = currentTask();
        if (!t) return false;
        uint64_t ticket = NetPoller::instance().arm(fd, kWritable, t);
        if (timeout_ms >= 0) armTimeout(timeout_ms);
        t->wait_fd = fd;
        t->wait_events = kWritable;
        if (!requestParkUnlessWoken(t, ticket)) return false;   // fd 已就绪
        return true;
    }

    // arm() 之后的「校验票据 + 登记延迟挂起」。
    //
    // NetPoller::arm() 的契约（NetPoller.hpp:176-178）：返回唤醒票据；调用方在
    // 真正 park() 之前必须检查票据是否已变化 —— 变了说明 fd 已就绪，不能挂起。
    //
    // 与「检查通过就直接置 BLOCKED」的区别：这里只把票据登记进 pending_park_，
    // **不立刻改 state**。原因是调用方（opcode）在 wait 返回之后才做
    // `cur->pc -= N` 的 PC 回退；若此时任务已是 BLOCKED，poller 的 makeRunnable
    // 会把它入队，另一个 worker 就会拿着「尚未回退的 pc」并发跑它，随后本线程的
    // `pc -= N` 落在对方推进过的 pc 上 —— 这正是 0x07 崩溃残留的那一档窗口。
    // 延迟到 runTask 返回后由 finalizePark() 收尾，保证回退先于「可被唤醒」。
    //
    // 返回 true  = 已登记延迟挂起（finalizePark 决定真 BLOCKED 还是放回队列）；
    // 返回 false = 票据已变（fd 已就绪），未挂起，调用方应重试系统调用。
    bool requestParkUnlessWoken(EkoTask* t, uint64_t ticket) {
        std::lock_guard<std::mutex> lk(mu_);
        if (t->wake_ticket != ticket) return false;
        pending_park_[t] = ticket;
        return true;
    }

    // runTask 返回后收尾一次延迟挂起（此时 opcode 的 PC 回退已经完成）。
    // 返回 true 表示本任务以「挂起」退出，调用方不要再把它按正常结束置 DONE。
    bool finalizePark(EkoTask* t) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = pending_park_.find(t);
        if (it == pending_park_.end()) return false;
        uint64_t ticket = it->second;
        pending_park_.erase(it);
        if (t->timed_out || t->wake_ticket != ticket) {
            // 窗口内已被唤醒（或被超时唤醒）：不 BLOCKED，直接放回队列续跑。
            t->timed_out = false;
            t->state = TaskState::RUNNABLE;
            runq_.push_back(t);
            cv_.notify_one();
            return true;
        }
        t->state = TaskState::BLOCKED;
        return true;
    }

    // 解除 fd 上的等待登记
    void cancelWait(RawFd fd) {
        NetPoller::instance().cancel(fd);
    }

    // 主动让出：把当前任务放回队尾，让别的任务先跑。
    // 用于在长 CPU 循环里插入协作式调度点。
    void yieldCurrent() {
        EkoTask* t = currentTask();
        if (!t) return;
        {
            std::lock_guard<std::mutex> lk(mu_);
            t->state = TaskState::RUNNABLE;
            runq_.push_back(t);
        }
        cv_.notify_one();
    }

    // ---- 供 VM 记录/查询当前任务 ----
    // C++17 inline static：每个线程一份的 TLS 指针
    inline static thread_local EkoTask* tls_current = nullptr;
    static EkoTask* currentTask() { return tls_current; }

    // ---- 统计 ----
    struct Stats {
        size_t runnable = 0;
        size_t blocked = 0;
        size_t done = 0;
        size_t poll_waiters = 0;
    };
    Stats stats() {
        std::lock_guard<std::mutex> lk(mu_);
        Stats s;
        s.runnable = runq_.size();
        for (auto* t : all_tasks_) {
            if (t->state == TaskState::BLOCKED) ++s.blocked;
            if (t->state == TaskState::DONE) ++s.done;
        }
        s.poll_waiters = NetPoller::instance().waiterCount();
        return s;
    }

    // 注册表：让所有任务可被遍历（调试/统计用）
    void track(const std::shared_ptr<EkoTask>& t) {
        std::lock_guard<std::mutex> lk(mu_);
        all_tasks_.push_back(t.get());
        owners_.emplace(t.get(), t);   // 保持 shared_ptr 存活
    }

    // 等待除 main 之外的所有任务结束。
    //
    // 为什么需要：主任务（root_task）在主线程上同步跑完 vm->run()，
    // 而 go 出来的协程跑在工作线程池上。如果主流程一 return 就关掉
    // 调度器，协程会被中途掐断（旧的 detach 实现靠进程退出兜底，
    // 表现为输出可能丢一半）。这里显式 drain，保证 main 返回时
    // 所有协程都已跑完 —— 与 Go 中 main 返回即退出的语义一致。
    bool waitAllDone(int timeout_ms = 5000) {
        auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(timeout_ms);
        for (;;) {
            bool pending = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                for (EkoTask* t : all_tasks_) {
                    if (t->state != TaskState::DONE) { pending = true; break; }
                }
            }
            if (!pending) return true;
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    // 全部存活任务（含已 DONE 的，供 GC 遍历用）
    std::vector<EkoTask*> liveTasks() {
        std::lock_guard<std::mutex> lk(mu_);
        return all_tasks_;
    }

    // 等待直到没有可运行任务且无阻塞任务（或超时）
    bool waitIdle(int timeout_ms) {
        auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(timeout_ms);
        std::unique_lock<std::mutex> lk(mu_);
        return cv_.wait_until(lk, deadline, [this] {
            if (runq_.empty()) return true;      // 队列空 = 暂时无事可做
            return false;
        });
    }

private:
    Scheduler() = default;

    void workerLoop() {
        for (;;) {
            EkoTask* t = nullptr;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [this] { return !running_ || !runq_.empty(); });
                if (!running_ && runq_.empty()) return;
                t = runq_.front();
                runq_.pop_front();
                t->state = TaskState::RUNNING;
            }

            tls_current = t;
            if (run_fn_) {
                run_fn_(*t);       // 跑到阻塞 / 结束 / halt 为止
            }
            tls_current = nullptr;

            // 若这次 return 是一次「延迟挂起」，在 opcode 的 PC 回退完成之后收尾：
            //   - 窗口内被唤醒/超时 → 放回运行队列（等同「不挂起，继续执行」）；
            //   - 否则置 BLOCKED，等待 poller 唤醒。
            // 放在这里（而不是 wait 里当场 BLOCKED）是为了让 pc 回退先于「可被唤醒」，
            // 消除「另一个 worker 拿未回退的 pc 并发跑同一任务」的残留窗口。
            finalizePark(t);

            if (t->state == TaskState::RUNNING) {
                // runTask 正常返回 = 执行结束
                t->state = TaskState::DONE;
            }
            // 唤醒所有 join 本任务的协程
            if (t->state == TaskState::DONE) {
                std::vector<EkoTask*> joiners;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    for (EkoTask* o : all_tasks_) {
                        if (o->state == TaskState::BLOCKED && o->join_target == t) {
                            joiners.push_back(o);
                        }
                    }
                }
                for (EkoTask* j : joiners) {
                    j->join_target = nullptr;
                    makeRunnable(j);
                }
            }
        }
    }

    // 简易超时：到点把任务唤醒（由 timer 线程处理）
    struct TimerEntry {
        EkoTask* task;
        std::chrono::steady_clock::time_point deadline;
    };
    void armTimeout(int ms) {
        EkoTask* t = tls_current;
        if (!t) return;
        std::lock_guard<std::mutex> lk(mu_);
        timers_.push_back(TimerEntry{t, std::chrono::steady_clock::now() +
                                           std::chrono::milliseconds(ms)});
    }
    void timerLoop() {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            std::vector<EkoTask*> expired;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (!running_) return;
                auto now = std::chrono::steady_clock::now();
                for (auto it = timers_.begin(); it != timers_.end();) {
                    if (it->deadline <= now) {
                        expired.push_back(it->task);
                        it = timers_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (EkoTask* t : expired) {
                RawFd fd = -1;
                bool wake = false;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    if (t->state == TaskState::BLOCKED) {
                        // 已在真正 BLOCKED：撤销 fd 登记，标记超时后入队。
                        fd = t->wait_fd;
                        t->timed_out = true;
                        t->wait_fd = -1;
                        wake = true;
                    } else if (pending_park_.find(t) != pending_park_.end()) {
                        // 正处在「已 arm、runTask 尚未返回」的延迟挂起窗口：
                        // 只打超时标记，由 finalizePark 放回队列（此时不能改
                        // RUNNING 任务的 state，否则会与它的 pc 回退竞争）。
                        fd = t->wait_fd;
                        t->timed_out = true;
                        t->wait_fd = -1;
                    }
                }
                if (fd != -1) NetPoller::instance().cancel(fd);
                if (wake) makeRunnable(t);
            }
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<EkoTask*> runq_;
    std::vector<std::thread> workers_;
    // select 的多路等待表：channel → 等它的任务。与 mu_ 同一把锁。
    std::unordered_map<ChannelObject*, std::vector<EkoTask*>> wait_map_;
    std::vector<TimerEntry> timers_;
    std::vector<EkoTask*> all_tasks_;
    std::unordered_map<EkoTask*, std::shared_ptr<EkoTask>> owners_;
    // 延迟挂起登记：waitReadable/waitWritable 校验票据通过后记在这里，
    // 由 workerLoop 在 runTask 返回（opcode 的 PC 回退已完成）后经
    // finalizePark() 决定真正 BLOCKED 还是放回队列。值是该次等待的票据。
    std::unordered_map<EkoTask*, uint64_t> pending_park_;
    std::thread timer_thread_;
    const Program* prog_ = nullptr;
    RunFn run_fn_;
    std::function<void(EkoTask*)> wake_observer_;   // 仅自测用，默认空
    bool running_ = false;
    uint64_t id_seq_ = 0;
};

}  // namespace eko

#endif  // EKO_RUNTIME_SCHEDULER_HPP
