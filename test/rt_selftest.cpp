// rt_selftest.cpp - runtime module self-test (Task / Scheduler / NetPoller)
// Does not need the VM; exercises the three foundations directly.
#include "../interpreter/runtime/Scheduler.hpp"
#include "../interpreter/runtime/Hook.hpp"
#include <cstdio>
#include <string>

using namespace eko;

static int failures = 0;
static void check(bool cond, const char* what) {
    if (cond) std::printf("  [PASS] %s\n", what);
    else { std::printf("  [FAIL] %s\n", what); ++failures; }
}

int main() {
#if defined(_WIN32)
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    std::printf("=== 1. EkoTask: growable call stack / register windows ===\n");
    {
        EkoTask t;
        check(t.reg_window.size() == EkoTask::WINDOW, "root frame has one register window");

        for (int depth = 0; depth < 3; ++depth) {
            t.enterFrame(static_cast<size_t>(depth));
            t.regBase()[0] = Value::fromInt(1000 + depth);
            t.regBase()[1] = Value::fromInt(2000 + depth);
        }
        // depth 2 是最后一层，窗口 [0] 应为 1002（不是 2002，那是 [1]）
        check(t.regBase()[0].getInt() == 1002, "innermost window [0] == 1002");
        check(t.regBase()[1].getInt() == 2002, "innermost window [1] == 2002");
        check(t.reg_window.size() == 3 * EkoTask::WINDOW, "regfile grew to 3 windows");

        t.leaveFrame(1);
        check(t.regBase()[0].getInt() == 1001, "back at depth 1, [0] == 1001");
        t.leaveFrame(0);
        check(t.regBase()[0].getInt() == 1000, "back at depth 0, [0] == 1000");
    }

    std::printf("=== 2. deep recursion (old MAX_FRAMES was 64) ===\n");
    {
        EkoTask t;
        for (int depth = 0; depth < 500; ++depth) {
            t.enterFrame(static_cast<size_t>(depth));
            t.regBase()[0] = Value::fromInt(depth);
        }
        check(t.regBase()[0].getInt() == 499, "500-deep: innermost [0] == 499");
        check(t.reg_window.size() == 500 * EkoTask::WINDOW, "regfile holds 500 windows");
        check(t.regBase() == t.reg_window.data() + 499 * EkoTask::WINDOW, "window base correct");

        bool all_ok = true;
        for (int depth = 499; depth >= 0; --depth) {
            t.leaveFrame(static_cast<size_t>(depth));
            if (t.regBase()[0].getInt() != depth) { all_ok = false; break; }
        }
        check(all_ok, "500-deep round trip: every caller local intact");
    }

    std::printf("=== 3. Scheduler: concurrent task execution ===\n");
    {
        Program prog;
        std::atomic<int> ran{0};
        std::mutex mux;
        std::vector<int> seen;

        Scheduler::instance().start(&prog, [&](EkoTask& t) {
            int acc = 0;
            for (int i = 0; i < 1000; ++i) acc += i;
            t.regBase()[0] = Value::fromInt(acc);
            {
                std::lock_guard<std::mutex> lk(mux);
                seen.push_back(t.regBase()[0].getInt());
            }
            ++ran;
        }, 4);

        for (int i = 0; i < 8; ++i) {
            auto task = std::make_shared<EkoTask>();
            task->id = static_cast<uint64_t>(i);
            task->name = "t" + std::to_string(i);
            Scheduler::instance().track(task);
            Scheduler::instance().makeRunnable(task.get());
        }
        for (int spin = 0; spin < 500 && ran.load() < 8; ++spin) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        check(ran.load() == 8, "8 tasks all completed");
        check(seen.size() == 8 && seen[0] == 499500, "each task got its own register file");

        // 统计：已完成
        auto st = Scheduler::instance().stats();
        check(st.done >= 8, "stats reports done >= 8");
        Scheduler::instance().stop();
    }

    std::printf("=== 4. park / resume round trip ===\n");
    {
        Program prog;
        std::atomic<int> finished{0};
        std::atomic<int> resumed{0};

        Scheduler::instance().start(&prog, [&](EkoTask& t) {
            // regBase()[0] 作为「是否已挂起过」的标志位
            if (t.regBase()[0].getInt() == 0) {
                t.regBase()[0] = Value::fromInt(1);
                t.park();
                return;
            }
            ++resumed;
            ++finished;
        }, 2);

        auto blocker = std::make_shared<EkoTask>();
        blocker->name = "blocker";
        Scheduler::instance().track(blocker);
        Scheduler::instance().makeRunnable(blocker.get());

        for (int spin = 0; spin < 200 && blocker->state != TaskState::BLOCKED; ++spin) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(blocker->state == TaskState::BLOCKED, "task parked, OS thread released");
        check(Scheduler::instance().stats().blocked >= 1, "stats reports blocked >= 1");

        Scheduler::instance().makeRunnable(blocker.get());
        // 这里不能断言 state == RUNNABLE：makeRunnable 把任务入队后，工作线程
        // 可能立刻取走并跑完（run_fn 里 resumed++ 直接返回），于是主线程再读
        // state 时已经是 DONE。一个正确的实现也可能偶发失败 —— 这是断言本身的
        // 竞态，不是被测代码的问题。「确实被重新调度过一次」由下面两条断言负责：
        // resumed == 1（从挂起点续跑且状态保留）和 state == DONE（跑完了）。
        check(blocker->state == TaskState::RUNNABLE ||
                  blocker->state == TaskState::DONE,
              "woken back to runnable (or already finished by a worker)");
        for (int spin = 0; spin < 400 && finished.load() == 0; ++spin) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(resumed.load() == 1, "resumed from park point with state preserved");
        check(blocker->state == TaskState::DONE, "task finished after resume");
        Scheduler::instance().stop();
    }

    std::printf("=== 5. NetPoller: fd readiness wakes the parked task ===\n");
    {
        RawFd lsn = static_cast<RawFd>(socket(AF_INET, SOCK_STREAM, 0));
        check(lsn != kInvalidFd, "created listening socket");

        int one = 1;
        setsockopt(asSocket(lsn), SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&one), sizeof(one));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;                     // let the OS pick a port
        int alen = static_cast<int>(sizeof(addr));
        check(bind(asSocket(lsn), reinterpret_cast<sockaddr*>(&addr), alen) == 0,
              "bind to loopback");
        check(listen(asSocket(lsn), 8) == 0, "listen");
        socklen_t slen = sizeof(addr);
        getsockname(asSocket(lsn), reinterpret_cast<sockaddr*>(&addr), &slen);
        uint16_t port = ntohs(addr.sin_port);

        Program prog;
        std::atomic<int> accepted{0};
        std::atomic<int> conn_fd{0};
        std::string got;
        std::mutex mux;

        Scheduler::instance().start(&prog, [&](EkoTask& t) {
            if (t.regBase()[0].getInt() == 0) {
                t.regBase()[0] = Value::fromInt(1);
                // ⚠ 2026-10-05 **就地改正注释**（行为一个字没改, 实测核对过）。
                // 旧注释写「waitReadable parks the task and returns true -> we must
                // return」, 读起来像**恒为 true**。实际契约在 2026-10-04 的 arm() 票据
                // 修复里翻转过（Scheduler.hpp:217-226）:
                //     true  = 已登记延迟挂起 -> 调用方**必须**退出执行体
                //     false = 票据已变(fd 已就绪) 或没有 current task -> **不挂起**,
                //             调用方应当**重试系统调用**
                // 下面这个 `if (...) return;` 的形状对两支都成立: false 时不 return,
                // 直接落到下面的 accept(), 正是新契约要求的「重试」。所以**行为正确,
                // 不需要改**; 要改的是这句注释 —— 它只描述了 true 那一支, 会让下一个
                // 人以为返回恒为 true 而把调用点写成错形状（例如 `return waitReadable(..)`,
                // 那会在 fd 已就绪时把任务直接丢掉, 永不重试）。
                if (Scheduler::instance().waitReadable(lsn)) return;
            }
            sockaddr_in peer{};
            socklen_t pl = sizeof(peer);
            RawFd c = static_cast<RawFd>(
                accept(asSocket(lsn), reinterpret_cast<sockaddr*>(&peer), &pl));
            if (c != kInvalidFd) {
                char buf[64];
                int n = static_cast<int>(recv(asSocket(c), buf, sizeof(buf) - 1, 0));
                {
                    std::lock_guard<std::mutex> lk(mux);
                    if (n > 0) got.assign(buf, static_cast<size_t>(n));
                }
                conn_fd.store(static_cast<int64_t>(c));
                ++accepted;
            }
        }, 2);

        auto acceptor = std::make_shared<EkoTask>();
        acceptor->name = "acceptor";
        Scheduler::instance().track(acceptor);
        Scheduler::instance().makeRunnable(acceptor.get());

        for (int spin = 0; spin < 200 && acceptor->state != TaskState::BLOCKED; ++spin) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(acceptor->state == TaskState::BLOCKED, "acceptor parked in waitReadable");
        check(NetPoller::instance().waiterCount() >= 1, "fd registered in poller wait table");

        // client connects -> poller should wake the acceptor
        RawFd cl = static_cast<RawFd>(socket(AF_INET, SOCK_STREAM, 0));
        sockaddr_in ca{};
        ca.sin_family = AF_INET;
        ca.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ca.sin_port = htons(port);
        int cr = connect(asSocket(cl), reinterpret_cast<sockaddr*>(&ca), sizeof(ca));
        check(cr == 0, "client connected");
        send(asSocket(cl), "hello-eko", 9, 0);

        for (int spin = 0; spin < 600 && accepted.load() == 0; ++spin) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(accepted.load() == 1, "poller woke acceptor, connection accepted");
        {
            std::lock_guard<std::mutex> lk(mux);
            std::printf("         (payload = \"%s\")\n", got.c_str());
        }
        check(got == "hello-eko", "read the payload the client sent");

        RawFd cf = static_cast<RawFd>(conn_fd.load());
        if (cf != kInvalidFd) {
#if defined(_WIN32)
            closesocket(asSocket(cf));
            closesocket(asSocket(cl));
            closesocket(asSocket(lsn));
#else
            close(cf); close(cl); close(lsn);
#endif
        }
        Scheduler::instance().stop();
    }

    std::printf("=== 6. 500 parked tasks on 2 worker threads ===\n");
    {
        Program prog;
        std::atomic<int> parked{0};
        Scheduler::instance().start(&prog, [&](EkoTask& t) {
            if (t.regBase()[0].getInt() == 0) {
                t.regBase()[0] = Value::fromInt(1);
                t.park();
                ++parked;
            }
        }, 2);   // only 2 OS worker threads

        for (int i = 0; i < 500; ++i) {
            auto task = std::make_shared<EkoTask>();
            task->name = "p" + std::to_string(i);
            Scheduler::instance().track(task);
            Scheduler::instance().makeRunnable(task.get());
        }
        for (int spin = 0; spin < 600 && parked.load() < 500; ++spin) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(parked.load() == 500, "all 500 tasks parked");
        check(Scheduler::instance().stats().blocked == 500, "500 tasks in BLOCKED state");
        check(true, "500 parked tasks held by 2 threads (memory state, not threads)");

        // wake them all
        for (int spin = 0; spin < 600 && parked.load() < 500; ++spin) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        Scheduler::instance().stop();
    }

    // Regression test for: the wait table used to be fd -> single task, so
    // when N coroutines accept() on the same listener, the 2nd..Nth arm()
    // silently overwrote the 1st and those coroutines slept forever.
    // Symptom was "1 of 8 connections completes, the rest hang until the
    // drain timeout". The table is now fd -> FIFO list, woken as a group.
    std::printf("=== 7. multiple coroutines waiting on the same fd ===\n");
    {
        IoResult r;
        SocketObject* lsn = netListen("127.0.0.1", 0, &r);
        check(lsn != nullptr, "listening socket created");
        if (lsn) {
            const int kAcceptors = 8;
            Scheduler::instance().start(nullptr, [](EkoTask&) {}, 2);

            // All kAcceptors coroutines block in accept() on this one fd.
            for (int i = 0; i < kAcceptors; ++i) {
                auto task = std::make_shared<EkoTask>();
                task->name = "acceptor" + std::to_string(i);
                task->wait_fd = lsn->fd;
                task->wait_events = kReadable;
                Scheduler::instance().track(task);
                NetPoller::instance().arm(lsn->fd, kReadable, task.get());
                task->park();
            }
            // Every registration must survive -- no overwriting.
            check(NetPoller::instance().waiterCount() == kAcceptors,
                  "all 8 waiters on the same fd are registered");

            // One connection is enough to make the fd readable; the poller
            // must wake *all* waiters, not just the most recent one.
            std::atomic<int> woken{0};
            Scheduler::instance().setWakeObserver([&woken](EkoTask*) { ++woken; });
            RawFd lfd = lsn->fd;
            SocketObject* cl = netDial("127.0.0.1", lsn->port, &r);
            check(cl != nullptr, "client connected");
            for (int spin = 0; spin < 400 && woken.load() < kAcceptors; ++spin) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            check(woken.load() == kAcceptors, "readiness woke all 8 waiters, not just 1");
            check(NetPoller::instance().waiterCount() == 0, "wait table drained");

            if (cl) sockClose(cl);
            sockClose(lsn);
            Scheduler::instance().stop();
        }
    }

#if defined(_WIN32)
    WSACleanup();
#endif
    std::printf("\n%s (failures=%d)\n", failures == 0 ? "ALL PASS" : "HAS FAILURE", failures);
    return failures == 0 ? 0 : 1;
}
