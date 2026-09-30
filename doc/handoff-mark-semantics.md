# 交接报告：§5.3 标记语义泄漏（耦合 1）

**负责范围**：`interpreter/vm/VMOptimized.hpp`、`interpreter/vm/VM.hpp`（§9 规定这两个文件单线同改）
**规格书**：`ekolang/doc/GC-LIBRARY-REFACTOR-SPEC.md` §2.2 耦合 1、§5.3
**基线分支**：`ai/20260930-204257-struct-chan-audit` = `186795f`
**未执行任何 git 写操作**（未 add / commit / reset / stash）

---

## 0. 一句话结论

规格书推荐解法 A，**我独立判断后同意 A**，但我给出的理由和规格书不同 ——
而且我在动手时发现，**GC 侧已经由别人实现了 A 的契约，VM 侧才是剩下的活**。
本任务实际交付的是 VM 侧的解耦 + 一个能证伪的漏标记测试。

**最重要的一条现状**（不要误以为已经改完）：

> `core/IGC.hpp` 的契约文档写的是**解法 A**，但 `core/HeapGC.hpp:324` 的
> `markValue()` 里 `drainMark();` **还在**，注释自己标着「按 解法 B 保留到语义说明里，**需要删**」。
> 即 **文档是 A、实现还是 B**。`HeapGC.hpp` 归 GC 那条线所有，本任务没碰它。
> 好消息：B 是比契约**更强**的行为（多排空一次，不会漏标），所以不违反契约、不影响正确性。
> 我已实测「删掉它切到 A」不改变任何行为（见 §3.2），**该删，但得由它的 owner 删**。

---

## 1. 我对 A / B 的独立判断

### 1.1 我同意 A，但先纠正规格书里一处不准确的说法

规格书 §5.3 写「VM 的 root tracer 会漏标记」。**实测不成立**：
`markAll()` 在调完 `root_tracer` 之后**本来就有**一句 `drainMark()`
（现在的 `HeapGC.hpp:546`，搬迁前是 `GC.hpp:259`）。也就是说
**一个只入队、不排空的 tracer，仍然会被 markAll 末尾兜住**。

所以耦合 1 的性质不是「VM 现在就是错的」，而是
**「VM 依赖的契约被写成了一条实现细节」**。这个区别很重要：
它决定了这活是「修 bug」还是「拆契约」，也决定了验证方式该是什么
（不是「原来崩不崩」，而是「新旧输出是否逐字节相同」）。

### 1.2 我支持 A 的理由（按分量排序）

1. **A 是唯一容得下分代 GC 的契约。** B 要求「每次 markValue 立刻把整张传递闭包走完」。
   分代 GC 里 young 对象入队后**不**立刻收敛是标准做法；要满足 B，
   每标一个根就得把 young 侧的传递闭包全展开一遍 —— 增量/分代直接失去意义。
   规格书「分代 GC 做不到这一点」这句是对的。
2. **A 的方向是安全的单向门。** 按 B 写的 tracer 在 A 下**照样正确**
   （只是多排空一次），所以从 B 迁到 A 不会破坏调用方；反过来不成立。
3. **A 把「唯一收敛点」收敛到一处**（markAll 末尾），可审计。B 有 N+1 个收敛点，
   N 还随 tracer 里的循环次数变。

### 1.3 我**没有**采信的一条看似有力的性能论证

很容易顺口说「B 让根遍历变成 O(roots × heap)，是二次的」。**我核过，是错的**，
不能写进报告：
`pushMarked()` 开头就是 `if (!obj || obj->marked) return;`，已标记对象直接返回，
每个对象每个 GC 周期最多进 `mark_stack` 一次。所以 B 的排空总开销是 **O(heap)**，不是二次的。
（`GC.hpp` 原注释「排空的成本不重复：第二次起 drain 是个空循环」说的就是这件事。）

