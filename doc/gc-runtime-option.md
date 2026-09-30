# GC 运行期选项：`--gc` / `--gc-arena-size`（§6.2）+ arena 分配器与「不回收」GC

**基线**：分支 `ai/20260930-204257-struct-chan-audit`，HEAD `186795f`
**验证时刻**：2026-09-30 22:07（本仓库默认状态下「测一次就写下的结论」不可信，故每条观测都带二进制身份 + 源码 mtime，见 §9）
**负责章节**：规格书 §3.3、§6.2（另需 §5.1 `IAllocator` / §5.2 `IGC` / §5.5 不改算法）
**不在本轮**：§6.3 的语言级 `using` / `defer`（下个里程碑）

---

## 1. 一句话结论

**CLI 选项、arena 分配器、NoneGC 三件都做完并通过验证；`--gc=none` 端到端跑用例这一条被 VM 的 GC 成员形态挡住，未完成**（§5）。`--gc=mark-sweep` 与 M0 基线**逐字节相同**（74 个用例里 73 个稳定一致；剩下 1 个 `test_goroutine.eko` 在**两个二进制里都不确定**，见 §9.3）。

---

## 2. 交付物

| 文件 | 状态 | 行数 | 作用 |
|---|---|---|---|
| `interpreter/core/GcOptions.hpp` | **新增** | 149 | 策略枚举、两个解析器、选项落点。零项目依赖的叶子头 |
| `interpreter/core/ArenaAllocator.hpp` | **新增** | 390 | 链式大块 arena，实现 `IAllocator` |
| `interpreter/core/NoneGC.hpp` | **新增** | 336 | arena 版 `IGC` 实现（不回收策略） |
| `interpreter/main.cpp` | **修改** | **+112 / −0** | `--gc` / `--gc-arena-size` 解析、严格校验、帮助文本 |
| `test/arena_selftest.cpp` | **新增** | 746 | **240 项**独立自测（不依赖 VM） |
| `doc/gc-runtime-option.md` | **新增** | 670 | 本报告 |
| `build/agent-gc/*` | 临时（已清理） | — | `peakmem.cpp`（峰值内存采样器）、`probe_lifo.cpp`（见 §3.5 的纠正）、`compare_bins.py` |

`main.cpp` 的改动是 **112 行纯增量、0 行删除**（`git diff --numstat HEAD` 实测 `112 0`），没有触碰任何原有逻辑。

**`test/arena_selftest.cpp` 为什么是正式文件而不是临时产物**：arena 与 NoneGC 在 CLI 上**够不着**（§5），所以这个不依赖 VM 的可执行文件是这两个类（390 + 336 行）**唯一**的验证途径。M1-D 接线做完之前别删它。形式上照抄同目录的 `test/rt_selftest.cpp`；`run_all_expected.py` 只认 `.eko` + `.expected` 配对，所以这个 `.cpp` 对 golden 套件完全惰性。

### 2.1 为什么单独有 `GcOptions.hpp` 这个小文件

它**不含任何项目头**。这不是洁癖，是一个当时真实存在的硬约束：21:09 之前 `interpreter/vm/GC.hpp` 的开头**重复定义**着 `OutOfMemoryError`（`core/OutOfMemoryError.hpp` 的文件头记录了这个坑），而 `main.cpp` 经 `Interpreter.hpp` 必然包含 `GC.hpp`。于是任何把 `core/OutOfMemoryError.hpp` 引进 `main.cpp` 的做法都会撞上

```
error: redefinition of 'struct OutOfMemoryError'
```

分层因此变成：

```
GcOptions.hpp   （零项目依赖）      ← main.cpp / 未来的 Interpreter 接线只 include 它
       ├── ArenaAllocator.hpp → IAllocator.hpp → OutOfMemoryError.hpp
       └── NoneGC.hpp        → 上面这一整条 + IGC.hpp + Object.hpp
```

21:09 对方把 `GC.hpp` 改成只剩一串 `#include` 的迁移说明 stub 之后这个雷解除了，但依赖它的分层本身是好的 —— 它让「改 GC 实现」与「改命令行参数校验」在编译期互不影响 —— 所以保留。

---

## 3. Arena 分配器（`ArenaAllocator.hpp`）

### 3.1 块大小

**每个常规块都是同一个大小，默认 16MB，不做几何增长。** 下限 64KB。

- 默认值与下限都定义在 `GcOptions.hpp`，`ArenaAllocator` 的 `DEFAULT_BLOCK_SIZE` / `MIN_BLOCK_SIZE` 引用它们 —— **单一来源**，避免「帮助文本写 16MB、代码里是 8MB」这种只有跑 `--help` 才发现的不一致。
- 命令行拦一次下限，给用户一句能照着改的话；`ArenaAllocator` 构造时再夹一次，给内部调用者兜底。两处同源，不可能说出不同的数。
- **为什么不用几何增长**：目标用户是「要内存确定性」的 C++ 迁移者。几何增长让「最多占多少内存」依赖历史分配模式，那恰好是这个策略要卖掉的性质。可预测 > 少几次 `malloc`。要改只改 `pickBlockSize()` 一处。

### 3.2 块链表策略

**单链表 `Block* next`，头插。`current_` 指向正在碰撞分配的块。**

- `alloc` 只碰 `current_`，O(1)，热路径上没有任何查找。
- 析构从 head 走一遍，O(块数)。
- **为什么不用 free list**：arena 不回收单个对象，块一旦挂上去就不会被摘掉，所以不需要可摘除的结构。free list 在这里只会是死代码，而且会被后来的人误读成「这里支持回收」。
- **为什么头插而不是尾插**：析构顺序与分配顺序相反，先分配的块最后释放。16MB 以上的块通常走 mmap，头插让它们的释放尽量聚在一起。

### 3.3 块头与数据的对齐（本轮踩到并修掉的真 bug）

`Block` **刻意没有一个 `data` 成员**，data 偏移由 `dataOffset()` 算出、`dataOf()` 取指针。

初版写的是 `uint8_t data[1]` 并配 `dataOffset() = alignUp(sizeof(Block), kAlign)`，看起来两者一致 —— **实测不一致**：三个 `size_t` 成员占 24 字节，`data[1]` 在偏移 **24**，而 `sizeof(Block)` 被对齐填充到 32，于是 `dataOffset()` 返回 32。返回 `blk->data` 拿到的是 `base+24`，比声称的少 8 字节。

**后果：每一次分配都少 8 字节对齐。** 自测实测所有返回指针 `mod 16 == 8`，而 `alignof(std::max_align_t) == 16`（`IAllocator.hpp` 把这条写成了接口契约）。这是本轮真的踩到、并且**只有靠逐指针实测才抓得到**的 bug —— 对 `Object`（`alignof == 8`）放 `double`（`alignof == 8`）都不会崩，只会在将来某个 16 字节对齐的类型出现时炸。

改成「块头不含数据成员」之后，偏移只有一个来源，不存在 `sizeof` 与成员偏移对不上的可能。

