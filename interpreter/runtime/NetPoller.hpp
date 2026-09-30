// NetPoller.hpp — fd -> 协程 就绪注册表（eko 版的 netpoll）
//
// 对应 Go 的 internal/poll + runtime.netpoll：Go 用 //go:linkname 直接把 fd
// 注册进 runtime 的 epoll/IOCP，阻塞读时把 M 让出去。这里没法改 runtime，
// 所以用一条独立线程跑 poll()/WSAPoll()，把「就绪的 fd」翻译成「唤醒对应协程」。
//
// 语义与 Go 一致：
//   协程写 fd.read()/write()/accept() 之前先 arm() 登记兴趣，
//   真的没数据时才 park() 交还 OS 线程；
//   poller 线程 poll() 返回后把就绪 fd 对应的协程改回 RUNNABLE 并入队。
// 于是业务侧写的是「顺序的阻塞代码」，实际跑的是「事件驱动」。
//
// 【为什么不直接用阻塞 socket】
// 阻塞 socket 要求一个协程独占一个 OS 线程。1 万个连接 = 1 万个线程，
// 每线程默认 8MB 栈，Windows 上线程栈还要额外 reserve/commit，成本无法接受。
// 改成 park/resume 后，阻塞期间的协程只占一份 EkoTask（几 KB），不占线程。

#ifndef EKO_RUNTIME_NETPOLLER_HPP
#define EKO_RUNTIME_NETPOLLER_HPP

#include "Task.hpp"
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
  #include <winsock2.h>
  #include <ws2tcpip.h>
  // Windows 头文件会定义一批 ANSI C 关键字同名的宏：
  //   wingdi.h  -> ERROR (=0)
  //   windef.h  -> TRUE (=1)、FALSE (=0)
  //   winbase.h -> CONST (=1)
  // 本项目的词法枚举正好有 TokenKind::ERROR / TRUE / FALSE / CONST，
  // 一旦这些宏生效，后面 include 的 parser.hpp 里
  // `case TokenKind::CONST:` 会被展开成 `case 1:` 之类而编译失败。
  // windef/wingdi 都有 include guard，不会二次定义，#undef 是安全的。
  #ifdef ERROR
  #undef ERROR
  #endif
  #ifdef TRUE
  #undef TRUE
  #endif
  #ifdef FALSE
  #undef FALSE
  #endif
  #ifdef CONST
  #undef CONST
  #endif
#else
  #include <poll.h>
  #include <unistd.h>
  #include <cerrno>
#endif

