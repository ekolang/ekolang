#ifndef OBJECT_HPP
#define OBJECT_HPP

#include "Value.hpp"
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <mutex>
#include <condition_variable>

enum class ObjectType : uint8_t {
    STRING,
    ARRAY,
    MAP,
    FUNCTION,
    CLOSURE,
    CHANNEL,
};

// 8.3 VM 对象接入 GC：工厂函数在传入 gc 时改用 gc->allocateRaw 并把对象挂入 GC 链。
// 仅前向声明：方法体（调用 gc.mark/allocateRaw）在 Object.cpp 中定义，避免与 GC.hpp 循环包含。
class GarbageCollector;

struct Object {
    ObjectType type;
    uint8_t marked;
    uint32_t size;
    Object* next;

    Object() : type(ObjectType::STRING), marked(0), size(0), next(nullptr) {}
    Object(ObjectType t) : type(t), marked(0), size(0), next(nullptr) {}
};

struct StringObject : Object {
    uint32_t length;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    char chars[0];
#pragma GCC diagnostic pop

    static StringObject* create(const char* str, uint32_t len) {
        size_t total = sizeof(StringObject) + len + 1;
        char* mem = new char[total];
        StringObject* obj = reinterpret_cast<StringObject*>(mem);
        obj->type = ObjectType::STRING;
        obj->marked = 0;
        obj->size = static_cast<uint32_t>(total);
        obj->next = nullptr;
        obj->length = len;
        std::memcpy(obj->chars, str, len);
        obj->chars[len] = '\0';
        return obj;
    }

    static StringObject* create(const char* str) {
        return create(str, static_cast<uint32_t>(std::strlen(str)));
    }

    // 8.3：走 GC 分配，对象被 GC 追踪与回收。定义见 core/Object.cpp（需完整 GarbageCollector 类型）。
    static StringObject* create(const char* str, uint32_t len, GarbageCollector* gc);
    static StringObject* create(const char* str, GarbageCollector* gc);

    const char* c_str() const { return chars; }
    std::string str() const { return std::string(chars, length); }
};

struct ArrayObject : Object {
    uint32_t capacity;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    Value elements[0];
#pragma GCC diagnostic pop

    static ArrayObject* create(uint32_t cap) {
        size_t total = sizeof(ArrayObject) + cap * sizeof(Value);
        char* mem = new char[total];
        ArrayObject* obj = reinterpret_cast<ArrayObject*>(mem);
        obj->type = ObjectType::ARRAY;
        obj->marked = 0;
        obj->size = static_cast<uint32_t>(total);
        obj->next = nullptr;
        obj->capacity = cap;
        for (uint32_t i = 0; i < cap; ++i) {
            new (&obj->elements[i]) Value();
        }
        return obj;
    }

    // 8.3：走 GC 分配（定义见 GC.hpp）。
    static ArrayObject* create(uint32_t cap, GarbageCollector* gc);

    Value get(uint32_t index) const {
        if (index < capacity) return elements[index];
        return Value();
    }

    void set(uint32_t index, Value val) {
        if (index < capacity) elements[index] = val;
    }
};

struct MapObject : Object {
    struct Entry {
        char* key;
        Value value;
        Entry* next;
    };

    Entry** buckets;
    uint32_t bucket_count;
    uint32_t entry_count;

    static MapObject* create(uint32_t bucket_cap = 16) {
        size_t total = sizeof(MapObject) + bucket_cap * sizeof(Entry*);
        char* mem = new char[total];
        MapObject* obj = reinterpret_cast<MapObject*>(mem);
        obj->type = ObjectType::MAP;
        obj->marked = 0;
        obj->size = static_cast<uint32_t>(total);
        obj->next = nullptr;
        obj->buckets = reinterpret_cast<Entry**>(obj + 1);
        obj->bucket_count = bucket_cap;
        obj->entry_count = 0;
        for (uint32_t i = 0; i < bucket_cap; ++i) {
            obj->buckets[i] = nullptr;
        }
        return obj;
    }

    // 8.3：走 GC 分配（定义见 GC.hpp）。
    static MapObject* create(uint32_t bucket_cap, GarbageCollector* gc);

