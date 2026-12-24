# ekolang GC 与内存管理设计缺陷报告

> 分析日期：2026-10-11
> 对照实现：Go 1.x 并发三色标记清除（mgc.go / mgcmark.go / mgcsweep.go）
> 对照实现：JDK 21 G1（g1CollectedHeap.hpp / g1ConcurrentMark.hpp / g1BarrierSet.hpp）
> 对照实现：JDK 21 Shenandoah（shenandoahHeap.hpp / shenandoahBarrierSet.hpp）

---

## 一、缺陷清单（按严重程度排序）

---

### 缺陷 1：单线程 Stop-the-World GC，无并发机制

**严重程度：高**

**代码位置：**
- `HeapGC::collect()` — `HeapGC.hpp:352-360`
- `HeapGC::markAll()` — `HeapGC.hpp:556-576`
- `HeapGC::sweep()` — `HeapGC.hpp:589-606`

**问题描述：**

ekolang 的 `HeapGC` 采用**完全同步的标记-清除**算法。`collect()` 直接调用 `markAll()` + `sweep()`，全程阻塞 VM 执行线程。具体表现：

1. **无并发标记**：标记阶段遍历整张对象图时，mutator（VM 字节码执行）完全暂停。Go 通过 `gcBgMarkStartWorkers()`（mgc.go:817）启动后台标记 worker，Shenandoah 通过 `ShenandoahConcurrentGC` 实现并发标记 + 并发压缩。
2. **无写屏障**：ekolang 没有任何 write barrier 机制。Go 的 `writeBarrier`（mgc.go:239-243）在每次指针写操作时插入屏障，保证并发标记的"无白到黑"不变式；G1 的 `G1BarrierSet`（g1BarrierSet.hpp:38-119）通过 SATB（Snapshot-At-The-Beginning）队列维护标记一致性。
3. **无增量标记**：即使不想做并发标记，增量标记（将标记工作分摊到多次 alloc 之间）也能大幅降低单次暂停。ekolang 完全没有实现。

**影响：**
- GC 暂停时间与堆大小成正比。堆达到 GB 级时，暂停可能达数百毫秒甚至秒级。
- 无法用于对延迟敏感的场景（如交互式应用、网络服务）。

**改进建议：**

**短期**（不改架构）：
- 实现**增量标记**：在 `alloc()` 中每次只标记 N 个对象（类似 Go 的 `gcDrainN`），将标记工作分摊到多次分配之间。这不需要写屏障，只需在 `alloc()` 里加一个"每次分配顺便标记 K 个对象"的逻辑。

**中期**（需架构调整）：
- 引入**写屏障**：参考 Go 的 Dijkstra 三色屏障或 G1 的 SATB 屏障。在 `Value` 赋值操作（如 `ArrayObject::set`、`MapObject::set`）中插入屏障代码。
- 实现**并发标记**：启动后台标记线程，mutator 继续执行。需要解决标记线程与 mutator 的同步问题（可用 Go 的 `gcBlackenEnabled` 原子标志控制）。

**长期**：
- 考虑移植 **Shenandoah 风格的并发压缩**：用 Brooks forwarding pointer 实现对象移动，消除内存碎片。

---

### 缺陷 2：MapObject::Entry 及其 key 不受 GC 管理，导致内存泄漏

**严重程度：高**

**代码位置：**
- `MapObject::set()` — `Object.hpp:233-255`
- `MapObject::getSlot()` — `Object.hpp:276-295`
- `MapObject::remove()` — `Object.hpp:372-391`

**问题描述：**

`MapObject` 的每个 entry 都通过 `new Entry()` 和 `new char[]` 手动分配：

```cpp
// Object.hpp:247-249
Entry* newEntry = new Entry();
newEntry->key = new char[std::strlen(key) + 1];
```

这些 `Entry` 和 `key` **不在 GC 的对象链表中**，GC 完全看不见它们。当 `MapObject` 被 GC 回收时，它的所有 `Entry` 和 `key` 都会泄漏。

`MapObject::remove()` 虽然手动 `delete[]` 了 entry->key 和 entry，但这只在用户显式删除 key 时触发。MapObject 整体被 GC 回收时，剩余的 Entry 全部泄漏。

**影响：**
- 程序中大量使用 map 时，内存持续增长，GC 无法回收。
- 症状类似"内存泄漏"，但难以定位（GC 统计看起来正常，因为 MapObject 本身被回收了，只是 Entry 没被回收）。

