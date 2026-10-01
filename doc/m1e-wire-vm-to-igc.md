# M1-E：把两个 VM 接到 IGC 上（第二轮唯一的瓶颈）

> 规格书 v1.1 `doc/GC-LIBRARY-REFACTOR-SPEC.md` §12 + §5.6
> 基线 commit `be191d0`（第一轮 10 条线成果，74/74 passed）
> 本轮完成时间 2026-09-30 23:0x–23:5x
> **全部结论均为实测输出，无「应该没问题」式断言。**

---

## 0. 一句话结论

四步全部做完，`--gc=none` 真的跑起来了，mark-sweep 与基线逐字节相同（93 例 92 同 / 1 并发抖动 / **0 不同**），
两个策略各 74/74 passed，A4 结清（`--gc=none` 下 gc_oom.eko **不** OOM，带 `--max-heap` 时走受控 `OutOfMemoryError`，**0 次段错误**）。

**一处越界**：改了 `interpreter/main.cpp`（不在「你可以改」表内，也不在「你不许碰」表内）—— 已获你当轮批准，理由见 §步骤2-越界。

---

## 1. 四步改动摘要

### 步骤 1：两个 VM 头文件的 GC 成员改成 `IGC*`

| 位置 | 改前 | 改后 |
|---|---|---|
| `VMOptimized.hpp` 成员 | `HeapGC gc;` | `std::unique_ptr<IGC> gc_;` |
| `VMOptimized.hpp` 构造函数 | `VMOptimized()` | `explicit VMOptimized(std::unique_ptr<IGC> g)`（`nullptr` 抛 `std::invalid_argument`） |
| `VMOptimized.hpp` `getGC()` | `HeapGC&` / `const HeapGC&` | `IGC&` / `const IGC&` |
| `VMOptimized.hpp` include | `"GC.hpp"` | `core/IGC.hpp` + `core/ObjectFactory.hpp` |
| `VM.hpp` 成员 | `HeapGC gc;` | `std::unique_ptr<IGC> gc_;`（同构） |
| `VM.hpp` 构造函数 | `VM()` | `explicit VM(std::unique_ptr<IGC> g)` |
| `VM.hpp` `getGC()` | `HeapGC&` | `IGC&` |
| `Interpreter.hpp:807` | `GarbageCollector* g = ...` | `IGC* g = getGC()` |
| `Interpreter.hpp:867` | `GarbageCollector* getGC()` | `IGC* getGC()` |

**逐处核对结果（不是机械替换）** —— VM 侧实际调用的 GC 方法去重后只有 5 个：

```
addRootRange   setRootTracer   setMaxHeap   setThreshold   adoptObject(新增)
markValue      （仅在 root_tracer 回调内，参数是 IGC&）
```

其中 `addRootRange` / `setRootTracer` / `setMaxHeap` / `setThreshold` **全部已在 `IGC` 里**，
`markValue` 也在。唯一缺的是「把 GC 之外分配的对象交给 GC」这一项 → 见步骤 3。

另有 **20 处 `&gc` → `gc_.get()`**（`VMOptimized.hpp`）与 **7 处**（`VM.hpp`），
全是 `StringObject/ArrayObject/MapObject::create(..., IGC*)` 的最后一个实参。这些**是**接口指针，
逐处看过每一处都在传 GC 指针，没有一处是别的用途。

### 步骤 2：`initVM()` 读 `GcOptions`

`Interpreter.hpp` 新增 `static std::unique_ptr<IGC> createGC()`，按 `gcOptions().strategy` 选
`HeapGC` / `NoneGC`。两处调用点：`initVM()` 与模块执行用的临时 `VM modVM(createGC())`。

**校验没有放松**：`main.cpp` 上游的 `parseGcStrategy()` 仍原样拦下 `--gc=bogus`。
刻意**不在** `createGC()` 里加第二道 strategy 检查 —— 两处校验容易漂移，
且会让「合法但未接线」与「非法」两种错误长得一样。
`createGC()` 用穷尽 `switch` + 不可达 `throw`，将来 `GcStrategy` 加第三个枚举值会在这里被 `-Wswitch` 抓到。

