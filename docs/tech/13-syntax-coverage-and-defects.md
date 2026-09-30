# 13 — 语法覆盖审计与由此暴露的缺陷

> 日期：2026-09-29
> 起因：为「合并两套前端（C）」做准备，先摸清**哪些语法一个测试都没覆盖**。
> 结论：补了 4 个测试文件，**挖出 5 个先前无人知晓的缺陷**（3 个是静默的），
> 其中危害最大的 2 个（`struct` 静默截断函数、`has()` 崩溃）**已修复**。

复跑：`python test/coverage_audit.py`

---

## 1. 为什么先做这件事

`return a, b` 的堆损坏能长期存在，根因就是**它一个测试都没有**。
既然如此，在动 `Compiler`（2810 行、要重写）之前，先把「哪些行为是有意的、哪些是坏的」搞清楚，
比事后 debug 便宜得多。

审计脚本 `test/coverage_audit.py` 扫 `test/test_*.eko`，探测 31 种语法。
两个细节：
- **先剥掉整行注释再匹配** —— 否则「注释里提到 `select`」会被算成覆盖（`test_go_features.eko:25` 就是这样）。
- 只统计**真正执行**的代码，不统计字符串字面量里的内容。

---

## 2. 审计结果：补测试前 9 项零覆盖

零覆盖的 9 项：`chan 发送` / `chan 接收` / `make(chan, N)` / `struct` / `interface` / `panic` / `delete` / `cap` / `has`

其中 **`chan` 三项是最要命的**：`Lexer.hpp:547` 认 `<-`，`Compiler.hpp:2174` 有 `OP_CHAN_SEND`，
`Compiler.hpp:1188` 有 `OP_CHAN_RECV`，VM 里 `op_chan_send` 也在 ——
**整条链路都写好了，却从没被一个测试跑通过**，所以没人知道该写成什么样子。

---

## 3. 补的两个测试

### 3.1 `test/test_channels.eko`（6 个场景）

写之前先踩了两个坑，值得记下来：

**坑 1：`make` 的 channel 形式带类型参数，是 Go 语法不是 C 语法**

```eko
make(chan int, 2)   // ✅ 只有这种能命中 OP_CHAN_MAKE
make(chan, 2)       // ❌ 语法错误
```

`Compiler.hpp:765-776` 按 `chan` `T` `,` `size` 解析。搞错形式会以为是「channel 没实现」。

**坑 2：接收有两个位置，编译路径不同**

```eko
v := <-ch      // 语句式
print(<-ch)    // 表达式式，走 Compiler.hpp:1185 parseNot 分支
```

两个都测了，否则只测一个会漏掉另一条路径。

覆盖：单发单收 / FIFO 顺序 / 表达式位置接收 / 接收值参与算术 / 跨函数传递 / 收发交替。

> 写第一版时我把「缓冲区 1 格」当成了可以连收两次，得到 `arith: 6 nil`。
> 那是**测试自己写错**，不是产品 bug —— 已修正为只收一次。

### 3.2 `test/test_control_flow.eko`（9 个场景）

覆盖：switch 多分支 / 不贯穿 / 字符串匹配 / 只有 default / 嵌套 switch /
break 跳内层 / continue 跳本层 / while 里的 break-continue / break 后循环变量保留。

这个文件里记了**两个必须知道的语法约束**（不写下来下次还要踩半天）：

**约束 1：`switch` 和 `if` 的条件必须带括号**

```eko
switch (x) { ... }    // ✅
switch x { ... }      // ❌ unexpected token 'case' at statement level
if (i == 1) { ... }  // ✅
if i == 1 { ... }    // ❌ 连带把 break/continue 也判成 "outside loop"
```

**约束 2：三段式 for 的第三段不能用 `i++`（见下面 §4.4）**

---

## 4. 挖出来的 5 个缺陷

> 以下每条都是**实测复现 + 定位到具体行号**的，不是推测。

### 4.1 `has(m, k)` —— 访问冲突崩溃 `0xC0000005` ✅ **已修复**