namespace eko {

// 平台相关的裸句柄类型
#if defined(_WIN32)
using RawFd = uintptr_t;   // Windows 上是 SOCKET
inline const RawFd kInvalidFd = static_cast<RawFd>(~0);
#else
using RawFd = int;
inline const RawFd kInvalidFd = -1;
#endif

// 三态返回码：立刻完成 / 需要挂起协程 / 失败。
// 之所以要区分 DONE 与 PARK：解释循环在 PARK 时必须退出并交还 OS 线程，
// 而 DONE 时继续执行下一条指令。这是「可挂起的阻塞 I/O」的核心语义。
// 注：枚举项不能叫 ERROR —— <windows.h> 的 wingdi.h 把 ERROR 宏定义成 0。
enum class IoResult : int { DONE = 0, PARK = 1, FAIL = 2 };

// 收发接口在两平台的名字不同（send/recv vs WSASend/WSARecv），且首参类型也不同
// （int vs SOCKET）。这里做一次统一别名，调用方直接传 fd 即可。
#if defined(_WIN32)
using SocketRef = SOCKET;
#else
using SocketRef = int;
#endif
inline SocketRef asSocket(RawFd fd) { return static_cast<SocketRef>(fd); }

// 所有 eko 管理的 fd 一律设为非阻塞。
// 这是 park/resume 模型的前提：系统调用绝不能真的把 OS 线程堵住，
// 否则「挂起协程、归还线程」就无从谈起 —— 线程已经卡在 recv 里了。
// 语义完全由 eko 自己用 poller 重建。
inline void setNonBlocking(RawFd fd) {
#if defined(_WIN32)
    u_long mode = 1;
    ioctlsocket(asSocket(fd), FIONBIO, &mode);
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#endif
}

// 判断上一次系统调用失败是否只是「数据没准备好」。
// 两种情况都返回 true：明确的 EAGAIN，或 Unix 上更常见的 EINTR。
inline bool wouldBlockLast() {
#if defined(_WIN32)
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

// 就绪事件位（与 POSIX poll 的取值一致，便于直接透传）
enum : short {
    kReadable = 0x001,
    kWritable = 0x004,
    kError    = 0x008,   // 出错/对端关闭，视为就绪，让上层 read 返回 0
};

// 平台 poll 事件掩码转换
inline short toPlatformEvents(short ev) {
#if defined(_WIN32)
    short p = 0;
    if (ev & kReadable) p |= POLLRDNORM;
    if (ev & kWritable) p |= POLLWRNORM;
    return p;
#else
    short p = 0;
    if (ev & kReadable) p |= POLLIN;
    if (ev & kWritable) p |= POLLOUT;
    return p;
#endif
}

struct PollWaiter {
    EkoTask* task = nullptr;
    short events = 0;
};

// fd -> 等待该 fd 就绪的协程队列（先到先服务）。
//
// 为什么要用队列而不是单个等待者：一个监听套接字上可能同时挂着多个
// accept 协程（「每个连接一个协程」的写法就会这样）。若按 fd -> 单个任务
// 存，第二次 arm 会把第一个覆盖掉，被覆盖的协程永远等不到唤醒 ——
// 症状是「N 个连接只成功 1 个，其余全部挂死，进程卡在 drain 超时」。
//
// 就绪时唤醒该 fd 上的**全部**等待者（广播语义）。对监听套接字这是对的：
// 一次 poll 报告可读只说明「至少有一个待 accept 的连接」，并不保证够每个
// 等待者一个，所以正确做法是全部叫醒、各自去抢，抢不到的重新挂起。
// 代价是偶发惊群，换来的是绝不丢唤醒。
class NetPoller {
public:
    using ReadyCallback = std::function<void(EkoTask*)>;

    static NetPoller& instance() {
        static NetPoller p;
        return p;
    }

    // 启动 poller 线程（幂等）。ready_cb 用于把就绪协程交回调度器。
    void start(ReadyCallback ready_cb) {
        std::lock_guard<std::mutex> lk(mu_);
        if (running_) return;
        ready_cb_ = std::move(ready_cb);
        running_ = true;
        thread_ = std::thread([this] { loop(); });
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!running_) return;
            running_ = false;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

    // 登记对 fd 的兴趣（追加到该 fd 的等待队列尾部，不覆盖已有等待者）。
    // 返回一个「唤醒票据」：调用方在真正 park() 之前应检查票据是否已变化，
    // 若变化说明 fd 在登记与挂起之间就已就绪，此时不能挂起，否则会丢唤醒。
    uint64_t arm(RawFd fd, short events, EkoTask* task) {
        std::lock_guard<std::mutex> lk(mu_);
        auto& q = waiters_[fd];
        // 同一 (fd, task) 只登记一次：重复 arm 视为「更新关心的事件」。
        // 否则一个任务在队列里出现两次，被唤醒后第二次 arm 又会再追加一条，
        // 于是就绪时会把它重复入队；未就绪时它会带着一条永远等不到事件的
        // 残留记录，直到 fd 关闭才被清掉。
        for (auto& w : q) {
            if (w.task == task) {
                w.events |= events;
                ++generation_;
                cv_.notify_one();
                return task->wake_ticket;
            }
        }
        q.push_back(PollWaiter{task, events});
        ++generation_;
        cv_.notify_one();
        return task->wake_ticket;
    }

    // 取消登记（读超时、连接被关闭、或改走阻塞路径时调用）。
    // 只摘掉这一个任务：同一 fd 上别的等待者不该受影响。
    void cancel(RawFd fd, EkoTask* task = nullptr) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!task) {
            waiters_.erase(fd);
            return;
        }
        auto it = waiters_.find(fd);
        if (it == waiters_.end()) return;
        for (size_t i = 0; i < it->second.size(); ++i) {
            if (it->second[i].task == task) {
                it->second.erase(it->second.begin() + static_cast<long>(i));
                break;
            }
        }
        if (it->second.empty()) waiters_.erase(it);
    }

