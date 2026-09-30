# AST 表达能力清单（AST Expressiveness Inventory）

> 本文回答一个问题：**如果要让 `Compiler` 改吃 AST（合并两条前端），AST 现在够不够？**
>
> 结论（先说）：**不够。** 有 3 类构造 VM 能编译而 AST 根本无法表达，
> 另有 4 类**语言规格声称支持、实际两个后端都不支持**。
> 在补齐之前做 C（AST 驱动编译）**必然丢功能**。
>
> 全部数据来自 2026-09-29 对 `ekoc.exe --no-cache` 的实测，探针跑完即删。
> 复跑脚本见第 6 节。

---

## 1. 背景：为什么突然要查这件事

项目里存在**两条互不相通的前端**：

| 目标 | 路径 | 规模 |
|------|------|------|
| `--target vm` | `Lexer.tokenize` → `SemanticAnalyzer` → `Compiler`（**扫 token**）→ 字节码 | `Compiler.hpp` 2810 行 |
| `--target native` | `Lexer` → `parser::Parser` → **AST** → `NativeBackend` → `.gen.cpp` | 1634 行 |

**决定性证据**：`Compiler.hpp` 里 `ast::` 出现 **0 次**，`ast/ast.hpp` 里有 26 个节点类型。
`NativeBackend.hpp` 里 `ast::` 出现 **208 次**。

这不是 bug，是**原设计**：

- 路线图第 31 行（划掉的已完成项）：「`Compiler` 不解析源码文本，而是 `Lexer lexer; tokens = lexer.tokenize(src)`」
- `02-ast-parsing.md:5`：「**parser 尚未接入 `Compiler.hpp` 编译流程**」——自己记在案的待办

所以要合并（P0/P1/P2 的前置条件），**必须先知道 AST 够不够**。

---

## 2. AST 能表达的（无阻塞，可直接迁移）

AST 共 26 个节点类型（12 Expr + 14 Stmt）。以下构造**实测 VM 可用、AST 有对应节点**：

| 构造 | AST 节点 | 备注 |
|------|---------|------|
| 字面量（int/float/string/bool/nil） | `LiteralExpr` | 含类型标签 |
| 变量 / 成员 / 下标 | `VariableExpr` `MemberExpr` `IndexExpr` | `a.b`、`a[i]` |
| 一元 / 二元 / 三元 | `UnaryExpr` `BinaryExpr` `TernaryExpr` | `UnaryExpr::op` 是字符串，**开放集合** |
| 赋值 / 复合赋值 / 自增自减 | `AssignExpr` `IncDecrExpr` | `x += 2`、`x++` |
| 函数调用 | `CallExpr` | |
| map / slice 字面量 | `MapExpr` `ListExpr` | 尾随逗号已支持（`commaSeparated`）|
| 变量声明 / 短声明 | `VarStmt` `ShortVarDeclStmt` | `a, b := f()` 有专门支持 |
| 块 / 函数 / 类 | `BlockStmt` `FuncStmt` `ClassStmt` | |
| if / while / for（三段式）| `IfStmt` `WhileStmt` `ForStmt` | `ForStmt` 有 init/cond/inc 三槽 |
| for-range | `RangeStmt` | `keyVar`/`valueVar` 是字符串槽 |
| switch | `SwitchStmt` | 带 `CaseClause` |
| return / break / continue | 对应 3 个 Stmt | |
| go / defer | `GoStmt` `DeferStmt` | |
| import / export | `ImportStmt` `ExportStmt` | |
| try/catch | `TryStmt` | 结构有，**但语言侧不可达**，见 4.2 |
| print / input | `ConsoleStmt` | |
| 嵌套 func（闭包）| `FuncStmt` 在 BlockStmt 内 | 实测 `outer(){ func inner(){} }` 可用 |

**小结**：主流语句/表达式 AST 覆盖完整，且 `ForStmt`/`RangeStmt`/`ShortVarDeclStmt`
都保留了原 token 路径的**原始槽位**（不是提前降级成 while）——这对无损迁移是有利条件。