**改进建议：**

**方案 A**（推荐，改动小）：
- 将 `Entry` 分配改为走 GC 的 `IAllocator`。给 `Entry` 加一个 `next` 指针，把 entry 链进 GC 的对象链表。或者复用 `Object` 的链表机制。
- 或者：让 `MapObject` 析构时遍历 buckets 手动释放 Entry。这需要 GC 在 sweep 时调用析构函数，但当前 `HeapGC::sweep()` 只是 `raw_->free()`，不调用析构。

**方案 B**（更彻底）：
- 把 `Entry` 做成 GC 管理的对象（类似 Go 的 `hmap` 结构），用 `IAllocator` 分配，GC 负责回收。key 也用 GC 分配的 `StringObject` 代替裸 `char*`。

---

### 缺陷 3：ArenaAllocator 析构不调用对象析构函数

**严重程度：高**

**代码位置：**
- `ArenaAllocator::~ArenaAllocator()` — `ArenaAllocator.hpp:214-224`
- 文件头注释 — `ArenaAllocator.hpp:443-457`

**问题描述：**

```cpp
// ArenaAllocator.hpp:214-224
~ArenaAllocator() override {
    Block* b = head_;
    while (b) {
        Block* next = b->next;
        ::operator delete(b);  // 直接释放原始字节
        b = next;
    }
}
```

Arena 析构时直接 `::operator delete` 整块内存，**不调用块内任何对象的析构函数**。

当前之所以安全，是因为所有 Object 子类都是平凡可析构的（POD 或只含 POD 成员）。但代码注释（`ArenaAllocator.hpp:443-457`）明确承认了这是一个**前提而非保证**：

> 将来若某个 Object 子类加了 std::string / std::vector 成员，arena 就会静默泄漏它们的堆内存，而且不会有任何报错。

**影响：**
- 任何给 Object 添加非平凡析构成员的改动，都会引入静默内存泄漏。
- 这种泄漏极难调试（没有崩溃、没有报错，只是内存增长）。

**改进建议：**

**方案 A**：
- 在 `IAllocator` 接口增加一个 `registerDtor(void* ptr, void(*dtor)(void*))` 方法，Arena 维护一个析构器列表，析构时统一调用。

**方案 B**（更简单）：
- 在 `IAllocator` 接口增加一个 `virtual void collect() {}` 方法，让 GC 实现在此方法中执行需要析构的工作。Arena 的空实现即可。
- 或者：禁止 Object 子类拥有非平凡析构成员，用 `static_assert` 在编译期强制。

---

### 缺陷 4：GC 与多线程 alloc 并发不安全

**严重程度：高**

**代码位置：**
- `ArenaAllocator.hpp:183-186`（文件头注释明确记录）
- `HeapGC::collect()` — `HeapGC.hpp:352-360`（无锁保护）

**问题描述：**

`ArenaAllocator.hpp:183-186` 的注释明确记录：

> ⚠ 仍然**没有**解决、且不在本文件职责内的一件事：mark-sweep 后端的 **collect() 与其他线程的 alloc 并发**没有保护，即「一边 GC 一边分配」仍不安全。

虽然 `ArenaAllocator::alloc` 用了 CAS 循环保证单线程安全，但 `HeapGC::collect()` 在标记/清扫阶段会遍历和修改对象链表（`objects_head_`、`marked` 标志、`next` 指针）。如果此时另一个线程正在 `alloc()` 分配新对象并调用 `registerObject()` 头插链表，就会产生数据竞争。

Go 通过 `stopTheWorldWithSema`（mgc.go:835）在 GC 阶段暂停所有 goroutine；G1 通过 `VM_G1CollectForAllocation` 在安全点暂停 mutator。ekolang 完全没有这个机制。

**影响：**
- 多线程环境下（如 runtime/Scheduler.hpp 起的 worker 线程），GC 触发时可能导致：
  - 对象链表损坏（头插与遍历并发）
  - 标记位错乱（`marked` 标志读写竞争）
  - 程序崩溃或数据损坏

**改进建议：**

**短期**：
- 在 `collect()` 前后加全局锁（`std::mutex`），保证 GC 期间无并发 alloc。简单但会降低并发性能。

**中期**：
- 引入**安全点（Safe Point）**机制：参考 JVM 的 `SafepointSynchronize`，在 GC 触发时让所有 mutator 线程在安全点暂停。
- 或者：实现**读屏障**（如 Shenandoah 的 load barrier），让 mutator 在 GC 期间继续执行但通过屏障感知对象移动。

