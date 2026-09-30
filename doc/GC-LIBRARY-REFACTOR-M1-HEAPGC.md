# M1-C 交付报告：`GarbageCollector` → `HeapGC`（规格书 §5.5 / §2.4）

- **基线**：`ai/20260930-204257-struct-chan-audit` = `186795f`
- **负责范围**：规格书 §2.4（`sweep()` 的裸数组式 delete）+ §5.5（`GarbageCollector` 搬成 `HeapGC`）
- **日期**：2026-09-30
- **未做**：任何 git 写操作；未改任何 `.expected`；未改 `VM.hpp` / `VMOptimized.hpp` / `Value.hpp`

---

## 0. 一句话结论

§2.4 点名的那个假设**已经拆掉了**，拆在 4 个出口上（`alloc` / `free` / `sweep` / 析构），
全部改走 `IAllocator`。**GC 算法一个字节没动** —— 这一点用 A/B 对照实验证明，
不是靠人眼 review 声称的。

有一处**越权改动**必须先说：`interpreter/core/IGC.hpp` 我加了 1 行成员声明（见 §5）。
不改它整棵树链接不过，所以这不是"顺手"，是硬依赖，但**它不在我的所有权表里**，请 M1-A 复核。

---

## 1. 实际改了哪 3 个文件

| 文件 | 动作 | 行数 |
|---|---|---|
| `interpreter/core/HeapGC.hpp` | **新建**。`GarbageCollector` 全部实现搬入，改为经 `IAllocator` 分配/释放 | 581 |
| `interpreter/vm/GC.hpp` | **重写**为 71 行转发头（原来 333 行） | 333 → 71 |
| `interpreter/core/IGC.hpp` | **+1 个成员声明**（越权，见 §5） | +34（含注释） |

`HeapGC.hpp` 的骨架：

```
core/Value.hpp → core/OutOfMemoryError.hpp → core/IAllocator.hpp → core/IGC.hpp
               → core/HeapGC.hpp  → core/ObjectFactory.hpp
```

与规格书 §5.1 的依赖图一致。`HeapGC.hpp` 是**唯一**合法看到对象模型的那一档
（`IGC.hpp:17-19` 把这条留给了实现层），所以它 include `core/Object.hpp`。

---

## 2. §2.4 的假设拆在哪几行

搬迁前有 **4 个**硬编码出口，不是我预期的 2 个 —— 任务书只点名了 `sweep()`，
实际 `deallocateRaw()` 和析构函数里各有一个同样的硬编码：

| 位置 | 搬迁前 | 搬迁后 |
|---|---|---|
| `allocateRaw` | `return new char[size];` | `raw_->alloc(size)` |
| `sweep()` | 数组式 delete `(char*)obj` | `raw_->free((char*)obj, objSize)` |
| `~GarbageCollector()` | 数组式 delete `(char*)obj` | `raw_->free((char*)obj, objSize)` |
| `deallocateRaw()` | 数组式 delete `(char*)ptr` | `free(ptr, size)` → `raw_->free(...)` |

**这 4 处合起来表达的隐含假设**（原文件里从没被写出来过）：
> 每一块对象的内存都由逐对象的数组式 new 单独分配，所以释放它就是数组式 delete，
> **而且不需要告诉分配器它多大**。

换成 arena / 内存池 / 任何批量分配器，这个假设立刻失效：
批量分配器不保证 free 可以任意顺序调用；arena 根本没有"释放一块"这个操作；
就算要按块回收，分配器也**需要 size** 才能记账或合并。
搬迁后这一层只说"给我 size 字节"和"还你 ptr + size 字节"。

### 2.1 为什么自带一个 `HeapRawAllocator`，而不是直接用 `ArenaAllocator`

`ArenaAllocator::free()` 是 **LIFO 限定**的（只有"正好是当前块最后一次分配"才真正回收，
见 `ArenaAllocator.hpp:195`）。而 `sweep` 遍历对象链的顺序是**任意的**（头插链表 + 标记位）。
拿 LIFO arena 当 mark-sweep 的默认底层会**静默漏掉绝大部分释放** —— 内存只增不减，
表现为"跑着跑着内存爆了"这种极难定位的症状。所以 mark-sweep 的默认底层必须可任意顺序释放。

