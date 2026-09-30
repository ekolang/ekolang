# 双后端逐例差分结果：72（实测 73）个 golden 用例

> 日期：2026-09-30
> 执行：agent-diff2 线（未参与 native 后端实现，未参与测试框架建设）
> 目的：把「native 从跑过变成验证过」。判据是**两个后端的 stdout 逐行互比**，
> 不是「各自过没过 golden」。
> 全程**未修改** `interpreter/` 下任何文件、**未修改**任何 `.expected`、
> 未 `git add/commit/reset/stash`。

---

## 0. 结论摘要

| 口径 | 结果 |
|---|---|
| 有 `.expected` 的用例数 | **73**（测量期间从 72 变成 73，见 §8） |
| 两端 stdout **逐字节相等** | **69** |
| 两端 stdout **不等** | **4** —— 2 个 native 跑不起来 + 1 个并发行序 + 1 个 golden 本身在漂移 |
| **silent divergence（两端都过 golden 但输出不同）** | **0 个，且数学上不可能出现**（§2） |
| 双侧都 rc≠0 | **0 个**（4 个双侧拒绝的用例都没有 golden，见 §4.3） |
| 真正的 P0：两端一致但**共同错** | **抓到 3 个**（§7） |

**一句话**：两个后端在能跑的用例上**没有一处行为分叉**。真正的风险不在这条轴上，
而在「两端一起错」和「根本没被测到」这两条轴上，而现有工具一条都看不见。

---

## 1. 测量坐标（先钉死，后面每条结论都挂在这个坐标上）

| 对象 | 身份 |
|---|---|
| 编译器（我编，只读 `interpreter/`） | `build\agent-diff2\ekoc_new.exe` **19:11:16** sha256 **09bf30de99bd8156** |
| native 运行时头 | `interpreter\backends\eko_runtime.h` **13:47:15** 67240 字节 |
| 共享 `interpreter\ekoc.exe` | 19:12:43 sha256 `bf3f9bb035386fd0`（**别人编的，本报告全程未用它**） |
| HEAD | `8dd758b` |
| 三向取证落盘 | `build\agent-diff2\capture72.json` **19:27:19** |

**为什么用自己编的二进制**：共享 `ekoc.exe` 在测量期间被换过（14:13:40 → 19:12:43），
拿它当基线会把「基线漂移」误记成「语义分歧」。`diff_backends.py:472-477` 有指纹
前后对比并报告，本报告的指纹是我自己加在 `capture72.py` 里的。

**为什么中途改 `Compiler.hpp` 不影响本报告的数据**：
`Compiler.hpp`（19:17:10）和 `parser.hpp`（19:17:01）确实在我的运行期间又被 struct
那条线改过。但 native 的两个阶段是分开的：

- **编译阶段** = 读 `.eko` 生成 `.gen.cpp`，走的是我**冻结的** `ekoc_new.exe`，不吃磁盘上的 `Compiler.hpp`
- **g++ 阶段** = 只吃 `.gen.cpp` + `eko_runtime.h`。`.gen.cpp` 的 `#include` 列表实测只有
  `<iostream> <string> <vector> <map> <memory> <cmath> <sstream>` + `"eko_runtime.h"`，
  而 `eko_runtime.h` 全程未变

所以本报告每一格数据都只由 `09bf30de99bd8156` + `eko_runtime.h@13:47:15` 决定，可复现。

---

## 2. 你要求的 P0 那一类，在数学上是空集

设 `H(x)` 是 stdout 归一化（CRLF→LF）后的 sha256 前 16 位，`g` 是 golden 的哈希。

「两端都过 golden」即 `H(vm) == g` 且 `H(native) == g`。
由**等式的传递性**直接得 `H(vm) == H(native)`，即两端输出必然逐字节相等。

```
两端都过 golden  ⇒  H(vm) = g = H(native)  ⇒  H(vm) = H(native)
```

所以「**两端都过 golden 但输出不同**」不是「少见」，而是**不可能**。
`diff_backends.py:26-30` 的注释已经写了这个退化，结论一致。

### 2.1 真正存在的那一类，叫「两端一起错」

它的形式是：

```
H(vm) = H(native) = g      三者全等
但 g 本身是错的            ← 没有任何差分工具能抓
```