    // 主动唤醒挂在该 fd 上的全部协程（例如对端关闭连接时叫醒读方）
    void wake(RawFd fd) {
        std::vector<EkoTask*> ts;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = waiters_.find(fd);
            if (it == waiters_.end()) return;
            for (auto& w : it->second) ts.push_back(w.task);
            waiters_.erase(it);
        }
        for (EkoTask* t : ts) ready_cb_(t);
    }

    // 等待者总数（所有 fd 的队列长度之和）
    size_t waiterCount() {
        std::lock_guard<std::mutex> lk(mu_);
        size_t n = 0;
        for (auto& kv : waiters_) n += kv.second.size();
        return n;
    }

private:
    NetPoller() = default;

    // poller 线程主循环
    void loop() {
        std::vector<RawFd> fds;
        std::vector<WaiterEntry> entries;

        while (true) {
            {
                std::unique_lock<std::mutex> lk(mu_);
                // 注册表有变化时立刻返回；否则最多等 5ms 做兜底轮询
                cv_.wait_for(lk, std::chrono::milliseconds(5), [this] {
                    return !running_ || generation_ != last_seen_generation_;
                });
                if (!running_) return;
                last_seen_generation_ = generation_;
            }

            {
                std::lock_guard<std::mutex> lk(mu_);
                fds.clear();
                entries.clear();
                fds.reserve(waiters_.size());
                entries.reserve(waiters_.size());
                for (auto& kv : waiters_) {
                    fds.push_back(kv.first);
                    // 同一 fd 上的多个等待者可能关心不同事件，
                    // 对 poll 而言取并集即可（少关心只会晚唤醒，不会丢唤醒）。
                    short ev = 0;
                    for (const auto& w : kv.second) ev |= w.events;
                    entries.push_back(WaiterEntry{toPlatformEvents(ev)});
                }
            }

            if (fds.empty()) continue;

            // 构造平台 pollfd 数组
#if defined(_WIN32)
            std::vector<WSAPOLLFD> pfds(fds.size());
            for (size_t i = 0; i < fds.size(); ++i) {
                pfds[i].fd = static_cast<SOCKET>(fds[i]);
                pfds[i].events = entries[i].platformEvents;
                pfds[i].revents = 0;
            }
            int n = WSAPoll(pfds.data(), static_cast<ULONG>(pfds.size()), 5);
#else
            std::vector<pollfd> pfds(fds.size());
            for (size_t i = 0; i < fds.size(); ++i) {
                pfds[i].fd = fds[i];
                pfds[i].events = entries[i].platformEvents;
                pfds[i].revents = 0;
            }
            int n = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 5);
#endif

            if (n <= 0) continue;   // 超时（0）或出错（-1），下一轮重试

            // 收集就绪的协程，先摘出注册表再回调，避免回调里再次 arm 造成死锁。
            // 就绪 fd 上的等待者**全部**取出：一次可读只保证「至少有一个」
            // 事件可用，抢不到名额的协程重跑系统调用后会再次挂起。
            std::vector<EkoTask*> ready;
            {
                std::lock_guard<std::mutex> lk(mu_);
                for (size_t i = 0; i < pfds.size(); ++i) {
                    if (pfds[i].revents == 0) continue;
                    auto it = waiters_.find(fds[i]);
                    if (it == waiters_.end()) continue;
                    for (auto& w : it->second) {
                        // 自增票据：任务在 park() 前据此发现「已被抢先唤醒」
                        ++w.task->wake_ticket;
                        ready.push_back(w.task);
                    }
                    waiters_.erase(it);
                }
            }
            for (EkoTask* t : ready) {
                ready_cb_(t);
            }
        }
    }

    struct WaiterEntry {
        short platformEvents;
    };

    std::mutex mu_;
    std::condition_variable cv_;
    std::unordered_map<RawFd, std::vector<PollWaiter>> waiters_;
    ReadyCallback ready_cb_;
    std::thread thread_;
    bool running_ = false;
    uint64_t generation_ = 0;
    uint64_t last_seen_generation_ = 0;
};

}  // namespace eko

#endif  // EKO_RUNTIME_NETPOLLER_HPP