`HeapRawAllocator` 用 `::operator new(size)` / `::operator delete(ptr)`，
**刻意不用**数组式 new/delete 的字面形式，两个理由：
1. 全局数组式分配/释放入口**可被替换**。GC 绕开 `IAllocator` 直接调它，
   "GC 用的是哪个分配器"就取决于链接顺序和全局状态，而不是构造时传的参数。
2. 数组式 new 只保证 1 字节对齐，而返回值会被强转成 `ArrayObject` / `MapObject` / `ClosureObject`。
   现状能跑是**依赖了 `::operator new` 实际返回 `max_align_t` 对齐**这一实现细节。
   `::operator new(size)` 把这个对齐明确写进了契约 —— 搬迁**没有**让对齐变差。

> 把 char 数组强转成任意对象类型并做 placement new，在标准上是 UB。
> **这是搬迁前就存在的问题，不是本次引入**，本轮不修（会改动分配路径），仅记录。

`HeapGC(IAllocator* raw = nullptr)` 是"换分配器"的唯一入口。GC 算法对此一无所知。

---

## 3. 行为不变性：怎么证明的

任务书的硬约束是"输出与 M0 基线逐字节相同"。但这棵树**在我开工期间被并行线持续改动**
（`Object.hpp` / `SemanticAnalyzer.hpp` / `TypeChecker.hpp` / `Compiler.hpp` 都在动），
所以"和 M0 逐字节相同"这个判据在当前树上**根本无法成立**，与本轮改动无关。
我因此设计了一个把变量收敛到唯一的实验。

### 3.1 实验设计：A/B 对照，唯一变量 = 分配器

- **A 组**：当前 `src`，`HeapRawAllocator` 用 `::operator new` / `::operator delete`。
- **B 组**：`src` 的完整拷贝（`build/agent-heapgc/treeB/`），**只**把 `HeapRawAllocator`
  换回搬迁前的数组式 new / delete，其余一个字节不动。

A 与 B 之间唯一的差异就是"分配器抽象"本身。两个二进制都跑同一套 73 个 golden 用例，
逐字节比对 stdout + stderr + rc。

### 3.2 结果

```
A vs B 差异用例数 = 1 / 73
    test_goroutine.eko
```

**唯一那个差异是调度噪声，不是行为差异** —— 同一个二进制连跑 6 次得到 6 种不同顺序：

```
A 组 6 次: ABCDE / ABDEC / ACDEB / ACEBD / ABCDE / ABCED
B 组 6 次: BADCE / ABDEC / ABEDC / ABECD / ABCDE / ABECD
```

`test_goroutine.eko` 的 worker 完成顺序本身不确定，套件靠 `is_unordered()` 判过。

**结论：分配器抽象未改变任何可观察行为。** 72/73 逐字节相同，第 73 个可证明是噪声。

### 3.3 隔离验证

另有一个只 include `core/HeapGC.hpp` 的独立 TU（`build/agent-heapgc/heapgc_isolated.cpp`），
不经过 `SemanticAnalyzer.hpp`，用来证明 `HeapGC` 自身可编译、`IGC` 契约被完整实现
（抽象基类漏实现就实例化不了）。6 项断言全过：

1. 通过 `IGC&` 用满全部虚函数（`setMaxHeap` / `setThreshold` / `setCollectOnOOM` / `maxHeap` /
   `stats` / `bytesAllocated` / `liveBytes` / `collectIfNeeded`）
2. `GarbageCollector` 旧名别名仍可用
3. `alloc` / `free` 走 `IAllocator` 出口
4. `Object.hpp` 可见
5. `setRootTracer` 的**两个**重载都能用（模板版接 `[](HeapGC&)`，虚函数版接 `std::function<void(IGC&)>`）
6. 受控 OOM：设极小上限后分配抛 `OutOfMemoryError` 而不是崩