这一类**只能靠独立算出期望值来破**。`verify-testsuite.md` 已查明 72 个 golden 里
**只有 11 个可证明**（10 个 `test_unit*` 由 `test\gen_unit_tests.py` 独立算出，
`test_struct_decl` 曾与实现相抵触而失败）。**剩 61 个不可判定。**
我在 §7 抓到了这一类里的 3 个实例。

---

## 3. 逐例对照表

`VM rc` / `native rc` 是子进程退出码。`—` 表示该侧没跑起来，比对无意义。
`VM==golden` 用的是**严格逐字节**比较；`test_goroutine` 的 golden 另有
「忽略行序」的约定（见 §6.2），表里的 `否` 是严格口径。

| # | 用例 | VM rc | native rc | VM==native | VM==golden | native==golden | 判定 |
|---|------|-------|-----------|------------|------------|----------------|------|
| 1 | `test2.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 2 | `test_arith_coerce.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 3 | `test_astar.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 4 | `test_builder_pattern.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 5 | `test_cap_semantics.eko` | 0 | 0 | 是 | **否** | **否** | 两端一致，但都不等于 golden（golden 在漂移，见 §8） |
| 6 | `test_chan_type.eko` | 0 | **1** | — | 是 | — | native 跑不起来（§5） |
| 7 | `test_channels.eko` | 0 | **1** | — | 是 | — | native 跑不起来（§5） |
| 8 | `test_class_map.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 9 | `test_cmp.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 10 | `test_composite.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 11 | `test_control_flow.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 12 | `test_coroutine_args.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 13 | `test_debug.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 14 | `test_defer.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 15 | `test_defer_args.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 16 | `test_delete.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 17 | `test_factory.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 18 | `test_feature_for_var.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 19 | `test_feature_func.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 20 | `test_feature_nested_for.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 21 | `test_feature_string.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 22 | `test_fixed_bugs.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 23 | `test_flyweight.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 24 | `test_for_segments.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 25 | `test_forward_ref.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 26 | `test_func_demo.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 27 | `test_g.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 28 | `test_goroutine.eko` | 0 | 0 | **否** | **否** | **否** | 并发行序差异，内容相同（§6.2） |
| 29 | `test_has.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 30 | `test_has_scope.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 31 | `test_ifx.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 32 | `test_import.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 33 | `test_incdec.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 34 | `test_lang_fixes.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 35 | `test_map_order.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 36 | `test_map_read_purity.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 37 | `test_math.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 38 | `test_mathlib.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 39 | `test_memento.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 40 | `test_multi_assign.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 41 | `test_multi_return.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 42 | `test_native_features.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 43 | `test_native_gaps.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 44 | `test_net.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 45 | `test_num_semantics.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 46 | `test_object_identity.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 47 | `test_pool_exhaust.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 48 | `test_print_multi.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 49 | `test_range.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 50 | `test_range_map.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 51 | `test_rec.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 52 | `test_sample.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 53 | `test_simple.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 54 | `test_singleton.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 55 | `test_slice.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 56 | `test_state_machine.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 57 | `test_struct_decl.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 58 | `test_t7a.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 59 | `test_trailing_comma.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 60 | `test_type_conv.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 61 | `test_unit01_arith_add.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 62 | `test_unit02_arith_sub.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 63 | `test_unit03_arith_mul.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 64 | `test_unit04_arith_div.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 65 | `test_unit05_vars.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 66 | `test_unit06_while.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 67 | `test_unit07_compare.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 68 | `test_unit08_compound.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 69 | `test_unit09_assign_chain.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 70 | `test_unit10_float.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 71 | `test_valrep.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 72 | `test_vm.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |
| 73 | `test_vm_fixes.eko` | 0 | 0 | 是 | 是 | 是 | 两端一致 |

表格数据来源：`build\agent-diff2\capture72.json`（每例都带 `.eko` / golden /
VM stdout / native stdout 四份输入各自的 sha256，可逐格独立复核）。

### 3.1 独立的第二轮交叉验证

为了不把结论压在单一工具上，同一批用例我用另外两个入口各跑了一遍：

