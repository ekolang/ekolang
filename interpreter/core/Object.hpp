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
    SOCKET,   // 网络套接字（配合 runtime/ 的 park/resume I/O）
    TASK,     // 协程句柄
};

// `__` 开头的键是**语言内建的**，不是程序数据：不参与 print、range、len。
//
// 目前只有 `__type` 一个 —— class 实例靠它记着自己的类名（见
// dispatchTypeTag）。语言里没有指针也没有 vtable，实例就是一个普通 map，
// 唯一的类型线索就是这个保留键。把它藏起来，实例在用户眼里就等于
// 「他自己写的那些字段的那个 map」，不会有半路冒出来的 `{__type: Idle}`。
//
// 用 `__` 前缀（Python 的 dunder 风格）而不是别的，是为了让用户自己造元数据时
// 有个明确的「这块别碰」信号；真想读 `m["__type"]` 仍然读得到。
// 2026-09-30 13:44 踩过的坑：这份和 backends/eko_runtime.h 里的同名函数
// 都是 inline，main.cpp 同时 include 两个头 → 同一 TU 里重定义，整个项目编译不过。
// 当时两边加了个共用的宏守卫；后来 eko_runtime.h 那边把函数改名了，冲突不存在了，
// 所以这里的守卫已撤掉。**教训见 13 步文档 §4.7**：在 header 里放 inline 小工具时，
// 名字要么和别的 header 里的错开，要么放进一个共享的小头 —— 重名 inline 只有在
// 「同时 include 两个头的那个 TU」里才炸，往往不是正在改的那个人跑到的。
inline bool isHiddenKey(const char* k) { return k && k[0] == '_' && k[1] == '_'; }

// GC 接入点：**只**声明 IGC 前向，不 include 任何 GC 头，也不含任何 GC 实现。
//
// 为什么是接口 IGC 而不是 GC 的具体实现类（2026-09-30 改，GC 库化 M1）：
//   原来这里前向声明的是 GC 的**具体类名**，于是「换 GC 实现」必须改本文件 ——
//   而 Object.hpp 是最底层、被 include 最多、改一处炸一片的头。
//   GC 要降级成可替换的库，本文件对 GC 的依赖就必须只剩接口。
//   IGC 定义在 core/IGC.hpp（属于并行的实现线），这里只前向声明以避免循环包含。
//
// 三个带 gc 参数的 create 重载**只在这里声明**，实现在 core/ObjectFactory.hpp。
// 分家的理由：Object.hpp 是纯值/对象定义，不该知道 GC 的存在；
// ObjectFactory.hpp 是「对象创建」这一层的关注点，依赖 IGC 是合理的。
// 旧注释说定义在 core/Object.cpp —— 那个文件**不存在**（定义当时在 vm/GC.hpp 尾部），
// 2026-09-30 核实。
class IGC;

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

    // 走 GC 分配：内存从 gc 拿，对象在返回前**已经挂进 GC 链表**。
    // 实现在 core/ObjectFactory.hpp（含 IGC 完整定义）。
    // 拿 IGC* 而不是 GC 具体类型 —— 见本文件顶部 IGC 前向声明处的说明。
    static StringObject* create(const char* str, uint32_t len, IGC* gc);
    static StringObject* create(const char* str, IGC* gc);

    const char* c_str() const { return chars; }
    std::string str() const { return std::string(chars, length); }

    // 从字节下标 i 开始的 UTF-8 码点长度；i 落在后续字节（0b10xxxxxx）上、
    // 序列被截断、或越界时返回 0。用于 s[i] 取「完整一个字符」而不是「一个字节」。
    static uint32_t seqLenAt(const char* s, uint32_t len, uint32_t i) {
        if (i >= len) return 0;
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) return 1;              // ASCII
        if (c < 0xC0) return 0;              // 续字节或非法起始字节
        uint32_t n = (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
        if (i + n > len) return 0;           // 被 '\0' 截断
        for (uint32_t k = 1; k < n; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return 0;
        }
        return n;
    }
};

