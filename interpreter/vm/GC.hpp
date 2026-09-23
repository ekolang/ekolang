#ifndef GC_HPP
#define GC_HPP

#include "../core/Value.hpp"
#include "../core/Object.hpp"
#include <vector>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <functional>

// 受控 OOM（8.2）：分配在 GC 后仍无法满足上限时抛出，由 VM 转译为 RE_RUNTIME 错误，
// 而非任由 new 抛出 std::bad_alloc 导致进程崩溃。
struct OutOfMemoryError : std::runtime_error {
    explicit OutOfMemoryError(size_t requested)
        : std::runtime_error("OutOfMemory: requested " + std::to_string(requested) +
                             " bytes but heap limit reached after GC"),
          requested(requested) {}
    size_t requested;
};

class GarbageCollector {
public:
    struct Stats {
        size_t bytes_allocated;
        size_t bytes_freed;
        size_t objects_alive;
        size_t gc_count;
    };

    // 供 VM 的 root tracer 在 GC 根遍历回调中标记对象（8.1）
    void markValue(Value& val);

private:
    Object* objects_head;
    std::vector<Value*> roots;
    std::vector<std::pair<Value*, size_t>> root_ranges;  // 连续 Value 区间（register 表等）
    std::function<void(GarbageCollector&)> root_tracer;  // 非连续结构的根遍历回调
    size_t bytes_allocated;
    size_t next_gc_threshold;
    size_t max_heap;          // 8.5 内存上限：0 表示不限制
    bool gc_on_oom;           // 分配失败前是否先触发一次 collect()
    Stats stats;

    static constexpr size_t DEFAULT_THRESHOLD = 1024 * 1024;

    void markObject(Object* obj);
    void sweep();
    void markAll();

    // 判断单次分配 size 字节后是否超过上限；超过且仍超则抛受控 OOM。
    void ensureCapacity(size_t size);

public:
    GarbageCollector();
    ~GarbageCollector();

    void addRoot(Value* root);
    void removeRoot(Value* root);

    // 注册一段连续的 Value 内存（如寄存器数组、调用栈、常量表）为根集，
    // 避免逐个元素调用 addRoot 的开销。
    void addRootRange(Value* base, size_t count);
    void removeRootRange(Value* base);

    // 注册一个根遍历回调，用于遍历非连续结构（如全局表、动态调用栈、常量表）。
    void setRootTracer(std::function<void(GarbageCollector&)> tracer) { root_tracer = std::move(tracer); }

    template<typename T>
    T* allocate() {
        size_t size = sizeof(T);
        ensureCapacity(size);

        // 与 allocateRaw 路径一致：用 char[] 分配 + 定位构造，保证 sweep/析构用 delete[] 配对。
        void* mem = allocateRaw(size);
        T* obj = new (mem) T();
        obj->next = objects_head;
        objects_head = obj;
        stats.objects_alive++;
        return obj;
    }

    void* allocateRaw(size_t size);
    void deallocateRaw(void* ptr, size_t size);

    // 8.3 把已在 allocateRaw 分配内存上构造好的对象接入 GC 链（设置 next 头插）。
    void registerObject(Object* obj);

    void collect();
    void setThreshold(size_t threshold);

    // 8.5 设定堆上限（0 = 不限制）。设置时会立即校验当前已用不超过上限。
    void setMaxHeap(size_t maxBytes);
    size_t getMaxHeap() const { return max_heap; }

    // 8.2 分配失败前是否先回收（默认开启），用于受控 OOM。
    void setGcOnOom(bool enable) { gc_on_oom = enable; }

    const Stats& getStats() const { return stats; }
    size_t getBytesAllocated() const { return bytes_allocated; }
};

inline GarbageCollector::GarbageCollector()
    : objects_head(nullptr)
    , bytes_allocated(0)
    , next_gc_threshold(DEFAULT_THRESHOLD)
    , max_heap(0)
    , gc_on_oom(true) {
    stats.bytes_allocated = 0;
    stats.bytes_freed = 0;
    stats.objects_alive = 0;
    stats.gc_count = 0;
}

inline void GarbageCollector::ensureCapacity(size_t size) {
    bool over = (max_heap > 0) && (bytes_allocated + size > max_heap);
    if (!over) return;

    // 8.2 受控 OOM：先尝试回收，回收后仍超上限再以清晰错误失败，避免进程崩溃。
    if (gc_on_oom) {
        collect();
        if (max_heap == 0 || bytes_allocated + size <= max_heap) return;
    }
    throw OutOfMemoryError(size);
}

inline GarbageCollector::~GarbageCollector() {
    Object* obj = objects_head;
    while (obj) {
        Object* next = obj->next;
        char* mem = reinterpret_cast<char*>(obj);
        delete[] mem;
        obj = next;
    }
}

inline void GarbageCollector::addRoot(Value* root) {
    roots.push_back(root);
}

inline void GarbageCollector::removeRoot(Value* root) {
    for (auto it = roots.begin(); it != roots.end(); ++it) {
        if (*it == root) {
            roots.erase(it);
            break;
        }
    }
}

inline void GarbageCollector::addRootRange(Value* base, size_t count) {
    root_ranges.push_back({base, count});
}

inline void GarbageCollector::removeRootRange(Value* base) {
    for (auto it = root_ranges.begin(); it != root_ranges.end(); ++it) {
        if (it->first == base) {
            root_ranges.erase(it);
            break;
        }
    }
}

