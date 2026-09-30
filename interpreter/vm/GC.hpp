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

    // 标记阶段的显式工作栈。**不能改成递归**：mark 阶段原来靠
    // markObject -> markValue -> markObject 互递归把整张对象图走一遍，
    // 递归深度等于图深度。实测 10 万层嵌套数组（test/gc_oom.eko）
    // 会在 mark 阶段把 1MB 的线程栈撑爆 -> 0xC00000FD，且**一个字都没打**
    // 就死了（崩在分配途中，不是崩在报错路径上）。
    // 现在改成：入栈时立刻打标记、由 drainMark 迭代展开，
    // 递归深度变成 1，栈上只多一个 vector。
    std::vector<Object*> mark_stack;

    static constexpr size_t DEFAULT_THRESHOLD = 1024 * 1024;

    void markObject(Object* obj);   // 入栈（不再递归）
    void pushMarked(Object* obj);   // 置标记 + 入栈
    void expandMarked(Object* obj); // 把 obj 的子对象入栈（只在 drain 循环里调）
    void drainMark();               // 迭代展开工作栈直到空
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

inline void GarbageCollector::pushMarked(Object* obj) {
    if (!obj || obj->marked) return;
    obj->marked = 1;
    mark_stack.push_back(obj);
}

inline void GarbageCollector::markObject(Object* obj) {
    pushMarked(obj);
}

inline void GarbageCollector::expandMarked(Object* obj) {
    switch (obj->type) {
        case ObjectType::ARRAY: {
            ArrayObject* arr = static_cast<ArrayObject*>(obj);
            // 只标记 length 个元素：capacity 之后的槽位是 nil 余量
            for (uint32_t i = 0; i < arr->length; ++i) {
                if (arr->elements[i].isObject()) {
                    pushMarked(static_cast<Object*>(arr->elements[i].getObject()));
                }
            }
            break;
        }
        case ObjectType::MAP: {
            MapObject* map = static_cast<MapObject*>(obj);
            for (uint32_t i = 0; i < map->bucket_count; ++i) {
                MapObject::Entry* entry = map->buckets[i];
                while (entry) {
                    if (entry->value.isObject()) {
                        pushMarked(static_cast<Object*>(entry->value.getObject()));
                    }
                    entry = entry->next;
                }
            }
            break;
        }
        case ObjectType::CLOSURE: {
            ClosureObject* closure = static_cast<ClosureObject*>(obj);
            if (closure->upvalues) {
                for (uint8_t i = 0; i < closure->upvalue_count; ++i) {
                    // upvalues[i] 是共享单元，读它里面的值来标记。
                    if (closure->upvalues[i] && closure->upvalues[i]->value.isObject()) {
                        pushMarked(static_cast<Object*>(closure->upvalues[i]->value.getObject()));
                    }
                }
            }
            break;
        }
        default:
            break;
    }
}

inline void GarbageCollector::drainMark() {
    while (!mark_stack.empty()) {
        Object* obj = mark_stack.back();
        mark_stack.pop_back();
        expandMarked(obj);
    }
}

inline void GarbageCollector::markValue(Value& val) {
    if (!val.isObject()) return;
    pushMarked(static_cast<Object*>(val.getObject()));
    // 公开 API 的契约是"把 val 可达的对象全标记掉"，所以这里必须自己把
    // 工作栈排空 —— 外部（root_tracer 回调、VM.hpp）逐个调 markValue，
    // 没人会在外面再调一次 drainMark()。
    // 排空的成本不重复：已标记的对象 pushMarked 会直接返回，
    // 第二次起 drain 是个空循环。
    drainMark();
}

inline void GarbageCollector::markAll() {
    mark_stack.clear();
    for (Value* root : roots) {
        if (root->isObject()) pushMarked(static_cast<Object*>(root->getObject()));
    }
    for (auto& range : root_ranges) {
        for (size_t i = 0; i < range.second; ++i) {
            if (range.first[i].isObject()) pushMarked(static_cast<Object*>(range.first[i].getObject()));
        }
    }
    // root_tracer 内部走的是公开的 markValue()，它自带 drain —— 顺带把上面
    // 已入栈的一起排空了，最后这次 drain 通常是空循环。
    if (root_tracer) root_tracer(*this);
    drainMark();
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
    // 与 Object.hpp 里非 GC 版保持一致：按 length 预分配 capacity 个槽位
    uint32_t alloc = slotsFor(cap);
    size_t total = sizeof(ArrayObject) + alloc * sizeof(Value);
    char* mem = static_cast<char*>(gc->allocateRaw(total));
    ArrayObject* obj = reinterpret_cast<ArrayObject*>(mem);
    obj->type = ObjectType::ARRAY;
    obj->marked = 0;
    obj->size = static_cast<uint32_t>(total);
    obj->next = nullptr;
    obj->capacity = alloc;
    obj->length = cap;
    for (uint32_t i = 0; i < alloc; ++i) {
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
    obj->hidden_count = 0;
    for (uint32_t i = 0; i < bucket_cap; ++i) {
        obj->buckets[i] = nullptr;
    }
    gc->registerObject(obj);
    return obj;
}

#endif
