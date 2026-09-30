# 零验证特性核查：`panic` / `input` / `cap` / `recover`

> 2026-09-30。起因是 `doc/verify-testsuite.md` §3.1 查到三个
> 「文档声称可用、但 110 个测试文件里零调用」的特性。
>
> **本文档的全部结论都是实测出来的**，每条都有可复跑的命令。
> 复跑：
>
> ```
> python test\verify_panic_input.py --target both    # panic / input / recover，22 项 × 两侧后端
> python test\run_all_expected.py --only cap_semantics                    # cap，VM
> python test\run_all_expected.py --target native --only cap_semantics    # cap，native
> ```

---

## 0. 一句话结论

| 特性 | 情况 | 一句话 |
|---|---|---|
| **`cap()`** | **B** | 实现了，但**它是 `len` 的别名不是容量**，且两侧一致。加了 11 项断言 + golden。 |
| **`panic()`** | **C** | VM 完整可用；**native 根本没实现**，用到它的程序在 native 下编译不过。已标 **P0**。 |
| **`input()`** | **C/A 混合** | 只有一个语句形态在 VM 上可用（还要 `--skip-semantic`）；表达式形态**真没实现**；native 侧多处编不过。 |
| **`recover()`** | **核实为正确** | 文档说不可用，实测确实不可用。**报告这一项没有错**。 |

另外查到两件事：38 个静默跳过用例的**完整清单和跳过条件**；以及一个我自己的
测量错误（下面 §5），值得记下来。

---

## 1. 实测状态表

「parser」列 = 词法/语法能否解析；「VM」列 = VM 后端能否执行；
「native」列 = native 后端能否执行。三列分开是因为**三者的失败原因完全不同**：
parse 阶段就挂 = 功能没做；能 parse 但生成 C++ 挂 = 代码生成缺陷。

### 1.1 `cap()`

| 场景 | parser | VM | native |
|---|---|---|---|
| `cap([1,2,3])` | ✅ | ✅ `3` | ✅ `3` |
| `cap("abcd")` | ✅ | ✅ `4` | ✅ `4` |
| `cap({"a":1,"b":2})` | ✅ | ✅ `2` | ✅ `2` |
| `cap([])` | ✅ | ✅ `0` | ✅ `0` |
| `cap(42)` | ✅ | ✅ `0`（不报错） | ✅ `0` |
| 扩容后 `cap` | ✅ | ✅ 仍等于 `len` | ✅ 同 |
| 切片 `cap` | ✅ | ✅ 切片自身长度 | ✅ 同 |

**两侧逐字节一致。** 但它不是文档暗示的「容量」：

| 断言 | `cap` 实测 | Go 的 `cap` |
|---|---|---|
| `cap(a) == len(a)` 对每个容器 | ✅ 恒等 | ❌ 扩容后 `cap > len` |
| 切片 `src[1:4]`（src 长 6）的 `cap` | `3` | `5`（原数组剩余容量） |
| `cap(x) - len(x)` | 恒为 `0` | 不恒为 0 |

根因是字面意义上的别名，两侧都是：

```
Compiler.hpp:1131        emit(OP_LEN);              // cap(slice) - 降级：len 就是 cap
NativeBackend.hpp:1273   else if (name == "cap")  callee = "eko_len";   // VM 侧 cap 降级成 len
```

**处理**：新增 `test/test_cap_semantics.eko`（11 节）+ `.expected`，
并订正 `docs/语言技术文档.md:534` 容器行 —— 原文只把 `cap` 和
`append`/`len`/`has`/`delete` 并列写成「容器能力」，没说它恒等于 `len`。

### 1.2 `panic()`

| panic 的值 | parser | VM | native |
|---|---|---|---|
| `"boom"` | ✅ | ✅ stderr `panic: boom`，rc=1 | ❌ **COMPILE-FAIL** |
| `42` | ✅ | ✅ `panic: 42` | ❌ COMPILE-FAIL |
| `3.5` | ✅ | ✅ `panic: 3.5` | ❌ COMPILE-FAIL |
| `true` | ✅ | ✅ `panic: true` | ❌ COMPILE-FAIL |
| `{"code":1}` | ✅ | ✅ `panic: {code: 1}` | ❌ COMPILE-FAIL |
| `[1,2]` | ✅ | ✅ `panic: [1, 2]` | ❌ COMPILE-FAIL |
| **空参 `panic()`** | ✅ | ⚠️ **rc=0，静默无操作** | ❌ COMPILE-FAIL |
| `defer` 是否执行 | — | ❌ **不执行**（已钉死） | 不可测（编不过） |
| panic 后代码是否执行 | — | ❌ 不执行 | 不可测 |