**根因：编译侧少发一个操作数，VM 多读一个 —— 而正确语义其实早就有。**

`Compiler.hpp` 的发射点（旧 799-804）：

```cpp
} else if (name == "has" && argRegs.size() >= 2) {
    emit(OP_HAS);
    emit(dst);
    emit(argRegs[0]);
    // 第二个参数是 key，但 OP_HAS 需要从 constants 取
    // 简化：直接用第二个参数          ← 原注释自己承认了没发
}
```

三处「正确的声音」互相矛盾，最后是发射点一个人错：

| 位置 | 认为 key 是什么 | 是否正确 |
|---|---|---|
| `Compiler.hpp:2622` 操作数表 | `HAS dst mapReg keyReg`（**寄存器**，3 个） | ✅ |
| `VM.hpp:963` 影子实现 | `keyReg` 是**寄存器** | ✅ |
| `VMOptimized.hpp:1541` 实际实现 | `keyIdx` 是**常量池下标** | ❌ |
| 发射点 | **根本没发** | ❌ |

**两重故障**：

1. **越界崩溃**：缺失字节被当成下一条指令读，对 map 则当常量池下标用
   `constants[keyIdx].getObject()` → 垃圾 → `key->c_str()` → `0xC0000005`
2. **指令流错位**（更隐蔽）：`op_has` 非 map 分支靠
   `readByte(); // consume unused keyIdx` 吃掉那个**不存在**的字节
   → **吞掉下一条指令的首字节**，ip 从此错位

**修法**（两处各改几行）：
- 发射点补发 `emit(argRegs[1])`
- `op_has` 改成**无条件读满 3 字节**，key 当**寄存器**用
  `valueToString(registers[keyReg])`，与 `VM.hpp` 影子实现对齐

关键在「无条件读满 3 字节」—— 任何分支都不会让 ip 落到错误位置。

**回归测试**：`test/test_has.eko`（15 行输出），其中专门放了三个
**指令流错位回归点**：`has` 之后的普通语句、`has` 作用于 slice 之后的语句、
循环里反复调用 `has`。旧实现在这三处都会崩或输出错乱。

> **顺带发现一个 VM/native 分歧（已由并行进程解决）**：`has([1,2], 1)` 曾一度
> VM 返回 `false`、native 返回 `true`（规格未定义 slice 上的 `has`）。
> 并行进程于 2026-09-29 23:48 把 native 的 `has` 改为调用共享运行时
> `eko_has`（`NativeBackend.hpp:1118`），两边现在**行为一致**，都返回 `false`。
> 注意这里「一致」是**实现收敛**的结果，不是规格层面的定义 ——
> `has` 作用于 slice 仍然属于规格未覆盖的行为。

### 4.2 `delete(m, k)` —— 静默空操作

`Compiler.hpp:850-852` 整个分支体只有注释：

```cpp
} else if (name == "delete" && argRegs.size() >= 2) {
    // delete(map, key) - 未实现
    // 故意留空
}
```

不报错、不警告、**什么都不做**。实测 `{"a":1, "b":2}` 删掉 `"a"` 后 `len` 仍是 2。
比崩溃更危险 —— 用户会以为删掉了。

### 4.3 `struct P { ... }` —— 静默截断整个函数 ★ 最严重 ✅ **已修复**

```eko
print(1)
struct P { x int }
print(2)
print(3)
```

修复前输出只有 `1`。`print(2)` 和 `print(3)` **静默消失**，无报错、无警告。

**根因**（`Compiler.hpp` 的 `parseStructDef`）：把一个完整函数体
**内联发射到当前函数里**，而体末尾带着一句 `OP_RETURN`：

```cpp
emit(OP_STRUCT_NEW);
...
emit(OP_RETURN);   // ← 这句 OP_RETURN 把「外层函数」提前返回了
emit(0);
```

在顶层，`OP_RETURN` 直接结束 `main`；在函数里，它结束那个函数。
修复前实测：