struct ArrayObject : Object {
    // length   = 逻辑长度（元素个数），也就是 len() 的返回值
    // capacity = 已分配的槽位数，>= length。两者分离是为了给下标写入留出
    //            原地扩容的余量。
    //
    // 以前只有 capacity 且它同时充当长度，于是：
    //   * `var b = []; b[0] = 5` 里 set() 发现 0 >= capacity(0) 就把赋值丢掉，
    //     之后 len(b) 仍是 0、b[0] 也读不回 5 —— 数据凭空消失且无任何提示；
    //   * 而 GC 把对象指针直接当分配基址（sweep 里 delete[] (char*)obj），
    //     没有基址边表，所以「搬移元素、原地扩容」在当前 GC 下做不到，
    //     只能换个对象 —— 那又会让 `q = p; p[3] = 4` 之后 q 看不到这次写入，
    //     和界内写入（原地、别名可见）自相矛盾。
    // 于是这里预分配 capacity = length*2 + 4 的槽位：常见的越界下标（空数组
    // 写 [0]、3 元素数组写 [5]）都落在余量内，**对象身份不变、别名可见**。
    // 只有下标远超余量时才需要换对象，那条路径由调用方（op_set_elem）处理。
    uint32_t length;
    uint32_t capacity;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
    Value elements[0];
#pragma GCC diagnostic pop

    // 逻辑长度 n 需要的槽位数（几何增长 + 固定余量）
    static uint32_t slotsFor(uint32_t n) { return n * 2 + 4; }

    static ArrayObject* create(uint32_t cap) {
        uint32_t alloc = slotsFor(cap);
        size_t total = sizeof(ArrayObject) + alloc * sizeof(Value);
        char* mem = new char[total];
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
        return obj;
    }

    // 走 GC 分配（实现在 core/ObjectFactory.hpp）。返回前已挂进 GC 链表。
    static ArrayObject* create(uint32_t cap, IGC* gc);

    Value get(uint32_t index) const {
        if (index < length) return elements[index];
        return Value();
    }

    // 返回 true 表示写进去了（界内或落在预分配余量内，已顺带扩展 length）
    bool set(uint32_t index, Value val) {
        if (index < length) { elements[index] = val; return true; }
        if (index < capacity) {           // 余量内：原地扩展，对别名可见
            elements[index] = val;
            length = index + 1;
            return true;
        }
        return false;                      // 超出已分配槽位，调用方需换对象
    }

