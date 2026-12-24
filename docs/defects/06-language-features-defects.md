# 06 — 语言特性与标准库设计缺陷报告

> 日期：2026-10-11
> 分析范围：`interpreter/core/Builtins.hpp`、`interpreter/core/Prelude.hpp`、`interpreter/runtime/`（Scheduler/Task/NetPoller/Hook/Syscall）、`examples/`、`test/`、`docs/tech/`
> 对照：Rust 标准库（所有权/生命周期/trait/迭代器）、C# Roslyn（LINQ/异步/模式匹配）
> 说明：Rust/C# 对照源码路径（`D:\projects\sources\...`）在本机不存在，对照分析基于公开语言知识。

---

## 一、高严重度缺陷

### H1. 无一等函数值（函数名不是值）

**严重程度：高**

**位置：** `test/test_closure.eko:4`、`test/test_state_machine.eko:103`、`docs/tech/11-design-patterns.md` 事实 C

**问题描述：**

```eko
var add = func(a, b) { return a + b }   // ❌ Variable 'a' not declared
ops["add"] = add                          // ❌ Variable 'add' not declared
```

`func` 只能出现在声明位置，函数名不是值。闭包不能逃逸其声明函数体（`return func(){...}` 报语法错误）。这直接导致：
- 装饰器、观察者、命令、访问者四个 GoF 模式**完全无法实现**
- 策略模式退化为字符串标签分派
- 工厂方法注册表只能存函数名字符串，加一种产品要改两个地方
- 守卫条件无法数据化（表里只能放字符串，放不了谓词）

**改进建议：** 让 `func` 可作为表达式（函数字面量），函数名可作为值传递。这是 P0 优先级，解锁 4+ 个设计模式。

---

### H2. 无继承 / interface / extends

**严重程度：高**

**位置：** `test/test_state_machine.eko:261`、`docs/tech/11-design-patterns.md` 事实 B2

**问题描述：**

```eko
interface Shape { area() int }   // ❌ Variable 'Shape' not declared
class B extends A {}            // ❌ Variable 'extends' not declared
```

`interface` / `extends` 是空壳，`extends` 甚至不是关键字。`class` 已能造实例、挂方法，但**没有继承就没有多态基类**。模板方法、抽象工厂、桥接等模式无法实现。方法分派只能按运行期类型查表，无法形成类型层次。

**改进建议：** 实现 `extends` 关键字 + 继承链 + `interface` 类型检查。

---

### H3. 无 select 语句（channel 多路等待）

**严重程度：高**

**位置：** `test/test_channels.eko`、`docs/tech/13-syntax-coverage-and-defects.md` §10

**问题描述：**

```eko
select {
  case v := <-ch: print(v)
  case <-timeout: print("timeout")
}
// ❌ unexpected token 'select' at statement level
```

`OP_SELECT` 占号存在但从未实现，AST 也无对应节点。channel 只能单路等待，无法实现超时、多路复用等常见并发模式。

**改进建议：** 实现 `select` 语句，支持 channel 多路等待 + 超时分支。

---

### H4. 无数据竞争检测 / 同步原语

**严重程度：高**

**位置：** `interpreter/runtime/Scheduler.hpp:43`、`interpreter/runtime/Task.hpp:153`

**问题描述：**

```cpp
// Scheduler.hpp:43
// 注意：eko 目前没有数据竞争检测，这里与 Go 一样需要用户自行同步。
```

协程共享全局变量表（`Program::globals`），但语言层面**没有任何同步机制**：
- 无 `sync.Once` / `Mutex` / `WaitGroup` / `atomic`
- 无 channel 之外的安全通信方式
- `wake_ticket` 用 `atomic` 仅为消 UB，不提供语义保证
- 单例懒加载有竞态（`if (_cfg == nil)` 与 `_cfg = {...}` 之间不是原子的）

**改进建议：** 至少提供 `sync.Once` 和 `sync.Mutex`；长期应考虑编译期竞争检测或运行时 race detector。

---

### H5. 无字符串处理库

**严重程度：高**

**位置：** `interpreter/core/Builtins.hpp`、`interpreter/core/Prelude.hpp`