#### 越界说明：`interpreter/main.cpp`

`main.cpp:273-293` 原本有一段显式护栏：只要 `strategy != MarkSweep` 就打印长错误并 `return 1`。
它整段论证是「因为两个 VM 里的 GC 还是按值具体类型成员」——**这正是本轮做完的事**，前提已不成立。
删掉护栏后 `--gc=none` 才可能真跑起来，而判据第 1 条要求的就是这个。已当轮获批。

**删护栏 ≠ 改成静默回退**，两者可验证地区分（见判据 1b）。

### 步骤 3：收敛 4 个 `registerObject` 调用点

目标 `grep -c registerObject VMOptimized.hpp == 0` —— **达成，且注释里也真是 0**。

发现（先查证，不假设）：**这 4 处全是承重的，一个都不能删。**

| 调用点 | 对象从哪来 | 是否已注册 |
|---|---|---|
| `addConstant` | `Compiler.hpp:365` / `BytecodeFile.hpp:253` 的 `StringObject::create(const char*)`（**无 GC 重载**） | 否 |
| `setGlobal` | `Interpreter.hpp:624` 的 `MapObject::create(8)`（**无 GC 重载**） | 否 |
| `OP_CLOSURE` ×2 | `FunctionObject::create` / `ClosureObject::create`（`Object.hpp:476/537`，`ObjectFactory.hpp` **只给 String/Array/Map 做了带 GC 重载**） | 否 |

真正的修法是给这四类补带 GC 的 `create` 重载，但那要动 `core/Object.hpp` + `core/ObjectFactory.hpp` +
`interpreter/compiler/`（`Compiler.hpp:365` 是字符串常量的创建点）——**本轮全在权限外**。这是权限边界，不是设计选择。

本轮做的是**把约定变成结构保证的那一半**：
两个 VM 各有一个 `adoptOnce(Object*)`，是**该文件里唯一**能把对象递给 GC 的入口（`grep == 0` 意味着编译器强制如此），
它在递交前判「已挂链」（`next != nullptr`；注册原语头插 ⇒ 此判据成立），
于是「`create` 已挂过链、再递一次」这类重复**当场退化为无害空操作**。
`setGlobal` 原先就有这个判断、`addConstant` 没有 —— 现在四个点统一了。

`IGC` 新增一个非虚 `adoptObject(Object*)`（转发到 `registerObjectLocked`），
**唯一目的**是让 VM 不必知道注册原语的名字，将来原语降为 `private + friend ObjectRegistrar` 时只改 `IGC.hpp` 一处。

**如实标注未做到的**：判据只看 `next`，看不见链表头，所以「该 GC 注册的**第一个**对象」的重复递交仍查不出来。
彻底堵死要改 `core/HeapGC.hpp` 的注册原语（`ObjectFactory.hpp:75-78` 早就这么说了），
而本轮 `HeapGC.hpp` 的权限只够动一行。**这不是完成，是交接。**

`L2069-2084` 那段「千万不要重复 registerObject」的警告按任务书**删除**，
换成对新机制怎么保证的说明（含上述残留漏洞）。

### 步骤 4：删掉 `HeapGC.hpp:324` 的 `drainMark()`

删掉了。`markValue()` 现在只 `pushMarked`，收敛由 `markAll()`（`:527-547`）末尾那一次 `drainMark()` 负责。

删它的依据是可复算的，不是「看着多余」：全代码库调 `markValue` 的地方**只有两个 VM 的 root_tracer 回调**，
而回调的唯一注册入口是 `setRootTracer`、唯一调用时机在 `collect()` 内部的根遍历 ——
所以那次排空不是「漏了它就不收敛」，而是**收敛点本来就在 `markAll`**。

