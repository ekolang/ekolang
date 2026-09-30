#ifndef EKO_CORE_OUT_OF_MEMORY_ERROR_HPP
#define EKO_CORE_OUT_OF_MEMORY_ERROR_HPP

#include <cstddef>
#include <stdexcept>
#include <string>

// 受控 OOM 的异常类型（规格书 §8.2）
//
// ── 为什么单独拆出来 ───────────────────────────────────────────────────────
//
// 目标是让 IAllocator.hpp 处在依赖链的底层（Value.hpp → IAllocator.hpp →
// IGC.hpp），同时 alloc() 失败时能抛出一个**具名**异常。障碍是：具名异常
// 只能写在某个头里，而最自然的家是 interpreter/vm/GC.hpp —— 那会成环：
//
//     IAllocator.hpp ──include──> vm/GC.hpp
//            ▲                        │
//            │                        └──include──> core/Object.hpp
//            └────────── Object.hpp 需要 IAllocator.hpp ──────────┘
//
// 本文件只依赖 <stdexcept> / <string> / <cstddef>，不依赖任何项目头，
// 因此可以被 IAllocator.hpp 无条件包含而不引入任何环。
//
// ── ⚠ 迁移期重复定义：接线前必须处理 ──────────────────────────────────────
//
// interpreter/vm/GC.hpp:12-20 目前**仍然定义着同名同结构的 OutOfMemoryError**。
// 本任务被限定为「纯增量、不改动任何现有文件」，所以那份拷贝无法在此删除。
//
// 后果（必须让接线的那条线知道，否则一定会踩）：
//   任何同时 include 本文件与 vm/GC.hpp 的翻译单元，会得到
//       error: redefinition of 'struct OutOfMemoryError'
//   这是一个**硬错误**，不是警告。而且它不只影响 GC 实现文件：
//   Object.hpp / VMOptimized.hpp 都会 include GC.hpp，所以接线一旦开始，
//   第一个把 IGC.hpp 引进 VM 头的文件就会立刻炸。
//
// 唯一的收口办法（属于 §5.4 的改动范围，GC.hpp 本来就要改）：
//   删除 interpreter/vm/GC.hpp 的第 12-20 行（含那段中文注释与整个 struct），
//   换成 #include "../core/OutOfMemoryError.hpp"。
//   本文件的 message 文本与 requested 字段与原定义逐字一致，
//   所以那一步是行为中性的 —— VMOptimized.hpp:2798 的
//   "RE_RUNTIME: " + e.what() 输出不会变。
//
// 在那一步完成之前，**不要**把本文件引入任何会被 GC.hpp 同时包含的头。
// 详见 doc/m1-interfaces.md 的「OutOfMemoryError 归属决策」一节。
struct OutOfMemoryError : std::runtime_error {
    explicit OutOfMemoryError(size_t requested)
        : std::runtime_error("OutOfMemory: requested " + std::to_string(requested) +
                             " bytes but heap limit reached after GC"),
          requested(requested) {}
    // 触发 OOM 时申请的那一次字节数。诊断用：能区分「一次超大申请」
    // 与「堆被慢慢吃满」两种完全不同的故障。
    size_t requested;
};

#endif