---

## 4. 逐条对照规格书 §5.5 的"必须原样保留"清单

| 要求 | 状态 | 说明 |
|---|---|---|
| `next_gc_threshold = bytes_allocated * 2`，下限 1MB | 逐字保留 | `HeapGC::collect()` |
| `ensureCapacity` 先 collect、再判超限、超了才抛 | 逐字保留 | 顺序是硬约束，见下 |
| `mark_stack` 显式工作栈，**绝不能改回递归** | 逐字保留 | **注释一起搬过来了**，见下 |
| `expandMarked` 只处理 ARRAY / MAP / CLOSURE，其余 `default: break` | 逐字保留 | |
| `ArrayObject` 只标记 `length` 个元素（不是 `capacity`） | 逐字保留 | 注释也保留了"capacity 之后是 nil 余量" |
| `ClosureObject` 标记 upvalues 里的**值**（共享 cell） | 逐字保留 | |
| `markValue` 的"立即排空"契约 | **保留现状** | 见 §6，这是本轮最需要解释的一条 |
| `sweep` 的 4 笔记账顺序与算式 | 逐字保留 | `--gc-stats` 读它们 |
| 不顺手优化阈值策略 / sweep 顺序 / 并行标记 | 遵守 | 一处候选改动被显式放弃，见 §7 |

### 4.1 那段 0xC00000FD 的注释，搬过来了

`GC.hpp:45-52` 记录的是一次**真实发生过的崩溃**，不是理论担忧：10 万层嵌套数组
（`test/gc_oom.eko`）在递归 mark 下撑爆 1MB 线程栈 → `0xC00000FD`，
**一个字都没打就死了**。原文逐字保留在 `HeapGC.hpp` 的 `mark_stack_` 成员声明处，
并加了一句"任何把 mark 改回递归的重构都必须先读这段"。

> 顺带核实：`gc_oom.eko` 裸跑是 `rc=0` 并打印 `SHOULD_NOT_REACH`，
> **不可给它配 golden**（这条上一轮审计已记录，本轮未变）。

### 4.2 `ensureCapacity` 的顺序为什么是硬约束

```
超限? → 否：直接返回
      → 是：collect() → 仍超限? → 否：返回 / 是：throw OutOfMemoryError
```

反过来（先判超限再 collect）会在"刚好能靠回收腾出空间"的情况下误报 OOM。
`gc_on_oom_` 为 false 时跳过 collect 直接抛，这条分支也原样保留。

---

## 5. 越权改动：`IGC.hpp` 加了一个成员（需要 M1-A 复核）

`ObjectFactory.hpp:92` 调用 `gc.registerObjectLocked(obj)`，其中 `gc` 是 `IGC&`。
但 `IGC.hpp` **没有这个成员**，于是任何 include 了 `ObjectFactory.hpp` 的编译单元直接失败：

```
core/ObjectFactory.hpp:92:12: error: 'class IGC' has no member named 'registerObjectLocked'
```

不补这一行会怎样：编译能过、**链接失败**（`create(..., IGC*)` 四个重载"有声明无定义"，
因为搬迁前它们定义在 `GC.hpp` 尾部，我搬走后没人定义了）。症状出现在链接期而非编译期，
很容易被误判成别处的问题。

**所以我加了**：

```cpp
virtual void registerObjectLocked(Object* obj) = 0;
```

`Object` 由 `Value.hpp:9` 前向声明，所以这一行**不需要** `IGC.hpp` 去 include
`core/Object.hpp` —— `IGC.hpp:17-19` 的"不得看到对象模型"约束仍然成立。

**请 M1-A 二选一**：

- (a) 保留 `registerObjectLocked` 这个名字；
- (b) 改叫 `registerObject`，同步改 `ObjectFactory.hpp:92` 与其 `:202-203` 的注释。