**这一步新增了一条 A 契约的前置条件**（删掉 `drainMark` 之前不需要担心）：
`markValue` 只能在 `collect()` 的标记阶段内调。因为 `markAll()` 开头有 `mark_stack_.clear()`，
在 `collect()` 之外调会把标记压进一个随后被清空的栈 ⇒ 静默漏标 ⇒ 悬垂。
这条是**结构性**成立的（8 个调用点，全部只能从 `setRootTracer` 到达），不是靠约定。

`HeapGC.hpp` 里那段「为什么保留 B / 不要删」的注释已标注作废（保留原文仅供追溯）。

---

## 2. `git diff --stat`

```
$ git diff --stat
 doc/GC-LIBRARY-REFACTOR-SPEC.md | 184 ++++++++++++++++++++++++++++++----
 interpreter/Interpreter.hpp     |  64 ++++++++++--
 interpreter/core/HeapGC.hpp     |  25 +++-
 interpreter/core/IGC.hpp        |  41 +++++++
 interpreter/main.cpp            |  58 ++++++------
 interpreter/vm/VM.hpp           | 107 ++++++++++++++------
 interpreter/vm/VMOptimized.hpp  | 212 ++++++++++++++++++++++++++++++++++++++-----------
 7 files changed, 542 insertions(+), 149 deletions(-)
```

新增文件（未跟踪，不在上表）：`build/m1e/` 下 8 个验证脚本 + 3 个 A4 探针 `.eko` + 1 个 B1 复现 `.eko`。
**没有新增 `test/*.eko`，没有新增 `.expected`。** `test/` 下 74 个 `.expected` 一个都没动
（§判据 3 有 mtime 证据）。

---

## 3. 两个策略各一次的完整测试输出

### 策略 A：`mark-sweep`（默认）

```
$ powershell -File test\swap_ekoc.ps1
swapped on attempt 0  hash=5FD063915975

$ python test\run_all_expected.py
==== 74 cases: 74 passed / 0 failed (vm) ====
```

### 策略 B：`--gc=none`

`run_all_expected.py:95` 是 `args = [EKO]`，没有 `--gc` 注入口，而该文件多条线共用、本轮不许改。
所以用一个只做「前置 `--gc=none` + `%*` 原样转发 + 不吞退出码」的 `.cmd` 包装器（`build/m1e/ekoc_none.cmd`）：

```
$ set EKO_BIN=...\build\m1e\ekoc_none.cmd
$ python test\run_all_expected.py
==== 74 cases: 74 passed / 0 failed (vm) ====
```

> 包装器第一次写成含中文注释的 `.cmd`，实测 `rc=9009`（GBK 控制台代码页下 cmd.exe 解析失败），
> 改成纯 ASCII 后正常。留此记录是因为它一度被误读成「`--gc=none` 跑不起来」。

---

## 4. 七条判据逐条实测

### [1] `ekoc --gc=none test_xxx.eko` 真正跑起来

```
$ .\interpreter\ekoc.exe --no-cache --gc=none test\test_slice.eko
nil
nil
nil
16
rc=0

$ .\interpreter\ekoc.exe --no-cache --gc=none test\gc_churn.eko
[1, 2, 3, 4, 5, 6, 7, 8, 9, 10]
xxxxx...（256 个 x）
CHURN_OK
rc=0
```

#### [1b] 证明这不是静默回退

`--gc-stats` 在两个策略下的输出**结构性不同**：

```
--- --gc=mark-sweep ---        --- --gc=none ---
=== GC Stats ===               === GC Stats ===
  bytes_allocated: 573593        bytes_allocated: 16262120
  bytes_freed: 15688527         bytes_freed: 0
  objects_alive: 151            objects_alive: 24006
  collections: 15               collections: 0
```

`collections: 0` + `bytes_freed: 0` + `objects_alive` 差 160 倍 —— 跑的就是 `NoneGC`（从不 sweep）。
若被静默回退成 mark-sweep，这三行必然与左列相同。

**顺带修掉一个 bug**：`printGCStats()` 原先只 `dynamic_cast<VM*>`，而默认跑的是 `VMOptimized`，
所以 `--gc-stats` 一直打印「不可用（VM 未暴露 GC）」——**它一直暴露着**，只是没去问那个对象。
现在走 `getGC()`（两个 VM 都试），统计字段用 `IGC::stats()`。上面那组数字就是修好之后测的。

