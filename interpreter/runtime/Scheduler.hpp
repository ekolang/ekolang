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
#include <memory>
#include <mutex>
#include <thread>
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
    std::shared_ptr<EkoTask> spawn(const std::string& name,
                                   uint8_t fn_index,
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

    // 把任务放回运行队列（幂等：已 DONE 的忽略）
    void makeRunnable(EkoTask* t) {
        if (!t) return;
        std::lock_guard<std::mutex> lk(mu_);
        if (t->state == TaskState::DONE) return;
        if (t->state == TaskState::RUNNABLE) return;   // 已在队列里
        t->state = TaskState::RUNNABLE;
        runq_.push_back(t);
        cv_.notify_one();
    }

    // ---- 阻塞原语（由 VM 的阻塞 opcode 调用）----
    //
    // wait_read/wait_write 的标准时序，避免丢唤醒：
    // 挂起当前任务直到 fd 可读。返回值恒为 true —— 语义是「调用方必须
    // 立即退出解释循环并交还 OS 线程」。
    //
    // 时序（防丢唤醒）：
    //   1) arm() 向 poller 登记兴趣，拿到唤醒票据
    //   2) 若 fd 在登记与挂起之间已经就绪，poller 会自增票据
    //   3) park() 挂起，解释循环 return
    // poller 之后 poll 到就绪，把任务改回 RUNNABLE 并重新入队。
    bool waitReadable(RawFd fd, int timeout_ms = -1) {
        EkoTask* t = currentTask();
        if (!t) return false;
        NetPoller::instance().arm(fd, kReadable, t);
        if (timeout_ms >= 0) armTimeout(timeout_ms);
        t->wait_fd = fd;
        t->wait_events = kReadable;
        t->park();
        return true;   // true = 已挂起，调用方必须退出解释循环
    }

    bool waitWritable(RawFd fd, int timeout_ms = -1) {
        EkoTask* t = currentTask();
        if (!t) return false;
        NetPoller::instance().arm(fd, kWritable, t);
        if (timeout_ms >= 0) armTimeout(timeout_ms);
        t->wait_fd = fd;
        t->wait_events = kWritable;
        t->park();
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
                if (t->state == TaskState::BLOCKED) {
                    // 超时唤醒：撤销 fd 登记，让上层 read 返回超时
                    if (t->wait_fd != -1) NetPoller::instance().cancel(t->wait_fd);
                    t->timed_out = true;
                    t->wait_fd = -1;
                    makeRunnable(t);
                }
            }
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<EkoTask*> runq_;
    std::vector<std::thread> workers_;
    std::vector<TimerEntry> timers_;
    std::vector<EkoTask*> all_tasks_;
    std::unordered_map<EkoTask*, std::shared_ptr<EkoTask>> owners_;
    std::thread timer_thread_;
    const Program* prog_ = nullptr;
    RunFn run_fn_;
    std::function<void(EkoTask*)> wake_observer_;   // 仅自测用，默认空
    bool running_ = false;
    uint64_t id_seq_ = 0;
};

}  // namespace eko

#endif  // EKO_RUNTIME_SCHEDULER_HPP