对齐取 `alignof(std::max_align_t)`（本机 16）而不是 8：arena 内存要被 placement-new 成任意 C++ 类型，8 字节对齐的块放 16 字节对齐的类型就是 UB。

### 3.4 碰撞分配与超大对象

`used` 是单调递增的游标，唯一例外是 `free()` 的 LIFO 回退（§3.5）。

**单个对象大于整块时，不二分、不拆分，给它单独开一块刚好装下它的块**（`pickBlockSize`）。为什么不塞进「当前块剩下的 3KB」：那是碎片化的经典来源，一个 40KB 的数组会让后面所有 1KB 以下的分配都落到新块，16MB 块的有效利用率断崖。

溢出检查写全了：容量判断用**减法** `want <= capacity - off` 而不是相加；块大小用 `cap > SIZE_MAX - dataOffset()` 拦。这些地方一旦绕回就是堆破坏，比 OOM 难查得多。

### 3.5 `free()` 的诚实说明（最容易埋雷的一处）

arena **不能**释放非末尾分配的内存。分两种情况，**都计数**：

1. **LIFO 回退**：free 的正好是 `current_` 块最后一次分配时，把游标退回去。零成本。
2. **其余情况静默忽略**，计入 `free_ignored_` / `free_ignored_bytes_`。静默忽略而不是抛异常，因为「忘了 arena 不能 free 任意对象」是一种**正常用法**，不是 bug；但它**必须在统计里可见**，否则就是无声泄漏 —— 这两个计数器存在的唯一理由就是这个。

**判定用显式的「上一次分配」记录（`last_off_` / `last_size_`），不是 `ptr + size == bump 游标` 那种算术比较。** 真实理由有三条：

1. 它把「size 必须与申请时一致」变成**显式相等判定**。用算术比较时这条契约是「碰巧成立」的 —— `ptr + 错的长度 == 游标` 会失败，但那是布局的巧合，不是写下来的规则。契约应当被写出来。
2. 它让**重复 free 天然不可能**：回退后 `last_off_` 被清成 `kNoLast`，同一个指针再也匹配不上。算术法则要看 `used` 此刻恰好是多少。
3. `last_off_` 是**不可变的历史**，`used` 是可变的游标。将来若为 `using` / 作用域加「批量回退到某个标记」的 API，游标会被别的原因搬动，那时算术判定会跟着错，而记录法不会。

> **⚠ 一条我一开始写错、后来实测纠正的说明**（留着是因为它太容易被再写错一次）：
> 初版注释声称「`alloc(100)` 之后游标会对齐到 112，所以 `p+100 == data+112` 不成立，算术法会误判一次**合法的** LIFO 释放」。
> **这个说法不成立。** 对**最后一次**分配，两种判定恒等价：
> - 算术法 `data+off+want == data+used`（因为 `used` 就是 `off+want`）
> - 记录法 `off == last_off_ && want == last_size_`（赋值时就是这样写的）
>
> 那个场景里 `p` 已经不是最后一次分配，**两种方法都（正确地）忽略它**。我写了 `build/agent-gc/probe_lifo.cpp` 模拟四种场景逐一比对（`alloc(100)` 后立刻 free / 有后续分配时 free 旧的 / 连续 free 两个 / 跨块后 free），结论栏全是「一致」。
>
> 所以**这不是一个被修掉的 bug，而是两种等价写法的取舍**。取记录法的理由是上面那三条，不是「算术法有 bug」。`ArenaAllocator.hpp` 里也写了同一段纠正。

**重复 free 是安全的**：第一次回退把 `last_off_` 清成 `kNoLast`，第二次判定必然失配，落进「忽略并计数」分支。非 LIFO 指针的重复 free 同样落进那一分支。两种情况都不会二次归还内存。（`IAllocator.hpp` 要求实现者自己保证这一条。）

**`alloc(0)` / `free(p,0)` 归一化成 1 字节。** `IAllocator.hpp` 要求 `alloc(0)` 返回「非空、可传给 free 的**唯一**指针」，返回 `nullptr` 不行。不归一的话 bump 游标前进 1 而 free 的 size 是 0，LIFO 判定必然失配，这一对永远回收不掉 —— 一个只在边缘路径上出现、且无法自愈的 1 字节泄漏。

**⚠ LIFO 回退的深度只有 1（已知限制，不是 bug）。** 回退一次之后 `last_off_` 被清成 `kNoLast`，于是再往前一次的分配就没有记录了。即 `alloc(p1); alloc(p2); free(p2); free(p1);` 里只有第二次 free 生效。

- **为什么不做成任意深度**：任意深度需要一份「每次分配的 (offset, size)」历史栈，代价是**每个对象 8 字节的常驻记账**。对默认 16MB 块、对象平均几十字节的 arena 来说那是 10%+ 的额外内存，用来支撑一个本轮根本用不上的能力。
- **影响面**：`§6.3` 的 `defer release(r)` 在**单层**作用域下成立；嵌套作用域内层先析构（深度 N），那时不够用。
- **届时的出路**：(a) 每个作用域一个子 arena（arena 套 arena，天然支持任意深度且零记账成本）；(b) 加记账栈。**倾向 (a)** —— 它连 free 的调用顺序都不要求，正好符合「RAII 析构顺序就是 LIFO」这条语言事实。
- 深度 1 已经覆盖的实际用法：出错路径上的「刚分配就发现参数不对，撤销掉重试」。

### 3.6 三个统计量怎么算（不要混）

| 统计量 | 语义 | 用途 |
|---|---|---|
| `bytesAllocated()` | 累计**交到调用方手上**的字节数。**单调不减**，LIFO 回退**不减它** | `IAllocator.hpp` 规定的「累计」语义 |
| `liveBytes()` | `bytesAllocated() − bytesFreed()` | **堆上限校验该用的量**。用累计数会让阈值单调发散、GC 永远追不上 |
| `reservedBytes()` | 累计**向系统要过**的字节数（含块头与未交出尾部） | 真实进程内存占用，和 OS 对账用这个 |

`reservedBytes ≥ bytesAllocated`，差额是块头 + 最后一个块没交出去的那一截。

### 3.7 OOM：受控抛异常，绝不返回 nullptr

两条路，都抛 `OutOfMemoryError`（§5.1 要求复用现有类型）：

1. **显式 `maxHeap`**（`setMaxHeap`，arena 专有，不在 `IAllocator` 接口里）→ 分配前判断。
2. **系统给不出新块**（`::operator new` 抛 `bad_alloc`）→ 捕获后转成 `OutOfMemoryError`。不能让 `bad_alloc` 逃到 VM 外面变成进程崩溃。

- **`maxHeap` 的存在不是装饰**：没有它就无法在测试里**确定性**地触发 OOM 路径，而「受控 OOM 而不是段错误」正是验收项。
- 判定依据是 **liveBytes**（`exceedsMaxHeap`），与 `IAllocator.hpp` 一致。溢出安全的写法是 `live > max - want` 而不是 `live + want > max` —— 后者在绕回 `size_t` 时会变成小数，于是上限判定**误判为通过**，随后拿天文数字去 `::operator new`。
- 顺序上先判上限、再向系统要块，这样设了小 `maxHeap` 时**不会真的分配**。
- **`alloc` 失败一律抛异常，绝不返回 `nullptr`**（`IAllocator.hpp` 的明文契约）。