### [2] `--gc=mark-sweep` 与 `be191d0` 基线逐字节相同

**为什么不用「74 passed」当证据**：那是拿输出去比黄金文件，而黄金文件本身是可改的东西（本任务明令禁止改 `.expected` 凑绿）。
真正的证据是**新旧两个二进制跑同一批用例，stdout 逐字节相同**。

```
$ python build/gcmark/snapshot.py build/m1e/base.bin            # be191d0 二进制
用例数 93  ->  build\m1e\base.bin  (41831 字节)

$ python build/gcmark/snapshot.py build/m1e/new_mark_sweep.bin   # 本轮二进制
用例数 93  ->  build\m1e\new_mark_sweep.bin  (41831 字节)

$ python build/m1e/cmp_snap.py build/m1e/base.bin build/m1e/new_mark_sweep.bin
逐字节相同       92
仅行序抖动        1
    test_goroutine.eko
内容不同         0
======================================================================
总计 93 例 | 相同 92 | 抖动 1 | **不同 0**
rc=0
```

整体 SHA256 不同（`1D61F2…` vs `DF912A…`）**但那正是抖动那 1 例造成的** —— 所以看逐例结果，不看整包哈希。

`test_goroutine.eko` 的抖动已单独查证：同一二进制、同一用例、`--no-cache` 连跑 8 次得到 **4 种不同指纹**，
而排序后行集合只有 **1 种**（6 行）。是真并发，不是回归。

### [3] 74 passed / 0 failed（两个策略各一次）

见 §3。另有 `test/arena_selftest.cpp`（不依赖 VM，240 项）：`通过 240 项，失败 0`。

**`.expected` 未被修改的证据**：全部 74 个 `.expected` 的 `LastWriteTimeUtc.Ticks` 快照存在
`build/m1e/exp_after.csv`；本轮基线建立于 22:38 之后，**没有任何一个 `.expected` 的 mtime 晚于 22:50**。
`git status --porcelain` 也只列 7 个我改的源文件，`test/` 下无任何条目。

### [4] `grep -c "registerObject" VMOptimized.hpp == 0`

```
registerObject  VMOptimized.hpp = 0
registerObject  VM.hpp           = 0
```

**含注释**。这条指标对注释同样生效，所以连注释里那句判据本身都不能把符号名抄进去
—— 删掉的旧警告注释里就有 4 处，本轮为凑 0 改掉了措辞（意思未变）。

### [5] `grep -c "GarbageCollector" VMOptimized.hpp VM.hpp == 0`

```
GarbageCollector VMOptimized.hpp = 0
GarbageCollector VM.hpp           = 0
GarbageCollector Interpreter.hpp  = 0
```

同样含注释。`vm/GC.hpp` **没有删**：它的 `using GarbageCollector = HeapGC;` 别名仍被
`test/gc_stress.cpp` 使用，等那个调用点迁完才能删整个 shim（已写进两个 VM 头文件的注释里）。

附带达成：`IGC.hpp` 里 `adoptObject` 的**重复注册判据故意不放接口里** ——
判据要看 `obj->next`，那就得看到对象布局，而 `IGC.hpp:17-19` 的硬约束是「本接口不得看到对象模型」。

### [6] `--gc=bogus` 仍给清晰错误

```
$ .\interpreter\ekoc.exe --no-cache --gc=bogus test\test_slice.eko
错误: --gc=未知 GC 策略 'bogus'。可用值: mark-sweep（默认）| none
rc=1
```

### [7] A4 结清

`$ python build/m1e/a4_oom.py`（峰值用 `GetProcessMemoryInfo/PeakWorkingSetSize`）：