    // 能否在**不换对象**的前提下写到这个下标
    bool canGrowTo(uint32_t index) const { return index < capacity; }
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
    // `__` 开头的内建键条数（目前只有 `__type`）。len / range 看到的
    // 是 entry_count - hidden_count，所以「用户以为的 map」和真实存储差这一条。
    // 单独记一个计数而不是每次 len 现场扫桶链，是为了不把 O(1) 的 len
    // 退化成 O(n) —— set/remove 里顺手维护，代价是两次比较。
    uint32_t hidden_count;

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
        obj->hidden_count = 0;
        for (uint32_t i = 0; i < bucket_cap; ++i) {
            obj->buckets[i] = nullptr;
        }
        return obj;
    }

    // 走 GC 分配（实现在 core/ObjectFactory.hpp）。返回前已挂进 GC 链表。
    static MapObject* create(uint32_t bucket_cap, IGC* gc);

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
        if (isHiddenKey(key)) hidden_count++;
    }

    // 用户可见的条目数：len / range 用这个，而不是 entry_count。
    // 差的那几条是 `__type` 这类内建键 —— 它们是语言的实现细节，不该
    // 出现在「我这个 map 有几个东西」这个问题里。
    uint32_t visibleCount() const { return entry_count - hidden_count; }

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
        if (isHiddenKey(key)) hidden_count++;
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

    // 只查不建：找不到返回 nullptr。
    //
    // 必须与 getSlot 分开。getSlot 找不到时会**建槽并插入一个 nil**，
    // 那是写入该有的行为；但读取用它就出事了：
    //     m := {"a": 1}
    //     k := "zzz"
    //     print(m[k])     // nil  ← 看着对
    //     print(len(m))    // 2    ← 多了一条！
    //     print(has(m,"zzz"))  // true ← 更糟，读操作把存在性改了
    // 一个「读」把 map 改了，后面所有遍历/长度/has 的结果都跟着错。
    // （op_get_elem 的 MAP 分支踩过这个坑，见 VMOptimized 同处注释。）
    const Value* find(const char* key) const {
        uint32_t idx = bucketIndex(key, bucket_count);
        for (Entry* entry = buckets[idx]; entry; entry = entry->next) {
            if (std::strcmp(entry->key, key) == 0) return &entry->value;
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

    // 删除一个 key。返回是否真的删掉了东西（key 不存在返回 false）。
    //
    // 为什么要**摘链并释放**，而不是只把 entry->value 置 nil：
    //   - 只置 nil 的话 entry 还挂在桶链上，entry_count 不变，
    //     于是 len(m) 仍然算它 —— 「删了但长度没变」，是假删除。
    //   - has() 也会继续返回 true。
    // 两者都会让「删除成功」这个结论无法验证。
    //
    // 释放方式与 MapObject::create 分配的形态对应：
    //   Entry 是 `new Entry()`，key 是 `new char[...]`，两者都不受 GC 管辖，
    // 所以这里必须手动 delete。**不能**碰 entry->value —— 里面的对象
    // 由 GC 自己管，摘掉这个引用之后它自然变成不可达，交给 GC 回收。
    //
    // （顺带说明：GC::sweep 释放整块 map 内存时并**不**回收 Entry/key，
    // 那是既有泄漏，不是这里引入的。这里正常释放反而比那条路径干净。）
    bool remove(const char* key) {
        uint32_t idx = bucketIndex(key, bucket_count);
        Entry** link = &buckets[idx];
        while (*link) {
            if (std::strcmp((*link)->key, key) == 0) {
                Entry* dead = *link;
                *link = dead->next;
                // 顺序要紧：hidden_count 得在 delete 之前判完，key 得在
                // delete[] 之前判完 —— 都是 use-after-free。
                bool hidden = isHiddenKey(dead->key);
                delete[] dead->key;
                delete dead;
                entry_count--;
                if (hidden) hidden_count--;
                return true;
            }
            link = &(*link)->next;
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

// 闭包捕获的「共享单元」（cell）。
//
// 为什么需要它：闭包要能**写回**外层变量，就必须和外层共用同一个存储位置。
// 原来 ClosureObject 里放的是 `Value*` —— 创建闭包时把外层局部量的值**拷一份**
// 进去。于是
//     n := 0
//     func inc() { n = n + 1 }
//     inc(); inc()
//     print(n)          // 期望 2，实际 0
// 写只写进了闭包自己的副本，外层那个 n 一动不动。两个闭包之间也不共享：
//     func inc() { n = n + 1 }   func dec() { n = n - 1 }
// 各自持有一份 n 的快照，inc 和 dec 互相看不见。
//
// 改成共享单元之后，外层帧的槽位和闭包都指向同一个 Upvalue，读写自然互通。
// 代价是外层帧的 LOAD_LOCAL / STORE_LOCAL 要能识别「这个槽已经被装箱」，
// 从单元里读写而不是直接读写 call_stack —— 见 VMOptimized 的 op_load_local。
struct Upvalue {
    Value value;
    explicit Upvalue(const Value& v) : value(v) {}
};

struct ClosureObject : Object {
    FunctionObject* func;
    // 每个元素是一个**共享**单元，不是值的副本。
    Upvalue** upvalues;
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

    // 7.2 闭包捕获：把外层帧的**共享单元**接进来。
    //
    // 入参是单元指针数组（由 op_closure 从当前帧的 cells 里取），不是值数组。
    // 单元由外层帧创建并持有，闭包只持引用 —— 所以外层函数返回后闭包仍然
    // 能读到那个变量（Go 的闭包捕获语义）。
    static ClosureObject* create(FunctionObject* fn, Upvalue** cells, uint8_t count) {
        ClosureObject* obj = new ClosureObject();
        obj->type = ObjectType::CLOSURE;
        obj->marked = 0;
        obj->size = sizeof(ClosureObject);
        obj->next = nullptr;
        obj->func = fn;
        obj->upvalue_count = count;
        obj->fnIdx = 0xFF;
        if (count > 0 && cells) {
            obj->upvalues = new Upvalue*[count];
            for (uint8_t i = 0; i < count; ++i) {
                obj->upvalues[i] = cells[i];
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
                case ObjectType::SOCKET: return "socket";
                case ObjectType::TASK: return "task";
            }
            return "object";
        }
    }
    return "unknown";
}

// ---- 方法分派（class / 方法）的数据模型支撑 ----

// 方法分派用的类型标签。`Value::typeName()` 给的是**固有**类型
// （string / array / map / int / ...），但 class 造出来的实例自带
// `__type`，那个才是分派依据 —— 否则所有 class 实例都只会被当成普通
// map，永远找不到自己的方法。
//
// 返回 std::string 而不是 const char*：`__type` 存在堆上的 StringObject 里，
// 没有可长期持有的裸指针（对象会被 GC 搬走或回收）。
inline std::string dispatchTypeTag(const Value& v) {
    if (v.isObject()) {
        Object* obj = static_cast<Object*>(v.getObject());
        if (obj && obj->type == ObjectType::MAP) {
            // 用 find 而不是 get：读一个不存在的 `__type` 不该顺手把槽建出来。
            const Value* t = static_cast<const MapObject*>(obj)->find("__type");
            if (t && t->isObject()) {
                Object* so = static_cast<Object*>(t->getObject());
                if (so && so->type == ObjectType::STRING) {
                    return std::string(static_cast<StringObject*>(so)->c_str());
                }
            }
        }
    }
    return v.typeName();
}

#endif
