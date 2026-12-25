#ifndef VM_OPTIMIZED_HPP
#define VM_OPTIMIZED_HPP

#include "VMBase.hpp"
#include "../core/Value.hpp"
#include "../core/Opcode.hpp"
#include "../core/Object.hpp"
#include "GC.hpp"
#include "../cache/InlineCache.hpp"
#include <vector>
#include <unordered_map>
#include <string>
#include <iostream>
#include <sstream>
#include <cmath>
#include <algorithm>
#include <thread>
#include <mutex>
#include <atomic>

class VMOptimized : public VMBase {
public:
    struct CallFrame {
        uint8_t* return_ip;
        size_t frame_pointer;
        uint8_t dst_reg;
        uint8_t nlocals;
        struct ClosureObject* closure;
        std::vector<Value> savedRegs;
        std::vector<uint8_t> deferred_fns;
    };

    struct DeferState {
        Value ret;
        uint8_t* return_ip;
        size_t call_stack_fp;
        uint8_t dst_reg;
        std::vector<Value> savedRegs;
        std::vector<uint8_t> remaining;
    };

    static constexpr int MAX_REGISTERS = 256;
    static constexpr int MAX_FRAMES = 64;
    static constexpr int MAX_CACHE_SIZE = 1024;

private:
    Value registers[MAX_REGISTERS];
    uint8_t* ip;
    uint8_t* bytecode;
    size_t bytecode_size;

    std::vector<Value> constants;
    std::unordered_map<std::string, Value> globals;

    std::vector<VMBase::FunctionEntry> function_table;
    std::vector<Value> call_stack;
    std::vector<CallFrame> frames;

    GarbageCollector gc;

    // 9.4 每个全局变量名缓存一份 InlineCache，命中时直接返回缓存值
    //      （下标 = 全局名常量在常量表中的索引）。
    InlineCache global_caches[MAX_CACHE_SIZE];
    // 9.2 调用点内联缓存：缓存最近调用的函数与 arity
    CallCache call_cache;
    // 9.1 对象字段访问内联缓存（GET_FIELD/SET_FIELD 共用）
    PropertyCache field_cache;

    bool running;
    std::string error_message;

    // Go 风格特性状态
    Value panic_value;
    struct DeferEntry {
        uint8_t fnIdx;
        uint8_t* ret_ip;
    };
    std::vector<DeferEntry> defer_stack;
    std::unique_ptr<DeferState> defer_state;

    // goroutine 支持
    static std::mutex globals_mutex;
    static std::atomic<int> active_goroutines;

    uint8_t readByte() { return *ip++; }

    uint16_t readShort() {
        uint16_t val = *ip++;
        val |= (*ip++) << 8;
        return val;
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
                    for (uint32_t i = 0; i < arr->capacity; ++i) {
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
            return "<object>";
        }
        return "";
    }

    static inline double toFloat(const Value& v) {
        if (v.isFloat()) return v.getFloat();
        if (v.isInt()) return static_cast<double>(v.getInt());
        return 0.0;
    }

public:
    VMOptimized()
        : ip(nullptr)
        , bytecode(nullptr)
        , bytecode_size(0)
        , running(false) {
        for (int i = 0; i < MAX_REGISTERS; ++i) {
            registers[i] = Value::fromNil();
        }
        // 8.1 寄存器 + 全局/调用栈/常量 注册为 GC 根
        gc.addRootRange(registers, MAX_REGISTERS);
        gc.setRootTracer([this](GarbageCollector& g) {
            (void)g;
            for (auto& kv : globals) gc.markValue(kv.second);
            for (Value& v : call_stack) gc.markValue(v);
            for (Value& v : constants) gc.markValue(v);
            for (auto& f : frames)
                for (Value& v : f.savedRegs) gc.markValue(v);
        });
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
        if (val.isObject() && val.getObject()) {
            gc.registerObject(static_cast<Object*>(val.getObject()));
        }
        constants.push_back(val);
    }

    void setFunctions(const std::vector<VMBase::FunctionEntry>& fns) override { function_table = fns; }
    size_t addFunctions(const std::vector<VMBase::FunctionEntry>& fns) override {
        size_t offset = function_table.size();
        function_table.insert(function_table.end(), fns.begin(), fns.end());
        return offset;
    }