**A 相对 B 的真实代价**是内存而非时间：`mark_stack` 要同时装下整张可达集，
而不是一个根的闭包。这个代价和堆本身同阶，可以接受。

### 1.4 A 引入了一条 B 没有的新不变式（必须写下来）

B 下 `markValue` 是自洽的（在任何地方调用都安全）。**A 下不是**：
`markAll()` 第一行是 `mark_stack_.clear()`（`HeapGC.hpp:528`），
所以**在 `collect()` 之外调 `markValue`，残留标记会被下一次 `markAll` 静默丢弃**。

处理方式不是靠「大家记得」，而是**靠结构**：
实测 `interpreter/vm/` 下 `markValue` 的调用点**总共 8 处**，
全部可达路径都在 `setRootTracer` 回调内（VM.hpp 4 处在回调内；
VMOptimized.hpp 2 处在回调内 + 2 处在 `markTaskValues` 内，
而 `markTaskValues` 只被那个回调调用，没有第二个入口）。
这条已写进两个文件的注释里。

---

## 2. 实际改了什么

只动了两个文件，都是我的独占范围。

### 2.1 `VMOptimized.hpp`

| 位置 | 改动 |
|---|---|
| L98 | `GarbageCollector gc;` → `HeapGC gc;`（成员必须可构造，接口无法实例化） |
| L499 | tracer 参数 `GarbageCollector&` → **`IGC&`** |
| L503/L507 | 调用点把 `g` 传下去 |
| L535 | `markTaskValues(EkoTask&, GarbageCollector&)` → `(EkoTask&, **IGC&**)` |
| L2891-2892 | `getGC()` 返回 `HeapGC&` |
| 注释 | 显式声明不依赖「markValue 立即排空」；并如实记下「文档 A / 实现 B」的现状 |

删掉了原来的 `(void)g;` —— 那行是在**掩盖「回调参数被忽略、实际用的是成员 `gc`」**
这个事实。我把回调体全部改成用参数 `g`，因为「GC 把自己传进来」正是这个回调的契约；
写成员 `gc` 等于绕过这个参数，将来换实现就漏了。

### 2.2 `VM.hpp`

同样四处：成员类型、tracer 参数 `IGC&`、`getGC()` 返回 `HeapGC&`、注释。
另外把原先混用的 `g.markValue` / `gc.markValue` **统一成 `g.`**
（`call_stack`、`constants` 两处原来写的是成员 `gc`）。

### 2.3 关于 `getGC()` 为什么返回 `HeapGC&` 而不是 `IGC&`

**这不是偷懒，是被外部约束逼的**，记在这里免得以后有人「顺手优化」掉：

`Interpreter.hpp:807` 有一句
```cpp
GarbageCollector* g = &vmPtr->getGC();      // GarbageCollector = HeapGC
```
若 `getGC()` 改返回 `IGC&`，`&getGC()` 就是 `IGC*`，赋给 `HeapGC*` 需要向下转型，
**`Interpreter.hpp` 会编译不过** —— 而那个文件不归本任务所有。
所以这里保持 `HeapGC&`。

**留给 `Interpreter.hpp` owner 的一步**：把它改成 `IGC* g = ...` 之后，
`getGC()` 就可以收窄成 `IGC&`，`vm/GC.hpp` 里那个
`using GarbageCollector = HeapGC;` 兼容别名也就能删了。
`GC.hpp` 的 shim 注释里写的目标状态是
`grep -c GarbageCollector interpreter/vm/VM.hpp interpreter/vm/VMOptimized.hpp == 0` ——
**这一条本任务已经达成**（剩余命中全在注释里，见 §6.1）。

---

## 3. 验证

### 3.1 黄金套件：74 passed / 0 failed

```
==== 74 cases: 74 passed / 0 failed (vm) ====
```

73 个既有用例**一个没动**，新增 1 个（`test_gcmark`，见 §4）→ 74。