**自测抓到的第三个真 bug**：`maxHeap` 初版只在 `allocSlow` 判，热路径不判。于是「当前块还装得下」的分配会绕过上限一路发出去，`setMaxHeap` 形同虚设。现在热路径与慢路径共用 `exceedsMaxHeap()`，不写第二份。

### 3.8 析构契约（一个前提，不是保证）

整块还给系统时**不会**对块里的对象调用析构函数。这在**当前**是安全的，因为已有的 `Object` 子类里没有需要析构的成员：`Value` 平凡可析构，`MapObject::Entry` 是 POD，`buckets` 指向块内内存。

但这是**一个前提，不是保证**：将来若某个 `Object` 子类加了 `std::string` / `std::vector` 成员，arena 就会静默泄漏它们的堆内存，**而且不会有任何报错**。在 arena 层解决不了：块里装的是 placement-new 出来的对象，分配器不持有它们的析构函数指针，而 `IAllocator` 接口里也没有「登记析构器」的位置。收口办法见 §8.6。

### 3.9 线程安全

无锁、非线程安全。VM 单线程执行字节码，GC 也在同一线程上跑。不加锁是刻意的：加了锁就等于承认多线程分配，而那需要先定 GC 线程模型（§5.5 的迁移清单里没有这一项，说明本轮确实按单线程设计）。

---

## 4. NoneGC（`NoneGC.hpp`）

### 4.1 语义

**分配了就不还，程序结束时整块还给操作系统。** `IAllocator` 用 arena，`IGC` 的回收全是空实现。

### 4.2 为什么不与 HeapGC 共享标记算法（任务书明确要求，同意且理由不止风格）

1. **共享就得共享整套标记机制**（`HeapGC` 里那组 `markObject` / `pushMarked` / `drainMark` / `markAll` / `expandMarked` 及其 inline 定义）。`NoneGC` 一个都不用。继承过来就是几十行死代码，而死代码会被后来的人误读成「这条路径也会标记」。
2. **`marked` 标志会变成共享可变状态**：mark-sweep 在 `sweep()` 里靠 `if (obj->marked) { obj->marked = 0; ... }` 就地清标志。两个 GC 实例交替作用于同一批对象时，清标志的时机不同会直接产生错标。markValue 只入标记不排空的「解法 A」（`IGC.hpp` 里那段设计说明）把这个窗口拉得更长。
3. **§5.5 明确「不要顺手优化，这轮只改分配器出口，不改算法」**。从 `HeapGC` 里抠方法出来继承，等于把这条禁令从内部绕过去了。

**所以 `NoneGC` 独立实现，不继承 `GarbageCollector` / `HeapGC`。** 另一条理由：它的 `alloc` 里写着

```cpp
if (bytes_allocated_ + size > next_gc_threshold_) { ... collect(); }
```

这一行在「不回收」策略下是纯粹的浪费，而且会把 `gc_count` 刷成一个毫无意义的数字。继承它就得改它，一改就违反 §5.5。

**真正共享的是「簿记」**，本文件照搬了三样（理由逐条给）：

- 对象链表形状：`Object* next` 头插（与 `HeapGC` 的 `registerObject` 同形）
- `registerObject` 的语义：头插 + 计数（同一个函数，逐行等价）
- 「分配与构造分成两步」：raw 内存由 `alloc` 给、对象由 `create` 填（`HeapGC` 的 `allocateRaw` + `ObjectFactory.hpp` 里那四个 `create(..., IGC*)`），理由**原文照抄**：将来换内存池时构造侧不用改

> **这一节刻意只写符号名、不写行号。** `HeapGC.hpp` / `IGC.hpp` 在本轮期间被另一条线反复重写（类名 `GarbageCollector` → `HeapGC`，行号整体位移），写死的坐标必然过期，而**过期的坐标比没有坐标更坏** —— 读者会照着搜一个不存在的位置，然后开始怀疑这段说明是不是编的。核对方式：按符号搜（`grep -n 'drainMark' HeapGC.hpp`）。同样的理由适用于 §8 全部条目。

### 4.3 `collect()` 只更新统计

```cpp
void collect() { collect_requests_++; }
```

`gc_count` 记的是 **`collect()` 的调用次数**，不是「真的回收了几次」。它在报告 / `--gc-stats` 里必须换个名字呈现（collect 请求数），否则会显示一个不反映任何内存变化的 `gc_count`，看起来像 bug。

`objects_alive` / `bytes_freed` 不在这里更新 —— 见下一节。

### 4.4 `stats()` 每次调用都刷新（自测抓到的第四个真 bug）

初版只在 `collect()` 里更新 `stats_`。于是「分配 100 个对象之后、collect 之前」读 `stats().bytes_allocated` 拿到的还是 **0**。

`IGC` 的 `stats()` 返回类型是 `const Stats&`，**返回引用**，所以调用方理所当然地以为它是当前值 —— `HeapGC` 的 `stats()` 就是随取随新的。**接口形状一样而新鲜度不一样，比没有 `stats` 更危险。**

现在的做法是**把刷新放进取值这个动作本身**，而不是放进某个变更路径；`object_count_` 是唯一的状态，`stats_` 是 `mutable`（接口逼出来的，不是图省事）。这样就**不可能**返回陈旧值。

### 4.5 根集合：照收不误，collect 不读

`setRootTracer` 存回调但**永不调用**。有依据：两个 VM 头文件里那个 tracer 的函数体只有 `(void)g` 加一串 `markValue(...)`，而 `markTaskValues` 同样只有 `markValue` —— **没有任何可观察的副作用**，所以「不调用」与「调用但不标记」在语义上不可区分，而前者省掉整张对象图的遍历。

换句话说 `--gc=none` 省下的不是「标记的时间」，是「每次 collect 都要走一遍全部 globals + constants + 所有存活任务的寄存器窗口」这件事本身。

根集合**照收不误**（`addRoot` / `addRootRange` 正常记录），只是 collect 时不读。保持数据在手是有意的：§6.3 的 `using` 将来需要知道自己逃逸了什么，那时不用重新加接口。

`markValue` 是空实现，**不是「还没写」，是语义上就该什么都不做**：没有标记就没有可达性，也就没有「标记一个对象」这个动作。保留它是为了让 VM 侧的 root tracer 代码在两个策略下能一字不改地跑。（那两段代码的行号在迁移中被反复搬动，所以这里只描述结构不写行号。）

### 4.6 `setThreshold` / `setCollectOnOOM` 是无效参数但不静默糊过去

- `setThreshold` 什么都不做，因为触发条件不存在。**但要说明「为什么」**：调用方（VM）传了 threshold，说明它以为自己在控制回收节奏，需要知道这个假设在 `none` 策略下不成立。接线那一行的人会读到这段注释。
- `setCollectOnOOM` 同理：`none` 策略没有「OOM 前先回收」这回事。

