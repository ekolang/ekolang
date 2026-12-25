#pragma once
// eko 原生后端运行时（路线 A：AOT → C++ Transpiler）
// 提供一个与 VM 语义对齐的轻量值类型 EkoValue，以及算术 / 比较 / 逻辑 /
// 打印等内建函数。生成的 C++ 代码只包含本头，运行时不依赖 eko VM。
#include <string>
#include <iostream>
#include <cmath>
#include <sstream>
#include <vector>
#include <unordered_map>
#include <memory>

// 容器类型（数组 / 字典）；native 侧以共享所有权持有，对齐 VM 的 LIST/DICTIONARY 引用语义。
struct EkoVec;
struct EkoMap;

struct EkoValue {
    enum class T { NUM, BOOL, STR, NIL, OBJECT } type;
    double num;
    bool boolean;
    std::string str;
    std::shared_ptr<EkoVec> vecPtr;
    std::shared_ptr<EkoMap> mapPtr;

    EkoValue() : type(T::NIL), num(0), boolean(false) {}
    static EkoValue number(double d) { EkoValue v; v.type = T::NUM; v.num = d; return v; }
    static EkoValue boolean_(bool b) { EkoValue v; v.type = T::BOOL; v.boolean = b; return v; }
    static EkoValue string_(const std::string& s) { EkoValue v; v.type = T::STR; v.str = s; return v; }
    static EkoValue nil_() { return EkoValue(); }
    static EkoValue vec(EkoVec* v);
    static EkoValue map(EkoMap* m);

    bool isTrue() const {
        switch (type) {
            case T::NUM:  return num != 0;
            case T::BOOL: return boolean;
            case T::STR:  return !str.empty();
            case T::NIL:  return false;
            case T::OBJECT: return true; // 容器视为真（对齐 VM）
        }
        return false;
    }
    bool isVec() const { return type == T::OBJECT && static_cast<bool>(vecPtr); }
    bool isMap() const { return type == T::OBJECT && static_cast<bool>(mapPtr); }
};

struct EkoVec { std::vector<EkoValue> items; };
struct EkoMap { std::unordered_map<std::string, EkoValue> items; };

inline EkoValue EkoValue::vec(EkoVec* v) { EkoValue x; x.type = T::OBJECT; x.vecPtr.reset(v); return x; }
inline EkoValue EkoValue::map(EkoMap* m) { EkoValue x; x.type = T::OBJECT; x.mapPtr.reset(m); return x; }

// 与 VM::printValue 对齐的打印（整数值去尾零；浮点走默认 6 位有效数字）
inline void eko_print_impl(std::ostream& out, const EkoValue& v) {
    switch (v.type) {
        case EkoValue::T::NIL:  out << "nil"; break;
        case EkoValue::T::BOOL: out << (v.boolean ? "true" : "false"); break;
        case EkoValue::T::NUM: {
            double f = v.num;
            if (f == std::floor(f) && std::abs(f) < 1e15)
                out << static_cast<long long>(f);
            else
                out << f;
            break;
        }
        case EkoValue::T::STR:  out << v.str; break;
        case EkoValue::T::OBJECT:
            // 对齐 VM：数组打印为 [1, 2, 3]；字典与其它对象打印为 <object>
            if (v.isVec()) {
                out << "[";
                for (size_t i = 0; i < v.vecPtr->items.size(); ++i) {
                    if (i) out << ", ";
                    eko_print_impl(out, v.vecPtr->items[i]);
                }
                out << "]";
            } else {
                out << "<object>";
            }
            break;
    }
}

inline std::string eko_to_string(const EkoValue& v) {
    std::ostringstream os;
    eko_print_impl(os, v);
    return os.str();
}