```
$ EKO_BIN=build\agent-diff2\ekoc_new.exe python test\run_all_expected.py
==== 73 cases: 73 passed / 0 failed (vm) ====
   （19:13 那轮是 72 cases: 72 passed —— test_cap_semantics 当时还不存在，见 §8）

$ EKO_BIN=build\agent-diff2\ekoc_new.exe python test\run_all_expected.py --target both
  both-ok    70
  vm-only     2      test_chan_type.eko, test_channels.eko
  vm-bad      0
  both-bad    0
==== 72 cases: 70 both-ok / 2 need attention ====
   （同上，这一轮跑在 test_cap_semantics 加入之前）

$ EKO_BIN=build\agent-diff2\ekoc_new.exe python test\diff_backends.py
合计: 91 例  |  一致: 85  |  分歧: 0  |  均拒绝(负面测试): 4  |  不可判定: 2
  · 原始 stdout 逐字节相等的用例: 84 个
  · 原始不等、归一化后才相等: 1 个  test_goroutine.eko
  · ekoc 指纹全程未变（09bf30de99bd）
```

三个入口的结论一致：**分歧 0 个**。`diff_backends.py` 那一轮多出的 19 个用例
是**没有 golden** 的（`test/agent-structmin/`、`test/agent-chanmin/` 等新目录
不在它的 glob 范围内，见 §4.2），它们同样零分歧。

---

## 4. 三类分类汇总

| 类别 | 数量 | 用例 |
|---|---|---|
| **A. 两端都过 golden 且输出一致** | **70** | 表中除下面 3 个之外的全部 |
| **B. 两端都过 golden 但输出不同** | **0** | 数学上不可能（§2） |
| **C. 两边都不过** | **0** | 见 §4.3 |

不属于这三类的 3 例，逐个说明：

| 用例 | 归类 | 为什么单列 |
|---|---|---|
| `test_chan_type.eko` | native 单侧未实现 | 见 §5 |
| `test_channels.eko` | native 单侧未实现 | 见 §5 |
| `test_goroutine.eko` | 端序差异，内容相同 | 见 §6.2 |
| `test_cap_semantics.eko` | 分类 A，但 golden 本身在漂移 | 见 §8 |

（上表 4 行，A 类里含 `test_cap_semantics`，因为它两端确实一致。）

### 4.1 「能跑 / 不能跑」清单（诚实边界）

- **能跑且两端一致**：70 例
- **native 跑不起来**：2 例（`test_chan_type`、`test_channels`），原因单一且明确，见 §5
- **没有任何用例是「VM 跑不起来而 native 能跑」** —— native 覆盖面 ≥ VM，反向没有缺口

### 4.2 覆盖边界（差分工具看不见的部分）

`diff_backends.py:290-291` 只 glob `test_*.eko`。后果有两个，都实测确认：

1. **漏掉 `test2`** —— 唯一不以 `test_` 开头的 golden 用例。
   我用 `capture72.py` 补上了（枚举规则与 `run_all_expected.py:149-150` 一致：
   任何 `.eko` + 同名 `.expected`）。结果：两端 rc=0、逐字节相同、且都等于 golden。
2. **不覆盖 `test/agent-structmin/`、`test/agent-chanmin/` 等子目录** ——
   这些是别的线正在加的用例，`Get-ChildItem test -Filter *.eko` 不递归。

### 4.3 「双侧都拒绝」的 4 例都在 golden 之外

`diff_backends.py` 报了 4 个「均拒绝」，逐一确认它们是**故意的负面测试**，
且**都没有 `.expected`** —— 所以「有 golden 但两端都 rc≠0」这类
「golden 无人验证」的情况实测为 **0 例**：

| 用例 | VM 报错 | 是否故意 |
|---|---|---|
| `test_ast.eko` | `错误 [34:5]: break/continue outside loop` | 是。`test_ast.eko:34-35` 在函数体顶层写了 `break;` / `continue;`，不在循环里 |
| `test_ast2.eko` | `错误 [7:5]: Variable 'arr' not declared` | 是。`test_ast2.eko:7` 是 `arr[1] += 7;`，`arr` 从未声明 |
| `test_bad.eko` | `错误 [2:13]: 期望表达式（遇到 ';'）` | 是。`var x = ;`。**两端连行:列都一致（2:13）** |
| `test_bad_bare.eko` | `错误 [10:1]: 'noop' 只能作为赋值或调用的左值` | 是。裸表达式作语句，两端都拒绝（措辞不同，语义相同） |