    Value get(const char* key) const {
        uint32_t hash = 0;
        for (const char* p = key; *p; ++p) {
            hash = hash * 31 + *p;
        }
        uint32_t idx = hash % bucket_count;
        Entry* entry = buckets[idx];
        while (entry) {
            if (std::strcmp(entry->key, key) == 0) {
                return entry->value;
            }
            entry = entry->next;
        }
        return Value();
    }

    void set(const char* key, Value val) {
        uint32_t hash = 0;
        for (const char* p = key; *p; ++p) {
            hash = hash * 31 + *p;
        }
        uint32_t idx = hash % bucket_count;
        Entry* entry = buckets[idx];
        while (entry) {
            if (std::strcmp(entry->key, key) == 0) {
                entry->value = val;
                return;
            }
            entry = entry->next;
        }
        Entry* newEntry = new Entry();
        newEntry->key = new char[std::strlen(key) + 1];
        std::strcpy(newEntry->key, key);
        newEntry->value = val;
        newEntry->next = buckets[idx];
        buckets[idx] = newEntry;
        entry_count++;
    }

    // 字段名哈希（与 set/get 同算法），供内联缓存复用偏移。
    static inline uint32_t hashKey(const char* key) {
        uint32_t hash = 0;
        for (const char* p = key; *p; ++p) {
            hash = hash * 31 + *p;
        }
        return hash;
    }

    static inline uint32_t bucketIndex(const char* key, uint32_t bucketCount) {
        return hashKey(key) % bucketCount;
    }

    // 返回 key 对应值的槽位指针（不存在则返回 nullptr，便于 set 直接写回）。
    Value* getSlot(const char* key) {
        uint32_t idx = bucketIndex(key, bucket_count);
        Entry* entry = buckets[idx];
        while (entry) {
            if (std::strcmp(entry->key, key) == 0) {
                return &entry->value;
            }
            entry = entry->next;
        }
        // 不存在则新建条目（set 语义）
        Entry* newEntry = new Entry();
        newEntry->key = new char[std::strlen(key) + 1];
        std::strcpy(newEntry->key, key);
        newEntry->value = Value();
        newEntry->next = buckets[idx];
        buckets[idx] = newEntry;
        entry_count++;
        return &newEntry->value;
    }

    const Value* getSlot(const char* key) const {
        uint32_t idx = bucketIndex(key, bucket_count);
        Entry* entry = buckets[idx];
        while (entry) {
            if (std::strcmp(entry->key, key) == 0) {
                return &entry->value;
            }
            entry = entry->next;
        }
        return nullptr;
    }

    // 单态热路径：调用方已确认 key 命中缓存，直接按桶定位。
    Value* getByHash(const char* key, uint32_t /*hint*/) {
        uint32_t idx = bucketIndex(key, bucket_count);
        Entry* entry = buckets[idx];
        while (entry) {
            if (std::strcmp(entry->key, key) == 0) {
                return &entry->value;
            }
            entry = entry->next;
        }
        return nullptr;
    }

    bool has(const char* key) const {
        uint32_t hash = 0;
        for (const char* p = key; *p; ++p) {
            hash = hash * 31 + *p;
        }
        uint32_t idx = hash % bucket_count;
        Entry* entry = buckets[idx];
        while (entry) {
            if (std::strcmp(entry->key, key) == 0) {
                return true;
            }
            entry = entry->next;
        }
        return false;
    }
};

struct ChannelObject : Object {
    std::vector<Value> buffer;
    size_t capacity;
    bool closed;
    mutable std::mutex chan_mutex;
    std::condition_variable chan_cv;

    static ChannelObject* create(size_t cap = 0) {
        ChannelObject* obj = new ChannelObject();
        obj->type = ObjectType::CHANNEL;
        obj->marked = 0;
        obj->size = sizeof(ChannelObject);
        obj->next = nullptr;
        obj->capacity = cap;
        obj->closed = false;
        if (cap > 0) obj->buffer.reserve(cap);
        return obj;
    }

    bool send(const Value& val) {
        std::lock_guard<std::mutex> lock(chan_mutex);
        if (closed) return false;
        if (capacity > 0 && buffer.size() >= capacity) return false;
        buffer.push_back(val);
        chan_cv.notify_one();
        return true;
    }

    bool trySend(const Value& val) {
        std::lock_guard<std::mutex> lock(chan_mutex);
        if (closed) return false;
        if (capacity > 0 && buffer.size() >= capacity) return false;
        buffer.push_back(val);
        chan_cv.notify_one();
        return true;
    }