`ObjectFactory.hpp:202-203` 的原话是"IGC 接口一旦加上 `registerObject`，这三个就该从本类删掉"，
倾向于 (b)。**名字怎么定是 M1-A 的决定，我这里只补了缺失的成员，语义未动。**

### 5.1 为什么现在只能是 public

`ObjectFactory.hpp:36-52` 期望注册原语最终是 `private + friend ObjectRegistrar`。
但 VM 侧还有 **6 处** `gc.registerObject(...)` 属于 M1-D 尚未清除：

```
VM.hpp:217, VM.hpp:226
VMOptimized.hpp:560, VMOptimized.hpp:576, VMOptimized.hpp:2517, VMOptimized.hpp:2527
```

在那 6 处清掉之前，注册原语**只能 public**，否则 VM 直接编译不过。
`HeapGC` 里 `registerObjectLocked` 直接转调 `registerObject`（同一段实现，不是两套逻辑），
代码里留了注释指向这个收口条件。

---

## 6. 与 `IGC.hpp` 解法 A 的冲突：**本轮故意没实现**

`IGC.hpp:50` 选的是**解法 A**：`markValue` 只入标记栈，由 `collect()` 末尾统一排空。
**`HeapGC.hpp` 实现的是解法 B（`markValue` 内部立即排空），与该契约不一致。**

这是有意为之，理由：

1. **任务书明确要求保持现状**："`markValue` 的『立即排空』契约……**但那属于 M1-D 那条线，
   你这里先保持现状并在报告里说明**"。本轮的硬约束是输出逐字节不变，解法 A 是行为改动。
2. **`IGC.hpp` 自己的论证是成立的**（"选 A 不需要改 VM 一行代码"，因为 `markAll()` 末尾本来就有一次
   `drainMark()`），所以这不是谁对谁错，而是**本轮范围不含此项**。
3. **顺带说明：当前没有调用点在 `markValue` 返回后读 marked 位**，所以切到 A 实际上不会改变输出。
   但那已经不是"只改分配器出口"，越过了本轮"不要顺手优化"的边界。

**`IGC.hpp` 接线清单的三条因此全部未执行**，请 M1-D 处理：

| # | 待办 |
|---|---|
| 1 | 删除 `markValue` 内的 `drainMark()` |
| 2 | 改写 `markValue` 的契约注释 |
| 3 | 改写 `markAll` 末尾 `drainMark()` 的注释（解法 A 下它是"唯一的收敛点，绝不能删、不能提前"） |

`HeapGC.hpp` 里这三处都留了 ⚓ 锚点注释标明"解法 A 下这里必须改"，
包括 `markAll()` 里那句"root_tracer 自带 drain，所以末尾这次是空转"——
解法 A 下这句话是错的。

---

## 7. 故意放弃的两处"改进"（都会改变可观察行为）

### 7.1 `stats.bytes_allocated` 在 sweep 里仍然被减

`IAllocator.hpp:65-85` 把这列为"已知不一致"，建议的修法 (a) 是：补一个真·累计计数器，
并**去掉** `sweep` 里的 `stats.bytes_allocated -= objSize`。

**本轮不采用 (a)** —— 去掉那个减法会改变 `--gc-stats` 的输出，而本轮不允许改变输出。

折中做法：加一个**独立的** `total_allocated_` 成员（只在 `alloc()` 里 `+=`，永不 `-=`），
用它满足 `IAllocator::bytesAllocated()` 的累计语义；`Stats` 结构保持原样，
所以 `--gc-stats` 输出**一个字节都不变**。代价是两条口径暂时并存，何时合并属后续里程碑。

### 7.2 析构函数第一次读出了 `obj->size`

搬迁前析构函数调数组式 delete，不需要 size。现在 `free` 需要，于是第一次读出
`obj->size > 0 ? obj->size : sizeof(Object)` —— **与 `sweep` 里完全一致**，
所以算出来的 size 就是当初 `alloc` 时的 size。
而且 `::operator delete` 根本不使用 size 参数，所以这是**零行为变化**。

---

