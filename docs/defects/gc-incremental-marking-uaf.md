# GC 增量标记的两处漏标 —— nogc_* 集群 7 个 0xC0000005 的根因

修复日期：2026-10-17（回归修复线 C）
涉及文件：`interpreter/core/HeapGC.hpp`（两处）、`interpreter/vm/VMOptimized.hpp` + `interpreter/vm/VM.hpp`（`valuesEqual` 一处，另一族问题）

---

## 0. 症状（修复前，实测）

`python test/run_all_expected.py --only nogc_`（工作树 WIP，clean HEAD 基线 119/119）：

```
nogc_eq_chan               vm/none=OK   vm/mark-sweep=ERROR(rc=3221225477)
nogc_eq_closure            vm/none=OK   vm/mark-sweep=ERROR(rc=3221225477)
nogc_eq_nested             vm/none=OK   vm/mark-sweep=ERROR(rc=3221225477)
nogc_oom_adjacent_no_overlap  vm/none=OK  vm/mark-sweep=ERROR(rc=3221225477)
nogc_oom_controlled        vm/none=OK   vm/mark-sweep=MISMATCH
nogc_oom_no_free_in_none   vm/none=OK   vm/mark-sweep=ERROR(rc=3221225477)
nogc_oom_small_block       vm/none=OK   vm/mark-sweep=ERROR(rc=3221225477)
test_gcmark                两后端 MISMATCH（另一族，见 §3）
```

`rc=3221225477 = 0xC0000005` 访问违规。`nogc_oom_small_block` 的现场最有代表性：
stdout 与 `.expected` **逐字节相同**、程序已经跑完，最后 `rc=-1073741819`。
`nogc_oom_controlled` 不崩但结果被改写（`stamp_bad=59558 shape_bad=1`，期望全 0）——
这两条合起来是**活对象被提前回收 + 之后任意一次读/释放**的标准形状。

## 1. 根因 A：增量标记下分配的对象没有被标黑（黑分配缺失）

`HeapGC::alloc()` 把一轮 mark 的工作量分摊到多次分配之间（`DRAIN_PER_ALLOC = 8`），
sweep 要等 `mark_stack_` 排空才发生。于是存在一个真实窗口：

```
beginMarkingLocked()        ← 根扫描完成，phase_ = Marking
   ... mutator 继续跑，继续分配 ...
   alloc(n) -> registerObject(obj)   ← obj->marked = 0，挂在 objects_head_ 上
   ...
doIncrementalMarkLocked(): mark_stack_ 空了 -> sweepLocked()
   ← obj->marked == 0 ⇒ 当垃圾释放，但它此刻正被 mutator 使用
```

即**黑分配（black allocation）缺失**：标记期间新造的对象必须当场视为存活。
这是增量 GC 的教科书缺陷，不是边界情况 —— 只要程序在一轮标记期间跨过
DEFAULT_THRESHOLD（1MB）之后继续分配就会命中，`nogc_*` 这批用例都在几十万字节量级。

**修法**（`HeapGC::registerObject`）：`phase_ == GcPhase::Marking` 时对刚登记的对象
调 `pushMarked(obj)` —— 置 `marked=1` **并入工作栈**。只标不入栈不够：新对象的子
对象可能是本轮标记还没展开到的老对象。

不需要写屏障：单 mutator，标记期间 mutator 手里的值只能来自寄存器/已扫描的根，
那些值在 `beginMarkingLocked` 的根扫描时已经带标记位；把新对象标灰入栈即闭合。

## 2. 根因 B：collectLocked 把进行中的增量标记「丢弃重来」

修复前：

```cpp
if (phase_ == GcPhase::Marking) {
    while (phase_ == GcPhase::Marking) doIncrementalMarkLocked();   // ← 到这里已经 sweep 过一次
}
markAllLocked();    // ← 第一行是 mark_stack_.clear()
sweepLocked();      // ← 第二轮
```