**问题描述：**

标准库（Builtins + Prelude）提供的全部功能：

| 类别 | 函数 |
|------|------|
| 基础 | `len` `has` `append` `make` `panic` `recover` `new` `delete` `cap` |
| 类型转换 | `int` `float64` `string` `print` |
| 网络 | `listen` `dial` `accept` `recv` `send` `close` |
| 协程 | `port` `yield` `tasks` |
| 数学（libm） | `sqrt` `exp` `ln` `log2` `log10` `sin` `cos` `tan` `asin` `acos` `atan` `sinh` `cosh` `tanh` `cbrt` `pow` `atan2` `hypot` `fmod` |
| Prelude（源码注入） | `abs` `min` `max` `clamp` `sign` `floor` `ceil` `trunc` `round` |

**完全缺失：** `split` / `join` / `replace` / `trim` / `contains` / `indexOf` / `substring` / `toUpperCase` / `toLowerCase` / `startsWith` / `endsWith` / `format` / `parseInt` / `parseFloat`。

字符串只能用 `+` 拼接，无法做任何处理。`test_state_machine.eko` 里拼字符串 key 是 workaround。

**改进建议：** 补充字符串处理函数到 Prelude 或内建表。

---

### H6. 无集合操作（filter/map/reduce）

**严重程度：高**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

没有 `filter` / `map` / `reduce` / `forEach` / `find` / `some` / `every` 等高阶集合操作。所有集合处理必须手写 `for` 循环 + `if` 判断 + `append`。这是表达式导向编程的基础设施，缺失导致代码冗长且易错。

**改进建议：** 提供 `filter` / `map` / `reduce` 等函数式集合操作。

---

### H7. 无排序

**严重程度：高**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

没有 `sort` 函数。无法对数组排序，无法自定义比较器。这是几乎所有实用程序都需要的基础功能。

**改进建议：** 提供 `sort` 函数，支持自定义比较函数（依赖 H1 一等函数值）。

---

### H8. 无错误处理机制（无 error 类型 / Result）

**严重程度：高**

**位置：** `interpreter/core/Builtins.hpp`、`docs/语言技术文档.md` §4.2

**问题描述：**

- `try/catch` 未实现（遵循 Go 语义，但 Go 有 `error` 返回值）
- `recover()` 不可用（`panic_value` 从未被赋值）
- 没有 `error` 类型，函数无法返回错误
- 类型转换失败静默返回 0（`int("abc")` → 0，不报错）
- 除零返回 0（已修复为 panic，但非数值除数仍静默返回 0）

```eko
n := int("abc")   // 0，不报错
print(n + 1)      // 1，用户以为转换成功了
```

**改进建议：** 引入 `error` 类型 + 多返回值 `(value, error)` 模式；或提供 `Result<T>` 泛型。

---

### H9. 无文件 I/O

**严重程度：高**

**位置：** `interpreter/core/Builtins.hpp:24`、`docs/语言技术文档.md` §4.2 IO 行

**问题描述：**

```
read / write / log 未实现
```

词法器有 `READ` `WRITE` `CLEAR` `PROMPT` `LOG` 关键字，但 VM 侧从未实现。`input` 只有语句形态且仅限 VM，表达式形态 `var s = input()` 两侧都不支持。

**改进建议：** 实现 `read` / `write` / `open` / `close` 文件 I/O 函数。

---

### H10. 无深拷贝 / 浅拷贝串值

**严重程度：高**

**位置：** `test/test_composite.eko:192`、`docs/tech/13-syntax-coverage-and-defects.md` §11.3/§11.4

**问题描述：**

```eko
func cp(x) { return {"t": x["t"]} }   // 浅拷贝
b := mk()
p := cp(b)
var alias = b["t"]
alias[0] = 99
print(b["t"], p["t"])     // 两个都是 [99, 2] —— p 这个"快照"被改了
```

`append` 不展开、不拷贝，只做「加一个元素」。语言里**没有任何办法复制一个数组**。浅拷贝串值是真实可达的，不是理论问题。备忘录、建造者等需要快照的模式只能浅拷贝，容器字段必然共享。