### 4.7 对象工厂为什么不写在本文件里

`Object.hpp` 里那段说明已经把这件事分给 `core/ObjectFactory.hpp` 了（「三个带 gc 参数的 create 重载**只在这里声明**，实现在 `core/ObjectFactory.hpp`……`Object.hpp` 是纯值/对象定义，不该知道 GC 的存在」）。而该文件已落地，里面有四个 `create(..., IGC*)` 的 inline 定义和一个调 `gc.registerObjectLocked(obj)` 的 `registerOnce`。

所以 `NoneGC` **不再自带工厂** —— 那会是同一件事的第三份实现，而第三份一定会变成没人更新的那一份。

自测里我写了本地工厂来验证「arena 内存真的能被 ekolang 对象用」，但它是**测试脚手架**，写在 `test/arena_selftest.cpp` 里，不在产品头里。

### 4.8 `registerObjectLocked` 与「登记对象」这个规格书缺口

**`IGC` 曾一度缺「登记对象」的方法**：`IGC.hpp` 的全部虚函数里没有任何一个能把新对象挂进 GC 的对象链表。也就是说 `ObjectFactory.hpp` **无法只对着 `IGC` 写出来**，它必须依赖某个具体实现。

**这个判断不是我推测的**：`HeapGC` 那边在同期也自己写了「规格书 IGC.hpp 目前**没有** `registerObjectLocked`……如果 `ObjectFactory.hpp` 不 include 头文件声明会失败」。两条线各自独立撞到同一堵墙上，墙是真的。

**对方随后在 `IGC.hpp` 里补上了纯虚 `registerObjectLocked`**，树才重新能编。`NoneGC` 已实现它：

```cpp
void registerObjectLocked(Object* obj) override { registerObject(obj); }
```

「Locked」在 `HeapGC` 里意味着「别在持有对象链表锁的时候调」。**本类没有任何锁**，单线程执行字节码，所以这个后缀在这里**不携带语义** —— 直接转调即可，而且这是唯一诚实的实现：假装它锁了什么会误导后来的读者。

`IGC.hpp` 的设计说明把命名交给 M1-A 定（倾向改成 `registerObject`）。本类两个都实现了，所以无论怎么定，改名都不需要动我这边。

**§5.2 应当把「登记对象」写进接口定义** —— 它不是可选项，是 `ObjectFactory` 能存在的前提。

### 4.9 对齐自检

```cpp
static_assert(alignof(std::max_align_t) >= alignof(Object), ...);
static_assert(alignof(std::max_align_t) >= alignof(Value),  ...);
```

本机实测 `alignof(max_align_t)=16`、`alignof(Object)=8`、`alignof(Value)=8`，当前恒成立（16 ≥ 8）。**它是为了挡住将来某个对象类型变成 16+ 字节对齐时把 arena 打穿**，不是描述现状。

---

## 5. 被阻塞的部分：`--gc=none` 无法端到端跑用例

### 5.1 阻塞点

两个 VM 头文件里的 GC 成员仍然声明成**按值的具体类型**：

```cpp
// interpreter/vm/VMOptimized.hpp 与 interpreter/vm/VM.hpp 各一处
HeapGC gc;          // 本轮期间这个类还被改名过，历史名是 GarbageCollector
```

`getGC()` 返回的也是这个**具体类型**成员的引用（两处都是 `HeapGC& getGC() { return gc; }`），VM 内部全程按具体类型使用它。所以「换策略」不是一个开关能做的事，必须先把它改成 `IGC*` —— 那是 M1-D 的文件，不在本轮所有权内。

**⚠ 这个类名在本轮被另一条线改过（`GarbageCollector` → `HeapGC`），行号也整体位移。** 所以本报告、以及 `main.cpp` 里那段用户可见的错误消息，**一律按符号定位，不写行号**。这不是谨慎过头：我在本轮里已经因为写死行号而把同一个事实写错三次。

### 5.2 为什么不能静默 no-op

那会是任务书明令禁止的静默回退，而且是最坏的那种：用户会得到一个**跑得好好的 mark-sweep 进程**，以为自己开了 arena、据此下了「内存曲线很平」的结论，然后去查一个根本不存在的 bug。宁可拒绝启动。

所以 `main.cpp` **响亮报错并 `return 1`**，错误消息里点名缺哪一处接线、给出「怎么定位」的符号名。位置在 `--version` / `--help` 之后，所以 `ekoc --gc=none --help` 仍能打出帮助。

### 5.3 交接清单（属 M1-D，共两步）

1. 两个 VM 头文件里 GC 成员改成 `IGC*`（或 `std::unique_ptr<IGC>`），并适配所有 `gc.*` 调用点 —— 在两个头文件里搜 `gc.` 逐个过。**行号会漂，按符号找。**
2. `Interpreter.hpp` 的 `initVM()` 读 `core/GcOptions.hpp` 的 `gcOptions()` 选实现。**这是 1 个 include + 1 行读值**：

   ```cpp
   #include "core/GcOptions.hpp"
   // ...
   gc = (gcOptions().strategy == GcStrategy::None)
          ? std::make_unique<NoneGC>(gcOptions().arenaBlockSize)
          : std::make_unique<HeapGC>(gc_threshold);
   ```

`ObjectFactory` 那一侧已经齐了（`IGC::registerObjectLocked` 已就位，`vm/GC.hpp` 已正确 include 它），**不需要第三步**。

---

## 6. `test/gc_oom.eko` 在 `--gc=none` 下的 OOM：**未验证 + 算术预判**

**先说清楚：这一条我没能实测**（被 §5 挡住）。下面是算式和预判，不是结论。

`test/gc_oom.eko` 造 10 万层嵌套数组：

```
sizeof(ArrayObject) = 24
slotsFor(10)        = 10*2 + 4 = 24 槽
每层                 = 24 + 24 * sizeof(Value)=16  = 408 字节
10 万层              = 40,800,000 字节 ≈ 38.9 MiB
```

**408 这个数已被独立印证**：`ekoc --max-heap 8388608 test/gc_oom.eko` 报

```
错误 [0:0]: RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit reached after GC
```

requested 正好是 408。所以 `sizeof` 的数学与受控 OOM 路径（非段错误）都成立。

**但「arena 必然 OOM」这个预测未必成立**，理由：mark-sweep 在这个用例里**也回收不到什么** —— 每层都被下一层的 `a[0] = chain` 串起来，整条链可达。两种策略的差别只落在循环内的**临时垃圾**（mark-sweep 会收，arena 不会）。

实测数据支持这一点：mark-sweep 跑完 `gc_oom.eko` 峰值 **45.00 MB**（含约 4.3 MB 的进程基线开销），也就是 38.9 MiB 的数组数据基本全在。换成 arena 只会因为循环内临时垃圾而**略微**更高，不会有量级差别。

**所以规格书 §6.2 的「arena 必然 OOM」这个预测，在本用例上可能不成立。** 这一条要等接线完成后实测确认。

---

## 7. CLI 行为（全部实测）

### 7.1 选项