**我动过的 `.expected` 数量：0。** 用 `mkexpected.py test_gcmark` 之前先存了
全部 73 个 `.expected` 的 `LastWriteTimeUtc.Ticks`，事后 `Compare-Object` 核对，
差异**只有一条 `=> test_gcmark.expected`**（纯新增），无任何既有文件被改。
唯一一次改内容是把**我自己新建的** `test_gcmark.expected` 行尾从 CRLF 换成 LF
（`run_all_expected.py:53` 两种都过，纯一致性；理由见 §6.3）。

### 3.2 旧版 vs 新版：逐字节比对（这是「行为完全不变」的真正证据）

**为什么不用「74 passed」当证据**：黄金文件本身是可能被改的东西
（任务明令禁止改 `.expected` 凑绿，恰恰说明它可变）。
拿输出比黄金只证明「和上次一样」；拿**旧二进制**的输出比**新二进制**的输出，
才证明「这次改造没改任何行为」，且不依赖任何人工产物。

隔离副本（`build/gcmark/iso`，共享树一个字节不动）里造两个变体，
**两者都带着我的 VM 改动**，只差 GC 侧那一行：

- 变体 A = 现状：`HeapGC::markValue` 立即 `drainMark()`（解法 B 实现）
- 变体 B = 只删 `HeapGC.hpp:324`（解法 A 实现），其余完全相同

```
用例 93 个 | 逐字节相同 92 | 内容一致(顺序抖动) 1 | **不同** 0
  · test_goroutine.eko  一致(内容) —— 用例自身非确定（行序抖动），忽略行序后内容相同
总计: 93 例 | 逐字节相同 92 | 内容一致 1 | 不同 0
```

比的是 `stdout + stderr + 退出码`，**每例每变体各跑 3 次**。

**先量「确定性」再谈「一致」**：脚本先看同一个变体连跑 3 次是否一致，
再决定是比字节还是比「忽略行序后的内容」。顺序反过来的话，
`test_goroutine.eko` 首轮就被误报成「行为变了」——实际是协程完成顺序抖动。
本轮确实先踩了这个坑（首轮报 1 例分歧），才改成先测确定性。

**结论**：`HeapGC.hpp:324` 那行删掉，**93 个用例零影响**。GC owner 可以放心删。

### 3.3 ASan / valgrind：**没装，如实标注**

```
g++ -fsanitize=address  ->  ld.exe: cannot find -lasan: No such file or directory
valgrind / clang++ / cl / clang / gflags(pageheap)  ->  全部未安装
```
MinGW-w64 GCC 16.2.0 不提供 libasan。**「ASan 干净」这条硬指标在本机无法取得**，
我不假装跑过。替代证据：

```
python build/gcmark/stress_gc.py
总运行次数            : 120        （9 用例 × 3 个堆尺寸 × 5 次重复）
正常完成且与黄金一致  : 115
堆太小报 OOM（预期内）: 5          （仅 astar@16K）
[FAIL 计数]           : 0
```

**这个替代能抓什么、不能抓什么**（不夸大）：
- **能抓**：漏标记 → 对象被 sweep 回收 → 读回 `nil` 或被复用的**垃圾值**。
  `--max-heap 16384` 把堆压到极小，GC 持续回收。已实测「分配 3000 个数组的用例
  在 16KB 堆下能跑完」——不开 GC 早超限了，所以**确实证明 GC 在大量运行**。
- **抓不到**：读回的值「恰好还是对的」那种静默 UAF（读到了没被复用的旧内存）。
  这类**必须**靠 ASan。本机没有 → 明确标注为**未覆盖**。

---

## 4. 漏标记测试：`test/test_gcmark.eko`（新增）

不是「编译过了所以对」。这个改动从编译结果上完全看不出对错，
所以必须构造**能暴露漏标记**的用例。

### 4.1 测什么

做错时的表现不是报错，而是**间接可达的对象被漏标记 → sweep 回收 → UAF**。
最容易被漏的是「根→子→孙」间接路径：标记队列若在排空前被清空，孙对象就不可达，
而它**看起来仍然活着**（没人改它的引用，只是没人扫到它）——不崩不报错，只是值悄悄变了。