---

## 5. 两个 vm-only 的根因（区分三种情况里的哪一种）

你要求区分「native 编译失败 / 输出不同 / native 直接没实现」。实测是**第三种**，
并且比「没实现」更具体：**AST 里有节点，parser 里能造出来，但 native 的代码生成器
一个分支都没有，落到了兜底抛异常。**

### 5.1 症状

```
$ ekoc_new.exe --no-cache test\test_channels.eko
basic: 42 | fifo: 10 20 30 | expr: 7 | arith: 6 6 | viafunc: 99 | interleave: 1 2 3   (VM, rc=0)

$ ekoc_new.exe --target=native --no-cache test\test_channels.eko
原生编译错误: native backend 生成异常: native backend: 不支持的表达式类型   (rc=1, stdout 为空)
```

两个用例报的是**同一个错**。`test_chan_type.eko` 同样。

### 5.2 根因：`emitExpr` 少 3 个分支

`interpreter/ast/ast.hpp` 里的 `Expr` 子类共 **16** 个：

```
LiteralExpr, VariableExpr, MemberExpr, IndexExpr, RecvExpr, TypeExpr,
MakeChanExpr, SliceExpr, IncDecrExpr, UnaryExpr, BinaryExpr, AssignExpr,
CallExpr, TernaryExpr, MapExpr, ListExpr
```

`interpreter/backends/NativeBackend.hpp` 的 `emitExpr` 是一条 `dynamic_cast` 长链，
覆盖其中 **13** 个。**未被任何分支处理的恰好 3 个**：

| 节点 | `NativeBackend.hpp` 命中 | `parser.hpp` 命中（生产点） |
|---|---|---|
| `RecvExpr`（`<-ch`） | **0** | 1 处：`1037` |
| `MakeChanExpr`（`make(chan T, n)`） | **0** | 5 处：`1052` `1061` `1084` `1264` `1271` |
| `TypeExpr`（`chan T` 类型） | **0** | 11 处：`373` `1060` `1070` `1174` `1269` `1275` `1180` … |

三者全部落到兜底：

```cpp
// interpreter/backends/NativeBackend.hpp:1418
throw std::runtime_error("native backend: 不支持的表达式类型");
```

### 5.3 为什么是「整个文件编译失败」而不是「那一行失败」

`emitExpr` 是递归下降的发射器，异常一路抛回 `main`，所以**一个 channel 表达式
就让整份 `.eko` 的 native 编译作废**，stdout 为空、rc=1。
这也是 `diff_backends.py:233-244` 把它判成「不可判定」而不是「一致」的原因 ——
两边 stdout 都是空，逐行比对会显示「一致」，那是假绿。

### 5.4 五段最小复现（每一段单独触发同一处兜底）

| 用例 | 源码 | native 结果 |
|---|---|---|
| `make` | `ch := make(chan int, 2)` | 不支持的表达式类型 |
| 发送 | `ch := make(chan int, 2)` / `ch <- 1` | 同上 |
| 接收 | `ch := make(chan int, 2)` / `v := <-ch` | 同上 |
| 关闭 | `ch := make(chan int, 2)` / `close(ch)` | 同上 |
| 仅类型标注 | `var ch chan int` | 同上 |

最后一条单独测了对照，确认 `TypeExpr` **只在 chan 时才成为表达式**：

```eko
var x int = 1        →  native 输出 1     （正常）
var s str = "a"      →  native 输出 nil   （正常）
var ch chan int      →  native 抛「不支持的表达式类型」
```

对应 `parser.hpp:1174` 的 `TypeExpr::channel(...)` —— 普通类型标注走
`atTypeAnnotation()`（`parser.hpp:373`）被消解掉，只有 `chan T` 会被包成
`TypeExpr` 留在表达式位置。

### 5.5 更深一层：就算补了分支也没有落点

```powershell
Select-String -Path interpreter\backends\eko_runtime.h -Pattern 'chan'
# 命中 0 处
```

