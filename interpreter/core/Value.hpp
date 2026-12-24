#ifndef VALUE_HPP
#define VALUE_HPP

#include <cstdint>
#include <cstring>

// 前向声明：避免与 Object.hpp 形成循环包含（Object.hpp 已 include Value.hpp）
enum class ObjectType : uint8_t;
struct Object;

enum class ValueType : uint8_t {
    NIL = 0,
    INT = 1,
    FLOAT = 2,
    OBJECT = 3,      // 向后兼容：旧代码仍可使用，但新代码应使用具体类型
    BOOL = 4,
    // 7.2 运行时类型系统扩展：与 ObjectType 对齐，保留类型信息
    STRING = 5,
    ARRAY = 6,
    MAP = 7,
    FUNCTION = 8,
    CLOSURE = 9,
    CHANNEL = 10,
    SOCKET = 11,
    TASK = 12,
    WEAK_REF = 13,   // 弱引用（预留）
};

struct Value {
    ValueType type;
    union {
        int64_t as_int;
        double as_float;
        void* as_object;
        bool as_bool;
    };

    Value() : type(ValueType::NIL), as_int(0) {}

    static Value fromNil() {
        Value v;
        v.type = ValueType::NIL;
        v.as_int = 0;
        return v;
    }

    static Value fromInt(int64_t val) {
        Value v;
        v.type = ValueType::INT;
        v.as_int = val;
        return v;
    }

    static Value fromFloat(double val) {
        Value v;
        v.type = ValueType::FLOAT;
        v.as_float = val;
        return v;
    }

    static Value fromObject(void* obj) {
        Value v;
        v.type = ValueType::OBJECT;
        v.as_object = obj;
        return v;
    }

    // 7.2 类型系统扩展：为引用类型提供具体标签的工厂函数
    static Value fromString(void* obj) {
        Value v;
        v.type = ValueType::STRING;
        v.as_object = obj;
        return v;
    }

    static Value fromArray(void* obj) {
        Value v;
        v.type = ValueType::ARRAY;
        v.as_object = obj;
        return v;
    }

    static Value fromMap(void* obj) {
        Value v;
        v.type = ValueType::MAP;
        v.as_object = obj;
        return v;
    }

    static Value fromFunction(void* obj) {
        Value v;
        v.type = ValueType::FUNCTION;
        v.as_object = obj;
        return v;
    }

    static Value fromClosure(void* obj) {
        Value v;
        v.type = ValueType::CLOSURE;
        v.as_object = obj;
        return v;
    }

    static Value fromChannel(void* obj) {
        Value v;
        v.type = ValueType::CHANNEL;
        v.as_object = obj;
        return v;
    }

    static Value fromSocket(void* obj) {
        Value v;
        v.type = ValueType::SOCKET;
        v.as_object = obj;
        return v;
    }

    static Value fromTask(void* obj) {
        Value v;
        v.type = ValueType::TASK;
        v.as_object = obj;
        return v;
    }

    static Value fromWeakRef(void* obj) {
        Value v;
        v.type = ValueType::WEAK_REF;
        v.as_object = obj;
        return v;
    }

    static Value fromBool(bool val) {
        Value v;
        v.type = ValueType::BOOL;
        v.as_bool = val;
        return v;
    }

    bool isNil() const { return type == ValueType::NIL; }
    bool isInt() const { return type == ValueType::INT; }
    bool isFloat() const { return type == ValueType::FLOAT; }
    bool isBool() const { return type == ValueType::BOOL; }

    // 7.2 类型系统扩展：具体引用类型检查
    bool isString() const { return type == ValueType::STRING; }
    bool isArray() const { return type == ValueType::ARRAY; }
    bool isMap() const { return type == ValueType::MAP; }
    bool isFunction() const { return type == ValueType::FUNCTION; }
    bool isClosure() const { return type == ValueType::CLOSURE; }
    bool isChannel() const { return type == ValueType::CHANNEL; }
    bool isSocket() const { return type == ValueType::SOCKET; }
    bool isTask() const { return type == ValueType::TASK; }
    bool isWeakRef() const { return type == ValueType::WEAK_REF; }

    // isObject() 现在匹配所有引用类型（包括新的具体类型和旧的 OBJECT）
    bool isObject() const {
        return type == ValueType::OBJECT ||
               type == ValueType::STRING ||
               type == ValueType::ARRAY ||
               type == ValueType::MAP ||
               type == ValueType::FUNCTION ||
               type == ValueType::CLOSURE ||
               type == ValueType::CHANNEL ||
               type == ValueType::SOCKET ||
               type == ValueType::TASK ||
               type == ValueType::WEAK_REF;
    }

    int64_t getInt() const { return as_int; }
    double getFloat() const { return as_float; }
    void* getObject() const { return as_object; }
    bool getBool() const { return as_bool; }

    bool isTrue() const {
        if (isNil()) return false;
        if (isBool()) return as_bool;
        if (isInt()) return as_int != 0;
        if (isFloat()) return as_float != 0.0;
        if (isObject()) return as_object != nullptr;
        return false;
    }

    // 7.1 类型闭环：当值为对象时返回其具体对象类型，否则返回哨兵值 NOT_OBJECT。
    ObjectType objectType() const;

    // 7.1 typeName：供 print / 调试消费，与 typeof 可读语义一致。
    const char* typeName() const;

    bool operator==(const Value& other) const {
        if (type != other.type) return false;
        switch (type) {
            case ValueType::NIL: return true;
            case ValueType::INT: return as_int == other.as_int;
            case ValueType::FLOAT: return as_float == other.as_float;
            case ValueType::BOOL: return as_bool == other.as_bool;
            // 所有引用类型（包括旧的 OBJECT 和新的具体类型）都比指针
            case ValueType::OBJECT:
            case ValueType::STRING:
            case ValueType::ARRAY:
            case ValueType::MAP:
            case ValueType::FUNCTION:
            case ValueType::CLOSURE:
            case ValueType::CHANNEL:
            case ValueType::SOCKET:
            case ValueType::TASK:
            case ValueType::WEAK_REF:
                return as_object == other.as_object;
            default: return false;
        }
    }

    bool operator!=(const Value& other) const {
        return !(*this == other);
    }
};

#endif