// ── 值类型转换（int / float64 / string / bool）──
inline double eko_to_num_int(const EkoValue& v) {
    switch (v.type) {
        case EkoValue::T::NUM:  return std::trunc(v.num);
        case EkoValue::T::BOOL: return v.boolean ? 1.0 : 0.0;
        case EkoValue::T::STR:
            try { return static_cast<double>(std::stoll(v.str)); } catch (...) { return 0.0; }
        default: return 0.0; // NIL / OBJECT
    }
}
inline double eko_to_num_float(const EkoValue& v) {
    switch (v.type) {
        case EkoValue::T::NUM:  return v.num;
        case EkoValue::T::BOOL: return v.boolean ? 1.0 : 0.0;
        case EkoValue::T::STR:
            try { return std::stod(v.str); } catch (...) { return 0.0; }
        default: return 0.0; // NIL / OBJECT
    }
}
inline EkoValue eko_to_int(const EkoValue& v) { return EkoValue::number(eko_to_num_int(v)); }
inline EkoValue eko_to_float(const EkoValue& v) { return EkoValue::number(eko_to_num_float(v)); }
inline EkoValue eko_to_string_val(const EkoValue& v) { return EkoValue::string_(eko_to_string(v)); }
inline EkoValue eko_to_bool(const EkoValue& v) { return EkoValue::boolean_(v.isTrue()); }

inline void eko_println(const EkoValue& v) { eko_print_impl(std::cout, v); std::cout << std::endl; }
inline void eko_println_str(const std::string& s) { std::cout << s << std::endl; }

// ── 算术（统一浮点，对齐 VM 的 OP_*_FLOAT；字符串走拼接）──
inline EkoValue eko_add(const EkoValue& a, const EkoValue& b) {
    if (a.type == EkoValue::T::STR || b.type == EkoValue::T::STR)
        return EkoValue::string_(eko_to_string(a) + eko_to_string(b));
    return EkoValue::number(a.num + b.num);
}
inline EkoValue eko_sub(const EkoValue& a, const EkoValue& b) { return EkoValue::number(a.num - b.num); }
inline EkoValue eko_mul(const EkoValue& a, const EkoValue& b) { return EkoValue::number(a.num * b.num); }
inline EkoValue eko_div(const EkoValue& a, const EkoValue& b) { return EkoValue::number(a.num / b.num); }
inline EkoValue eko_mod(const EkoValue& a, const EkoValue& b) { return EkoValue::number(std::fmod(a.num, b.num)); }
inline EkoValue eko_neg(const EkoValue& a) { return EkoValue::number(-a.num); }

// ── 比较（仅同类型 NUMBER 有意义；其它按相等性）──
inline EkoValue eko_eq(const EkoValue& a, const EkoValue& b) {
    if (a.type != b.type) return EkoValue::boolean_(false);
    switch (a.type) {
        case EkoValue::T::NUM:  return EkoValue::boolean_(a.num == b.num);
        case EkoValue::T::BOOL: return EkoValue::boolean_(a.boolean == b.boolean);
        case EkoValue::T::STR:  return EkoValue::boolean_(a.str == b.str);
        case EkoValue::T::NIL:  return EkoValue::boolean_(true);
    }
    if (a.type == EkoValue::T::OBJECT)
        return EkoValue::boolean_(a.vecPtr == b.vecPtr && a.mapPtr == b.mapPtr);
    return EkoValue::boolean_(false);
}
inline EkoValue eko_ne(const EkoValue& a, const EkoValue& b) { return EkoValue::boolean_(!eko_eq(a, b).boolean); }
inline EkoValue eko_lt(const EkoValue& a, const EkoValue& b) { return EkoValue::boolean_(a.num <  b.num); }
inline EkoValue eko_le(const EkoValue& a, const EkoValue& b) { return EkoValue::boolean_(a.num <= b.num); }
inline EkoValue eko_gt(const EkoValue& a, const EkoValue& b) { return EkoValue::boolean_(a.num >  b.num); }
inline EkoValue eko_ge(const EkoValue& a, const EkoValue& b) { return EkoValue::boolean_(a.num >= b.num); }

// ── 逻辑（短路在生成器侧用三元实现，这里给非短路版本备用）──
inline EkoValue eko_not(const EkoValue& a) { return EkoValue::boolean_(!a.isTrue()); }
inline bool eko_truthy(const EkoValue& a) { return a.isTrue(); }

// ── 输入（最小实现：读一行）──
inline EkoValue eko_input() {
    std::string line;
    std::getline(std::cin, line);
    return EkoValue::string_(line);
}
inline EkoValue eko_input(const std::string& prompt) {
    std::cout << prompt;
    std::string line;
    std::getline(std::cin, line);
    return EkoValue::string_(line);
}

