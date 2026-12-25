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
// P3 类实例基类：携带固定虚表 id，派生类按编译期偏移展开字段
struct EkoObject {
    int vtableId = -1;
    static inline int liveCount = 0;
    EkoObject() { ++liveCount; }
    virtual ~EkoObject() { --liveCount; }
};

struct EkoValue {
    enum class T { NUM, BOOL, STR, NIL, OBJECT } type;
    double num;
    bool boolean;
    std::string str;
    std::shared_ptr<EkoVec> vecPtr;
    std::shared_ptr<EkoMap> mapPtr;
    std::shared_ptr<EkoObject> objPtr;

    EkoValue() : type(T::NIL), num(0), boolean(false) {}
    static EkoValue number(double d) { EkoValue v; v.type = T::NUM; v.num = d; return v; }
    static EkoValue boolean_(bool b) { EkoValue v; v.type = T::BOOL; v.boolean = b; return v; }
    static EkoValue string_(const std::string& s) { EkoValue v; v.type = T::STR; v.str = s; return v; }
    static EkoValue nil_() { return EkoValue(); }
    static EkoValue vec(EkoVec* v);
    static EkoValue map(EkoMap* m);
    static EkoValue instance(std::shared_ptr<EkoObject> o);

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
    bool isInstance() const { return type == T::OBJECT && static_cast<bool>(objPtr); }
};

struct EkoVec { std::vector<EkoValue> items; };
struct EkoMap { std::unordered_map<std::string, EkoValue> items; };

// P2 类型化容器：控制结构三字 {ptr,len,cap}，元素区连续纯 T（无逐元素 tag）
// shared_ptr<T[]> 持有元素区，保持引用语义与无 GC 内存安全
template <typename T, bool Shared = true>
struct EkoList {
    std::shared_ptr<T[]> ptr;
    size_t len = 0;
    size_t cap = 0;
    static constexpr bool shared = Shared;
    EkoList() = default;
    EkoList(std::initializer_list<T> init) {
        size_t n = init.size();
        if (n) {
            ptr.reset(new T[n]);
            len = cap = n;
            size_t i = 0;
            for (const auto& v : init) ptr[i++] = v;
        }
    }
    void reserve(size_t n) {
        if (n <= cap) return;
        std::shared_ptr<T[]> np(new T[n]);
        for (size_t i = 0; i < len; ++i) np[i] = ptr[i];
        ptr = np; cap = n;
    }
    void push(T v) {
        if constexpr (Shared) {
            if (ptr.use_count() > 1) { // 共享时写时复制，保持与 VM append 的值语义一致
                size_t n = cap ? cap * 2 : 4;
                reserve(n);
            }
        }
        pushOwned(v);
    }
    void pushOwned(T v) { // 编译期证明独占（Shared=false）：免 use_count 检查
        if (len == cap) reserve(cap ? cap * 2 : 4);
        ptr[len++] = v;
    }
    T& at(size_t i) { return ptr[i]; }
    const T& at(size_t i) const { return ptr[i]; }
};

// 定长数组内联在父结构中，元素 T 连续无附加元数据
template <typename T, size_t N>
struct EkoArray {
    T data[N];
    static constexpr size_t size = N;
    T& at(size_t i) { return data[i]; }
    const T& at(size_t i) const { return data[i]; }
};

inline EkoValue EkoValue::vec(EkoVec* v) { EkoValue x; x.type = T::OBJECT; x.vecPtr.reset(v); return x; }
inline EkoValue EkoValue::map(EkoMap* m) { EkoValue x; x.type = T::OBJECT; x.mapPtr.reset(m); return x; }
inline EkoValue EkoValue::instance(std::shared_ptr<EkoObject> o) {
    EkoValue x; x.type = T::OBJECT; x.objPtr = std::move(o); return x;
}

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
        return EkoValue::boolean_(a.vecPtr == b.vecPtr && a.mapPtr == b.mapPtr && a.objPtr == b.objPtr);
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

// P3 固定虚表槽位：方法名在编译期映射为整数槽位，分发无字符串查找
using EkoSlotFn = EkoValue (*)(EkoValue self, const std::vector<EkoValue>& args);
struct EkoVTable { std::vector<EkoSlotFn> slots; };
inline std::vector<EkoVTable>& eko_vtables() {
    static std::vector<EkoVTable> t;
    return t;
}
template <typename T>
inline EkoValue eko_new_instance(int vtableId) {
    auto o = std::make_shared<T>();
    o->vtableId = vtableId;
    return EkoValue::instance(o);
}
inline EkoValue eko_invoke_slot(const EkoValue& obj, int slot, const std::vector<EkoValue>& args) {
    if (!obj.isInstance()) return EkoValue::nil_();
    auto& vt = eko_vtables();
    int id = obj.objPtr->vtableId;
    if (id < 0 || id >= (int)vt.size()) return EkoValue::nil_();
    if (slot < 0 || slot >= (int)vt[id].slots.size() || !vt[id].slots[slot]) return EkoValue::nil_();
    return vt[id].slots[slot](obj, args);
}

inline EkoValue eko_len(const EkoValue& v) {
    if (v.isVec()) return EkoValue::number((double)v.vecPtr->items.size());
    if (v.isMap()) return EkoValue::number((double)v.mapPtr->items.size());
    if (v.type == EkoValue::T::STR) return EkoValue::number((double)v.str.size());
    return EkoValue::number(0);
}

inline EkoValue eko_append(const EkoValue& arr, const EkoValue& v) {
    if (!arr.isVec()) return arr;
    EkoValue r = arr;
    if (r.vecPtr.use_count() > 1) {
        auto nv = std::make_shared<EkoVec>();
        nv->items = r.vecPtr->items;
        r.vecPtr = nv;
    }
    r.vecPtr->items.push_back(v);
    return r;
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
