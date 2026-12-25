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
    virtual void setGlobal(const std::string& name, const Value& val) = 0;
    virtual Value getGlobal(const std::string& name) = 0;
    virtual std::vector<std::string> getGlobalNames() const = 0;
    virtual int run() = 0;
    virtual void stop() = 0;
    virtual void setTrace(bool) {}   // 调试跟踪开关（默认空实现）
};

#endif