**P0 缺口：native 侧 `panic` 完全没有实现。** 生成代码长这样：

```cpp
panic(EkoValue::string_("boom"));   // ← 这个 panic 根本不存在
```

g++ 报错：

```
error: 'panic' was not declared in this scope
   91 |     panic(EkoValue::string_("boom"));
```

根因两条：`NativeBackend.hpp` 里 `panic` 命中 **0 次**（没做名字映射），
`eko_runtime.h` 里 `panic` 命中 **0 次**（runtime 没这个函数）。
两侧都缺，且 `NativeBackend.hpp` 那侧的缺更显眼 —— 同一个文件 1271 行有
`else if (name == "input") callee = "eko_input";`，说明映射表是存在的，
只是没往里加 `panic`。

**处理**：
1. 订正 `docs/语言技术文档.md:542` 异常行 —— 原文只写「`panic(v)` 可用」，
   **没说这仅限 VM**。这是本轮最该改的一行：一个 native 用户照文档写
   `panic`，会在编译阶段撞上一个完全看不懂的 g++ 错误。
2. 新增 `test/verify_panic_input.py`，10 项 panic 断言把上述每一条钉住。
3. 空参 `panic()` 的静默无操作也钉住了（`err_not=["panic"]` + `vm_rc=0`），
   因为**这是缺陷不是规范**，钉住它是为了将来有人修的时候能看见。

### 1.3 `input()`

| 形态 | parser | VM（默认） | VM（`--skip-semantic`） | native |
|---|---|---|---|---|
| `input 变量名` | ✅ | ❌ `Variable 'x' not declared` | ✅ **可用** | ❌ `'x' was not declared` |
| `input("提示语")` | ✅ | ✅ | ✅ | ❌ `no matching function for eko_input(EkoValue)` |
| `input()` 裸语句 | ✅ | ✅ 但**读到的值被丢弃** | ✅ | ✅ 同 |
| `var s = input()` | ✅ | ❌ 未声明标识符 | ❌ **仍然不通** | ❌ 表达式形式不支持 |
| `print(input())` | ✅ | ❌ | ❌ | ❌ |
| `return input()` | ✅ | ❌ | ❌ | ❌ |

这张表里有**三个不同的失败**，得分开看：

**（a）`input 变量名` 被语义守卫误杀 —— 守卫的问题，不是实现的问题。**
编译器 `Compiler.hpp:2509 parseInputStatement` 明确实现了这个形态
（`input name` → `OP_INPUT` + `OP_STORE_LOCAL/GLOBAL`）。
但 `SemanticAnalyzer` 扫到 `input name` 时把 `name` 当未声明变量。
加 `--skip-semantic` 同一份代码就通了 → **编译器侧是好的**。
判据：同一段代码在两种模式下的差异，区分「没实现」和「守卫挡错」。

**（b）表达式形态是真没实现，不是守卫挡错。**
`var s = input()` 加 `--skip-semantic` **仍然不通**。
说明词法层把 `input` 归为 `TokenKind::INPUT`（`Lexer.hpp:279`，是关键字，
不是 `IDENTIFIER`），而表达式位置不处理这个 token。
判据：加 `--skip-semantic` 前后都失败，才算「真没实现」。

**（c）native 侧有两处独立的代码生成缺陷：**

```cpp
// input("who? ")  →  runtime 里只有 eko_input() 和 eko_input(const std::string&)
eko_input(EkoValue::string_("who? "));
// error: no matching function for call to 'eko_input(EkoValue)'
//        there are 2 candidates

// input name  →  目标变量根本没声明
name = eko_input();
// error: 'name' was not declared in this scope; did you mean 'tzname'?
```

这两条都是「生成器少做了一件事」：第一处该把 `EkoValue` 转成
`std::string`（或加一条 `eko_input(const EkoValue&)` 重载），
第二处该先 `declareVar` 再赋值。

**处理**：
1. 订正 `docs/语言技术文档.md:543` IO 行 —— 原文「`print`、`input`」
   并列，读起来是两个都完全可用的特性。实际 `input` 只有一个形态在 VM 上
   能用，且需要 `--skip-semantic`。
2. `test/verify_panic_input.py` 里 8 项 input 断言，把上面三种失败分开钉住。

### 1.4 `recover()` —— 核实报告这一项是正确的