**改进建议：** 提供 `copy()` / `clone()` 内建函数，或实现深拷贝语义。

---

## 二、中严重度缺陷

### M1. 无泛型 / 类型系统极弱

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp:67-82`、`docs/tech/13-syntax-coverage-and-defects.md` §12

**问题描述：**

```eko
func add(a int, b int) int { }   // ❌ Variable 'int' not declared
make([]int, 3)                    // ❌ unexpected token ','
make(map[string]int)              // ❌ Variable 'map' not declared
make(chan int, 2)                // ✅ 全语言唯一一处类型语法
```

函数签名没有类型标注，`[]T` / `map[K]V` 都不支持。唯一的 `chan T` 里那个 `T` **运行期被完全忽略**：

```eko
ch := make(chan int, 2)
ch <- "hello"    // 跑得通
ch <- [1, 2, 3]  // 跑得通
ch <- 3.5        // 跑得通
```

类型名和内置函数是两件事，但曾共用一张表导致 `bool(1)` 不能用而 `int(1.9)` 能用。

**改进建议：** 引入泛型语法 `[]T` / `map[K]V`，函数签名支持类型标注。

---

### M2. 无方法重载

**严重程度：中**

**位置：** `docs/tech/17-methods-and-dynamic-dispatch.md` §8

**问题描述：**

`add(a)` 和 `add(a,b)` 不能共存。无静态类型，判定不出该选哪个。

**改进建议：** 依赖 M1 类型系统，或提供运行时 arity 分派机制。

---

### M3. 无 label / break label

**严重程度：中**

**位置：** `docs/tech/12-ast-expressiveness.md` §4.4

**问题描述：**

```eko
outer: for { ... break outer }
// ❌ Variable 'outer' not declared
```

不支持标签跳转，多层循环嵌套时只能用标志位或重构。

**改进建议：** 实现 `label:` + `break label` / `continue label`。

---

### M4. 无匿名函数字面量

**严重程度：中**

**位置：** `test/test_closure.eko`、`docs/tech/11-design-patterns.md` 事实 C

**问题描述：**

```eko
var f = func() { print("hi") }   // ❌ 语法错误
```

不支持匿名函数字面量，无法内联定义回调。

**改进建议：** 依赖 H1 一等函数值。

---

### M5. 无常量（const 语义不明）

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp`、`docs/语言技术文档.md` §4.2

**问题描述：**

`CONST` 在 TokenKind 中存在，但 `const` 关键字的语义不明。无法定义编译期常量。

**改进建议：** 明确 `const` 语义，支持编译期常量。

---

### M6. 无枚举

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

不支持枚举类型。状态、类型标签等只能用字符串，拼错不报错。

**改进建议：** 实现枚举类型 + 穷尽性检查。

---

### M7. 无包/模块系统

**严重程度：中**

**位置：** `docs/语言技术文档.md` §4.6

**问题描述：**

`import` 是源码展开（`preprocessImports()` 把 `import` 展开成源码），不是真正的模块系统。没有命名空间、没有版本管理、没有依赖管理。

**改进建议：** 实现真正的模块系统，支持命名空间隔离。

---

### M8. 无反射

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

没有 `reflect` 包，无法运行时检查类型、遍历字段、动态调用方法。

**改进建议：** 提供基本的反射能力（类型查询、字段遍历）。

---

### M9. 无序列化

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

没有 `marshal` / `unmarshal` / `serialize` / `deserialize`。无法将 map/数组序列化为 JSON 或其他格式。

**改进建议：** 提供 JSON 序列化支持。

---

### M10. 无时间/日期

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

没有 `time` 包，无法获取当前时间、格式化日期、计算时间差。

**改进建议：** 提供基本的时间函数。

---

### M11. 无随机数

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

没有 `rand` 包，无法生成随机数。

**改进建议：** 提供 `rand` 函数。

---

### M12. 无单元测试框架

**严重程度：中**

**位置：** `test/` 目录结构

**问题描述：**

测试只有 `.expected` 文件对比（`run_all_expected.py`）和差分测试（`native_diff.py`）。没有断言库、没有测试覆盖率报告、没有 mock 支持。

