#ifndef GENERIC_HPP
#define GENERIC_HPP

#include <string>
#include <unordered_map>
#include <vector>
#include <functional>
#include <memory>

struct TypeInfo {
    std::string name;
    size_t size;
    std::function<void*(void*)> copyFunc;
    std::function<void(void*)> destroyFunc;

    TypeInfo() : name(""), size(0), copyFunc(nullptr), destroyFunc(nullptr) {}

    TypeInfo(const std::string& n, size_t s,
             std::function<void*(void*)> copy,
             std::function<void(void*)> destroy)
        : name(n), size(s), copyFunc(copy), destroyFunc(destroy) {}

    bool isValid() const { return !name.empty(); }
};

class TypeRegistry {
public:
    static TypeRegistry& instance() {
        static TypeRegistry reg;
        return reg;
    }

    void registerType(const std::string& name, const TypeInfo& info) {
        types[name] = info;
    }

    const TypeInfo* getType(const std::string& name) const {
        auto it = types.find(name);
        if (it != types.end()) return &it->second;
        return nullptr;
    }

    bool hasType(const std::string& name) const {
        return types.find(name) != types.end();
    }

private:
    TypeRegistry() {}

    std::unordered_map<std::string, TypeInfo> types;
};

template<typename T>
struct GenericType {
    using ValueType = T;
    ValueType value;

    GenericType() : value() {}
    GenericType(const ValueType& v) : value(v) {}

    ValueType& get() { return value; }
    const ValueType& get() const { return value; }

    void set(const ValueType& v) { value = v; }
};

template<typename T>
class GenericPtr {
public:
    GenericPtr() : ptr(nullptr), typeInfo(nullptr) {}

    GenericPtr(T* p, const TypeInfo* info) : ptr(p), typeInfo(info) {}

    GenericPtr(const GenericPtr& other) {
        if (other.ptr && other.typeInfo && other.typeInfo->copyFunc) {
            ptr = other.typeInfo->copyFunc(other.ptr);
            typeInfo = other.typeInfo;
        } else {
            ptr = other.ptr;
            typeInfo = other.typeInfo;
        }
    }

    ~GenericPtr() {
        if (ptr && typeInfo && typeInfo->destroyFunc) {
            typeInfo->destroyFunc(ptr);
        }
    }

    T* get() { return ptr; }
    const T* get() const { return ptr; }

    const TypeInfo* getTypeInfo() const { return typeInfo; }

    explicit operator bool() const { return ptr != nullptr; }

private:
    T* ptr;
    const TypeInfo* typeInfo;
};

#define REGISTER_TYPE(T, typeName) \
    TypeRegistry::instance().registerType(typeName, TypeInfo( \
        typeName, \
        sizeof(T), \
        [](void* p) -> void* { return new T(*(T*)p); }, \
        [](void* p) { delete (T*)p; } \
    ));

#define REGISTER_PRIMITIVE_TYPE(T, typeName) \
    TypeRegistry::instance().registerType(typeName, TypeInfo( \
        typeName, \
        sizeof(T), \
        [](void* p) -> void* { T* copy = new T; *copy = *(T*)p; return copy; }, \
        [](void* p) { delete (T*)p; } \
    ));

#endif