`eko_runtime.h`（67240 字节）里 `chan` 出现 **0 次** —— 没有 channel 运行时
可供发射。所以这是「AST 层已铺、codegen 层未铺、runtime 层未铺」的三层缺口，
不是一处 `if` 能补的。

参考：`ast.hpp:135-142` 的注释已经写明这是分步实施的预期中间态
（「`ch <- 1` 能进 AST 了，但 `make(chan int, 1)` 还进不来，所以端到端的 channel
仍然跑不通」），并且指向 `docs/tech/14-channel-ast-change-surface.md`。

### 5.6 判断：这是 native 缺口，不是语言限制

VM 侧完整支持，且是内建路径：`Opcode.hpp:111-114` 有
`OP_CHAN_MAKE` / `OP_CHAN_SEND` / `OP_CHAN_RECV` / `OP_CHAN_CLOSE`，
`Compiler.hpp:966-975` 发射它们。**native 是 AOT 主线，所以这是主线上最大的一块缺口。**

---

## 6. silent divergence 清单

### 6.1 严格定义下：0 个

见 §2 的传递性论证。73 例里没有任何一例出现「两端都成功但输出不同且不是并发」。

### 6.2 唯一一例原始字节不等：`test_goroutine.eko`

这是全部 73 例里**唯一**两端 stdout 非逐字节相等的用例。

```
--- VM ---                        --- NATIVE ---                 --- golden ---
worker A done                    main: launched 5 workers       main: launched 5 workers
worker B done                    worker A done                  worker A done
main: launched 5 workers         worker B done                  worker B done
worker C done                    worker C done                  worker C done
worker D done                    worker D done                  worker D done
worker E done                    worker E done                  worker E done
```

**内容集合完全相同**，只是行序不同。

**判定：不是语义分歧。** 同一后端连跑 5 次就出现 4 种行序：

```
VM #1  worker A done | worker B done | worker C done | worker D done | worker E done | main: launched 5 workers
VM #2  worker A done | worker B done | worker C done | worker D done | main: launched 5 workers | worker E done
VM #3  worker A done | worker C done | worker B done | worker D done | main: launched 5 workers | worker E done
VM #4  main: launched 5 workers | worker A done | worker B done | worker C done | worker D done | worker E done
VM #5  main: launched 5 workers | worker A done | worker B done | worker C done | worker D done | worker E done
```

去重排序后 3/3 次完全相同。**行序是调度器的固有不确定性，不是行为分叉。**

这个用例的 `.eko` 第 1 行就写了 `// diff: unordered（顺序无关）`，
`run_all_expected.py:57` 的 `UNORDERED_MARKERS = ("diff: unordered", "顺序无关")`
据此对它改用集合比较。全部 73 个 golden 用例里，**只有 2 个**命中这个标记
（`test_goroutine` 和 `test_coroutine_args`），其中只有 `test_goroutine`
真的出现了行序差异。

> 顺带一个真实观察（不是分歧，但值得记）：VM 和 native 的**调度策略不同**。
> VM 那一轮里 2 个 worker 在 `main` 的 print 之前就跑完了，native 则是
> `main` 先打印。这是两个调度器的实现差异，输出内容不受影响。

---

## 7. 差分套件抓不到、但我抓到的三个「两端一起错」

这一节是本报告**真正的价值所在**。上面 70 例「两端一致」只说明两端行为相同，
不说明行为正确。下面三个问题，两端**完全一致**，所以任何差分工具都判「一致」。

### 7.1 除以零静默返回 0

```eko
a := 1 / 0     →  0
b := 1 % 0     →  0
c := 5
d := c / 0     →  0
e := 0.0 / 0   →  0
```

VM 与 native 输出**逐字节相同**。无 panic、无报错、无 stderr。

`docs\语言技术文档.md` 里搜 `除零` / `除以零` / `/ 0` **零命中** ——
文档没有规定这件事，所以也没有「与文档矛盾」可判。

**为什么危险**：整数除零在 Go 里是运行时 panic，在 C 里是 UB。
这里静默给 0，意味着 `total / count` 在 `count == 0` 时会安静地把答案变成 0，
和「真的等于 0」无法区分。