**改进建议：** 提供 `assert` 函数 + 测试框架。

---

### M13. 无迭代器协议

**严重程度：中**

**位置：** `test/test_state_machine.eko:61`、`docs/tech/11-design-patterns.md` 第 19 行

**问题描述：**

```eko
// map 没有稳定的遍历顺序（哈希表），所以不能靠 for range 遍历 map
var STATES = ["red", "green", "yellow"]   // 只能这样
```

只能按下标 `for i := range`，无法自定义迭代行为。等价于 Go 的下标循环，不是 GoF 迭代器。

**改进建议：** 实现迭代器协议，支持自定义迭代行为。

---

### M14. 无运算符重载

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

无法自定义类型的运算符行为。`+` 对字符串是拼接，对数组是拼接，无法自定义。

**改进建议：** 依赖 M1 类型系统，或提供运算符重载机制。

---

### M15. 无多行字符串 / 原始字符串

**严重程度：中**

**位置：** `test/test_range_map.eko:19`

**问题描述：**

不支持多行字符串（``` ``` ```）或原始字符串（` ` `）。字符串只能单行，含换行符必须用 `\n` 转义。

**改进建议：** 支持多行字符串和原始字符串。

---

### M16. 无字符类型

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

只有字符串，没有字符类型。`len("a")` 返回 1（字节长度），不是 Unicode 码点数。

**改进建议：** 提供字符类型或至少提供 Unicode 码点遍历。

---

### M17. 无元组类型

**严重程度：中**

**位置：** `test/test_multi_return.eko`、`docs/语言技术文档.md` §7.6

**问题描述：**

多返回值是数组，不是元组。`return 1, 2` 返回 `[1, 2]`，类型不安全。

**改进建议：** 提供元组类型或依赖 M1 泛型。

---

### M18. 无结构体标签（field tag）

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

`struct` 是空壳，即使实现了也没有 field tag 机制，无法指定序列化名称、验证规则等元数据。

**改进建议：** 依赖 M9 序列化，提供 field tag 支持。

---

### M19. 无接口实现检查

**严重程度：中**

**位置：** `docs/tech/11-design-patterns.md` 事实 B2

**问题描述：**

`interface` 是空壳，即使实现了也没有 compile-time interface check。无法在编译期检查类型是否满足接口。

**改进建议：** 依赖 H2 继承/interface。

---

### M20. 无类型别名

**严重程度：中**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

`TYPE` 在 TokenKind 中存在，但 `type` 关键字的语义不明。无法定义类型别名。

**改进建议：** 明确 `type` 语义，支持类型别名。

---

## 三、低严重度缺陷

### L1. cap() 恒等于 len()

**严重程度：低**

**位置：** `test/test_cap_semantics.eko`、`docs/语言技术文档.md` §4.2

**问题描述：**

`cap(x)` 恒等于 `len(x)`，它是 `len` 的别名、不是容量。编译器把 `cap` 直接编成 `OP_LEN`。推论：扩容后看不到预留容量；切片的 `cap` 是切片自身长度而不是原数组剩余容量（与 Go 不同）。

**改进建议：** 实现真正的容量语义，或从规格中删除 `cap`。

---

### L2. for range 语义与 Go 相反

**严重程度：低**

**位置：** `test/test_range_map.eko:28`、`docs/语言技术文档.md` §4.2

**问题描述：**

```eko
for x := range m { print(x) }   // 给的是值，不是键
for k, v := range m { ... }     // 双变量给 (键, 值)
```

Go 的 `for v := range m` 给的是键。eko 给的是值，与 Go 相反。虽然与 eko 自己的切片行为一致，但容易让 Go 用户混淆。

**改进建议：** 文档明确说明，或考虑与 Go 对齐。

---

### L3. 内建函数静默覆盖用户函数

**严重程度：低**

**位置：** `docs/tech/13-syntax-coverage-and-defects.md` §11.1

**问题描述：**

```eko
func port(b, v) { b["port"] = v  return b }
var r = port({}, 1)
print(r)        // 输出 -1，不是 {port: 1}
```

用户 `func` 声明的名字若与内建重名，**内建优先**，无报错、无警告。症状是「函数被调用了，但返回了莫名其妙的东西」。