```
--gc <策略>        mark-sweep（默认）| none
--gc-arena-size N  arena 初始块大小（字节，默认 16MB）。仅对 --gc=none 生效；小于 64KB 会被拒绝
```

两种写法都收（`--gc=x` 与 `--gc x`），与既有的 `--target` / `--artifacts` 保持一致。

**解析与校验全部委托给 `GcOptions.hpp`，不在 `main.cpp` 里手写。** 理由：那两个解析器同时被 `main.cpp`、将来的 `Interpreter` 接线、以及 `test/arena_selftest.cpp` 用到，三处各写一遍必然漂移，而漂移的方向通常是「命令行比测试更宽松」—— 也就是只有人手敲才会踩到。

### 7.2 策略名解析：**严格**

**只认 `mark-sweep` 和 `none` 两个名字**：不做前缀匹配、不做大小写折叠、不做「认不出来就当默认」。

为什么要这么严：这条参数直接决定进程的内存行为。`--gc=none` 打错成 `--gc=non` 而被静默当成 mark-sweep，是最难查的一类 bug。宁可拒绝启动。

实测拒绝的输入（全部 exit 1）：

| 输入 | 结果 |
|---|---|
| `--gc=bogus` | `错误: --gc=未知 GC 策略 'bogus'。可用值: mark-sweep（默认）\| none` |
| `--gc non`（空格形式） | 同上，含引号里的原值 |
| `--gc=None` / `--gc=NONE` | 拒绝（大小写不折叠） |
| `--gc=mark` / `--gc=marksweep` / `--gc=mark_sweep` | 拒绝（前缀 / 去连字符 / 下划线） |
| `--gc=" none"` / `--gc="none "` | 拒绝（前后空白） |
| `--gc=arena` | 拒绝（见 §8.2） |
| `--gc`（缺值） | `错误: --gc 需要一个策略名。可用值: mark-sweep（默认）\| none` |

### 7.3 字节数解析：**比 `std::stoull` 严**

实测 `std::stoull` 的松散行为（g++ / MinGW-w64）：

```
stoull("12abc") = 12                   ← 静默截断
stoull("-1")    = 18446744073709551615  ← 负数变成天文数字
stoull(" 42")   = 42                   ← 静默吃空白
stoull("+7")    = 7
stoull("0x10")  = 0                    ← 十六进制字面量变成「不限制」！
stoull("")      = 抛 std::invalid_argument
stoull("9999…")  = 抛 std::out_of_range
```

`0x10` → 0 那条最危险：`--gc-arena-size=0x1000000` 会静默变成「0 = 不限制」，而用户以为自己设了 16MB，然后疑惑「为什么 arena 这么省内存」。

`parseByteSize` 逐字符校验 + 自己做的溢出检查（不靠抛异常），实测全部按预期处理：

| 输入 | 结果 |
|---|---|
| `--gc-arena-size=0x10` | `错误: --gc-arena-size '0x10' 不是合法的字节数（只接受十进制数字；不接受正负号、空白、0x 前缀、千分位）` |
| `--gc-arena-size=-1` | 同上（`stoull` 会给出天文数字） |
| `--gc-arena-size=12abc` | 同上（`stoull` 会静默变成 12） |
| `--gc-arena-size=1e6` / `1,024` / `16MB` | 同上 |
| `--gc-arena-size=99999999999999999999999` | `错误: --gc-arena-size '…' 过大，超出 size_t 范围` |
| `--gc-arena-size=1000` | `错误: --gc-arena-size 1000 太小。arena 的「一块」至少要有 65536 字节（64KB），否则几乎每个对象都要单独占一块，退化成逐对象 malloc` |
| `--gc-arena-size`（缺值） | 取下一个 argv 当值 → 若不是数字则按上面第一条报错（与既有 `--max-heap` / `--read-eko` 同风格） |

### 7.4 `--gc=none` 的报错（实测，exit 1）

```
错误: --gc=none 参数已识别，但 VM 尚未接到 IGC 接口，本轮无法启用。

  原因: 两个 VM 头文件里的 GC 仍是**按值的具体类型成员**
        （在 interpreter/vm/VMOptimized.hpp 与 interpreter/vm/VM.hpp
          各搜一个形如 `HeapGC gc;` 的按值成员；getGC() 返回的也是这个
          具体类型成员的引用，VM 内部全程按具体类型使用它）。换策略必须
          先把它改成 IGC*，那是 M1-D 的文件，不在本轮改动范围内。

  已就绪: core/ArenaAllocator.hpp（arena 分配器）与 core/NoneGC.hpp
        （arena 版 IGC 实现）都已实现，240 项自测全过。

  还缺两步（属于 M1-D，详见 doc/gc-runtime-option.md §5）:
    1) 两个 VM 头文件里 GC 成员改成 IGC*，并适配所有 gc.* 调用点
       （在两个头文件里搜 `gc.` 逐个过；行号会漂，按符号找）
    2) Interpreter.hpp 的 initVM() 读 core/GcOptions.hpp 的 gcOptions()
       选实现

    自测: test/arena_selftest.cpp（240 项，不依赖 VM，M1-D 接线前
          别删 —— 那两个类在 CLI 上够不着，它是唯一的验证途径）

  本次未改用 mark-sweep 继续执行: 那样等于把 --gc=none 变成静默回退。
```

### 7.5 原有行为未被破坏

`--gc-bogus`（完全未知的选项）仍报 `未知选项: --gc-bogus`（exit 1）。`--help` 里新增了 3 行（`--gc` 两行 + `--gc-arena-size` 一行），并顺手补了**一直缺失的 `--max-heap` 帮助行**（见 §8.4）。

---

## 8. 顺带发现的问题（都不是本轮引入的，按归属列出）

### 8.1 ~~`IGC` 接口缺「登记对象」的方法~~ —— **已由对方补上，规格书仍需补**

曾一度 `IGC` 的全部虚函数里没有任何一个能把新对象挂进 GC 的对象链表，导致 `ObjectFactory.hpp` 无法只对着 `IGC` 写出来。两条线各自独立撞到同一堵墙上（`HeapGC` 那边也自己记了同一个问题）。

对方已在 `IGC.hpp` 里补上纯虚 `registerObjectLocked`，`ObjectFactory.hpp` 的 `registerOnce` 已在调它，树恢复可编。

**但规格书 §5.2 仍应把这一条写进 `IGC` 的接口定义** —— 它不是可选项，是 `ObjectFactory` 能存在的前提。下一个照着规格书重写接口的人会再踩一次。

### 8.2 `--gc=arena` 不是合法策略名（判据与规格书不一致）

任务完成判据里写了「`--gc=none` / `--gc=arena` 跑通」，但**规格书只列了 `mark-sweep` | `None`**。本轮以规格书为准，`--gc=arena` 走「未知 GC 策略」清晰报错。

如果 `--gc=arena` 确实是想要的用户可见名字（`none` 是内部名，语义上等于「arena + 不回收」），那要么在解析里加别名，要么改判据。**这是判据与规格书的不一致，不是实现缺陷**，需要决策方拍板。

### 8.3 `--gc-stats` 当前是坏的