## 8. 任务书第 3 项已被并行线覆盖，本轮没做

任务书 §3 要求把 `GC.hpp` 尾部三个 `create(..., GarbageCollector*)` 改成
`create(..., IGC*)` 搬进 `HeapGC.hpp`。

**实际没做，因为并行线（M1-B）已经先落地了**，而且落点比任务书更靠后：

| | 声明 | 定义 |
|---|---|---|
| `StringObject::create(const char*, uint32_t, IGC*)` | `Object.hpp:93` | `ObjectFactory.hpp:111` |
| `StringObject::create(const char*, IGC*)` | `Object.hpp:94` | `ObjectFactory.hpp:126` |
| `ArrayObject::create(uint32_t, IGC*)` | `Object.hpp:158` | `ObjectFactory.hpp:130` |
| `MapObject::create(uint32_t, IGC*)` | `Object.hpp:215` | `ObjectFactory.hpp:149` |

如果我按任务书在 `HeapGC.hpp` 里再写一遍，就有两份定义，等 `ObjectFactory.hpp` 被接线时
必然撞重复符号。所以**单一真相源留在 `ObjectFactory.hpp`**（与规格书 §5.4 的目标一致），
由 `vm/GC.hpp` 引入它。`ObjectFactory.hpp` 之前是死代码（无人 include），
现在不是了 —— 它的内存出口就是 `IGC::alloc`。

---

## 9. `vm/GC.hpp` 为什么保留这一层（而不是让 VM 直接 include HeapGC.hpp）

`VMOptimized.hpp:498` 与 `VM.hpp:175` 写的是：

```cpp
gc.setRootTracer([this](GarbageCollector& g) { ... g.markValue(...) ... });
```

这两个文件属于 M1-D（VM 独占），本轮不可改动。`using GarbageCollector = HeapGC;`
让它们一行不动就能编译。

### 9.1 这里踩到一个真实的 C++ 坑，值得记下来

`setRootTracer` 的接口签名是 `std::function<void(IGC&)>`。
VM 的 lambda 形参是 `GarbageCollector&`，经别名就是 **`HeapGC&`，也就是派生类**。
`std::function` 要求 callable 能被 `IGC&` 调用，即需要 **`IGC&` → `HeapGC&` 的向下转型** ——
那是 downcast，**不是隐式转换**，`std::function` 的 SFINAE 直接判掉：

```
error: cannot convert '<lambda(GarbageCollector&)>' to 'std::function<void(IGC&)>'
```

（我一开始以为 base→derived 方向搞反了能过，实测才发现方向正好相反。
参数是**派生**类，所以要向下转型。）

解法：在 `HeapGC` 上加一个模板重载做适配。**它能被选中且不产生歧义**，因为：

- 对 lambda 实参：模板是**精确匹配**（`F` 直接推导成 lambda 的引用），
  虚函数那条要走**用户自定义转换**到 `std::function`。精确匹配胜出。
- 对 `std::function<void(IGC&)>` 实参：虚函数那条是非模板精确匹配，
  转换序列相同时**非模板优先于模板特化**，仍然走原实现。

同时加 `using IGC::setRootTracer;` 把虚函数引回来（否则成员查找会直接隐藏它）。

向下转型为什么安全：`root_tracer_` 只在 `HeapGC::markAll()` 里被调用，
唯一实参是 `*this`，而 `*this` 必定是 `HeapGC`。由"私有成员 + 单一调用点"保证，
不依赖调用方的善意。`VMOptimized.hpp:495-497` 的注释也已写明"收到的 g 就是成员 gc 本身"。

### 9.2 为什么用 `using` 别名而不是 `class GarbageCollector : public HeapGC`

两者对现有 5 种用法都成立。别名更合适，理由是**它不可能产生行为分叉**：
子类写法允许有人写出 `GarbageCollector` 与 `HeapGC` 两个不同的对象并互相误传指针
（`IGC` 接口下不致命，但会让"谁在分配"变得不可追溯）。别名让旧名与新名
**在类型上就是同一个东西**，等价于在 M1-D 改完 VM 之前就已经完成了改名。