| 场景 | parser | VM | native |
|---|---|---|---|
| `recover()` | ✅（识别为调用） | ❌ 明确诊断 | ❌ COMPILE-FAIL |
| `defer f()` 里 `recover()` | ✅ | ❌ 明确诊断 | ❌ COMPILE-FAIL |
| `recover()` + `--skip-semantic` | ✅ | ❌ **仍然拦** | — |

VM 的诊断原文：

```
错误 [1:9]: recover() 尚不可用：panic 目前直接终止程序，不支持 defer 栈展开，
也取不到 panic 值
```

注意是「**尚**不可用」不是「暂不可用」（我第一版断言写错，抄成了「暂」，
被自己的测试抓出来了）。

`--skip-semantic` 下仍然拦，说明这个诊断在 `Compiler.hpp:1065` 里
**主动发出**，不是靠语义分析碰巧拦住的 —— 也就是说「recover 不可用」
是刻意的设计决定，不是遗漏。

native 侧不是明确诊断，而是生成裸 `recover()` 导致
`'recover' was not declared in this scope; did you mean 'remove'?`
—— 这个信息对使用者没用（他不知道 `recover` 在 eko 上不可用）。

**`doc/verify-testsuite.md` 第 300 行「文档称不可用 —— 这一项零覆盖是正确的」
核实无误。** 我没有改它，只是把「正确」的依据（编译器主动诊断）补进了
`verify_panic_input.py` 的用例注释。

### 1.5 顺带：`panic` / `input` / `cap` / `recover` 在 110 个 .eko 里的真实命中

去掉注释后按调用模式匹配（`\bpanic\s*\(` 等）：

```
panic   0 个
input   0 个
cap     0 个
recover 0 个
```

`verify-testsuite.md` 的结论核实无误。注意 `input` 我匹配的是
`\binput\s*[\(\s]`（带括号**或**空白），因为语句形态 `input x` 不带括号，
只匹配 `input(` 会漏掉它 —— 结果仍然是 0。

---

## 2. 38 个静默跳过的用例

### 2.1 跳过条件

`test/run_all_expected.py:149-150`：

```python
names = sorted(f for f in os.listdir(HERE)
               if f.endswith(".eko") and os.path.exists(os.path.join(HERE, f[:-4] + ".expected")))
```

**只收录「`.eko` 与 `.expected` 同时存在」的文件。** 缺 `.expected` 的
`.eko` 直接不进 `names`，因此：

- 没有任何 warning
- 汇总行仍然打 `==== N cases: ... ====`，`N` 就是被收录的数量
- 读起来像「全套件就这些」，实际是**能测的那部分**

跳过与 `.eko` 的内容无关 —— 不看语法、不看是否该测，**纯粹看文件在不在**。
实测：`test/` 下 110 个 `.eko`、73 个 `.expected`（含我本轮新增的 1 个），
**38 个 `.eko` 因缺 golden 被排除**。

### 2.2 完整清单（38 个）

按「是什么」分类，不是按文件名顺序：

**A. 名字像正式用例但没 golden —— 18 个**
这些是最值得补的：看起来是有意写的功能测试，只是漏了 golden。

| 文件 | 首行内容 | 大小 |
|---|---|---|
| `test_closure.eko` | `func outer() {` | 117 B |
| `test_go_features.eko` | `x := 10` | 835 B |
| `test_net_concurrent.eko` | `func handle(conn) {` | 1183 B |
| `test_ir_basic.eko` | `var x = 1 + 2;` | 133 B |
| `test_ir_func.eko` | `func add(a, b) {` | 145 B |
| `test_range2.eko` | `x := 1` | 77 B |
| `test_range_simple.eko` | `arr := [10, 20, 30]` | 82 B |
| `test_short_decl.eko` | `x := 10` | 19 B |
| `test_simple_add.eko` | `print(1 + 2)` | 14 B |
| `test_colon_assign.eko` | `x := 10` | 19 B |
| `test_int.eko` | `var x = int("123")` | 30 B |
| `test_int2.eko` | `var s = "123"` | 51 B |
| `test_int_str.eko` | `n := int("123")` | 27 B |
| `test_int_val.eko` | `n := 123` | 20 B |
| `test_var.eko` | `var x = 10` | 22 B |
| `test_defer_min.eko` | `print("before")` | 81 B |
| `test_ast.eko` | `func fib(n) {` | 673 B |
| `test_ast2.eko` | `func demo() {` | 148 B |
| `test_bad.eko` | `func broken() {` | 71 B |
| `test_bad_bare.eko` | `func noop() {` | 341 B |