**改进建议：** 声明时直接报错（`函数名 'port' 与内建冲突`）。

---

### L4. 嵌套下标赋值不是合法语法

**严重程度：低**

**位置：** `docs/tech/13-syntax-coverage-and-defects.md` §11.2

**问题描述：**

```eko
t["tags"][0] = 99      // ❌ 语法错误：unexpected token ']'
```

链式下标赋值（写深层字段）根本无法表达。合法写法只有先接一个中间变量。

**改进建议：** 支持链式下标赋值。

---

### L5. switch/if 条件必须带括号

**严重程度：低**

**位置：** `test/test_state_machine.eko:123`、`docs/tech/13-syntax-coverage-and-defects.md` §3.2

**问题描述：**

```eko
switch (x) { ... }    // ✅
switch x { ... }      // ❌ unexpected token 'case' at statement level
```

与 Go 不一致（Go 不需要括号）。虽然 `if`/`while` 的括号是可选的，但 `switch` 必须带括号。

**改进建议：** 统一为可选括号。

---

### L6. 无表达式导向

**严重程度：低**

**位置：** `test/test_state_machine.eko` 整体风格

**问题描述：**

语句和表达式界限模糊。`if` 是语句不是表达式，无法 `var x = if (a) { 1 } else { 2 }`。没有三元运算符的替代（虽然有 `? :`，但不能用于语句）。

**改进建议：** 考虑引入表达式导向的 `if` / `switch`。

---

### L7. 无模式匹配

**严重程度：低**

**位置：** `test/test_state_machine.eko:123`

**问题描述：**

`switch` 只能匹配值，不能解构。C# 的 `switch` 表达式支持模式匹配（`case int i when i > 0:`），eko 不支持。

**改进建议：** 实现模式匹配。

---

### L8. 无管道操作符

**严重程度：低**

**位置：** `test/test_state_machine.eko:634`

**问题描述：**

无法链式处理。建造者模式只能用嵌套调用 `build(host(setPort(...)))`，不能用 `newServer() | setPort(5432) | host("db.internal")`。

**改进建议：** 提供管道操作符 `|>` 或类似机制。

---

### L9. 无协程局部存储

**严重程度：低**

**位置：** `interpreter/runtime/Scheduler.hpp:44`

**问题描述：**

只有全局变量，没有协程局部存储。无法实现请求级别的上下文传递。

**改进建议：** 提供 context 机制或协程局部存储。

---

### L10. 无 context（协程取消）

**严重程度：低**

**位置：** `interpreter/runtime/Scheduler.hpp`

**问题描述：**

无法取消协程。`go` 启动后只能等它自然结束或阻塞超时。

**改进建议：** 提供 context 机制，支持协程取消。

---

### L11. 无原子操作

**严重程度：低**

**位置：** `interpreter/runtime/Task.hpp:153`

**问题描述：**

`wake_ticket` 用 `atomic` 仅为消 UB，语言层面无原子操作。

**改进建议：** 提供 `atomic` 包。

---

### L12. 无互斥锁

**严重程度：低**

**位置：** `interpreter/runtime/Scheduler.hpp`

**问题描述：**

无 `Mutex`，无法保护临界区。

**改进建议：** 提供 `sync.Mutex`。

---

### L13. 无 WaitGroup

**严重程度：低**

**位置：** `interpreter/runtime/Scheduler.hpp:336`

**问题描述：**

只能 `waitAllDone()` 或 `join`，无法等待一组协程中的部分完成。

**改进建议：** 提供 `sync.WaitGroup`。

---

### L14. 无正则表达式

**严重程度：低**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

不支持正则表达式。

**改进建议：** 提供正则表达式支持。

---

### L15. 无 JSON 序列化

**严重程度：低**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

不支持 JSON 序列化/反序列化。

**改进建议：** 提供 JSON 支持。

---

### L16. 无单元测试框架

**严重程度：低**

**位置：** `test/` 目录结构

**问题描述：**

只有 `.expected` 文件对比，没有断言库。

**改进建议：** 提供 `assert` 函数。

---

### L17. 无包管理器

