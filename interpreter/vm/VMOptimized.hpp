#ifndef VM_OPTIMIZED_HPP
#define VM_OPTIMIZED_HPP

#include "VMBase.hpp"
#include "../core/Value.hpp"
#include "../core/Opcode.hpp"
#include "../core/Object.hpp"
#include "../core/Object.hpp"
// M1-E 步骤 1：GC 成员从 `HeapGC gc;`（按值具体类型）改成
// `std::unique_ptr<IGC> gc_`，实现由构造时注入（见下方 gc_ 的注释）。
//
// **本文件现在只 include IGC.hpp，不 include HeapGC.hpp / NoneGC.hpp。**
// 这是本轮改动的实际收益，也是判据：换 GC 实现不再需要动这个文件。
// 以前 `#include "GC.hpp"` 把具体实现连同那个 `using X = HeapGC;` 兼容别名
// 一起拖进来，于是「VM 用的是哪个 GC」写死在了成员声明上。
//
// vm/GC.hpp **没有删**：它里面的那个旧名→HeapGC 兼容别名仍被
// test/gc_stress.cpp:25,55,85,117 直接使用（那个自测不经过 VM）。
// 等那些调用点也迁到 IGC* 之后，本 shim 才能整体删除。
#include "../core/IGC.hpp"         // IGC 接口（本文件全程只依赖它）
#include "../core/ObjectFactory.hpp"  // 带 GC 重载的 create 的唯一定义处（链接必需）
#include "../cache/InlineCache.hpp"
// 运行时支撑：协程调度 + 可挂起 I/O + fd 注册表
#include "../runtime/Hook.hpp"
#include "../runtime/Scheduler.hpp"
#include "../runtime/Syscall.hpp"
#include "../runtime/Task.hpp"
#include <vector>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <string>
#include <iostream>
#include <sstream>
#include <cmath>
#include <algorithm>
#include <thread>
#include <mutex>
#include <atomic>
#include <cstdlib>   // std::getenv / std::strtol（仅测试用注入点用；默认关闭）

// ════════════════════════════════════════════════════════════════════════
// 执行状态重定向到「当前协程」
//
// 解释循环里有 2000+ 处 `registers[i]` / `ip` / `frames` / `call_stack`
// 访问。逐处改成 cur->xxx 既机械又易错，因此用一组宏把这些名字整体重定向
// 到当前协程 EkoTask* cur 的等价成员：
//
//     registers[i]  ->  cur->regBase()[i]   寄存器堆 + 当前帧窗口基址
//     ip            ->  cur->ip            每个协程有自己的 pc
//     frames        ->  cur->frames        每个协程有自己的调用栈
//     call_stack    ->  cur->stack         每个协程自己的局部栈
//     running       ->  cur->is_running
//
// 这样同一个 computed-goto 解释循环就能驱动任意数量的协程：
// 切换 cur 即切换执行上下文，所有 opcode 的语义保持不变。
//
// 宏必须定义在类体之前，因为类内的成员函数（readByte 等）也要用到 ip。
// ════════════════════════════════════════════════════════════════════════
#define registers   (cur->regBase())
#define ip          (cur->pc)
#define frames      (cur->call_frames)
#define call_stack  (cur->loc_stack)
#define running     (cur->is_running)
#define panic_value (cur->panic_value)
// 注：defer 状态**已经**按协程隔离了 —— 它在 EkoTask::defer_pending 上，
//     不在这里。原因见类体里那段注释。

class VMOptimized : public VMBase {
public:
    // 帧结构直接复用 runtime/EkoFrame：它用 reg_base 做寄存器开窗，
    // 取代了旧版 std::vector<Value> savedRegs 的全窗口快照。
    using CallFrame = eko::EkoFrame;

    static constexpr int MAX_REGISTERS = 256;
    // 兜底上限，防止真正的无限递归把内存吃光。
    // 旧值是 64（正常程序都嫌小），这里放宽到 10000 层；
    // 实际限制来自 EkoTask::regs 的内存占用（每帧 256 个 Value）。
    static constexpr int MAX_FRAMES = 10000;
    static constexpr int MAX_CACHE_SIZE = 1024;

private:
    // ── 执行状态重定向到「当前协程」 ──
    // 下面的宏让整个解释循环里所有 registers[i] / ip / frames / call_stack
    // 自动指向 cur 指向的 EkoTask。这是让一个解释循环驱动多个协程的关键：
    // 不用逐行改写 2000+ 处寄存器访问，只需在切换协程时改 cur。
    //
    // 必须是 thread_local：调度器的工作线程池里多个线程会并发进入同一个
    // VMOptimized 实例（共享字节码/常量/全局表），各自跑不同的 EkoTask。
    // 若 cur 是普通成员，线程 A 刚设好 cur=A，线程 B 就改成 cur=B，
    // 于是 A 接下来的寄存器访问全部落到 B 的寄存器堆上 —— 直接踩内存。
    // （这个 bug 表现为 test_goroutine 输出正确后进程以 0xC0000005 崩溃。）
    static inline thread_local eko::EkoTask* cur = nullptr;

    // 根任务：程序入口（非 go 出来的那个），生命周期与 VM 相同
    eko::EkoTask root_task;

    uint8_t* bytecode;
    size_t bytecode_size;

    std::vector<Value> constants;
    std::unordered_map<std::string, Value> globals;

    std::vector<VMBase::FunctionEntry> function_table;

    // 方法分派表：`ClassName::method` -> 函数表下标。见 VMBase::setMethodTable。
    std::unordered_map<std::string, uint8_t> method_table;

    // ── 执行状态全部托管给 cur（当前协程）──
    // 宏重定向见文件末尾 EKO_RUNTIME_REDIRECT 区块。
    // 共享部分（只读）留在 VM 上；可变部分（寄存器/栈/帧/pc）在每个协程里。
    eko::Scheduler* sched = nullptr;

    // GC：改由 `std::unique_ptr<IGC>` 持有，具体实现（mark-sweep / none）
    // 在构造时决定。这是 M1-E 步骤 1 的核心 —— 改之前这里是 `HeapGC gc;`，
    // 按值的**具体类型**，于是换策略必须改这个文件，而 getGC() 返回的
    // 也是具体类型引用，对外同样漏着实现。
    //
    // 为什么用 unique_ptr（而不是裸 IGC* 或引用成员），三个问题各自的答案：
    //
    //   1. 怎么持有 —— unique_ptr<IGC>，**VM 自己拥有**。
    //      裸 IGC* 的话，GC 的生死就变成调用方的责任，而 VM 有 5 条创建
    //      路径（Interpreter.hpp:398,399,416,443,701,846 里的 initVM），
    //      少配一次就是一个悬垂指针。引用成员则根本没法表达「可能没有」。
    //      指针类型再收窄成 IGC&：本文件对外只暴露 getGC() 一个入口，
    //      没有任何地方需要换个 GC 进来。
    //
    //   2. 析构顺序 —— GC 是本对象的成员，~VMOptimized 的函数体跑完之后
    //      才析构它，顺序由声明顺序与 C++ 规则保证，不依赖任何人记得
    //      先删谁。刻意**不**选「Interpreter 拥有 GC、VM 持非拥有裸指针」：
    //      那条路要靠人记住 delete vm 必须在 reset(gc) 之前，
    //      而 initVM 里有 5 处重建，两处顺序写反就是 use-after-free。
    //
    //   3. 构造失败 —— unique_ptr 成员。若构造过程中（setRootTracer 之后
    //      的任何一步）抛异常，已构造的成员按逆序析构，GC 被释放，不泄漏、
    //      不会 double-free。反过来「先 new GC 再 new VM、VM 构造失败」是
    //      经典泄漏点，本设计从根上没有这个窗口。
    //
    // IGC 有虚析构（继承自 IAllocator.hpp:88 的 `virtual ~IAllocator()`），
    // 所以 unique_ptr<IGC> 删 HeapGC/NoneGC 是对的，不是 UB。
    std::unique_ptr<IGC> gc_;

    // 9.4 每个全局变量名缓存一份 InlineCache，命中时直接返回缓存值
    //      （下标 = 全局名常量在常量表中的索引）。
    InlineCache global_caches[MAX_CACHE_SIZE];
    // 9.2 调用点内联缓存：缓存最近调用的函数与 arity
    CallCache call_cache;
    // 9.1 对象字段访问内联缓存（GET_FIELD/SET_FIELD 共用）
    PropertyCache field_cache;

    std::string error_message;

    // defer 的执行状态不在这里，而在 eko::EkoTask::defer_pending（见 Task.hpp）。
    //
    // 这一版之前这里有一个 VM 级的 std::unique_ptr<DeferState> defer_state，
    // 外加一个 VM 级的 vector<DeferEntry> defer_stack；两者都从未真正接上：
    //   - op_defer_push 写的是 frames.back().deferred_fns，而 op_return 读的是
    //     defer_state->remaining，两者是**两个互不相干的容器**，
    //     所以 `defer cleanup()` 一行日志都不打。
    //   - defer_state 是整个 VM 共享的单个值，而 registers / ip / frames /
    //     call_stack 早已按协程隔离。即使把上面那根线接上，两个协程各自 defer
    //     也会互相覆盖对方，表现为「A 的 defer 在 B 的函数返回时被执行」，
    //     且只在并发时偶发 —— 比「defer 不执行」更难查。
    // 所以 defer 状态整个搬进 EkoTask：每协程一份挂起返回的栈。
    // 顶层（函数外）的 defer 由编译器直接报错，见 Compiler::parseDefer。

    uint8_t readByte() { return *ip++; }

    // 从已 PUSH 好实参的调用栈上建帧并跳进函数体，返回新的 ip。
    // 定义在类外（switch 的 case 之间放不了成员函数定义）。
    uint8_t* enterFunction(uint8_t fnIdx, uint8_t argc, uint8_t dst);

    uint16_t readShort() {
        uint16_t val = *ip++;
        val |= (*ip++) << 8;
        return val;
    }

    // ---- 局部槽读写（唯一入口） ----
    //
    // 未装箱的槽直接读写 call_stack[frame_pointer + slot]；被闭包捕获过的槽
    // 读写共享单元。所有 OP_LOAD_LOCAL / OP_STORE_LOCAL 都必须走这里 ——
    // 只要有一处绕过，「装箱前写进去的值」和「闭包读到的值」就会分裂成两份，
    // 症状是闭包明明捕获到了变量却读到 nil。
    Value loadLocal(uint8_t slot) {
        CallFrame& f = frames.back();
        if (!f.cells.empty() && slot < f.cells.size() && f.cells[slot]) {
            return f.cells[slot]->value;
        }
        return call_stack[f.frame_pointer + slot];
    }

    void storeLocal(uint8_t slot, const Value& v) {
        CallFrame& f = frames.back();
        if (!f.cells.empty() && slot < f.cells.size() && f.cells[slot]) {
            f.cells[slot]->value = v;
            return;
        }
        call_stack[f.frame_pointer + slot] = v;
    }

    // 取出 slot 号对应的共享单元，**没有就当场装箱**。
    //
    // 「当场」是语义要求，不是省事：捕获发生的这一刻，单元里的初值必须取自
    // call_stack 里那个槽当时的值，之后该槽的读写就都改道走单元（loadLocal /
    // storeLocal 认 cells[slot] 非空）。所以装箱必须发生在 OP_CLOSURE 里，
    // 而不是提前把所有可能捕获的槽都装箱好。
    //
    // 表按需扩容到 slot+1，没用过闭包的函数 cells 始终是空 vector，
    // 不会为每个调用帧多一次堆分配。
    Upvalue* cellForSlot(uint8_t slot) {
        CallFrame& f = frames.back();
        if (f.cells.size() <= static_cast<size_t>(slot)) {
            f.cells.resize(static_cast<size_t>(slot) + 1, nullptr);
        }
        if (!f.cells[slot]) {
            // 初值来自栈槽。此刻 call_stack 里的值一定是权威的：装箱之前的
            // 任何写入都只落在栈上。
            const size_t idx = f.frame_pointer + static_cast<size_t>(slot);
            const Value init = (idx < call_stack.size()) ? call_stack[idx]
                                                         : Value::fromNil();
            f.cells[slot] = new Upvalue(init);
        }
        return f.cells[slot];
    }

    // 所有 VMOptimized 实例共享一把输出锁。
    // print 不是热路径，串行化整行的开销可以忽略；换来的是多协程并发
    // 输出时不会串行交错。
    static std::mutex& printMutex() {
        static std::mutex m;
        return m;
    }