（这一类 20 个，我把 `test_ast2`/`test_bad`/`test_bad_bare` 单列出来了 ——
它们名字像用例，但从名字和首行看是「故意写坏」的程序，
很可能是给 `--skip-semantic` 之类的手动实验用的，不该有 golden。）

**B. 明显是草稿/探针 —— 13 个**

`cmp.eko` `debug.eko` `g.eko` `gc_churn.eko` `gc_oom.eko` `ifx.eko`
`min2.eko` `min3.eko` `probe_map_member.eko` `probe_speed_arith.eko`
`probe_speed_call.eko` `probe_speed_loop.eko` `probe_speed_str.eko`
`probe_speed_str12.eko` `rec.eko` `simple.eko` `func_demo.eko`
`func_full.eko`

`probe_speed_*` 5 个是性能探针，本来就不该有 golden（输出依赖机器）。
`gc_oom` / `gc_churn` 是压力测试，同样不该进 golden 体系。

**C. 统计**

| | 数量 |
|---|---|
| `test/` 下 `.eko` 总数 | 110 |
| 有 `.expected`（会被跑） | 73 |
| 缺 `.expected`（静默排除） | **38** |
| 其中文件名以 `test_` 开头 | 19 |
| 孤儿 `.expected`（无对应 `.eko`） | **0** |

> 上一轮我统计孤儿 `.expected` 时写成 `f[:-8]`，而 `".expected"` 是 9 个字符，
> 于是得出「72 个孤儿」这种荒谬结论。正确做法是 `f[:-9]`。
> 重算结果是 **0 个孤儿** —— 72 个 golden 全都有对应的 `.eko`。
> 这条记下来是因为「切片长度算错」在 Python 里不会报错，
> 只会安静地给你一个错误的数。

---

## 3. 我做了什么改动

### 3.1 文档（3 行，都在 `docs\语言技术文档.md`）

| 行 | 改动 |
|---|---|
| 534（容器） | 标注 `cap(x)` **恒等于 `len(x)`**、是 `len` 的别名；列出三条与 Go 的差异。 |
| 542（异常） | 标注 `panic(v)` **仅 VM 可用，native 未实现（P0）**；补「defer 不执行」；补空参 `panic()` 静默无操作。 |
| 543（IO） | 标注 `input` 只有「语句+目标」形态在 VM 可用、且需 `--skip-semantic`；表达式形态真没实现；native 侧两处生成缺陷。 |

同时在 542 行补了一句：`recover()` 的不可用性已复核确认，
且是编译器主动诊断（`--skip-semantic` 下仍拦）。

**没有动** `doc/` 下的三份报告 —— 那是别人的产出。
`verify-testsuite.md` 关于 `recover()` 的结论经核实正确，无需修改。

### 3.2 新增测试（3 个文件，都不改现有用例）

**`test/test_cap_semantics.eko` + `.expected`** —— 11 节，`cap` 在
数组 / 扩容后 / 空数组 / 字符串 / map / 切片 / 嵌套 / 字面量 /
非容器 / 空串 / `__` 前缀键 上的行为，外加一条恒等式
`cap(x) - len(x)` 对每个容器都是 0。
VM 与 native 各跑一次都通过。

**golden 是手工算的，不是抓输出存的。** 依据是「`cap` 就是 `len`」
这个从源码读出来的结论（`Compiler.hpp:1131` 发射 `OP_LEN`），
加上 `len` 本身已被 73 个 golden 覆盖的事实。例如第 6 节
`src` 是 6 个元素、`src[1:4]` 是 3 个元素，所以期望 `cap= 3  len= 3`；
第 10 节 `{"__type": "T", "vis": 1}` 只有 1 个可见键，所以期望 `cap= 1`。

**`test/verify_panic_input.py`** —— 22 项断言 × 两侧后端 = 44 checks。
**为什么不能用 golden 文件机制**，这是本轮的一个方法论收获：

1. `panic` 的正确行为就是**非零退出**，而 `run_all_expected.py` 的判定是
   「rc == 0 且 stdout 与 golden 逐字节相同」。**一个正确 panic 的程序
   永远不可能通过那套机制。**
2. `panic` 的关键信息在 **stderr**（`panic: <值>`），而 `run_all_expected`
   只比对 stdout。
3. `input` 需要 **stdin**，而 `run_all_expected` 不喂 stdin ——
   任何用到 `input` 的程序在那里只会读到 EOF，测的是 EOF 分支。