**严重程度：低**

**位置：** `docs/语言技术文档.md` §4.6

**问题描述：**

无依赖管理，无版本管理。

**改进建议：** 提供包管理器。

---

### L18. 无文档测试

**严重程度：低**

**位置：** `docs/` 目录结构

**问题描述：**

无文档测试（doctest），文档中的代码示例不会自动验证。

**改进建议：** 提供文档测试支持。

---

### L19. 无宏系统

**严重程度：低**

**位置：** `interpreter/core/Builtins.hpp`

**问题描述：**

无宏系统，无法元编程。

**改进建议：** 考虑提供宏系统。

---

### L20. 无零成本抽象

**严重程度：低**

**位置：** `interpreter/runtime/Task.hpp`

**问题描述：**

无零成本抽象，所有操作都有运行时开销。

**改进建议：** 长期目标，暂不建议优先。

---

## 四、并发模型缺陷

### C1. 长 CPU 循环独占线程

**严重程度：中**

**位置：** `interpreter/runtime/Scheduler.hpp:14`

**问题描述：**

```
// 差别在于 Go 的调度器在 runtime 内、能感知抢占；这里是「只在阻塞点和显式
// 调度点让出」，因此长 CPU 循环会独占一个线程。
```

无抢占式调度，长 CPU 循环会独占一个 OS 线程。`yieldCurrent()` 存在但需要用户手动插入。

**改进建议：** 在解释循环里加协作式让出点（如每 N 条指令检查一次）。

---

### C2. native 后端 go 是真线程

**严重程度：中**

**位置：** `docs/语言技术文档.md` §6.5

**问题描述：**

VM 是「可让出的任务」，阻塞 fd 不占线程；native 是「弹性池化的真线程」，阻塞调用仍然占住一条线程。两者语义**不等价但对源码不可见**。

**改进建议：** 把被调函数体改成可恢复的纤程（`ucontext` / Windows Fiber / C++20 协程）。

---

### C3. 无 CSP 模型

**严重程度：中**

**位置：** `interpreter/runtime/Scheduler.hpp`、`interpreter/runtime/NetPoller.hpp`

**问题描述：**

只有 channel，没有 CSP 的 `select`/`alt`。无法实现多路等待、超时、优先级等 CSP 常见模式。

**改进建议：** 实现 `select` 语句（依赖 H3）。

---

### C4. 无超时机制（channel 操作）

**严重程度：中**

**位置：** `interpreter/runtime/Scheduler.hpp:217`

**问题描述：**

`waitReadable` / `waitWritable` 有 `timeout_ms` 参数，但 channel 操作（`<-ch` / `ch <- v`）无超时。

**改进建议：** 提供带超时的 channel 操作或 `select` + `timeout` 模式。

---

### C5. 无协程局部存储

**严重程度：低**

**位置：** `interpreter/runtime/Scheduler.hpp:44`

**问题描述：**

只有全局变量，没有协程局部存储。

**改进建议：** 提供 context 机制。

---

### C6. 无 context（协程取消）

**严重程度：低**

**位置：** `interpreter/runtime/Scheduler.hpp`

**问题描述：**

无法取消协程。

**改进建议：** 提供 context 机制。

---

## 五、与 Rust/C# 对照

### Rust 有而 ekolang 没有的

| 特性 | Rust | ekolang | 影响 |
|------|------|---------|------|
| 所有权/生命周期 | ✅ 编译期检查 | ❌ 无 | 内存安全靠 GC，无编译期保证 |
| 借用检查 | ✅ | ❌ 无 | 无法防止悬垂引用 |
| trait 系统 | ✅ 静态分派 | ❌ 无 | 无多态抽象 |
| 模式匹配 | ✅ 穷尽性检查 | ❌ 只有值匹配 | 无法解构 |
| 迭代器 | ✅ 懒求值 | ❌ 只有下标循环 | 无法链式处理 |
| 泛型 | ✅ 单态化 | ❌ 无 | 无类型安全容器 |
| 错误处理 | ✅ Result/Option | ❌ 无 error 类型 | 错误静默传播 |
| 宏系统 | ✅ 声明式/过程式 | ❌ 无 | 无元编程 |
| 零成本抽象 | ✅ | ❌ 无 | 所有操作有运行时开销 |
| 线程安全 | ✅ Send/Sync | ❌ 无 | 无编译期竞争检测 |
| 文档测试 | ✅ doctest | ❌ 无 | 文档代码不验证 |
| 包管理器 | ✅ Cargo | ❌ 无 | 无依赖管理 |

