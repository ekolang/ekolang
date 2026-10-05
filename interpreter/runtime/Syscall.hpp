// Syscall.hpp — 暴露给 eko 程序的阻塞 I/O 原语
//
// 设计要点：每个函数返回三态，因为「挂起」和「完成」对解释器循环的
// 处理方式完全不同。
//
//   R_DONE    : 立刻拿到结果，解释器继续执行下一条指令
//   R_PARK    : 数据没准备好，已把当前协程交给 Scheduler，
//               解释器必须**立即退出循环**并归还 OS 线程
//   R_ERROR   : 出错，结果寄存器里放 nil
//
// 「立即退出循环」这一点是整个方案的关键。解释循环是 computed-goto 的
// 大 switch，一旦某个 opcode 让出控制权，就不能再 DISPATCH() 回去 ——
// 因为协程可能被别的线程改写 ip/寄存器。所以每个阻塞 opcode 结尾都是
// `return 0;` 而不是 `DISPATCH();`，由 Scheduler 稍后重新调 run_task()，
// 从 t.ip 继续。这就是 Go 里 goroutine 栈可保存/可恢复的等价物。

#ifndef EKO_RUNTIME_SYSCALL_HPP
#define EKO_RUNTIME_SYSCALL_HPP

#include "NetPoller.hpp"
#include "Scheduler.hpp"
#include "Task.hpp"
#include "../core/Object.hpp"
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
  #include <io.h>
  #include <fcntl.h>
#else
  #include <fcntl.h>
  #include <unistd.h>
  #include <cerrno>
#endif

namespace eko {

// 三态返回码 IoResult 定义在 NetPoller.hpp（与 RawFd 放在一起）。
// 见该文件中的说明：它区分「立刻完成」与「需要挂起协程」。

// 套接字对象
struct SocketObject : Object {
    RawFd fd = kInvalidFd;
    bool listening = false;
    bool closed = false;
    std::string peer;          // "ip:port"，便于调试
    uint16_t port = 0;