// ── 容器原语（对齐 VM 的 LIST/DICTIONARY 行为）──

// 索引：a[i]（数组按整数下标）；m[k]（字典按字符串键）；字符串索引返回 nil（对齐 VM）。
inline EkoValue eko_index(const EkoValue& c, const EkoValue& k) {
    if (c.isVec()) {
        long long i = (long long)k.num;
        if (k.type == EkoValue::T::NUM && i >= 0 && i < (long long)c.vecPtr->items.size())
            return c.vecPtr->items[(size_t)i];
        return EkoValue::nil_(); // 越界 → nil（对齐 VM）
    }
    if (c.isMap()) {
        std::string key = eko_to_string(k);
        auto it = c.mapPtr->items.find(key);
        if (it != c.mapPtr->items.end()) return it->second;
        return EkoValue::nil_();
    }
    return EkoValue::nil_(); // 字符串/标量索引 → nil（对齐 VM OP_INDEX 仅处理数组）
}

// 字典字段访问（成员表达式 m.k 内部使用）。
inline EkoValue eko_get(const EkoValue& m, const std::string& key) {
    if (m.isMap()) {
        auto it = m.mapPtr->items.find(key);
        if (it != m.mapPtr->items.end()) return it->second;
    }
    return EkoValue::nil_();
}

// 写入：a[i] = v / m[k] = v。越界数组写入被忽略（对齐 VM OP_SET_ELEM 的 idx<capacity 约束）。
inline EkoValue eko_set(const EkoValue& c, const EkoValue& k, const EkoValue& v) {
    if (c.isVec()) {
        long long i = (long long)k.num;
        if (k.type == EkoValue::T::NUM && i >= 0 && i < (long long)c.vecPtr->items.size())
            c.vecPtr->items[(size_t)i] = v;
    } else if (c.isMap()) {
        c.mapPtr->items[eko_to_string(k)] = v;
    }
    return v;
}

// 虚表运行时分发：实例携带 __vptr 类名，注册表按类名定位方法槽位表
using EkoDispatchFn = EkoValue (*)(const std::string&, EkoValue, const std::vector<EkoValue>&);
inline std::unordered_map<std::string, EkoDispatchFn>& eko_vtable_registry() {
    static std::unordered_map<std::string, EkoDispatchFn> reg;
    return reg;
}
using EkoInitFn = EkoValue (*)(EkoValue);
inline std::unordered_map<std::string, EkoInitFn>& eko_init_registry() {
    static std::unordered_map<std::string, EkoInitFn> reg;
    return reg;
}
inline EkoValue eko_new_instance(const char* className) {
    EkoValue v = EkoValue::map(new EkoMap());
    eko_set(v, EkoValue::string_("__vptr"), EkoValue::string_(className));
    auto it = eko_init_registry().find(className);
    if (it != eko_init_registry().end()) return it->second(v);
    return v;
}
inline EkoValue eko_invoke_virtual(const EkoValue& obj, const std::string& method,
                                   const std::vector<EkoValue>& args) {
    EkoValue cls = eko_get(obj, "__vptr");
    if (cls.type == EkoValue::T::STR) {
        auto it = eko_vtable_registry().find(cls.str);
        if (it != eko_vtable_registry().end()) return it->second(method, obj, args);
    }
    return EkoValue::nil_();
}

inline EkoValue eko_len(const EkoValue& v) {
    if (v.isVec()) return EkoValue::number((double)v.vecPtr->items.size());
    if (v.isMap()) return EkoValue::number((double)v.mapPtr->items.size());
    if (v.type == EkoValue::T::STR) return EkoValue::number((double)v.str.size());
    return EkoValue::number(0);
}

inline EkoValue eko_has(const EkoValue& v, const EkoValue& key) {
    if (v.isMap()) return EkoValue::boolean_(v.mapPtr->items.count(eko_to_string(key)) > 0);
    if (v.isVec()) {
        long long i = (long long)key.num;
        return EkoValue::boolean_(key.type == EkoValue::T::NUM &&
                                  i >= 0 && i < (long long)v.vecPtr->items.size());
    }
    return EkoValue::boolean_(false);
}