### C# 有而 ekolang 没有的

| 特性 | C# | ekolang | 影响 |
|------|-----|---------|------|
| LINQ | ✅ 查询表达式 | ❌ 无 | 无法链式查询 |
| async/await | ✅ 异步 | ❌ 只有 go | 无异步编程 |
| 模式匹配 | ✅ switch 表达式 | ❌ 只有值匹配 | 无法解构 |
| 属性 | ✅ property | ❌ 只有 map | 无封装 |
| 事件 | ✅ event | ❌ 无 | 无发布-订阅 |
| 委托 | ✅ delegate | ❌ 无一等函数 | 无回调 |
| 泛型 | ✅ 约束 | ❌ 无 | 无类型安全 |
| 接口 | ✅ 显式实现 | ❌ 空壳 | 无多态 |
| 继承 | ✅ 单继承 | ❌ 无 | 无代码复用 |
| 运算符重载 | ✅ | ❌ 无 | 无自定义类型行为 |
| 扩展方法 | ✅ | ❌ 无 | 无后加方法 |
| 特性 | ✅ attribute | ❌ 无 | 无元数据 |
| 可空类型 | ✅ `?` | ❌ 无 | 无空安全 |
| 结构体 | ✅ 值类型 | ❌ 空壳 | 无值语义 |
| 枚举 | ✅ 穷尽性 | ❌ 无 | 无类型安全 |
| 命名空间 | ✅ | ❌ 源码展开 | 无隔离 |
| 程序集 | ✅ | ❌ 无 | 无模块化 |
| 反射 | ✅ | ❌ 无 | 无运行时检查 |
| 序列化 | ✅ | ❌ 无 | 无持久化 |
| TPL | ✅ Task/Parallel | ❌ 只有 go | 无并行计算 |
| 依赖注入 | ✅ 内置 | ❌ 无 | 无 IoC |

---

## 六、总结表格