| 写法 | 修复前输出 | 说明 |
|---|---|---|
| 顶层 `struct` | `1` | main 在 struct 处返回，后续全部不可达 |
| `f()` 内 `struct` | `a` `c` | `f()` 提前返回，`b` 丢失；main 的 `c` 照常 |
| `print("c")` `f()` `print("d")` | `c` `a` `d` | 确认是 `f()` 提前返回 |

**这是「静默的死代码」** —— 编译器不报错，运行不崩溃，只是后半段函数不执行。
写业务代码的人会 debug 到怀疑人生。

**对照组**：`class` 和 `interface` 声明**没有**这个问题（顶层输出 `1` `2` 正常），
只有 `struct` 有。

**修法**：发射前先跳过去，落地后回填。

```cpp
emitJump(OP_JUMP);
size_t jumpOverStruct = bytecode.size() - 2;
// ... 发射 struct 体内联代码，entry 指向体内 ...
patchJump(jumpOverStruct);   // 跳过整个 struct 体
```

`FunctionInfo::entry` 仍然指向体内的 `OP_STRUCT_NEW`，
所以万一将来有人真的调它，语义依然对。

**回归测试**：`test/test_struct_decl.eko`，覆盖顶层 / 连续多个 / 多字段 /
函数内 / struct 后显式 `return` / 循环体内 / `if` 分支内 共 7 个位置。

### 4.4 `for` 的第三段不能用 `i++` / `i--`

```eko
for i := 0; i < 3; i++ { print(i) }         // ❌ Variable 'i' not declared  ← 在循环体内报错
for i := 0; i < 3; i = i + 1 { print(i) }   // ✅
for i := 0; i < 3; i += 1 { print(i) }      // ✅
```

`parseFor`（`Compiler.hpp:1674-1679`）用同一个 `parseStatement()` 依次解析
init / cond / **update**，三段共享同一套作用域状态。
`++` / `--` 的处理分支（`Compiler.hpp:2264`）会让 update 段解析完后的作用域状态与
`=` / `+=` 形式不一致，结果**循环体里的循环变量变成未声明**。

> 报错位置在循环体内而不是 update 段，所以从错误信息完全看不出是 update 段的问题 ——
> 这是这个 bug 难被发现的主要原因。

### 4.5 `for` 的三段必须都非空

```eko
for ; i < 3; i = i + 1 { ... }   // ❌ Variable ';' not declared
for i := 0; ; i = i + 1 { ... }  // ❌ Variable '=' not declared
```

与 4.4 同源：都出自 `parseFor` 用 `parseStatement()` 解析三段的写法。

---

## 5. 顺带澄清的两件事（不算 bug）

**`cap(x)` 实际返回 `len(x)`。** `Compiler.hpp:853-857` 注释自己写了
「退化：返回 len 不是 cap」。实测 `cap([1,2,3])` = 3、`cap([])` = 0、`cap(ch)` = 0。
是**已知降级**不是崩溃 —— 但 slice 有余量时会给出错误答案。

**`break` / `continue` 在 `switch` 里非法。** 报 "break/continue outside loop"。
这与 Go 语义一致，**不算缺陷**，但没有测试锁住，容易被当 bug 报。

---

## 6. VM 与 native 的能力差（补测试 + 修 bug 时暴露）

| 语法 | VM | native | 说明 |
|---|---|---|---|
| channel 全套 | ✅ | ❌ | native parser **完全不认识 `chan`** |
| `struct` 声明 | ✅ | ❌ | native parser **完全不认识 `struct`** |
| `try`/`catch` | ❌ | ⚠ 语法能过，**语义空壳** | 见 §10.2；catch 块永远进不去 |
| switch / break / continue | ✅ | ✅ | 两边一致 |
| `defer f()` | ✅ | ✅ | 两边都完整支持（§10.3） |
| 多返回值 `return a, b` | ✅ | ✅ | 并行进程已于 22:59 修好 `parser.hpp` |
| `has` | ✅ | ✅ | 并行进程于 23:48 改为共用 `eko_has`，分歧消失 |

