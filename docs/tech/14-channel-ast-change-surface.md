# 14 — 补 channel AST 节点的改动面摸底

> 日期：2026-09-30
> 目的：C（合并两套前端）方案的 P0 阻塞项是「`ast.hpp` 没有 channel 节点」。
> 本文回答：**具体要改哪些文件、各改多少、哪些是真正的难点。**
> 结论：**不是「加 2 个节点」，而是「native 后端整条 channel 链路从零开始」**，
> 而且真正的难点不是 channel 本身，是**AST 缺整套类型语法**。
> ⚠️ **上面这最后一句是错的，2026-09-30 订正，见 §2.2.1。**
> 语言里几乎没有类型语法（函数签名不支持标注、`make([]T,n)`/`make(map[K]V)` 都不支持），
> 全语言唯一的类型语法就是 `chan` 后面那一个**运行期被完全忽略**的标识符。
> 所以不需要建类型文法，特判 20 行即可。真正的难点是
> **NativeBackend 的 10 处遍历器网络**和**阻塞语义对齐**两处。

复跑：本文所有行号与计数均来自 2026-09-30 的实测。

---

## 0. 实施进度

| 步骤 | 内容 | 状态 |
|---|---|---|
| **1** | `ast.hpp` 加 `RecvExpr` / `SendStmt` + `parser.hpp` 挂 `<-` 与 `<-` 发送 | ✅ **已完成**（见 §0.1） |
| 2 | `parser.hpp` 特判 `make(chan …)`（~20 行，**不是一套语法**） | ⬜ 未开始 |
| 3 | `NativeBackend` 10 处遍历器 + 2 个发射点 | ⬜ 未开始 |
| 4 | `eko_runtime.h` channel 运行时 | ⬜ 未开始，**需先定阻塞语义** |

### 0.1 步骤 1 做了什么

**`ast.hpp`**
- `RecvExpr : Expr`（插在 `IndexExpr` 之后）—— 对齐 `UnaryExpr` 的形状，
  带 `clone()` + `toJson`，因为 `Expr` 基类要求 `clone()`
- `SendStmt : Stmt`（插在 `DeferStmt` 之后）—— 对齐 `GoStmt`/`DeferStmt`
  的「动词 + 表达式」形状

**`parser.hpp`**
- `unary()`：处理 `TokenKind::CHAN_RECEIVE` → `RecvExpr`，
  放在一元层是为了让 `<-` 能参与运算（`n := <-ch + 1`），优先级与 `!`/`-` 同级
- `expressionStatement()`：吃掉左值表达式后检查 `<-` → `SendStmt`
  （放在这里而不是 `statement()` 里靠 peek 关键字猜，因为 `<-`
  **没有任何关键字能标识**；顺带让 `m[0] <- 9` 这种一般左值也能解析）

### 0.2 步骤 1 的验证结果

| 用例 | native | VM |
|---|---|---|
| `v := <-ch` | exit=1 `不支持的表达式类型` | exit=0 |
| `ch <- 42` | exit=1 `不支持的语句类型` | exit=0 |
| `v := <-<-a`（嵌套） | exit=1 `不支持的表达式类型` | — |
| `m[0] <- 9`（一般左值） | exit=1 `不支持的语句类型` | — |
| `if (a < -2)`（`<` 与 `<-` 不混淆） | **exit=0** | **exit=0** |

**关键点：native 是「响亮地失败」而不是「静默生成错误代码」** ——
`NativeBackend` 对未知节点已有兜底报错。这点很重要：
如果它是静默 `return`，那么 `ch <- v` 会被无声丢掉，
用户拿到的是「程序跑通了但发送没发生」，那是最难查的一类 bug。

回归：`run_all_expected.py` **57/57**；`native_diff.py` **95 / 93 PASS / 2 FAIL**
（2 个失败仍是 `test_channels.eko` 与 `test_struct_decl.eko`，
与步骤 1 无关，已单独复跑确认 `test_channels` 仍挂在
`make(chan int, …)` 第 11 列「遇到 'chan'」）。

### 0.3 顺手发现的一个既有 bug：`--dump-ast` 不可用

**这个与 channel 无关，但会浪费别人的时间，记录一下。**

`ekoc --dump-ast` 名义上输出 AST，实际输出的是**token 流**
（`Ident(ch)` / `Int(1)` / `UNKNOWN` / `<-`），
而且**递归重复 exponentially**：一个 2 行文件输出了 **799,597 行**。
看起来它在每层嵌套里把整个 token 向量重新打印一遍。