**建议**：`OP_DIV_INT` / `OP_MOD_INT` / `OP_DIV_FLOAT` 的除数为 0 时走
`panic("division by zero")`。`panic` 在 VM 侧是可用的（实测 rc=1 且打印
`错误 [0:0]: panic: boom`），所以修复在技术上可行。
**我没有动手** —— 改的是 `interpreter/`，超出本轮授权。

### 7.2 `panic` 在 native 侧根本编不出来

```eko
print("before")
panic("boom")
print("after")
```

```
--- VM ---
before
错误 [0:0]: panic: boom          rc=1

--- NATIVE ---
C++ 编译失败 (rc=1)
build\agent-diff2\art\pan.gen.cpp:91:5: error: 'panic' was not declared in this scope
   91 |     panic(EkoValue::string_("boom"));
```

**根因**：`NativeBackend.hpp` 和 `eko_runtime.h` 里 `panic` **各命中 0 处**。
编译器会为 `panic(...)` 发射一个函数调用，但那个函数从来没被实现 ——
这是一个「前端会发射、后端没实现、测试完全看不见」的半成品特性。

**为什么整套测试看不见**：`test\*.eko` 里 `panic(` **命中 0 处**。
零覆盖，所以 91 例差分、73 例差分全都判「一致」。

（`docs\语言技术文档.md:542` 声称 `panic(v)` 可用且「直接终止程序」，
VM 侧确实如此，native 侧与文档矛盾。另外 `:545` 记录 `recover()` 编译期报错 ——
那是有意为之，`panic` 不是。）

> 注：另一条线也在查这件事，`test\verify_panic_input.py` 是他们刚加的未跟踪文件。

### 7.3 `test_cap_semantics` 暴露了 golden 可以在你眼皮底下被换掉

不是语义问题，是**基线漂移**的现场证据。详见 §8。

### 7.4 附带一条：浮点误差在 `print` 里不可见

```eko
print(0.1 + 0.2)   →  0.3
```

`docs\语言技术文档.md:1273` 说明了 `print` 对浮点值会去掉 `.0` 并按小数位格式化。
所以 IEEE 双精度的误差被格式化吃掉了，**任何以 `print` 为观测量都无法测出
浮点精度问题**。这条不是 bug，是「选错了观测量」的提醒。

---

## 8. 基线漂移时间线（`test_cap_semantics`）

这是我唯一一次抓到 golden 在测量窗口内被改写，逐秒时间线：

| 时刻 | 事件 | 证据 |
|---|---|---|
| 19:16:54 | `test/test_cap_semantics.eko` 被创建（2602 字节） | 文件 mtime |
| 19:17:02 | `test/test_cap_semantics.expected` 被创建，**780 字节**，sha `7b6c7a426f9a60a0` | 文件 mtime（后被覆盖） |
| 19:17:10 | `interpreter/compiler/Compiler.hpp` 被改（struct 那条线） | 文件 mtime |
| 19:20–19:27:19 | 我的 `capture72.py` 跑完 73 例，**读到的就是 780 字节那版** | `capture72.json` 落盘 19:27:19，其中 `golden_bytes: 780` |
| **19:27:53** | `test_cap_semantics.expected` **被改写**成 781 字节，sha `5b853662751a2cd4` | 文件 mtime |
| 19:28 之后 | 复核：新 golden（归一化后）== VM == native | 我实测 |

**结论**：

1. 我的表里 `test_cap_semantics` 那行的 `VM==golden = 否` **不是**后端问题，
   是我在 34 秒后才被改掉的 golden 上测的。
2. 复核后的当前状态：`golden == VM == native`（归一化后三者 sha 相同），
   这一例现在是干净的三方一致。
3. 但这暴露了一个**流程事实**：`test/` 下的 golden 在有人写新用例时会被反复重写，
   而**没有任何机制阻止「用当前实现输出覆盖 golden」** ——
   `test\mkexpected.py` 的 docstring 原文就是
   `"""Regenerate a test/<name>.expected from the VM, and show the native output next to it."""`
   仓库里确实存在「一键把任意 golden 变成当前 VM 输出」的命令。

**建议**（不改代码，只加流程）：
`mkexpected.py` 覆盖 golden 时应要求显式 `--force`，并在被覆盖的 golden 旁边
留一行 `# regenerated-from-VM at <时间戳>` 注释。这样「不可判定的 61 个」
至少能被识别出来，而不是静默地混入通过数。

