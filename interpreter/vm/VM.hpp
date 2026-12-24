#ifndef VM_HPP
#define VM_HPP

#include "VMBase.hpp"
#include "../core/Value.hpp"
#include "../core/Opcode.hpp"
#include "../core/Object.hpp"
// M1-E 步骤 1：GC 成员从 `HeapGC gc;` 改成 `std::unique_ptr<IGC> gc_`，
// 实现由构造时注入。**本文件现在只 include IGC.hpp，不 include 具体实现** ——
// 换 GC 实现不再需要动这个文件，这是本轮改动的实际收益。
//
// vm/GC.hpp **没有删**：它里面那个旧名→HeapGC 兼容别名仍被
// test/gc_stress.cpp 直接使用（那个自测不经过 VM）。等调用点迁完才能删。
#include "../core/IGC.hpp"
#include "../core/ObjectFactory.hpp"  // 带 GC 重载的 create 的唯一定义处（链接必需）
#include "../cache/InlineCache.hpp"
#include <vector>
#include <memory>
#include <algorithm>
#include <unordered_map>
#include <stdexcept>
#include <string>
#include <iostream>
#include <sstream>
#include <cmath>

// ── trace 诊断输出统一宏（05 号报告 #18）─────────────────────────────────
// 以前每条错误/调试诊断都各自写一遍 `if (trace_) std::cerr << ...`，
// 解释循环里 11 处重复的 runtime 分支检查。现在收进这个宏，并在分支上加
// [[unlikely]]：trace_ 默认 false（仅 setTrace(true) 打开），提示分支预测
// 器这条路径几乎不走。msg 原样展开成 std::cerr << msg << std::endl，
// 各调用点的消息内容/格式一个字节都不变。
// 注意：只收纯输出型调用点；块状 `if (trace_) { ... }` 里还包着
// error_message / running=false 等**错误处理逻辑**的（OP_CALL 未知函数、
// arity 不匹配、OP_CALL 栈溢出、default 未知 opcode 共 4 处）保持原样。
// ──────────────────────────────────────────────────────────────────────────
#define EKO_TRACE(msg) do { if (trace_) [[unlikely]] { std::cerr << msg << std::endl; } } while(0)

class VM : public VMBase {
public:
    // 调用帧。**不含 savedRegs**：寄存器改成「单一 vector + 每帧开窗 + 基址
    // 偏移寻址」（与 VMOptimized / runtime/Task.hpp 的 EkoFrame 同构），
    // 进帧/出帧只改 reg_base 一个整数，O(1)，不再把 256 个 Value 拷进堆再拷回。
    struct CallFrame {
        uint8_t* return_ip;
        size_t frame_pointer;  // 参数在栈中的基地址（绝对索引，避免调用栈增长导致错位）
        uint8_t dst_reg;       // 调用点指定的返回值目标寄存器
        uint8_t nlocals;       // 该函数占用的局部槽数量
        size_t reg_base;       // 本帧自己的寄存器窗口基址
        // 调用者的窗口基址，进帧时在切换窗口「之前」记录。
        // 用显式记录而不是「reg_base/WINDOW - 1」算术：主程序没有根帧
        // （首层调用拿窗口 1、回退到 0），与 VMOptimized 的协程根帧布局不同，
        // 算式没法统一。见 runtime/Task.hpp 的 EkoFrame 同处注释。
        size_t caller_reg_base;
        struct ClosureObject* closure;
    };

    static constexpr int MAX_REGISTERS = 256;  // 保留：与 VMOptimized 同名同值
    // 每帧寄存器窗口大小（= runtime/Task.hpp 的 EkoTask::WINDOW）。
    // 编译器把寄存器号编成 0..255 的绝对下标，因此窗口不能小于 256。
    static constexpr int WINDOW = 256;
    static constexpr int MAX_FRAMES = 64;
    static constexpr int MAX_STACK = 256;

private:
    // ── 寄存器堆：单一 vector + 每帧开窗 + 基址偏移寻址 ──────────────────
    // 与 VMOptimized（runtime/Task.hpp 的 EkoTask）同构：所有帧的窗口首尾相接，
    // reg_base 指向当前帧窗口起点，`registers[i]` 即堆内绝对下标 reg_base+i。
    // 进帧/出帧只改 reg_base 一个整数（O(1)），不再把 256 个 Value 拷进堆再拷回。
    //
    // `registers` 是指向 reg_window.data()+reg_base 的**非拥有指针**：
    // 解释循环里 300+ 处 `registers[i]` 因此一行不用改。
    // ⚠ 不变式：reg_window 扩容（resize）会搬移数据、使本指针失效，
    //   因此任何 resize 之后必须重新计算 registers —— ensureWindow 负责这件事。
    std::vector<Value> reg_window;
    size_t reg_base = 0;         // 当前帧窗口基址
    Value* registers = nullptr;  // = reg_window.data() + reg_base

    uint8_t* ip;
    uint8_t* bytecode;
    size_t bytecode_size;

    std::vector<Value> constants;
    std::unordered_map<std::string, Value> globals;
    std::vector<CallFrame> frames;

    // 函数表与调用栈（5.2 / 5.3）
    std::vector<VMBase::FunctionEntry> function_table;
    // 方法分派表：`ClassName::method` -> 函数表下标。见 VMBase::setMethodTable。
    // 值是 uint16_t（VERSION 7）：查表结果直接当函数表下标用。
    std::unordered_map<std::string, uint16_t> method_table;
    std::vector<Value> call_stack; // 实参 + 局部变量按槽存放

    // GC 持有方式与 VMOptimized.hpp **完全同构**（技术债 #2 的教训：
    // 这两个文件历史上分叉过一次，理由、判据、注释都要对得上）。
    //
    //   std::unique_ptr<IGC>，VM 自己拥有，实现由构造时注入。
    //   1. 怎么持有：unique_ptr。裸 IGC* 会让 GC 的生死变成调用方的责任，
    //      而 VM 有多条创建路径（Interpreter.hpp 的 initVM 被 5 处调用），
    //      少配一次就是悬垂；引用成员则没法表达「可能没有」。
    //   2. 析构顺序：成员 ⇒ ~VM 函数体之后才析构 GC，顺序由 C++ 规则保证。
    //      刻意不选「Interpreter 拥有 GC、VM 持非拥有裸指针」——那条路
    //      要靠人记住 delete vm 必须在 reset(gc) 之前。
    //   3. 构造失败：unique_ptr 成员在构造抛异常时按逆序析构，不泄漏。
    //      IGC 有虚析构（IAllocator.hpp:88），unique_ptr<IGC> 删派生类是对的。
    std::unique_ptr<IGC> gc_;

