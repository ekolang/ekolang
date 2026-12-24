#ifndef VM_BASE_HPP
#define VM_BASE_HPP

#include "../core/Value.hpp"
#include "../core/Opcode.hpp"
#include "../core/Object.hpp"
#include "../bytecode/LineRun.hpp"
#include <vector>
#include <unordered_map>
#include <string>
#include <utility>

class VMBase {
public:
    // 函数表条目（5.2）：entry=首条指令偏移，arity=形参个数，nlocals=局部槽数
    struct FunctionEntry {
        // 函数体在字节码里的起点。
        //
        // 曾经是 uint8_t，于是任何字节码超过 255 字节的程序，函数入口偏移都会
        // 静默回绕（实测 20 个 13 字节的小函数就能凑到 403 字节，第 21 个函数
        // 的入口变成 (250+13) mod 256 == 7，跳到别的函数体里执行）。这让语言
        // 基本只能写「不超过 255 字节的玩具程序」。
        //
        // 拓宽到 uint16_t 是安全的：entry 只存在于函数表里，从不作为操作数
        // 编码进字节码流，所以指令编码和每条指令的长度都不变，OP_CALL 那边
        // 的 `ip = bytecode + fn.entry` 也自动变对。字节码文件格式随之从
        // VERSION 1 升到 2（entry 字段由 1 字节变 2 字节），旧缓存被作废。
        uint16_t entry;
        // arity / nlocals **保持 uint8_t**，理由见下方注释（2026-10-17 复核）。
        //
        // 为什么这两个不跟着 entry 一起拓宽：它们不是「索引空间的大小」，
        // 而是「单个函数自身的规模」，且下界被寄存器数硬顶住：
        //   · arity 是形参个数，而形参各占一个局部槽（scope.locals 是
        //     `unordered_map<string, uint8_t>`，槽号本身就是单字节）；
        //   · nlocals 是局部槽数，VM 侧 MAX_REGISTERS = 256，且 op_closure /
        //     OP_LOAD_LOCAL / OP_STORE_LOCAL 的槽操作数全是单字节。
        // 也就是说 255 不是这里的**选择**，而是整个局部槽体系的**天花板**：
        // 单函数想有第 256 个局部量，先撞的是寄存器溢出，不是 arity 截断。
        // 把这两个字段拓宽到 uint16_t 会让缓存格式（BytecodeFile 里的
        // ARITY(1) NLOCALS(1)）与运行期局部槽机制一起改，牵连十几处却换不来
        // 任何可达的规模 —— 真正的天花板是 255 个局部槽，抬高字段位宽不会
        // 抬高它。函数表**下标**才是规模问题（可以有很多个函数），那个已经
        // 在 2026-10-17 拓宽成 uint16_t 了。
        //
        // 反过来说：如果哪天真要让单函数有 >255 个局部量，那是一次「局部槽
        // 操作数全部拓宽」的独立改动，不能靠改这两个字段蒙混过关 —— 改完
        // 这里而没改 OP_LOAD_LOCAL，读到的会是错的槽，且不报错。
        uint8_t arity;
        uint8_t nlocals;
        // 函数名。**纯诊断用**，不参与任何派发。
        //
        // 2026-10-05（M1 / G1）新增。此前 VMBase::FunctionEntry 完全没有名字，
        // 于是 `print(s["run"])` 只能打印 `<object>` —— 那个输出对
        // 「取到了一个绑定方法」和「取到了某个说不清是什么的对象」完全一样，
        // 阳性/阴性对照因此失效（一等函数值这块没法证伪）。
        //
        // 为什么加字段**不用**动缓存格式版本：BytecodeFile::FunctionInfo 早就有
        // `std::string name` 且本来就在序列化里（BytecodeFile.hpp 的
        // deriveMethodTable 就靠它反推方法表）。以前是 Interpreter 建
        // FunctionEntry 时把名字**丢掉了**。所以这里只是把已有信息带过河。
        std::string name;
    };

    virtual ~VMBase() = default;

    // 运行期行号表（VERSION 13）：(pc, line, column)，按 pc 升序。
    // 只在错误路径查表，不在热循环。
    std::vector<LineRun> line_runs;
    void setLineRuns(std::vector<LineRun> runs) {
        line_runs = std::move(runs);
    }
    // pc 落在 [start_pc, 下一条) 的那一项；没有则 nullptr。
    const LineRun* runForPc(size_t pc) const {
        const LineRun* hit = nullptr;
        for (const auto& r : line_runs) {
            if (r.pc > pc) break;
            hit = &r;
        }
        return hit;
    }
    // 出错时停在哪个 pc（子类覆盖）。默认 0 = 未知。
    virtual size_t errorPc() const { return 0; }

    virtual void load(const uint8_t* code, size_t size) = 0;
    virtual void load(const std::vector<uint8_t>& code) = 0;
    virtual void addConstant(const Value& val) = 0;
    virtual void setFunctions(const std::vector<FunctionEntry>& fns) = 0;
    virtual size_t addFunctions(const std::vector<FunctionEntry>& fns) = 0; // 追加函数表，返回起始索引
    // 方法分派表：`ClassName::method` -> 函数表下标。由编译器在编译期建好，
    // 运行期按接收者的类型标签查。空表 = 本模块没有方法（普通程序不受影响）。
    //
    // 值类型必须是 uint16_t，与字节码里函数表下标的宽度（emitFnIdx / readShort）
    // 一致。OP_METHOD_CALL 的**操作数**里没有函数下标（只有方法名的常量下标），
    // 下标完全来自这张表 —— 所以这张表位宽错了不会导致取指错位，而是查表拿到
    // 一个被截断的下标、静默调到别的函数上，比错位更难查。
    virtual void setMethodTable(const std::unordered_map<std::string, uint16_t>& t) = 0;
    virtual void setGlobal(const std::string& name, const Value& val) = 0;
    virtual Value getGlobal(const std::string& name) = 0;
    virtual std::vector<std::string> getGlobalNames() const = 0;
    virtual int run() = 0;
    virtual void stop() = 0;
    virtual void setTrace(bool) {}   // 调试跟踪开关（默认空实现）
};

#endif
