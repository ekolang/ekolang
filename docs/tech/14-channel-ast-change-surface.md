# 14 — 补 channel AST 节点的改动面摸底

> 日期：2026-09-30
> 目的：C（合并两套前端）方案的 P0 阻塞项是「`ast.hpp` 没有 channel 节点」。
> 本文回答：**具体要改哪些文件、各改多少、哪些是真正的难点。**
> 结论：**不是「加 2 个节点」，而是「native 后端整条 channel 链路从零开始」**，
> 而且真正的难点不是 channel 本身，是**AST 缺整套类型语法**。

复跑：本文所有行号与计数均来自 2026-09-30 的实测。

---

## 1. 最重要的发现：两侧完全不对称

| | VM（token → 字节码） | native（AST → C++） |
|---|---|---|
| Lexer 认 `<-` | ✅ `Lexer.hpp:547` | ✅ 同一个 Lexer |
| 编译器发射指令 | ✅ `Compiler.hpp:773/1188/2174` | — |
| 运行时实现 | ✅ `ChannelObject` + `op_chan_*` | ❌ `eko_runtime.h` 里 **0 个 channel 函数** |
| 端到端可用 | ✅ `test_channels.eko` 通过 | ❌ parser 直接语法错误 |

**所以「补 channel 节点」这个说法本身有点误导**：
VM 侧根本不需要动一行代码。**全部工作量在 native 侧。**

而 native 侧的现状是：**`parser.hpp` 不认识 `chan`，`ast.hpp` 没有节点，
`eko_runtime.h` 没有运行时。** 三个环节全空。

---

## 2. 改动面清单（按依赖顺序）

### 2.1 `ast.hpp`（630 行）— 加 2 个节点

| 新节点 | 用途 | 照抄谁 |
|---|---|---|
| `RecvExpr : Expr` | `<-ch` | `UnaryExpr`（`:145`，需 `clone()` + `toJson`） |
| `SendStmt : Stmt` | `ch <- v` | `GoStmt`（`:480`，只需 `toJson`） |

单节点约 12 行，含注释约 20 行。**这部分最便宜。**

⚠️ **`ast.hpp` 里一个 Type 节点都没有。** 没有 `ArrayType`、没有 `MapType`、
没有 `Ident`、没有 `Param`、没有 `VarDecl`。这直接导致下一节的问题。

### 2.2 `parser.hpp` — 4 个挂载点，**且缺一整类语法**

| 挂载点 | 位置 | 要做什么 |
|---|---|---|
| `unary()` | `:896` | 处理 `TokenKind::CHAN_RECEIVE` → `RecvExpr` |
| `expressionStatement()` | `:737` | 探测 `ident <-` → `SendStmt` |
| `primary()` | `:945` | 处理 `TokenKind::CHAN`（`make` 的类型参数） |
| 语句分派 | `:400` | 若 `SendStmt` 要在语句层拦，则加分支 |

**真正的坑在这里** —— 实测 native 报错：

```
make(chan int, 2)   ->  [1:11] 表达式语法错误 (遇到 'chan')
make([]int, 3)      ->  [1:12] 语法错误: 期望 ')' 遇到操作数 (遇到 'int')
ch <- 1             ->  [2:4]  表达式语法错误 (遇到 '<-')
v := <-ch           ->  [2:5]  表达式语法错误 (遇到 '<-')
```

注意第二条：**`make([]int, 3)` 也失败**。也就是说 AST parser
**完全没有类型语法** —— `[]int` 被当成「空数组字面量 `[]`」，后面的 `int` 就成了多余 token。

所以准确的表述不是「AST 缺 channel 节点」，而是：

> **AST 缺整套类型语法**（`chan T` / `[]T` / `map[K]V`），channel 只是第一个撞上这堵墙的。

要补的其实是一个 `TypeExpr` 概念（或者在 `CallExpr` 上加一个
「第一个参数是类型」的标记）。这个决定会影响 `make([]T,n)`、
`make(map[K]V)`、函数签名类型标注等**一整批**语法，工作量比 channel 本身大。

### 2.3 `NativeBackend.hpp`（208 处 `ast::` 引用）— 最贵的一块

`dynamic_cast<const ast::…>` 共 **162 处**。从 `TryStmt`（6 处）/
`DeferStmt`（4 处）的先例看，**加一个 Stmt 节点典型要碰 3–6 个遍历器**。

必须加分支的 **7 个语句遍历器**：

| 函数 | 行号 | 用途 |
|---|---|---|
| `collectDefs(Stmt*)` | `:533` | 收集变量定义（判重名） |
| `stmtEscapes` | `:715` | 闭包逃逸分析 |
| `stmtRefs` | `:830` | 名字引用检查 |
| `collectMapVars` | `:982` | map 变量收集 |
| `stmtHasFunc` | `:1697` | 体内是否含嵌套 func |
| `stmtHasDefer` | `:1734` | 体内是否含 defer |
| `stmtFuncNames` | `:1775` | 收集体内 func 名 |

表达式遍历器：`collectDefs(Expr*)` `:570`、`exprRefs` `:786`。

**外加 2 个发射点**：`emitStmt`（`SendStmt`）、`emitExpr`（`RecvExpr`）。

> 注意：这些遍历器**漏一个不会立刻编译失败**，只会让某个优化/分析静默失效。
> 这是最容易埋雷的地方 —— 建议加节点时**先把这 10 处全改完再测**。

### 2.4 `eko_runtime.h`（1133 行）— 从零写

现在 channel 相关函数**一个都没有**。需要新写：

