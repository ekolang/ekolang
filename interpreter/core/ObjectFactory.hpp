#ifndef OBJECT_FACTORY_HPP
#define OBJECT_FACTORY_HPP

// 「对象创建」这一层的关注点：把 StringObject / ArrayObject / MapObject 的
// **带 GC 重载**的实现收在这里，实现在 core/ObjectFactory.hpp。
//
// 为什么要从 Object.hpp / GC.hpp 里搬出来（2026-09-30，GC 库化 M1，规格书 §5.4）：
//
//   1. Object.hpp 是最底层、最被广泛 include 的纯值/对象定义头。它一旦前向声明 GC 的
//      **具体实现类**（原来声明的就是那个类名），换 GC 实现就必须改它，而改它会
//      波及所有 include 者。GC 要降级成可替换的库，这一层对 GC 的依赖就必须只剩
//      接口（IGC），而且只剩前向声明。
//
//   2. 实现原来挤在 GC.hpp 尾部。那意味着「谁负责注册对象」这件事的答案是
//      「在 GC 头文件里某个地方」—— 和 GC 算法本身混在一起。搬到 ObjectFactory.hpp
//      之后，答案是「在对象工厂里」，这和对象生命周期是同一个关注点。
//
// 硬指标（规格书 §5.6）：Object.hpp 与本文件里都**不许**出现 GC 具体实现类的名字，
// 各自 grep 计数必须是 0。注意这条对**注释**同样生效 —— 写指标时别把那个类名
// 抄进来，否则自己把计数弄成非 0（本文件 2026-09-30 第一次写就踩了这个）。
//
// 接线要求见 doc/GC-LIBRARY-REFACTOR-M1-OBJECT-FACTORY.md。

#include "Object.hpp"
#include "IGC.hpp"
#include <cstdio>
#include <cstdlib>

namespace eko {
namespace detail {

// 全代码库唯一允许出现「把对象挂进 GC 链表」的地方。
//
// 为什么值得为它单开一个类型，而不是在 create 里直接写 `gc->registerObject(obj)`：
//
//   直接写的话，「注册」是一行**可以被复制、粘贴、误加**的语句。而这个坑已经踩过：
//   VMOptimized.hpp:2021-2036 留着一段 16 行注释警告「不要在这里再调
//   gc.registerObject(arr)，工厂内部已经注册过了」。**注释防不住**——下一个改这行的人
//   不会去读 20 行之外的警告，而且历史上正是因为「op_new_array / op_slice_make 只调
//   create 不调 registerObject、只有 op_multi_return 多画了一笔」才炸的。
//   收进构造函数之后，工厂里**根本没有「可以多画一笔」的地方**。
//
// 密封设计（让重复注册从「靠纪律」变成「拿不到能力」）：
//
//   1. 本结构体在 IGC 里被声明为 friend，所以**只有本结构体**能碰到注册原语。
//   2. registerOnce 是 **private**，只 friend 了 StringObject / ArrayObject / MapObject
//      三个类 —— 也就是只有「自己分配、自己注册」的工厂函数能调它。
//      VM 侧即使 include 了这个头，也**调不到**：私有成员，编译错误。
//   3. 于是「注册」这件事在类型上就是一次性的：一次分配配一次注册。
//      要给第 4 种对象加 GC 重载，必须显式 friend 新的类 —— 改的人会被迫
//      读一遍这段说明，而不是靠猜。
//
// 这一层的边界（重要，不要误读）：
//   本文件只能保证「工厂不会重复注册」。VMOptimized.hpp / VM.hpp 里那 6 处
//   `gc.registerObject(...)` 是**另一条线**（M1-D，VM 独占文件）的活，
//   规格书 §5.6 的硬指标是「VMOptimized.hpp 里 registerObject 出现 0 次」。
//   在那 6 处被改掉、且 IGC 侧把注册原语降为 private 之前，VM 侧仍然**能**
//   重复注册 —— 见上面报告文档 §3 列出的两条待接线改动。
struct ObjectRegistrar {
private:
    // 把一个**刚分配、尚未挂链**的对象挂进 GC 链表。全代码库唯一的一次注册动作。
    //
    // 前置条件：obj 必须是刚分配出来的，**不在** GC 链表里。
    // 违反的后果比「多回收一次」重得多。注册原语是头插：
    //     obj->next = objects_head;  objects_head = obj;
    // 同一个对象被插第二次时 objects_head 已经是它（或它后面那条链），
    // 于是对象链表**成环**（自己是链头时是自环 obj->next == obj；
    //  夹在链中间时是更长的环）。实测（2026-09-30，见报告 §5.3）两种都表现为
    // Windows 0xC0000374 堆损坏：sweep / 析构的遍历会绕回已 delete[] 过的节点。
    // 所以这里**当场判**：宁可立刻带说明中止，也不要留到几百行之后崩在一个
    // 看起来无关的地方。
    //
    // 判据：注册原语是头插，所以「已挂链」等价于 `next != nullptr`。
    //
    // **实测出来的残余漏洞**（不掩饰，报告 §5.3 有复现）：如果这个对象是该 GC
    // 注册的**第一个**对象，第一次注册后 next 仍是 nullptr，第二次调用本函数
    // **检查不出来**，会一路走到成环。要彻底堵上，检查必须放在能看到链表头的
    // 注册原语内部（HeapGC 那一侧），报告 §6.2 给了那 4 行补丁。
    // 本检查的价值是：它把「漏网的」之外绝大多数重复注册在**当场**变成明确的
    // 中止，而不是几百行之后的 0xC0000374。封存（编译错误）才是主防线。
    static void registerOnce(IGC& gc, Object* obj) {
        if (obj->next != nullptr) {
            std::fprintf(stderr,
                         "[eko] FATAL: ObjectFactory: 重复注册 —— 对象 %p 的 next=%p 非空，\n"
                         "       说明它已经在 GC 链表里了。\n"
                         "       工厂内部已注册过，不要再调一次注册原语。\n"
                         "       继续下去链表会出现自环，sweep 时对同一块内存 delete[] 两次。\n",
                         static_cast<void*>(obj), static_cast<void*>(obj->next));
            std::fflush(stderr);
            std::abort();
        }
        gc.registerObjectLocked(obj);
    }