| 组 | 策略 | `--max-heap` | rc | 峰值工作集 | 受控 OOM | 崩溃 |
|---|---|---|---|---|---|---|
| G1 | mark-sweep | 无 | 0 | 38.1 MB | 否 | **否** |
| G2 | mark-sweep | 4M | 1 | — | **是** | **否** |
| G3 | **none** | 无 | 0 | **44.6 MB** | 否 | **否** |
| G4 | **none** | 4M | 1 | — | **是** | **否** |

G2/G4 的 stderr：
```
错误 [0:0]: RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit reached after GC
```

**A4 的答案是：不 OOM。** 规格书挂起最久的假设是「arena 不回收 ⇒ gc_oom.eko 必然吃内存」。
实测：10 万层嵌套在 `--gc=none` 下**跑完了**，打印 `SHOULD_NOT_REACH`，峰值 44.6 MB。
`ArenaAllocator` 默认 `max_heap_ = 0`（无上限），所以没有触发 OOM 的条件。
**要 OOM 必须显式给 `--max-heap`**，给了之后走的是受控 `OutOfMemoryError`，**四组全部 0 次段错误**。

补充的线性度测量（`a4_scale.py`，两个 `.eko` 只有 `n` 不同）：

```
  mark-sweep  200k  n=200000  峰值= 84.8 MB  rc=0
  mark-sweep  800k  n=800000  峰值=323.3 MB  rc=0
  none        200k  n=200000  峰值= 84.4 MB  rc=0
  none        800k  n=800000  峰值=322.4 MB  rc=0

  层数 4 倍 → mark-sweep 3.81 倍 / none 3.82 倍
```

**「不回收」这个假设成立**（近似线性），但**「所以会 OOM」这个推论不成立**：
这条链上每个数组都被下一个引用，**全程可达**，所以 mark-sweep 也回收不掉任何一环，它同样线性。
两个策略的差别是**常数**（arena 免了 GC 记账与扫描），不是阶数。

> 这一版脚本的头两行记着一个坑：初版用 `tasklist` 采样峰值，**同一配置连测 3 次得到
> 46.1 / 72.3 / 84.7 MB**（抖动 3 倍），因为 `tasklist` 每次约 200ms 而用例只要几百毫秒，
> 采样点根本落不到峰值附近。**基于它的任何比值都是噪声**，已改用 ctypes 直调 Win32。

---

## 5. 步骤 1 的三个设计决定及理由

### 决定一：怎么持有这个指针 —— `std::unique_ptr<IGC>`，**VM 自己拥有**

考虑过的三条路：

| 方案 | 否决理由 |
|---|---|
| 裸 `IGC*` | GC 的生死变成调用方的责任。而 `initVM()` 被 `Interpreter.hpp` 的 **5 处**调用，每次都 `delete vm` 再 `new`，少配一次就是一个悬垂指针。 |
| 引用成员 `IGC&` | 根本没法表达「可能没有 GC」，而且引用成员会让类不可默认构造 —— 对一个要被 `new` 出来、类型已知的 VM 是白白放弃灵活性。 |
| `std::unique_ptr<IGC>`（选中） | 所有权是**类型系统**里写着的，不是注释里写着。 |

`GC` 的具体实现由调用方构造后移交给 VM，两个 VM 头文件**不含任何选实现的分支** ——
「mark-sweep 还是 none」只有一个决定点（`Interpreter.hpp::createGC()`）。
在两个 VM 头文件里各写一遍 `switch` 就又制造一次技术债 #2 那种「两文件分叉」。

**实测收益**：`VMOptimized.hpp` 现在 `#include "../core/IGC.hpp"`，**不再 include `HeapGC.hpp` / `NoneGC.hpp`**。
换 GC 实现不需要动这个文件 —— 这是本轮改动最实际的价值。

### 决定二：析构顺序 —— GC 是 VM 的成员，顺序由 C++ 规则保证

刻意**不**选「`Interpreter` 拥有 GC、VM 持非拥有裸指针」：那条路要靠人记住
`delete vm` 必须在 `reset(gc)` **之前**，而 `initVM()` 里有 5 处重建。两处顺序写反就是 use-after-free。