```
EkoChan：引用计数 + std::deque<EkoValue> 缓冲
         + std::mutex + 两个 condition_variable（not_full / not_empty）
eko_chan_make(cap)
eko_chan_send(ch, v)
eko_chan_recv(ch)
eko_chan_len(ch) / eko_chan_cap(ch)
eko_chan_close(ch)
```

**两个硬约束**：

1. **`EkoValue` 要加一个 tag。**
   当前 `enum class T : uint8_t { NIL, INT, NUM, BOOL, STR, VEC, MAP }`
   （`:100`），共 7 个。tag 字段是 7 位（`raw[0] & 0x7F`），**加 `CHAN` 有余量**。
   堆对象放 8 字节 payload，沿用 `EkoMap` 那套引用计数模式。

2. **必须与现有 `go` 实现互操作。**
   `go` 在 native 侧是真 `std::thread` + `eko_join_all()`（`:854-874`，
   worker detach + watchdog）。channel 的阻塞语义要在这套之上工作。

### 2.5 `SemanticAnalyzer.hpp` — **0 改动**

- 它是**纯 token 级**的：`ast::` 引用数 = **0**
- 只有 `Interpreter.hpp:72`（VM 路径）在用
- 所以**新加的 AST 节点对它完全不可见**

顺带一提：它的 `TypeKind`（`:20-31`）里也**没有 CHANNEL**，
但因为它从不消费 AST，且 VM 侧 channel 正常工作，所以不需要动。

---

## 3. 语义难点：VM 的 channel 行为有点反直觉

读代码时发现两处**必须先定性**的行为，否则差分一定会炸。

### 3.1 缓冲区满了，VM 会**静默丢弃**

`ChannelObject::send()`（`Object.hpp:315-322`）满了直接 `return false`。
而 `op_chan_send`（`VMOptimized.hpp:1707-1732`）：

```cpp
if (chan->send(...)) { ...; DISPATCH(); }     // 成功
if (chan->isClosed()) { DISPATCH(); }
if (!sched) {                                  // ← 无调度器
    chan->send(registers[valReg]);             // 满了就是再试一次，仍然失败
    DISPATCH();                                //   值被丢掉，无报错
}
// 有调度器才 park 让出
cur->wait_chan = chan;
```

**没有调度器时（即纯单线程程序），往满 channel 发送的值会被静默丢弃。**
native 侧如果用 condvar 真阻塞，行为就**不一致**。

### 3.2 收不到值时返回 `nil`，不报错

`op_chan_recv`（`:1738-1750`）在 channel 为空且无调度器时给 `nil`。
我的 `test_channels.eko` 踩过这个：缓冲区 1 格连收两次，第二次拿到 `nil`。

### 3.3 附带发现：`cap(ch)` / `len(ch)` 都是 0

因为 `cap` 退化成了 `len`（`Compiler.hpp:853-857`），而 channel 的
`len` 实现返回 0。native 要对齐这个行为，还是修正它？**需要定性。**

---

## 4. 工作量估计

| 环节 | 相对成本 | 风险 |
|---|---|---|
| `ast.hpp` 2 个节点 | 低（~40 行） | 低 |
| `parser.hpp` 4 个挂载点 | **中**（`<-` 简单，类型语法是硬骨头） | **高** |
| `NativeBackend.hpp` 10 处 + 2 发射点 | **高**（162 处 cast 的网络） | **中**（漏一处静默失效） |
| `eko_runtime.h` channel 运行时 | **高**（并发正确性） | **高**（死锁/竞态） |
| `SemanticAnalyzer.hpp` | 0 | — |

**结论：这不是一个小任务。** 真正的两块硬骨头是
**① 类型语法**（影响面超出 channel 本身）和
**② 阻塞语义对齐**（VM 会丢弃，native 若阻塞就不一致）。

---

## 5. 建议

### 5.1 先做便宜的，重估一次

`ast.hpp` 的 2 个节点 + `parser.hpp` 的 `<-` 挂载点是**纯增量、低风险**的。
做完之后能拿到一个「能解析但不能执行」的 AST，**用来验证 C 方案的其他部分**
（`globalNames_` 重建、遍历器、发射逻辑）是否成立。

**这一步的价值不在 channel 本身，在于它把 C 方案的其余 90% 解锁了。**

### 5.2 类型语法单独立项

`make(chan T, N)` / `make([]T, n)` / `map[K]V` 是**一件事**，
应该作为独立的「AST 类型语法」任务做，不要挂在 channel 下面。

### 5.3 阻塞语义必须先定性

在写 `eko_chan_send` 之前先回答：

- 满了阻塞，还是丢弃？（VM 现在是丢弃）
- 空了返回 `nil`，还是阻塞？
- `len`/`cap` 对 channel 返回什么？

这三个问题的答案会决定 `eko_runtime.h` 的整个实现形态。
**建议先问用户定，别照抄 VM 的丢弃行为** —— 那大概率是实现偷懒而不是设计意图。

---

## 6. 复跑命令

```powershell
# 确认 native 完全不认识 channel
interpreter\ekoc.exe --target=native --no-cache test\test_channels.eko
#   -> 语法错误 (遇到 'chan')

# 确认 AST parser 缺类型语法（注意这条与 channel 无关）
#   make([]int, 3)  ->  语法错误: 期望 ')' 遇到操作数 (遇到 'int')

# 确认 SemanticAnalyzer 不消费 AST
Select-String -Path interpreter\compiler\SemanticAnalyzer.hpp -Pattern 'ast::'

# 确认 eko_runtime.h 无 channel
Select-String -Path interpreter\backends\eko_runtime.h -Pattern 'chan' -CaseSensitive:$false

# 统计 NativeBackend 遍历器负担
Select-String -Path interpreter\backends\NativeBackend.hpp -Pattern 'ast::DeferStmt'
```
