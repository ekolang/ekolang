#ifndef VM_BASE_HPP
#define VM_BASE_HPP

#include "../core/Value.hpp"
#include "../core/Opcode.hpp"
#include "../core/Object.hpp"
#include <vector>
#include <unordered_map>
#include <string>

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
        uint8_t arity;
        uint8_t nlocals;
    };

    virtual ~VMBase() = default;
    virtual void load(const uint8_t* code, size_t size) = 0;
    virtual void load(const std::vector<uint8_t>& code) = 0;
    virtual void addConstant(const Value& val) = 0;
    virtual void setFunctions(const std::vector<FunctionEntry>& fns) = 0;
    virtual size_t addFunctions(const std::vector<FunctionEntry>& fns) = 0; // 追加函数表，返回起始索引
    // 方法分派表：`ClassName::method` -> 函数表下标。由编译器在编译期建好，
    // 运行期按接收者的类型标签查。空表 = 本模块没有方法（普通程序不受影响）。
    virtual void setMethodTable(const std::unordered_map<std::string, uint8_t>& t) = 0;
    virtual void setGlobal(const std::string& name, const Value& val) = 0;
    virtual Value getGlobal(const std::string& name) = 0;
    virtual std::vector<std::string> getGlobalNames() const = 0;
    virtual int run() = 0;
    virtual void stop() = 0;
    virtual void setTrace(bool) {}   // 调试跟踪开关（默认空实现）
};

#endif