所以改成断言式：每条用例写死期望的 rc / stdout 片段 / stderr 片段，
期望值来自 `docs\语言技术文档.md` 的语义定义和语言本身的常识
（例如「Go 的 `panic` 不执行 defer」这条来自 Go 语义，
`panic("boom")` 后 `print("B")` 不该执行来自「panic 终止程序」这条）。

**期望 rc 写成 `COMPILE-FAIL` 的那几条是在钉缺口，不是认可它。**
一旦有人把 native 的 `panic` 补上，这些断言会失败并提醒同步改文档 ——
这正是我们想要的方向。反过来，如果按当前行为写成「native 编译失败是正常的」，
那就等于把 bug 钉死成规范。

---

## 4. 还剩什么（供后续决策，本轮未做）

按价值排序。**都不在本次授权范围内**（只允许改 `docs\` 和加测试，
不许改 `interpreter\`）。

| 优先级 | 事项 | 为什么 |
|---|---|---|
| **P0** | native 补 `panic` | 一个文档声称可用的特性，在主线后端完全不能用。改动面很小：`NativeBackend.hpp` 的映射表加一行 + `eko_runtime.h` 加一个 inline。 |
| **P0** | native 补 `input` 的两条生成路径 | 一处缺重载、一处缺变量声明，都是生成器少做一步。 |
| P1 | SemanticAnalyzer 认 `input <目标>` | 这样 `input` 才有可用的默认路径（现在必须加 `--skip-semantic`）。 |
| P1 | `panic()` 空参改成终止 | 现在静默无操作，是最阴险的一类 bug：写错了不报错。 |
| P1 | `run_all_expected.py` 对跳过用例给一行提示 | 现在 38 个用例被静默排除，汇总行读起来像全套件。 |
| P2 | A 类 20 个疑似正式用例补 golden | 多数只有一两行，golden 可以手工判定。`test_bad*` / `probe_speed_*` / `gc_*` 建议**明确排除**而不是留着不管。 |
| P2 | `input` 表达式形态 | 需要把 `INPUT` token 在表达式位置也处理掉，工作量比前几条大。 |

---

## 5. 附：一次自己犯的错（测量错误，不是结论错误）

第一轮探测我得出「native 侧全挂」——`panic`、`cap`、`input`、`recover` 无一例外，
看起来像「native 后端大面积崩坏」。**结论是错的。**

根因：`main.cpp:329` 的 g++ 命令里 include 路径是**相对路径**
`-Iinterpreter/backends`，而我的探测脚本把工作目录设成了临时目录。
`g++` 找不到 `eko_runtime.h`，于是所有 native 用例都报
`fatal error: eko_runtime.h: No such file or directory`。

真实的失败率没那么高，而且失败**分两类**（找不到头文件 = 我的环境问题；
`'panic' was not declared` = 真的缺陷）。把这两类混在一起，
会得出「native 全面崩坏」这种比真实情况严重得多的结论，
进而可能导致有人去修一个不存在的系统性问题。

判据：**报错信息指向的路径在你的工作区之外，就先怀疑自己的测量方法。**

另有两处同类小错，一并记下：

- 断言里把 VM 的诊断原文「recover() **尚**不可用」抄成了「**暂**不可用」，
  被自己的测试抓出来。断言里引用诊断原文时，只引到不会被措辞改动
  误伤的程度（我最后只断言 `recover()` 和 `不可用` 两段）。
- 统计孤儿 `.expected` 时把 `".expected"`（9 字符）切成 `f[:-8]`，
  得出「72 个孤儿」。正确的是 `f[:-9]`，真实结果 **0 个**。
  Python 的切片长度算错不会报错，只会安静地给出一个错误的数 ——
  所以任何计数都必须交叉验证一次。

---

## 6. 核对清单

```
python test\verify_panic_input.py --target both
  → ==== 44 checks: 44 passed / 0 failed ====

python test\run_all_expected.py --only cap_semantics
  → ==== 1 cases: 1 passed / 0 failed (vm) ====

python test\run_all_expected.py --target native --only cap_semantics
  → ==== 1 cases: 1 passed / 0 failed (native) ====
```

新增文件：

```
test\verify_panic_input.py         （新增，22 项断言，两侧后端）
test\test_cap_semantics.eko        （新增，11 节）
test\test_cap_semantics.expected   （新增，手工算出）
```

改动的文档行：`docs\语言技术文档.md` 的 534 / 542 / 543。

**未改动**：`interpreter\` 下任何源码；任何现有 `test_*.eko` /
`test_*.expected`；`doc\` 下的三份既有报告；git 未做任何 add / commit /
reset / stash。