两个后果：
1. 一轮 `collect()` 变成**两轮 GC**（gc_count / 阈值翻倍，--gc-stats 输出随之变）。
2. 致命的那个：`markAllLocked()` 开头 `mark_stack_.clear()` 把工作栈丢掉，而
   **已置 `marked=1`、尚未展开子对象的灰色对象不会被重新入栈**
   （`pushMarked` 对 `marked=1` 直接 return）。于是它们的子对象永远不会被标记、
   却会在 sweep 里被回收 —— 漏标的典型形状。

`nogc_oom_*` 尤其容易踩到：`--max-heap` 路径上的 `ensureCapacityLocked()` 在标记
进行中调 `collectLocked()`，正好命中「标记中途 collect」。

**修法**（`HeapGC::collectLocked`）：标记只能推进、不能丢弃重来。
没开始就 `beginMarkingLocked()`，开始了就直接 `drainMark()`，然后 sweep 一次。

## 3. 另一族（不是 GC）：`==` 在两种 Value 标签下判等失败

`nogc_eq_string / nogc_eq_map / nogc_root_string_intern / test_gcmark` 的 MISMATCH
**与 GC 无关**（`--gc=none` 与 `--gc=mark-sweep` 输出逐字节相同），根因是 7.2
类型标签扩展造成的**同一个字符串两种标签**：

* 字面量常量：`Compiler::addStringConstant()`（`compiler/Compiler.hpp:453`）
  把 `v.type` 设成 `ValueType::STRING`；
* 运行期拼接等一切走 `Value::fromObject` 的：`ValueType::OBJECT`。

`VM::valuesEqual` 的兜底分支判据是 `x.type == ValueType::OBJECT && y.type == ...OBJECT`
（`vm/VMOptimized.hpp:943`、`vm/VM.hpp:143`），混合标签进不去 ⇒ 掉到指针比较 ⇒
`"ab" == ("a"+"b")` 恒 `false`。

**修法**：那两处判据改成 `x.isObject() && y.isObject()`（`isObject()` 覆盖
OBJECT 与全部新增具体标签）。最小面修法；**治本**是让生产侧统一标签，
那属于 `Compiler.hpp` 的所有者，本轮权限不碰。

## 4. 修复前后

**最终实测（2026-10-17，exe sha256 `857c9996…f3c`，跑前跑后一致）：**

```
python test/run_all_expected.py --only nogc_        →  30/30 通过（修前 17/30）
python test/run_all_expected.py --only test_gcmark  →   1/1   通过（修前 0/1）
```

逐例：

| 用例 | 修复前 | 修复后 |
|---|---|---|
| nogc_eq_chan / eq_closure / eq_nested | mark-sweep 0xC0000005 | 两后端 OK |
| nogc_oom_adjacent_no_overlap / no_free_in_none / small_block | mark-sweep 0xC0000005 | 两后端 OK |
| nogc_oom_controlled | mark-sweep MISMATCH | 两后端 OK |
| nogc_eq_map / eq_string / root_string_intern、test_gcmark | 两后端 MISMATCH | 两后端 OK |
| nogc_oom_alloc_zero / oom_no_corruption | none=MISMATCH, ms=ERROR | 两后端 OK |
| nogc_eq_array | 两后端 ERROR(rc=1) | 两后端 OK（**并行线**修好 `visL` 前置引用后自愈，非本线改动） |

全量门禁（同一 exe）：**122 例 116 通过 / 6 失败**，6 例全是**两后端同样**的
编译期 rc=1，与 GC 无关：
`test_astar`（parser：`[37:1] 这一行不该出现 ]`）、`test_builder_pattern`、
`test_composite`、`test_factory`（该 .eko 本身处于未提交修改中）、`test_memento`、
`test_singleton` —— 都是 parser/语义前置阶段（并行线正在改）的回归。

未修的：**没有** nogc_* / gcmark 用例遗留。

## 5. 不要做的事

* 不要把 `collectLocked` 改回「丢弃重来」的形状；`mark_stack_` 里的灰色对象
  靠 `marked` 位自识别，清栈等于丢子树。
* 不要在 `registerObject` 里只置 `marked=1` 不入栈（子对象会漏标）。
* `markAllLocked` 现在只能由 `collectLocked` 在 `phase_ == Idle` 时调用，
  方法头的注释写明了这条前置条件。