---

### 缺陷 5：默认分配器用 ::operator new/delete，无线程本地缓存

**严重程度：中**

**代码位置：**
- `HeapRawAllocator` — `HeapGC.hpp:115-132`
- `HeapGC::alloc()` — `HeapGC.hpp:183-192`

**问题描述：**

默认的 `HeapRawAllocator` 直接调用 `::operator new(size)` 和 `::operator delete(ptr)`：

```cpp
// HeapGC.hpp:117-126
void* alloc(size_t size) override {
    return ::operator new(size);
}
void free(void* ptr, size_t size) override {
    ::operator delete(ptr);
}
```

每次分配都走系统分配器，没有：
- **线程本地缓存（tcache/mcache）**：Go 的 `mcache`（mgc.go）每个 P 有一个本地缓存，小对象分配无需锁。
- **size class 分离**：不同大小的对象从不同的 span 分配，减少碎片。
- **批量分配**：一次向系统要一大块，然后切分给多个对象。

**影响：**
- 多线程环境下，`::operator new` 内部有锁，成为竞争热点。
- 分配速度慢：每次分配都是系统调用（虽然现代分配器有 tcache，但不如自定义 arena 快）。
- 内存碎片由系统分配器管理，不可控。

**改进建议：**

**方案 A**（推荐）：
- 默认改用 `ArenaAllocator` 作为底层分配器。Arena 的碰撞分配（bump allocation）是 O(1) 且无锁的（单线程场景）。
- 多线程场景：每个线程一个子 arena（`ArenaAllocator` 实例），或给 ArenaAllocator 加 tcache。

**方案 B**：
- 实现一个带 tcache 的分配器：每个线程维护一个本地缓存，缓存空了再向全局 arena 申请。

---

### 缺陷 6：对象布局不支持 forwarding pointer，无法演进到压缩型 GC

**严重程度：中**

**代码位置：**
- `struct Object` — `Object.hpp:55-63`
- `IGC.hpp:166-169`（注释提到为压缩型 GC 留路的意图）

**问题描述：**

```cpp
// Object.hpp:55-63
struct Object {
    ObjectType type;   // 1 byte
    uint8_t marked;    // 1 byte
    uint32_t size;     // 4 bytes
    Object* next;      // 8 bytes
};
```

当前 `Object` 结构体没有为 **forwarding pointer** 预留空间。Shenandoah 用 Brooks forwarding pointer（在对象头部存一个指针，标记后指向新位置）实现并发压缩；Go 虽然不压缩，但也在 `Value` 中预留了 forwarded 标志位。

`IGC.hpp:166-169` 的注释提到：

> 规格书 §4.2 计划给 Value 的 as_object 低位加 forwarded 标记，压缩(compact)型 GC 会在标记阶段回写转发后的指针。

但当前 `Object` 结构体没有预留空间，`Value` 的低位标记也没有实现。这意味着：
- 未来无法实现压缩型 GC（如 Shenandoah 风格）。
- 无法消除内存碎片（mark-sweep 不压缩，碎片会持续累积）。

**改进建议：**

**方案 A**：
- 在 `Object` 头部加一个 `void* forwarded` 字段（标记后指向新位置）。这会让每个对象多 8 字节，但为压缩型 GC 铺路。
- 或者：利用 `next` 指针——压缩时把 `next` 复用为 forwarding pointer（因为压缩时 GC 持有对象链表，不需要 `next` 了）。

**方案 B**：
- 如果确定不实现压缩型 GC，可以保持现状。但需要在文档中明确记录这个设计决策。

---

### 缺陷 7：GC 统计信息不一致（bytesAllocated 语义混乱）

**严重程度：中**

**代码位置：**
- `IAllocator.hpp:65-85`（接口注释明确记录）
- `HeapGC::bytes_allocated_` vs `total_allocated_` — `HeapGC.hpp:215-219`

**问题描述：**

`IAllocator` 接口定义了两个方法：
- `bytesAllocated()`：累计分配总量（单调不减）
- `liveBytes()`：当前活着的字节数

但 `HeapGC` 的实现中：
- `bytes_allocated_` 成员在 `sweep()` 时被减（`HeapGC.hpp:599`），实际是 `liveBytes` 语义。
- `total_allocated_` 是真正的累计总量（只在 `alloc()` 里 `+=`）。

