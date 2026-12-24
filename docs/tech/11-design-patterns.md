# 11 步 · 设计模式清单（Design Patterns Inventory）

> 本文是**实测清单**，不是 GoF 模式的科普或推荐。
> 每一条的判定都基于 2026-09-29 对当前代码的逐行核对，行号可直接跳转验证。
> 与 `01`–`10` 步的关系：那十篇讲的是「每个子系统怎么做」，
> 本文回答「整个仓库用到了哪些设计模式、哪些只是摆设」。
>
> 核对基线：`interpreter/` 共 34 个源文件、约 20k 行。
> 注意 `NativeBackend.hpp` 仍在被并行进程改动，涉及它的行号需复跑时重验。

---

## 0. 一句话结论

**结构型模式用得很规矩，行为型模式几乎完全缺席。**

单例、工厂、状态机、建造者这些「搭骨架」的模式用得规范且有注释说明为什么；
而策略对象、观察者、命令对象这些「换行为」的模式**一个都没有** ——
内建函数是 `static const map` 查表（`NativeBackend.hpp:872` 的 `mathFns()`），
不是可插拔策略。这个分布不是偶然，后文第 3 节解释了它的成因。

---

## 1. 真实在用的模式

### 1.1 解释器模式（Interpreter）— 架构主干

| 项 | 内容 |
|----|------|
| 位置 | `interpreter/compiler/Compiler.hpp`（2703 行）+ `interpreter/vm/VMOptimized.hpp`（2400 行）|
| 体现 | `VMOptimized.hpp` 有 **96 个 `op_xxx:` 计算跳转标签**（`:647` 起），配 `goto` 分派 |

Compiler 逐条 AST 吐 `OP_*`，VM 逐条执行。**这就是 VM 后端的全部**，
没有可切换的执行策略 —— native 后端不是「另一种解释器」，
而是完全绕开这条链直接产 C++（见 1.2）。

### 1.2 策略 + 简单工厂 — 后端选择（全项目最干净的一处）

| 项 | 内容 |
|----|------|
| 抽象接口 | `interpreter/vm/VMBase.hpp`，**10 个纯虚函数** |
| 策略实现 | `VMOptimized`、`VM`（两者都继承 `VMBase`）|
| 选择点 | `main.cpp:68-72` 读 `EKO_DEFAULT_TARGET` / `:94` 读 `--target=` |
| 另一分支 | `main.cpp:21` → `backends::NativeBackend::generate(...)` |

这是唯一一处把「做什么」与「怎么做」真正分开的地方。
`VMBase` 里的接口注释相当详尽（`FunctionEntry::entry` 为何从 `uint8_t`
升到 `uint16_t`、为何只有 255 份常量池等），是仓库里注释质量最高的一段。

> 注意：`native` **不是** `VMBase` 的实现。它压根不走 VM，
> 所以这个「策略」实为「二选一的顶层分派」，严格说更接近**简单工厂 + 开关**。

### 1.3 单例（Singleton）— 4 处

全部是 C++11 的函数内 static idiom（线程安全由标准保证）：

| 文件 | 行 | 实例 |
|------|-----|------|
| `runtime/Scheduler.hpp` | 52 | `Scheduler::instance()` |
| `runtime/NetPoller.hpp` | 152 | `NetPoller::instance()` |
| `core/Generic.hpp` | 28 | `TypeRegistry::instance()` |
| `compiler/Lexer.hpp` | 805 | `LexerConfig::config()` |

`Scheduler` 与 `NetPoller` 互相调用（`Scheduler.hpp:80`、`:197`、`:218` 共 6 处），
这正是需要单例的场景 —— 双方都要定位对方，全局唯一点省掉了传参。

### 1.4 标记-清除 GC（Mark-Sweep）

| 项 | 内容 |
|----|------|
| 位置 | `interpreter/vm/GC.hpp`（337 行）|
| 关键方法 | `markValue`(`:32`)、`markAll`(`:48`)、`sweep`(`:49`)、`collect`(`:89`)、`registerObject`(`:87`)|
| 对象链 | `objects_head`(`:35`) 单链表 |

**值得表扬的解耦**：`root_tracer`(`:38`) 是 `std::function<void(GarbageCollector&)>`，
GC 不需要知道「根」在哪里 —— 谁持有根谁自己注册回调（`setRootTracer`，`:67`）。
这让 GC 对 VM 的寄存器窗口、栈、常量池一无所知。

`gc_on_oom`(`:42`) 是 OOM 时才回收的开关。
注意 native 后端**没有** GC，这是 `test/gc_oom.eko` 差分失败的原因，属设计差异。

### 1.5 显式状态机 — 协程调度

| 项 | 内容 |
|----|------|
| 状态枚举 | `runtime/Task.hpp:38` `TaskState{NEW, RUNNABLE, RUNNING, BLOCKED, DONE}`|
| 迁移 | `park()`(`:170`) / `resume()` 手动切换 |
| 等待源 | `runtime/NetPoller.hpp` 注册 fd 兴趣，就绪时唤醒 |

状态迁移 `NEW → RUNNABLE → (RUNNING ⇄ BLOCKED)* → DONE`。
`go` 语义、socket 的挂起/唤醒全在这里。

> 与 native 后端的分歧：native 的 `go` 生成真 `std::thread` + 阻塞 socket，
> 语义**不等价但对源码不可见**。这是 `test_goroutine.eko` 输出顺序与 VM 不同的根因。

### 1.6 渐进式内联缓存（Monomorphic IC）

| 项 | 内容 |
|----|------|
| 位置 | `interpreter/cache/InlineCache.hpp`，状态枚举 `:13` |
| 状态 | `UNINITIALIZED / MONOMORPHIC / POLYMORPHIC / MEGAMORPHIC` |

按调用点的目标数量逐级退化。详见 `09-inline-cache-opt.md`。

### 1.7 建造者（Builder）— AST → IR

`interpreter/ir/ir_builder.hpp`（454 行），把 AST 构造成中间表示 IR
（`ir/ir.hpp` 246 行 + `ir/ir_verifier.hpp` 163 行）。
IR 层存在的意义是给 JIT 和 native 后端一个共同的、与字节码解耦的输入。

### 1.8 组合优于继承 — `TypeRegistry`

`core/Generic.hpp:26`。`TypeInfo` 存 `std::function` 的 copy / destroy 钩子，
而非虚函数继承层次。generic 容器注册进去即可用。