五段分别覆盖**五条不同的标记代码路径**：

| 段 | 路径 | 对应 `expandMarked` 的分支 |
|---|---|---|
| A | 数组→数组→数组（**三层**间接） | `ARRAY` |
| B | map→value→数组 | `MAP`（buckets/entry 链表，与数组完全不同） |
| C | 嵌套函数捕获对象 | `CLOSURE`（读 `upvalues[i]->value`） |
| D | 数组字面量（常量表） | 常量表根遍历 |
| E | 回收后立刻大批分配再读 | 把「内存被复用」的窗口顶开 |

每段在读深层对象**之前**先塞一次大量分配，强制 GC 真跑一次，然后立刻读回。

### 4.2 写这个测试时踩的两个坑（都写进文件注释了）

1. **churn 一开始写成 `churn = churn + 1`** —— 零分配。GC 只在越过字节阈值时触发，
   纯整数自增永远不分配，于是**整个测试跑完 GC 一次都没触发**。
   一个「什么都没测」的绿灯。改成反复造短命数组并立刻丢弃（约 3.5MB > 1MB 默认阈值）。
2. **写完发现 GC 到底跑没跑，没法自证**：`--gc-stats` 在这个 VM 上是
   「不可用（VM 未暴露 GC）」。于是改用 `--max-heap 16K` 逼 GC 频繁回收 ——
   **能跑完本身就是 GC 在工作的证据**（不开 GC 那些分配早超限了）。

### 4.3 变体 C：证明这个测试有牙齿

一个只测「改造后正确」的测试可能压根没触发 GC、断言也可能太松。
缺的是**反向验证**：故意把标记弄坏，看它会不会失败。

```
删两处，缺一不可：
  1. HeapGC.hpp L324 = markValue() 里的立即排空（= 变体 B 的改动）
  2. HeapGC.hpp L546 = markAll() 末尾的收敛点（这才是真正的漏标记）
```

结果（`[PASS]` = 被抓到了）：

```
A1 nil   A2 nil   A3 nil      ← 漏标 → 被回收 → 读回 nil
B1 36586  B2 36588            ← 漏标 → 内存被复用 → 读回**别的对象的值**
D1 38806  D2 38807            ← 同上
12 条断言不符
```

三种表现全中：`nil`、垃圾值、以及（早前一次）`0xC0000005` 访问冲突。

**这里自己也踩了一次「测试以错误的原因通过」**：第一次跑变体 C 全绿，
看着像「测试没牙齿」，其实是**变体 C 造错了** ——
`make_variants.py` 那时会把副本还原成原始状态，所以变体 C 是在
「`markValue` 仍会排空」的基础上只删收敛点，行为根本没变。
**必须两处都删才测得到东西**。脚本现在会打印这两行并做前置断言。

`C1 555555` 在变体 C 下**仍然正确**：因为语言没有「把闭包当值传递」的写法
（`return func() {...}` 会报「期望表达式」），`captured` 同时挂在 `loc_stack` 上，
所以纯 upvalue 路径**无法被单独隔离**。这点如实记下，不假装覆盖了。

---

## 5. 硬指标逐条对照

| 指标 | 结果 |
|---|---|
| `VMOptimized.hpp` / `VM.hpp` 里不再有依赖「markValue 立即排空」的逻辑 | ✅ 8 处调用点全部只调 `markValue`，无一调 `drainMark`/`collect`、无一读 `marked`（实测 grep 为 0） |
| 旧版 vs 新版逐字节相同 | ✅ 93 例：92 逐字节相同 + 1 并发顺序抖动（内容相同）、**0 分歧** |
| `--gc` 默认路径无 use-after-free | ⚠️ **ASan/valgrind 本机未安装，无法取得**。替代：120 次极紧堆 + 重复运行，0 次出现 nil/垃圾值/崩溃。静默 UAF **未覆盖** |
| 73 passed / 0 failed | ✅ **74 passed / 0 failed**（73 既有 + 1 新增），`.expected` 改动数 = 0 |
| `diff_backends.py` VM vs native 逐例一致 | ✅ 93 例：**一致 87 / 分歧 0** / 均拒绝 4 / 不可判定 2 |