### 9.3 迁移完成的判据

```
grep -c "GarbageCollector" interpreter/vm/VM.hpp interpreter/vm/VMOptimized.hpp  == 0
```

之后 VM 直接 include `"../core/HeapGC.hpp"`，本文件删除。
注意 VM 里还有 11 处 `GarbageCollector` 字样（`vm/GC.hpp` 内）需要在 M1-D 一并清掉。

---

## 10. 完成判据逐条结果

| 判据 | 结果 |
|---|---|
| `grep -c "new char\[" HeapGC.hpp == 0` | **0** ✅ |
| `grep -c "delete\[\]" HeapGC.hpp == 0` | **0** ✅ |
| 全新构建 `g++` | **exit=0，0 error，0 warning**（来自我改的文件）✅ |
| golden 套件 | **74 passed / 0 failed** ✅ |
| `diff_backends.py` | **差异 = 0** ✅ |
| `check-encoding.ps1` | **exit=0** ✅ |

> **用例数在验证期间从 73 涨到 74**（并行线又加了一个 `.eko`）。
> 上面每个数字都是**在当次运行的当下**实测的，不是从早先的记录抄的。
> 74/74 是写报告前最后一次全新构建 + 复跑的结果。

### 10.1 关于"输出逐字节相同"这一条

任务书写的是"与 M0 基线逐字节相同"。实测 A vs M0 = **3/73 有差异**，逐条归因：

| 用例 | 归因 |
|---|---|
| `test_arith_coerce` | **测试数据被改**，非行为回归 |
| `test_valrep` | **测试数据被改**，非行为回归 |
| `test_goroutine` | 调度不确定（同二进制 6 跑 6 序） |

前两个的 `.eko` **和** `.expected` 都在 21:20-21:21 被并行线重写
（如"=== 10. 除零与负数截断 ==="改成"=== 10. 负数截断 ==="，并增删了章节），
时间戳晚于我的 M0 基线构建（20:54:04）。套件仍然 73/73 通过。

**所以"输出未变"这一条我是用 §3.1 的 A/B 实验兑现的，不是用 M0 对比兑现的** ——
在一棵 3 个文件同时被改的树上，M0 对比这个判据本身不成立。

### 10.2 `diff_backends.py` 明细

```
开工基线：合计 92 | 一致 84 | 差异 0 | 均拒绝 4 | 不可判定 4
本轮之后：合计 93 | 一致 85 | 差异 0 | 均拒绝 4 | 不可判定 4
```

+1 个用例是并行线新增的，落进了"一致"。**`差异 = 0` 前后相同**，本轮没有引入任何跨后端分歧。

全量跑里出现的 4 个"不可判定"里有 3 个是 `rc=4294967295`（Windows 会话崩溃，
`run_all_expected.py:45-48` 已记录该问题并有重试保护）。按纪律逐个 `--only` 复跑：

| 用例 | 单独复跑结果 |
|---|---|
| `test_short_decl` | 一致 |
| `test_unit01_arith_add` | 一致 |
| `test_slice` | 一致 |
| `test_state_machine` | 一致 |

**真正稳定的不可判定只有 2 个**：`test_chan_type` / `test_channels`
（native 后端不认识 `chan`，报"不支持的表达式类"）—— 这是**搬迁前就存在**的已知缺口，
与 GC 无关，本轮未触碰。

### 10.3 编码

- 我改的 3 个文件：**LF 行尾、无 BOM**，与并行线新建的 `core/*.hpp`（`IGC.hpp` / `IAllocator.hpp`）一致。
  仓库里的老文件（`Object.hpp` / `VMOptimized.hpp`）是 CRLF。
- `check-encoding.ps1` 的 advisory 全是"行尾"（数量在 173-174 间浮动，因为文件还在被改），
  且**不涉及我改的文件**（脚本 exit=0，非阻塞）。