    void printValue(const Value& val) {
        if (val.isNil()) {
            std::cout << "nil";
        } else if (val.isBool()) {
            std::cout << (val.getBool() ? "true" : "false");
        } else if (val.isInt()) {
            std::cout << val.getInt();
        } else if (val.isFloat()) {
            double f = val.getFloat();
            if (f == std::floor(f) && std::abs(f) < 1e15) {
                std::cout << static_cast<int64_t>(f);
            } else {
                std::cout << f;
            }
        } else if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj) {
                if (obj->type == ObjectType::STRING) {
                    StringObject* str = static_cast<StringObject*>(obj);
                    std::cout << str->c_str();
                } else if (obj->type == ObjectType::ARRAY) {
                    ArrayObject* arr = static_cast<ArrayObject*>(obj);
                    std::cout << "[";
                    for (uint32_t i = 0; i < arr->length; ++i) {
                        if (i > 0) std::cout << ", ";
                        printValue(arr->get(i));
                    }
                    std::cout << "]";
                } else if (obj->type == ObjectType::MAP) {
                    MapObject* m = static_cast<MapObject*>(obj);
                    std::cout << "{";
                    bool first = true;
                    for (uint32_t b = 0; b < m->bucket_count; ++b) {
                        for (auto* e = m->buckets[b]; e; e = e->next) {
                            if (isHiddenKey(e->key)) continue; // `__type` 之类不显示
                            if (!first) std::cout << ", ";
                            std::cout << e->key << ": ";
                            printValue(e->value);
                            first = false;
                        }
                    }
                    std::cout << "}";
                } else {
                    std::cout << "<object>";
                }
            } else {
                std::cout << "nil";
            }
        }
    }

    // 该值是不是字符串。`+` 的字符串重载判据用它（见 op_add_int）。
    //
    // 单独抽出来是因为 ObjectType 在字符串之外还有很多种，而 `+` 只关心
    // 「是不是 STRING」：写成 `v.isObject() && type==STRING` 的话，
    // 数组/字典在别的分支里就会被误判。
    static bool isStringValue(const Value& v) {
        if (!v.isObject()) return false;
        Object* o = static_cast<Object*>(v.getObject());
        return o && o->type == ObjectType::STRING;
    }

    std::string valueToString(const Value& val) {
        if (val.isNil()) {
            return "nil";
        } else if (val.isBool()) {
            return val.getBool() ? "true" : "false";
        } else if (val.isInt()) {
            return std::to_string(val.getInt());
        } else if (val.isFloat()) {
            double f = val.getFloat();
            if (f == std::floor(f) && std::abs(f) < 1e15) {
                return std::to_string(static_cast<int64_t>(f));
            }
            std::ostringstream os;
            os << f;
            return os.str();
        } else if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj && obj->type == ObjectType::STRING) {
                return std::string(static_cast<StringObject*>(obj)->c_str());
            }
            // 容器也要能字符串化：string(x) 与 print(x) 走的是两个不同的
            // 格式化函数，这里原先漏了 ARRAY/MAP，导致 string([1,2]) 得到
            // "<object>" 而 print([1,2]) 得到 "[1, 2]"——同一个值两种说法。
            // 格式与 printValue 保持一致。
            if (obj && obj->type == ObjectType::ARRAY) {
                const ArrayObject* arr = static_cast<const ArrayObject*>(obj);
                std::string s = "[";
                for (uint32_t i = 0; i < arr->length; ++i) {
                    if (i > 0) s += ", ";
                    s += valueToString(arr->get(i));
                }
                return s + "]";
            }
            if (obj && obj->type == ObjectType::MAP) {
                const MapObject* m = static_cast<const MapObject*>(obj);
                std::string s = "{";
                bool first = true;
                for (uint32_t b = 0; b < m->bucket_count; ++b) {
                    for (auto* e = m->buckets[b]; e; e = e->next) {
                        if (isHiddenKey(e->key)) continue; // `__type` 之类不显示
                        if (!first) s += ", ";
                        s += e->key;
                        s += ": ";
                        s += valueToString(e->value);
                        first = false;
                    }
                }
                return s + "}";
            }
            return "<object>";
        }
        return "";
    }

    static inline double toFloat(const Value& v) {
        if (v.isFloat()) return v.getFloat();
        if (v.isInt()) return static_cast<double>(v.getInt());
        return 0.0;
    }

    // ── 统一数值转换助手（修复数值指令类型分派不一致的核心）────────────
    // Value 的 union 不可跨类型读取：getInt() 读一个 FLOAT 会拿到双精度
    // 位模式、getFloat() 读一个 INT 会拿到无意义的尾数。因此所有数值
    // opcode 必须经由这两个助手按 type 分派，不能直接调 getInt/getFloat。
    static inline int64_t toInt(const Value& v) {
        if (v.isInt()) return v.getInt();
        if (v.isFloat()) return static_cast<int64_t>(v.getFloat());
        return 0;
    }

    static inline bool isNumeric(const Value& v) {
        return v.isInt() || v.isFloat();
    }

    // string(x) 里的 x 是 STRING 时的取文本；非 STRING 返回空串。
    static inline const StringObject* asString(const Value& v) {
        if (!v.isObject()) return nullptr;
        Object* obj = static_cast<Object*>(v.getObject());
        if (!obj || obj->type != ObjectType::STRING) return nullptr;
        return static_cast<const StringObject*>(obj);
    }

    // int(x) / float64(x) 的显式类型转换。
    //
    // 与 toInt/toFloat 的区别：这两个接受**任意**类型，STRING 走字符串解析，
    // 所以 int("7") 得 7 而不是 0。编译器对 int() 一律发射 OP_FLOAT_TO_INT、
    // 对 float64() 一律发射 OP_INT_TO_FLOAT（见 Compiler.hpp 的 parseBuiltinCall），
    // 它拿不到实参的静态类型，因此按 type 分派只能放在这里做。
    //
    // 解析失败返回 0，与 OP_STRING_TO_INT / OP_STRING_TO_FLOAT 的容错口径一致
    // （语言没有 error 通道，转换失败不抛异常）。
    static inline int64_t toIntConvert(const Value& v) {
        if (const StringObject* s = asString(v)) {
            try { return std::stoll(s->str()); } catch (...) { return 0; }
        }
        return toInt(v);
    }

    static inline double toFloatConvert(const Value& v) {
        if (const StringObject* s = asString(v)) {
            try { return std::stod(s->str()); } catch (...) { return 0.0; }
        }
        return toFloat(v);
    }

    // ── libm 数学内建：名字 → C 函数 ─────────────────────────────────────
    // OP_NATIVE1 / OP_NATIVE2 里的名字来自常量池，opcode 本身不认识任何
    // 具体函数，靠这两张表分发。表和 core/Builtins.hpp 的 ekoMathArity
    // 必须一一对应：那边决定 arity 并据此发 1 参还是 2 参的操作码，这边
    // 少一个名字的话 op_native1 会查不到、退化成 nil，而**不报错** ——
    // 编译器已经查过 arity 了，它不知道还差一张表。
    //
    // 没有收录 abs/min/max/clamp/sign/floor/ceil/trunc/round：那些是
    // core/Prelude.hpp 注入的 eko 源码函数，返回 int。收进这里会让
    // isBuiltinName 抢先命中、把 prelude 版本架空，返回类型从 int 悄悄
    // 变成 float（floor(-1.5) 会给 -1.0 而不是 -2）。
    //
    // `ln` 才是自然对数：`log` 是词法器里已有的 IO 关键字，不能占用。
    using MathFn1 = double (*)(double);
    using MathFn2 = double (*)(double, double);

    static const std::unordered_map<std::string, MathFn1>& mathFn1Table() {
        static const std::unordered_map<std::string, MathFn1> t = {
            {"sqrt",  +[](double x) { return std::sqrt(x);  }},
            {"exp",   +[](double x) { return std::exp(x);   }},
            {"ln",    +[](double x) { return std::log(x);   }},
            {"log2",  +[](double x) { return std::log2(x);  }},
            {"log10", +[](double x) { return std::log10(x); }},
            {"sin",   +[](double x) { return std::sin(x);   }},
            {"cos",   +[](double x) { return std::cos(x);   }},
            {"tan",   +[](double x) { return std::tan(x);   }},
            {"asin",  +[](double x) { return std::asin(x);  }},
            {"acos",  +[](double x) { return std::acos(x);  }},
            {"atan",  +[](double x) { return std::atan(x);  }},
            {"sinh",  +[](double x) { return std::sinh(x);  }},
            {"cosh",  +[](double x) { return std::cosh(x);  }},
            {"tanh",  +[](double x) { return std::tanh(x);  }},
            {"cbrt",  +[](double x) { return std::cbrt(x);  }},
        };
        return t;
    }

    static const std::unordered_map<std::string, MathFn2>& mathFn2Table() {
        static const std::unordered_map<std::string, MathFn2> t = {
            {"pow",   +[](double a, double b) { return std::pow(a, b);   }},
            {"atan2", +[](double a, double b) { return std::atan2(a, b); }},
            {"hypot", +[](double a, double b) { return std::hypot(a, b); }},
            // fmod 是真正的浮点取余（fmod(7.5,2)=1.5），和运算符 % 是两个
            // 东西：% 恒为整数（7.5 % 2 == 1）。别拿 % 顶替。
            // 除零返回 0，对齐 op_div_int / op_mod_int 的保护口径。
            {"fmod",  +[](double a, double b) {
                 return b != 0.0 ? std::fmod(a, b) : 0.0;
             }},
        };
        return t;
    }

    // 从常量池取 OP_NATIVE* 的函数名。名字是 intern 过的字符串常量。
    // 显式收 vector 而不是直接摸成员 constants：这里要能当 static 工具用，
    // 而 constants 是实例成员。
    static inline std::string nativeName(const std::vector<Value>& constants, uint8_t idx) {
        if (idx >= constants.size()) return std::string();
        const Value& c = constants[idx];
        if (c.isObject()) {
            if (const StringObject* s = static_cast<const StringObject*>(c.getObject()))
                return s->str();
        }
        return std::string();
    }

    // 相等判定：两边都是数值时走数值比较（允许 INT/FLOAT 混比），
    // 其余类型沿用 Value::operator== 的结构化比较。
    // 修复前直接用 operator==，它先比 type，导致 153.0 == 153 恒为 false，
    // 与走 toFloat 的 < > <= >= 语义不一致。
    // == / != 的语义。数值走浮点混比；字符串按**内容**比。
    //
    // 为什么字符串要单独处理：Value::operator== 对 OBJECT 只比指针
    // （Value.hpp: `case ValueType::OBJECT: return as_object == other.as_object;`），
    // 于是内容相同但来源不同的字符串会被判为不等。字面量因为常量池去重
    // 总是同一个对象，所以 `"a" == "a"` 碰巧成立；但运行期产生的字符串
    // （recv() 的返回值、字符串拼接的结果）是新对象，于是
    // `recv(conn) != ""` 在读到 EOF 时恒为 true，循环永远停不下来。
    //
    // 修在这里而不是 Value::operator==，是为了只影响 == / != 这两个 opcode
    // —— 内联缓存等处仍依赖 operator== 的指针语义，不受牵连。
    static inline bool valuesEqual(const Value& x, const Value& y) {
        if (isNumeric(x) && isNumeric(y)) {
            return toFloat(x) == toFloat(y);
        }
        if (x.type == ValueType::OBJECT && y.type == ValueType::OBJECT) {
            const Object* sx = static_cast<const Object*>(x.getObject());
            const Object* sy = static_cast<const Object*>(y.getObject());
            if (sx && sy && sx->type == ObjectType::STRING &&
                sy->type == ObjectType::STRING) {
                return static_cast<const StringObject*>(sx)->str() ==
                       static_cast<const StringObject*>(sy)->str();
            }
        }
        return x == y;
    }

    // ────────────────────────────────────────────────────────────────────
    // 执行状态重定向
    //
    // 解释循环里有 2000+ 处 `registers[i]` / `ip` / `frames` / `call_stack`
    // 访问。逐处改成 cur->xxx 既是机械劳动又极易出错，因此用一组宏把
    // 这些名字整体重定向到「当前协程」的等价成员：
    //
    //     registers[i]  ->  cur->regBase()[i]   // 寄存器堆 + 当前帧窗口基址
    //     ip            ->  cur->ip            // 每个协程有自己的 pc
    //     frames        ->  cur->frames        // 每个协程有自己的调用栈
    //     call_stack    ->  cur->stack         // 每个协程自己的局部栈
    //     running       ->  cur->is_running
    //
    // 这样同一个 computed-goto 解释循环就能驱动任意数量的协程：
    // 切换 cur 即切换执行上下文，opcode 语义完全不变。
    // ────────────────────────────────────────────────────────────────────