`Interpreter.hpp` 的 `printGCStats()` 里 `vmPtr` 为 null（`dynamic_cast<VM*>(vm)` 失败），所以 `--gc-stats` 恒打印

```
=== GC Stats: 不可用（VM 未暴露 GC）===
```

既有缺陷，非本轮引入，但它是「内存占用实测数据」的官方通道，被挡了。所以本报告的内存数据全部走**外部测量**（§9.4），并自带采样器标尺。

### 8.4 `--max-heap` 的数值解析很松散（**同一个文件里，本轮未改**）

`main.cpp` 里 `--max-heap` 用 `std::stoull`，因此：

```
ekoc --max-heap 12abc   →  静默变成 12
ekoc --max-heap 0x10    →  静默变成 0（= 不限制！）
ekoc --max-heap -5      →  静默变成 18446744073709551611
```

**本轮没有改它**，理由：(a) 不在本任务范围；(b) 改了可能影响别的线正在做的 OOM 复现命令。`parseByteSize` 已经写好，要收口就是把 `--max-heap` 的解析换成它，一行的事。

另外 `--max-heap` 一直**没有帮助行**（解析了但 `--help` 里没写），本轮顺手补上了。

### 8.5 源码坐标在本轮漂移得很厉害（方法论记录）

工作期间这些文件被反复重写（下表按实测 mtime）：

| 时刻 | 文件 | 事件 |
|---|---|---|
| 20:52:16 | `core/OutOfMemoryError.hpp` | 落地 |
| 20:52:37 | `core/IAllocator.hpp` | 落地 |
| 20:53:18 | `core/IGC.hpp` | 落地 |
| 20:54:03 | `core/Object.hpp` | 工厂参数从 `GarbageCollector*` 换成 `IGC*` |
| 20:58:14 | `core/ObjectFactory.hpp` | 落地 |
| 21:08:26 | `core/HeapGC.hpp` | 落地 |
| 21:09:03 | `vm/GC.hpp` | **13383 B → 只剩一串 include**，变成迁移说明 stub，重复的 `OutOfMemoryError` 与陈旧工厂随之删掉 |
| 21:10:17–21:14:24 | `HeapGC.hpp` / `IGC.hpp` | 补 `registerObjectLocked`，树重新能编 |
| 21:16–21:27 | `TypeChecker.hpp` / `SemanticAnalyzer.hpp` | 另一条线的类型检查工作，更严的诊断一度造成 6 个 golden 失败 |
| 21:46–21:56 | `vm/VM.hpp` / `vm/VMOptimized.hpp` | **GC 成员改名 `GarbageCollector gc;` → `HeapGC gc;`**，`getGC()` 返回类型随之改，行号整体位移 |
| 21:56 | `vm/GC.hpp` | 补上 `#include "../core/ObjectFactory.hpp"`（本报告 §8.7 的权宜 include 因此变得多余） |

**后果**（本轮实际踩到的，不是假想）：

- 我最初按规格书写的 `__has_include` fallback 立刻作废（真实头文件落地了），残留会静默定义出**不同的 `IAllocator`**，那才是真正的 ODR 违规。已全部删掉。
- 我在 `NoneGC.hpp` / `ArenaAllocator.hpp` / `GcOptions.hpp` 里写的行号注释，**在写完到复核之间就有一批失效了**。已全部改成按符号定位。
- 我在 `main.cpp` 的用户可见错误消息里写的 `GarbageCollector gc;` 和「13 + 8 处调用」，在复核时**类名已经被改掉**。已改成「各搜一个形如 `HeapGC gc;` 的按值成员」+「搜 `gc.` 逐个过」。
- 第一次跑套件时得到「基线 71/73、我的 67/73」的差值，差点当成自己的问题。**实际原因是树在两次运行之间被改了**。必须**同一秒重建两个二进制再比**，否则量到的是漂移不是差异。

**因此用户可见的消息与跨文件引用一律按符号定位，不写行号。** 行号只留在「我的文件里引用我自己的文件」的位置，且是复核过的。

### 8.6 arena 不跑对象析构（前瞻，见 §3.8）

需要一条「登记析构器」的机制。收口候选：(a) §6.3 的 `defer` 钩子；(b) M2 引入需要析构的类型时给 `IGC` 加登记回调。**本轮不做**（超出 §3.3 + §6 的范围），但已写进头文件以免将来误以为 arena 天然安全。

### 8.7 ~~`main.cpp` 的一行权宜 include~~ —— **已删，对方补在了正确位置**

`core/ObjectFactory.hpp` 里的 `create(..., IGC*)` 是 **inline 定义**。本轮中段，整棵树里**没有任何一个翻译单元 include 它**，于是所有调用点编译得过、链接不过，报 undefined reference。我当时在 `main.cpp`（本工程唯一参与链接的 TU）兜了一行权宜 include。

**对方随后把正确的 include 补进了 `vm/GC.hpp`（真正的使用方）**，所以本轮已把那一行删掉，并实测确认：删掉之后 `main.cpp` 仍能编译 + 链接 + 运行（`ekoc --version` 正常）。那一行连同它的 8 行说明注释一起消失，所以 `main.cpp` 的净增量从 +120 回到 **+112**。

留档是因为这属于「权宜方案的撤销」—— 没有记录的话，下一个人会重新踩一遍链接错误。

### 8.8 `HeapGC` 的 `bytesAllocated()` 语义与接口不一致

`IAllocator.hpp` 明确把 `bytesAllocated()` 定义为**累计**并要求回收时**不减**，而 `HeapGC` 的 `sweep()` 里写着 `bytes_allocated_ -= objSize;` —— 减掉了。

`NoneGC`/arena 的 `bytesAllocated()` 是**严格单调**的，符合接口。所以**跨策略比较 `--gc-stats` 时要小心**：两边的这个数字含义不同。这是对方那条线的事，本轮只记录。

---

## 9. 证据

### 9.1 二进制身份

| 产物 | 大小 | 构建时刻 | sha256（前 16） |
|---|---|---|---|
| `build/agent-gc/ekoc_gc.exe` | 1305965 B | 22:17:01 | `79D0A76CEAE05B7B` |
| `build/agent-gc/arena_selftest.exe` | 185581 B | 22:16:21 | `98BC81E3E185E528` |
| `build/agent-gc/ekoc_baseline.exe`（逐字节比对的对照，**已清理**） | 1299191 B | 22:06:29 | `BD11BBFBF64ED279` |
| `build/agent-gc/compare_bins.py`（**已清理**） | — | — | — |

`build/` 被 gitignore，临时产物按 §11 清理。上表保留哈希是为了让「谁在什么时刻跑过什么」可追溯 —— 产物没了，记录还在。

### 9.2 源码身份

| 文件 | 大小 | mtime | 行数 |
|---|---|---|---|
| `interpreter/core/GcOptions.hpp` | 7887 B | 22:05:05 | 149 |
| `interpreter/core/ArenaAllocator.hpp` | 23824 B | 22:15:17 | 390 |
| `interpreter/core/NoneGC.hpp` | 20857 B | 22:03:56 | 336 |
| `interpreter/main.cpp` | 28057 B | 22:19:14 | 515（HEAD 版 346，**+112 / −0**） |
| `test/arena_selftest.cpp` | 36162 B | 22:16:13 | 746 |
| `doc/gc-runtime-option.md` | 50080 B | 22:19:28 | 670 |