**关于 `diff_backends.py` 退出码 = 1**：它的 `return 1 if (n_diff or n_unk)`。
`n_diff = 0`（无分歧），退出码完全来自那 2 个「不可判定」，**不是本任务引入的**：
`test_channels.eko` / `test_chan_type.eko`（native 不支持 channel 表达式），
早在 `doc/handoff-backend-diff.md` L189-190 就已记录。
`test_struct_decl` 那条已被别的线修好，现在不在不可判定列表里。
（`test_gcmark.eko` 本身在两个后端**逐字节相同**，15 行全对。）

---

## 6. 需要交出去 / 需要别人接手的事

### 6.1 可以删的兼容别名（还差一步）

`vm/GC.hpp` 是 shim，靠 `using GarbageCollector = HeapGC;` 兼容。
目标状态 `grep -c GarbageCollector VM.hpp VMOptimized.hpp == 0` **已达成**
（剩余 6 处命中全在注释里，是解释性文字，不是代码）。

**下一步在 `Interpreter.hpp`**（不是我的文件）：把 L807 / L867 的
`GarbageCollector*` 改成 `IGC*`，之后 `getGC()` 可收窄成 `IGC&`，
别名即可删除。

### 6.2 该删但归别人的那一行

`core/HeapGC.hpp:324` 的 `drainMark();`。实测删掉零影响（§3.2）。
连同 `markAll()` 里 L537-544 那段「自带 drain / 空转」的注释也要改写 ——
切到 A 之后 `drainMark()` 就不再冗余了，它是**唯一收敛点**。
`IGC.hpp` 的「接线清单第 3 条」已经写明这一点。

### 6.3 顺带发现，不属于本任务

- **`test/` 下 74 个 `.expected` 行尾本来就不统一**：37 个 LF、37 个含 CRLF。
  `run_all_expected.py:53` 有 CRLF→LF 归一化，所以不影响结果。
  我只把自己新建的那个转成 LF，没碰别人的（碰了就越界了）。
- **`heap_stack` 相关**：无。
- `test_gcmark.eko` 里 C 段无法隔离纯 upvalue 路径（语言限制，见 §4.3）。

---

## 7. 本轮踩的坑（都是「绿灯是假的」那一类）

1. **比两个空文件相等 → 报 IDENTICAL。** `[IO.File]::ReadAllBytes("build/...")`
   用的是 .NET 的当前目录，不是 PowerShell 的，两边都读到 0 字节，
   逐字节比较「全部 0 字节相等」。已加断言：任一快照为空则 ABORT。
2. **快照整体比对 vs 按用例比对。** 用例数从 92 变 93（我新增的），
   整块长度必然不同，会误报「行为变了」。改成按用例取交集再比。
3. **「3 例不同」里 2 例根本不是我改的**：`test_arith_coerce.eko`(21:20:41)、
   `test_valrep.eko`(21:20:47) 在我 20:52 采集基线**之后**被别的线改了，
   `.expected` 也在 21:21 重生成过。是**别的线改了测试源**，不是引擎行为变了。
   查 mtime 才定位到 —— 不查就会把这 2 例算成我的回归。
4. **注释里的注释文字对不上，导致脚本误报「代码形状变了」。** 按中文注释原文
   匹配 `drainMark()` 那行一直失败，明明那行还在。改成**结构化定位**
   （找函数头，再找函数体内第一个 `drainMark();`）。差点据此以为结论失效。