    bool recv(Value& val) {
        std::unique_lock<std::mutex> lock(chan_mutex);
        if (!buffer.empty()) {
            val = buffer.front();
            buffer.erase(buffer.begin());
            return true;
        }
        if (closed) return false;
        return false;
    }

    bool blockingRecv(Value& val) {
        std::unique_lock<std::mutex> lock(chan_mutex);
        chan_cv.wait(lock, [this]{ return !buffer.empty() || closed; });
        if (!buffer.empty()) {
            val = buffer.front();
            buffer.erase(buffer.begin());
            return true;
        }
        return false;
    }

    bool isEmpty() const {
        std::lock_guard<std::mutex> lock(chan_mutex);
        return buffer.empty();
    }

    bool isClosed() const {
        std::lock_guard<std::mutex> lock(chan_mutex);
        return closed;
    }

    void close() {
        std::lock_guard<std::mutex> lock(chan_mutex);
        closed = true;
        chan_cv.notify_all();
    }
};

struct FunctionObject : Object {
    uint8_t* bytecode;
    size_t bytecode_size;
    uint8_t arity;
    char name[32];

    static FunctionObject* create(const char* funcName, uint8_t args) {
        FunctionObject* obj = new FunctionObject();
        obj->type = ObjectType::FUNCTION;
        obj->marked = 0;
        obj->size = sizeof(FunctionObject);
        obj->next = nullptr;
        obj->arity = args;
        obj->bytecode = nullptr;
        obj->bytecode_size = 0;
        std::strncpy(obj->name, funcName, sizeof(obj->name) - 1);
        obj->name[sizeof(obj->name) - 1] = '\0';
        return obj;
    }
};

struct ClosureObject : Object {
    FunctionObject* func;
    Value* upvalues;
    uint8_t upvalue_count;
    uint8_t fnIdx;  // 在 function_table 中的索引 (-1=未关联)

    static ClosureObject* create(FunctionObject* fn) {
        ClosureObject* obj = new ClosureObject();
        obj->type = ObjectType::CLOSURE;
        obj->marked = 0;
        obj->size = sizeof(ClosureObject);
        obj->next = nullptr;
        obj->func = fn;
        obj->upvalue_count = 0;
        obj->upvalues = nullptr;
        obj->fnIdx = 0xFF;
        return obj;
    }

    // 7.2 闭包捕获：拷贝编译期记录的 upvalue 列表，填充 upvalues
    static ClosureObject* create(FunctionObject* fn, const Value* captured, uint8_t count) {
        ClosureObject* obj = new ClosureObject();
        obj->type = ObjectType::CLOSURE;
        obj->marked = 0;
        obj->size = sizeof(ClosureObject);
        obj->next = nullptr;
        obj->func = fn;
        obj->upvalue_count = count;
        obj->fnIdx = 0xFF;
        if (count > 0 && captured) {
            obj->upvalues = new Value[count];
            for (uint8_t i = 0; i < count; ++i) {
                obj->upvalues[i] = captured[i];
            }
        } else {
            obj->upvalues = nullptr;
        }
        return obj;
    }
};

// 7.1 类型闭环：Value 的对象类型访问实现（此处已知 Object 完整定义）
inline ObjectType Value::objectType() const {
    if (type == ValueType::OBJECT && as_object) {
        return static_cast<Object*>(as_object)->type;
    }
    return static_cast<ObjectType>(0xFF); // 非对象哨兵
}

inline const char* Value::typeName() const {
    switch (type) {
        case ValueType::NIL: return "nil";
        case ValueType::INT: return "int";
        case ValueType::FLOAT: return "float";
        case ValueType::BOOL: return "bool";
        case ValueType::OBJECT: {
            Object* obj = static_cast<Object*>(as_object);
            if (!obj) return "object";
            switch (obj->type) {
                case ObjectType::STRING: return "string";
                case ObjectType::ARRAY: return "array";
                case ObjectType::MAP: return "map";
                case ObjectType::FUNCTION: return "function";
                case ObjectType::CLOSURE: return "closure";
                case ObjectType::CHANNEL: return "channel";
            }
            return "object";
        }
    }
    return "unknown";
}

#endif