**channel 与 struct 是 native 的完整能力缺口**：`parser.hpp` 和 `ast.hpp` 搜
`chan` / `CHAN` / `Send` / `Recv` / `struct` **零命中**。
而 `ast.hpp` 没有 channel 节点这件事，正是 12 步文档里
**C（合并前端）方案的 P0 阻塞项** —— 至今未解除。

---

## 7. 补测试后的覆盖率

零覆盖 9 → **4**。剩下 4 项及原因：

| 项 | 为什么不补 |
|---|---|
| `delete` | §4.2 空操作 —— **写了就是把 bug 固化成期望行为** |
| `cap` | §5 已知降级，断言它等于 `len` 等于帮倒忙 |
| `panic` | 能用但退出码非 0，进不了 `.expected` 套件 |

`has` 与 `struct` 已在 §4.1 / §4.3 修复并补上测试，所以从这张表里划掉了。

**这 4 项没补不是遗漏，是判断**：给已知错误行为写 `.expected` 等于把 bug 钉死成规范。

---

## 8. 本轮修复小结

| 缺陷 | 状态 | 改动 | 回归测试 |
|---|---|---|---|
| §4.1 `has()` 崩溃 | ✅ 已修 | 发射点补 `argRegs[1]`；`op_has` 改读寄存器并无条件读满 3 字节 | `test_has.eko` |
| §4.3 `struct` 截断函数 | ✅ 已修 | `parseStructDef` 发射前 `emitJump` + `patchJump` 跳过 | `test_struct_decl.eko` |
| §4.2 `delete()` 空操作 | ⬜ 未修 | 需定义 map 元素的删除语义 | — |
| §4.4 `for` update 不能 `i++` | ⬜ 未修 | 需改 `parseFor` 的三段解析 | — |
| §4.5 `for` 三段必须非空 | ⬜ 未修 | 同上 | — |

验证结果：

| 套件 | 修这两个之前 | 之后 |
|---|---|---|
| VM 权威 `run_all_expected.py` | 51/51 | **54/54** |
| native 差分 `native_diff.py` | 88/89 | **90/92** |

差分的 2 个失败都是 native 的**已知能力缺口**（`struct` / `chan` 关键字不认识），
均已单独复跑确认为确定性失败，非批量抖动。**没有引入任何回归。**

> 注意：`SemanticAnalyzer` 新增的前置扫描会影响**每一个**程序的编译，
> 所以这两个数字是「加了拦截之后」的结果，不是增量。

---

## 9. 需要你定夺的事

1. ~~**`has` 在 slice 上该是什么语义？**~~ — **已解决**。
   并行进程把两边统一到共享的 `eko_has`，行为已一致（见 §4.1 尾注）。
   但「规格未定义」这件事本身仍在，若将来要独立语义还需补规格。

2. **§4.2 / §4.4 / §4.5 什么时候修？**
   这三个都要动 `parseFor` 和内建函数的发射约定，
   建议和 C（合并前端）方案一起做 —— 否则同一段逻辑要改两遍。

3. **native 要不要补 `struct` 和 `chan`？**
   不补的话这两个语法就是「VM 独有」，规格文档得明确标注，
   否则用户按规格写代码在 native 上直接编译失败。

---

## 10. `select` / `try-catch` / `recover` 的定性（2026-09-29 决定）

### 10.1 先纠正一个错误结论

本文档早期版本断言「`try/catch` **完全没实现**」。**这个说法是错的** ——
它只查了 VM 前端就下了结论。实测发现 **native 后端反而实现了一半**：

| 写法 | VM | native |
|---|---|---|
| `try { } catch { }`（无绑定） | ❌ 语法错误 | ✅ **能编译能跑** |
| `try { } catch e { }`（引用 `e`） | ❌ 报错 | ❌ C++ `'e' was not declared` |
| `try { panic() } catch e { }` | ❌ | ❌ C++ `'panic' was not declared` |

原因：`NativeBackend.hpp` 有 **7 处** `dynamic_cast<const ast::TryStmt*>`，
`parser.hpp:408` 也真的调 `tryStatement()`。所以 AST 里的 `TryStmt`
**不是死代码** —— 它被 native 用了。（我一度准备删掉它，构建立刻失败，
这正好证明它有依赖。）

