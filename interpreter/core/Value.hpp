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
    OBJECT = 3,
    BOOL = 4,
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

    static Value fromBool(bool val) {
        Value v;
        v.type = ValueType::BOOL;
        v.as_bool = val;
        return v;
    }

    bool isNil() const { return type == ValueType::NIL; }
    bool isInt() const { return type == ValueType::INT; }
    bool isFloat() const { return type == ValueType::FLOAT; }
    bool isObject() const { return type == ValueType::OBJECT; }
    bool isBool() const { return type == ValueType::BOOL; }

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
            case ValueType::OBJECT: return as_object == other.as_object;
            case ValueType::BOOL: return as_bool == other.as_bool;
            default: return false;
        }
    }

    bool operator!=(const Value& other) const {
        return !(*this == other);
    }
};

#endif