**实测**（`dtor_probe.py`：在**隔离副本**里给 `IGC` 加会喊的虚析构、给 `~VMOptimized` 的函数体加标记，共享树未动）：

```
[PROBE] A: VM 构造完成
[M1E] ~VMOptimized 函数体开始（此后成员 gc_ 才析构）
[M1E] ~IGC  00000199e1ee6050
[PROBE] B: VM 作用域已结束
[PROBE] C: 捕获 invalid_argument: VMOptimized: GC 实例为 nullptr
[PROBE] D: 结束。上面 ~IGC 应恰好 1 次
探针 rc = 0
```

顺序正确：**VM 析构体先跑完，GC 作为成员随后才析构**，且只析构 1 次。
三种运行方式（单次 `.eko` / `--gc-stats` / `--gc=none`）的 `~IGC` 次数均为 1，无泄漏、无重复释放。

`IGC` 有虚析构（继承自 `IAllocator.hpp:88` 的 `virtual ~IAllocator() = default;`），
所以 `unique_ptr<IGC>` 删 `HeapGC`/`NoneGC` 是对的，**不是 UB** —— 这一条是查过继承链才敢用的。

### 决定三：构造失败怎么办

构造函数**不给默认参数**，传 `nullptr` 直接抛 `std::invalid_argument`（上面 `[PROBE] C` 实测到了）。
留一个 `VMOptimized()` 等于留一条「忘了传 GC」的路，而那条路的失败现场要到第一次 `collect()` 才出现，离犯错的代码几百行远。

三条失败路径各自的行为：

1. **`new VM(std::move(g))` 抛异常** → 已构造的成员按逆序析构，GC 被释放。
   顺带一提，如果把顺序反过来写成「先 `new GC` 存进 Interpreter 的成员，再 `new VM`」，
   VM 构造失败时那个 GC 就泄漏了 —— 本设计从根上没有这个窗口。
2. **`createGC()` 抛异常**（将来 `GcStrategy` 加了新值而 switch 没跟上）→ 局部 `unique_ptr` 随栈帧析构。
3. **传 `nullptr`** → 构造函数抛，**成员 `gc_` 不会被析构**（成员的析构函数只在成员构造成功后才注册）。
   这**不是泄漏**：那种情况下根本没有 GC 被创建过，`unique_ptr` 里本来就是空的。

### 决定四（任务书没问，但要说）：缺的方法补不补

补了一个：`IGC::adoptObject(Object*)`（非虚，转发到 `registerObjectLocked`）。
理由见步骤 3 —— VM 侧确实缺「把 GC 之外分配的对象交给 GC」这一能力，
而重复注册的判据**不能**放进接口（要看到对象布局，`IGC.hpp:17-19` 明令禁止）。
**没有**在 VM 侧写任何转型绕过。

---

## 6. 如何排除 B1（int64 截断）对测试结果的影响

`doc/verify-value-markbit-preconditions.md` 实测发现：`BytecodeFile.hpp:162` 写 u32 / `:238` 读 u32，
把 int64 常量截断成 32 位；字节码缓存默认开启，同一 `.eko` 连跑两次结果不同。

**先确认 B1 真实存在**（`build/m1e/b1probe.eko`，常量 `5000000000` / `-5000000000` / `1234567890123`）：

```
开缓存（不传 --no-cache），同一二进制连跑 4 次：
  第 1 次: 5000000000 | -5000000000 | 1234567890123
  第 2 次:   705032704 |  -705032704 |  1912276171
  第 3 次:   705032704 |  -705032704 |  1912276171
  第 4 次:   705032704 |  -705032704 |  1912276171
```

**B1 确实存在，且是上一轮那份报告说的那样。** 但接着测：

```
带 --no-cache，同一命令连跑 4 次：
  4 次全部 = 5000000000 | -5000000000 | 1234567890123
```

**本轮所有测量都带 `--no-cache`**（快照脚本、`run_all_expected.py` 两次、A4 探针、B1 探针），
所以 B1 那条「缓存导致同例两次不同」的通路**根本没被使用**。