**教训**：这次差点因为「只验了一侧」就删掉一个在用的节点。
凡是「某功能未实现」的判断，必须两侧都跑过才能下结论。

### 10.2 但 native 那套也是死的

| 检查 | 结果 |
|---|---|
| `a[99]` 越界 | 返回 `nil`，**不抛** |
| `m["missing"]` | 返回 `nil`，**不抛** |
| `1 / 0` | 返回 `0`，**不抛** |
| `eko_runtime.h` 里的 `throw` | **0 处** |

native 确实生成了真正的 C++ `try { } catch (...) { }`（已用 `--emit-cpp` 确认），
但**运行期没有任何东西会抛**（`NativeBackend.hpp` 里那 7 处 `throw` 是编译期错误）。
所以 `catch` 块**永远进不去**。

另外 `parser.hpp:702` 的 `if (check(TokenKind::IDENTIFIER)) advance();`
把 catch 绑定名**直接吃掉却不保存** —— 所以 `catch e { print(e) }` 生成的 C++ 里
`e` 根本不存在。

**净结论：native 的 try/catch 是一个语法完整、语义为空壳的映射。**
两个后端加起来，用户**没有任何办法真正捕获一个异常**。

### 10.3 `defer f()` —— 此前被误记为不可用

实测**完整可用**：

| 场景 | 结果 |
|---|---|
| LIFO 顺序（先注册后执行） | ✅ |
| 提前 `return` 时仍执行 | ✅ |
| 带参数 `defer a(1, 2)` | ✅ |
| 循环内累积 | ✅ |
| 函数外使用（正确报错） | ✅ |

唯一小缺口：`defer print("x")`（非函数调用形式）——
但 Go 本身也要求 `defer` 后接函数调用，所以这不算缺陷。
**所以 `defer` 不需要任何决策，它早就实现了。**

### 10.4 决定与实施

| 项 | 决定 | 实施 |
|---|---|---|
| `select` | **规格标注未实现**，删掉承诺 | `SemanticAnalyzer::analyze()` 前置扫描 + `Compiler::parseStatement` 双保险；`op_select` 空壳改为显式报错并注明不可达 |
| `try`/`catch` | **从规格删除，遵循 Go 语义** | 同上，报错文案直接指向「用 error 返回值 + panic/recover」 |
| `recover()` | **标注不可用** | 编译期明确报错，不再静默返回 `nil` |
| `defer` | 无需决策 | 仅文档订正 |

**报错必须放在 `SemanticAnalyzer` 而不是只放 `Compiler`**：
`isStatementStart()` 把 `TRY`/`CATCH` 列为语句起始，于是 `catch e` 里的 `e`
被当成一条表达式语句，**未声明变量检查先报错**：
```
改之前:  [3:9]: Variable 'e' not declared      ← 完全指错地方
改之后:  [1:1]: 'try/catch' 不受支持：eko 语言不提供异常捕获，请用 error 返回值 + panic/recover
```

### 10.5 保留的东西

- **Lexer 里 `try`/`catch`/`select` 关键字保留** —— 它们继续当保留字，
  用户写 `try = 1` 仍会被拦下，而不是变成一个普通变量名。
- **`ast::TryStmt` 保留** —— native 在用（见 §10.1），删了直接构建失败。
  已在节点旁加注释说明「catch 绑定未被保存」这个已知缺陷。
- **`OP_SELECT` 保留占号** —— 将来若实现 select，前置条件是
  `ast.hpp` 补 channel 收发节点（现在连 `SelectStmt` 都没有）。

### 10.6 两种 select 别搞混

本文档与规格里说的「`select` 未实现」，指的是**语言的 select 语句**
（多路等待 channel）。它与 I/O 层的 `select`/`poll`（socket 就绪事件通知）
**完全无关** —— 后者是另一套东西，规格里另有章节讨论 socket 的就绪等待。