    static SocketObject* create(RawFd f, bool is_listener) {
        auto* o = new SocketObject();
        o->type = ObjectType::SOCKET;
        o->marked = 0;
        o->size = sizeof(SocketObject);
        o->next = nullptr;
        o->fd = f;
        o->listening = is_listener;
        o->closed = false;
        return o;
    }
};

// 统一的读/写/接受实现
//
// 步骤（以 read 为例）：
//   1) 先做一次非阻塞尝试 —— 有数据就直接 DONE，不惊动 poller；
//   2) 没数据则 arm() 登记兴趣，再用 parkUnlessWoken() 校验票据后挂起；
//      若 arm()↔park() 之间 fd 已就绪（票据已变）则不挂起、重试。
// 第 1 步很重要：热路径（数据已经在缓冲区里）完全不经过 poller，
// 一次系统调用 + 一次内存拷贝就结束。
inline IoResult sockRead(SocketObject* s, std::string& out) {
    if (!s || s->closed || s->fd == kInvalidFd) return IoResult::FAIL;
    out.clear();

    char buf[4096];
    for (;;) {
        // 1) 先试非阻塞读
        int n = static_cast<int>(recv(asSocket(s->fd), buf, sizeof(buf), 0));
        if (n > 0) { out.assign(buf, static_cast<size_t>(n)); return IoResult::DONE; }
        if (n == 0) { return IoResult::DONE; }              // 对端正常关闭
        if (!wouldBlockLast()) return IoResult::FAIL;      // 真实错误

        // 2) 没数据 -> 登记兴趣；若登记与挂起之间已就绪则不挂起，回到第 1 步重试。
        EkoTask* t = Scheduler::currentTask();
        if (!t) {
            // 没有 task 上下文（例如主线程直接调），退化为阻塞读
            int k = static_cast<int>(recv(asSocket(s->fd), buf, sizeof(buf), 0));
            if (k > 0) { out.assign(buf, static_cast<size_t>(k)); return IoResult::DONE; }
            return IoResult::FAIL;
        }
        uint64_t ticket = NetPoller::instance().arm(s->fd, kReadable, t);
        t->wait_fd = s->fd;
        t->wait_events = kReadable;
        if (Scheduler::instance().requestParkUnlessWoken(t, ticket)) {
            return IoResult::PARK;
        }
        // 票据已变 = fd 在 arm()↔park() 之间就绪：不挂起，重试 recv。
    }
}

inline IoResult sockWrite(SocketObject* s, const std::string& data) {
    if (!s || s->closed || s->fd == kInvalidFd) return IoResult::FAIL;
    size_t sent = 0;
    while (sent < data.size()) {
        int n = static_cast<int>(
            send(asSocket(s->fd), data.data() + sent,
                 static_cast<int>(data.size() - sent), 0));
        if (n > 0) { sent += static_cast<size_t>(n); continue; }
        if (n == 0) break;
        if (!wouldBlockLast()) return IoResult::FAIL;

        // 发送缓冲区满 -> 登记可写兴趣；已就绪则不挂起，继续续写。
        EkoTask* t = Scheduler::currentTask();
        if (!t) {
            int k = static_cast<int>(
                send(asSocket(s->fd), data.data() + sent,
                     static_cast<int>(data.size() - sent), 0));
            if (k > 0) { sent += static_cast<size_t>(k); continue; }
            return IoResult::FAIL;
        }
        uint64_t ticket = NetPoller::instance().arm(s->fd, kWritable, t);
        t->wait_fd = s->fd;
        t->wait_events = kWritable;
        if (Scheduler::instance().requestParkUnlessWoken(t, ticket)) {
            return IoResult::PARK;   // 恢复后需重新进入本函数续写
        }
        // 票据已变 = fd 在 arm()↔park() 之间已就绪：不挂起，回到 while 顶部
        // 继续发送（sent 已保留，续写语义与原来一致）。
    }
    return IoResult::DONE;
}

inline IoResult sockAccept(SocketObject* s, SocketObject** out_conn) {
    if (!s || s->closed || s->fd == kInvalidFd) return IoResult::FAIL;
    sockaddr_storage peer{};
    socklen_t plen = sizeof(peer);
    for (;;) {
        RawFd c = static_cast<RawFd>(
            accept(asSocket(s->fd), reinterpret_cast<sockaddr*>(&peer), &plen));
        if (c != kInvalidFd) {
            setNonBlocking(c);
            *out_conn = SocketObject::create(c, false);
            return IoResult::DONE;
        }
        if (!wouldBlockLast()) return IoResult::FAIL;

        EkoTask* t = Scheduler::currentTask();
        if (!t) {
            RawFd c2 = static_cast<RawFd>(
                accept(asSocket(s->fd), reinterpret_cast<sockaddr*>(&peer), &plen));
            if (c2 == kInvalidFd) return IoResult::FAIL;
            setNonBlocking(c2);
            *out_conn = SocketObject::create(c2, false);
            return IoResult::DONE;
        }
        uint64_t ticket = NetPoller::instance().arm(s->fd, kReadable, t);
        t->wait_fd = s->fd;
        t->wait_events = kReadable;
        if (Scheduler::instance().requestParkUnlessWoken(t, ticket)) {
            return IoResult::PARK;
        }
        // 票据已变 = fd 在 arm()↔park() 之间已就绪：不挂起，重试 accept。
    }
}

inline void sockClose(SocketObject* s) {
    if (!s || s->closed) return;
    s->closed = true;
    if (s->fd != kInvalidFd) {
        // 先摘掉 poller 登记，否则会往已关闭的 fd 上 poll
        NetPoller::instance().cancel(s->fd);
#if defined(_WIN32)
        closesocket(asSocket(s->fd));
#else
        ::close(s->fd);
#endif
        s->fd = kInvalidFd;
    }
}

}  // namespace eko

#endif  // EKO_RUNTIME_SYSCALL_HPP