`$ python build/m1e/exclude_b1.py`（扫全部 93 例，各连跑 4 次，`--no-cache`）：

```
扫描 93 个用例，各连跑 4 次（--no-cache）。
    test_coroutine_args.eko            仅行序不同（并发）
    test_goroutine.eko                 仅行序不同（并发）
带 --no-cache 下内容不同的用例: 无
```

全量扫描下**没有一个用例的内容会变**，只有两个真并发用例行序不同。
所以 B1 不影响本轮任何结论。**本轮不修 B1**（不在范围），只排除。

> 顺带定位了 B1 在现有用例里的实际影响面：`test_type_conv.eko` 与 `test_valrep.eko`
> 含 `9007199254740993`（> 2^53），开缓存时第 1 次与第 2 次输出长度不同（138→123 / 1143→1083 字符）。
> 交接给 B1 的 owner 时这是现成的复现材料。

---

## 7. 其它实测结果

### `diff_backends.py`（VM vs native）

```
总计: 93 例 | 一致: 87 | 分歧: 0 | 均拒绝(负面用例): 4 | 不可判定: 2
不可判定 (2) 例 = 一侧成功、另一侧 rc != 0：
    test_chan_type.eko
    test_channels.eko
原始 stdout 逐字节相同的用例: 86 例
归一化后才相等的用例: 1 例（test_goroutine.eko，并发行序）
ekoc.exe 指纹全程未变（5fd063915975）
```

**0 分歧。** `rc=1` 完全来自那 2 个不可判定例 —— 它们是**既有的 native 侧缺口**
（channel 表达式，见 `doc/handoff-backend-diff.md` L189-190），不是本轮引入。
本轮新增的 `test_gcmark.eko` 在报告里是「一致」。

### `check-encoding.ps1`

```
OK  no fatal encoding issues under C:\poject\litematica-preview\ekolang   (advisory: 174)
Advisory (non-blocking), grouped by kind:
    174  line endings
rc=0
```

174 条全是行尾提示，且**全部是既有的**（`test/` 下 74 个 `.expected` 本就混着 37 LF / 37 CRLF），
本轮没碰任何 `.expected`。所有源文件改动均用 Edit 工具完成，**未使用** `Set-Content` / `Out-File` / `>`。

---

## 8. 卡住 / 做不到的地方

### 8.1 步骤 3 的「彻底密封」做不到 —— 卡在权限边界

`grep registerObject VMOptimized.hpp == 0` 达成了，「重复注册不可能发生」**没有**完全达成。
残余漏洞：判据只看 `next`，看不见链表头，所以「该 GC 注册的**第一个**对象」的重复递交查不出来。

要堵死必须改 `core/HeapGC.hpp` 的注册原语（让它自己看见链表头），
`core/ObjectFactory.hpp:75-78` 早就给了这个结论和 4 行补丁的位置。本轮 `HeapGC.hpp` 权限只够动一行。
**这是交接项，不是遗漏。**

更彻底的修法（让 `create` 重载自己带 GC、VM 侧根本不递交）需要动
`core/Object.hpp`、`core/ObjectFactory.hpp`、`interpreter/compiler/Compiler.hpp:365`、
`interpreter/bytecode/BytecodeFile.hpp:253`、`Interpreter.hpp:624` ——
除 `Interpreter.hpp` 外全在权限外。

### 8.2 `test/gc_stress.cpp` 编译不过 —— 既有断裂，不在本轮范围

```
gc_stress.cpp:29:30: error: 'using GarbageCollector = class HeapGC' has no member named 'allocate'
```

**不是本轮造成的**：该文件 mtime 09-29，`be191d0` 已跟踪；
它用了 `gc.allocate<T>()`，而 `allocate<T>` 模板成员在 `be191d0` 的任何 core 头里**都不存在**
（M1 那轮已重命名为 `alloc` / `allocateRaw`）。也就是说它在基线上就是编译不过的。
它也不在 74 例 suite 里（`run_all_expected.py:150` 只收 `.eko`）。
**未修**（`test/` 下只允许新增用例，不许改共用脚本；修它要决定 `allocate<T>` 这个 API 还留不留）。