inline void GarbageCollector::markObject(Object* obj) {
    if (!obj || obj->marked) return;
    obj->marked = 1;

    switch (obj->type) {
        case ObjectType::ARRAY: {
            ArrayObject* arr = static_cast<ArrayObject*>(obj);
            for (uint32_t i = 0; i < arr->capacity; ++i) {
                markValue(arr->elements[i]);
            }
            break;
        }
        case ObjectType::MAP: {
            MapObject* map = static_cast<MapObject*>(obj);
            for (uint32_t i = 0; i < map->bucket_count; ++i) {
                MapObject::Entry* entry = map->buckets[i];
                while (entry) {
                    markValue(entry->value);
                    entry = entry->next;
                }
            }
            break;
        }
        case ObjectType::CLOSURE: {
            ClosureObject* closure = static_cast<ClosureObject*>(obj);
            if (closure->upvalues) {
                for (uint8_t i = 0; i < closure->upvalue_count; ++i) {
                    markValue(closure->upvalues[i]);
                }
            }
            break;
        }
        default:
            break;
    }
}

inline void GarbageCollector::markValue(Value& val) {
    if (val.isObject()) {
        markObject(static_cast<Object*>(val.getObject()));
    }
}

inline void GarbageCollector::markAll() {
    for (Value* root : roots) {
        markValue(*root);
    }
    for (auto& range : root_ranges) {
        for (size_t i = 0; i < range.second; ++i) {
            markValue(range.first[i]);
        }
    }
    if (root_tracer) root_tracer(*this);
}

inline void GarbageCollector::sweep() {
    Object** ptr = &objects_head;
    while (*ptr) {
        Object* obj = *ptr;
        if (obj->marked) {
            obj->marked = 0;
            ptr = &obj->next;
        } else {
            *ptr = obj->next;
            size_t objSize = obj->size > 0 ? obj->size : sizeof(Object);
            bytes_allocated -= objSize;
            stats.bytes_allocated -= objSize;
            stats.bytes_freed += objSize;
            stats.objects_alive--;
            char* mem = reinterpret_cast<char*>(obj);
            delete[] mem;
        }
    }
}

inline void GarbageCollector::collect() {
    markAll();
    sweep();
    stats.gc_count++;
    next_gc_threshold = bytes_allocated * 2;
    if (next_gc_threshold < DEFAULT_THRESHOLD) {
        next_gc_threshold = DEFAULT_THRESHOLD;
    }
}

inline void* GarbageCollector::allocateRaw(size_t size) {
    if (bytes_allocated + size > next_gc_threshold) {
        collect();
    }
    ensureCapacity(size);
    bytes_allocated += size;
    stats.bytes_allocated += size;
    return new char[size];
}

inline void GarbageCollector::setMaxHeap(size_t maxBytes) {
    max_heap = maxBytes;
    // 设置后立即校验：若已超限，下次分配会触发受控 OOM。
}

inline void GarbageCollector::deallocateRaw(void* ptr, size_t size) {
    bytes_allocated -= size;
    delete[] static_cast<char*>(ptr);
}

inline void GarbageCollector::registerObject(Object* obj) {
    obj->next = objects_head;
    objects_head = obj;
    stats.objects_alive++;
}

inline void GarbageCollector::setThreshold(size_t threshold) {
    next_gc_threshold = threshold;
}

// ===== 8.3 VM 对象接入 GC：工厂的带 gc 重载定义（此处 GarbageCollector 类型完整） =====

inline StringObject* StringObject::create(const char* str, uint32_t len, GarbageCollector* gc) {
    size_t total = sizeof(StringObject) + len + 1;
    char* mem = static_cast<char*>(gc->allocateRaw(total));
    StringObject* obj = reinterpret_cast<StringObject*>(mem);
    obj->type = ObjectType::STRING;
    obj->marked = 0;
    obj->size = static_cast<uint32_t>(total);
    obj->next = nullptr;
    obj->length = len;
    std::memcpy(obj->chars, str, len);
    obj->chars[len] = '\0';
    gc->registerObject(obj);
    return obj;
}

inline StringObject* StringObject::create(const char* str, GarbageCollector* gc) {
    return create(str, static_cast<uint32_t>(std::strlen(str)), gc);
}

inline ArrayObject* ArrayObject::create(uint32_t cap, GarbageCollector* gc) {
    size_t total = sizeof(ArrayObject) + cap * sizeof(Value);
    char* mem = static_cast<char*>(gc->allocateRaw(total));
    ArrayObject* obj = reinterpret_cast<ArrayObject*>(mem);
    obj->type = ObjectType::ARRAY;
    obj->marked = 0;
    obj->size = static_cast<uint32_t>(total);
    obj->next = nullptr;
    obj->capacity = cap;
    for (uint32_t i = 0; i < cap; ++i) {
        new (&obj->elements[i]) Value();
    }
    gc->registerObject(obj);
    return obj;
}

inline MapObject* MapObject::create(uint32_t bucket_cap, GarbageCollector* gc) {
    size_t total = sizeof(MapObject) + bucket_cap * sizeof(MapObject::Entry*);
    char* mem = static_cast<char*>(gc->allocateRaw(total));
    MapObject* obj = reinterpret_cast<MapObject*>(mem);
    obj->type = ObjectType::MAP;
    obj->marked = 0;
    obj->size = static_cast<uint32_t>(total);
    obj->next = nullptr;
    obj->buckets = reinterpret_cast<MapObject::Entry**>(obj + 1);
    obj->bucket_count = bucket_cap;
    obj->entry_count = 0;
    for (uint32_t i = 0; i < bucket_cap; ++i) {
        obj->buckets[i] = nullptr;
    }
    gc->registerObject(obj);
    return obj;
}

#endif