> 这一处**既是**注册表模式（按名查 `TypeInfo`）**又是**策略模式
> （copy/destroy 行为由外部注入）。是全项目唯一真正做到可插拔行为的地方。

### 1.9 解释器（第二种）— 语义分析

`interpreter/compiler/SemanticAnalyzer.hpp`（1245 行），
独立于 `Compiler.hpp` 的分析遍。**同一份 AST 上跑两个解释器**，
这本身是解释器模式的变体应用。

---

## 2. 名不副实的模式（有骨架没接线）

这一节是本文档最有价值的部分：**注释和类型名会骗人，以下的两处必须知道。**

### 2.1 `AstVisitor` —— 完全的死代码

`ast/ast.hpp:12` 只有**前置声明** `struct AstVisitor;`（连定义都没有），
`:20` 定义纯虚 `void accept(AstVisitor&) const = 0`，
全文件 **32 个节点各自 `override {}` 空实现**。

验证结果：

```
accept override 总数      : 32
其中空实现 override {}   : 32   ← 全部为空
全项目 accept(x) 调用点   : 0
AstVisitor 的具体定义     : 不存在
```

实际遍历全靠 `dynamic_cast`：

| 文件 | `dynamic_cast<const ast::` 数量 | 实际分派方式 |
|------|------|------|
| `backends/NativeBackend.hpp` | **135** | 逐节点 `dynamic_cast` |
| `compiler/Compiler.hpp` | **0** | `switch (TokenKind::)` |

`ast.hpp:14` 的注释「解耦访客模式」名不副实 —— 这套骨架写了但从未接上。
两个消费者各走各的路：一个用 `dynamic_cast`，一个用 `switch`。

**风险**：任何人照着注释以为「加新节点要写 visitor」，会发现改了没用。
新增 `accept` 覆盖不会让任何代码路径改变。

**可减负**：`ast.hpp` 的 32 个空函数加上 `:12` 的前置声明可以整体删掉，
626 行的文件能瘦一大截。但要先确认没有外部代码依赖 `Node` 的虚函数表布局。

### 2.2 `VM.hpp` —— 影子实现

`interpreter/vm/VM.hpp`（1006 行）是一份**与 `VMOptimized.hpp` 并存的完整 VM**，
其中 `printValue` 出现 5 处、`VMOptimized.hpp` 出现 7 处，
**两者行为不一致**：`VM.hpp` 把 map 打成 `<object>`，而 `VMOptimized.hpp:181` 打印成键值对。

它没被删掉，因为 `Interpreter.hpp:49` 有 `use_optimized_vm = true`（默认走优化版），
但 `Interpreter.hpp:374-378` 仍保留 `new VM()` 分支，
`:384-385` 还为它单独特判了 `dynamic_cast`：

```cpp
if (auto* v = dynamic_cast<VM*>(vm)) v->setMaxHeap(config.max_heap);
else if (auto* vo = dynamic_cast<VMOptimized*>(vm)) vo->setMaxHeap(config.max_heap);
```

`--optimized` 之外没有关闭这个开关的 CLI 参数（`main.cpp:89` 只设为 `true`），
所以 `VM` 实际是不可达路径，却要**两个 VM 的改动同步维护**。

**风险**：改 VM 行为时改错文件，症状是两后端输出不一致且极难定位。

---

## 3. 缺席的模式，与为什么

全项目**零个**策略对象、零个观察者、零个命令对象。原因可追溯：

`Compiler.hpp:503` 的 `isBuiltinName` 判断**排在 `lookupFunction` 之前**。
这意味着**内建名单与 prelude 是两套互斥的命名空间**：
一旦某个 prelude 函数名被加进内建名单，`parseBuiltinCall` 就会劫持调用点，
prelude 版本永远不会被生成。

这不是显式设计，而是一条**隐式的耦合约束**。它带来的直接后果是：
内建只能是查表（`NativeBackend.hpp:872` `mathFns()`、`:942`/`:955` 两张 `fn` 表），
不能做成可插拔策略 —— 因为「可插拔」的前提是「能共存、能覆盖」，
而这套命名空间的前提恰恰是**互斥**。

> 这也是之前「要不要给 `abs` 加操作码」讨论的真正卡点：
> 不是性能问题，是命名空间设计问题。prelude 版本会**静默失效**。

---

## 3.5 GoF 23 模式可实现性矩阵（实测）

> 本节全部结论来自 2026-09-29 对 `ekoc.exe --no-cache` 的实际探测，
> 每个探针文件跑完即删，**没有一条是推理得来的**。
> 语言侧结论与第 1 节的 C++ 侧结论是两回事：这里问的是
> **「用 eko 写 eko 程序，能否表达这个模式」**。

### 3.5.1 先确立三个实测事实

这三条决定了 23 个模式的上限，比模式本身更值得记住：

**事实 A：~~没有方法~~ → 拆成 A1 / A2（2026-09-30 晚订正）**

> **这条是本节唯一被本轮改动推翻的**。原来它是用 receiver 语法探测出来的，
> 所以「方法」和「receiver 语法」被当成一回事记了 —— 实际不是。
> 订正后的拆分很重要：下面 A2 那一格 23 个模式的判定都要跟着变。

**事实 A1：没有 Go 式 receiver 语法（仍然成立，刻意不加）**

```eko
func (p Point) get() int { return p.x }
// 错误 [5:6]: Expected function name
```

**事实 A2：~~没有方法~~ ❌ 已于 2026-09-30 晚解除**

方法**已经实现**了，只是语法不是 receiver 形式 —— 在既有 `class` 里声明，
`self` 是普通第一个形参：

```eko
class Point {
    func X(self) { return self["x"] }
}
p := { "x": 10 }
print(p.X())      // 10  ✅ 按运行期类型分派
```

实现记录见 [17 步文档](17-methods-and-dynamic-dispatch.md)。

> **为什么不加 `func (p Point) get()`**：`x.M(a)` 两端**早就解析得了**，
> 而 `class` 本来就是个空壳（事实 B）。为了一个空壳去动 lexer / parser / AST /
> 两套后端不划算。代价是没有 Go 那种「方法集一眼可见」的观感。

**事实 B：`class` ~~是空壳~~ → 部分解除（2026-09-30 晚订正）；`interface` / `extends` 仍是**

**B1：`class` 现在是真东西（2026-09-30 晚，原为「空壳」）**

```eko
class Red { func Fire(self, e) { return self } }
// class Red 声明产生了符号；Red() 造实例；r.Fire() 按类型分派
```