后果：**无法用它验证 AST 改动**。本步骤改用了
`--target=native` 的报错信息来反证节点是否被构造出来
（`不支持的表达式类型` / `不支持的语句类型` 说明节点确实建出来了且走到了发射层）。

> 附带：`--dump-ast` 把 `:=` 和 `<-` 都打成 `UNKNOWN`，
> 说明它的 token 分类表本身也是残缺的。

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

### 2.2.1 ⚠️ 订正：本文初稿说「AST 缺整套类型语法」是**过度设计**

初稿在这里下了个重结论：「AST 缺 `chan T` / `[]T` / `map[K]V` 整套类型语法，
应该作为独立任务立项」。**实测证明这个判断是错的**，2026-09-30 订正如下。

在 native 侧 `make([]int, 3)` 失败，一度让我以为语言有类型语法、只是 AST 没实现。
实际上 —— **语言本身几乎就没有类型语法**：

| 写法 | VM 结果 |
|---|---|
| `func add(a int, b int) int { }` | ❌ `Variable 'int' not declared` |
| `make([]int, 3)` | ❌ `unexpected token ','` |
| `make(map[string]int)` | ❌ `Variable 'map' not declared` |
| `make(chan int, 2)` | ✅ **全语言唯一一处** |

**`chan` 后面那个类型，运行期被完全忽略：**

```
ch := make(chan int, 2)
ch <- "hello"    ->  hello
ch <- [1, 2, 3]  ->  [1, 2, 3]
ch <- 3.5        ->  3.5
```

而且 `float` / `bool` / `foo` 写进 `chan` 后面会报
`Variable 'xxx' not declared` —— 也就是说**连类型名都没有被识别**，
它只是恰好让 `int` / `string` 这两个能过的 token 蒙混过关。

**所以正确的做法不是建 `TypeExpr` 语法，而是在 `make` 的参数位置特判：**

```
看到 chan -> 吃掉它 -> 再吃掉一个标识符（不求值、不检查、不建节点）
```

**大约 20 行**，不是一套语法。`[]T` / `map[K]V` / 函数签名标注
**现在都不该做** —— 语言里根本没有它们，VM 也不支持，
做了就是凭空发明语义。

**教训：看到 native 缺某个语法，先确认 VM 到底支持什么，
再决定 AST 要不要补。** 我这次是先看到 native 报错就外推，
犯的正是「只验一侧就下结论」的同类错误。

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
| `ast.hpp` 2 个节点 | 低（~40 行） | 低 ✅ 已完成 |
| `parser.hpp` 4 个挂载点 | **低**（`<-` 简单；`chan` 特判 ~20 行，见 §2.2.1） | **低** |
| `NativeBackend.hpp` 10 处 + 2 发射点 | **高**（162 处 cast 的网络） | **中**（漏一处静默失效） |
| `eko_runtime.h` channel 运行时 | **高**（并发正确性） | **高**（死锁/竞态） |
| `SemanticAnalyzer.hpp` | 0 | — |

**订正后的结论（2026-09-30）：类型语法这个「硬骨头」不存在，是我误判的。**
真正的两块硬骨头是
**① `NativeBackend` 的 10 处遍历器网络**（漏一处不报错，只是静默失效）
和 **② 阻塞语义对齐**（VM 满则丢弃，native 若阻塞就不一致）。

整体成本比初稿估的低不少 —— parser 环节从「中成本/高风险」降到「低成本/低风险」。

---

## 5. 建议

### 5.1 先做便宜的，重估一次

`ast.hpp` 的 2 个节点 + `parser.hpp` 的 `<-` 挂载点是**纯增量、低风险**的。
做完之后能拿到一个「能解析但不能执行」的 AST，**用来验证 C 方案的其他部分**
（`globalNames_` 重建、遍历器、发射逻辑）是否成立。

**这一步的价值不在 channel 本身，在于它把 C 方案的其余 90% 解锁了。**

### 5.2 ~~类型语法单独立项~~ —— 撤回，改为「特判 20 行」

初稿主张把 `make(chan T, N)` / `make([]T, n)` / `map[K]V` 作为独立的
「AST 类型语法」任务立项。**这条撤回。**

§2.2.1 已证明：语言里除了 `chan` 后面那一个被忽略的标识符，
**没有任何类型语法**。所以不需要 `TypeExpr` 节点、不需要类型文法 ——
在 `make` 的参数位置特判即可：

```
看到 chan -> 吃掉 -> 再吃掉一个标识符（不求值、不检查、不建节点）
```

`[]T` / `map[K]V` / 函数签名标注**现在都不该做**：VM 也不支持，
做了就是凭空发明语义。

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