`IAllocator.hpp:65-85` 的注释明确承认了这个不一致：

> **现有 GC 满足 liveBytes()，但不满足 bytesAllocated()。**

`HeapGC` 用两个计数器分别满足两个接口，但 `Stats` 结构体中的 `bytes_allocated` 仍然是被减的（`HeapGC.hpp:600`），与接口语义不一致。

**影响：**
- `--gc-stats` 输出的 `bytes_allocated` 实际是"当前活字节"，不是"累计分配"。
- 用户读到这个数字会误解（以为分配了很多，实际是当前存活量）。

**改进建议：**
- 统一语义：`Stats.bytes_allocated` 改为累计总量（用 `total_allocated_`）。
- 或者：在输出中明确标注"活字节"而非"累计分配"。

---

### 缺陷 8：NoneGC 的 root_tracer 永不调用，可能导致行为不一致

**严重程度：低**

**代码位置：**
- `NoneGC::setRootTracer()` — `NoneGC.hpp:178-180`
- `NoneGC.hpp:74-87`（注释解释原因）

**问题描述：**

```cpp
// NoneGC.hpp:178-180
void setRootTracer(std::function<void(IGC&)> tracer) override {
    root_tracer_ = std::move(tracer);
    // 存下来，但永不调用
}
```

`NoneGC` 存下了 VM 传来的 root_tracer 回调，但 `collect()` 时从不调用它。注释解释的理由是"tracer 的函数体只有 markValue，而 markValue 在 NoneGC 里是空操作"。

这个假设在当前成立，但很脆弱：
- 如果将来 VM 的 tracer 加了副作用（如触发某些资源释放），NoneGC 下这些副作用会丢失。
- 代码审查时容易误导（看起来像是 bug，实际是"设计如此"）。

**改进建议：**
- 如果确实不需要，可以加 `static_assert` 或注释明确"tracer 必须无副作用"。
- 或者：让 `collect()` 调用 tracer，但 `markValue` 是空操作，语义上更一致。

---

### 缺陷 9：字符串常量不走 GC 分配，字节账缺失

**严重程度：中**

**代码位置：**
- `IGC.hpp:68-107`（注释记录了 4 处不走 GC 的 StringObject::create）
- `Compiler.hpp:365`、`BytecodeFile.hpp:253`、`Interpreter.hpp:624`、`VMOptimized.hpp:2531/2540`

**问题描述：**

`IGC.hpp:68-107` 的注释记录了 4 处创建 `StringObject` 时不走 GC 的 `alloc()`，而是直接 `new char[]`：
- `Compiler.hpp:365`：字符串常量
- `BytecodeFile.hpp:253`：读回的常量
- `Interpreter.hpp:624`：模块导出表
- `VMOptimized.hpp:2531/2540`：FunctionObject / ClosureObject

这些对象通过 `adoptObject()` 注册进 GC 链表，但 GC 的字节账从没记过它们（因为没走 `alloc()`）。这意味着：
- `bytes_allocated_` 不包含这些对象占用的内存。
- GC 阈值判断会偏小（以为堆更小）。

**影响：**
- 大量字符串常量或函数对象的程序，GC 触发时机偏晚。
- 内存统计不准确。

**改进建议：**
- 让这 4 处改走 GC 的 `create(..., IGC*)` 重载（`Object.hpp:93-94` 已声明）。
- 或者：在 `adoptObject()` 时手动补记字节账（需要传入 size）。

---

### 缺陷 10：无弱引用（Weak Reference）支持

**严重程度：低**

**代码位置：**
- 整个 `IGC` 接口和 `Object.hpp`

**问题描述：**

ekolang 的对象系统没有任何弱引用机制。Go 有 `weak` 包（实验性），JVM 有 `WeakReference` / `SoftReference` / `PhantomReference`。

弱引用的典型用途：
- 缓存（内存不足时自动释放缓存对象）
- 观察者模式（避免内存泄漏）
- 循环引用检测

当前 ekolang 的 mark-sweep 可以处理循环引用（从根出发遍历，不可达的环会被回收），但如果用户想实现"持有但不阻止 GC 回收"的语义，就无法做到。

**改进建议：**
- 在 `ObjectType` 中加一个 `WEAK_REF` 类型，标记时检查目标是否可达，不可达则清除弱引用。
- 或者：提供一个 `weak_ref(obj)` 函数，返回一个"弱引用句柄"，GC 时自动置 nil。