实例就是普通 map + 一个保留键 `__type`。`class` 此前是「声明完什么都不产生符号」的空壳，
现在至少能造实例、挂方法。**但仍然没有继承、没有字段、没有静态成员。**

**B2：`interface` / `extends` 仍然是空壳（未变）**

```eko
interface Shape { area() int }
var s = new Shape()
// 错误 [5:13]: Variable 'Shape' not declared   ← 声明没产生任何符号

class B extends A {}
// 错误 [2:9]: Variable 'extends' not declared  ← extends 都不是关键字
```

关键字在 `Lexer.hpp:273/283` 有词条，但符号表里什么都没有。

**剩下的那部分仍然成立**：`p := {"x": 10}` 这种裸 map 就是对象的全部形态 ——
**没有继承就没有「多态基类」**，所以需要继承才成立的模式（抽象工厂、桥接、
模板方法）仍然写不了。

**事实 C：没有一等函数值**

```eko
var add = func(a, b) { return a + b }
// 错误 [2:16]: Variable 'a' not declared

var ops = {}
ops["add"] = add          // ← add 不是值
// 错误 [2:14]: Variable 'add' not declared
```

`func` 只能出现在声明位置，**函数名不是值**。这是与事实 B 独立的第二个缺口。

**附带确认（好消息）**：map 与 slice 都是**引用语义** ——
`var b = a; b["k"] = 99` 后 `a["k"]` 同样变 99。
这让 map 能安全地当对象用，原型/装饰器/注册表的基础是通的。

**事实 D：eko 里的「真实对象」是可判定的，不是修辞**

> 这一节是 §3.5 全部「可实现」判定的地基。
> 原文只写了「map 是引用语义」一句 —— 但**引用语义本身不足以支撑任何模式**：
> C 的 `struct` 按值传递时字段也能改，但没有身份。
> 真正让原型/装饰器/注册表/单例成立的是**身份可判定**。

**操作性定义**（2026-09-30 实测固化，判据在 `test/test_object_identity.eko`）：

> eko 里一个值是**真实对象**，当且仅当下面三条都成立。
> **目前只有 `map` 和 `slice` 满足。**

| # | 属性 | 判据 | 实测输出 |
|---|------|------|---------|
| P1 | **内容相同 ≠ 同一对象** | `{} == {}` 为 `false` | `{} == {} -> false` |
| P2 | **引用语义** | 经一个别名改动，另一别名可见 | `经 b 改之后 a["n"] -> 42` |
| P3 | **身份可判定** | 能回答「这两变量是不是同一对象」 | `p == q (q := p) -> true` |

**对照组：int / string 一条都不满足** —— 它们的 `==` 是**内容相等**：

```eko
print(1 == 1)     // true
print(2 == 2)     // true
```

`1 == 1` 为 true 不是「同一个 1」，而是「两个 1 内容相同」。
所以「这两个 1 是不是同一个对象」这个问题在 int 上**没有意义** ——
不是缺陷，值类型本来就不需要身份。

**P3 的关键补充**（排除「map 是按内容 intern 的」这种可能）：

```eko
func Make() { return {"made": true} }
print(Make() == Make())    // false  ← 同一函数调两次，两个不同对象
```

**嵌套也有身份**（原型/享元要靠这个）：

```eko
shared := {"v": 1}
h1 := {"i": shared}
h2 := {"i": shared}
x := h1["i"]
y := h2["i"]
print(x == y)              // true   —— 同一 shared 挂两处
```

两个各自新建的内层 map 则是 `false`（见下面输出第 18 行）。

#### 完整验证输出

`test/test_object_identity.eko` 的实跑输出（= `test_object_identity.expected`，
67 项 VM 套件之一；**VM 与 native 逐行一致**，连跑两次输出相同）：

```
== 1 int/string 的 == 是内容相等 ==
  1 == 1        -> true
  2 == 2        -> true
== 2 P1 内容相同 != 同一对象 ==
  {} == {}          -> false
  [1,2] == [1,2]    -> false
  {a:1} == {a:1}    -> false
  （三行全是 false：eko 没有结构相等，只有身份）
== 3 P2 引用语义 ==
  经 b 改之后 a["n"] -> 42
  （a["n"] 变成 42，说明 b 就是 a，不是副本）
== 4 P3 身份可判定 ==
  p == p            -> true
  p == q (q := p)   -> true
  Make()==Make()     -> false
== 5 嵌套身份 ==
  同一 shared 挂两处 -> true
  各自新建的两个     -> false
== 6 单例的身份证明 ==
  两次取值 ==        -> true
  改 i1 后 i2 的 port -> 9999
  Hit() 三次         -> 1 2 3
  经同一实例改回 1   -> 1
  全新 map 冒充单例  -> false
== 7 == 判不了内容相等 ==
  内容相同的两个 map, a == b -> false
  逐字段比较 SameContent -> true
done
```

#### 事实 D 的代价：`==` 判不了「内容相等」

上面输出最后两行是**必须记住的副作用**：

```eko
ca := {"k": 1, "j": 2}
cb := {"k": 1, "j": 2}
print(ca == cb)             // false  ← 内容明明一样
print(SameContent(ca, cb))  // true   ← 只能逐字段比
```

**可以**用 `==` 判「是不是同一个对象」（单例、原型、注册表去重全靠这条）。
**不能**用它判「两个 map 内容是否一样」—— 这两件事极易搞混。
写注册表时尤其容易踩：想按内容去重却用了 `==`，结果一个都去不掉。

想判内容相等只能逐字段写（`len` + `has` + 逐值 `!=`），
或者给 map 自己维护一个 `key` 字段当索引。

### 3.5.1e 享元模式的完整实现

**实现文件**：`test/test_flyweight.eko`（68 项 VM 套件之一，34 行输出，
**VM 与 native 逐行一致**，连跑两次输出相同）。

享元的核心不是「缓存」，而是**内在状态共享 + 外在状态按调用传**。
写错的人几乎都会把外在状态也塞进共享对象，于是所有实例互相污染。
所以测试把**正确写法**和**错误写法**都跑了一遍并对照输出。

模型：文本渲染器。glyph 对象承载**内在状态**（字体/字号），
位置和颜色是**外在状态**，由每次渲染调用自己带。