| # | 缺陷 | 严重程度 | 类别 | 位置 |
|---|------|----------|------|------|
| H1 | 无一等函数值 | 高 | 语言特性 | `test_closure.eko:4` |
| H2 | 无继承/interface | 高 | 语言特性 | `test_state_machine.eko:261` |
| H3 | 无 select 语句 | 高 | 并发模型 | `test_channels.eko` |
| H4 | 无数据竞争检测 | 高 | 并发模型 | `Scheduler.hpp:43` |
| H5 | 无字符串处理库 | 高 | 标准库 | `Builtins.hpp` |
| H6 | 无集合操作 | 高 | 标准库 | `Builtins.hpp` |
| H7 | 无排序 | 高 | 标准库 | `Builtins.hpp` |
| H8 | 无错误处理机制 | 高 | 语言特性 | `Builtins.hpp` |
| H9 | 无文件 I/O | 高 | 标准库 | `Builtins.hpp:24` |
| H10 | 无深拷贝 | 高 | 语言特性 | `test_composite.eko:192` |
| M1 | 无泛型/类型系统极弱 | 中 | 语言特性 | `Builtins.hpp:67-82` |
| M2 | 无方法重载 | 中 | 语言特性 | `17-methods...md` §8 |
| M3 | 无 label/break label | 中 | 语言特性 | `12-ast-expressiveness.md` §4.4 |
| M4 | 无匿名函数字面量 | 中 | 语言特性 | `test_closure.eko` |
| M5 | 无常量 | 中 | 语言特性 | `Builtins.hpp` |
| M6 | 无枚举 | 中 | 语言特性 | `Builtins.hpp` |
| M7 | 无包/模块系统 | 中 | 语言特性 | `语言技术文档.md` §4.6 |
| M8 | 无反射 | 中 | 标准库 | `Builtins.hpp` |
| M9 | 无序列化 | 中 | 标准库 | `Builtins.hpp` |
| M10 | 无时间/日期 | 中 | 标准库 | `Builtins.hpp` |
| M11 | 无随机数 | 中 | 标准库 | `Builtins.hpp` |
| M12 | 无单元测试框架 | 中 | 标准库 | `test/` 目录 |
| M13 | 无迭代器协议 | 中 | 语言特性 | `test_state_machine.eko:61` |
| M14 | 无运算符重载 | 中 | 语言特性 | `Builtins.hpp` |
| M15 | 无多行字符串 | 中 | 语言特性 | `test_range_map.eko:19` |
| M16 | 无字符类型 | 中 | 语言特性 | `Builtins.hpp` |
| M17 | 无元组类型 | 中 | 语言特性 | `test_multi_return.eko` |
| M18 | 无结构体标签 | 中 | 语言特性 | `Builtins.hpp` |
| M19 | 无接口实现检查 | 中 | 语言特性 | `11-design-patterns.md` B2 |
| M20 | 无类型别名 | 中 | 语言特性 | `Builtins.hpp` |
| L1 | cap() 恒等于 len() | 低 | 标准库 | `test_cap_semantics.eko` |
| L2 | for range 语义与 Go 相反 | 低 | 语言特性 | `test_range_map.eko:28` |
| L3 | 内建函数静默覆盖用户函数 | 低 | 语言特性 | `13-syntax...md` §11.1 |
| L4 | 嵌套下标赋值不支持 | 低 | 语言特性 | `13-syntax...md` §11.2 |
| L5 | switch/if 条件必须带括号 | 低 | 语言特性 | `test_state_machine.eko:123` |
| L6 | 无表达式导向 | 低 | 语言特性 | `test_state_machine.eko` |
| L7 | 无模式匹配 | 低 | 语言特性 | `test_state_machine.eko:123` |
| L8 | 无管道操作符 | 低 | 语言特性 | `test_state_machine.eko:634` |
| L9 | 无协程局部存储 | 低 | 并发模型 | `Scheduler.hpp:44` |
| L10 | 无 context | 低 | 并发模型 | `Scheduler.hpp` |
| L11 | 无原子操作 | 低 | 并发模型 | `Task.hpp:153` |
| L12 | 无互斥锁 | 低 | 并发模型 | `Scheduler.hpp` |
| L13 | 无 WaitGroup | 低 | 并发模型 | `Scheduler.hpp:336` |
| L14 | 无正则表达式 | 低 | 标准库 | `Builtins.hpp` |
| L15 | 无 JSON 序列化 | 低 | 标准库 | `Builtins.hpp` |
| L16 | 无单元测试框架 | 低 | 标准库 | `test/` 目录 |
| L17 | 无包管理器 | 低 | 语言特性 | `语言技术文档.md` §4.6 |
| L18 | 无文档测试 | 低 | 标准库 | `docs/` 目录 |
| L19 | 无宏系统 | 低 | 语言特性 | `Builtins.hpp` |
| L20 | 无零成本抽象 | 低 | 语言特性 | `Task.hpp` |
| C1 | 长 CPU 循环独占线程 | 中 | 并发模型 | `Scheduler.hpp:14` |
| C2 | native 后端 go 是真线程 | 中 | 并发模型 | `语言技术文档.md` §6.5 |
| C3 | 无 CSP 模型 | 中 | 并发模型 | `Scheduler.hpp` |
| C4 | 无超时机制（channel） | 中 | 并发模型 | `Scheduler.hpp:217` |
| C5 | 无协程局部存储 | 低 | 并发模型 | `Scheduler.hpp:44` |
| C6 | 无 context | 低 | 并发模型 | `Scheduler.hpp` |

**统计：** 高 10 个 / 中 20 个 / 低 20 个 / 并发 6 个（部分重叠）= **共 56 个缺陷**

**最高严重程度：高**

**核心瓶颈：** 无一等函数值（H1）+ 无继承/interface（H2）+ 无 select（H3）+ 无错误处理（H8）+ 无字符串处理库（H5）是五个最严重的缺陷，它们共同限制了语言的表达能力和实用性。