---

## 9. 工具层面的发现

### 9.1 `diff_backends.py` 有一个会破坏协作的硬编码

```python
# test/diff_backends.py:83
ART = os.path.join(ROOT, "build", "agent-diff", "artifacts")
```

`--artifacts` 在 `main()` 里**没有对应的 CLI 参数**（`artifacts` 只是 `ekoc` 的
子命令参数，脚本自己传给 `ekoc` 用）。后果：**任何 session 跑这个脚本，
都会把 `build/agent-diff/artifacts/diff_backends_report.txt` 覆写掉** ——
而那个目录是别的线的工作目录。

我这次踩到了。处理方式：

- 跑之前把对方 15:58:17 的 `diff_backends_report.txt` 和 `final_run.txt` 拷到
  `build\agent-diff2\otherline-*.txt`（已留档，可比对）
- 跑完之后把我的报告拷到 `build\agent-diff2\diff_backends_report.txt`，
  再把对方的原件**原样还原**到 `build\agent-diff\artifacts\`
  （现仍是 10365 字节 / 15:58:17，已核对）

**建议加一个 `--artifacts` 参数**（默认保持现状以免影响别人已有的调用）：

```python
ap.add_argument("--artifacts", default=None,
                help="产物与报告落点；默认 build/agent-diff/artifacts")
...
global ART
if args.artifacts:
    ART = os.path.abspath(args.artifacts)
```

**我没有改这个文件** —— 它是别人未提交的工作（`git status` 显示 `?? test/diff_backends.py`），
按并发纪律不能覆盖。改法如上，请调度方转交。

### 9.2 `run_all_expected.py` 有一处会静默放行的比较口径

```python
# test/run_all_expected.py:57
UNORDERED_MARKERS = ("diff: unordered", "顺序无关")
```

`.eko` 源码里含这两个字符串之一，整个用例就改用集合比较。实测 73 个 golden 用例里
**只有 2 个**命中（`test_goroutine`、`test_coroutine_args`），影响面很小。
但机制上是「**用例作者自己声明『我的输出顺序不用管』**」——
如果哪天有人图省事往一个顺序敏感的用例里粘上这句话，那条用例的顺序检查就没了。
建议改成必须写在文件头注释区且带固定格式（例如 `// diff: unordered reason=...`），
并把 reason 打印出来。

### 9.3 `run_all_expected.py` 缺二进制指纹

`diff_backends.py:303-309, 472-477` 做了 sha256 指纹前后对比并在换入时报警，
`run_all_expected.py` **没有**。§8 那次漂移就是靠这个缺失才需要我手工追时间线。
建议把指纹检查搬过去（这是纯增量，不改判定逻辑）。

---

## 10. 建议（按价值排序，均未动手）

| # | 事项 | 依据 | 归属 |
|---|---|---|---|
| 1 | **补 `panic` 的 native 支撑**，或让 native 明确报错而不是发射不存在的函数 | §7.2，`NativeBackend.hpp`/`eko_runtime.h` 各 0 命中 | native 线 |
| 2 | **除以零 / 取模零改成 panic** | §7.1，文档无规定、两端静默给 0 | VM + native 都要 |
| 3 | **补 channel 的 native codegen + runtime**（3 个 AST 节点 + `eko_runtime.h`） | §5，`docs/tech/14-channel-ast-change-surface.md` 已有改动面清单 | native 线（最大缺口） |
| 4 | **给 `panic` / `recover` / 除零各补至少一个用例** | §7.1 §7.2，`test\*.eko` 里 `panic(` 命中 0 处 | 测试线 |
| 5 | `diff_backends.py` 加 `--artifacts`，`ART` 不再硬编码 | §9.1 | 工具线 |
| 6 | `mkexpected.py` 覆盖 golden 要 `--force` + 留时间戳注释 | §8 | 工具线 |
| 7 | `run_all_expected.py` 补二进制指纹前后对比 | §9.3 | 工具线 |
| 8 | 把 61 个不可判定 golden 逐个「重新证明」或标记为已知不可判定 | §2.1 | 长线 |

