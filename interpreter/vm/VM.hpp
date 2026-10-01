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

class VM : public VMBase {
public:
    struct CallFrame {
        uint8_t* return_ip;
        size_t frame_pointer;  // 参数在栈中的基地址（绝对索引，避免调用栈增长导致错位）
        uint8_t dst_reg;       // 调用点指定的返回值目标寄存器
        uint8_t nlocals;       // 该函数占用的局部槽数量
        struct ClosureObject* closure;
        std::vector<Value> savedRegs; // 调用者寄存器窗口快照（per-frame 寄存器，避免重入覆盖）
    };

    static constexpr int MAX_REGISTERS = 256;
    static constexpr int MAX_FRAMES = 64;
    static constexpr int MAX_STACK = 256;

private:
    Value registers[MAX_REGISTERS];
    uint8_t* ip;
    uint8_t* bytecode;
    size_t bytecode_size;

    std::vector<Value> constants;
    std::unordered_map<std::string, Value> globals;
    std::vector<CallFrame> frames;

    // 函数表与调用栈（5.2 / 5.3）
    std::vector<VMBase::FunctionEntry> function_table;
    // 方法分派表：`ClassName::method` -> 函数表下标。见 VMBase::setMethodTable。
    std::unordered_map<std::string, uint8_t> method_table;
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
    uint8_t* enterFunction(uint8_t fnIdx, uint8_t argc, uint8_t dst);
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
    void setMethodTable(const std::unordered_map<std::string, uint8_t>& t) override { method_table = t; }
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
    for (int i = 0; i < MAX_REGISTERS; ++i) {
        registers[i] = Value::fromNil();
    }
    // 8.1 将寄存器/调用栈/常量表注册为 GC 根，保证存活对象不被误回收。
    gc_->addRootRange(registers, MAX_REGISTERS);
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
        // 8.3 修复：每个调用帧的 savedRegs 保存了调用者的活动寄存器快照（含对象引用），
        // 但 OP_CALL 会清零当前寄存器窗口，所以调用期间这些对象只存活于 savedRegs。
        // 若不扫描 frames，调用方对象会被误回收（返回后 use-after-free 崩溃）。
        //
        // 约束：只调 markValue，不调 drainMark/collect、不读 marked 标记位，
        // 且本循环内不得触发 GC 分配（漏标 -> use-after-free，见上方说明）。
        for (auto& fr : frames) {
            for (Value& v : fr.savedRegs) g.markValue(v);
        }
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
                uint8_t idx = readByte();
                registers[dst] = constants[idx];
                break;
            }

            case OP_LOAD_GLOBAL: {
                uint8_t dst = readByte();
                uint8_t nameIdx = readByte();
                StringObject* name = static_cast<StringObject*>(
                    constants[nameIdx].getObject());
                registers[dst] = globals[name->str()];
                break;
            }

            case OP_STORE_GLOBAL: {
                uint8_t src = readByte();
                uint8_t nameIdx = readByte();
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

            case OP_ADD_FLOAT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                registers[dst] = Value::fromFloat(
                    toFloat(registers[a]) + toFloat(registers[b]));
                break;
            }

            case OP_SUB_FLOAT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                registers[dst] = Value::fromFloat(
                    toFloat(registers[a]) - toFloat(registers[b]));
                break;
            }

            case OP_MUL_FLOAT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                registers[dst] = Value::fromFloat(
                    toFloat(registers[a]) * toFloat(registers[b]));
                break;
            }

            case OP_DIV_FLOAT: {
                uint8_t dst = readByte();
                uint8_t a = readByte();
                uint8_t b = readByte();
                double divisor = toFloat(registers[b]);
                if (divisor != 0.0) {
                    registers[dst] = Value::fromFloat(
                        toFloat(registers[a]) / divisor);
                } else {
                    registers[dst] = Value::fromFloat(0.0);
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

            case OP_NEG_FLOAT: {
                uint8_t dst = readByte();
                uint8_t src = readByte();
                registers[dst] = Value::fromFloat(-toFloat(registers[src]));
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
                uint8_t fnIdx = readByte();
                uint8_t argc = readByte();

                if (fnIdx >= function_table.size()) {
        if (trace_) {
                    std::cerr << "OP_CALL: unknown function #" << (int)fnIdx << std::endl;
                    running = false;
        }
                    break;
                }
                const VMBase::FunctionEntry& fn = function_table[fnIdx];

                // 9.2 调用点内联缓存：arity 命中时省去重复校验开销。
                if (call_cache.isHit(reinterpret_cast<FunctionObject*>(
                        static_cast<uintptr_t>(fnIdx) + 1))) {
                    // 单态热路径：仅做 arity 一致性确认
                    if (call_cache.cached_arity != argc) {
        if (trace_) {
                        std::cerr << "OP_CALL: arity mismatch (expected "
                                  << (int)call_cache.cached_arity << ", got "
                                  << (int)argc << ")" << std::endl;
        }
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

                // per-frame 寄存器窗口：保存调用者活动寄存器，清零本帧，
                // 避免递归/嵌套调用重入时覆盖调用者的临时寄存器（修复函数调用结果错乱）
                frame.savedRegs.assign(registers, registers + MAX_REGISTERS);
                std::fill(registers, registers + MAX_REGISTERS, Value::fromNil());

                frames.push_back(frame);
                if (frames.size() > MAX_FRAMES) {
        if (trace_) {
                    std::cerr << "Call stack overflow" << std::endl;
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

                // 先恢复调用者寄存器窗口，再把返回值写入目标寄存器
                std::copy(frame.savedRegs.begin(), frame.savedRegs.end(), registers);
                registers[frame.dst_reg] = ret;
                ip = frame.return_ip;
                break;
            }

            case OP_CALL_VALUE: {
                uint8_t dst = readByte();
                uint8_t funcReg = readByte();
                uint8_t argc = readByte();

                // 从寄存器读取 function_table 索引（整数值）
                uint8_t fnIdx = 0;
                if (registers[funcReg].isInt()) {
                    fnIdx = static_cast<uint8_t>(registers[funcReg].getInt());
                } else {
                    if (trace_) std::cerr << "OP_CALL_VALUE: non-integer function index" << std::endl;
                    running = false;
                    break;
                }

                if (fnIdx >= function_table.size()) {
                    if (trace_) std::cerr << "OP_CALL_VALUE: unknown function #" << (int)fnIdx << std::endl;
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

                frame.savedRegs.assign(registers, registers + MAX_REGISTERS);
                std::fill(registers, registers + MAX_REGISTERS, Value::fromNil());

                frames.push_back(frame);
                if (frames.size() > MAX_FRAMES) {
                    if (trace_) std::cerr << "Call stack overflow" << std::endl;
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
                uint8_t nameIdx = readByte();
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
                uint8_t nameIdx = readByte();
                MapObject* obj = MapObject::create(4, gc_.get());
                obj->set("__type", constants[nameIdx]);
                registers[dst] = Value::fromObject(static_cast<void*>(obj));
                break;
            }

            case OP_METHOD_CALL: { // 运行期按接收者类型分派（见 VMOptimized::op_method_call）
                uint8_t dst = readByte();
                uint8_t recvReg = readByte();
                uint8_t nameIdx = readByte();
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
                    if (trace_) {
                        std::cerr << "no method '" << methodName << "' on type '"
                                  << tag << "'" << std::endl;
                    }
                    running = false;
                    break;
                }
                uint8_t fnIdx = mit->second;
                if (fnIdx >= function_table.size()) {
                    if (trace_) {
                        std::cerr << "OP_METHOD_CALL: bad function index #" << (int)fnIdx
                                  << std::endl;
                    }
                    running = false;
                    break;
                }
                const VMBase::FunctionEntry& fn = function_table[fnIdx];
                if (fn.arity != argc + 1) {
                    if (trace_) {
                        std::cerr << "method " << tag << "::" << methodName
                                  << " expects " << (int)fn.arity
                                  << " args (incl. receiver), got "
                                  << (int)(argc + 1) << std::endl;
                    }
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
                std::cerr << "Unknown opcode: " << static_cast<int>(op) << std::endl;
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
inline uint8_t* VM::enterFunction(uint8_t fnIdx, uint8_t argc, uint8_t dst) {
    const VMBase::FunctionEntry& fn = function_table[fnIdx];

    CallFrame frame;
    frame.return_ip = ip;
    frame.frame_pointer = call_stack.size() - argc;
    frame.dst_reg = dst;
    frame.nlocals = fn.nlocals;

    for (uint8_t i = argc; i < fn.nlocals; ++i) {
        call_stack.push_back(Value::fromNil());
    }

    frame.savedRegs.assign(registers, registers + MAX_REGISTERS);
    std::fill(registers, registers + MAX_REGISTERS, Value::fromNil());

    frames.push_back(frame);
    if (frames.size() > MAX_FRAMES) {
        if (trace_) std::cerr << "Call stack overflow" << std::endl;
        running = false;
        return 0;
    }
    return bytecode + fn.entry;
}

#endif