---

## 3. AST **不能**表达而 VM 能（← C 的真正阻塞）

### 3.1 channel 发送 `ch <- v`

```eko
var ch = make(chan int, 2)
ch <- 5        // ✅ VM 实测通过，输出 5
```

AST 里**没有任何 channel 节点**。搜遍 `ast.hpp`：`Send` / `Recv` / `Channel` / `Arrow` / `<-` **零命中**。

`Compiler.hpp:2173` 有 `OP_CHAN_SEND`、`:1187` 有 `OP_CHAN_RECV`，token 路径能处理。

**缺口**：`ast.hpp` 需新增 `SendStmt`（或 `BinaryExpr("<-")`）与接收侧节点。

### 3.2 channel 接收 `<-ch`

```eko
var v = <-ch   // ✅ VM 实测通过
```

`UnaryExpr::op` 注释写的是 `"not" / "-" / "!"`（`ast.hpp:146`），
**没有 `<-`**。若强行用 `UnaryExpr` 承载，字符串操作符集是开放的，结构上可行，
但需确认 parser 是否会把 `<-` 与 `<` 正确区分（`<-ch` vs `a < -b`）。

### 3.3 `make([]int, 3)` —— 类型化 make

```eko
var s = make([]int, 3)
// ❌ 错误 [1:19]: unexpected token ',' at statement level
```

**注意**：这个 VM 侧也不支持。但它暴露了同一类问题 ——
`make(chan int, 2)` 能过是因为 `chan int` 在 token 路径被当 map 特判掉了，
`[]int` 没有对应特判。**AST 侧同样没有「类型表达式」节点**（`Types.hpp` 那 8 个枚举无人使用）。

---

## 4. 规格声称支持、**实际两个后端都不支持**

这几条不是 AST 的问题，是**语言本身的空洞**。做 C 之前必须先定性：它们是待实现，还是要从规格里删掉？

### 4.1 `select` —— 完全未实现

```eko
select {
  case v := <-ch:
    print(v)
}
// ❌ 错误 [2:1]: unexpected token 'select' at statement level
```

`Compiler.hpp` 无 `TokenKind::SELECT` 分支，**AST 也无对应节点**。
但 `Opcode.hpp` 有 `OP_SELECT`，规格表第 332 行列为支持。**三方不一致。**

### 4.2 `try/catch` —— 结构在，语言不可达

```eko
try { panic("x") } catch e { print(e) }
// ❌ 错误 [3:9]: Variable 'e' not declared   ← catch 绑定变量不支持

try { panic("x") } catch { print("caught") }
// ❌ 错误 [1:1]: unexpected token 'try' at statement level  ← 连无绑定形式也不行
```

**两种写法都失败**，且失败方式不同。`TryStmt` 节点存在（`ast.hpp:597`）但无人能产出它。
`Compiler.hpp` 无 `TokenKind::TRY` 分支。

### 4.3 `defer` —— 最隐蔽的一条

```eko
func w() {
  defer cleanup()    // ❌ 错误 [2:9]: Variable 'cleanup' not declared
  print(2)
}
```