```eko
var _pool = {}
var _stat = { "calls": 0, "hits": 0, "created": 0 }

// 内在状态 -> 字符串 key
func KeyOf(style, size) {
    return style + ":" + (size + "")
}

func GetGlyph(style, size) {
    _stat["calls"] = _stat["calls"] + 1
    k := KeyOf(style, size)
    if (has(_pool, k)) {
        _stat["hits"] = _stat["hits"] + 1
        return _pool[k]            // ← 同一个对象
    }
    g := { "style": style, "size": size, "uses": 0 }
    _pool[k] = g
    _stat["created"] = _stat["created"] + 1
    return g
}

// 外在状态作参数传，不进共享对象
func Render(glyph, x, y, color) {
    return "draw(" + glyph["style"] + "," + (x + "") + "," + (y + "") + "," + color + ")"
}
```

#### 验证输出（`test_flyweight.expected` 全文）

```
== 1 同一内在状态拿到同一对象 ==
  a == b            -> true
  a == 另一个 size  -> false
  经 a 加 uses 后 b  -> 1
== 2 共享收益 ==
  再调 100 次 created 增量 -> 0
  池里对象数                -> 2
  （增量为 0：100 次调用没造出任何新对象）
== 3 外在状态隔离 ==
   draw(serif,10,20,red)
   draw(serif,30,40,blue)
== 4 错误写法：外在状态污染共享对象 ==
  第一次用 red  -> draw(serif,red)
  第二次用 blue -> draw(serif,blue)
  再取一个看它记得的 -> blue
  （上两行都该是 blue —— 说明 red 被覆盖了，这就是 bug）
== 5 map 当 key 走内容相等 ==
  k1 == k2（身份）      -> false
  用 k2 查 reg（内容）   -> SHARED
  内容不同则查不到       -> nil
== 6 改 key 内容 -> 该 key 失效（条目仍在）==
  改后用 stale 查        -> nil
  用旧内容 {n:1} 查     -> V1：条目还在
  用新内容 {n:2} 查     -> nil
  （所以 §0 用字符串 key：字符串内容不可变，天然没有这个问题）
== 7 key 函数必须手写 ==
  KeyOf(mono,12) -> mono:12
  KeyOf(mono,14) -> mono:14
  （字符串 key 天然不可变，所以 §6 的陈旧哈希问题不会出现）
== 8 key 漏字段 -> 撞车 ==
  mono/12 建好后取 mono/14 -> 12
  （上面是 12：mono/14 拿到了 mono/12 的对象，静默出错）
  正确写法 KeyOf 两者不撞 -> mono:12 vs mono:14
done
```

#### 三个必须记住的约束

**约束一：外在状态绝不能进共享对象**（输出 §3 vs §4）

§4 是**故意写错**的版本 —— 把 `color` 存进共享对象并在 `RenderBad` 里改它。
结果第二次用 `blue` 渲染，把第一次的 `red` 覆盖了，
之后再取同一个 glyph 拿到的 `color` 是 `blue`。
**这正是享元要防的那个 bug**，所以测试里两组输出必须都在，
不然就看不出区别。

**约束二：key 必须用字符串，不能用内在状态对象本身**

这是本轮**实测出来的、原本没料到的**限制。两条事实：

> **事实 E**：map 当 **key** 走**内容**相等 —— 与 `==` 不是一套语义。
> ```eko
> k1 := {"style":"mono","size":12}
> k2 := {"style":"mono","size":12}
> print(k1 == k2)      // false  ← 身份（事实 D）
> reg[k1] = "SHARED"
> print(reg[k2])       // "SHARED" ← 内容！用 k2 查得到 k1 建的条目
> ```
>
> **事实 F**：key 的内容一改，这个 key 对象就查不到那条记录了 ——
> 但**记录本身还在**，用**旧内容**的 key 照样取得到。
> ```eko
> stale := {"n":1}
> reg2[stale] = "V1"
> stale["n"] = 2
> print(reg2[stale])         // nil    ← 这个 key 失效了
> print(reg2[{"n":1}])       // "V1"   ← 记录还在
> ```
> 原因：注册表和 key **共享同一份数据**，而查找用的哈希是**按内容现算**的。
> 这叫**陈旧哈希**，不是内存泄漏 —— `len` 不变（native 上实测）。
>
> ⚠️ **`has` 拦不住它**：`has(reg2, stale)` 返回 `false`，
> 但 `len(reg2)` 仍是 1。「查不到」≠「不存在」。

字符串内容不可变，天然没有这个问题，所以 `KeyOf` 拼字符串是正解。

**约束三：手写 key 函数会漏字段，漏了就静默撞车**（输出 §8）

`KeyOf(style, size)` 只要少写一个字段，两种不同的内在状态就会共用同一个对象：

```eko
func BadKey(style, size) { return style }   // ❌ 漏了 size
// mono/12 和 mono/14 拼出同一个 key "mono"，
// 于是 mono/14 拿到 mono/12 的对象 —— 不报错，直接给错结果
```

**eko 没有类型系统帮你抓这个**，只能靠 review。
写完 key 函数值得单独写一个测试：两种内在状态必须给出不同的 key。

#### 附：踩到两个跨后端缺陷

写这个测试时 `VM vs native` 对比直接红了，挖出两个**不属于语言语义**的缺陷，
已记在 13 步文档 §18：

- **§18.1【严重】** VM 上 `m[k]`（key 非字符串字面量）未命中会**插入 nil 条目**，
  连带污染 `len` / `range` / **`has`**。**读操作带副作用。**
- **§18.2【中】** 链式索引赋值 `r[k]["v"] = 99` 在 VM 上编译失败、native 正常。

因此本测试的 §5 / §6 **只断言两侧一致的返回值，不断言 `len()`**。
享元自己的缓存路径不受影响 —— 因为那里的 miss 后面紧跟一次写入，
把 nil 覆盖掉了（所以 §2 的「池里对象数 = 2」两侧一致）。

### 3.5.1b 单例的完整实现

`test/test_singleton.eko`（67 项 VM 套件之一，VM 与 native 输出**逐行一致**）：

```eko
var _cfg = nil

func GetInstance() {
    if (_cfg == nil) {
        _cfg = { "name": "eko", "port": 8080, "hits": 0 }
    }
    return _cfg
}

func Hit() {
    c := GetInstance()
    c["hits"] = c["hits"] + 1
    return c["hits"]
}
```

**怎么证明它真是单例**（只看计数器上涨是不够的，那也可能是每次新建再累加）：

```eko
a := GetInstance()
b := GetInstance()
print(a == b)              // true  —— 靠事实 D
a["port"] = 9999
print(b["port"])           // 9999 —— 同一份数据
```