5. **用 `Out-File -Encoding utf8` 存快照再 `Compare-Object` → 每一行都报不同。**
   `Out-File` 加 BOM 且换 CRLF，差异全是换行。快照一律走 `subprocess` 二进制。
6. **压力测试 90/120 报「与黄金不符」**：87 次纯粹是 CRLF vs LF（实跑 50 个 CRLF，
   黄金 0 个），跟 GC 无关。已加归一化。**自造假红**，比假绿更费时间。
7. **把 `test_astar` 在紧堆下的「找不到路径」当成漏标记。**
   实际它是**确定性的**（连跑 12 次完全一致，一直就是「找不到路径」），
   而 16KB 堆下的 rc=1 是**合法 OOM**（`requested 2488 bytes but heap limit reached after GC`）。
   两者都不是 bug。教训：极紧堆下的失败**必须**先分清「堆太小」和「标记漏了」。
8. **变体 C 造错却报「测试没牙齿」**（见 §4.3）——反向验证本身也要先自证。
9. **`g++` 输出用 `text=True` 读会炸**：`UnicodeDecodeError` 发生在
   **读取输出的子线程**里，真实原因被吃掉，编译成功还是失败都看不出来。
   必须显式 `encoding="utf-8", errors="replace"`。
10. **绕开别人半成品的补丁会过期。** 早先 `make_iso.py` 把副本里 `Object.hpp` 的
    `IGC*` 改回 `GarbageCollector*` 来绕开编译失败；等对方把
    `ObjectFactory.hpp` 补上之后，那份补丁**从修复变成了故障源**。
    现在副本只做逐字复制，不做任何改写。
11. **共享树被别人改到编译不过**（`Object.hpp` 20:54 vs `GC.hpp` 13:29）时，
    **等，不要介入**，并在副本里继续推进自己的验证（§3.2 最初就是这么做的）。

---

## 8. 复现

```powershell
# 构建 + 换入
g++ -std=c++17 -O2 -Iinterpreter -DEKO_VERSION_MAJOR=0 -DEKO_VERSION_MINOR=1 `
    -DEKO_VERSION_PATCH=0 -o interpreter\ekoc_new.exe `
    interpreter\main.cpp interpreter\console\console.cpp -lws2_32
powershell -NoProfile -ExecutionPolicy Bypass -File test\swap_ekoc.ps1

# 黄金套件（74）
python test\run_all_expected.py

# VM vs native
python test\diff_backends.py

# 编码
powershell -File C:\poject\litematica-preview\tools\check-encoding.ps1 -Root C:\poject\litematica-preview\ekolang

# 本任务的证据链（都在 build/gcmark/，共享树不动）
python build\gcmark\make_iso.py        # 逐字复制共享树到副本
python build\gcmark\make_variants.py   # 造变体 A / B（只差 GC 侧那一行）
python build\gcmark\compare.py         # A vs B 逐字节   -> 预期 EXIT=0
python build\gcmark\make_variantC.py   # 故意漏标记       -> 预期 EXIT=0 且 [PASS]
python build\gcmark\stress_gc.py       # 极紧堆 x 重复    -> 预期 EXIT=0
python build\gcmark\probe_nondet.py    # 确定性与行尾核查
```

所有脚本都有**前置断言**：形状对不上、快照是空文件、变体缺失时一律 ABORT 并退出码 2，
不会「跑了个寂寞还报绿」。

---

## 9. 没做的事（明确边界）

- 没动 `Value.hpp` / `Object.hpp` / `GC.hpp` / `IGC.hpp` / `HeapGC.hpp` / `ObjectFactory.hpp`
  —— 都不是我的文件，其中几个正被别的线改。
- 没动 `Interpreter.hpp`（§6.1 说清了为什么动不了）。
- 没动 `run_all_expected.py`。
- 没改任何既有 `.expected`（核对过：0 个）。
- 没跑任何 git 写操作。
- **没有 ASan 结果** —— 装不上，如实标注为未覆盖，不用替代证据冒充。