**`defer` 后不能跟带括号的函数调用**。`Compiler.hpp:1314` 写「`'defer' 只能在函数中」，
但实测报的是「变量未声明」——`defer` 走的是名字路径，不支持 `f()` 形式。
而 `DeferStmt` 节点（`ast.hpp:492`）**持有的是 `unique_ptr<Expr>`**（一个调用表达式），
**AST 结构与 VM 实际能力正好相反**。

> 这是本文档最值得注意的一条：**AST 表达能力超出了 VM 的真实能力**。
> 若 C 直接迁 AST，会得到一个能 `defer cleanup()` 但 VM 编译不了的组合。

### 4.4 标签（label）—— 未实现

```eko
outer: for { ... break outer }
// ❌ 错误 [2:1]: Variable 'outer' not declared
```

### 4.5 多返回值 —— **已修复（2026-09-29）**

```eko
func two() { return 1, 2 }
a, b := two()
print(a, b)
```

**修复前**：先正确打印 `1 2`，随后堆损坏（exit `-1073740940` / `0xC0000374`），确定性复现。

**根因**：`VMOptimized.hpp` 的 `op_multi_return` 对同一个数组对象调用了
**两次** `gc.registerObject`：
`ArrayObject::create(cap, &gc)` 内部已经注册过一次（`GC.hpp:316`），
`op_multi_return` 又调了一次。而 `registerObject`（`GC.hpp:270`）是**头插**：

```cpp
obj->next = objects_head;
objects_head = obj;
```

同一对象插两次 ⇒ 链表变成 `arr → arr → ...` **自环**。
`sweep`（`GC.hpp:220`）遍历时对同一块内存 `delete[]` 两次 ⇒ 堆损坏。

**为什么症状有迷惑性**：崩溃不在多返回值本身，而在**后续某次 GC 回收该数组时**。
所以短用例「打印完就崩」看起来像正常退出失败，实际是延迟引爆。

**对照**：`op_new_array`(`:1387`) 与 `op_slice_make`(`:1932`) 都只调 `create` 不调
`registerObject`，**只有 `op_multi_return` 多画了这一笔**。

**顺带修掉一个潜在隐患**：`create` 形参是 `uint32_t`，原代码传的是
`static_cast<int>(vals.size())`，负数会变成巨大的无符号值。已改为 `uint32_t`。

**回归测试**：`test/test_multi_return.eko` + `.expected`，覆盖 4 个接收位置
（模块级 / 函数内局部 / 单变量接数组 / 500 次 GC 压力循环）。修复前**全仓库无任何测试覆盖此语法**。

> **native 侧状态已变化**：修复本 bug 时实测 native 报「语法错误」，
> 且 `a, b := f()` 静默得到 `1 nil`。但**并行进程已于 2026-09-29 22:59 修改
> `parser.hpp` 补上了多返回值语法**，重新实测 `test_multi_return.eko`
> 在 `--target=native` 下 exit=0 且输出与 VM 完全一致。**此条缺口已不存在。**
>
> **channel 仍不可用**：native 的 `parser.hpp` / `ast.hpp` 搜 `chan` 零命中，
> 这正是 C 方案的 P0 阻塞项，至今未解除。详见 13 步文档第 6 节。

---

## 5. 汇总矩阵

| 构造 | VM | native | AST | 三方一致？ |
|------|----|--------|-----|-----------|
| 基本表达式 / 赋值 / 三元 | ✅ | ✅ | ✅ | 一致 |
| if / while / for 三段 / range | ✅ | ✅ | ✅ | 一致 |
| switch（含 default）| ✅ | ✅ | ✅ | 一致 |
| map / slice 字面量、尾随逗号 | ✅ | ✅ | ✅ | 一致 |
| 嵌套 func（立即调用）| ✅ | ✅ | ✅ | 一致 |
| go | ✅ | ✅（真线程）| ✅ | 语义有别（顺序）|
| `print` 多实参 | ✅ | ✅ | ✅ | 一致 |
| import / export | ✅ | ✅ | ✅ | 一致 |
| **channel 发送 `ch <- v`** | ✅ | ✅ | **❌ 无节点** | **AST 缺** |
| **channel 接收 `<-ch`** | ✅ | ✅ | **⚠ 无节点** | **AST 缺** |
| `make(chan int, 2)` | ✅ | ✅ | ⚠ 无类型节点 | AST 缺 |
| `make([]int, 3)` | ❌ | ❌ | ❌ | 一致（都不支持）|
| **`select`** | ❌ | ❌ | ❌ | 一致（都不支持，但规格说支持）|
| **`try/catch`** | ❌ | ❌ | ⚠ 节点在 | **AST 虚高** |
| **`defer f()`** | ❌ | ⚠ 只支持 `defer name` | ⚠ 结构虚高 | **AST 虚高** |
| **label / `break label`** | ❌ | ❌ | ❌ | 一致（都不支持）|
| **多返回值 `return a,b`** | ✅ 已修（VM） | ❌ 无语法 | ✅ | **VM 缺（已修）** |
| struct / interface / type | ⚠ 声明后无符号 | ⚠ | ⚠ | 一致（空壳）|
| 匿名函数字面量 | ❌ | ❌ | ❌ | 一致（都不支持）|

**读法**：
- 「AST 缺」= 做 C 的硬阻塞，必须先补 AST
- 「AST 虚高」= **更危险**：AST 声称能表达，VM 却编译不了，迁移后会引入新的不一致
- 「VM 缺」= 与 C 无关，是 VM 自身的 bug

---

## 6. 对 C 的结论

**现在不能直接做 C。** 需要先处理三类问题，按代价排序：

**C-1（阻塞，必须先做）**：给 AST 补 channel 发送/接收节点。
代价小（2 个节点 + parser 分支），但没有它就丢一整类语言能力。

**C-2（阻塞，需决策）**：处理 4 个「AST 虚高」节点。
`TryStmt` / `DeferStmt` / `SelectStmt` 三者要么补齐 VM、要么从 AST 与规格里**同时删掉**。
**不能在 AST 里保留 VM 编译不了的结构** —— 那正是要消除的分叉。
这需要你决策：这些语法是「计划实现」还是「写错了」？

**C-3（不阻塞，但会带进 C1）**：VM 的多返回值堆损坏。
若 C1 之后 AST 路径接管，`return a, b` 会编译出坏字节码，问题会更难定位。
建议在 C 之前或同期修掉。

### 建议的 C0 形态（修正版）

原设想是「AST → token 摊平 → 喂给现有 `parseStatement`」。
经本次核查，**这个方案反而是可行的**，因为：

- 缺口只在 channel（3.1/3.2）——摊平成 token 恰好绕开「AST 缺节点」的问题，
  因为 `ch <- v` 会被写成 `ch`、`<`、`-`、`v` 四个 token，token 路径本来就能编
- 4.2/4.3 的「AST 虚高」在摊平方案下不会造成新不一致（VM 编不了的东西，
  AST 摊平后仍要过 token 路径，行为不变）

**但摊平有个前提**：`prescanGlobals()`（`Compiler.hpp:2543`）从 token 预扫填 `globalNames_`，
决定「全局 vs 局部」判定（`resolveStoreTarget`，`:1805`）。
AST 路径必须**从 AST 重建这个集合**，否则变量作用域解析会错。
这是 C0 的真正工作量所在，不是发射逻辑。

---

## 7. 复跑方式

```powershell
$enc = New-Object System.Text.UTF8Encoding $false   # 不能用 Set-Content，会加 BOM
function W($p,$s){ [System.IO.File]::WriteAllText((Join-Path (Get-Location) $p), $s, $enc) }

# AST 缺 channel 节点（代码层验证）
Select-String -Path interpreter\ast\ast.hpp -Pattern 'Send|Recv|Channel|<-'
# 预期：零命中

# 但 VM 侧有
Select-String -Path interpreter\compiler\Compiler.hpp -Pattern 'OP_CHAN_SEND|OP_CHAN_RECV'

# Compiler 不读 AST
Select-String -Path interpreter\compiler\Compiler.hpp -Pattern 'ast::' | Measure-Object
# 预期：Count = 0

# defer f() 不支持（注意：defer name 支持，defer f() 不支持）
W 'test\_x.eko' "func w() {`n  defer cleanup()`n  print(2)`n}`nfunc cleanup() { print(1) }`nw()"
cmd /c "interpreter\ekoc.exe --no-cache test\_x.eko"
# 预期：Variable 'cleanup' not declared

# 多返回值堆损坏
W 'test\_y.eko' "func two() {`n  return 1, 2`n}`na, b := two()`nprint(a, b)"
cmd /c "interpreter\ekoc.exe --no-cache test\_y.eko"
# 预期：打印 1 2 后 exit=-1073740940 (0xC0000374)
```