### 9.3 测试结果（22:06–22:07 复核）

**1) 独立自测：240 项全过，0 失败，exit 0**（`g++ -Wall -Wextra`，零 error 零 warning）

| 节 | 覆盖内容 |
|---|---|
| arena / 块内碰撞分配 | 单调递增、共享块（3 次分配仍 1 块）、累计计数、`alloc(0)` 唯一非空 |
| arena / 对齐 | 分配到**跨过第 2 块**为止（1..40 字节轮转）全程 16 对齐；`alloc(1)` 两次间距正好 16（对齐填充在生效） |
| arena / 块用尽 | 开第 2 块、`reservedBytes ≥ bytesAllocated`、差额 < 一整块 + 块头（**尾巴是预留量的一部分**）、块大小不几何增长 |
| arena / 大对象 | 独占整块（不挤进已有块）、`largestBlockBytes` 达标、独占后仍能继续分配 |
| arena / free | LIFO 回退、非 LIFO 忽略并计数、重复 free 安全、`alloc(0)/free` 配对、`free(nullptr)` 不崩且**不**计入忽略计数、**深度 1 限制被钉住**（连续三次 free 只回收最后一次）、`alloc(100)` 立刻 free 正常回退、跨块后可回退 |
| arena / 受控 OOM | 热路径超限抛 `OutOfMemoryError`（`requested` 正确）、`liveBytes` 从不越过 `maxHeap`、失败不留字节、**不超限时正常成功（对照组，防止「一切分配都失败」冒充通过）**、`maxHeap=0` 不限制、抬高上限后恢复 |
| NoneGC / collect | 10 次 collect 后 **liveBytes 一字节没少**、`bytes_freed` 恒 0、`gc_count` 记调用次数、**collect 之前读 `stats()` 也能拿到当前值** |
| NoneGC / 标记 | tracer **一次都不被调用**、`markValue` 空实现且不改动入参、根集合照收不误且 collect 不清空、增删根、移除不存在的根安全、无效开关不崩 |
| NoneGC / 对象 | 从 arena 造 String/Array/Map：String 内容逐字节 + NUL 结尾 + `marked==0` + `next==nullptr`；Array 24 槽全 nil、下标读写回读一致、余量槽 `length..capacity-1` 全部可写可回读；Map 桶数/计数/桶数组全空；对象链可完整遍历；**`bytes_allocated == liveBytes`（没有一分在 new 上）**；`liveBytes` 覆盖三对象完整字节 |
| GcOptions / 策略名 | 默认值、2 接受 / 14 拒绝；**每个拒绝都验错误消息回显原值 + 列出全部可用值**；`gcOptions().arenaBlockSize` 可直接喂给 `NoneGC` |
| GcOptions / 字节数 | 4 接受 / 16 拒绝（含 `stoull` 会静默放过的全部 5 种）；**拒绝时不修改调用方的输出变量**；溢出的消息点名 `size_t` 且与「不是数字」的消息不同 |
| NoneGC / 垃圾只增不减 | 20 轮 × 100 个 408 字节垃圾 → `liveBytes` 精确等于 2000 个数组的总字节（一个都没回收）、对象链 2000 个、开多块 |
| arena / 块大小影响 | 16MB 块：交 40800 → 预留 `16MB + 块头`（不多要）；64KB 块：预留 < 128KB —— 块大小是「预留量 vs 块数」的旋钮 |

**2) golden 套件：74 / 74 passed / 0 failed**

```
$ EKO_BIN=build\agent-gc\ekoc_gc.exe python test\run_all_expected.py
==== 74 cases: 74 passed / 0 failed (vm) ====
```

**3) 逐字节比对：稳定 73 / 74，差异 1 例且该例在两个二进制里都不确定**

方法：编两个二进制，**唯一差别是 `main.cpp`**（`ekoc_baseline.exe` 用 `git show HEAD:interpreter/main.cpp`；`ekoc_gc.exe` 用工作区的 `main.cpp`）。`compare_bins.py` 对每个用例比 **stdout 字节 + stderr 字节 + 退出码**，不做任何归一化。

| 轮次 | 结果 |
|---|---|
| 22:06 复核时的第 1 轮 | 逐字节相同 **74 / 74**，差异 0 |
| 22:20 最终连测第 1/2 轮 | 逐字节相同 **73 / 74**，差异 1 —— 均为 `[异] test_goroutine.eko` |

唯一有差异的用例形如：

```
stdout 第 3 行不同:
  A: worker C done
  B: worker B done
```

**这是不确定输出，不是我的改动**：`ekoc_gc.exe` 自己连跑 4 次得到 3 个不同的 sha；`ekoc_baseline.exe` 自己连跑 4 次也得到 3 个不同的 sha。是协程完成顺序。**所以诚实的结论是「73 例稳定逐字节相同 + 1 例不确定」，而不是「74/74」** —— 74/74 只是协程恰好排成同序的那一次。

> 顺带记一个方法论陷阱：我第一次测时得到「基线 71/73、我的 67/73」的差值，差点当成自己的问题。**实际原因是树在两次运行之间被改了**（`TypeChecker.hpp` / `SemanticAnalyzer.hpp` 在跑测试前几分钟还在改）。**必须同一秒重建两个二进制再比**，否则量到的是漂移不是差异。

### 9.4 内存占用实测

**测量器**：`build/agent-gc/peakmem.cpp`（`CreateProcess` + `GetProcessMemoryInfo` 轮询，保留进程句柄）。

> 为什么不用 `Start-Process -PassThru` + `$p.PeakWorkingSet64`：那个属性在进程退出后读回来**恒为 0**（本轮实测四种调用方式全为 0），因为 PowerShell 返回的 `Process` 对象在 `WaitForExit` 之后不再持有可用句柄。
>
> 测量器本身也踩过一个坑，值得记：它把 `argv[1]` 当成「一整条命令行」传给 `CreateProcess`，于是 `peakmem.exe cmd /c exit 0 空跑` 实际启动了一个**没有参数的交互式 `cmd`**，它等输入永不退出，采样转到 120 秒超时。症状看起来像「采样器坏了」，其实是「采样器在忠实地测一个永不退出的进程」。

**自带标尺**（不标定的读数没法判断可信度）：

| 标尺 | 读数 |
|---|---|
| 子进程明确触碰 64MB | **67.41 MB**（= 64 + 约 3.4MB 的 exe/运行时开销） |

**实测结果**（22:07，`ekoc_gc.exe` = 本轮产物）：