    // 只有「自己分配、自己注册」的工厂函数能调。
    friend class ::StringObject;
    friend class ::ArrayObject;
    friend class ::MapObject;
};

} // namespace detail
} // namespace eko

// ===== 带 GC 重载的实现 =====
//
// 每一步的形状都是「分配 → 初始化（**含 next = nullptr**）→ 注册一次」，
// 和原来在 GC.hpp 尾部的实现逐字等价。差别只有两点：
//   * 内存出口从 GC 的 allocateRaw 换成 IAllocator::alloc（规格书 §5.1/§5.5）；
//   * 注册走 eko::detail::ObjectRegistrar::registerOnce，而不是直接调注册原语。

inline StringObject* StringObject::create(const char* str, uint32_t len, IGC* gc) {
    size_t total = sizeof(StringObject) + len + 1;
    char* mem = static_cast<char*>(gc->alloc(total));
    StringObject* obj = reinterpret_cast<StringObject*>(mem);
    obj->type = ObjectType::STRING;
    obj->marked = 0;
    obj->size = static_cast<uint32_t>(total);
    obj->next = nullptr;
    obj->length = len;
    std::memcpy(obj->chars, str, len);
    obj->chars[len] = '\0';
    eko::detail::ObjectRegistrar::registerOnce(*gc, obj);
    return obj;
}

inline StringObject* StringObject::create(const char* str, IGC* gc) {
    return create(str, static_cast<uint32_t>(std::strlen(str)), gc);
}

inline StringObject* StringObject::createConcat(const char* a, uint32_t la,
                                                const char* b, uint32_t lb, IGC* gc) {
    const uint32_t len = la + lb;
    size_t total = sizeof(StringObject) + len + 1;
    char* mem = static_cast<char*>(gc->alloc(total));
    StringObject* obj = reinterpret_cast<StringObject*>(mem);
    obj->type = ObjectType::STRING;
    obj->marked = 0;
    obj->size = static_cast<uint32_t>(total);
    obj->next = nullptr;
    obj->length = len;
    if (la) std::memcpy(obj->chars, a, la);
    if (lb) std::memcpy(obj->chars + la, b, lb);
    obj->chars[len] = '\0';
    eko::detail::ObjectRegistrar::registerOnce(*gc, obj);
    return obj;
}

inline ArrayObject* ArrayObject::create(uint32_t cap, IGC* gc) {
    // 与 Object.hpp 里非 GC 版保持一致：按 length 预分配 capacity 个槽位
    uint32_t alloc = slotsFor(cap);
    size_t total = sizeof(ArrayObject) + alloc * sizeof(Value);
    char* mem = static_cast<char*>(gc->alloc(total));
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
    eko::detail::ObjectRegistrar::registerOnce(*gc, obj);
    return obj;
}

inline MapObject* MapObject::create(uint32_t bucket_cap, IGC* gc) {
    size_t total = sizeof(MapObject) + bucket_cap * sizeof(MapObject::Entry*);
    char* mem = static_cast<char*>(gc->alloc(total));
    MapObject* obj = reinterpret_cast<MapObject*>(mem);
    obj->type = ObjectType::MAP;
    obj->marked = 0;
    obj->size = static_cast<uint32_t>(total);
    obj->next = nullptr;
    obj->buckets = reinterpret_cast<MapObject::Entry**>(obj + 1);
    obj->bucket_count = bucket_cap;
    obj->entry_count = 0;
    obj->hidden_count = 0;
    obj->index_ptr = nullptr;
    for (uint32_t i = 0; i < bucket_cap; ++i) {
        obj->buckets[i] = nullptr;
    }
    eko::detail::ObjectRegistrar::registerOnce(*gc, obj);
    return obj;
}

#endif