**eko 单例的三个真实弱点**（测试里都做了演示）：

1. **无封装保证**。`_cfg` 是普通模块级全局变量，谁都能直接写：

   ```eko
   _cfg = nil              // 绕过 GetInstance 把单例掏空
   print(Hit())            // 1 而不是 4 —— 计数器归零重来
   ```

   GoF 单例最核心的收益是「唯一入口由**语言**保证」，
   eko 做不到 —— 单例是**约定**出来的，不是类型系统保证的。
   对比 Go：包级 var 不导出时，外部包根本碰不到它。

2. **懒加载在并发下有竞态**。`if (_cfg == nil)` 与 `_cfg = {...}` 之间不是原子的。
   Go 用 `sync.Once`，eko 没有对应物，只能改用**急加载**（模块级直接初始化）。

3. **这个竞态当前不可复现**，所以测试**故意不覆盖**它：
   - VM 的 `go` 不立刻执行 —— 实测 `go w(); print("after")` 输出是 after 在前
   - 无缓冲 channel 收不到：`v := <-ch` 直接空输出
   - native 是真 `std::thread`，但窗口只有一条 map 构造指令宽

   把它写成断言等于埋一个**时好时坏的测试**。
   要真验证，得先让 eko 有可控并发调度或 `sync.Once`。

### 3.5.1c 建造者模式的完整实现

**实现文件**：`test/test_builder_pattern.eko`（9 节 55 行输出），
VM 与 native **两侧输出逐字节一致**（实测 0 处差异）。

eko 没有方法绑定（`b.host(v)` 写不了，接收者语法报 `Expected function name`），
所以经典 Builder 的点链必须换手法。三个实测成立的事实支撑了替代方案：

| 需要的能力 | eko 里的替代物 | 实测 |
|---|---|---|
| 有状态对象 | map 当对象 | 引用语义，改字段是原地改 |
| `setter` 返回 `this` | 函数改字段后 `return b` | `b` 与返回值同指一个 map |
| 链式调用 | 嵌套调用，每层返回下一环 | 10 层嵌套实测正常 |

于是经典 Builder 的四个核心要素**全部保留**：

```eko
// 1) 构造状态 + 全套默认值
func newServer() {
    return {"host": "localhost", "port": 8080, "timeout": 30,
            "tls": false, "retries": 0, "region": "cn-north", "tags": []}
}

// 2) setter：改一个字段，返回自己 —— 这就是链的一环
func setPort(b, v) { b["port"] = v  return b }
func tls(b, v)     { b["tls"] = v   return b }

// 3) build：校验 + 逐字段搬进**新 map**（这就是「构造与表示分离」）
func build(b) {
    if (b["port"] < 1)     { return {"ok": false, "error": "port must be >= 1"} }
    if (b["port"] > 65535) { return {"ok": false, "error": "port out of range"} }
    if (b["host"] == "")    { return {"ok": false, "error": "host must not be empty"} }
    return {"ok": true, "host": b["host"], "port": b["port"], "tags": b["tags"]}
}
```

链式调用（每层只有一个实参，所以层间**不能有逗号**，加了反而语法错误）：

```eko
show("[full]", build(
    host(
        setPort(
            timeout(
                tls(
                    retries(
                        region(
                            tag(tag(newServer(), "primary"), "db"),
                            "cn-east"),
                        3),
                    true),
                5),
            5432),
        "db.internal")
))
```

**「分离构造与表示」是实测出来的，不是嘴上说说**（测试第 5、7 节）：

```eko
b := newServer()
b = setPort(b, 3000)
first := build(b)      // first.port = 3000
b = setPort(b, 9000)   // 继续改同一个 builder
second := build(b)     // second.port = 9000
// 但 first.port 仍然是 3000 —— first 是独立副本，动不到
```

**丢了什么 —— 四个真实代价**

1. **丢点语法**。写成 `setPort(b, v)` 而非 `b.port(v)`。根因是没有方法绑定。
2. **丢类型检查**。`setter` 的参数无类型，传错只能运行时发现。
3. **丢封闭性**。`b["prot"] = 1` 会**静默新增字段**，`build()` 照样通过，
   产出的成品少了 `port`。这是 map 当对象最本质的代价。
4. **成品不可变只对标量成立**。`build()` 是**浅拷贝**，数组字段共享引用 ——
   实测通过中间变量改元素会**连带改掉已 build 的成品**。
   详见 13 步文档 §11.3 / §11.4。

**一个必须知道的坑**：setter **不能叫内建函数的名字**。
最初我把 setter 命名为 `port`，结果 `port({}, 1)` 返回 `-1`（socket 内建），
**无任何报错**。改名为 `setPort` 立刻正常。详见 13 步文档 §11.1。

> 结论：建造者模式在 eko 上是**真能落地**的，不是勉强模拟。
> 但它是「降级形态」—— 拿到了链式、默认值、校验、构造与表示分离，
> 丢掉了点语法、类型检查、封闭性、深拷贝。

### 3.5.1d 工厂模式（Factory）的完整实现（2026-09-30）

`test/test_factory.eko`。VM 与 native **逐行一致**（`native_diff.py` PASS）。

三种形态按 GoF 原始论文的递进关系实现，正好把 eko 的边界一条条照出来：

| 形态 | eko 里的样子 | 保住的收益 | 丢掉的东西 |
|---|---|---|---|
| 简单工厂 | `createShape(kind)` 一个 switch | 客户端不接触具体构造过程 | 多态分派 → 字符串分派 |
| 工厂方法 | `registry[kind] = "makeCircle"` + 分派 | 造什么的决策从调用点搬走，可注册 | 「加一个子类就完事」→ **加两个地方** |
| 抽象工厂 | `createUIKit(platform)` 返回一套件 | 一族产品内部风格一致；加一族不改调用点 | `interface` + 方法绑定 → 全局函数 + map |

#### 决定实现形态的四条语言事实

1. **map 是引用语义** → 可以当对象用，`var b = a; b["n"]=99` 会改到 `a`。
   这是整个模式的地基，`test_factory.eko` 第 0 节就是验证它。
2. **没有方法**（事实 A）→ 「产品各自带行为」降级成 `areaOf(shape)` 一个分派函数。
   > ⏱ **时点标注（2026-09-30 晚）**：事实 A 的 A2 那一半已被解除（方法有了）。
   > `test_factory.eko` **没有重写**，这里保留当时的形态作为历史记录。
   > 「产品各自带行为」现在可以用方法写，但**没实测过**，所以 §3.5.2 第 3 行
   > 工厂模式的评级**保持原样**。