    // 9.1 对象字段访问内联缓存（GET_FIELD/SET_FIELD/NEW_OBJECT 共用）
    PropertyCache field_cache;
    // 9.2 调用点内联缓存（OP_CALL 经其跳转，arity 命中避免重复校验）
    CallCache call_cache;

    // 与 VMOptimized 一致的数值强制：整数/浮点统一按浮点参与运算，
    // 避免整数字面量以 INT 存储却被浮点算子按位解释。
    static inline double toFloat(const Value& v) {
        if (v.isFloat()) return v.getFloat();
        if (v.isInt()) return static_cast<double>(v.getInt());
        return 0.0;
    }

    // 与 VMOptimized::valuesEqual 保持一致（两个 VM 对同一份源码必须给出相同
    // 结果，否则换个后端就跑出不同行为）：
    //   1) 数值之间允许 INT/FLOAT 混比，否则 Value::operator== 先比 type，
    //      会让 153.0 == 153 恒为 false；
    //   2) 字符串按内容比。Value::operator== 对 OBJECT 只比指针，所以内容相同
    //      但来源不同的两个字符串会判为不等（常量池去重让字面量侥幸相等，
    //      但 recv() 之类运行期产生的字符串就不行）。
    static inline bool valuesEqual(const Value& x, const Value& y) {
        if ((x.isInt() || x.isFloat()) && (y.isInt() || y.isFloat())) {
            return toFloat(x) == toFloat(y);
        }
        // 7.2 类型系统扩展：字符串按内容比较
        if (x.isString() && y.isString()) {
            const Object* sx = static_cast<const Object*>(x.getObject());
            const Object* sy = static_cast<const Object*>(y.getObject());
            if (sx && sy && sx->type == ObjectType::STRING &&
                sy->type == ObjectType::STRING) {
                return static_cast<const StringObject*>(sx)->str() ==
                       static_cast<const StringObject*>(sy)->str();
            }
        }
        // 向后兼容：两边都是「带对象指针的值」就按对象内容比。
        // ⚠ 判据必须用 isObject()，理由同 VMOptimized.hpp 的同名函数：
        //   字面量常量是 ValueType::STRING、运行期拼接出来的是 ValueType::OBJECT，
        //   只认 OBJECT 会让 `"ab" == ("a"+"b")` 掉到指针比较、恒为 false。
        if (x.isObject() && y.isObject()) {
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

    // 数值字符串化 —— 与 NativeBackend 的 eko_print_impl 对齐：
    // 整数值（绝对值 < 1e15）去尾零以整数形态打印；否则走默认 ostream 格式。
    static inline std::string formatNumber(double f) {
        if (f == std::floor(f) && std::abs(f) < 1e15) {
            return std::to_string(static_cast<long long>(f));
        }
        std::ostringstream os;
        os << f;
        return os.str();
    }

    bool running;
    std::string error_message;
    bool trace_ = false;   // 8.x 调试跟踪开关：为 true 时向 stderr 输出每条指令轨迹

    uint8_t readByte() { return *ip++; }

    // 从已 PUSH 好实参的调用栈上建帧并跳进函数体，返回新的 ip。
    // 定义在类外（switch 的 case 之间放不了成员函数定义）。
    // 与 VMOptimized::enterFunction 同一套逻辑 —— 影子实现必须同步。
    // fnIdx 是 uint16_t（VERSION 7：字节码里的函数表下标是双字节）。
    uint8_t* enterFunction(uint16_t fnIdx, uint8_t argc, uint8_t dst);

    // ── 寄存器开窗（取代 savedRegs 全量快照）──────────────────────────────
    // 确保第 k 个窗口（0-based）存在；resize 会搬移数据，故重新定位 registers。
    void ensureWindow(size_t k) {
        size_t need = (k + 1) * static_cast<size_t>(WINDOW);
        if (reg_window.size() < need) {
            reg_window.resize(need, Value::fromNil());
            registers = reg_window.data() + reg_base;  // 扩容后必须重定位
        }
    }

    // 进帧：把已填好字段的 CallFrame 推入调用栈并切到本帧寄存器窗口。O(1)。
    // 与 VMOptimized::enterFrame 同构：只切窗口、不清拷贝。
    // 深度按「调用深度」算：主程序根占窗口 0，第一层调用占窗口 1
    // （VMOptimized 里 `frames.size()+1`，理由见 EkoFrame 注释）。
    void pushFrame(CallFrame& frame) {
        size_t depth = frames.size() + 1;
        frame.reg_base = depth * static_cast<size_t>(WINDOW);
        frame.caller_reg_base = reg_base;   // 切换前记录调用者窗口
        ensureWindow(depth);
        reg_base = frame.reg_base;
        registers = reg_window.data() + reg_base;
        // 新帧窗口清零：语义与旧 `std::fill(registers, ..., nil)` 完全一致。
        Value nil = Value::fromNil();
        std::fill(reg_window.begin() + reg_base,
                  reg_window.begin() + reg_base + WINDOW, nil);
        frames.push_back(frame);
    }

    // 出帧：切回调用者窗口基址。O(1)，与 VMOptimized::leaveFrameBase 同构。
    void leaveFrame(size_t base) {
        ensureWindow(base / static_cast<size_t>(WINDOW));
        reg_base = base;
        registers = reg_window.data() + reg_base;
    }

    uint16_t readShort() {
        uint16_t val = *ip++;
        val |= (*ip++) << 8;
        return val;
    }

    void printValue(const Value& val);
    std::string valueToString(const Value& val);

public:
    // GC 由调用方构造后移交进来（Interpreter::initVM 按 gcOptions() 选实现，
    // 见 doc/m1e-wire-vm-to-igc.md §步骤2）。本文件因此不含选实现的分支。
    // 刻意不给默认参数：留一个 VM() 等于留一条「忘了传 GC」的路，而那条路的
    // 失败现场要到第一次 collect() 才出现，离犯错处几百行远。
    explicit VM(std::unique_ptr<IGC> g);
    ~VM();

    void load(const uint8_t* code, size_t size);
    void load(const std::vector<uint8_t>& code);

    int run();
    void stop();

    bool hasError() const { return !error_message.empty(); }
    const std::string& getErrorMessage() const { return error_message; }

    void adoptOnce(Object* o);

    void addConstant(const Value& val);
    void setFunctions(const std::vector<VMBase::FunctionEntry>& fns) override { function_table = fns; }
    void setMethodTable(const std::unordered_map<std::string, uint16_t>& t) override { method_table = t; }
    size_t addFunctions(const std::vector<VMBase::FunctionEntry>& fns) override;
    void setGlobal(const std::string& name, const Value& val);
    Value getGlobal(const std::string& name);
    std::vector<std::string> getGlobalNames() const override;

    Value getRegister(uint8_t reg) const { return registers[reg]; }
    void setRegister(uint8_t reg, const Value& val) { registers[reg] = val; }

    // 返回 IGC&。改之前返回 HeapGC&（具体类型引用）——那是漏点：即使成员
    // 换成了接口指针，返回值仍会把具体实现顺着 getGC() 泄回给调用方。
    // 理由与 VMOptimized.hpp 的同名函数一字不差（两个文件必须一致）。
    //
    // 取地址得到 IGC*：Interpreter.hpp:807 的 `&vmPtr->getGC()` 因此从
    // 那个旧别名指针变成 IGC*，那一句本轮已跟着改。
    IGC& getGC() { return *gc_; }
    const IGC& getGC() const { return *gc_; }

    // 8.5 内存上限透传
    void setMaxHeap(size_t maxBytes) { gc_->setMaxHeap(maxBytes); }

    // 8.x 调试跟踪开关：开启后向 stderr 输出每条指令轨迹
    void setTrace(bool on) { trace_ = on; }
};

inline VM::VM(std::unique_ptr<IGC> g)
    : gc_(std::move(g))
    , ip(nullptr)
    , bytecode(nullptr)
    , bytecode_size(0)
    , running(false) {
    if (!gc_) throw std::invalid_argument("VM: GC 实例为 nullptr");
    // 根窗口（主程序窗口 0）先占位并清零，registers 指向它。
    // 不再用 addRootRange 注册「固定寄存器数组」：reg_window 是 std::vector，
    // 进帧/出帧会扩容搬移，固定注册会指向旧内存（见 core/IGC.hpp 的根注册说明）。
    // 改为在下方 root tracer 里遍历 reg_window 标记，与 VMOptimized 同构。
    reg_window.assign(WINDOW, Value::fromNil());
    registers = reg_window.data();
    //
    // ── 本回调依赖的 GC 契约（规格书 §5.3 耦合 1）────────────
    //
    // 与 VMOptimized.hpp 里那个回调是**同一条契约**，一字不差地成立：
    // 这里只用最弱的那一条 —— markValue 保证「val 及其可达对象被标记」，
    // 可重复调用、可任意时机调用；**何时排空标记栈是 GC 自己的事**。
    //
    // 明确不依赖：「每次 markValue 立刻把工作栈排空」。契约权威写在
    // core/IGC.hpp 的 IGC::markValue 声明处（那里写的是**解法 A**：只入标记，
    // 传递闭包由 collect() 末尾统一收敛）。这里不复述契约，免得两份文档
    // 各写一遍、各自漂移 —— 改契约请改 IGC.hpp。
    //
    // ⚠ 现状与契约**不一致**，如实记下，别当成已修好：
    //     core/HeapGC.hpp:324 的 markValue() 里 drainMark() 还在，
    //     注释自己标着「按解法 B 保留到语义说明里，**需要删**」。
    //   也就是说：**文档是 A，实现还是 B**。HeapGC.hpp 归 GC 那条线所有，
    //   本任务没动它。好消息是 B 是比契约**更强**的行为（多排空一次，
    //   不会漏标），所以不违反契约、也不影响正确性。
    //   build/gcmark/compare.py 实测过：删掉它、真正切到 A，93 个用例
    //   92 个逐字节相同、1 个并发顺序抖动、0 个分歧。
    //
    // 两条调用侧约束（与 IGC.hpp 的契约配套）：
    //   1. 只调 markValue，不调 collect()/drainMark，不读任何对象的 marked 位；
    //   2. 本循环内不得触发 GC 分配 —— 一次 collect() 会让标记阶段重来，
    //      已入队未展开的标记会被丢弃（漏标 -> use-after-free）。
    //      靠结构保证：本文件所有 markValue 调用点都在这个回调内，
    //      而回调只会被 collect() 的根遍历调用。
    //
    // 参数类型用 IGC&（接口）而非具体类别名：
    // 这是耦合 1 的最后一环 —— 回调只依赖接口，换任何 GC 实现都不用改这里。
    // 副作用是 vm/GC.hpp 里那个旧名→HeapGC 兼容别名在本文件已无用处
    // （test/gc_stress.cpp 仍在用，等它迁完即可删除整个 shim）。
    gc_->setRootTracer([this](IGC& g) {
        for (auto& kv : globals) g.markValue(kv.second);
        for (Value& v : call_stack) g.markValue(v);
        for (Value& v : constants) g.markValue(v);
        // 寄存器堆：所有活跃帧的窗口都在 reg_window 里（含主程序窗口 0）。
        // 取代旧实现逐个扫描 frames[].savedRegs —— 开窗后调用者的值一直在
        // reg_window 里没被动过，整窗标记即可覆盖（inactive 窗口多标无害）。
        //
        // 约束：只调 markValue，不调 drainMark/collect、不读 marked 标记位，
        // 且本循环内不得触发 GC 分配（漏标 -> use-after-free，见上方说明）。
        for (Value& v : reg_window) g.markValue(v);
    });
}

inline VM::~VM() {
    if (bytecode) {
        delete[] bytecode;
    }
}

inline void VM::load(const uint8_t* code, size_t size) {
    if (bytecode) {
        delete[] bytecode;
    }
    bytecode_size = size;
    bytecode = new uint8_t[size];
    std::memcpy(bytecode, code, size);
    ip = bytecode;
}

inline void VM::load(const std::vector<uint8_t>& code) {
    load(code.data(), code.size());
}

// M1-E 步骤 3：VM 侧唯一一处「把对象交给 GC」的入口（与 VMOptimized.hpp 的
// adoptOnce 同构 —— 两个文件必须一致，技术债 #2 的教训）。
//
// 改之前这里散着 2 个直接调注册原语的调用点，其中**只有 setGlobal 带**「已挂链」
// 判断，addConstant 没有。正确性靠人记。现在两个调用点都走这里，
// 重复递交在递交前被挡住（next != nullptr ⇒ 已挂链，注册原语头插所以判据成立）。
//
// ⚠ 残留漏洞如实标注：判据看不见链表头，「该 GC 注册的第一个对象」的重复递交
//   查不出来；彻底堵死要改 core/HeapGC.hpp 的注册原语（不在本轮权限内）。
//   详见 doc/m1e-wire-vm-to-igc.md §步骤3 与 core/ObjectFactory.hpp:75-78。
inline void VM::adoptOnce(Object* o) {
    if (!o) return;
    if (o->next != nullptr) return;   // 已挂链
    gc_->adoptObject(o);
}

inline void VM::addConstant(const Value& val) {
    // 8.3 常量中的对象（如字符串字面量）必须在进入常量表时接入 GC 链，
    // 否则 GC 回收运行期字符串后会因常量表引用悬空指针而崩溃。
    if (val.isObject() && val.getObject()) {
        adoptOnce(static_cast<Object*>(val.getObject()));
    }
    constants.push_back(val);
}

inline void VM::setGlobal(const std::string& name, const Value& val) {
    if (val.isObject() && val.getObject()) {
        // 「仅递交尚未链入 GC 的对象」这条判据搬进 adoptOnce 了。
        adoptOnce(static_cast<Object*>(val.getObject()));
    }
    globals[name] = val;
}

inline size_t VM::addFunctions(const std::vector<VMBase::FunctionEntry>& fns) {
    size_t offset = function_table.size();
    function_table.insert(function_table.end(), fns.begin(), fns.end());
    return offset;
}

inline Value VM::getGlobal(const std::string& name) {
    auto it = globals.find(name);
    if (it != globals.end()) return it->second;
    return Value::fromNil();
}

inline std::vector<std::string> VM::getGlobalNames() const {
    std::vector<std::string> names;
    names.reserve(globals.size());
    for (const auto& kv : globals) names.push_back(kv.first);
    return names;
}

inline void VM::printValue(const Value& val) {
    if (val.isNil()) {
        std::cout << "nil";
    } else if (val.isBool()) {
        std::cout << (val.getBool() ? "true" : "false");
    } else if (val.isInt()) {
        std::cout << val.getInt();
    } else if (val.isFloat()) {
        std::cout << formatNumber(val.getFloat());
    } else if (val.isObject()) {
        Object* obj = static_cast<Object*>(val.getObject());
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
        } else {
            std::cout << "<object>";
        }
    }
}

inline std::string VM::valueToString(const Value& val) {
    if (val.isNil()) {
        return "nil";
    } else if (val.isBool()) {
        return val.getBool() ? "true" : "false";
    } else if (val.isInt()) {
        return std::to_string(val.getInt());
    } else if (val.isFloat()) {
        return formatNumber(val.getFloat());
    } else if (val.isObject()) {
        Object* obj = static_cast<Object*>(val.getObject());
        if (obj->type == ObjectType::STRING) {
            return std::string(static_cast<StringObject*>(obj)->c_str());
        } else if (obj->type == ObjectType::ARRAY) {
            ArrayObject* arr = static_cast<ArrayObject*>(obj);
            std::string s = "[";
            for (uint32_t i = 0; i < arr->length; ++i) {
                if (i > 0) s += ", ";
                s += valueToString(arr->get(i));
            }
            s += "]";
            return s;
        }
        return "<object>";
    }
    return "";
}

inline void VM::stop() {
    running = false;
}

inline int VM::run() {
    running = true;
    error_message.clear();

    try {
    while (running) {
        uint8_t op = readByte();

        switch (op) {
            case OP_NOP:
                break;

            case OP_LOAD_CONST: {
                uint8_t dst = readByte();
                uint16_t idx = readShort();
                registers[dst] = constants[idx];
                break;
            }

            case OP_LOAD_GLOBAL: {
                uint8_t dst = readByte();
                uint16_t nameIdx = readShort();
                StringObject* name = static_cast<StringObject*>(
                    constants[nameIdx].getObject());
                registers[dst] = globals[name->str()];
                break;
            }

            case OP_STORE_GLOBAL: {
                uint8_t src = readByte();
                uint16_t nameIdx = readShort();
                StringObject* name = static_cast<StringObject*>(
                    constants[nameIdx].getObject());
                globals[name->str()] = registers[src];
                break;
            }

            case OP_MOVE: {
                uint8_t dst = readByte();
                uint8_t src = readByte();
                registers[dst] = registers[src];
                break;
            }

            case OP_ADD_INT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                if (registers[a].isFloat() || registers[b].isFloat()) {
                    registers[dst] = Value::fromFloat(
                        toFloat(registers[a]) + toFloat(registers[b]));
                } else {
                    registers[dst] = Value::fromInt(
                        registers[a].getInt() + registers[b].getInt());
                }
                break;
            }

            case OP_SUB_INT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                if (registers[a].isFloat() || registers[b].isFloat()) {
                    registers[dst] = Value::fromFloat(
                        toFloat(registers[a]) - toFloat(registers[b]));
                } else {
                    registers[dst] = Value::fromInt(
                        registers[a].getInt() - registers[b].getInt());
                }
                break;
            }

            case OP_MUL_INT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                if (registers[a].isFloat() || registers[b].isFloat()) {
                    registers[dst] = Value::fromFloat(
                        toFloat(registers[a]) * toFloat(registers[b]));
                } else {
                    registers[dst] = Value::fromInt(
                        registers[a].getInt() * registers[b].getInt());
                }
                break;
            }

            case OP_DIV_INT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                if (registers[a].isFloat() || registers[b].isFloat()) {
                    double divisor = toFloat(registers[b]);
                    registers[dst] = Value::fromFloat(
                        divisor != 0.0 ? toFloat(registers[a]) / divisor : 0.0);
                } else {
                    int64_t divisor = registers[b].getInt();
                    if (divisor != 0) {
                        registers[dst] = Value::fromInt(
                            registers[a].getInt() / divisor);
                    } else {
                        registers[dst] = Value::fromInt(0);
                    }
                }
                break;
            }

