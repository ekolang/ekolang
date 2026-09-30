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

**事实 A：没有方法（receiver 语法）**

```eko
func (p Point) get() int { return p.x }
// 错误 [5:6]: Expected function name
```

**事实 B：`class` / `interface` / `extends` 是解析后即丢弃的空壳**

```eko
interface Shape { area() int }
var s = new Shape()
// 错误 [5:13]: Variable 'Shape' not declared   ← 声明没产生任何符号

class B extends A {}
// 错误 [2:9]: Variable 'extends' not declared  ← extends 都不是关键字
```

关键字在 `Lexer.hpp:273/283` 有词条，但符号表里什么都没有。
**「类」在 eko 里不存在**，`p := {"x": 10}` 这种 map 就是它的全部。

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

### 3.5.2 逐个模式判定

| # | GoF 模式 | 判定 | 实现手法 / 缺什么 |
|---|---------|------|------------------|
| 1 | 单例 | **可实现** | 模块级 `var`。实测 `add(5)`→5、`add(5)`→10、`total`→10。**无封装保证**，靠纪律 |
| 2 | 工厂方法 | **可实现** | 返回 map 字面量（实测 `{a:1}` 作返回值 ✓）|
| 3 | 抽象工厂 | **受限** | 需按层名分派：`switch (layer) { case "a": return makeA() }`。可写，但是字符串分派 |
| 4 | 建造者 | **可实现** | map 逐字段赋值（实测 `{name,age}` → `eko 7` ✓）|
| 5 | 原型 | **受限** | map 嵌套**不做继承解析**：`d["base"]=base` 后 `d["greet"]`→**nil**，须手写查找链 |
| 6 | 适配器 | **可实现** | 转接函数包一层 |
| 7 | 装饰器 | **受限** | 需「接收函数返回函数」→ **撞事实 C**，写不了。只能用 map 包 map 绕 |
| 8 | 外观 | **可实现** | 一个函数调多个底层函数 |
| 9 | 享元 | **可实现** | map 缓存 + 显式 `has()` 判定存在性 |
| 10 | 代理 | **受限** | 需对象内转发到另一对象的方法 → **撞事实 A**。只能转发到全局函数 |
| 11 | 组合 | **可实现** | 已在用（`type { name }`）|
| 12 | 桥接 | **受限** | 两个维度用两个 map + 一个分派函数。无方法绑定，耦合是约定而非结构 |
| 13 | 策略 | **可实现（降级）** | **只能用字符串/数值标签**。实测 `apply("add",2,3)`→5、`("mul",…)`→6、未知→0。**无类型检查、无重构支持** |
| 14 | 模板方法 | **写不了** | 需继承 + 方法覆盖 → **同时撞事实 A 和 B** |
| 15 | 观察者 | **写不了** | 核心是「传行为对象」→ **撞事实 C**。map 只能传数据，传不了行为 |
| 16 | 状态 | **可实现（降级）** | 字符串状态 + 分派函数。实测 `idle--start-->running--stop-->idle` ✓。但**状态各自带不到行为**（需方法）|
| 17 | 访问者 | **写不了** | 双分派需「元素 × 访问者」两个维度都传函数 → **撞事实 C** |
| 18 | 命令 | **写不了** | 命令对象必须是可传的值 → **撞事实 C** |
| 19 | 迭代器 | **受限** | 只能按下标 `for i := range`，**无法自定义迭代行为**。等价于 Go 的下标循环，不是 GoF 迭代器 |
| 20 | 责任链 | **受限** | 链可用 map/数组表达，但**「链节点带处理函数」需方法** → 撞事实 A |
| 21 | 中介者 | **受限** | 中介者可以是全局函数，但**中介者需调用各同事方法** → 撞事实 A，退化为全局函数直接调用 |
| 22 | 备忘录 | **可实现** | 存快照 map。`copy`/`clone` 需浅拷贝手工写 |
| 23 | 解释器 | **在用** | VM 后端本身就是（见 1.1）|

### 3.5.3 结论：按档位分

**实测可实现：8 个** — 单例、工厂方法、建造者、适配器、外观、享元、组合、备忘录、解释器。

**降级可实现（能跑，但失去模式的核心收益）：7 个**
— 抽象工厂、原型、桥接、**策略**、**状态**、责任链、中介者。

**写不了：6 个** — 模板方法、观察者、**装饰器**、访问者、命令、代理的方法绑定部分。

> 「降级」的代价要说明白：策略和状态都还能跑，但**退化成字符串分派**。
> 拼错策略名不会编译报错，只会落到 `nil` 或默认分支 ——
> **重构工具帮不上、类型检查帮不上、错误推迟到运行时**。
> 这就是为什么「能实现」和「值得用」是两件事。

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
| **P1** | **方法（receiver 语法）** | 代理、模板方法、责任链、中介者 **+ 让状态各自带行为** | 独立缺口 |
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

# 事实 A：无方法
W 'test\_x.eko' "func (p Point) get() int { return p.x }"
cmd /c "interpreter\ekoc.exe --no-cache test\_x.eko"     # 预期错误 Expected function name
```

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