public:
    // M1-E 步骤 2：GC 由调用方（Interpreter::initVM，按 gcOptions() 选好实现）
    // 构造后移交给本对象。本文件因此**不含任何选实现的分支** ——
    // 「mark-sweep 还是 none」只有一个决定点，Interpreter.hpp:createGC()。
    // 两个 VM 头文件各写一遍 switch 的话，就又制造一次技术债 #2 那种分叉。
    //
    // 刻意**不给默认参数**：留一个 VMOptimized() 等于留一条「忘了传 GC」的
    // 路径，而那条路径的失败现场在第一次 collect() 才出现，离犯错的代码
    // 有几百行远。宁可构造就报错。
    explicit VMOptimized(std::unique_ptr<IGC> g)
        : gc_(std::move(g))
        , bytecode(nullptr)
        , bytecode_size(0) {
        if (!gc_) throw std::invalid_argument("VMOptimized: GC 实例为 nullptr");
        root_task.name = "main";
        cur = &root_task;
        // 8.1 寄存器 + 全局/常量 注册为 GC 根。
        // 寄存器/调用栈现在归各 EkoTask 所有，遍历所有存活任务来标记。
        //
        // ── 本回调依赖的 GC 契约（规格书 §5.3 耦合 1）────────────
        //
        // 权威契约写在 core/IGC.hpp 的 IGC::markValue 声明处，**这里不复述**
        // —— 两份契约各写一遍，迟早有一份先过期，然后 VM 按着过期那份写、
        // 编译器按着没过期那份判，错误还很难归因。改契约请改 IGC.hpp。
        //
        // 本回调**只用**契约里最弱的那一条：
        //     markValue 把该标的登记下来；传递闭包由 GC 在 collect() 末尾
        //     统一收敛。何时收敛、怎么收敛，不是 VM 关心的事。
        //
        // 明确**不**依赖的：「每调一次 markValue 就立刻把整张图走完」。
        // 那是改造前的实现巧合，不是 GC 的普遍约定 —— 分代 GC 入队 young
        // 而不立刻收敛才是常规做法。要是哪天发现这里又必须复刻那条语义，
        // 说明耦合 1 退回去了。
        //
        // ⚠ 现状与契约**不一致**（与 VM.hpp 里那段注释是同一条，别只改一边）：
        //     core/HeapGC.hpp:324 的 markValue() 里 drainMark() 还在，
        //     注释自标「按解法 B 保留到语义说明里，**需要删**」——
        //     即**文档是解法 A、实现还是解法 B**。HeapGC.hpp 归 GC 那条线
        //     所有，本任务没动它。B 比契约**更强**（多排空一次，不会漏标），
        //     所以不违反契约。实测删掉它切到 A：93 例 92 例逐字节相同、
        //     1 例并发顺序抖动、0 例分歧（build/gcmark/compare.py）。
        //
        // 参数类型用 IGC&（接口）而非具体类别名，这是耦合 1 的最后一环：
        // 回调只依赖接口，换任何 GC 实现都不用动这个函数体。
        gc_->setRootTracer([this](IGC& g) {
            for (auto& kv : globals) g.markValue(kv.second);
            for (Value& v : constants) g.markValue(v);
            // 本线程正在跑的任务：寄存器堆 + 局部栈
            if (cur) markTaskValues(*cur, g);
            // 其余存活任务：调度器持有全部任务的指针
            if (sched) {
                for (eko::EkoTask* t : sched->liveTasks()) {
                    if (t != cur) markTaskValues(*t, g);
                }
            }
        });
    }

    // 标记一个任务的寄存器堆 + 调用栈中的对象引用
    //
    // GC 引用由调用方传入（而不是在函数体里用成员 gc）—— 与上面的 tracer
    // 保持同一个写法，回调体因此只依赖 IGC 接口，换实现不用动这里。
    //
    // 两条约束，缺一不可（§5.3，与 VM.hpp 里的那两条是同一条）：
    //   1. 只调 markValue，不调 drainMark/collect，也不读任何对象的 marked
    //      标记位 —— 标记位是 GC 的私有状态，VM 读它就等于又 coupling 了一次。
    //   2. **不许在这里分配 GC 内存。** 若这个循环里触发了一次 collect()，
    //      HeapGC::markAll() 开头的 mark_stack_.clear()（HeapGC.hpp:528）
    //      会把已经入队、尚未展开的标记**静默丢弃** ——
    //      漏标的对象会在 sweep 里被回收，表现为 use-after-free。
    //      当前实现不会触发：遍历的都是已有容器的元素，不走分配路径。
    //
    // 「markValue 只能在标记阶段内调用」这条不变式，在本文件里靠结构保证：
    //     全部 4 个 markValue 调用点 = tracer 回调内 2 处 + 本函数内 2 处，
    //     而本函数**只**被上面那个 tracer 回调调用，没有别的入口。
    // 实测：interpreter/vm 下 markValue 的调用点 grep 就是这 4 处，没有第 5 处。
    //
    // 注意：这两条约束在 VM.hpp 的同名回调里必须**一字不差**地成立。
    //      两个 VM 历史上已经分叉过一次（技术债 #2，见规格书 §9），
    //      改一边不改另一边会再分叉一次。
    void markTaskValues(eko::EkoTask& t, IGC& g) {
        for (Value& v : t.reg_window) g.markValue(v);
        for (Value& v : t.loc_stack)  g.markValue(v);
    }

    // ═══ M1-E 步骤 3：本文件唯一一处「把对象交给 GC」的入口 ═══
    //
    // 改之前这里散着 4 个直接调「注册原语」的调用点
    // （addConstant / setGlobal / OP_CLOSURE ×2），正确性靠两样东西：
    //   1) 2000 多行处那段「千万不要重复注册」的注释警告；
    //   2) 每个调用点自己记得判断「这个对象挂过链没有」。
    // 两者都是约定，不是保证 —— 规格书 §5.4 要的正是把后者变成结构保证。
    //
    // 现在：4 个调用点全部收敛到这一个函数，它做三件事
    //   a) 空指针挡掉；
    //   b) 判「已挂链」（注册原语是头插 ⇒ next != nullptr 等价于已挂链，
    //      与 ObjectFactory.hpp:73 同源）——**重复注册在这里被挡住**；
    //   c) 真正递交走 IGC::adoptObject，而不是注册原语本身。
    //
    // 为什么 (b) 值钱：重复注册的代价不是「多回收一次」，而是链表**成环**
    // （obj->next = objects_head_; objects_head_ = obj，同一个对象插两次
    // 就自环），sweep 遍历绕回来对同一块内存释放两次 → Windows 0xC0000374
    // 堆损坏，而且崩在几百行之后、看起来毫不相干的地方。
    // 以前 ArrayObject::create(cap, gc_.get()) 内部已经挂过一次链，VM 再挂一次
    // 就是这个坑（那正是 2000 多行那段注释在警告的）；现在 (b) 让它
    // **当场变成一次无害的空操作**。
    //
    // ⚠ 如实标注这不是**完全**密封：判据只看 next，看不到链表头，所以
    //   「该 GC 注册的第一个对象」重复递交仍然查得出来。
    //   要彻底堵死得改 core/HeapGC.hpp 的注册原语，让它自己看见链表头 ——
    //   那是 HeapGC.hpp 所有者的活，本轮权限只够动它一行。详见
    //   core/ObjectFactory.hpp:75-78 与 doc/m1e-wire-vm-to-igc.md §步骤3。
    void adoptOnce(Object* o) {
        if (!o) return;
        if (o->next != nullptr) return;   // 已挂链
        gc_->adoptObject(o);
    }

    ~VMOptimized() {
        if (bytecode) {
            delete[] bytecode;
        }
    }

    void load(const uint8_t* code, size_t size) override {
        if (bytecode) {
            delete[] bytecode;
        }
        bytecode_size = size;
        bytecode = new uint8_t[size];
        std::memcpy(bytecode, code, size);
        ip = bytecode;
    }

    void load(const std::vector<uint8_t>& code) override {
        load(code.data(), code.size());
    }

    void setEntryPoint(size_t offset) {
        if (bytecode) ip = bytecode + offset;
    }

    void addConstant(const Value& val) override {
        // 8.3 常量中的对象接入 GC 链（同 VM.hpp）。
        // 重复注册由 adoptOnce 挡掉 —— 以前这个调用点**没有**任何检查。
        if (val.isObject() && val.getObject()) {
            adoptOnce(static_cast<Object*>(val.getObject()));
        }
        constants.push_back(val);
    }

    void setFunctions(const std::vector<VMBase::FunctionEntry>& fns) override { function_table = fns; }
    void setMethodTable(const std::unordered_map<std::string, uint8_t>& t) override { method_table = t; }
    size_t addFunctions(const std::vector<VMBase::FunctionEntry>& fns) override {
        size_t offset = function_table.size();
        function_table.insert(function_table.end(), fns.begin(), fns.end());
        return offset;
    }

    void setGlobal(const std::string& name, const Value& val) override {
        if (val.isObject() && val.getObject()) {
            // 「仅注册尚未链入 GC 的对象」这条判据搬进 adoptOnce 了（原先只
            // 在这个调用点有，所以另外三个调用点没有 —— 见 adoptOnce 注释）。
            adoptOnce(static_cast<Object*>(val.getObject()));
        }
        globals[name] = val;
    }

    Value getGlobal(const std::string& name) override {
        auto it = globals.find(name);
        return it != globals.end() ? it->second : Value::fromNil();
    }

    std::vector<std::string> getGlobalNames() const override {
        std::vector<std::string> names;
        names.reserve(globals.size());
        for (const auto& kv : globals) names.push_back(kv.first);
        return names;
    }

    int run() override {
        // 初始化根任务（程序入口），随后解释主流程。
        // 协程共享本 VM 的字节码/常量/函数表/全局表，只隔离执行状态。
        cur = &root_task;
        cur->pc = bytecode;
        cur->is_running = true;
        cur->state = eko::TaskState::RUNNABLE;
        error_message.clear();
        return runTask(*cur);
    }

    // 真正跑一个任务的解释循环。
    //
    // 关键约定：本函数随时可能因为「协程挂起」而 return，返回后这个任务的
    // 所有权交给 Scheduler（状态 = BLOCKED）。被唤醒时 Scheduler 会带着
    // 完好的 cur->ip / 寄存器 / 栈再次调用本函数，从上次让出的位置续跑。
    // 这就是 Go 里「goroutine 栈可保存可恢复」的等价机制。
    int runTask(eko::EkoTask& task) {
        cur = &task;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
        try {
        // ════════════════════════════════════════════════════════════════
        // 🔴 仅用于「阳性对照」的测试注入点 —— 默认**不编译进来**。
        //   编译时定义 EKO_TEST_INJECT_DISPATCH_OP 才会生效；未定义时
        //   下面整段被预处理器删除，交付二进制的代码路径与行为逐字节不变，
        //   且不进入任何 .expected / 清单 / 门禁判据。
        //   生效后读环境变量 EKO_FORCE_DISPATCH_OP=<n>：每次 dispatch 前把
        //   op 强制改成 <n>（用来制造「必然错位到洞值」）。交付前是否保留由
        //   用户裁定；保留也只是默认关闭的测试开关。
        // ════════════════════════════════════════════════════════════════
#ifdef EKO_TEST_INJECT_DISPATCH_OP
        static int s_force_dispatch_op = -2;   // -2=未读, -1=关闭, >=0=强制值
        if (s_force_dispatch_op == -2) {
            const char* e = std::getenv("EKO_FORCE_DISPATCH_OP");
            s_force_dispatch_op = e ? static_cast<int>(std::strtol(e, nullptr, 0)) : -1;
        }
#define EKO_DISPATCH_INJECT(op) \
    do { if (s_force_dispatch_op >= 0) op = static_cast<uint8_t>(s_force_dispatch_op); } while(0)
#else
#define EKO_DISPATCH_INJECT(op) ((void)0)
#endif

#define DISPATCH() do { \
    uint8_t op = *ip++; \
    EKO_DISPATCH_INJECT(op); \
    goto *dispatch_table[op]; \
} while(0)

        // ── 9.3 稳健的分发表 + 兜底 ──────────────────────────────────────
        // 原实现：表长 = OP_COUNT(206)，只 set 99 个真 opcode，其余 107 个是
        //   NULL 洞。一旦 pc 错位落到洞值 ⇒ dispatch_table[洞]==NULL ⇒
        //   jmp *NULL ⇒ 0xC0000005 @ 0x0（根因链见台账 §18.3）。
        // 兜底（本改动）：
        //   1) 表长取 256（= uint8_t 值域），把 op ∈ [206,255] 的越界读也纳入；
        //   2) 先把整张表填 &&op_bad_opcode，再用 set 覆盖 99 个真 opcode ⇒
        //      洞值与越界值全部指向诊断标签，不再是 NULL；
        //   3) 诊断走本类既有 error_message 机制（hasError()/getErrorMessage()）。
        // 热路径 `goto *dispatch_table[op]` 不加任何检查 ⇒ 零额外成本；兜底只
        //   在一次性的填表阶段付出代价。
        // 下面两个开关**仅为把「洞填诊断」与「去 table_ready race」分别归因**
        //   （默认都是 1 = 正式行为）。EKO_DISPATCH_GUARD=0 退回旧行为
        //   （洞=NULL 且表长 206），用于修复前/后的同输入对照。
#ifndef EKO_DISPATCH_GUARD
#define EKO_DISPATCH_GUARD 1
#endif
#ifndef EKO_DISPATCH_ATOMIC_INIT
#define EKO_DISPATCH_ATOMIC_INIT 1
#endif
#if EKO_DISPATCH_GUARD
        static constexpr int DISPATCH_TABLE_SIZE = 256;   // = uint8_t 值域，覆盖越界
#else
        static constexpr int DISPATCH_TABLE_SIZE = static_cast<int>(Opcode::OP_COUNT);
#endif
        static void* dispatch_table[DISPATCH_TABLE_SIZE];

#if EKO_DISPATCH_ATOMIC_INIT
        // 原实现 `static bool table_ready` 是普通 bool：poller/worker 可能在填表
        // 完成前看到 true（部分写入）⇒ data race/UB。改成原子状态机：
        //   0=未初始化 1=正在填 2=就绪。只有一个线程填表，其余自旋等待；填完
        //   用 release 发布、读者用 acquire 观察 ⇒ 消掉 UB。
        static std::atomic<int> table_state{0};
        if (table_state.load(std::memory_order_acquire) != 2) {
            int expected = 0;
            if (table_state.compare_exchange_strong(expected, 1,
                                                    std::memory_order_acq_rel)) {
#else
        static bool table_ready = false;
        if (!table_ready) {
#endif
#if EKO_DISPATCH_GUARD
                // 先把整张表填成兜底标签，再逐个覆盖真 opcode（洞/OOB→诊断路径）。
                for (int i = 0; i < DISPATCH_TABLE_SIZE; ++i)
                    dispatch_table[i] = &&op_bad_opcode;
#endif
                auto set = [&](Opcode op, void* label) {
                    dispatch_table[static_cast<int>(op)] = label;
                };
            set(Opcode::OP_NOP,            &&op_nop);
            set(Opcode::OP_LOAD_CONST,     &&op_load_const);
            set(Opcode::OP_LOAD_GLOBAL,    &&op_load_global);
            set(Opcode::OP_STORE_GLOBAL,   &&op_store_global);
            set(Opcode::OP_LOAD_LOCAL,     &&op_load_local);
            set(Opcode::OP_STORE_LOCAL,    &&op_store_local);
            set(Opcode::OP_MOVE,           &&op_move);
            set(Opcode::OP_ADD_INT,        &&op_add_int);
            set(Opcode::OP_SUB_INT,        &&op_sub_int);
            set(Opcode::OP_MUL_INT,        &&op_mul_int);
            set(Opcode::OP_DIV_INT,        &&op_div_int);
            set(Opcode::OP_MOD_INT,        &&op_mod_int);
            set(Opcode::OP_NEG_INT,        &&op_neg_int);
            set(Opcode::OP_ADD_FLOAT,      &&op_add_float);
            set(Opcode::OP_SUB_FLOAT,      &&op_sub_float);
            set(Opcode::OP_MUL_FLOAT,      &&op_mul_float);
            set(Opcode::OP_DIV_FLOAT,      &&op_div_float);
            set(Opcode::OP_NEG_FLOAT,      &&op_neg_float);
            set(Opcode::OP_EQ,             &&op_eq);
            set(Opcode::OP_NE,             &&op_ne);
            set(Opcode::OP_LT,             &&op_lt);
            set(Opcode::OP_LE,             &&op_le);
            set(Opcode::OP_GT,             &&op_gt);
            set(Opcode::OP_GE,             &&op_ge);
            set(Opcode::OP_AND,            &&op_and);
            set(Opcode::OP_OR,             &&op_or);
            set(Opcode::OP_NOT,            &&op_not);
            set(Opcode::OP_JUMP,           &&op_jump);
            set(Opcode::OP_JUMP_IF_TRUE,   &&op_jump_if_true);
            set(Opcode::OP_JUMP_IF_FALSE,  &&op_jump_if_false);
            set(Opcode::OP_LOOP,           &&op_loop);
            set(Opcode::OP_CALL,           &&op_call);
            set(Opcode::OP_CALL_VALUE,      &&op_call_value);
            set(Opcode::OP_RETURN,         &&op_return);
            set(Opcode::OP_PUSH,           &&op_push);
            set(Opcode::OP_POP,            &&op_pop);
            set(Opcode::OP_NEW_OBJECT,     &&op_new_object);
            set(Opcode::OP_GET_FIELD,      &&op_get_field);
            set(Opcode::OP_SET_FIELD,      &&op_set_field);
            set(Opcode::OP_NEW_ARRAY,      &&op_new_array);
            set(Opcode::OP_GET_ELEM,       &&op_get_elem);
            set(Opcode::OP_SET_ELEM,       &&op_set_elem);
            set(Opcode::OP_LEN,            &&op_len);
            set(Opcode::OP_PRINT,          &&op_print);
            set(Opcode::OP_PRINT_ARG,      &&op_print_arg);
            set(Opcode::OP_INPUT,          &&op_input);
            set(Opcode::OP_HALT,           &&op_halt);
            set(Opcode::OP_CONCAT,         &&op_concat);
            set(Opcode::OP_INDEX,          &&op_index);
            set(Opcode::OP_HAS,            &&op_has);
            set(Opcode::OP_MAP_DELETE,     &&op_map_delete);
            set(Opcode::OP_MAKE_TYPE,      &&op_make_type);
            set(Opcode::OP_METHOD_CALL,    &&op_method_call);
            // Go 风格特性
            set(Opcode::OP_PANIC,          &&op_panic);
            set(Opcode::OP_RECOVER,        &&op_recover);
            set(Opcode::OP_DEFER_PUSH,     &&op_defer_push);
            set(Opcode::OP_DEFER_POP,      &&op_defer_pop);
            set(Opcode::OP_GO,             &&op_go);
            set(Opcode::OP_CHAN_MAKE,       &&op_chan_make);
            set(Opcode::OP_CHAN_SEND,       &&op_chan_send);
            set(Opcode::OP_CHAN_RECV,       &&op_chan_recv);
            set(Opcode::OP_CHAN_CLOSE,      &&op_chan_close);
            set(Opcode::OP_SELECT,          &&op_select);
            set(Opcode::OP_MULTI_RETURN,    &&op_multi_return);
            set(Opcode::OP_LOAD_MULTI_RETURN, &&op_load_multi_return);
            set(Opcode::OP_STRUCT_NEW,      &&op_struct_new);
            set(Opcode::OP_STRUCT_GET,      &&op_struct_get);
            set(Opcode::OP_STRUCT_SET,      &&op_struct_set);
            set(Opcode::OP_PTR_ADDR,        &&op_ptr_addr);
            set(Opcode::OP_PTR_DEREF,       &&op_ptr_deref);
            set(Opcode::OP_APPEND,          &&op_append);
            set(Opcode::OP_SLICE_MAKE,      &&op_slice_make);
            set(Opcode::OP_SLICE_EXPR,      &&op_slice_expr);
            set(Opcode::OP_STRING_TO_INT,   &&op_string_to_int);
            set(Opcode::OP_STRING_TO_FLOAT, &&op_string_to_float);
            set(Opcode::OP_INT_TO_STRING,   &&op_int_to_string);
            set(Opcode::OP_FLOAT_TO_STRING, &&op_float_to_string);
            set(Opcode::OP_INT_TO_FLOAT,    &&op_int_to_float);
            set(Opcode::OP_FLOAT_TO_INT,    &&op_float_to_int);
            set(Opcode::OP_RANGE_PREP,      &&op_range_prep);
            set(Opcode::OP_RANGE_NEXT,      &&op_range_next);
            set(Opcode::OP_RANGE_NEXT_KV,   &&op_range_next_kv);
            set(Opcode::OP_CLOSURE,         &&op_closure);
            set(Opcode::OP_LOAD_UPVALUE,    &&op_load_upvalue);
            set(Opcode::OP_STORE_UPVALUE,   &&op_store_upvalue);
            set(Opcode::OP_CALL_CLOSURE,    &&op_call_closure);
            // 运行时支撑：可挂起的阻塞 I/O 与协程控制
            set(Opcode::OP_SOCK_LISTEN,     &&op_sock_listen);
            set(Opcode::OP_SOCK_DIAL,       &&op_sock_dial);
            set(Opcode::OP_SOCK_ACCEPT,     &&op_sock_accept);
            set(Opcode::OP_SOCK_READ,       &&op_sock_read);
            set(Opcode::OP_SOCK_WRITE,      &&op_sock_write);
            set(Opcode::OP_SOCK_CLOSE,      &&op_sock_close);
            set(Opcode::OP_SOCK_PORT,       &&op_sock_port);
            set(Opcode::OP_TASK_SPAWN,      &&op_task_spawn);
            set(Opcode::OP_TASK_YIELD,      &&op_task_yield);
            set(Opcode::OP_TASK_COUNT,      &&op_task_count);
            set(Opcode::OP_TASK_JOIN,       &&op_task_join);
            // libm 数学内建（名字在常量池里，opcode 本身不认识具体函数）
            set(Opcode::OP_NATIVE1,        &&op_native1);
            set(Opcode::OP_NATIVE2,        &&op_native2);
#if EKO_DISPATCH_ATOMIC_INIT
            table_state.store(2, std::memory_order_release);
        } else {
            // 另一个线程正在填表；等它发布完成（填表只发生一次）。
            while (table_state.load(std::memory_order_acquire) != 2)
                std::this_thread::yield();
        }
#else
            table_ready = true;
#endif
        }

        DISPATCH();

    op_nop:
        DISPATCH();

    op_move: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        registers[dst] = registers[src];
        DISPATCH();
    }

    op_load_const: {
        uint8_t dst = readByte();
        uint8_t idx = readByte();
        registers[dst] = constants[idx];
        DISPATCH();
    }

    op_load_global: {
        uint8_t dst = readByte();
        uint8_t idx = readByte();
        if (constants[idx].isObject()) {
            StringObject* name = static_cast<StringObject*>(constants[idx].getObject());
            // 9.4 全局变量访问走内联缓存：单态时直接命中缓存值
            InlineCache& gcache = global_caches[idx];
            if (gcache.isHit(name->str().c_str())) {
                registers[dst] = gcache.cached_value;
            } else {
                Value v = globals.count(name->str()) ? globals.at(name->str()) : Value::fromNil();
                registers[dst] = v;
                gcache.update(name->str(), v);
            }
        }
        DISPATCH();
    }

    op_store_global: {
        uint8_t src = readByte();
        uint8_t idx = readByte();
        if (constants[idx].isObject()) {
            StringObject* name = static_cast<StringObject*>(constants[idx].getObject());
            globals[name->str()] = registers[src];
            // 9.4 写入后刷新该全局名的内联缓存
            global_caches[idx].update(name->str(), registers[src]);
        }
        DISPATCH();
    }

    op_add_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        // 任一操作数是字符串就走拼接。判据必须是「任一」，不能要求「两者
        // 都是 object」——
        //
        //   原来的写法：if (a.isObject() && b.isObject()) { ... }
        //   `"str" + 1` 的右边是 INT 不是 object，整条拼接路径都进不去，
        //   直接掉到下面那个 `a.getInt() + b.getInt()`，从 StringObject 的
        //   指针里当整数读 —— 实测 `print("a=1" + 1)` 打出 `1450808379729`
        //   这种地址样的大整数，而 `"str" + "str"` 一切正常。症状只出现在
        //   混合类型上，纯字符串路径能跑通，所以很难联想到判据写错了。
        //
        // 原来那个分支里还有第二个问题：非字符串的一侧被硬编码成字面量
        // `"?"`，于是 `"x" + [1,2]` 得到的是 `x?` 而不是 `x[1, 2]`。
        // 改用 valueToString 统一字符串化，顺带跟 print/string() 对上，
        // 也跟 native 侧 eko_add 的「任一为字符串就 eko_to_string 后相加」
        // 语义一致。
        if (isStringValue(registers[a]) || isStringValue(registers[b])) {
            std::string sa = valueToString(registers[a]);
            std::string sb = valueToString(registers[b]);
            StringObject* result = StringObject::create((sa + sb).c_str(), gc_.get());
            registers[dst] = Value::fromObject(result);
            DISPATCH();
        }
        if (registers[a].isFloat() || registers[b].isFloat()) {
            registers[dst] = Value::fromFloat(
                toFloat(registers[a]) + toFloat(registers[b]));
        } else {
            // 必须走 toInt() 而不是 getInt()。上面刚排除了 FLOAT，剩下这条
            // 路径上 a/b **仍然可能是 OBJECT / NIL / BOOL** —— Value 是 union，
            // 拿一个 Object* 的位模式去当 int64 读，读到的是堆地址本身：
            //     var q = [1, 2]
            //     print(0 + q)     曾输出 2694666244416（每次跑都不同）
            //     print([1] + 2)   同理
            // toInt() 对非数值显式给 0，与 native 侧 eko_add 的行为一致。
            // op_neg_int 本来就是这么写的，这里是补齐同一类漏网。
            registers[dst] = Value::fromInt(
                toInt(registers[a]) + toInt(registers[b]));
        }
        DISPATCH();
    }

    op_sub_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        if (registers[a].isFloat() || registers[b].isFloat()) {
            registers[dst] = Value::fromFloat(
                toFloat(registers[a]) - toFloat(registers[b]));
        } else {
            registers[dst] = Value::fromInt(        // toInt：同 op_add_int 的理由
                toInt(registers[a]) - toInt(registers[b]));
        }
        DISPATCH();
    }

    op_mul_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        if (registers[a].isFloat() || registers[b].isFloat()) {
            registers[dst] = Value::fromFloat(
                toFloat(registers[a]) * toFloat(registers[b]));
        } else {
            registers[dst] = Value::fromInt(        // toInt：同 op_add_int 的理由
                toInt(registers[a]) * toInt(registers[b]));
        }
        DISPATCH();
    }

    op_div_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        if (registers[a].isFloat() || registers[b].isFloat()) {
            double divisor = toFloat(registers[b]);
            registers[dst] = Value::fromFloat(
                divisor != 0.0 ? toFloat(registers[a]) / divisor : 0.0);
        } else {
            // toInt：同 op_add_int 的理由。这里除数尤其要小心 —— 拿 Object*
            // 的位模式当除数，除零保护 `divisor != 0` 会被一个随机非零堆地址
            // 骗过去，于是 `0 / [1]` 变成真正的整数除零（0xC0000094）而不是 0。
            int64_t divisor = toInt(registers[b]);
            registers[dst] = Value::fromInt(
                divisor != 0 ? toInt(registers[a]) / divisor : 0);
        }
        DISPATCH();
    }

    op_neg_int: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 类型分派：FLOAT 求负仍是 FLOAT。原为无条件 fromInt(-toInt(...))，
        // 那会把 -7.0 截成 INT -7（改用本指令发射一元负号后才暴露）。
        // 补上分派前还曾直接 -getInt()，对 FLOAT 会按整型读位模式。
        if (registers[src].isFloat()) {
            registers[dst] = Value::fromFloat(-toFloat(registers[src]));
        } else {
            registers[dst] = Value::fromInt(-toInt(registers[src]));
        }
        DISPATCH();
    }

    op_add_float: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        // 字符串重载与 op_add_int 保持一致（判据「任一为字符串」+ valueToString）。
        //
        // 注意：Compiler 目前**从不发射 OP_ADD_FLOAT** —— `+` 一律发
        // OP_ADD_INT，int/float 的区分在 op_add_int 里用 isFloat 分支就地
        // 提升。所以这段在当前版本是死代码。仍然按正确语义写，是因为它
        // 注册在 dispatch_table 上：一份语义不同的死代码留在分发表里，
        // 等哪天有人为了性能真的发射它时，会静默给出和 op_add_int 不同的
        // 结果，而这种分歧只在混类型的 `+` 上出现，测试很难覆盖到。
        if (isStringValue(registers[a]) || isStringValue(registers[b])) {
            std::string sa = valueToString(registers[a]);
            std::string sb = valueToString(registers[b]);
            StringObject* result = StringObject::create((sa + sb).c_str(), gc_.get());
            registers[dst] = Value::fromObject(result);
            DISPATCH();
        }
        registers[dst] = Value::fromFloat(
            toFloat(registers[a]) + toFloat(registers[b]));
        DISPATCH();
    }

    op_sub_float: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromFloat(
            toFloat(registers[a]) - toFloat(registers[b]));
        DISPATCH();
    }

    op_mul_float: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromFloat(
            toFloat(registers[a]) * toFloat(registers[b]));
        DISPATCH();
    }

    op_div_float: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        double divisor = toFloat(registers[b]);
        registers[dst] = Value::fromFloat(
            divisor != 0.0 ? toFloat(registers[a]) / divisor : 0.0);
        DISPATCH();
    }

    op_neg_float: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        registers[dst] = Value::fromFloat(-toFloat(registers[src]));
        DISPATCH();
    }

    op_eq: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        // 原为 registers[a] == registers[b]，Value::operator== 先比 type，
        // 使 153.0 == 153 恒 false。改为数值混比。
        registers[dst] = Value::fromBool(valuesEqual(registers[a], registers[b]));
        DISPATCH();
    }

    op_ne: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(!valuesEqual(registers[a], registers[b]));
        DISPATCH();
    }

    op_lt: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            toFloat(registers[a]) < toFloat(registers[b]));
        DISPATCH();
    }

    op_le: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            toFloat(registers[a]) <= toFloat(registers[b]));
        DISPATCH();
    }

    op_gt: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            toFloat(registers[a]) > toFloat(registers[b]));
        DISPATCH();
    }

    op_ge: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            toFloat(registers[a]) >= toFloat(registers[b]));
        DISPATCH();
    }

    op_and: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            registers[a].isTrue() && registers[b].isTrue());
        DISPATCH();
    }

    op_or: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            registers[a].isTrue() || registers[b].isTrue());
        DISPATCH();
    }

    op_not: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        registers[dst] = Value::fromBool(!registers[src].isTrue());
        DISPATCH();
    }

    op_jump: {
        uint16_t offset = readShort();
        ip = bytecode + offset;
        DISPATCH();
    }

    op_jump_if_true: {
        uint8_t reg = readByte();
        uint16_t offset = readShort();
        if (registers[reg].isTrue()) {
            ip = bytecode + offset;
        }
        DISPATCH();
    }

    op_jump_if_false: {
        uint8_t reg = readByte();
        uint16_t offset = readShort();
        if (!registers[reg].isTrue()) {
            ip = bytecode + offset;
        }
        DISPATCH();
    }

    op_loop: {
        uint16_t offset = readShort();
        ip -= offset;
        DISPATCH();
    }

    op_push: {
        uint8_t src = readByte();
        call_stack.push_back(registers[src]);
        DISPATCH();
    }

    op_pop: {
        if (!call_stack.empty()) call_stack.pop_back();
        DISPATCH();
    }

    op_load_local: {
        // 与参考 VM 保持一致的调用约定：局部变量按绝对槽位
        // call_stack[frame_pointer + slot] 读取（frame_pointer 为 OP_CALL 时固定）。
        //
        // 例外是被闭包捕获过的槽：那个值已经装箱进共享单元，读单元而不是读栈槽
        // —— 否则「装箱前后的值」会分裂成两份。见 loadLocal/storeLocal。
        uint8_t dst = readByte();
        uint8_t slot = readByte();
        registers[dst] = loadLocal(slot);
        DISPATCH();
    }

    op_store_local: {
        uint8_t src = readByte();
        uint8_t slot = readByte();
        storeLocal(slot, registers[src]);
        DISPATCH();
    }

    op_call: {
        uint8_t dst = readByte();
        uint8_t fnIdx = readByte();
        uint8_t argc = readByte();

        if (fnIdx >= function_table.size()) {
            std::cerr << "运行期错误: 要调用的函数不存在（函数索引 " << (int)fnIdx
                      << "，本程序共 " << function_table.size()
                      << " 个函数）。这属于编译器内部不一致，"
                         "请连同源码一起提交 issue。" << std::endl;
            running = false;
            return 0;
        }
        const VMBase::FunctionEntry& fn = function_table[fnIdx];

        // 9.2 调用点内联缓存：arity 命中时省去重复校验开销。
        if (call_cache.isHit(reinterpret_cast<FunctionObject*>(
                static_cast<uintptr_t>(fnIdx) + 1))) {
            if (call_cache.cached_arity != argc) {
                // 实参个数不对是最常见的用户错误，所以这条必须说清「差几个」。
                // 原来只说 expected/got 两个数字，且带 OP_CALL 前缀。
                std::cerr << "运行期错误: 传给函数的实参个数不对：需要 "
                          << (int)call_cache.cached_arity << " 个，实际给了 "
                          << (int)argc << " 个（"
                          << ((int)call_cache.cached_arity > (int)argc ? "少" : "多")
                          << (int)((int)call_cache.cached_arity > (int)argc
                                       ? call_cache.cached_arity - argc
                                       : argc - call_cache.cached_arity)
                          << " 个）。" << std::endl;
                running = false;
                return 0;
            }
        } else {
            call_cache.set(reinterpret_cast<FunctionObject*>(
                static_cast<uintptr_t>(fnIdx) + 1), argc);
        }

        {
            // 记录调用者窗口（必须在 enterFrame 切换之前）
            const size_t caller_reg_base = cur->reg_base;
            size_t depth = frames.size() + 1;   // 新帧所在深度
            // 开窗并清零本帧寄存器。旧实现要把 256 个寄存器全量拷进
            // frame.savedRegs，现在只需在寄存器堆上开一个新窗口：O(1)，
            // 且调用者的窗口天然不受影响，无需快照/恢复。
            cur->enterFrame(depth);

            CallFrame frame;
            frame.return_ip = ip;
            frame.frame_pointer = call_stack.size() - argc;
            frame.dst_reg = dst;
            frame.nlocals = fn.nlocals;
            frame.reg_base = depth * eko::EkoTask::WINDOW;
            frame.caller_reg_base = caller_reg_base;

            for (uint8_t i = argc; i < fn.nlocals; ++i) {
                call_stack.push_back(Value::fromNil());
            }

            frames.push_back(frame);
            if (frames.size() > MAX_FRAMES) {
                std::cerr << "Call stack overflow" << std::endl;
                running = false;
                return 0;
            }
        }

        ip = bytecode + fn.entry;
        DISPATCH();
    }

    op_call_value: {
        uint8_t dst = readByte();
        uint8_t funcReg = readByte();
        uint8_t argc = readByte();

        uint8_t fnIdx = 0;
        if (registers[funcReg].isInt()) {
            fnIdx = static_cast<uint8_t>(registers[funcReg].getInt());
        } else {
            // 错误信息里**不许出现 opcode 名**（OP_CALL_VALUE / op_xxx）。
            // 依据见 doc/error-message-quality.md 的「硬性禁止项」：用户是来写
            // eko 的，不是来读指令集的；`OP_CALL_VALUE: non-integer function
            // index` 这句话既没说是哪一行、也没说怎么改，等于没给信息。
            //
            // 实际会走到这里的典型写法是 `x.y(...)` 里 y 不是已注册的方法名 ——
            // 那条语句被编译成「先把 y 当字段读出来，再当函数值调用」，字段读不到
            // 得到 nil，于是这里拿到 nil。nil 是最常见的取值，所以文案按它写，
            // 但不硬编码：把真实取到的值一并打出来，用户能自己认出来。
            std::cerr << "运行期错误: 试图调用一个不是函数的值（这里是 "
                      << valueToString(registers[funcReg])
                      << "）。eko 里函数只能以 `func 名(...)` 直接调用，"
                         "或以 `接收者.方法(...)` 调用，变量本身不可调用。"
                         "若你写的是 `x.y(...)`，那是 y 不是任何类型上的方法名；"
                         "内建函数不带点，例如 append 的写法是 append(x, 1)。"
                      << std::endl;
            running = false;
            return 0;
        }

        if (fnIdx >= function_table.size()) {
            std::cerr << "运行期错误: 函数索引 " << (int)fnIdx
                      << " 超出范围（本程序共 " << function_table.size()
                      << " 个函数）。这属于编译器内部不一致，"
                         "请连同源码一起提交 issue。" << std::endl;
            running = false;
            return 0;
        }
        const VMBase::FunctionEntry& fn = function_table[fnIdx];

        {
            const size_t caller_reg_base = cur->reg_base;
            size_t depth = frames.size() + 1;
            cur->enterFrame(depth);

            CallFrame frame;
            frame.return_ip = ip;
            frame.frame_pointer = call_stack.size() - argc;
            frame.dst_reg = dst;
            frame.nlocals = fn.nlocals;
            frame.reg_base = depth * eko::EkoTask::WINDOW;
            frame.caller_reg_base = caller_reg_base;

            for (uint8_t i = argc; i < fn.nlocals; ++i) {
                call_stack.push_back(Value::fromNil());
            }

            frames.push_back(frame);
            if (frames.size() > MAX_FRAMES) {
                std::cerr << "Call stack overflow" << std::endl;
                running = false;
                return 0;
            }
        }

        ip = bytecode + fn.entry;
        DISPATCH();
    }

    op_return: {
        uint8_t src = readByte();
        Value ret = registers[src];

        // 本块要区分两种「OP_RETURN」，它们的取指上一模一样，只能靠状态区分：
        //
        //   A. 这是某个 **defer 调用自己**的返回 —— 判据是 defer_pending 非空。
        //      defer_pending 里压着当初被挂起的那次「真返回」，等 defer 链跑完
        //      再兑现。
        //   B. 这是**源码里真正的 return**。若本帧注册过 defer，先把这次返回
        //      挂起来（存进 defer_pending），把帧弹掉退回调用者窗口，再去跑 defer。
        //
        // 情形 B 是 defer 从「压了栈但从不执行」变成真能执行的关键：
        // op_defer_push 把函数索引压进 frames.back().deferred_fns，而此前
        // 全文件没有任何地方读它 —— 表现为 `defer cleanup()` 一行日志都不打。
        bool from_defer_call = !cur->defer_pending.empty();

        if (!from_defer_call && !frames.empty() && !frames.back().deferred_fns.empty()) {
            CallFrame f = frames.back();
            eko::PendingDeferReturn pd;
            pd.ret = ret;
            pd.return_ip = f.return_ip;
            pd.frame_pointer = f.frame_pointer;
            pd.dst_reg = f.dst_reg;
            pd.caller_reg_base = f.caller_reg_base;
            // 存的是**注册顺序**，后面从末尾取 → 执行顺序是 LIFO（与 Go 一致：
            // 后注册的先执行）。
            pd.remaining = std::move(frames.back().deferred_fns);
            frames.back().deferred_fns.clear();
            cur->defer_pending.push_back(std::move(pd));

            // 弹掉本帧并退回调用者窗口 —— 这一步与「正常返回」的收尾完全一致，
            // 所以之后补跑的 defer 是在调用者的上下文里跑的，与 Go 的
            // 「defer 在函数退出时执行」一致。
            frames.pop_back();
            if (f.frame_pointer <= call_stack.size()) {
                call_stack.resize(f.frame_pointer);
            } else {
                call_stack.clear();
            }
            cur->leaveFrameBase(f.caller_reg_base);
            from_defer_call = true;
        }

        if (from_defer_call) {
            eko::PendingDeferReturn& pd = cur->defer_pending.back();

            // 补跑该链里剩下的 defer（倒序 = LIFO）。
            while (!pd.remaining.empty()) {
                eko::EkoFrame::DeferredCall dc = std::move(pd.remaining.back());
                pd.remaining.pop_back();
                if (dc.fn_idx >= function_table.size()) {
                    std::cerr << "运行期错误: defer 要执行的函数不存在（函数索引 "
                              << (int)dc.fn_idx << "，本程序共 "
                              << function_table.size()
                              << " 个函数）。这属于编译器内部不一致，"
                                 "请连同源码一起提交 issue。" << std::endl;
                    continue;
                }
                const VMBase::FunctionEntry& fn = function_table[dc.fn_idx];
                size_t depth = frames.size() + 1;
                cur->enterFrame(depth);
                CallFrame dframe;
                // return_ip 留 nullptr：defer 自己的返回不该被当成「跳回调用者」，
                // 它下一次 OP_RETURN 会先命中 from_defer_call 分支。
                dframe.return_ip = nullptr;
                dframe.frame_pointer = call_stack.size();
                dframe.dst_reg = 0;
                dframe.nlocals = fn.nlocals;
                dframe.closure = nullptr;
                dframe.reg_base = depth * eko::EkoTask::WINDOW;
                dframe.caller_reg_base = pd.caller_reg_base;
                // 形参槽先填实参（已在 defer 语句处求值并保存），其余补 nil。
                // 实参个数可能被调用点写多，与 op_call 同样截到 nlocals —— 少了
                // 就在末尾补 nil，多了直接忽略，不能越界写 call_stack。
                const size_t na = dc.args.size();
                for (size_t i = 0; i < fn.nlocals; ++i) {
                    call_stack.push_back(i < na ? dc.args[i] : Value::fromNil());
                }
                frames.push_back(dframe);
                cur->defer_depth++;
                ip = bytecode + fn.entry;
                DISPATCH();
            }

            // 链跑完 → 兑现当初挂起的那次返回。
            eko::PendingDeferReturn done = std::move(pd);
            cur->defer_pending.pop_back();
            cur->defer_depth--;

            // 弹掉顶部那一帧并退回一层窗口。两种情形下顶部都恰好是需要弹的那一帧：
            //   情形 A：顶部是刚跑完的 defer 帧，其 frame_pointer / caller_reg_base
            //            正是建它时写进去的「退回去」信息，天然对称；
            //   情形 B：defer 帧已被弹过一次（见上），这里退的是那一层。
            if (!frames.empty()) {
                CallFrame f = frames.back();
                frames.pop_back();
                if (f.frame_pointer <= call_stack.size()) {
                    call_stack.resize(f.frame_pointer);
                } else {
                    call_stack.clear();
                }
                cur->leaveFrameBase(f.caller_reg_base);
            }

            // 原本就是主程序 / 协程根帧的末尾返回 → 本任务结束。
            if (done.return_ip == nullptr) {
                registers[0] = done.ret;
                running = false;
                return 0;
            }
            registers[done.dst_reg] = done.ret;
            ip = done.return_ip;
            DISPATCH();
        }

        if (frames.empty()) {
            registers[0] = ret;
            running = false;
            return 0;
        }

        CallFrame frame = frames.back();
        frames.pop_back();

        if (frame.frame_pointer <= call_stack.size()) {
            call_stack.resize(frame.frame_pointer);
        } else {
            call_stack.clear();
        }

        // 协程根帧出栈 => 本任务结束。
        //
        // 判据必须是 return_ip == nullptr，而不是「弹栈后 frames 为空」：
        // 主程序本身没有根帧，它最外层那个函数返回时弹栈同样会让 frames 变空，
        // 但那是一次完全正常的返回（后面还有主流程要继续执行）。
        // 只有 go 出来的协程，其 Scheduler::spawn 压入的根帧 return_ip 才为
        // nullptr；照常跳转会取指空指针，表现为 0xC0000005 崩溃。
        if (frame.return_ip == nullptr) {
            registers[0] = ret;
            running = false;
            return 0;
        }

        // 回到调用者的寄存器窗口。调用者的值一直好好地待在寄存器堆里没被动过，
        // 所以这一步只是 O(1) 的指针切换，而非旧版 256 个值的拷贝+恢复。
        //
        // 用调用者自己记录的基址，而不是「reg_base/WINDOW - 1」这种帧深算术：
        // 主程序没有根帧（首层调用拿窗口 1、回退到 0），而协程有根帧（自身占
        // 窗口 0、其内首层调用拿窗口 2），两种布局没法用同一个算式表达。
        cur->leaveFrameBase(frame.caller_reg_base);
        registers[frame.dst_reg] = ret;
        ip = frame.return_ip;
        DISPATCH();
    }

    op_print: {
        uint8_t src = readByte();
        {
            // 整行输出必须是原子的。
            //
            // printValue 是一连串 `std::cout << ...`，最后再单独
            // `<< std::endl`。多协程并发时，别的协程会插进这两个操作之间，
            // 产出 "99" 这种两个数字挤在一行、被挤走的换行变成空行的输出。
            // （这不是丢数据，但足以让「输出行数」这种断言随机失败。）
            // print 不是热路径，直接用一把互斥锁把「值 + 换行」整体包住。
            std::lock_guard<std::mutex> lk(printMutex());
            printValue(registers[src]);
            std::cout << std::endl;
        }
        DISPATCH();
    }

    // print 的非末位实参：值 + 一个空格，不换行。
    //
    // 与 op_print 一样在锁内输出，保证「值 + 空格」这一段不会与别的协程交错；
    // 整条 print(a, b, c) 的原子性由编译器保证——它只在这条语句不使用
    // 协程让出点（print 不涉及任何挂起），故实际不会出现跨实参交错。
    op_print_arg: {
        uint8_t src = readByte();
        {
            std::lock_guard<std::mutex> lk(printMutex());
            printValue(registers[src]);
            std::cout << ' ';
        }
        DISPATCH();
    }

    op_mod_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        // 原为 registers[b].getInt()，对 FLOAT 操作数会按位模式重读 union：
        // `var c = 152; c = c - 0; c % 10` 得 8 而非 2。改走 toInt 按 type 分派。
        int64_t divisor = toInt(registers[b]);
        registers[dst] = Value::fromInt(
            divisor != 0 ? toInt(registers[a]) % divisor : 0);
        DISPATCH();
    }

    op_new_object: {
        uint8_t dst = readByte();
        MapObject* obj = MapObject::create(16, gc_.get());
        // 9.1 新建对象即接入字段内联缓存：该对象后续的 GET_FIELD/SET_FIELD
        //     会走同一份单态缓存，重复字段名访问直接命中缓存偏移。
        (void)field_cache.shapeOf(obj);
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_get_field: {
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        uint8_t nameIdx = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                StringObject* key = static_cast<StringObject*>(
                    constants[nameIdx].getObject());
                Value* found = field_cache.getProperty(obj, key->c_str());
                registers[dst] = found ? *found : Value::fromNil();
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_set_field: {
        uint8_t objReg = readByte();
        uint8_t nameIdx = readByte();
        uint8_t valReg = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                StringObject* key = static_cast<StringObject*>(
                    constants[nameIdx].getObject());
                // 9.1 字段写入走内联缓存
                field_cache.setProperty(obj, key->c_str(), registers[valReg]);
            }
        }
        DISPATCH();
    }

    op_new_array: {
        uint8_t dst = readByte();
        uint8_t capReg = readByte();
        int64_t cap = toInt(registers[capReg]);
        if (cap < 0) cap = 0;
        ArrayObject* obj = ArrayObject::create(
            static_cast<uint32_t>(cap), gc_.get());
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_get_elem: {
        uint8_t dst = readByte();
        uint8_t arrReg = readByte();
        uint8_t idxReg = readByte();
        Value val = registers[arrReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::ARRAY) {
                // 下标必须是数字。`toInt` 对非数字一律给 0，于是 `ia["x"]`
                // 会静默读**第 0 个元素** —— 一个拼错的键读出了别人的数据，
                // 而且完全无声。越界/负数返回 nil 是本语言的老规矩，
                // 类型不对也该走同一条路：返回 nil。
                //
                // （float 下标是允许的，会被截断：`ia[1.9]` 取 ia[1]。）
                const Value& iv = registers[idxReg];
                if (!isNumeric(iv)) {
                    registers[dst] = Value::fromNil();
                    DISPATCH();
                }
                int64_t idx = toInt(iv);
                registers[dst] = static_cast<ArrayObject*>(obj)->get(
                    static_cast<uint32_t>(idx));
                DISPATCH();
            }
            if (obj->type == ObjectType::STRING) {
                // 字符串下标：以前这里直接掉到末尾的 nil，于是 `s[0]` 恒为
                // nil —— 字符串虽然是语言里最基础的类型，却完全没法按下标取字。
                //
                // 语义：下标是**字节**下标（与 len(s) 返回的字节数一致），
                // 但取到的是从该字节起的**完整 UTF-8 码点**；落在后续字节
                // （0b10xxxxxx）上则返回 nil。纯 ASCII 下就是逐字符，等同于
                // 直觉上的「取第 i 个字符」；对中文/emoji 既保证不吐出非法
                // UTF-8，又不会把一个字符劈成两半。
                StringObject* str = static_cast<StringObject*>(obj);
                // 同上：非数字下标返回 nil，不当 0 处理
                const Value& iv = registers[idxReg];
                if (!isNumeric(iv)) {
                    registers[dst] = Value::fromNil();
                    DISPATCH();
                }
                int64_t idx = toInt(iv);
                int64_t n = 0;
                if (idx >= 0 && idx < static_cast<int64_t>(str->length)) {
                    n = StringObject::seqLenAt(str->chars, str->length,
                                               static_cast<uint32_t>(idx));
                }
                if (n > 0) {
                    registers[dst] = Value::fromObject(
                        StringObject::create(str->chars + idx, static_cast<uint32_t>(n), gc_.get()));
                } else {
                    registers[dst] = Value::fromNil();
                }
                DISPATCH();
            }
            if (obj->type == ObjectType::MAP) {
                // **map 走「计算出来的 key」** —— 补 2026-09-29 修的坑。
                //
                // 此前 Compiler::parseIndexPostfix 只把**字符串字面量**当 map 的 key
                // （走 OP_GET_FIELD + 常量下标），其余一律落到 OP_GET_ELEM 这条
                // 数组路径。而 op_get_elem 当时只认 ARRAY / STRING，MAP 落到末尾
                // 一律 nil —— 于是：
                //     m["a"]      ✅ 1
                //     m[k]        ❌ nil     ← k 是变量
                //     m[k + ""]   ❌ nil
                //     m[keys[i]]  ❌ nil
                // 全部返回 nil，而且**不报错**。
                // （有意思的是 has(m, k) 当时是对的 —— 它走的是另一条 opcode。）
                //
                // 现在按对象实际类型分派：MAP 就把索引值转成字符串去查表。
                // 编译器不做类型分析，所以在 VM 这边分派是唯一稳妥的位置。
                //
                // **必须用 find（只查不建），不能用 getSlot**：getSlot 找不到
                // 时会建槽并插入一个 nil，于是「读」这个操作把 map 改了 ——
                //     m := {"a":1}; k := "zzz"
                //     m[k]            -> nil
                //     len(m)           -> 2   （凭空多一条）
                //     has(m, "zzz")    -> true（存在性被读操作改了）
                // native 后端不受影响，两边行为必须一致。
                MapObject* m = static_cast<MapObject*>(obj);
                std::string key = valueToString(registers[idxReg]);
                const Value* slot = m->find(key.c_str());
                registers[dst] = slot ? *slot : Value::fromNil();
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_set_elem: {
        uint8_t arrReg = readByte();
        uint8_t idxReg = readByte();
        uint8_t valReg = readByte();
        Value val = registers[arrReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::ARRAY) {
                int64_t idx = toInt(registers[idxReg]);
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                if (idx >= 0) {
                    uint32_t u = static_cast<uint32_t>(idx);
                    if (!arr->set(u, registers[valReg])) {
                        // 下标超出已分配槽位（ArrayObject 预留的 length*2+4
                        // 余量不够）。换一个新对象并写回 arrReg，编译器随后会
                        // 用 storeToName 存回变量。走到这里说明下标远超数组
                        // 规模，别名看不到这次写入 —— 见 ArrayObject::length
                        // 处关于「为什么不能每次都换对象」的说明。
                        ArrayObject* grown = ArrayObject::create(u + 1, gc_.get());
                        for (uint32_t i = 0; i < arr->length; ++i) {
                            grown->set(i, arr->get(i));
                        }
                        grown->set(u, registers[valReg]);
                        registers[arrReg] = Value::fromObject(static_cast<void*>(grown));
                    }
                }
                // idx < 0：负下标无处安放，保持原样不动（不做无提示的转换）
            }
            if (obj->type == ObjectType::MAP) {
                // **map 走「计算出来的 key」** —— 与 op_get_elem 的 MAP 分支配对。
                //
                // 原来的注释写着「映射的键写入走 OP_SET_FIELD（字符串键），
                // 本指令只管数组 + 整数下标」。这个前提对**字符串字面量**成立，
                // 对**变量 key** 不成立：
                //     m["a"] = 1   ✅ 走 OP_SET_FIELD
                //     m[k]   = 1   ❌ 走 OP_SET_ELEM，而这里没有 MAP 分支 => 静默丢弃
                //
                // getSlot 是非 const 版本，key 不存在时会**建槽并插入**，
                // 正是写入该有的行为（对照 const 版只查不建）。
                MapObject* m = static_cast<MapObject*>(obj);
                std::string key = valueToString(registers[idxReg]);
                *m->getSlot(key.c_str()) = registers[valReg];
            }
        }
        DISPATCH();
    }

    op_len: {
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::ARRAY) {
                // length 才是逻辑长度；capacity 现在含预分配余量，返回它会让
                // len() 在 append / 下标写入之后莫名变大
                registers[dst] = Value::fromInt(
                    static_cast<int64_t>(
                        static_cast<ArrayObject*>(obj)->length));
            } else if (obj->type == ObjectType::STRING) {
                registers[dst] = Value::fromInt(
                    static_cast<int64_t>(
                        static_cast<StringObject*>(obj)->length));
            } else if (obj->type == ObjectType::MAP) {
                // 映射：以前没有这一支，len(m) 一律掉进 else 返回 0。
                // 用 visibleCount 而不是 entry_count —— class 实例的 `__type`
                // 是内建键，不该被算成「用户放进去的第 N 个东西」。
                registers[dst] = Value::fromInt(
                    static_cast<int64_t>(
                        static_cast<MapObject*>(obj)->visibleCount()));
            } else {
                registers[dst] = Value::fromInt(0);
            }
        } else {
            registers[dst] = Value::fromInt(0);
        }
        DISPATCH();
    }

    op_input: {
        uint8_t dst = readByte();
        {
            std::string line;
            std::getline(std::cin, line);
            StringObject* obj = StringObject::create(line.c_str(), gc_.get());
            registers[dst] = Value::fromObject(static_cast<void*>(obj));
        }
        DISPATCH();
    }

    op_concat: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        {
            std::string sa = valueToString(registers[a]);
            std::string sb = valueToString(registers[b]);
            StringObject* obj = StringObject::create((sa + sb).c_str(), gc_.get());
            registers[dst] = Value::fromObject(static_cast<void*>(obj));
        }
        DISPATCH();
    }

    op_index: {
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        uint8_t idxReg = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::ARRAY) {
                int64_t idx = toInt(registers[idxReg]);
                registers[dst] = static_cast<ArrayObject*>(obj)->get(
                    static_cast<uint32_t>(idx));
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_has: {
        // OP_HAS dst objReg keyReg —— 三个操作数，**无条件全读**。
        //
        // 此前的实现有两个致命问题：
        //   1) 第三个操作数被当成**常量池下标**（constants[keyIdx]），
        //      而 Compiler 根本没发这个字节 => 读到垃圾下标 =>
        //      constants[越界].getObject() 拿回垃圾 => key->c_str() 访问冲突 0xC0000005。
        //   2) 非 map 路径靠 `readByte(); // consume unused keyIdx` 吃掉第三个字节，
        //      但字节根本不存在 => **吞掉下一条指令的首字节**，指令流从此错位。
        //
        // 正确语义以 VM.hpp:963 的影子实现为准：key 是**寄存器**，
        // 用 valueToString 取出。关键是无条件读满 3 个字节，
        // 任何分支都不会让 ip 落到错误位置。
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        uint8_t keyReg = readByte();
        Value val = registers[objReg];
        bool found = false;
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                std::string key = valueToString(registers[keyReg]);
                found = static_cast<MapObject*>(obj)->has(key.c_str());
            }
        }
        registers[dst] = Value::fromBool(found);
        DISPATCH();
    }

    op_map_delete: {
        // OP_MAP_DELETE dst mapReg keyReg —— 三个操作数，无条件全读
        // （理由同 op_has：少读一个字节就会让 ip 落到下一条指令中间）。
        // dst 拿到 bool：这次到底有没有删掉东西。
        //
        // 为什么要返回值：`delete(m, k)` 静默成功的话，写错了 key 也没人知道。
        // 返回 bool 让「删掉了 / 本来就没有」两件事在源码里可判定。
        // 语言层面暂不把它暴露成第二个返回值（`n, ok := delete(m,k)`），
        // 因为那需要多返回值 + 新语法；调用方目前拿不到，先只让指令自洽。
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        uint8_t keyReg = readByte();
        Value val = registers[objReg];
        bool removed = false;
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                std::string key = valueToString(registers[keyReg]);
                removed = static_cast<MapObject*>(obj)->remove(key.c_str());
            }
        }
        registers[dst] = Value::fromBool(removed);
        DISPATCH();
    }

    op_make_type: {
        // OP_MAKE_TYPE dst typeNameIdx
        // 造一个 class 实例：空 map + 保留键 `__type`。
        //
        // 实例就是 map，不存在「对象头 + 字段表」那套东西 —— 所以
        // `class Idle {}` 和 `x := {"a": 1}` 在运行期**没有任何区别**，
        // 唯一区别就是这一个保留键。方法分派全靠它（见 dispatchTypeTag）。
        uint8_t dst = readByte();
        uint8_t nameIdx = readByte();
        MapObject* obj = MapObject::create(4, gc_.get());
        const Value& nv = constants[nameIdx];
        obj->set("__type", nv);
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_method_call: {
        // OP_METHOD_CALL dst recvReg nameIdx argc
        // 运行期动态分派。栈上编译器已 PUSH 了：接收者、然后 argc 个实参，
        // 所以帧的 locals[0] 是接收者、locals[1..argc] 是实参。
        //
        // 为什么必须运行期分派：调用点 `inst.Go(ev)` 只知道 `inst` 是个
        // 表达式，编译器无从判断它是哪个类的实例。类名在数据里，所以查表
        // 只能等到运行期。这正是「多态」的最小实现形态。
        uint8_t dst = readByte();
        uint8_t recvReg = readByte();
        uint8_t nameIdx = readByte();
        uint8_t argc = readByte();

        const Value recv = registers[recvReg];
        std::string tag = dispatchTypeTag(recv);
        std::string methodName;
        {
            const Value& nv = constants[nameIdx];
            if (nv.isObject()) {
                Object* so = static_cast<Object*>(nv.getObject());
                if (so && so->type == ObjectType::STRING) {
                    methodName = static_cast<StringObject*>(so)->c_str();
                }
            }
        }
        // 找不到就**明确报错**，绝不静默返回 nil —— 静默会让「方法名拼错」
        // 退化成「调用返回 nil」，正是我要在文档里指出的那类痛点。
        auto mit = method_table.find(tag + "::" + methodName);
        if (mit == method_table.end()) {
            // 兜底：`x.m(...)` 也可能是「模块命名空间」——`import "math"` 之后
            // `math` 是个普通 map，`math.add` 存的是**函数下标**（int），不是
            // 函数值（语言里没有一等函数）。这条约定比方法老得多，不能因为
            // 加了方法就把它打死。命中就走普通调用：函数下标取自字段，
            // **接收者不当参数**（模块函数不知道有个 math 接收者）。
            if (recv.isObject()) {
                Object* robj = static_cast<Object*>(recv.getObject());
                if (robj && robj->type == ObjectType::MAP) {
                    const Value* slot =
                        static_cast<const MapObject*>(robj)->find(methodName.c_str());
                    if (slot && slot->isInt()) {
                        uint8_t modIdx = static_cast<uint8_t>(slot->getInt());
                        if (modIdx < function_table.size()) {
                            // 摘掉编译器多 PUSH 的那个接收者。注意它在**栈底**
                            // 那一侧（实参之上、之下）—— 栈是后进先出，pop_back()
                            // 摘掉的是最后一个实参，不是接收者。
                            call_stack.erase(call_stack.begin() +
                                             (call_stack.size() - argc - 1));
                            ip = enterFunction(modIdx, argc, dst);
                            if (!running) return 0;
                            DISPATCH();
                        }
                    }
                }
            }
            std::cerr << "no method '" << methodName << "' on type '"
                      << tag << "'" << std::endl;
            running = false;
            return 0;
        }
        uint8_t fnIdx = mit->second;
        if (fnIdx >= function_table.size()) {
            std::cerr << "运行期错误: 方法 " << methodName << "（类型 " << tag
                      << "）被登记到了函数索引 " << (int)fnIdx
                      << "，但本程序只有 " << function_table.size()
                      << " 个函数。这属于编译器内部不一致，"
                         "请连同源码一起提交 issue。" << std::endl;
            running = false;
            return 0;
        }
        const VMBase::FunctionEntry& fn = function_table[fnIdx];
        if (fn.arity != argc + 1) {
            // 参数个数按「不含接收者」报。原来报的是含接收者的 arity，用户要自己
            // 减 1 才知道该写几个 —— 而他写代码时数的实参本来就不含接收者。
            std::cerr << "运行期错误: " << tag << " 的方法 " << methodName
                      << " 需要 " << (int)(fn.arity - 1)
                      << " 个参数，实际给了 " << (int)argc << " 个。"
                      << std::endl;
            running = false;
            return 0;
        }

        ip = enterFunction(fnIdx, argc + 1, dst);
        if (!running) return 0;
        DISPATCH();
    }

    // === Go 风格特性实现 ===
    op_panic: {
        uint8_t src = readByte();
        Value val = registers[src];
        std::string msg = "panic: " + valueToString(val);
        error_message = msg;
        // ⚠ panic **不执行** defer，这与 Go 不同（Go 的 panic 会沿调用栈展开
        // 并逐层跑 defer）。原实现在这里遍历一个 defer 栈，但循环体是空的
        // （注释写着「简化实现：记录 defer 函数名，实际应调用」），所以那次遍历
        // 唯一的效果就是把栈清空 —— 给人「已经处理过了」的错觉。
        //
        // 补齐它需要真正的栈展开：panic 发生在第 k 层时，要把 k..1 层的 defer
        // 全部按 LIFO 跑完，而不是像正常返回那样只跑第 k 层的。也就是每个
        // CallFrame 都要有「正在展开」的标记，op_return 要能区分「正常返回」
        // 和「被 panic 展开」。这是独立的一笔工作量，不在 defer 这次修复里，
        // 故此处留空并写明差距，而不是放一个假循环。
        running = false;
        return 1;
    }

    op_recover: {
        uint8_t dst = readByte();
        if (!panic_value.isNil()) {
            registers[dst] = panic_value;
            panic_value = Value::fromNil();
        } else {
            registers[dst] = Value::fromNil();
        }
        DISPATCH();
    }

    op_defer_push: {
        uint8_t fnIdx = readByte();
        uint8_t argc = readByte();
        if (frames.empty()) {
            // frames 为空 = 不在任何函数体内，即顶层 defer。
            //
            // 原实现在这里把函数索引塞进一个 VM 级 defer_stack，而那个栈除了
            // 被 op_panic 的空循环清空之外没人读 —— 顶层 defer 等于静默丢弃。
            // 现在 Compiler::parseDefer 已在编译期拒绝（与 Go 一致：defer 必须
            // 在函数内），正常不会走到这里；保留这个兜底是因为字节码缓存可能
            // 来自别的实现，跑到这里应当响亮地失败而不是悄悄不执行。
            //
            // 实参仍要从栈上取走，否则会留在 call_stack 里被后面的帧踩到。
            for (uint8_t i = 0; i < argc && !call_stack.empty(); ++i) {
                call_stack.pop_back();
            }
            std::cerr << "运行期错误: defer 只能出现在函数体内（顶层 defer 没有"
                         "函数可依附，已丢弃）" << std::endl;
            error_message = "defer 只能出现在函数体内";
            running = false;
            return 1;
        }
        // 实参由编译器在 defer 语句处压栈，这里取走存进记录。
        // **从末尾往前取**：编译器按源码顺序压栈，栈顶是最后一个实参。
        eko::EkoFrame::DeferredCall dc;
        dc.fn_idx = fnIdx;
        for (uint8_t i = 0; i < argc; ++i) {
            dc.args.push_back(call_stack.empty() ? Value::fromNil()
                                                 : call_stack.back());
            if (!call_stack.empty()) call_stack.pop_back();
        }
        std::reverse(dc.args.begin(), dc.args.end());
        frames.back().deferred_fns.push_back(std::move(dc));
        DISPATCH();
    }

    op_defer_pop: {
        // 在 OP_RETURN 中处理，此处为占位
        DISPATCH();
    }

    op_go: {
        // 旧实现：深拷贝整份字节码 + 常量池 + 函数表 + 全局表，开一个
        // std::thread，在那个线程上新建一个 VMOptimized 实例跑。
        // 三个问题：
        //   1) 每个协程复制整套程序镜像，内存与时间都是 O(程序大小)；
        //   2) 全局表是复制的 —— 协程里的写回不到主协程，语义完全错；
        //   3) 真正的 OS 线程（默认 8MB 栈），几千个协程就崩。
        //
        // 现在：只创建一份 EkoTask（几 KB 的执行状态），共享程序镜像与全局表，
        // 扔进 Scheduler 队列，由工作线程池里的任一线程用同一个解释循环执行。
        uint8_t fnIdx = readByte();
        uint8_t argc = readByte();
        if (fnIdx >= function_table.size()) {
            std::cerr << "运行期错误: go 要启动的函数不存在（函数索引 "
                      << (int)fnIdx << "，本程序共 " << function_table.size()
                      << " 个函数）。这属于编译器内部不一致，"
                         "请连同源码一起提交 issue。" << std::endl;
            DISPATCH();
        }
        if (!sched) {
            std::cerr << "运行期错误: 协程调度器没有启用，go 语句无法启动新协程。"
                         "请确认启动时打开了调度器（--scheduler）。" << std::endl;
            running = false;
            return 0;
        }

        // 实参已由编译器压入 call_stack（OP_PUSH），这里取出来传给新协程。
        //
        // 顺序要反过来取：编译器按**源码顺序**压栈（arg1 先压、argN 后压），
        // 所以栈顶是最后一个实参。直接 back()/pop_back() 依次取出来的顺序是
        // [argN, ..., arg1] —— 实参整个倒过来了。
        //
        // 实测：`func two(a, b) { print("a="+a); print("b="+b) }`，
        //   two("A","B")     → a=A  b=B   （正常调用走 op_call，取栈时处理了顺序）
        //   go two("C","D")   → a=D  b=C   （反了）
        // 单参数看不出来（自己就是自己），所以这个 bug 在 `go` 上特别难发现。
        std::vector<Value> goArgs;
        for (uint8_t i = 0; i < argc; ++i) {
            goArgs.push_back(call_stack.empty() ? Value::fromNil() : call_stack.back());
            if (!call_stack.empty()) call_stack.pop_back();
        }
        std::reverse(goArgs.begin(), goArgs.end());

        auto task = sched->spawn("goroutine", fnIdx, std::move(goArgs), 0);
        sched->track(task);
        DISPATCH();
    }

    op_chan_make: {
        uint8_t dst = readByte();
        uint8_t sizeReg = readByte();
        int64_t size = toInt(registers[sizeReg]);
        if (size < 0) size = 0;
        ChannelObject* chan = ChannelObject::create(static_cast<size_t>(size));
        registers[dst] = Value::fromObject(chan);
        DISPATCH();
    }

    op_chan_send: {
        uint8_t chanReg = readByte();
        uint8_t valReg = readByte();
        Value chanVal = registers[chanReg];
        if (!chanVal.isObject()) { DISPATCH(); }
        Object* obj = static_cast<Object*>(chanVal.getObject());
        if (!obj || obj->type != ObjectType::CHANNEL) { DISPATCH(); }
        ChannelObject* chan = static_cast<ChannelObject*>(obj);

        // 缓冲区有空间就发
        if (chan->send(registers[valReg])) {
            // 唤醒挂在这个 channel 上的接收方（如果有）
            if (sched) wakeChannelWaiter(chan, true);
            DISPATCH();
        }

        if (chan->isClosed()) { DISPATCH(); }

        if (!sched) {
            chan->send(registers[valReg]);
            DISPATCH();
        }

        // channel 满了 -> 挂起等可写。等价于 Go 的阻塞发送。
        cur->wait_chan = chan;
        cur->wait_chan_recv = false;
        cur->park();
        cur->pc -= 3;   // 恢复后重试本指令
        return 0;
    }

    op_chan_recv: {
        uint8_t dst = readByte();
        uint8_t chanReg = readByte();
        Value chanVal = registers[chanReg];
        if (!chanVal.isObject()) {
            registers[dst] = Value::fromNil();
            DISPATCH();
        }
        Object* obj = static_cast<Object*>(chanVal.getObject());
        if (!obj || obj->type != ObjectType::CHANNEL) {
            registers[dst] = Value::fromNil();
            DISPATCH();
        }
        ChannelObject* chan = static_cast<ChannelObject*>(obj);

        // 旧实现是自旋：最多 yield() 一百万次等 channel 出现数据。
        // 那是纯烧 CPU，一个接收方能把一个核心占满，而且慢得离谱。
        // 改成「快速路径 + 挂起」：有数据直接拿，没数据把协程挂起，
        // 由 send 的一方唤醒 —— 零 CPU 占用，且语义和 Go 的 <-ch 一致。
        Value val;
        if (chan->recv(val)) {
            registers[dst] = val;
            DISPATCH();
        }
        if (chan->isClosed()) {
            registers[dst] = Value::fromNil();
            DISPATCH();
        }

        if (!sched) {
            // 无调度器时退化为阻塞接收（占用当前线程）
            if (chan->blockingRecv(val)) {
                registers[dst] = val;
            } else {
                registers[dst] = Value::fromNil();
            }
            DISPATCH();
        }

        // 挂起：记下等的是哪个 channel 的接收，恢复后从这里继续
        cur->wait_chan = chan;
        cur->wait_chan_recv = true;
        cur->park();
        return 0;   // 必须退出解释循环并交还 OS 线程
    }

    op_chan_close: {
        uint8_t chanReg = readByte();
        Value chanVal = registers[chanReg];
        if (chanVal.isObject()) {
            Object* obj = static_cast<Object*>(chanVal.getObject());
            if (obj->type == ObjectType::CHANNEL) {
                static_cast<ChannelObject*>(obj)->close();
            }
        }
        DISPATCH();
    }

    op_select: {
        // 未实现：select 语句 2026-09-29 起被明确标注为「不支持」。
        //
        // Compiler 不会发射这个操作码（遇到 `select` 关键字直接报编译错误），
        // 所以这段代码**不可达**，保留只是因为 OP_SELECT 在 Opcode.hpp 里占着号。
        //
        // 原本这里是裸的 `DISPATCH()`，静默跳过、不读任何操作数。
        //
        // 注意：这里的「未实现」指**语言的 select 语句**（多路等待 channel），
        // 与 I/O 层的 select/poll 无关 —— 后者是 socket 就绪事件通知，两码事。
        //
        // 若将来要实现，前置条件：ast.hpp 补 channel 收发节点（现在连 SelectStmt
        // 都没有），且 native 后端同步补 —— 它目前完全不认识 chan。
        std::cerr << "运行期错误: 字节码里出现了 select 指令，但 select 语句尚未实现。"
                     "这属于编译器内部不一致，请连同源码一起提交 issue。"
                     "（当前 select 只在 I/O 层用于 socket 就绪通知，不是语言语句）"
                  << std::endl;
        running = false;
        return 1;
    }

    op_multi_return: {
        uint8_t dst = readByte();
        uint8_t count = readByte();
        // 将栈上最近 count 个值打包为数组
        std::vector<Value> vals;
        for (int i = count - 1; i >= 0; --i) {
            if (!call_stack.empty()) {
                vals.insert(vals.begin(), call_stack.back());
                call_stack.pop_back();
            } else {
                vals.insert(vals.begin(), Value::fromNil());
            }
        }
        // M1-E 步骤 3：**删掉**原来那段「千万不要重复注册」的警告，
        // 因为它警告的东西已经不由人保证了。
        //
        // 原文警告的是：ArrayObject::create(cap, gc) 内部已经
        //   1) 用 GC 的分配器分配（走字节账）
        //   2) 末尾把对象挂进 objects_head 链表
        // 所以这里再挂一次是**重复注册**，而注册原语是头插
        // （obj->next = objects_head; objects_head = obj;）——同一个对象插
        // 两次，链表成环，sweep 遍历绕回来对同一块内存释放两次，
        // Windows 0xC0000374 堆损坏，且崩在几百行之后、与本行无关的地方。
        //
        // **新机制怎么保证**（规格书 §5.4 要的是这个，不是「继续靠人记」）：
        //   本文件里已经**没有**任何一处能直接调注册原语了 ——
        //   规格书 §5.6 那条「VMOptimized.hpp 里注册原语出现 0 次」现在真的
        //   是 0（注意：这条对**注释**同样生效，所以连判据本身也不能把
        //   那个符号名抄进来，正是本文件第一轮踩过的坑）。
        // 唯一的手递手入口是 adoptOnce()，它在递交前判「已挂链」
        // （next != nullptr ⇒ 已挂链，注册原语头插所以这个判据成立），
        // 于是「create 已挂过链、再递一次」这一类重复在这里被**挡住**，
        // 退化成一次无害的空操作 —— 正是原来这段注释要防的那件事。
        //
        // 如实标注**尚未**做到的：判据看不见链表头，所以「该 GC 注册的第一个
        // 对象」的重复递交仍查不出来；要彻底堵死得让注册原语自己看见链表头
        // （core/HeapGC.hpp，本轮权限只够动它一行）。详见 adoptOnce 注释。
        //
        // 对照：op_new_array 与 op_slice_make 也都只调 create 不递交，
        // 三处现在走的是同一条路径。
        ArrayObject* arr = ArrayObject::create(static_cast<uint32_t>(vals.size()), gc_.get());
        for (size_t i = 0; i < vals.size(); ++i) {
            arr->elements[i] = vals[i];
        }
        registers[dst] = Value::fromObject(static_cast<void*>(arr));
        DISPATCH();
    }

    op_load_multi_return: {
        uint8_t dst = readByte();
        uint8_t idx = readByte();
        // 从多返回值数组中取指定索引的值
        if (!call_stack.empty()) {
            Value top = call_stack.back();
            if (top.isObject()) {
                Object* obj = static_cast<Object*>(top.getObject());
                if (obj && obj->type == ObjectType::ARRAY) {
                    ArrayObject* arr = static_cast<ArrayObject*>(obj);
                    if (idx < arr->size) {
                        registers[dst] = arr->elements[idx];
                        DISPATCH();
                    }
                }
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_struct_new: {
        uint8_t dst = readByte();
        uint8_t fieldCount = readByte();
        // 桶数**固定 16**，不给 struct 开小表。
        //
        // 曾经是 `fieldCount * 2 + 4`：只有 fieldCount == 6 时才正好等于 16。
        // 而 map 的遍历顺序（print / range）= 桶号升序 + 桶内头插链序，
        // 桶数一变，同一组键就落到不同的桶里，输出顺序随之变。native 侧的
        // EkoMap 是硬编码 16 桶的，所以「6 个字段的 struct 两端一致、7 个就
        // 不一致」—— 一个只有凑巧相等时才成立的巧合。
        //
        // 统一成 16 之后，`struct P {...}` 造出来的实例和一个等价的 map
        // 字面量在存储上完全同构，两端逐节一致也不再依赖字段数。
        // MapObject::set() 本来就不扩容，桶数纯粹是初始值，不存在「表太小
        // 会溢出」的问题。
        MapObject* obj = MapObject::create(16, gc_.get());
        // 读取字段名并初始化为 nil
        for (uint8_t i = 0; i < fieldCount; ++i) {
            uint8_t nameIdx = readByte();
            StringObject* name = static_cast<StringObject*>(constants[nameIdx].getObject());
            obj->set(name->c_str(), Value::fromNil());
        }
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_struct_get: {
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        uint8_t nameIdx = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                StringObject* name = static_cast<StringObject*>(constants[nameIdx].getObject());
                MapObject* m = static_cast<MapObject*>(obj);
                const Value* found = m->getSlot(name->c_str());
                registers[dst] = found ? *found : Value::fromNil();
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_struct_set: {
        uint8_t objReg = readByte();
        uint8_t nameIdx = readByte();
        uint8_t valReg = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                StringObject* name = static_cast<StringObject*>(constants[nameIdx].getObject());
                static_cast<MapObject*>(obj)->set(name->c_str(), registers[valReg]);
            }
        }
        DISPATCH();
    }

    op_ptr_addr: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 简化：用整数模拟指针地址
        registers[dst] = Value::fromInt(reinterpret_cast<int64_t>(
            &registers[src]));
        DISPATCH();
    }

    op_ptr_deref: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 简化：从模拟地址取值
        int64_t addr = toInt(registers[src]);
        Value* ptr = reinterpret_cast<Value*>(addr);
        if (ptr >= registers && ptr < registers + MAX_REGISTERS) {
            registers[dst] = *ptr;
        } else {
            registers[dst] = Value::fromNil();
        }
        DISPATCH();
    }

    op_append: {
        uint8_t dst = readByte();
        uint8_t sliceReg = readByte();
        uint8_t elemReg = readByte();
        Value sliceVal = registers[sliceReg];
        Value elemVal = registers[elemReg];

        if (sliceVal.isObject()) {
            Object* obj = static_cast<Object*>(sliceVal.getObject());
            if (obj->type == ObjectType::ARRAY) {
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                // 按 length（逻辑长度）复制，不是 capacity —— capacity 现在含
                // 预分配余量，照抄会把一堆 nil 槽位当成元素搬进新数组
                ArrayObject* newArr = ArrayObject::create(arr->length + 1, gc_.get());
                for (uint32_t i = 0; i < arr->length; ++i) {
                    newArr->set(i, arr->get(i));
                }
                newArr->set(arr->length, elemVal);
                registers[dst] = Value::fromObject(static_cast<void*>(newArr));
                DISPATCH();
            }
        }
        // 如果不是数组，创建新数组
        {
            ArrayObject* newArr = ArrayObject::create(1, gc_.get());
            newArr->set(0, elemVal);
            registers[dst] = Value::fromObject(static_cast<void*>(newArr));
        }
        DISPATCH();
    }

    op_slice_make: {
        uint8_t dst = readByte();
        uint8_t lenReg = readByte();
        uint8_t capReg = readByte();
        int64_t len = toInt(registers[lenReg]);
        int64_t cap = capReg < 255 ? toInt(registers[capReg]) : len;
        if (len < 0) len = 0;
        if (cap < len) cap = len;
        ArrayObject* arr = ArrayObject::create(static_cast<uint32_t>(cap), gc_.get());
        registers[dst] = Value::fromObject(static_cast<void*>(arr));
        DISPATCH();
    }

    op_slice_expr: {
        uint8_t dst = readByte();
        uint8_t srcReg = readByte();
        uint8_t lowReg = readByte();
        uint8_t highReg = readByte();
        Value srcVal = registers[srcReg];
        int64_t low = toInt(registers[lowReg]);
        int64_t high = toInt(registers[highReg]);

        if (srcVal.isObject()) {
            Object* obj = static_cast<Object*>(srcVal.getObject());
            if (obj->type == ObjectType::ARRAY) {
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                int64_t len = static_cast<int64_t>(arr->length);
                // 顺序要紧：先把两端夹进 [0, len] 再取空。`a[99:]` 的 high
                // 缺省是编译器发的 INT64_MAX，会先被下面这行夹到 len，
                // 但如果 `low > high` 排在夹 low 之前，low=99 就把 high
                // 拉成 99，越界读一长串垃圾。字符串分支下面踩过这个坑。
                if (low < 0) low = 0;
                if (low > len) low = len;
                if (high < 0) high = 0;
                // 切片的右界按逻辑长度夹紧，不能按 capacity —— 后者含预分配
                // 余量，会切出一堆 nil
                if (high > len) high = len;
                if (low > high) high = low;
                int64_t newLen = high - low;
                ArrayObject* newArr = ArrayObject::create(static_cast<uint32_t>(newLen), gc_.get());
                for (int64_t i = 0; i < newLen; ++i) {
                    newArr->set(static_cast<uint32_t>(i), arr->get(static_cast<uint32_t>(low + i)));
                }
                registers[dst] = Value::fromObject(static_cast<void*>(newArr));
                DISPATCH();
            }
            if (obj->type == ObjectType::STRING) {
                // 字符串切片。原来这里只处理 ARRAY，字符串一律落到函数末尾
                // 返回 nil —— 而 native 侧的 eko_slice 是支持字符串的，
                // 于是
                //     print("abcdef"[1:3])     VM nil，native "bc"
                // 两边都编译通过、都跑完，只有一行输出不同。
                //
                // 夹边界的规则和上面 ARRAY 分支逐条一致（low<0 夹 0、
                // high>len 夹 len、low>high 取空），改动要同步 eko_slice。
                StringObject* s = static_cast<StringObject*>(obj);
                int64_t len = static_cast<int64_t>(s->length);
                // 顺序要紧：先把两端各自夹进 [0, len]，**再**处理 low>high。
                // 反过来写的话 `s[99:]`（high 缺省=len=6、low=99）会先被
                // `if (low > high) high = low` 拉成 high=99，
                // 于是从 chars+99 开始读 0 个字节的越界内存 ——
                // native 侧踩过同一个坑，打印出 120 个 nil。
                if (low < 0) low = 0;
                if (low > len) low = len;
                if (high < 0) high = 0;    // `s[:-1]` 夹成空串，不是 nil
                if (high > len) high = len;
                if (low > high) high = low;
                registers[dst] = Value::fromObject(
                    StringObject::create(s->chars + low,
                                        static_cast<uint32_t>(high - low), gc_.get()));
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_string_to_int: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        std::string s = valueToString(registers[src]);
        try {
            registers[dst] = Value::fromInt(std::stoll(s));
        } catch (...) {
            registers[dst] = Value::fromInt(0);
        }
        DISPATCH();
    }

    op_string_to_float: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        std::string s = valueToString(registers[src]);
        try {
            registers[dst] = Value::fromFloat(std::stod(s));
        } catch (...) {
            registers[dst] = Value::fromFloat(0.0);
        }
        DISPATCH();
    }

    op_int_to_string: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        std::string s = valueToString(registers[src]);
        StringObject* obj = StringObject::create(s.c_str(), gc_.get());
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_float_to_string: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 编译器对 string(x) 恒发射本指令（不区分 x 是什么类型），
        // 因此这里必须做全类型字符串化：早先只走 toFloat()，而 toFloat 对
        // 非数值回退 0，导致 string(true)、string(false)、string("s")、
        // string([1,2]) 全部静默变成 "0"。改用与 print / + 拼接一致的
        // valueToString()，顺带天然按 type 分派，不再需要 toInt/toFloat。
        std::string s = valueToString(registers[src]);
        StringObject* obj = StringObject::create(s.c_str(), gc_.get());
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_int_to_float: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 原为 getInt()，float64(153.0) 会按整型读 FLOAT —— 位模式不兼容，
        // 读出来是 0。改走按 type 分派的转换助手，顺带支持
        // float64("1.5")。编译器对 float64() 恒发射本指令。
        registers[dst] = Value::fromFloat(toFloatConvert(registers[src]));
        DISPATCH();
    }

    op_float_to_int: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 原为 getFloat()，int(153) 会按浮点读 INT —— 位模式不兼容，读出 0。
        // 改走 toIntConvert：它对 INT 直接返回原值（不经 double 中转），
        // 对 FLOAT 截断，对 STRING 解析文本。编译器对 int() 恒发射本指令。
        registers[dst] = Value::fromInt(toIntConvert(registers[src]));
        DISPATCH();
    }

    op_range_prep: {
        uint8_t iterReg = readByte();
        uint8_t srcReg = readByte();
        Value collection = registers[srcReg];
        // Store collection ref in iterReg, index = -1 as sentinel
        registers[iterReg] = collection;
        DISPATCH();
    }

    op_range_next: {
        uint8_t valReg = readByte();
        uint8_t iterReg = readByte();
        uint16_t endOffset = readShort();
        Value collection = registers[iterReg];
        if (collection.isObject()) {
            Object* obj = static_cast<Object*>(collection.getObject());
            if (obj->type == ObjectType::ARRAY) {
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                // Use a hidden counter register right after iterReg
                uint8_t counterSlot = iterReg + 1;
                int64_t idx = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                idx++;
                if (static_cast<uint32_t>(idx) < arr->length) {
                    registers[valReg] = arr->get(static_cast<uint32_t>(idx));
                    registers[counterSlot] = Value::fromInt(idx);
                    DISPATCH();
                } else {
                    registers[counterSlot] = Value::fromInt(0);
                    ip = bytecode + endOffset;
                    DISPATCH();
                }
            } else if (obj->type == ObjectType::STRING) {
                StringObject* str = static_cast<StringObject*>(obj);
                uint8_t counterSlot = iterReg + 1;
                int64_t idx = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                idx++;
                if (static_cast<uint32_t>(idx) < str->length) {
                    std::string ch(1, str->c_str()[idx]);
                    StringObject* chObj = StringObject::create(ch.c_str(), gc_.get());
                    registers[valReg] = Value::fromObject(static_cast<void*>(chObj));
                    registers[counterSlot] = Value::fromInt(idx);
                    DISPATCH();
                } else {
                    registers[counterSlot] = Value::fromInt(0);
                    ip = bytecode + endOffset;
                    DISPATCH();
                }
            } else if (obj->type == ObjectType::MAP) {
                // 单变量 range map 产出**值**，不是键。这与 slice 分支一致
                // （`for x := range [10,20]` 给 10、20，给的是元素本身），
                // 也与 native 后端一致（实测 native 给值）。要拿键必须写两变量。
                // 注意这与 Go 不同：Go 的 `for v := range m` 给键。
                //
                // 原来这里**没有 MAP 分支**，直接落到函数末尾的
                // `ip = bytecode + endOffset` —— 循环体一次都不执行且不报错。
                // 实测症状：`for x := range m` 静默迭代 0 次，而
                // `for k, v := range m` 正常，遍历注册表的人会以为 map 是空的。
                MapObject* m = static_cast<MapObject*>(obj);
                uint8_t counterSlot = iterReg + 1;
                int64_t idx = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                idx++;
                int64_t current = 0;
                for (uint32_t b = 0; b < m->bucket_count; ++b) {
                    for (auto* e = m->buckets[b]; e; e = e->next) {
                        // 内建键（`__type`）不占可见下标，所以 range 的
                        // 序号空间和 len 走的是同一套 —— 否则会出现
                        // 「len 说 2，range 只能取出 1 个」这种自相矛盾。
                        if (isHiddenKey(e->key)) continue;
                        if (current == idx) {
                            registers[valReg] = e->value;
                            registers[counterSlot] = Value::fromInt(idx);
                            DISPATCH();
                        }
                        current++;
                    }
                }
                registers[counterSlot] = Value::fromInt(0);
                ip = bytecode + endOffset;
                DISPATCH();
            }
        }
        ip = bytecode + endOffset;
        DISPATCH();
    }

    op_range_next_kv: {
        uint8_t keyReg = readByte();
        uint8_t valReg = readByte();
        uint8_t iterReg = readByte();
        uint16_t endOffset = readShort();
        Value collection = registers[iterReg];
        if (collection.isObject()) {
            Object* obj = static_cast<Object*>(collection.getObject());
            if (obj->type == ObjectType::MAP) {
                MapObject* m = static_cast<MapObject*>(obj);
                uint8_t counterSlot = iterReg + 1;
                int64_t idx = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                idx++;
                // Linear scan for the idx-th entry
                int64_t current = 0;
                for (uint32_t b = 0; b < m->bucket_count; ++b) {
                    for (auto* e = m->buckets[b]; e; e = e->next) {
                        if (isHiddenKey(e->key)) continue; // 同上：与 len 保持一致
                        if (current == idx) {
                            StringObject* keyObj = StringObject::create(e->key, gc_.get());
                            registers[keyReg] = Value::fromObject(static_cast<void*>(keyObj));
                            registers[valReg] = e->value;
                            registers[counterSlot] = Value::fromInt(idx);
                            DISPATCH();
                        }
                        current++;
                    }
                }
                registers[counterSlot] = Value::fromInt(0);
                ip = bytecode + endOffset;
                DISPATCH();
            } else if (obj->type == ObjectType::ARRAY) {
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                uint8_t counterSlot = iterReg + 1;
                int64_t idx = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                idx++;
                if (static_cast<uint32_t>(idx) < arr->length) {
                    registers[keyReg] = Value::fromInt(idx);
                    registers[valReg] = arr->get(static_cast<uint32_t>(idx));
                    registers[counterSlot] = Value::fromInt(idx);
                    DISPATCH();
                } else {
                    registers[counterSlot] = Value::fromInt(0);
                    ip = bytecode + endOffset;
                    DISPATCH();
                }
            }
        }
        ip = bytecode + endOffset;
        DISPATCH();
    }

    op_closure: {
        uint8_t dst = readByte();
        uint8_t fnIdx = readByte();
        uint8_t uvCount = readByte();
        // 操作数是**外层帧的局部槽号**，不是寄存器号。
        //
        // 原来发的是寄存器号：编译器先 OP_LOAD_LOCAL 把外层变量的当前值搬进
        // 一个临时寄存器，闭包再把那几格的值拷一份存进自己的 Value[]。拷出来的
        // 是**快照**，之后闭包里的写回不回外层、两个闭包之间也不共享：
        //     n := 0
        //     func inc() { n = n + 1 }   func dec() { n = n - 1 }
        //     inc(); inc()
        //     print(n)          // 实际 0
        //
        // 现在直接传槽号，由这里 cellForSlot 拿到（或当场建出）那个共享单元，
        // 闭包与外层帧指向同一个存储位置。顺带少掉每个 upvalue 两次寄存器分配。
        uint8_t slots[256];
        for (uint8_t i = 0; i < uvCount; ++i) slots[i] = readByte();

        if (fnIdx < function_table.size() && !frames.empty()) {
            const VMBase::FunctionEntry& fn = function_table[fnIdx];
            // 创建 FunctionObject
            // 这两个对象是**没有 GC 参与**造出来的：FunctionObject::create
            // (Object.hpp:476) 与 ClosureObject::create (Object.hpp:537) 都走
            // `new`，core 里**没有**它们的带 GC 重载（ObjectFactory.hpp 只
            // 给 String/Array/Map 做了，:111,126,130,149），所以 GC 的字节账
            // 从没记过它们。必须在这里交给 GC，否则是泄漏。
            // 真正的修法是给这两个类型补带 GC 的 create 重载，那要动
            // core/Object.hpp + core/ObjectFactory.hpp —— 本轮权限外。
            FunctionObject* funcObj = FunctionObject::create("<closure>", fn.arity);
            adoptOnce(static_cast<Object*>(funcObj));
            Upvalue** cells = nullptr;
            if (uvCount > 0) {
                cells = new Upvalue*[uvCount];
                for (uint8_t i = 0; i < uvCount; ++i) {
                    cells[i] = cellForSlot(slots[i]);
                }
            }
            ClosureObject* clo = ClosureObject::create(funcObj, cells, uvCount);
            clo->fnIdx = fnIdx;
            adoptOnce(static_cast<Object*>(clo));
            if (cells) delete[] cells;
            registers[dst] = Value::fromObject(static_cast<void*>(clo));
        } else {
            registers[dst] = Value::fromNil();
        }
        DISPATCH();
    }

    op_load_upvalue: {
        uint8_t dst = readByte();
        uint8_t uvIdx = readByte();
        // 从当前闭包持有的**共享单元**里读。单元与外层帧共用，所以这里读到的
        // 就是外层那个变量此刻的值。
        if (!frames.empty() && frames.back().closure) {
            ClosureObject* clo = frames.back().closure;
            if (uvIdx < clo->upvalue_count && clo->upvalues && clo->upvalues[uvIdx]) {
                registers[dst] = clo->upvalues[uvIdx]->value;
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_store_upvalue: {
        uint8_t uvIdx = readByte();
        uint8_t src = readByte();
        // 写进共享单元 = 写外层那个变量。闭包间共享同一个单元，所以一个闭包里
        // 的写对另一个闭包和对外层都立即可见。
        if (!frames.empty() && frames.back().closure) {
            ClosureObject* clo = frames.back().closure;
            if (uvIdx < clo->upvalue_count && clo->upvalues && clo->upvalues[uvIdx]) {
                clo->upvalues[uvIdx]->value = registers[src];
            }
        }
        DISPATCH();
    }

    op_call_closure: {
        uint8_t dst = readByte();
        uint8_t closureReg = readByte();
        uint8_t argc = readByte();
        Value cloVal = registers[closureReg];
        if (cloVal.isObject()) {
            Object* obj = static_cast<Object*>(cloVal.getObject());
            if (obj && obj->type == ObjectType::CLOSURE) {
                ClosureObject* clo = static_cast<ClosureObject*>(obj);
                // 使用 fnIdx 查找 function_table
                if (clo->fnIdx < function_table.size()) {
                    const VMBase::FunctionEntry& fn = function_table[clo->fnIdx];
                    const size_t caller_reg_base = cur->reg_base;
                    size_t depth = frames.size() + 1;   // 新帧所在深度
                    cur->enterFrame(depth);            // 开窗 + 清零（O(1)，无快照）

                    CallFrame frame;
                    frame.return_ip = ip;
                    frame.frame_pointer = call_stack.size() - argc;
                    frame.dst_reg = dst;
                    frame.nlocals = fn.nlocals;
                    frame.closure = clo;
                    frame.reg_base = depth * eko::EkoTask::WINDOW;
                    frame.caller_reg_base = caller_reg_base;
                    for (uint8_t i = argc; i < fn.nlocals; ++i) {
                        call_stack.push_back(Value::fromNil());
                    }
                    frames.push_back(frame);
                    if (frames.size() > MAX_FRAMES) {
                        std::cerr << "Call stack overflow" << std::endl;
                        running = false;
                        return 0;
                    }
                    ip = bytecode + fn.entry;
                    DISPATCH();
                }
            }
        }
        std::cerr << "运行期错误: 试图调用一个不是闭包的值。eko 里函数不能用变量"
                     "持有后间接调用（`f := myFunc` 之后 `f()` 不成立），"
                     "请直接写 `myFunc(...)`；要传函数本身请用函数名引用。"
                  << std::endl;
        running = false;
        return 0;
    }

    // ════════════════════════════════════════════════════════════════════
    // 运行时 opcode：可挂起的阻塞 I/O
    //
    // 共同模式：
    //   1) 先做一次非阻塞尝试，拿到结果就 DISPATCH 继续（热路径零开销）
    //   2) 数据没准备好则 park() 挂起，并 `return` 退出解释循环
    //   3) 被唤醒后 Scheduler 再次进入 runTask()，从 cur->ip 原地续跑
    //
    // 注意 opcode 的操作数在挂起前已全部读完（readByte 已消费），
    // 所以恢复时不需要重新取指 —— cur->ip 正好指向下一条指令。
    // ════════════════════════════════════════════════════════════════════

    op_sock_listen: {
        uint8_t dst = readByte();
        uint8_t hostReg = readByte();
        uint8_t portReg = readByte();
        std::string host = eko::valueToEkoString(registers[hostReg]);
        int port = static_cast<int>(toInt(registers[portReg]));
        eko::IoResult r;
        eko::SocketObject* s = eko::netListen(host, port, &r);
        registers[dst] = s ? eko::objectToValue(s) : Value::fromNil();
        DISPATCH();
    }

    op_sock_dial: {
        uint8_t dst = readByte();
        uint8_t hostReg = readByte();
        uint8_t portReg = readByte();
        std::string host = eko::valueToEkoString(registers[hostReg]);
        int port = static_cast<int>(toInt(registers[portReg]));
        eko::IoResult r;
        eko::SocketObject* s = eko::netDial(host, port, &r);
        registers[dst] = s ? eko::objectToValue(s) : Value::fromNil();
        DISPATCH();
    }

    op_sock_accept: {
        uint8_t dst = readByte();
        uint8_t sockReg = readByte();
        eko::SocketObject* s = eko::asSocket(registers[sockReg]);
        eko::SocketObject* conn = nullptr;
        eko::IoResult r = eko::sockAccept(s, &conn);
        if (r == eko::IoResult::PARK) {
            // 挂起。恢复后需要重试 accept，因此把 ip 回退到本 opcode 开头。
            cur->pc -= 3;
            return 0;
        }
        registers[dst] = (r == eko::IoResult::DONE && conn)
                             ? eko::objectToValue(conn) : Value::fromNil();
        DISPATCH();
    }

    op_sock_read: {
        uint8_t dst = readByte();
        uint8_t sockReg = readByte();
        eko::SocketObject* s = eko::asSocket(registers[sockReg]);
        std::string data;
        eko::IoResult r = eko::sockRead(s, data);
        if (r == eko::IoResult::PARK) {
            cur->pc -= 3;   // 恢复后重试本指令
            return 0;
        }
        if (r == eko::IoResult::DONE) {
            registers[dst] = eko::makeEkoString(data);
        } else {
            registers[dst] = Value::fromNil();
        }
        DISPATCH();
    }

    op_sock_write: {
        uint8_t dst = readByte();
        uint8_t sockReg = readByte();
        uint8_t dataReg = readByte();
        eko::SocketObject* s = eko::asSocket(registers[sockReg]);
        std::string data = eko::valueToEkoString(registers[dataReg]);
        eko::IoResult r = eko::sockWrite(s, data);
        if (r == eko::IoResult::PARK) {
            cur->pc -= 4;   // 恢复后重试本指令（3 个操作数）
            return 0;
        }
        registers[dst] = Value::fromInt(r == eko::IoResult::DONE
                                            ? static_cast<int64_t>(data.size()) : -1);
        DISPATCH();
    }

    op_sock_close: {
        uint8_t sockReg = readByte();
        eko::SocketObject* s = eko::asSocket(registers[sockReg]);
        eko::sockClose(s);
        DISPATCH();
    }

    op_sock_port: {
        uint8_t dst = readByte();
        uint8_t sockReg = readByte();
        eko::SocketObject* s = eko::asSocket(registers[sockReg]);
        registers[dst] = s ? Value::fromInt(s->port) : Value::fromInt(-1);
        DISPATCH();
    }

    op_task_spawn: {
        // OP_GO 的显式形式：保留一个 Task 句柄，便于后续 join
        uint8_t dst = readByte();
        uint8_t fnIdx = readByte();
        uint8_t argc = readByte();
        if (!sched || fnIdx >= function_table.size()) {
            registers[dst] = Value::fromNil();
            DISPATCH();
        }
        std::vector<Value> args;
        for (uint8_t i = 0; i < argc; ++i) {
            if (!call_stack.empty()) {
                args.push_back(call_stack.back());
                call_stack.pop_back();
            } else {
                args.push_back(Value::fromNil());
            }
        }
        auto task = sched->spawn("task", fnIdx, std::move(args), 0);
        sched->track(task);
        registers[dst] = eko::objectToValue(eko::TaskObject::create(task));
        DISPATCH();
    }

    op_task_yield: {
        // 协作式让出：把当前任务放回队尾，让别的任务先跑。
        // 对应 Go 的 runtime.Gosched()。
        if (sched) {
            sched->yieldCurrent();
            return 0;   // 退出循环，调度器会挑别的任务，恢复后从这里续跑
        }
        DISPATCH();
    }

    op_task_count: {
        uint8_t dst = readByte();
        int n = 0;
        if (sched) {
            for (eko::EkoTask* t : sched->liveTasks()) {
                if (t->state != eko::TaskState::DONE) ++n;
            }
        }
        registers[dst] = Value::fromInt(n);
        DISPATCH();
    }

    op_task_join: {
        uint8_t dst = readByte();
        uint8_t taskReg = readByte();
        eko::TaskObject* to = eko::asTask(registers[taskReg]);
        if (!to || !to->task) {
            registers[dst] = Value::fromNil();
            DISPATCH();
        }
        if (to->task->state == eko::TaskState::DONE) {
            registers[dst] = Value::fromBool(true);
            DISPATCH();
        }
        if (!sched) {
            registers[dst] = Value::fromBool(false);
            DISPATCH();
        }
        // 挂起等待目标协程结束。Scheduler 在任务转 DONE 时会唤醒 joiner。
        cur->join_target = to->task.get();
        cur->park();
        cur->pc -= 3;
        return 0;
    }

    // ── libm 数学内建 ───────────────────────────────────────────────────
    // 两条指令的操作数都是**固定宽度、无条件**读完的（2 个 / 3 个 + 1 个
    // nameIdx），和 Compiler.hpp 的 emit 严格对称。少读或多读一个字节，
    // 下一个字节就会被 DISPATCH 当成 opcode 取指分发 —— 症状是跳进垃圾
    // 地址、进程 0xC0000005，而不是一条像样的错误信息。
    //
    // 结果一律 fromFloat（T::FLOAT），不做「整数值 double 降级成 INT」：
    // 2.0 和 2 的类型身份在语言里有语义（int/int 截断除、float 参与不截断），
    // 降级会让 sqrt(4) / 1 之类从 2.0 变成 2。打印上看不出来，因为
    // valueToString 对整值浮点会去掉 .0。
    op_native1: {
        uint8_t dst = readByte();
        uint8_t arg0 = readByte();
        uint8_t nameIdx = readByte();
        std::string name = nativeName(constants, nameIdx);
        const auto& t1 = mathFn1Table();
        auto it = t1.find(name);
        if (it == t1.end()) {
            // 名字进了表但分发表里没有 —— 编译器与运行时的清单漂移了。
            // 这里给 NaN 而不是 nil：nil 会一路流到打印或比较才暴露，
            // NaN 则至少让「这是个数值」这件事保持成立。
            registers[dst] = Value::fromFloat(std::nan(""));
            DISPATCH();
        }
        registers[dst] = Value::fromFloat(it->second(toFloat(registers[arg0])));
        DISPATCH();
    }

    op_native2: {
        uint8_t dst = readByte();
        uint8_t arg0 = readByte();
        uint8_t arg1 = readByte();
        uint8_t nameIdx = readByte();
        std::string name = nativeName(constants, nameIdx);
        const auto& t2 = mathFn2Table();
        auto it = t2.find(name);
        if (it == t2.end()) {
            registers[dst] = Value::fromFloat(std::nan(""));
            DISPATCH();
        }
        registers[dst] = Value::fromFloat(
            it->second(toFloat(registers[arg0]), toFloat(registers[arg1])));
        DISPATCH();
    }

    op_halt:
        running = false;
        return 0;

    // ── 分发表兜底：命中洞值 / 越界（不再 jmp *NULL）──────────────────
    // 到达此处的判据：dispatch_table[op] 指向本标签，即 op 不属于任何已注册
    // opcode（洞值），或 op ≥ OP_COUNT=206（越界）。合法字节码中每条指令的
    // 首字节必是已注册 opcode，操作数字节则可以是任意值；因此命中本标签的
    // 字节只可能是 pc 错位后落入的**操作数**。走既有的 error_message 机制。
#if EKO_DISPATCH_GUARD
    op_bad_opcode: {
        uint8_t bad = (ip > bytecode) ? ip[-1] : 0;
#ifdef EKO_TEST_INJECT_DISPATCH_OP
        // 测试注入：报错里也如实反映被强制成的 op，而不是原始字节。
        if (s_force_dispatch_op >= 0) bad = static_cast<uint8_t>(s_force_dispatch_op);
#endif
        const long off = (ip > bytecode)
                         ? static_cast<long>((ip - 1) - bytecode) : -1;
        const int badv = static_cast<int>(bad);
        const int opcount = static_cast<int>(Opcode::OP_COUNT);
        std::ostringstream os;
        os << "RE_DISPATCH: 非法 opcode 0x" << std::hex << std::uppercase << badv
           << std::dec << "(" << badv << ")"
           << (badv >= opcount ? " >= OP_COUNT(206)，越界"
                               : "，不是已注册 opcode（洞值）")
           << "；offset=" << off
           << " ip=" << static_cast<const void*>(ip)
           << " bytecode=[0," << static_cast<unsigned long long>(bytecode_size) << ")"
           << " byte_at_pc_minus_1=0x" << std::hex << std::uppercase << badv
           << std::dec
           << "；合法指令首字节必为已注册 opcode，故该字节只能是 pc 错位后"
              "落入的操作数，不是指令首字节";
        error_message = os.str();
        running = false;
        return 1;
    }
#endif

#undef DISPATCH
        } catch (const OutOfMemoryError& e) {
            // 8.2 受控 OOM
            error_message = std::string("RE_RUNTIME: ") + e.what();
            cur->is_running = false;
            return 1;
        } catch (const std::bad_alloc&) {
            error_message = "RE_RUNTIME: std::bad_alloc (out of memory)";
            cur->is_running = false;
            return 1;
        }
#pragma GCC diagnostic pop
    }

    void stop() override { cur->is_running = false; }

    // ---- 协程运行时接入 ----

    // 启动调度器：所有协程的解释都由本 VM 的 runTask 驱动。
    // 共享程序镜像，全局表以指针共享（一个协程的写入对其他协程可见）。
    void enableScheduler(int worker_count = 0) {
        if (sched) return;
        sched = &eko::Scheduler::instance();

        eko::Program* prog = new eko::Program();
        prog->bytecode.assign(bytecode, bytecode + bytecode_size);
        prog->constants = constants;
        prog->functions = function_table;
        prog->globals = &globals;      // 共享，不复制

        VMOptimized* self = this;
        sched->start(prog, [self](eko::EkoTask& t) { self->runTask(t); },
                     worker_count);
    }

    void disableScheduler() {
        if (sched) { sched->stop(); sched = nullptr; }
    }

    eko::Scheduler* scheduler() { return sched; }

    // 唤醒挂在某个 channel 上的第一个等待者（send/close 时调用）。
    // 逐个唤醒直到找到目标，避免一次把所有等待者都吵醒（惊群）。
    void wakeChannelWaiter(ChannelObject* chan, bool recv_side) {
        if (!chan) return;
        std::vector<eko::EkoTask*> candidates;
        for (eko::EkoTask* t : sched->liveTasks()) {
            if (t->state == eko::TaskState::BLOCKED &&
                t->wait_chan == chan &&
                t->wait_chan_recv == recv_side) {
                candidates.push_back(t);
            }
        }
        if (candidates.empty()) return;
        eko::EkoTask* t = candidates.front();
        t->wait_chan = nullptr;
        sched->makeRunnable(t);
    }

    bool hasError() const { return !error_message.empty(); }
    const std::string& getErrorMessage() const { return error_message; }
    void setMaxHeap(size_t maxBytes) { gc_->setMaxHeap(maxBytes); }

    // 返回 IGC&。改之前返回 HeapGC&（具体类型引用）——那是漏点：即使成员
    // 换成了接口指针，返回值仍会把具体实现顺着 getGC() 泄回给调用方。
    // 同 VM.hpp 的同名函数，两处必须一致（技术债 #2 就是这两个文件分叉过一次）。
    //
    // 取地址得到 IGC*：Interpreter.hpp:807 的 `&vmPtr->getGC()` 因此从
    // 那个旧别名指针变成 IGC*，那一句本轮已跟着改（Interpreter.hpp 归
    // 本任务所有）。上一个任务把返回类型按 HeapGC 留着，理由是「那边不归本
    // 任务」；本轮那条约束解除了，就一并收窄。
    IGC& getGC() { return *gc_; }
    const IGC& getGC() const { return *gc_; }
};

// 从已 PUSH 好实参的调用栈上建帧并跳进函数体，返回新的 ip。
//
// 抽出来是因为 OP_CALL / OP_CALL_VALUE / OP_METHOD_CALL 三处的建帧逻辑本来就是
// 同一套，只有「帧宽是 argc 还是 argc+1」这一个差别（方法调用把接收者也算一个
// 实参）。三份拷贝意味着三处都得记得同步 —— 而这正是上一轮 op_get_elem 那类
// 「改一处漏两处」的来源。
//
// 失败（栈溢出）时把 running 置 false 并返回 0，由调用方负责 return。
// 必须定义在下面那批 #undef 之前：这里用到的 ip / frames / call_stack /
// running 全是宏。
inline uint8_t* VMOptimized::enterFunction(uint8_t fnIdx, uint8_t argc, uint8_t dst) {
    const VMBase::FunctionEntry& fn = function_table[fnIdx];
    const size_t caller_reg_base = cur->reg_base;
    size_t depth = frames.size() + 1;
    cur->enterFrame(depth);

    CallFrame frame;
    frame.return_ip = ip;
    frame.frame_pointer = call_stack.size() - argc;
    frame.dst_reg = dst;
    frame.nlocals = fn.nlocals;
    frame.reg_base = depth * eko::EkoTask::WINDOW;
    frame.caller_reg_base = caller_reg_base;

    for (uint8_t i = argc; i < fn.nlocals; ++i) {
        call_stack.push_back(Value::fromNil());
    }

    frames.push_back(frame);
    if (frames.size() > MAX_FRAMES) {
        std::cerr << "Call stack overflow" << std::endl;
        running = false;
        return 0;
    }
    return bytecode + fn.entry;
}

// 收尾：解除对全局名字的重定向。
// 必须做 —— ip / frames / running / registers 都是极常见的标识符，
// 不解除就会污染之后 include 的所有头文件（parser.hpp、Interpreter.hpp
// 都会因 `const int ip = ...` 之类而编译失败）。
#undef registers
#undef ip
#undef frames
#undef call_stack
#undef running
#undef panic_value

#endif