            case OP_NEG_INT: {
                uint8_t dst = readByte();
                uint8_t src = readByte();
                // 类型分派：FLOAT 求负仍是 FLOAT（与 VMOptimized 一致）。
                // 原为 -getInt()，对 FLOAT 既截断又按整型读位模式。
                if (registers[src].isFloat()) {
                    registers[dst] = Value::fromFloat(-toFloat(registers[src]));
                } else {
                    registers[dst] = Value::fromInt(-registers[src].getInt());
                }
                break;
            }

            case OP_EQ: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                registers[dst] = Value::fromBool(
                    valuesEqual(registers[a], registers[b]));
                break;
            }

            case OP_NE: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                registers[dst] = Value::fromBool(
                    !valuesEqual(registers[a], registers[b]));
                break;
            }

            case OP_LT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                bool result = false;
                if (registers[a].isInt() && registers[b].isInt()) {
                    result = registers[a].getInt() < registers[b].getInt();
                } else {
                    result = toFloat(registers[a]) < toFloat(registers[b]);
                }
                registers[dst] = Value::fromBool(result);
                break;
            }

            case OP_LE: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                bool result = false;
                if (registers[a].isInt() && registers[b].isInt()) {
                    result = registers[a].getInt() <= registers[b].getInt();
                } else {
                    result = toFloat(registers[a]) <= toFloat(registers[b]);
                }
                registers[dst] = Value::fromBool(result);
                break;
            }

            case OP_GT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                bool result = false;
                if (registers[a].isInt() && registers[b].isInt()) {
                    result = registers[a].getInt() > registers[b].getInt();
                } else {
                    result = toFloat(registers[a]) > toFloat(registers[b]);
                }
                registers[dst] = Value::fromBool(result);
                break;
            }

            case OP_GE: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                bool result = false;
                if (registers[a].isInt() && registers[b].isInt()) {
                    result = registers[a].getInt() >= registers[b].getInt();
                } else {
                    result = toFloat(registers[a]) >= toFloat(registers[b]);
                }
                registers[dst] = Value::fromBool(result);
                break;
            }

            case OP_AND: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                registers[dst] = Value::fromBool(
                    registers[a].isTrue() && registers[b].isTrue());
                break;
            }

            case OP_OR: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                registers[dst] = Value::fromBool(
                    registers[a].isTrue() || registers[b].isTrue());
                break;
            }

            case OP_NOT: {
                uint8_t dst = readByte();
                uint8_t src = readByte();
                registers[dst] = Value::fromBool(!registers[src].isTrue());
                break;
            }

            case OP_JUMP: {
                uint16_t offset = readShort();
                ip = bytecode + offset;
                break;
            }

            case OP_JUMP_IF_TRUE: {
                uint8_t reg = readByte();
                uint16_t offset = readShort();
                if (registers[reg].isTrue()) {
                    ip = bytecode + offset;
                }
                break;
            }

            case OP_JUMP_IF_FALSE: {
                uint8_t reg = readByte();
                uint16_t offset = readShort();
                if (!registers[reg].isTrue()) {
                    ip = bytecode + offset;
                }
                break;
            }

            case OP_LOOP: {
                uint16_t offset = readShort();
                ip -= offset;
                break;
            }

            case OP_PRINT: {
                uint8_t src = readByte();
                printValue(registers[src]);
                std::cout << std::endl;
                break;
            }

            // print 的非末位实参：值 + 一个空格，不换行（与 VMOptimized 一致）。
            case OP_PRINT_ARG: {
                uint8_t src = readByte();
                printValue(registers[src]);
                std::cout << ' ';
                break;
            }

            case OP_PUSH: {
                uint8_t src = readByte();
                call_stack.push_back(registers[src]);
                break;
            }

            case OP_POP: {
                if (!call_stack.empty()) call_stack.pop_back();
                break;
            }

            case OP_LOAD_LOCAL: {
                uint8_t dst = readByte();
                uint8_t slot = readByte();
                registers[dst] = call_stack[frames.back().frame_pointer + slot];
                break;
            }

            case OP_STORE_LOCAL: {
                uint8_t src = readByte();
                uint8_t slot = readByte();
                call_stack[frames.back().frame_pointer + slot] = registers[src];
                break;
            }

            case OP_CALL: {
                uint8_t dst = readByte();
                // VERSION 7：函数表下标是**双字节**（发射端
                // Compiler::emitFnIdx，小端）。这里必须与 VMOptimized 的
                // op_call 逐字同步 —— 影子实现漏改一处，两条路径会给出
                // 不同的答案，且只在切 VM 时才暴露。
                uint16_t fnIdx = readShort();
                uint8_t argc = readByte();

                if (fnIdx >= function_table.size()) {
        error_message = "运行期错误: 要调用的函数不存在（函数索引 " + std::to_string(fnIdx) + "）";
                    running = false;
                    break;
                }
                const VMBase::FunctionEntry& fn = function_table[fnIdx];

                // 9.2 调用点内联缓存：arity 命中时省去重复校验开销。
                if (call_cache.isHit(reinterpret_cast<FunctionObject*>(
                        static_cast<uintptr_t>(fnIdx) + 1))) {
                    // 单态热路径：仅做 arity 一致性确认
                    if (call_cache.cached_arity != argc) {
                        error_message = "运行期错误: 传给函数的实参个数不对：需要 " + std::to_string((int)call_cache.cached_arity) + "，实际 " + std::to_string((int)argc) + "。";
                        running = false;
                        break;
                    }
                } else {
                    // 首次或目标切换：记录目标函数与 arity
                    call_cache.set(reinterpret_cast<FunctionObject*>(
                        static_cast<uintptr_t>(fnIdx) + 1), argc);
                }

                // 调用帧：返回地址 + 当前栈顶（即第一个实参的基地址）
                CallFrame frame;
                frame.return_ip = ip;
                frame.frame_pointer = call_stack.size() - argc;
                frame.dst_reg = dst;
                frame.nlocals = fn.nlocals;

                // 为形参以外的局部槽预填 nil，使局部区大小为 nlocals
                for (uint8_t i = argc; i < fn.nlocals; ++i) {
                    call_stack.push_back(Value::fromNil());
                }

                // 进帧：切到本帧自己的寄存器窗口（O(1)，无 256 值拷贝）。
                // 调用者的窗口原样留在 reg_window 里，返回时只切回指针，
                // 因此不再需要 savedRegs 全量快照/恢复（修复 #7）。
                pushFrame(frame);
                if (frames.size() > MAX_FRAMES) {
        if (trace_) {
                    error_message = "运行期错误: 调用栈溢出";
                    running = false;
        }
                    break;
                }

                ip = bytecode + fn.entry;
                break;
            }

            case OP_RETURN: {
                uint8_t src = readByte();
                Value ret = registers[src];

                if (frames.empty()) {
                    // 顶层 return（或函数体末尾隐含 return）：结束程序
                    registers[0] = ret;
                    running = false;
                    break;
                }

                CallFrame frame = frames.back();
                frames.pop_back();

                // 弹出本帧的全部局部槽（含实参），恢复调用者栈顶。
                // 防御：若 frame_pointer 因调用约定边界问题超出当前栈大小（无符号下溢），
                // 直接清空调用栈，避免 vector::_M_default_append 终止进程。
                if (frame.frame_pointer <= call_stack.size()) {
                    call_stack.resize(frame.frame_pointer);
                } else {
                    call_stack.clear();
                }

                // 出帧：切回调用者窗口（O(1)；调用者的值一直在寄存器堆里没被动过），
                // 再把返回值写入目标寄存器。取代旧版 256 值 copy-back（修复 #7）。
                leaveFrame(frame.caller_reg_base);
                registers[frame.dst_reg] = ret;
                ip = frame.return_ip;
                break;
            }

            case OP_CALL_VALUE: {
                uint8_t dst = readByte();
                uint8_t funcReg = readByte();
                uint8_t argc = readByte();

                // 从寄存器读取 function_table 索引（整数值）
                // 与 VMOptimized::op_call_value 同：按 uint16_t 取，并显式挡掉
                // 越界整数（直接 cast 会让负数绕成 65535）。
                uint16_t fnIdx = 0;
                if (registers[funcReg].isInt()) {
                    const int64_t raw = registers[funcReg].getInt();
                    fnIdx = (raw >= 0 && raw <= 0xFFFF)
                                ? static_cast<uint16_t>(raw)
                                : static_cast<uint16_t>(-1);
                } else {
                    error_message = "运行期错误: 试图调用一个不是函数的值";
                    running = false;
                    break;
                }

                if (fnIdx >= function_table.size()) {
                    error_message = "运行期错误: 函数索引 " + std::to_string((int)fnIdx);
                    running = false;
                    break;
                }
                const VMBase::FunctionEntry& fn = function_table[fnIdx];

                CallFrame frame;
                frame.return_ip = ip;
                frame.frame_pointer = call_stack.size() - argc;
                frame.dst_reg = dst;
                frame.nlocals = fn.nlocals;

                for (uint8_t i = argc; i < fn.nlocals; ++i) {
                    call_stack.push_back(Value::fromNil());
                }

                // 进帧：切到本帧自己的寄存器窗口（O(1），见 pushFrame）。
                pushFrame(frame);
                if (frames.size() > MAX_FRAMES) {
                    error_message = "运行期错误: 调用栈溢出";
                    running = false;
                    break;
                }

                ip = bytecode + fn.entry;
                break;
            }

            case OP_MOD_INT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                if (registers[a].isFloat() || registers[b].isFloat()) {
                    double d = toFloat(registers[b]);
                    registers[dst] = Value::fromFloat(
                        d != 0.0 ? std::fmod(toFloat(registers[a]), d) : 0.0);
                } else {
                    int64_t divisor = registers[b].getInt();
                    registers[dst] = Value::fromInt(
                        divisor != 0 ? registers[a].getInt() % divisor : 0);
                }
                break;
            }

            case OP_NEW_OBJECT: {
                uint8_t dst = readByte();
                MapObject* obj = MapObject::create(16, gc_.get());
                registers[dst] = Value::fromObject(static_cast<void*>(obj));
                break;
            }

            case OP_GET_FIELD: {
                uint8_t dst = readByte();
                uint8_t objReg = readByte();
                uint16_t nameIdx = readShort();
                Value val = registers[objReg];
                if (val.isObject()) {
                    Object* obj = static_cast<Object*>(val.getObject());
                    if (obj->type == ObjectType::MAP) {
                        StringObject* key = static_cast<StringObject*>(
                            constants[nameIdx].getObject());
                        // 9.1 字段访问走内联缓存：单态时直接命中缓存偏移
                        Value* found = field_cache.getProperty(obj, key->c_str());
                        registers[dst] = found ? *found : Value::fromNil();
                        break;
                    }
                }
                registers[dst] = Value::fromNil();
                break;
            }

            case OP_SET_FIELD: {
                uint8_t objReg = readByte();
                uint16_t nameIdx = readShort();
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
                break;
            }

            case OP_NEW_ARRAY: {
                uint8_t dst = readByte();
                uint8_t capReg = readByte();
                int64_t cap = registers[capReg].getInt();
                if (cap < 0) cap = 0;
                ArrayObject* obj = ArrayObject::create(
                    static_cast<uint32_t>(cap), gc_.get());
                registers[dst] = Value::fromObject(static_cast<void*>(obj));
                break;
            }

            case OP_GET_ELEM: {
                uint8_t dst = readByte();
                uint8_t arrReg = readByte();
                uint8_t idxReg = readByte();
                Value val = registers[arrReg];
                if (val.isObject()) {
                    Object* obj = static_cast<Object*>(val.getObject());
                    if (obj->type == ObjectType::ARRAY) {
                        int64_t idx = registers[idxReg].getInt();
                        registers[dst] = static_cast<ArrayObject*>(obj)->get(
                            static_cast<uint32_t>(idx));
                        break;
                    }
                    if (obj->type == ObjectType::STRING) {
                        // 与 VMOptimized 的 op_get_elem 保持一致：按字节下标取
                        // 完整 UTF-8 码点（续字节位置/越界返回 nil）。
                        StringObject* str = static_cast<StringObject*>(obj);
                        int64_t idx = static_cast<int64_t>(toFloat(registers[idxReg]));
                        int64_t n = 0;
                        if (idx >= 0 && idx < static_cast<int64_t>(str->length)) {
                            n = StringObject::seqLenAt(str->chars, str->length,
                                                       static_cast<uint32_t>(idx));
                        }
                        if (n > 0) {
                            registers[dst] = Value::fromObject(
                                StringObject::create(str->chars + idx,
                                                     static_cast<uint32_t>(n), gc_.get()));
                        } else {
                            registers[dst] = Value::fromNil();
                        }
                        break;
                    }
                    if (obj->type == ObjectType::MAP) {
                        // map 走「计算出来的 key」：与 VMOptimized 的 op_get_elem
                        // MAP 分支保持一致。编译器只把字符串字面量当 map key
                        // （OP_GET_FIELD），变量 key 会落到本指令，
                        // 没有这个分支就一律 nil。详见 VMOptimized 同处注释。
                        // 用 find（只查不建）—— getSlot 会建槽插入 nil，
                        // 那会让「读」操作改变 len 和 has。
                        MapObject* m = static_cast<MapObject*>(obj);
                        std::string key = valueToString(registers[idxReg]);
                        const Value* slot = m->find(key.c_str());
                        registers[dst] = slot ? *slot : Value::fromNil();
                        break;
                    }
                }
                registers[dst] = Value::fromNil();
                break;
            }

            case OP_SET_ELEM: {
                uint8_t arrReg = readByte();
                uint8_t idxReg = readByte();
                uint8_t valReg = readByte();
                Value val = registers[arrReg];
                if (val.isObject()) {
                    Object* obj = static_cast<Object*>(val.getObject());
                    if (obj->type == ObjectType::ARRAY) {
                        // 与 VMOptimized 的 op_set_elem 保持一致：越界下标改为
                        // 原地扩容（ArrayObject 预留了 length*2+4 的余量），
                        // 余量不够时才换新对象并写回 arrReg。
                        int64_t idx = static_cast<int64_t>(toFloat(registers[idxReg]));
                        ArrayObject* arr = static_cast<ArrayObject*>(obj);
                        if (idx >= 0) {
                            uint32_t u = static_cast<uint32_t>(idx);
                            if (!arr->set(u, registers[valReg])) {
                                ArrayObject* grown = ArrayObject::create(u + 1, gc_.get());
                                for (uint32_t i = 0; i < arr->length; ++i) {
                                    grown->set(i, arr->get(i));
                                }
                                grown->set(u, registers[valReg]);
                                registers[arrReg] = Value::fromObject(static_cast<void*>(grown));
                            }
                        }
                    }
                    if (obj->type == ObjectType::MAP) {
                        // map 走「计算出来的 key」：与 VMOptimized 的 op_set_elem
                        // MAP 分支保持一致。`m[k] = v`（k 是变量）会落到本指令，
                        // 没有这个分支就静默丢弃写入。
                        // getSlot 是非 const 版，key 不存在时建槽并插入。
                        MapObject* m = static_cast<MapObject*>(obj);
                        std::string key = valueToString(registers[idxReg]);
                        *m->getSlot(key.c_str()) = registers[valReg];
                    }
                }
                break;
            }

            case OP_LEN: {
                uint8_t dst = readByte();
                uint8_t objReg = readByte();
                Value val = registers[objReg];
                if (val.isObject()) {
                    Object* obj = static_cast<Object*>(val.getObject());
                    if (obj->type == ObjectType::ARRAY) {
                        // length 才是逻辑长度；capacity 含预分配余量
                        registers[dst] = Value::fromInt(
                            static_cast<int64_t>(
                                static_cast<ArrayObject*>(obj)->length));
                    } else if (obj->type == ObjectType::MAP) {
                        // visibleCount：class 实例的 `__type` 是内建键，不计入
                        registers[dst] = Value::fromInt(
                            static_cast<int64_t>(
                                static_cast<MapObject*>(obj)->visibleCount()));
                    } else if (obj->type == ObjectType::STRING) {
                        registers[dst] = Value::fromInt(
                            static_cast<int64_t>(
                                static_cast<StringObject*>(obj)->length));
                    } else {
                        registers[dst] = Value::fromInt(0);
                    }
                } else {
                    registers[dst] = Value::fromInt(0);
                }
                break;
            }

            case OP_CAP: {
                // 与 VMOptimized 的 op_cap / native 的 eko_cap 同一套口径：
                // ARRAY 返回已分配槽位数（capacity），STRING 返回 length，
                // 其他（MAP/CHANNEL/非容器/nil）返回 0。
                uint8_t dst = readByte();
                uint8_t objReg = readByte();
                Value val = registers[objReg];
                if (val.isObject()) {
                    Object* obj = static_cast<Object*>(val.getObject());
                    if (obj->type == ObjectType::ARRAY) {
                        registers[dst] = Value::fromInt(
                            static_cast<int64_t>(
                                static_cast<ArrayObject*>(obj)->capacity));
                    } else if (obj->type == ObjectType::STRING) {
                        registers[dst] = Value::fromInt(
                            static_cast<int64_t>(
                                static_cast<StringObject*>(obj)->length));
                    } else {
                        registers[dst] = Value::fromInt(0);
                    }
                } else {
                    registers[dst] = Value::fromInt(0);
                }
                break;
            }

            case OP_INPUT: {
                uint8_t dst = readByte();
                std::string line;
                std::getline(std::cin, line);
                StringObject* obj = StringObject::create(line.c_str(), gc_.get());
                registers[dst] = Value::fromObject(static_cast<void*>(obj));
                break;
            }

            case OP_CONCAT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                std::string sa = valueToString(registers[a]);
                std::string sb = valueToString(registers[b]);
                StringObject* obj = StringObject::create((sa + sb).c_str(), gc_.get());
                registers[dst] = Value::fromObject(static_cast<void*>(obj));
                break;
            }

            case OP_INDEX: {
                uint8_t dst = readByte();
                uint8_t objReg = readByte();
                uint8_t idxReg = readByte();
                Value val = registers[objReg];
                if (val.isObject()) {
                    Object* obj = static_cast<Object*>(val.getObject());
                    if (obj->type == ObjectType::ARRAY) {
                        int64_t idx = registers[idxReg].getInt();
                        registers[dst] = static_cast<ArrayObject*>(obj)->get(
                            static_cast<uint32_t>(idx));
                        break;
                    }
                }
                registers[dst] = Value::fromNil();
                break;
            }

            case OP_HAS: { // 7.4 容器区分：map 是否含 key（与 nil 值区分）
                uint8_t dst = readByte();
                uint8_t mapReg = readByte();
                uint8_t keyReg = readByte();
                Value val = registers[mapReg];
                bool found = false;
                if (val.isObject()) {
                    Object* obj = static_cast<Object*>(val.getObject());
                    if (obj->type == ObjectType::MAP) {
                        std::string key = valueToString(registers[keyReg]);
                        found = static_cast<MapObject*>(obj)->has(key.c_str());
                    }
                }
                registers[dst] = Value::fromBool(found);
                break;
            }

            case OP_MAP_DELETE: { // delete(m, k)：真摘链，dst 拿到是否删掉
                // 与 VMOptimized 的 op_map_delete 保持一致。
                uint8_t dst = readByte();
                uint8_t mapReg = readByte();
                uint8_t keyReg = readByte();
                Value val = registers[mapReg];
                bool removed = false;
                if (val.isObject()) {
                    Object* obj = static_cast<Object*>(val.getObject());
                    if (obj->type == ObjectType::MAP) {
                        std::string key = valueToString(registers[keyReg]);
                        removed = static_cast<MapObject*>(obj)->remove(key.c_str());
                    }
                }
                registers[dst] = Value::fromBool(removed);
                break;
            }

            case OP_MAKE_TYPE: { // 造 class 实例：空 map + 保留键 `__type`
                uint8_t dst = readByte();
                uint16_t nameIdx = readShort();
                MapObject* obj = MapObject::create(4, gc_.get());
                obj->set("__type", constants[nameIdx]);
                registers[dst] = Value::fromObject(static_cast<void*>(obj));
                break;
            }

            case OP_METHOD_CALL: { // 运行期按接收者类型分派（见 VMOptimized::op_method_call）
                uint8_t dst = readByte();
                uint8_t recvReg = readByte();
                uint16_t nameIdx = readShort();
                uint8_t argc = readByte();

                std::string tag = dispatchTypeTag(registers[recvReg]);
                std::string methodName;
                {
                    Object* so = static_cast<Object*>(constants[nameIdx].getObject());
                    if (so && so->type == ObjectType::STRING) {
                        methodName = static_cast<StringObject*>(so)->c_str();
                    }
                }
                auto mit = method_table.find(tag + "::" + methodName);
                if (mit == method_table.end()) {
                    // 兜底：模块命名空间（`math.add` 存的是函数下标）。
                    // 见 VMOptimized::op_method_call 里同一处的理由。
                    bool handled = false;
                    if (registers[recvReg].isObject()) {
                        Object* robj =
                            static_cast<Object*>(registers[recvReg].getObject());
                        if (robj && robj->type == ObjectType::MAP) {
                            const Value* slot = static_cast<const MapObject*>(robj)
                                                    ->find(methodName.c_str());
                            if (slot && slot->isInt()) {
                                uint8_t modIdx = static_cast<uint8_t>(slot->getInt());
                                if (modIdx < function_table.size()) {
                                    // 接收者在实参**下面**（栈底那侧），
                                    // pop_back() 摘的是最后一个实参。
                                    call_stack.erase(call_stack.begin() +
                                                     (call_stack.size() - argc - 1));
                                    uint8_t* nip = enterFunction(modIdx, argc, dst);
                                    if (!running) break;
                                    ip = nip;
                                    handled = true;
                                }
                            }
                        }
                    }
                    if (handled) break;
                    error_message = "运行期错误: 方法 '" + methodName + "'（类型 " + tag + "）未找到";
                    running = false;
                    break;
                }
                // 函数下标来自 method_table，位宽与表一致（uint16_t，VERSION 7）。
                // 与 VMOptimized::op_method_call 同步。
                uint16_t fnIdx = mit->second;
                if (fnIdx >= function_table.size()) {
                    error_message = "运行期错误: 方法索引无效（函数索引 " + std::to_string((int)fnIdx) + "）";
                    running = false;
                    break;
                }
                const VMBase::FunctionEntry& fn = function_table[fnIdx];
                if (fn.arity != argc + 1) {
                    error_message = "运行期错误: 方法 '" + methodName + "'（类型 " + tag + "）参数个数不对：需要 " + std::to_string((int)fn.arity) + "，实际 " + std::to_string((int)(argc + 1)) + "。";
                    running = false;
                    break;
                }

                ip = enterFunction(fnIdx, argc + 1, dst);
                if (!running) break;
                break;
            }

            case OP_HALT:
                running = false;
                break;

            default:
        if (trace_) {
                error_message = "运行期错误: 未知操作码 " + std::to_string((int)op);
                running = false;
        }
                break;
        }
    }
    } catch (const OutOfMemoryError& e) {
        // 8.2 受控 OOM：以受控错误结束，而非让 new 抛出 bad_alloc 崩溃。
        error_message = std::string("RE_RUNTIME: ") + e.what();
        running = false;
        return 1;
    } catch (const std::bad_alloc&) {
        error_message = "RE_RUNTIME: std::bad_alloc (out of memory)";
        running = false;
        return 1;
    }

    return 0;
}

// 建帧并跳转。与 VMOptimized::enterFunction 同一套逻辑（影子实现要同步）。
inline uint8_t* VM::enterFunction(uint16_t fnIdx, uint8_t argc, uint8_t dst) {
    const VMBase::FunctionEntry& fn = function_table[fnIdx];

    CallFrame frame;
    frame.return_ip = ip;
    frame.frame_pointer = call_stack.size() - argc;
    frame.dst_reg = dst;
    frame.nlocals = fn.nlocals;

    for (uint8_t i = argc; i < fn.nlocals; ++i) {
        call_stack.push_back(Value::fromNil());
    }

    // 进帧：切到本帧自己的寄存器窗口（O(1），见 pushFrame）。
    pushFrame(frame);
    if (frames.size() > MAX_FRAMES) {
        error_message = "运行期错误: 调用栈溢出";
        running = false;
        return 0;
    }
    return bytecode + fn.entry;
}

#endif