**第 1、2、4 条是本轮的直接产出**：它们不是差分能发现的，是差分「全绿」这件事
本身暴露出来的覆盖缺口。

---

## 11. 纪律与产物

### 11.1 遵守情况

- **未修改** `interpreter/` 下任何文件。`git status` 里 `Compiler.hpp` / `parser.hpp`
  的 `M` 是 struct 那条线的，不是我
- **未修改**任何 `.expected`（`test_cap_semantics.expected` 的两次变化都是别人做的，
  时间线见 §8）
- **未修改** `test/run_all_expected.py`
- **未修改** `test/diff_backends.py`（别人未提交的工作），只提交了改法建议
- 未执行 `git add` / `commit` / `reset` / `stash`
- 全部文件用 Write 工具写入，无 `Set-Content` / `Out-File` / `>` 重定向

### 11.2 产物清单（全在 `build\agent-diff2\`，按要求未删）

| 文件 | 说明 |
|---|---|
| `ekoc_new.exe` | 我编的编译器，19:11:16 sha `09bf30de99bd8156` |
| `capture72.py` | 三向取证脚本（VM / native / golden 各自记 sha256） |
| `capture72.json` | 73 例的完整取证数据，每例带 4 份输入的哈希 |
| `capture72.log` | 上面那次运行的进度日志 |
| `render.py` / `table.md` | 把 JSON 渲染成本报告 §3 的表格（纯渲染） |
| `diff_backends_report.txt` | 我那轮 `diff_backends.py` 的报告 |
| `otherline-diff_backends_report.txt` | **别人的** 15:58:17 报告原件（留档） |
| `otherline-final_run.txt` | 别人的 15:58:17 `final_run.txt`（留档） |
| `src_mtime_midrun.txt` | 跑到一半时的 `interpreter/` 38 个文件 mtime 快照 |
| `art72/` `art/` `probe/` | native 生成的 `.gen.cpp`/`.exe` 与我的最小复现用例 |
| `both.log` | `run_all_expected.py --target both` 的输出 |

### 11.3 编码自检结果

```
$ powershell -File tools\check-encoding.ps1 -Root ekolang\doc
OK  no encoding issues under ...\ekolang\doc                      exit = 0

$ powershell -File tools\check-encoding.ps1 -Root ekolang\build\agent-diff2
OK  no encoding issues under ...\ekolang\build\agent-diff2        exit = 0

$ powershell -File tools\check-encoding.ps1 -Root ekolang\test
OK  no encoding issues under ...\ekolang\test                    exit = 0
```

**全仓 `-Root ekolang` 的三次尝试都是 exit = 1**，但三次失败的原因完全一样，
且**都不在我的文件上**：

```
ReadAllBytes 异常: 找不到文件 ...\test\_vpi_scratch\panic_array.eko
ReadAllBytes 异常: 找不到文件 ...\test\_vpi_scratch\input_stmt_target.eko
ReadAllBytes 异常: 找不到文件 ...\test\_vpi_scratch\recover_skip_semantic.eko
```

`test\_vpi_scratch\` 是别的线正在用的临时目录（对应他们新加的
`test\verify_panic_input.py`），**在自检脚本枚举完之后、`ReadAllBytes` 执行之前
被删掉了**。这是 `check-encoding.ps1` 自身的竞态（枚举与读取之间没有重试），
不是编码问题。

我这条线涉及的每个文件也单独查过字节：

| 文件 | BOM | NUL | 行尾 | 字节 |
|---|---|---|---|---|
| `doc\backend-diff-results.md` | 无 | 0 | LF | 30497 |
| `build\agent-diff2\capture72.py` | 无 | 0 | LF | 6049 |
| `build\agent-diff2\render.py` | 无 | 0 | LF | 2120 |
| `build\agent-diff2\table.md` | 无 | 0 | LF | 5444 |

**顺带一条给工具线的建议**：`check-encoding.ps1:65` 的
`[IO.File]::ReadAllBytes($f.FullName)` 应该在 `try/catch` 里吞掉
`FileNotFoundException` 并计为「已消失，跳过」，否则任何并发写文件的 session
都会让全仓自检红掉，而红的原因与编码无关 —— 这会训练大家忽略这个信号。
