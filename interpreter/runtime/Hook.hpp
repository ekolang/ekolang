// Hook.hpp — 把阻塞 I/O 挂进 VMOptimized 的 computed-goto 循环
//
// VMOptimized::run() 是一个大 switch，opcode 直接操作 VM 成员
// (registers / ip / frames / call_stack / running)。要让同一个解释循环
// 驱动多个协程，必须把这些成员重定向到「当前任务的执行状态」。
//
// 做法是三个宏 + 一个切换函数：
//
//   #define registers  (cur->reg_window.data() + cur->reg_base)
//   #define ip         (cur->ip)
//   #define frames     (cur->frames)
//
// 宏让现有 2000+ 处 registers[i] / ip 全部自动变成「当前协程的」状态，
// 不需要逐行改写。VMOptimized 只需保存一个 EkoTask* cur。
//
// 挂起后必须 `return` 退出整个解释循环（不能 DISPATCH 回去），因为此时
// 协程所有权已交给 Scheduler，随时可能被别的线程恢复。恢复时从 cur->ip 续跑。

#ifndef EKO_RUNTIME_HOOK_HPP
#define EKO_RUNTIME_HOOK_HPP

#include "Scheduler.hpp"
#include "Syscall.hpp"
#include "Task.hpp"
#include "../core/Value.hpp"
#include <string>
#include <vector>

namespace eko {

// 协程句柄对象：让 eko 程序能持有 go 出来的任务
struct TaskObject : Object {
    std::shared_ptr<EkoTask> task;

    static TaskObject* create(std::shared_ptr<EkoTask> t) {
        auto* o = new TaskObject();
        o->type = ObjectType::TASK;
        o->marked = 0;
        o->size = sizeof(TaskObject);
        o->next = nullptr;
        o->task = std::move(t);
        return o;
    }
};

inline Value objectToValue(Object* o) {
    return Value::fromObject(static_cast<void*>(o));
}

inline SocketObject* asSocket(Value v) {
    if (!v.isObject()) return nullptr;
    Object* o = static_cast<Object*>(v.getObject());
    if (!o || o->type != ObjectType::SOCKET) return nullptr;
    return static_cast<SocketObject*>(o);
}

inline TaskObject* asTask(Value v) {
    if (!v.isObject()) return nullptr;
    Object* o = static_cast<Object*>(v.getObject());
    if (!o || o->type != ObjectType::TASK) return nullptr;
    return static_cast<TaskObject*>(o);
}

inline std::string valueToEkoString(const Value& v) {
    switch (v.type) {
        case ValueType::NIL: return "nil";
        case ValueType::BOOL: return v.getBool() ? "true" : "false";
        case ValueType::INT: return std::to_string(v.getInt());
        case ValueType::FLOAT: {
            double f = v.getFloat();
            if (f == static_cast<double>(static_cast<int64_t>(f))) {
                return std::to_string(static_cast<int64_t>(f));
            }
            return std::to_string(f);
        }
        case ValueType::STRING: {
            Object* o = static_cast<Object*>(v.getObject());
            if (o && o->type == ObjectType::STRING) {
                return static_cast<StringObject*>(o)->str();
            }
            return "<string>";
        }
        case ValueType::OBJECT: {
            // 向后兼容：处理可能存在的旧 OBJECT 类型
            Object* o = static_cast<Object*>(v.getObject());
            if (o && o->type == ObjectType::STRING) {
                return static_cast<StringObject*>(o)->str();
            }
            return "<object>";
        }
        default:
            // 其他引用类型（ARRAY, MAP, FUNCTION 等）
            return "<object>";
    }
    return "";
}

inline Value makeEkoString(const std::string& s) {
    StringObject* o = StringObject::create(s.c_str());
    return objectToValue(o);
}

// ---------------------------------------------------------------------------
// 建立监听套接字（非阻塞 + 复用地址）
// ---------------------------------------------------------------------------
inline SocketObject* netListen(const std::string& host, int port, IoResult* r) {
    *r = IoResult::FAIL;
    if (port < 0 || port > 65535) return nullptr;

    // Windows 上每个进程首次用 socket 必须 WSAStartup
#if defined(_WIN32)
    static bool wsa_inited = false;
    if (!wsa_inited) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return nullptr;
        wsa_inited = true;
    }
#endif

    RawFd fd = static_cast<RawFd>(socket(AF_INET, SOCK_STREAM, 0));
    if (fd == kInvalidFd) return nullptr;

    int one = 1;
    setsockopt(asSocket(fd), SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char*>(&one), sizeof(one));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (host.empty() || host == "0.0.0.0" || host == "*") {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (host == "localhost") {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    } else {
        // 极简 IPv4 解析：只认点分十进制，不引入 DNS 依赖
        unsigned a = 0, b = 0, c = 0, d = 0;
        if (std::sscanf(host.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4) {
#if defined(_WIN32)
            closesocket(asSocket(fd));
#else
            ::close(fd);
#endif
            return nullptr;
        }
        addr.sin_addr.s_addr = htonl((a << 24) | (b << 16) | (c << 8) | d);
    }

    if (bind(asSocket(fd), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
#if defined(_WIN32)
        closesocket(asSocket(fd));
#else
        ::close(fd);
#endif
        return nullptr;
    }
    if (listen(asSocket(fd), 128) != 0) {
#if defined(_WIN32)
        closesocket(asSocket(fd));
#else
        ::close(fd);
#endif
        return nullptr;
    }

    // 关键：设为非阻塞，否则 accept 会堵死 OS 线程，park/resume 就失效了
    setNonBlocking(fd);

    sockaddr_in bound{};
    socklen_t bl = sizeof(bound);
    uint16_t real_port = static_cast<uint16_t>(port);
    if (getsockname(asSocket(fd), reinterpret_cast<sockaddr*>(&bound), &bl) == 0) {
        real_port = ntohs(bound.sin_port);
    }

    SocketObject* s = SocketObject::create(fd, true);
    s->port = real_port;
    *r = IoResult::DONE;
    return s;
}

// ---------------------------------------------------------------------------
// 连接到远端（DNS 解析交回 OS，天然是阻塞的；解析只在 dial 阶段发生一次）
// ---------------------------------------------------------------------------
inline SocketObject* netDial(const std::string& host, int port, IoResult* r) {
    *r = IoResult::FAIL;
    if (port < 0 || port > 65535) return nullptr;

#if defined(_WIN32)
    static bool wsa_inited2 = false;
    if (!wsa_inited2) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return nullptr;
        wsa_inited2 = true;
    }
#endif

    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    char portbuf[16];
    std::snprintf(portbuf, sizeof(portbuf), "%d", port);
    struct addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), portbuf, &hints, &res) != 0 || !res) {
        return nullptr;
    }

    RawFd fd = static_cast<RawFd>(socket(res->ai_family, res->ai_socktype, res->ai_protocol));
    if (fd == kInvalidFd) { freeaddrinfo(res); return nullptr; }

    if (connect(asSocket(fd), res->ai_addr, static_cast<int>(res->ai_addrlen)) != 0) {
        freeaddrinfo(res);
#if defined(_WIN32)
        closesocket(asSocket(fd));
#else
        ::close(fd);
#endif
        return nullptr;
    }
    freeaddrinfo(res);
    setNonBlocking(fd);

    SocketObject* s = SocketObject::create(fd, false);
    s->port = static_cast<uint16_t>(port);
    s->peer = host + ":" + std::to_string(port);
    *r = IoResult::DONE;
    return s;
}

}  // namespace eko

#endif  // EKO_RUNTIME_HOOK_HPP