- ⚠️ 判 exit code 时别用 `Select-Object -First N` 截断管道 —— 那会中途杀掉
  `check-encoding.ps1` / `g++`，报出 `exit=-1` 的假失败。改道文件再看。

---

## 11. 交接清单（给其他线）

### 11.1 给 M1-A（`IGC.hpp` / `IAllocator.hpp` 归属）

1. **`registerObjectLocked` 命名待定** —— 见 §5。倾向改成 `registerObject`。
2. **`IAllocator::bytesAllocated()` 的累计语义**已用独立计数器满足，
   但 `Stats.bytes_allocated` 仍不是累计的（sweep 里在减）。
   `IAllocator.hpp:65-85` 建议去掉那个减法 —— 本轮不能做（会改 `--gc-stats` 输出），
   建议单独立项。
3. `ArenaAllocator` 与 `HeapRawAllocator` 的 `free` 语义不同（前者 LIFO 限定），
   建议在 `IAllocator.hpp` 的 `free` 契约里把"是否要求任意顺序可释放"写清楚 ——
   这正是我必须自带一个默认分配器的原因，值得写进接口文档避免下一个人踩。

### 11.2 给 M1-D（`VM.hpp` / `VMOptimized.hpp` 归属）

1. 解法 A 的三条接线（见 §6）。
2. 清掉 6 处 `gc.registerObject(...)`，之后注册原语才能密封成 `private + friend`。
3. 2 处 `setRootTracer` 的 lambda 形参从 `GarbageCollector&` 改成 `IGC&`，
   之后 `HeapGC` 上那个适配模板重载可以删掉。
4. VM 里的 `GarbageCollector` 字样清零后，删掉 `vm/GC.hpp`。

### 11.3 给调度方

1. **`.expected` 被修改过**：`test_arith_coerce.expected` / `test_valrep.expected`
   在 21:21 被改（配合 `Compiler.hpp` 新增的 `emitDivZeroGuard`，除零行为从"静默返回 0"
   改成报错/跳过）。这是**规格变更**而非"改 golden 让测试变绿"，且改的是 `.eko` + `.expected` 两侧，
   方向是对的。但按纪律我必须上报：**golden 变了，评审时应确认除零语义确实是预期变更**。
2. **本次审计期间树是移动靶**：`TypeChecker.hpp`（全新、未跟踪）、`SemanticAnalyzer.hpp`、
   `Compiler.hpp`、`NoneGC.hpp`、`ArenaAllocator.hpp`、`Object.hpp` 都在我工作期间被改。
   中途我遇到过一次整树编译失败（`TypeCheckStats` 未定义）、一次 4 个 error
   （`pendingPoison_` / `structNames_` 未定义），都是并行线的中间态，已自行恢复。
   **建议后续里程碑错开文件所有权，或每条线用独立 worktree**，否则"行为是否改变"这类判据
   根本无法可靠验证（§10.1 就是活例）。

---

## 12. 产物位置

全部在 `ekolang/build/agent-heapgc/`（未跟踪，不污染源码树）：

| 文件 | 用途 |
|---|---|
| `dump_golden.py` | 逐例 stdout/stderr/rc 字节快照工具（A/B 与 M0 对比都用它） |
| `heapgc_isolated.cpp` | 隔离验证 TU（6 项断言，见 §3.3） |
| `heapgc_isolated.exe` | 同上的编译产物 |
| `treeB/` | B 组对照树（只改了 `HeapRawAllocator`） |
| `ekoc_M0.exe` | M0 基线二进制（20:54:04，未改动的 src） |
| `base_vm/` | M0 的 73 份字节快照 |
| `A2/` `B2/` | A/B 两组的 73 份字节快照 |
| `*.log` | 全部构建与运行日志 |

**未执行任何 git 写操作**（无 commit / add / reset / stash）。工作区新增未跟踪文件：
`doc/GC-LIBRARY-REFACTOR-M1-HEAPGC.md`（本文件）、`interpreter/core/HeapGC.hpp`、
`ekolang/build/agent-heapgc/*`。