3. **没有继承 / `extends` 不是关键字**（事实 B）→ 工厂方法用「注册表 + switch」顶替。
4. **函数名不是值**（事实 C）→ **注册表存不了函数，只能存函数名字符串**。

第 4 条是抽象工厂判「受限」的**确切原因**，值得单独说：

```eko
registry[kind] = makeCircle     // ❌ Variable 'makeCircle' not declared
registry[kind] = "makeCircle"   // ✅ 只能这样
```

于是 `create()` 必须写成「查名字 → switch 跳过去」。
**加一种产品要改两个地方**：加 `makeXxx()`，再往 switch 里加一条 `case`。
GoF 工厂方法本该只需要加一个子类。

#### 抽象工厂的收益还剩多少

标准抽象工厂的收益是「换一族 = 换工厂对象，调用点一行不改」。
eko 里「工厂对象」只能是 map，且 map 存不了函数，所以调用点必须写成
`kit["button"]["style"]` 这样的手工分派 —— **收益基本被吃掉，只剩结构上的清晰**。

`test_factory.eko` 第 3 节的 `renderUI(kit)` 就是这个残骸的标本：
它只认套件的形状，所以加一个 GTK 工厂确实一行都不用改 ——
但「换一套」这件事本身从「换对象」变成了「重新构造一次」。

#### 踩到的两个语言坑（都不是模式的问题）

- ~~**`for k := range m` 给的是值不是键**。~~ **已不成立**（2026-10-17 修，06 号报告 L2）：
  现在的语义**与 Go 一致** —— 单变量给的就是**键**，`for k := range m` 直接可用。下面这行
  写法仍然成立，只是原因从「必须」变成了「顺手」（注册表遍历本来就要键和值一起用）。
  `for k := range m` 给**键**；想同时拿值写 `for k, v := range m`。
  改前（≤2026-09-30）单变量给的是值，与 Go 相反。
- **`case`/`default` 下面写多条语句**，2026-09-30 之前**会让编译器死循环**。
  写工厂的 `switch` 时必然撞上。详见 13 步文档 §13.4。

> 结论：工厂模式三种形态**全部可实现**，但降级程度不同 ——
> 简单工厂只丢多态，工厂方法额外丢「加一个类就完事」，
> 抽象工厂只剩结构清晰。**决定性的瓶颈是事实 C（无一等函数值）**，
> 它同时也是 P0 优先级想解锁的东西（§3.5.4）。

### 3.5.2 逐个模式判定

| # | GoF 模式 | 判定 | 实现手法 / 缺什么 |
|---|---------|------|------------------|
| 1 | 单例 | **可实现（已证明）** | 模块级 `var` + 取值函数。**判定依据 = 事实 D 的 P3**：`两次取值 == -> true` 且 `改 i1 后 i2 的 port -> 9999`，即两次拿到的是**同一个对象**而不是同内容的两个对象。**无封装保证**，靠纪律。证明：`test/test_object_identity.eko` §6；完整实现 + 三个弱点：`test/test_singleton.eko` |
| 2 | 工厂方法 | **可实现** | 返回 map 字面量（实测 `{a:1}` 作返回值 ✓）。**参考实现：`test/test_factory.eko` 第 2 节**，注册表 + 分派，VM/native 逐行一致 |
| 3 | 抽象工厂 | **受限** | 需按层名分派：`switch (layer) { case "a": return makeA() }`。可写，但是字符串分派。**参考实现：`test/test_factory.eko` 第 3 节**（Win/Mac/Linux 三套 UI 件）|
| 4 | 建造者 | **可实现（已实测落地）** | map 逐字段赋值 + 「改字段并返回自己」的函数当 setter。完整实现见 §3.5.1c，代价是丢点语法/类型检查/封闭性/深拷贝 |
| 5 | 原型 | **受限** | map 嵌套**不做继承解析**：`d["base"]=base` 后 `d["greet"]`→**nil**，须手写查找链 |
| 6 | 适配器 | **可实现** | 转接函数包一层 |
| 7 | 装饰器 | **受限** | 需「接收函数返回函数」→ **撞事实 C**，写不了。只能用 map 包 map 绕 |
| 8 | 外观 | **可实现** | 一个函数调多个底层函数 |
| 9 | 享元 | **可实现（已证明）** | 字符串 key 的 map 缓存 + 显式 `has()` 判定存在性。**内在状态共享、外在状态作参数传**（塞进共享对象会串色，测试里有对照）。**key 必须用字符串** —— map 作 key 是内容相等且会陈旧。证明：`test/test_flyweight.eko` §3.5.1e |
| 10 | 代理 | **受限** | 需对象内转发到另一对象的方法 → **撞事实 A**。只能转发到全局函数 |
| 11 | 组合 | **可实现（已实测落地）** | 节点统一成 map（叶/枝同类型 = 「统一」的物质基础）+ 访问器写成自由函数（替方法）+ `has(n,"children")` 做叶/枝判别（替虚函数表）。**判别要用结构判据而不是 `n["kind"]` 自报标签** —— 没有类型检查，标签会骗人且编译器不拦。完整实现见 `test/test_composite.eko`，含 6 个聚合器共享同一棵树、引用语义导致的树间别名、以及手写递归深拷贝 |
| 12 | 桥接 | **受限** | 两个维度用两个 map + 一个分派函数。无方法绑定，耦合是约定而非结构 |
| 13 | 策略 | **可实现（降级）** | **只能用字符串/数值标签**。实测 `apply("add",2,3)`→5、`("mul",…)`→6、未知→0。**无类型检查、无重构支持** |
| 14 | 模板方法 | **写不了** | 需继承 + 方法覆盖 → **同时撞事实 A 和 B** |
| 15 | 观察者 | **写不了** | 核心是「传行为对象」→ **撞事实 C**。map 只能传数据，传不了行为 |
| 16 | 状态 | **可实现（非降级）** ⬆ | **状态各自带行为了。** `class Red { func Fire(self, e) {...} }`，`fire(ctx,e)` 一个入口按接收者**运行期类型**分派，加状态只要加一个类（`fire` 不用动）。前八部分的降级版（字符串状态 + 手写 switch）仍在同一个文件里做对照。守卫条件**仍进不了迁移表**（无一等函数 = 事实 C）。证明：`test/test_state_machine.eko` §9 + [17 步文档](17-methods-and-dynamic-dispatch.md) |
| 17 | 访问者 | **写不了** | 双分派需「元素 × 访问者」两个维度都传函数 → **撞事实 C** |
| 18 | 命令 | **写不了** | 命令对象必须是可传的值 → **撞事实 C** |
| 19 | 迭代器 | **受限** | 只能按下标 `for i := range`，**无法自定义迭代行为**。等价于 Go 的下标循环，不是 GoF 迭代器 |
| 20 | 责任链 | **受限** | 链可用 map/数组表达，但**「链节点带处理函数」需方法** → 撞事实 A |
| 21 | 中介者 | **受限** | 中介者可以是全局函数，但**中介者需调用各同事方法** → 撞事实 A，退化为全局函数直接调用 |
| 22 | 备忘录 | **可实现** | 存快照 map。`copy`/`clone` 需浅拷贝手工写 |
| 23 | 解释器 | **在用** | VM 后端本身就是（见 1.1）|