    void setGlobal(const std::string& name, const Value& val) override {
        if (val.isObject() && val.getObject() &&
            static_cast<Object*>(val.getObject())->next == nullptr) {
            gc.registerObject(static_cast<Object*>(val.getObject()));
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
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
        running = true;
        error_message.clear();

        try {
#define DISPATCH() do { \
    uint8_t op = *ip++; \
    goto *dispatch_table[op]; \
} while(0)

        // 9.3 稳健的分发表：用 switch 把「opcode 数值 -> 标签」映射出来，
        //     避免手工按 0x00/0x10/0x20 分段填充导致错位（原实现易因 opcode
        //     增删而整体错位）。表长按 Opcode 枚举最大项 +1。
        static void* dispatch_table[static_cast<int>(Opcode::OP_COUNT)];
        static bool table_ready = false;
        if (!table_ready) {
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
            set(Opcode::OP_INPUT,          &&op_input);
            set(Opcode::OP_HALT,           &&op_halt);
            set(Opcode::OP_CONCAT,         &&op_concat);
            set(Opcode::OP_INDEX,          &&op_index);
            set(Opcode::OP_HAS,            &&op_has);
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
            set(Opcode::OP_INVOKE_VIRTUAL,  &&op_invoke_virtual);
            table_ready = true;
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
        if (registers[a].isObject() && registers[b].isObject()) {
            Object* oa = static_cast<Object*>(registers[a].getObject());
            Object* ob = static_cast<Object*>(registers[b].getObject());
            if (oa->type == ObjectType::STRING || ob->type == ObjectType::STRING) {
                std::string sa = (oa->type == ObjectType::STRING)
                    ? static_cast<StringObject*>(oa)->c_str() : "?";
                std::string sb = (ob->type == ObjectType::STRING)
                    ? static_cast<StringObject*>(ob)->c_str() : "?";
                StringObject* result = StringObject::create((sa + sb).c_str());
                registers[dst] = Value::fromObject(result);
                DISPATCH();
            }
        }
        if (registers[a].isFloat() || registers[b].isFloat()) {
            registers[dst] = Value::fromFloat(
                toFloat(registers[a]) + toFloat(registers[b]));
        } else {
            registers[dst] = Value::fromInt(
                registers[a].getInt() + registers[b].getInt());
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
            registers[dst] = Value::fromInt(
                registers[a].getInt() - registers[b].getInt());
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
            registers[dst] = Value::fromInt(
                registers[a].getInt() * registers[b].getInt());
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
            int64_t divisor = registers[b].getInt();
            registers[dst] = Value::fromInt(
                divisor != 0 ? registers[a].getInt() / divisor : 0);
        }
        DISPATCH();
    }

    op_neg_int: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        registers[dst] = Value::fromInt(-registers[src].getInt());
        DISPATCH();
    }

    op_add_float: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        if (registers[a].isObject() && registers[b].isObject()) {
            Object* oa = static_cast<Object*>(registers[a].getObject());
            Object* ob = static_cast<Object*>(registers[b].getObject());
            if (oa->type == ObjectType::STRING || ob->type == ObjectType::STRING) {
                std::string sa = (oa->type == ObjectType::STRING)
                    ? static_cast<StringObject*>(oa)->c_str() : "?";
                std::string sb = (ob->type == ObjectType::STRING)
                    ? static_cast<StringObject*>(ob)->c_str() : "?";
                StringObject* result = StringObject::create((sa + sb).c_str());
                registers[dst] = Value::fromObject(result);
                DISPATCH();
            }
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
        registers[dst] = Value::fromBool(registers[a] == registers[b]);
        DISPATCH();
    }

    op_ne: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(registers[a] != registers[b]);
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
        const Value& v = registers[src];
        bool truthy = v.isTrue();
        if (v.isObject() && v.objectType() == ObjectType::STRING)
            truthy = static_cast<StringObject*>(v.getObject())->c_str()[0] != '\0';
        registers[dst] = Value::fromBool(!truthy);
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
        uint8_t dst = readByte();
        uint8_t slot = readByte();
        registers[dst] = call_stack[frames.back().frame_pointer + slot];
        DISPATCH();
    }

    op_store_local: {
        uint8_t src = readByte();
        uint8_t slot = readByte();
        call_stack[frames.back().frame_pointer + slot] = registers[src];
        DISPATCH();
    }