| 场景 | 峰值工作集 | exit | 说明 |
|---|---|---|---|
| `--gc=bogus`（参数被拒） | **4.26 MB** | 1 | 进程基线开销基准 |
| `arena_selftest.exe`（全部 240 项） | **4.41 MB** | 0 | |
| `gc_churn.eko` | **15.79 MB** | 0 | mark-sweep，分配/回收 churn |
| `gc_oom.eko --max-heap 8388608` | **13.35 MB** | 1 | **受控 OOM**（非段错误） |
| `gc_oom.eko`（无上限） | **44.98 MB** | 0 | 减去 4.26 基线 ≈ **40.7 MB**，与 §6 推算的 38.9 MiB 数组数据吻合 |

**arena 侧的内部统计**（`arena_selftest` 打印，权威值）：

```
liveBytes=816000  reservedBytes=852384  块数=13  块大小=65536
16MB 块 -> 预留 16777448 字节（1 块）    = 16MB + 32 字节块头
64KB 块 -> 预留 65568 字节（1 块）
```

**「`--gc=none` 的内存占用」这个判据的诚实回答**：

- arena 的**分配器级**数字是确定的、可算的，上面就是（`reservedBytes` 与 `blocks` 随块大小的关系见 §3.1）。
- arena 在**进程级**的占用**本轮测不到**，因为 `--gc=none` 在 CLI 上被 §5 挡住，唯一跑得到 arena 的进程是 `arena_selftest.exe`（峰值 4.41 MB，但它测的是 240 个微型用例，不是真实负载）。
- 真实负载下的进程级数字**必须等接线完成后实测**，本报告不编。

---

## 10. 编码自检

```
interpreter\core    → exit 0（advisory 非阻塞，均为其他文件的）
build\agent-gc       → OK  no encoding issues
doc                 → OK  no encoding issues
```

- `GcOptions.hpp` / `ArenaAllocator.hpp` / `NoneGC.hpp`：纯 LF、无 BOM、无 NUL（逐个实测：`CRLF=0`，`纯LF=148 / 376 / 335`）。
- **选 LF 的理由不是偏好，是同代文件的一致性**：并发那条 GC 线新建的 `HeapGC.hpp` / `IAllocator.hpp` / `IGC.hpp` / `ObjectFactory.hpp` / `OutOfMemoryError.hpp` **全部是纯 LF**。同一批新增文件混两种行尾，后面 diff 与归一化都会更难读。
- `main.cpp`：纯 CRLF（`CRLF=513 / 纯LF=0`，**没有混用**），是文件原有的风格，Edit 工具保持了它。
- `doc/gc-runtime-option.md`：纯 LF、无 BOM、无 NUL（44133 B / 632 行）。

---

## 11. 清理

临时文件全部在 `build/agent-gc/`（gitignore 覆盖 `build/`）且带本轮唯一前缀，**逐个按精确文件名删除，未使用任何通配符**：

```
build\agent-gc\peakmem.cpp / .exe        （峰值内存采样器 + 标尺）
build\agent-gc\probe_lifo.cpp / .exe    （§3.5 / §12.1 的等价性探针）
build\agent-gc\ekoc_gc.exe               （含本轮改动的二进制）
build\agent-gc\ekoc_baseline.exe        （逐字节比对的对照）
build\agent-gc\main_baseline.cpp        （git show HEAD:interpreter/main.cpp）
build\agent-gc\compare_bins.py          （逐字节比对脚本）
build\agent-gc\arena_selftest.exe / .out.txt
build\agent-gc\ekoc_noinc.exe / main_noinc.cpp   （§8.7 删权宜 include 的验证产物）
build\agent-gc\alignprobe.* / blockprobe.exe / minbreak.cpp / stoull.exe / peak.cs / peakcal.cs
build\agent-gc\__pycache__\             （compare_bins.py 留下的）
```

**中途返工过一次，值得记**：我在清理时把 `build/agent-gc/gc_selftest.cpp`（原 130 项版本）一起删了，随后意识到那是 arena/NoneGC 的**唯一**验证途径（它们在 CLI 上够不着），等于让 700 多行代码失去测试。于是重写为 `test/arena_selftest.cpp` 并扩到 **240 项**（新增：拒绝时的错误消息质量、`free(nullptr)` 的 C 约定、OOM 的对照组、深度 1 限制的显式钉住、跨块对齐的真正覆盖）。

**重写过程本身有价值**：新测试第一次跑就 **12 项失败**，其中一项暴露了 §12.1 那条我自己编的「bug」；其余 11 项全是**测试自己写错了**（把「999 装得下」期望成抛异常、把「块尾巴」期望成块头大小、写到 `length` 却去读 `capacity-1`、在改了默认值之后才断言默认值……）。每一条都改成断言设计**实际**承诺的行为，并在注释里写明「初版这里为什么错」。

未执行任何 `git commit` / `add` / `reset` / `stash`。工作区里 `interpreter/core/Object.hpp` 的 `M` 与 `HeapGC.hpp` / `IAllocator.hpp` / `IGC.hpp` / `ObjectFactory.hpp` / `OutOfMemoryError.hpp` 的 `??` **都是并发那条线的**，不是本轮的。

---

## 12. 自测抓到的四个真 bug（留档，说明「测试不是走过场」）

1. **arena 每次分配少 8 字节对齐**（§3.3）—— `data[1]` 在偏移 24 而 `sizeof(Block)` 是 32。症状：所有指针 `mod 16 == 8`。只有逐指针实测才抓得到，对 `Object`/`Value`（`alignof == 8`）不会崩。
2. **`maxHeap` 在热路径被绕过**（§3.7）—— 初版只在 `allocSlow` 判上限，「当前块还装得下」的分配一路放行，`setMaxHeap` 形同虚设。
3. **`stats()` 返回陈旧值**（§4.4）—— 初版只在 `collect()` 里更新，于是「分配后、collect 前」读到 0。`IGC::stats()` 返回引用，调用方理所当然以为是当前值。改成取值时现场刷新。

三个都是「看起来能跑、实际错」的类型，**没有一个是编译错误**。

### 12.1 一条**被我推翻**的「bug」（留档，因为推翻它比发现它更说明问题）

我一度把「LIFO 判定用算术比较会被对齐填充坑到」记成第 4 个自测抓到的真 bug，写进了头文件注释、报告和自测断言。

**复核时它自己露馅了**：新写的自测里那条断言（`alloc(100); alloc(8); free(x,100)` 期望两次都回收）**失败了**，而失败原因是**深度 1 限制**（`last_off_` 已被清成 `kNoLast`），与对齐无关。于是我去写了个探针（`probe_lifo.cpp`）把两种判定并排跑四种场景 —— 结论是**完全等价**（见 §3.5 的推导与实测表）。

所以那条「bug 从未被修掉，因为根本不存在」。头文件注释、报告、自测三处都已改成正确说法。这条留在这里是想说明：**一个自测抓到的「bug」也可能是我自己编的故事**。区别在于我有没有再去构造一个能分辨两种假设的实验 —— 没构造之前，「测试通过」和「我的假设成立」是两件事。

（自测里那条断言也没有简单删掉，而是改成了**钉住深度 1 这个真实限制**：`连续三次 free 只回收最后一次，另外两次可见地进忽略计数`。将来若把深度做成任意，这条会失败并提醒更新文档。）