> **⚠️ 上表里这几行的阻塞理由已失效，但判定本身是过期的，不是已升级的**：
>
> | 模式 | 原判定的理由 | 现状 |
> |---|---|---|
> | 7 装饰器 / 15 观察者 / 17 访问者 / 18 命令 | 撞**事实 C**（无一等函数）| 理由**仍然成立**，与本轮无关 |
> | 10 代理 / 20 责任链 / 21 中介者 | 撞**事实 A**（无方法）| **理由已失效**（方法有了），但**未实测**，评级保持原样 |
> | 5 原型 / 12 桥接 | 撞**事实 B**（无继承）| **理由仍成立** —— `class` 有了，但继承没有 |
> | 14 模板方法 | 需继承 + 方法覆盖 | 覆盖有了，**继承还是没有** → 仍然写不了 |
>
> 换句话说：P1（方法）解锁了「**链节点带行为**」这一类需求，
> 而 10 / 20 / 21 恰好都属于这一类。**但「解锁」不等于「已证明」** ——
> 上面三行的评级是在 2026-09-29 探测出来的，本轮**一次都没重测**。
> 要改评级得按 §3.5.1 的规矩重新探测，不能靠「现在应该能行」推断。

### 3.5.3 结论：按档位分
**实测可实现：8 个** — 单例、工厂方法、**建造者**、适配器、外观、享元、组合、备忘录、解释器。
其中单例、建造者、享元**有完整可运行实现**
（`test_singleton.eko` / `test_builder_pattern.eko` / `test_flyweight.eko`），
不是纸面判定。**且「单例 = 可实现」这个判定本身有独立证明**
（`test_object_identity.eko` §6，用事实 D 的 P3 判身份，不靠计数器涨没涨）。

**降级可实现（能跑，但失去模式的核心收益）：6 个**（原为 7 个）
— 抽象工厂、原型、桥接、**策略**、责任链、中介者。
**状态于 2026-09-30 晚移出本档**（升级为非降级，见 §3.5.2 第 16 行）。

**写不了：6 个** — 模板方法、观察者、**装饰器**、访问者、命令、代理的方法绑定部分。
> 模板方法虽然现在有了「方法覆盖」，但仍然缺**继承**，所以留在本档。

> 「降级」的代价要说明白：策略还能跑，但**退化成标签分派** ——
> 拼错策略名不会编译报错，只会落到 `nil` 或默认分支 ——
> **重构工具帮不上、类型检查帮不上、错误推迟到运行时**。
> 这就是为什么「能实现」和「值得用」是两件事。
> **状态原本也在这一档**，它的问题是同一类的（拼错状态名只能落 `default`），
> 只不过方法一补上，代价就直接消失了 —— 对照表见
> [17 步文档](17-methods-and-dynamic-dispatch.md) §10。

### 3.5.4 优化路径：解锁顺序

> **本节的 P0–P4 是基于实测得出的建议，不是项目既定路线图。**
> 路线图未覆盖本节内容。合并两条前端（`Compiler` 不读 AST 是**原设计**，
> 见路线图第 31 行与 `02-ast-parsing.md`）是**尚未立项**的工作。
>
> **实测发现：P0 不能直接开始。** AST 缺 channel 收发节点，
> 且 `TryStmt`/`DeferStmt` 是「AST 虚高」节点（AST 能表达但 VM 编译不了）。
> 前置清单见 [`docs/tech/12-ast-expressiveness.md`](12-ast-expressiveness.md)。

按「解锁的模式数 ÷ 改动量」排，**不要一次全做**：

| 优先级 | 改动 | 解锁 | 依据 |
|-------|------|------|------|
| **P0** | **一等函数值**（`func` 可作表达式、函数名可作值）| 装饰器、观察者、命令、访问者 **+ 让策略从标签升级为对象** | 独立缺口，不依赖 P1/P2 |
| **P1** | ~~**方法（receiver 语法）**~~ ✅ **已完成 2026-09-30 晚** | 代理、责任链、中介者 **+ 状态从「降级」升为「非降级」** | [17 步文档](17-methods-and-dynamic-dispatch.md)。**注意实现形态与原设想不同**：没有加 `func (p T) M()`，而是在既有 `class` 里声明、`self` 作普通首形参。原表标的「独立缺口」成立（不依赖 P0/P2），但 10/20/21 三个模式**未实测** |
| **P2** | **继承 / `extends` / `interface`** | 抽象工厂、桥接降级解除；模板方法**仍需 P1** | **必须排在 P1 之后** |
| **P3** | **迭代器协议** | 迭代器（现只能下标循环）| 可独立做 |
| **P4** | 修 `struct` 字段初始化 | 不解锁新模式，是**修正文档失真** | 见下 |

**两条必须说清的依赖关系**：

- **模板方法 = P1 + P2，两者缺一不可。** 单独做继承没有方法可覆盖。
- **观察者/装饰器/命令/访问者全部只依赖 P0。** 若只想解锁一批模式，P0 性价比最高。

**关于 P0 与既有 VM 缺陷的关系**（易被误解，此处钉死）：
之前查过的 upvalue 初始化 bug（`Compiler.hpp:331-333` 误发 `OP_LOAD_LOCAL`）
是**内存模型**问题；一等函数值是**类型系统**问题。
但两者**是叠加的**：即使 upvalue 全修好，**语法层面仍不允许把闭包当值返回** ——
实测 `return func() {...}` → `错误 [3:14]: unexpected token '(' at statement level`。
VM 目前只支持 `test_closure.eko` 那种**立即调用**形态（内层函数不能逃逸其声明函数体）。
所以 P0 要动的是**语法 + 类型系统 + 调用点分派**，不是 GC，也不是 op 码表。

