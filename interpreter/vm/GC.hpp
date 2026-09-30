#ifndef GC_HPP
#define GC_HPP

// ============================================================================
// 过渡期兼容头（规格书 §5.5；对应本轮任务 §2.4 + §5.5）
// ============================================================================
//
// **mark-sweep 的实现已经搬走了。** 本文件现在只是一层转发：
//
//     GarbageCollector  →  core/HeapGC.hpp 里的  HeapGC : public IGC
//
// 搬迁前这里有 333 行（GC 类本体 + 三个带 GC 重载的对象工厂）。
// 搬迁后：
//
//   · GC 算法与受控 OOM 策略、显式标记工作栈、sweep 记账
//     → 全部在 core/HeapGC.hpp，逐字保留。
//   · 三个带 GC 重载的 create（StringObject / ArrayObject / MapObject）
//     → 已在 core/ObjectFactory.hpp（M1-B 那条线落地），
//       内存出口走 IGC::alloc，注册走 ObjectRegistrar。
//       **本文件不再重复定义它们**（重复定义会与 ObjectFactory.hpp 冲突）。
//   · OutOfMemoryError
//     → 已拆到 core/OutOfMemoryError.hpp（M0 那条线落地），
//       以便切断 IAllocator → vm/GC.hpp 的 include 环。
//
// 为什么要留这一层而不是让 VM.hpp / VMOptimized.hpp 直接 include HeapGC.hpp：
//
//   VMOptimized.hpp:498 与 VM.hpp:175 写的是
//       gc.setRootTracer([this](GarbageCollector& g) { ... });
//   这两个文件属于 M1-D（VM 独占），**本轮不可改动**。
//   `using GarbageCollector = HeapGC;` 让它们一行不动就能编译：
//
//     · `GarbageCollector gc;`            → HeapGC 对象，合法。
//     · `getGC()` 返回 `GarbageCollector&` → HeapGC&，合法。
//     · `setRootTracer([](GarbageCollector& g){...})`
//         → 形参类型是 HeapGC&，而接口要求 std::function<void(IGC&)>；
//           std::function 接受任何「可用 IGC& 调用」的 callable，
//           HeapGC& → IGC& 是公开继承的隐式转换。**合法。**
//     · `MapObject::create(cap, &gc)`
//         → Object.hpp:158 已把该重载声明成 `IGC*`（M1-A 那条线落地），
//           HeapGC* → IGC* 隐式转换后匹配成功。
//           搬迁前这里传的是 GarbageCollector*，与新声明不匹配 ——
//           整棵树 31 个编译错误全部来自那一处。
//
// **迁移完成的判据（M1-D 收口时删掉本文件）：**
//     grep -c "GarbageCollector" interpreter/vm/VM.hpp interpreter/vm/VMOptimized.hpp  == 0
// 之后 VM 直接 include "../core/HeapGC.hpp"。
//
// ── 为什么用 `using` 别名而不是 `class GarbageCollector : public HeapGC` ────
//
// 两者对上面 5 种用法都成立。别名更合适，理由是**它不可能产生行为分叉**：
// 子类写法允许有人写出 `GarbageCollector` 与 `HeapGC` 两个不同的对象并
// 互相误传指针（IGC 接口下不致命，但会让「谁在分配」变得不可追溯）。
// 别名让旧名与新名**在类型上就是同一个东西**，
// 等价于在 M1-D 改完 VM 之前就已经完成了改名。

#include "../core/HeapGC.hpp"      // HeapGC 本体（本文件的实现）
#include "../core/IGC.hpp"         // IGC 接口
#include "../core/IAllocator.hpp"  // IAllocator 接口
#include "../core/OutOfMemoryError.hpp"  // 受控 OOM 异常（M0 拆出）
#include "../core/Object.hpp"      // Object / ArrayObject / MapObject
// 三个带 GC 重载的 create 的**唯一定义处**。必须由本文件（或 VM）引入：
// Object.hpp 只有声明（:93,94,158,215），搬迁前定义在 GC.hpp 尾部，
// 搬迁后落在 ObjectFactory.hpp。如果没人 include 它，编译能过、
// **链接会失败**（undefined reference to StringObject::create(char const*, unsigned, IGC*)），
// 症状出现在链接期而不是编译期，很容易被误判成别处的问题。
#include "../core/ObjectFactory.hpp"

// 旧名 → 新名。VM.hpp:50、VMOptimized.hpp:98 声明的成员就是 HeapGC。
using GarbageCollector = HeapGC;

#endif