### 8.3 ASan / valgrind 仍然不可得

与上一轮同一结论：MinGW-w64 GCC 16.2.0 不带 libasan（`ld.exe: cannot find -lasan`），
`valgrind` / `clang++` / `cl` 全部不在 PATH。**未覆盖，如实报告，未以任何方式假装测过。**
替代手段是 `--max-heap` 紧堆跑（`gc_oom.eko`、`gc_churn.eko`）与 93 例全量快照对拍。

---

## 9. 交接清单

| 事项 | 归谁 | 具体位置 |
|---|---|---|
| 把 `registerObjectLocked` 降为 `private + friend ObjectRegistrar` | `IGC.hpp` / `HeapGC.hpp` owner | 判据要能看到链表头才能封死重复注册 |
| 给 `FunctionObject` / `ClosureObject` 补带 GC 的 `create` 重载 | `Object.hpp` / `ObjectFactory.hpp` owner | `Object.hpp:476,519,537`；`ObjectFactory.hpp` 现只覆盖 String/Array/Map |
| 字符串常量改走带 GC 的创建路径 | `compiler/` owner | `Compiler.hpp:365`、`BytecodeFile.hpp:253` 都用无 GC 重载 |
| B1（int64 截断） | B1 owner | `BytecodeFile.hpp:162,238`；复现材料见 §6 |
| `test/gc_stress.cpp` 的 `allocate<T>` | GC owner 决定 API 去留 | 本轮未修，见 §8.2 |
| 删 `vm/GC.hpp` 兼容 shim | 最后一个使用方迁完后 | `test/gc_stress.cpp:25,55,85,117` 仍用 `using GarbageCollector = HeapGC;` |

---

## 10. 复现命令

```powershell
cd C:\poject\litematica-preview\ekolang

# 构建
g++ -std=c++17 -O2 -Iinterpreter -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 `
    -DEKO_VERSION_PATCH=0 -o interpreter\ekoc_new.exe `
    interpreter\main.cpp interpreter\console\console.cpp -lws2_32
powershell -NoProfile -File test\swap_ekoc.ps1

# 判据 1 / 1b
.\interpreter\ekoc.exe --no-cache --gc=none test\test_slice.eko
.\interpreter\ekoc.exe --no-cache --gc=mark-sweep --gc-stats test\gc_churn.eko
.\interpreter\ekoc.exe --no-cache --gc=none       --gc-stats test\gc_churn.eko

# 判据 2（基线二进制是本轮开始前从 be191d0 建的 interpreter\ekoc_base.exe）
python build\gcmark\snapshot.py build\m1e\base.bin interpreter\ekoc_base.exe
python build\gcmark\snapshot.py build\m1e\new_mark_sweep.bin
python build\m1e\cmp_snap.py build\m1e\base.bin build\m1e\new_mark_sweep.bin

# 判据 3（两个策略）
python test\run_all_expected.py
$env:EKO_BIN = "$PWD\build\m1e\ekoc_none.cmd"; python test\run_all_expected.py; $env:EKO_BIN=""

# 判据 4/5/6
Select-String -Path interpreter\vm\VMOptimized.hpp,interpreter\vm\VM.hpp -Pattern registerObject,GarbageCollector -Encoding utf8 | Measure-Object
.\interpreter\ekoc.exe --no-cache --gc=bogus test\test_slice.eko

# 判据 7（A4）
python build\m1e\a4_oom.py
python build\m1e\a4_scale.py

# B1 排除
python build\m1e\exclude_b1.py

# 步骤 1 设计决定（隔离副本，不动共享树）
python build\m1e\dtor_probe.py

# §7
python test\diff_backends.py
powershell -File C:\poject\litematica-preview\tools\check-encoding.ps1 -Root C:\poject\litematica-preview\ekolang
```

**未执行任何 git 写操作**（无 `commit` / `add` / `reset` / `stash`），工作区改动待你统一提交。