**关于 P4（与解锁无关，但必须做）**：
规格表第 330 行声称支持「`struct`、`new`、指针 `&`/`*`」，
而实测 `new Point()` 后 `p.x` 读到 **0** 而非声明值；
`test_go_features.eko:20` 的注释是「struct **暂不可用**」，改用 `p := {"x": 10}` 代替。
**全仓库没有一个测试文件真的用 struct。**
这不是解锁新模式，是让文档不再说谎 —— 优先级低但**不能不做**，
否则使用者会照规格写出跑不通的代码。

### 3.5.5 复跑方式

每个判定都可用一次性探针复现（跑完即删）：

```powershell
$enc = New-Object System.Text.UTF8Encoding $false   # 注意：不能用 Set-Content，会加 BOM
function W($p,$s){ [System.IO.File]::WriteAllText((Join-Path (Get-Location) $p), $s, $enc) }

# 事实 C：无一等函数值
W 'test\_x.eko' "var add = func(a, b) { return a + b }"
cmd /c "interpreter\ekoc.exe --no-cache test\_x.eko"     # 预期错误 [2:16]

# 事实 B：class/interface 是空壳
W 'test\_x.eko' "interface Shape { area() int }`nvar s = new Shape()"
cmd /c "interpreter\ekoc.exe --no-cache test\_x.eko"     # 预期错误 Variable 'Shape' not declared

# 事实 A1：无 receiver 语法（方法本身已实现，见 A2）
W 'test\_x.eko' "func (p Point) get() int { return p.x }"
cmd /c "interpreter\ekoc.exe --no-cache test\_x.eko"     # 预期错误 Expected function name

# 事实 A2 的反面：方法**已经**能用（2026-09-30 晚，这条现在应通过）
W 'test\_x.eko' "class P {`n  func G(self) { return self[`"v`"] }`n}`np := { `"v`": 42 }`nprint(p.G())"
cmd /c "interpreter\ekoc.exe --no-cache test\_x.eko"     # 预期输出 42
```

### 3.5.6 已落地的模式实现

| 模式 | 测试文件 | 说明 |
|---|---|---|
| **状态** | `test/test_state_machine.eko` | 信号灯 + 订单两个状态机，含守卫与「穷举全部合法/非法迁移」。**100 行输出 = 前八部分降级版（字符串状态 + 手写 switch）+ 第九部分方法版（类即状态 + `fire` 统一入口）同一批事件跑两遍对照**。方法版**非降级**。见 [17 步文档](17-methods-and-dynamic-dispatch.md) 与 [16 步文档](16-state-pattern-and-map-key-defect.md) |
| **组合** | `test/test_composite.eko` | 完整实现（**非降级** —— 客户端对叶/枝零分支这一核心收益真的拿到了）。6 个聚合器（totalSize / nodeCount / height / render / maxLeaf / leafOnlyCount）共享同一棵树；第 3 节证明 `has()` 是结构判据、`kind` 是会骗人的自报标签；第 4–5 节是 eko 特有的坑：map 是引用语义，两棵树会共享同一个节点，深拷贝必须手写且必须递归 |

> 状态模式是本语言目前**落地最完整**的一个模式，也是唯一一个把
> 「迁移表的数据化收益」真正兑现出来的。
> 写它的时候顺带撞出并修掉了「map 用变量做 key 返回 nil」这个挡路缺陷
> （见 [16 步文档](16-state-pattern-and-map-key-defect.md) §3），
> 后来补方法时又撞出 3 个语义分析缺陷 + 3 个实现缺陷
> （见 [17 步文档](17-methods-and-dynamic-dispatch.md) §6 / §7）。
>
> 顺带一个仍然成立的方法论教训：**降级版的价值是当反面教材**。
> 降级版和降级版写在一起，方法版的收益才是**看得见**的 ——
> 「加一个状态只改一个地方」这句话，靠对比才成立，光靠声称没人会信。

---

## 4. 汇总表

| # | 模式 | 位置 | 状态 |
|---|------|------|------|
| 1 | 解释器 | `Compiler.hpp` + `VMOptimized.hpp` | 在用（VM 后端主干）|
| 2 | 简单工厂 + 策略 | `VMBase.hpp` / `main.cpp:68` | 在用（实为顶层二选一）|
| 3 | 单例 ×4 | `Scheduler` / `NetPoller` / `TypeRegistry` / `LexerConfig` | 在用 |
| 4 | 标记-清除 | `GC.hpp` | 在用（native 侧无）|
| 5 | 显式状态机 | `Task.hpp:38` | 在用 |
| 6 | 单态内联缓存 | `InlineCache.hpp:13` | 在用 |
| 7 | 建造者 | `ir_builder.hpp` | 在用 |
| 8 | 组合/注册表 | `Generic.hpp:26` | 在用（全项目唯一可插拔行为处）|
| 9 | 解释器（第二遍）| `SemanticAnalyzer.hpp` | 在用 |
| — | **访客** | `ast.hpp:12-22` | **死代码**（32 个空 override）|
| — | **影子实现** | `vm/VM.hpp` | **不可达但需双改** |
| — | 策略对象 / 观察者 / 命令对象 | — | **缺席**（见第 3 节）|

> 上表说的是 **C++ 实现里**用到了哪些模式。
> 「eko 语言本身能否写出 GoF 23 模式」是另一个问题，
> 判定见 **第 3.5 节**（实测：8 个可实现 / 7 个降级 / 6 个写不了）。

---

## 5. 复跑方式

本文所有数字都可用下面几条命令复现（PowerShell，注意 `Select-Object -First`
会中途掐断管道并静默产生坏二进制，**不要在编译命令里用**）：

```powershell
# 访客是死代码：32 个 override 全空
Select-String -Path interpreter\ast\ast.hpp -Pattern 'override \{\}' | Measure-Object

# 两个后端的遍历方式分歧
Select-String -Path interpreter\backends\NativeBackend.hpp -Pattern 'dynamic_cast<const ast::' | Measure-Object
Select-String -Path interpreter\compiler\Compiler.hpp        -Pattern 'dynamic_cast<const ast::' | Measure-Object

# VM 影子实现
Select-String -Path interpreter\Interpreter.hpp -Pattern 'use_optimized_vm = true'
```