    op_call: {
        uint8_t dst = readByte();
        uint8_t fnIdx = readByte();
        uint8_t argc = readByte();

        if (fnIdx >= function_table.size()) {
            std::cerr << "OP_CALL: unknown function #" << (int)fnIdx << std::endl;
            running = false;
            return 0;
        }
        const VMBase::FunctionEntry& fn = function_table[fnIdx];

        // 9.2 调用点内联缓存：arity 命中时省去重复校验开销。
        if (call_cache.isHit(reinterpret_cast<FunctionObject*>(
                static_cast<uintptr_t>(fnIdx) + 1))) {
            if (call_cache.cached_arity != argc) {
                std::cerr << "OP_CALL: arity mismatch (expected "
                          << (int)call_cache.cached_arity << ", got "
                          << (int)argc << ")" << std::endl;
                running = false;
                return 0;
            }
        } else {
            call_cache.set(reinterpret_cast<FunctionObject*>(
                static_cast<uintptr_t>(fnIdx) + 1), argc);
        }

        {
            CallFrame frame;
            frame.return_ip = ip;
            frame.frame_pointer = call_stack.size() - argc;
            frame.dst_reg = dst;
            frame.nlocals = fn.nlocals;

            // 保存调用者寄存器窗口并清零本帧寄存器（与 VM::OP_CALL 一致），
            // 否则被调用者会覆盖调用者寄存器，导致跨调用存活的临时值错乱。
            frame.savedRegs.assign(registers, registers + MAX_REGISTERS);
            std::fill(registers, registers + MAX_REGISTERS, Value::fromNil());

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

    uint8_t call_dst, call_argc, call_fnIdx;
    op_call_value: {
        call_dst = readByte();
        uint8_t funcReg = readByte();
        call_argc = readByte();
        if (registers[funcReg].isInt()) {
            call_fnIdx = static_cast<uint8_t>(registers[funcReg].getInt());
        } else {
            std::cerr << "OP_CALL_VALUE: non-integer function index" << std::endl;
            running = false;
            return 0;
        }
        goto invoke_setup;
    }

    op_invoke_virtual: {
        call_dst = readByte();
        uint8_t receiverReg = readByte();
        uint8_t nameIdx = readByte();
        call_argc = readByte();
        Value recv = registers[receiverReg];
        if (!recv.isObject()) {
            std::cerr << "OP_INVOKE_VIRTUAL: receiver is not an instance" << std::endl;
            running = false;
            return 0;
        }
        Object* obj = static_cast<Object*>(recv.getObject());
        if (!obj || obj->type != ObjectType::MAP) {
            std::cerr << "OP_INVOKE_VIRTUAL: receiver is not an instance" << std::endl;
            running = false;
            return 0;
        }
        StringObject* key = static_cast<StringObject*>(constants[nameIdx].getObject());
        Value* found = field_cache.getProperty(obj, key->c_str());
        if (!found || !found->isInt()) {
            std::cerr << "OP_INVOKE_VIRTUAL: method '" << key->c_str() << "' not found in vtable" << std::endl;
            running = false;
            return 0;
        }
        call_fnIdx = static_cast<uint8_t>(found->getInt());
        // 模块命名空间函数（无 __vptr）不带 self 形参：移除栈底接收者占位
        if (static_cast<MapObject*>(obj)->get("__vptr").isNil() && call_argc > 0) {
            call_stack.erase(call_stack.begin() + (call_stack.size() - call_argc));
            call_argc--;
        }
        goto invoke_setup;
    }

    invoke_setup: {
        if (call_fnIdx >= function_table.size()) {
            std::cerr << "OP_CALL_VALUE: unknown function #" << (int)call_fnIdx << std::endl;
            running = false;
            return 0;
        }
        const VMBase::FunctionEntry& fn = function_table[call_fnIdx];

        {
            CallFrame frame;
            frame.return_ip = ip;
            frame.frame_pointer = call_stack.size() - call_argc;
            frame.dst_reg = call_dst;
            frame.nlocals = fn.nlocals;

            frame.savedRegs.assign(registers, registers + MAX_REGISTERS);
            std::fill(registers, registers + MAX_REGISTERS, Value::fromNil());

            for (uint8_t i = call_argc; i < fn.nlocals; ++i) {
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

        if (frames.empty() && defer_state) {
            while (!defer_state->remaining.empty()) {
                uint8_t fnIdx = defer_state->remaining.back();
                defer_state->remaining.pop_back();
                if (fnIdx < function_table.size()) {
                    const VMBase::FunctionEntry& fn = function_table[fnIdx];
                    CallFrame dframe;
                    dframe.return_ip = nullptr;
                    dframe.frame_pointer = call_stack.size();
                    dframe.dst_reg = 0;
                    dframe.nlocals = fn.nlocals;
                    dframe.closure = nullptr;
                    dframe.savedRegs.assign(registers, registers + MAX_REGISTERS);
                    std::fill(registers, registers + MAX_REGISTERS, Value::fromNil());
                    for (uint8_t i = 0; i < fn.nlocals; ++i) {
                        call_stack.push_back(Value::fromNil());
                    }
                    frames.push_back(dframe);
                    ip = bytecode + fn.entry;
                    DISPATCH();
                }
            }
            registers[0] = defer_state->ret;
            running = false;
            return 0;
        }

        if (frames.empty()) {
            registers[0] = ret;
            running = false;
            return 0;
        }

        CallFrame frame = frames.back();
        frames.pop_back();

        if (frame.return_ip == nullptr && defer_state) {
            if (!defer_state->remaining.empty()) {
                uint8_t fnIdx = defer_state->remaining.back();
                defer_state->remaining.pop_back();
                if (fnIdx < function_table.size()) {
                    const VMBase::FunctionEntry& fn = function_table[fnIdx];
                    CallFrame dframe;
                    dframe.return_ip = nullptr;
                    dframe.frame_pointer = call_stack.size();
                    dframe.dst_reg = 0;
                    dframe.nlocals = fn.nlocals;
                    dframe.closure = nullptr;
                    dframe.savedRegs.assign(registers, registers + MAX_REGISTERS);
                    std::fill(registers, registers + MAX_REGISTERS, Value::fromNil());
                    for (uint8_t i = 0; i < fn.nlocals; ++i) {
                        call_stack.push_back(Value::fromNil());
                    }
                    frames.push_back(dframe);
                    ip = bytecode + fn.entry;
                    DISPATCH();
                }
            }

            if (defer_state->call_stack_fp <= call_stack.size()) {
                call_stack.resize(defer_state->call_stack_fp);
            } else {
                call_stack.clear();
            }
            std::copy(defer_state->savedRegs.begin(), defer_state->savedRegs.end(), registers);
            registers[defer_state->dst_reg] = defer_state->ret;
            ip = defer_state->return_ip;
            defer_state.reset();
            DISPATCH();
        }

        if (frame.frame_pointer <= call_stack.size()) {
            call_stack.resize(frame.frame_pointer);
        } else {
            call_stack.clear();
        }

        std::copy(frame.savedRegs.begin(), frame.savedRegs.end(), registers);
        registers[frame.dst_reg] = ret;
        ip = frame.return_ip;
        DISPATCH();
    }

    op_print: {
        uint8_t src = readByte();
        printValue(registers[src]);
        std::cout << std::endl;
        DISPATCH();
    }

    op_mod_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        int64_t divisor = registers[b].getInt();
        registers[dst] = Value::fromInt(
            divisor != 0 ? registers[a].getInt() % divisor : 0);
        DISPATCH();
    }

    op_new_object: {
        uint8_t dst = readByte();
        MapObject* obj = MapObject::create(16, &gc);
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
        int64_t cap = registers[capReg].getInt();
        if (cap < 0) cap = 0;
        ArrayObject* obj = ArrayObject::create(
            static_cast<uint32_t>(cap), &gc);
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
                int64_t idx = registers[idxReg].getInt();
                registers[dst] = static_cast<ArrayObject*>(obj)->get(
                    static_cast<uint32_t>(idx));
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
                int64_t idx = registers[idxReg].getInt();
                static_cast<ArrayObject*>(obj)->set(
                    static_cast<uint32_t>(idx), registers[valReg]);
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
                registers[dst] = Value::fromInt(
                    static_cast<int64_t>(
                        static_cast<ArrayObject*>(obj)->capacity));
            } else if (obj->type == ObjectType::MAP) {
                registers[dst] = Value::fromInt(
                    static_cast<int64_t>(
                        static_cast<MapObject*>(obj)->entry_count));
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
        DISPATCH();
    }

    op_input: {
        uint8_t dst = readByte();
        {
            std::string line;
            std::getline(std::cin, line);
            StringObject* obj = StringObject::create(line.c_str(), &gc);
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
            StringObject* obj = StringObject::create((sa + sb).c_str(), &gc);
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
                int64_t idx = registers[idxReg].getInt();
                registers[dst] = static_cast<ArrayObject*>(obj)->get(
                    static_cast<uint32_t>(idx));
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_has: {
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                uint8_t keyIdx = readByte();
                StringObject* key = static_cast<StringObject*>(constants[keyIdx].getObject());
                registers[dst] = Value::fromBool(static_cast<MapObject*>(obj)->has(key->c_str()));
                DISPATCH();
            }
        }
        readByte(); // consume unused keyIdx
        registers[dst] = Value::fromBool(false);
        DISPATCH();
    }

    // === Go 风格特性实现 ===

    op_panic: {
        uint8_t src = readByte();
        Value val = registers[src];
        std::string msg = "panic: " + valueToString(val);
        error_message = msg;
        // 执行 defer 栈
        while (!defer_stack.empty()) {
            auto fn = defer_stack.back();
            defer_stack.pop_back();
            // 简化实现：记录 defer 函数名，实际应调用
        }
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
        if (!frames.empty()) {
            frames.back().deferred_fns.push_back(fnIdx);
        } else {
            defer_stack.push_back({fnIdx, nullptr});
        }
        DISPATCH();
    }

    op_defer_pop: {
        // 在 OP_RETURN 中处理，此处为占位
        DISPATCH();
    }

    op_go: {
        uint8_t fnIdx = readByte();
        uint8_t argc = readByte();
        if (fnIdx < function_table.size()) {
            const VMBase::FunctionEntry& fn = function_table[fnIdx];

            std::vector<Value> goArgs;
            for (uint8_t i = 0; i < argc; ++i) {
                if (!call_stack.empty()) {
                    goArgs.push_back(call_stack.back());
                    call_stack.pop_back();
                } else {
                    goArgs.push_back(Value::fromNil());
                }
            }

            std::vector<uint8_t> codeCopy(bytecode, bytecode + bytecode_size);
            std::vector<Value> constsCopy = constants;
            std::vector<VMBase::FunctionEntry> fnsCopy = function_table;
            auto globsCopy = std::make_shared<std::unordered_map<std::string, Value>>();
            {
                std::lock_guard<std::mutex> lock(globals_mutex);
                *globsCopy = globals;
            }
            size_t entry = fn.entry;
            uint8_t nlocals = fn.nlocals;
            active_goroutines++;

            std::thread([codeCopy, constsCopy, fnsCopy, globsCopy, goArgs = std::move(goArgs),
                         entry, nlocals]() mutable {
                VMOptimized vm;
                vm.load(codeCopy);
                vm.setFunctions(fnsCopy);
                for (auto& v : constsCopy) vm.addConstant(v);
                for (auto& kv : *globsCopy) vm.setGlobal(kv.first, kv.second);

                size_t argCount = goArgs.size();
                for (auto& arg : goArgs) {
                    vm.call_stack.push_back(arg);
                }
                for (uint8_t i = static_cast<uint8_t>(argCount); i < nlocals; ++i) {
                    vm.call_stack.push_back(Value::fromNil());
                }

                CallFrame frame;
                frame.frame_pointer = vm.call_stack.size() - argCount;
                frame.return_ip = nullptr;
                frame.dst_reg = 0;
                frame.nlocals = nlocals;
                frame.closure = nullptr;
                frame.savedRegs.resize(MAX_REGISTERS, Value::fromNil());
                vm.frames.push_back(frame);

                vm.setEntryPoint(entry);
                vm.run();
                active_goroutines--;
            }).detach();
        }
        DISPATCH();
    }

    op_chan_make: {
        uint8_t dst = readByte();
        uint8_t sizeReg = readByte();
        int64_t size = registers[sizeReg].getInt();
        if (size < 0) size = 0;
        ChannelObject* chan = ChannelObject::create(static_cast<size_t>(size));
        registers[dst] = Value::fromObject(chan);
        DISPATCH();
    }

    op_chan_send: {
        uint8_t chanReg = readByte();
        uint8_t valReg = readByte();
        Value chanVal = registers[chanReg];
        if (chanVal.isObject()) {
            Object* obj = static_cast<Object*>(chanVal.getObject());
            if (obj->type == ObjectType::CHANNEL) {
                ChannelObject* chan = static_cast<ChannelObject*>(obj);
                chan->send(registers[valReg]);
            }
        }
        DISPATCH();
    }

    op_chan_recv: {
        uint8_t dst = readByte();
        uint8_t chanReg = readByte();
        Value chanVal = registers[chanReg];
        if (chanVal.isObject()) {
            Object* obj = static_cast<Object*>(chanVal.getObject());
            if (obj->type == ObjectType::CHANNEL) {
                ChannelObject* chan = static_cast<ChannelObject*>(obj);
                Value val;
                // 非阻塞尝试，如果为空则短暂等待
                for (int retry = 0; retry < 1000000; ++retry) {
                    if (chan->recv(val)) {
                        registers[dst] = val;
                        DISPATCH();
                    }
                    if (chan->isClosed()) break;
                    std::this_thread::yield();
                }
                registers[dst] = Value::fromNil();
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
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
        // 简化实现：select 暂不支持
        DISPATCH();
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
        ArrayObject* arr = ArrayObject::create(static_cast<int>(vals.size()), &gc);
        for (size_t i = 0; i < vals.size(); ++i) {
            arr->elements[i] = vals[i];
        }
        gc.registerObject(static_cast<Object*>(arr));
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
        MapObject* obj = MapObject::create(fieldCount * 2 + 4, &gc);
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
        int64_t addr = registers[src].getInt();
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
                // 创建新数组，容量+1
                ArrayObject* newArr = ArrayObject::create(arr->capacity + 1, &gc);
                for (uint32_t i = 0; i < arr->capacity; ++i) {
                    newArr->set(i, arr->get(i));
                }
                newArr->set(arr->capacity, elemVal);
                registers[dst] = Value::fromObject(static_cast<void*>(newArr));
                DISPATCH();
            }
        }
        // 如果不是数组，创建新数组
        {
            ArrayObject* newArr = ArrayObject::create(1, &gc);
            newArr->set(0, elemVal);
            registers[dst] = Value::fromObject(static_cast<void*>(newArr));
        }
        DISPATCH();
    }

    op_slice_make: {
        uint8_t dst = readByte();
        uint8_t lenReg = readByte();
        uint8_t capReg = readByte();
        int64_t len = registers[lenReg].getInt();
        int64_t cap = capReg < 255 ? registers[capReg].getInt() : len;
        if (len < 0) len = 0;
        if (cap < len) cap = len;
        ArrayObject* arr = ArrayObject::create(static_cast<uint32_t>(cap), &gc);
        registers[dst] = Value::fromObject(static_cast<void*>(arr));
        DISPATCH();
    }

    op_slice_expr: {
        uint8_t dst = readByte();
        uint8_t srcReg = readByte();
        uint8_t lowReg = readByte();
        uint8_t highReg = readByte();
        Value srcVal = registers[srcReg];
        int64_t low = registers[lowReg].getInt();
        int64_t high = registers[highReg].getInt();

        if (srcVal.isObject()) {
            Object* obj = static_cast<Object*>(srcVal.getObject());
            if (obj->type == ObjectType::ARRAY) {
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                if (low < 0) low = 0;
                if (high > static_cast<int64_t>(arr->capacity)) high = arr->capacity;
                if (low > high) high = low;
                int64_t newLen = high - low;
                ArrayObject* newArr = ArrayObject::create(static_cast<uint32_t>(newLen), &gc);
                for (int64_t i = 0; i < newLen; ++i) {
                    newArr->set(static_cast<uint32_t>(i), arr->get(static_cast<uint32_t>(low + i)));
                }
                registers[dst] = Value::fromObject(static_cast<void*>(newArr));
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
        std::string s = std::to_string(registers[src].getInt());
        StringObject* obj = StringObject::create(s.c_str(), &gc);
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_float_to_string: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        std::ostringstream os;
        const Value& v = registers[src];
        if (v.isInt()) {
            os << v.getInt();
        } else if (v.isFloat()) {
            double f = v.getFloat();
            if (f == std::floor(f) && std::abs(f) < 1e15)
                os << static_cast<int64_t>(f);
            else
                os << f;
        } else {
            os << v.getFloat();
        }
        StringObject* obj = StringObject::create(os.str().c_str(), &gc);
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_int_to_float: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        const Value& v = registers[src];
        double d = 0.0;
        if (v.isInt())        d = static_cast<double>(v.getInt());
        else if (v.isFloat()) d = v.getFloat();
        else if (v.isBool())  d = v.getBool() ? 1.0 : 0.0;
        else if (v.isObject() && v.objectType() == ObjectType::STRING) {
            try { d = std::stod(valueToString(v)); } catch (...) { d = 0.0; }
        }
        registers[dst] = Value::fromFloat(d);
        DISPATCH();
    }

    op_float_to_int: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        const Value& v = registers[src];
        int64_t n = 0;
        if (v.isInt())        n = v.getInt();
        else if (v.isFloat()) n = static_cast<int64_t>(v.getFloat());
        else if (v.isBool())  n = v.getBool() ? 1 : 0;
        else if (v.isObject() && v.objectType() == ObjectType::STRING) {
            try { n = std::stoll(valueToString(v)); } catch (...) { n = 0; }
        }
        registers[dst] = Value::fromInt(n);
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
                if (static_cast<uint32_t>(idx) < arr->capacity) {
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
                    StringObject* chObj = StringObject::create(ch.c_str(), &gc);
                    registers[valReg] = Value::fromObject(static_cast<void*>(chObj));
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
                        if (current == idx) {
                            StringObject* keyObj = StringObject::create(e->key, &gc);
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
                if (static_cast<uint32_t>(idx) < arr->capacity) {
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
        if (fnIdx < function_table.size()) {
            const VMBase::FunctionEntry& fn = function_table[fnIdx];
            // 创建 FunctionObject
            FunctionObject* funcObj = FunctionObject::create("<closure>", fn.arity);
            gc.registerObject(static_cast<Object*>(funcObj));
            // 从后续寄存器读取 upvalue 值
            Value* upvalues = nullptr;
            if (uvCount > 0) {
                upvalues = new Value[uvCount];
                for (uint8_t i = 0; i < uvCount; ++i) {
                    uint8_t srcReg = readByte();
                    upvalues[i] = registers[srcReg];
                }
            }
            ClosureObject* clo = ClosureObject::create(funcObj, upvalues, uvCount);
            clo->fnIdx = fnIdx;
            gc.registerObject(static_cast<Object*>(clo));
            if (upvalues) delete[] upvalues;
            registers[dst] = Value::fromObject(static_cast<void*>(clo));
        } else {
            registers[dst] = Value::fromNil();
        }
        DISPATCH();
    }

    op_load_upvalue: {
        uint8_t dst = readByte();
        uint8_t uvIdx = readByte();
        // 从当前闭包的 upvalue 数组中加载
        if (!frames.empty() && frames.back().closure) {
            ClosureObject* clo = frames.back().closure;
            if (uvIdx < clo->upvalue_count && clo->upvalues) {
                registers[dst] = clo->upvalues[uvIdx];
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_store_upvalue: {
        uint8_t uvIdx = readByte();
        uint8_t src = readByte();
        // 存储到当前闭包的 upvalue 数组中
        if (!frames.empty() && frames.back().closure) {
            ClosureObject* clo = frames.back().closure;
            if (uvIdx < clo->upvalue_count && clo->upvalues) {
                clo->upvalues[uvIdx] = registers[src];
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
                    CallFrame frame;
                    frame.return_ip = ip;
                    frame.frame_pointer = call_stack.size() - argc;
                    frame.dst_reg = dst;
                    frame.nlocals = fn.nlocals;
                    frame.closure = clo;
                    frame.savedRegs.assign(registers, registers + MAX_REGISTERS);
                    std::fill(registers, registers + MAX_REGISTERS, Value::fromNil());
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
        std::cerr << "OP_CALL_CLOSURE: not a closure" << std::endl;
        running = false;
        return 0;
    }

    op_halt:
        running = false;
        return 0;

#undef DISPATCH
        } catch (const OutOfMemoryError& e) {
            // 8.2 受控 OOM
            error_message = std::string("RE_RUNTIME: ") + e.what();
            running = false;
            return 1;
        } catch (const std::bad_alloc&) {
            error_message = "RE_RUNTIME: std::bad_alloc (out of memory)";
            running = false;
            return 1;
        }
#pragma GCC diagnostic pop
    }

    void stop() override { running = false; }

    bool hasError() const { return !error_message.empty(); }
    const std::string& getErrorMessage() const { return error_message; }
    void setMaxHeap(size_t maxBytes) { gc.setMaxHeap(maxBytes); }

    GarbageCollector& getGC() { return gc; }
    const GarbageCollector& getGC() const { return gc; }
};

inline std::mutex VMOptimized::globals_mutex;
inline std::atomic<int> VMOptimized::active_goroutines{0};

#endif