---

## 二、总结表格

| # | 缺陷 | 严重程度 | 核心位置 | 对比 Go/JVM 的差距 |
|---|------|----------|----------|-------------------|
| 1 | 单线程 STW GC，无并发机制 | **高** | `HeapGC::collect()` :352 | Go 有并发标记 + 写屏障；G1 有并发标记 + SATB；Shenandoah 有并发压缩 |
| 2 | MapObject::Entry 不受 GC 管理 | **高** | `Object.hpp:247-249` | Go 的 `hmap` 由 GC 管理；JVM 的 `HashMap` 由 GC 管理 |
| 3 | Arena 析构不调用对象析构 | **高** | `ArenaAllocator.hpp:214-224` | Go 的 span 析构调用 finalizer；JVM 的 GC 处理 finalizer |
| 4 | GC 与多线程 alloc 并发不安全 | **高** | `ArenaAllocator.hpp:183-186` | Go 有 stop-the-world；JVM 有安全点；ekolang 无保护 |
| 5 | 默认分配器无 tcache/arena | **中** | `HeapGC.hpp:115-132` | Go 有 mcache；JVM 有 TLAB；ekolang 直接用 ::operator new |
| 6 | 对象布局无 forwarding pointer | **中** | `Object.hpp:55-63` | Shenandoah 有 Brooks pointer；ekolang 无法压缩 |
| 7 | 统计信息语义不一致 | **中** | `HeapGC.hpp:215-219` | Go 的 memstats 语义清晰；ekolang 有两个"bytes_allocated" |
| 8 | NoneGC root_tracer 永不调用 | **低** | `NoneGC.hpp:178-180` | 无直接对应，但设计假设脆弱 |
| 9 | 字符串常量不走 GC 分配 | **中** | `IGC.hpp:68-107` | Go 的常量在 data 段；ekolang 应走 GC |
| 10 | 无弱引用支持 | **低** | 整个 IGC 接口 | Go/JVM 都有；ekolang 缺失 |

---

## 三、优先级建议

### 立即修复（影响正确性）
1. **缺陷 2**：MapObject::Entry 泄漏 — 改走 GC 分配
2. **缺陷 3**：Arena 析构 — 加析构器登记机制或 static_assert 禁止非平凡析构

### 短期优化（影响可用性）
3. **缺陷 1**：增量标记 — 在 alloc() 中分摊标记工作
4. **缺陷 4**：GC 并发安全 — 至少加全局锁
5. **缺陷 5**：默认分配器 — 改用 Arena 作为底层

### 中长期演进（影响扩展性）
6. **缺陷 6**：forwarding pointer — 为压缩型 GC 铺路
7. **缺陷 7**：统计语义 — 统一 bytesAllocated 定义
8. **缺陷 9**：字符串常量 — 走 GC 分配

### 可选功能
9. **缺陷 10**：弱引用 — 根据语言设计需求决定
10. **缺陷 8**：NoneGC tracer — 加注释或 static_assert 明确假设

---

## 四、与 Go/JVM 的关键差距总结

| 维度 | ekolang 现状 | Go 实现 | JVM (G1/Shenandoah) |
|------|--------------|---------|---------------------|
| **并发性** | 无（完全 STW） | 并发标记 + 并发清扫 | 并发标记 + 增量压缩 |
| **写屏障** | 无 | Dijkstra 三色屏障 | SATB 屏障（G1）/ Brooks pointer（Shenandoah） |
| **分代** | 无 | 无（但用 mcache 优化） | 有（G1 的 young/old region） |
| **压缩** | 无 | 无 | G1 增量压缩；Shenandoah 并发压缩 |
| **暂停时间** | 不可控 | < 100μs（典型） | 可配置目标（如 -XX:MaxGCPauseMillis） |
| **分配器** | ::operator new | mcache + mspan（size class） | TLAB（线程本地分配缓冲） |
| **内存碎片** | 由系统分配器管理 | span 级管理，碎片可控 | region 级管理，压缩消除碎片 |
| **线程安全** | 无保护 | 全并发安全 | 全并发安全 |
| **弱引用** | 无 | 有（weak 包） | 有（WeakReference 等） |

**核心差距**：ekolang 的 GC 处于"教学实现"水平，而 Go/JVM 的 GC 是工业级实现。最大差距在于**并发性**和**内存管理的精细度**。
