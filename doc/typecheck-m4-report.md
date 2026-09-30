# M4 第一步交付报告：类型检查框架

对应 `GC-LIBRARY-REFACTOR-SPEC.md` §3.2（方案 C：强类型核心 + 动态扩展区）与
§7.2（类型推导只做第一步）。

日期：2026-09-30
分支：`ai/20260930-204257-struct-chan-audit`（HEAD 仍是 186795f，本轮全部未提交）

---

## 0. 一句话结论

框架搭好了，能拦住三类真实错误（都实测改动前 `rc=0` 静默通过），带行号列号
与期望/实际类型，**golden 套件 74 passed / 0 failed**。

但**方案 C 目前只有"检查器"，还没有"强类型核心"**：全语料 1105 个判定点里
**53.8% 判不出来**，原因压倒性地是"语言里根本没有类型可查"——112 个 `.eko`
文件里带类型标注的声明 **0 个**，217 个形参里带标注的 **0 个**。所以这一轮
真正的产出不是"抓到了多少错"，而是**把"判不出来"变成了可测量、可审计的数字**，
并且指出那 53.8% 的具体来源。

---

## 1. 抓到了什么（都有实测）

| 编号 | 检查 | 触发例 | 改动前 |
|------|------|--------|--------|
| EKO-TY001 | 标注与初值类型不符 | `var x: string = 42` | `rc=0`，`x == nil` |
| EKO-TY002 | 标注声明的初值被编译器丢弃 | `var x: int = 1` | `rc=0`，`x == nil` |
| EKO-TY003 | `append` 接收者被静默丢弃 | `s = append(s, 1)`（`s` 是字符串） | `rc=0`，`s == [1]`，原串没了 |

`struct` 字段上的 TY001/TY002 同理（`struct P { a: string = 42 }`）。

诊断格式沿用仓库现有的 `错误 [行:列]: 正文`，例如：

```
错误 [9:5]: 类型标注与初值不符：'x' 标注为 string，初值是 int
错误 [13:5]: 'append' 的第 1 个实参类型不对：期望 array，实际 string。实测
           append 对非数组会**丢弃接收者**（append("a", 2) == [2]），结果与
           调用方的意图无关
```

**TY002 是本轮最反直觉、也最重要的一条**：类型完全正确，值照样活不下来。
`var x: int = 1` 的标注对、初值对、类型匹配，`print(x)` 却得到 `nil`。所以
"类型对不对"和"值活不活得下来"是两件独立的事，两条诊断必须分开报 ——
`test/typecheck/bad_annot_drop.eko` 专门反向断言"不许报 TY001"，防止有人
后来把这两件事混成一条。

---

## 2. 改了什么（精确到行）

### 2.1 新建 `interpreter/compiler/TypeChecker.hpp`（999 行，无人拥有过）

独立的一遍 token 流扫描，不复用 `SemanticAnalyzer` 的私有作用域。这么选有两条
理由，第二条是硬的：

1. 现有两套前端在 `:` 上是**同一个漏洞**：`SemanticAnalyzer::atTypeAnnotation()`
   和 `Compiler::parseVar()` 都在 `COLON` 上收工，于是 `var x: int = 1` 的
   标注和初值**两边都没读**。要让类型检查看得见标注，就必须有一处按 `COLON`
   重新解析。
2. `SemanticAnalyzer.hpp` 与 `Compiler.hpp` 正在被 M3-A 改。独立一遍扫描意味着
   我只在 `analyze()` 尾部加 3 行调用，**不碰任何既有函数体**。

### 2.2 改 `interpreter/compiler/SemanticAnalyzer.hpp`（4 处，共约 45 行）

| 行 | 内容 | 行数 |
|----|------|------|
| 103–165 | 新增 `TyEscape` / `escapeName` / `TypeCheckStats`（`tcStats_` 要用，而 `TypeChecker.hpp` 必须在文件末尾才被 include，定义只能跟着使用者走） | +63 |
| 455–456 | 类内声明 `runTypeCheck()` + `getTypeCheckStats()` | +2 |
| 584 | `analyze()` 末尾调 `runTypeCheck(tokens)`（放在语句分析之后） | +3 |
| 1867–1876 | 私有成员 `tcStats_` + 文件末尾 `#include "TypeChecker.hpp"` | +10 |

断环方案：`SemanticAnalyzer.hpp` 末尾 include `TypeChecker.hpp`，后者给出
`SemanticAnalyzer::runTypeCheck` 的**类外定义**并反过来 include
`SemanticAnalyzer.hpp` —— 靠 include guard 断开，两个方向都能编。

### 2.3 改 `docs/语言技术文档.md`（2 处）

- §12「语义分析」那一行：原本写「未做完整类型推导」，现在补上已接入框架 +
  53.8% 判不出来 + 数据怎么查。
- §13 追加第 14、15、16 条（两个 P0 交接项 + 一个 M5 起步项）。

### 2.4 新增测试

- `test/verify_typecheck.py` —— 断言式驱动，8 个用例。
- `test/typecheck/` 8 个 `.eko`（5 坏 3 好），**不带 `.expected`**，因此不会被
  golden 套件捡去跑。

**没有动** `Compiler.hpp`、`interpreter/core/`、`interpreter/vm/`、
`interpreter/backends/`、`main.cpp`，没有 git 操作，没有改任何现有
`.expected`。

---

## 3. 为什么不进 golden 套件

`run_all_expected.py` 的判定是「`rc == 0` 且 stdout 逐字节匹配 `.expected`」
（该文件 175-177 行）。本轮要证明的是**编译期报错**，而编译期报错的正确行为
就是 `rc != 0` —— 两者互斥。所以另写断言式驱动，参照上一轮
`verify_panic_input.py` 的结构。`verify_typecheck.py` 对每个用例断言三件事，
缺一不可：

1. 退出码（必须失败 / 必须成功）
2. 诊断文本（必须出现的子串；坏例还要断言**不**出现的子串）
3. **行号 + 列号**（必须正好是变量名 / 调用名那一列）

第 3 条是刻意加的，而且当场抓到了我自己的一个 bug：主循环会走进 `:` 后面，
把类型名 `int` 当成变量、看到后面跟 `=` 就当成一次赋值，于是凭空多出一个
unknown 判定点、escape 里多一条"无标注"。修法是 `scanVarDecl` / `scanStruct`
**返回下一个该扫的位置**（停在 `=` 或初值之前，既吃掉类型名又不跳过初值里的
嵌套调用点）。

---

## 4. unknown 逃逸区实测

数据怎么取：`EKO_TYPE_STATS=1 ekoc prog.eko`（走 stderr，不污染 stdout 的
逐字节判定，也不用改 `main.cpp`——那是 M2-A 的文件）。

### 4.1 全语料（`test/` 下 112 个 `.eko`）

```
总判定点 slots        = 1105
  两侧都判出来        = 503  (45.5%)
  判不出来 unknown    = 594  (53.8%)   << 方案 C 的动态区
  判出不匹配          =   8  ( 0.7%)

动态依赖（查到了但按设计不拦）
  变量被改类型        = 8
  内建收非容器实参    = 13
  返回值与目标类型冲突= 0
  合计                = 21  (1.9% of slots)

覆盖率
  带类型标注的声明    = 0        ← 全语料
  内建实参检查点      = 248
  记录到的函数签名    = 269
  用户函数调用点      = 989
  其中形参类型可判    = 989      ← 形参侧覆盖
  形参总数 / 带标注   = 217 / 0

unknown 分类明细
  标注未解析          = 989   ← 每一个用户函数调用点
  表达式动态          = 600   ← 形参无类型 ⇒ 返回值类型也推不出
  无标注              = 42
  内建无签名          = 20
  nil                 = 8
```

### 4.2 怎么读这组数（这才是重点）

规格书要求："这个数字如果接近 100%，说明方案 C 实际上退化成了动态语言，
要如实报告。"

**如实报告：53.8%，超过一半的判定点判不出来。** 但原因不是检查器不行，
而是**被检查的语言里没有类型可查**：

- 全语料 `带类型标注的声明 = 0`；
- 217 个形参里带标注的 `0` 个，于是 989 个用户函数调用的**形参侧覆盖 = 0**，
  进而 600 个"表达式动态"里绝大多数是"形参无类型 ⇒ 返回值类型也推不出"。

所以准确的结论是：**方案 C 现在只有"检查器"这一半，"强类型核心"还不存在。**
这一轮把检查器和度量建起来了，核心要等 §13 第 14 条（把 `var x: T = v`
整条链修通）才有东西可查。

顺带一个副产品结论：**没有静态类型标注，函数返回值类型基本推不出来**，
因为形参类型只能从形参标注拿、而那个语法不存在。这直接决定了 M5 的第一步
该做什么 —— 见 §13 第 15 条。

---

## 5. 三条"查到了但不报错"，以及为什么

初版我把 `len` / `has` / `delete` 的实参类型不符也报成错误。跑一遍 112 个
文件就炸了 4 个用例。逐个查了证据，结论是**它们不是缺陷，是规格**：

| 内建 | 证据 |
|------|------|
| `len` / `cap` | 文档 §12 写明「对非容器返回 `0` 且不报错（与 `len(42)` 同款降级）」；`test_cap_semantics.eko:52` 专门断言 `len(42) == 0` |
| `has` | 文档写明「作用于 slice 时规格未定义，两边现均返回 `false`」；文档 §? 还记录了它同时是 VM/native 分歧点；`test_has.eko` / `test_has_scope.eko` 逐条断言 `false` |
| `delete` | 文档写明「eko 的 `delete` 返回 bool，键不存在时返回 `false`」；`test_delete.eko:157-161` 断言 `delete(arr/string/nil) == false` |

这四个是**全函数**：对任何实参都给答案，不抛错。把它们改成编译错误不是加类型
检查，是改语言语义，而且会直接推翻 4 个既有用例的断言。

同样地，`test/test_gcmark.eko:36-39` 里
```
var cA = 0
cA = [i, i + 1, i + 2]
cA = nil
```
是**刻意**用同一变量在 int / array / nil 之间来回换的（GC 压力测试的写法），
所以"赋值类型不符"也**不能**报错。

于是这三条改成统计：`assign_type_changes` / `degraded_builtin_calls` /
`ret_type_conflicts`，合计 21（1.9% of slots）。它们是方案 C 退化程度最直接
的度量——**把它变成编译错误会撞上既有用例，也会把这个信号本身消灭掉。**

真正当错误报的是**显式标注被违反**：标注是用户手写的主张，主张与事实不符
必须拦；推断出来的类型只是猜测，不该拿来否定用户的代码。

`test/typecheck/ok_degraded.eko` 反过来钉住这条界线：那一组调用**必须过**，
将来谁想扩大报错范围，会先撞到这个用例。

---

## 6. 误报筛查

初版对 112 个 `.eko` 全跑一遍，出现 4 个文件有诊断。逐个查证后：全部是
既有的、非本轮产生的（`test_arith_coerce` / `test_valrep` 的除零诊断来自
M3-A；`test_ast` 的 break/continue、`test_ast2` 的未声明变量是既有的，且这两个
文件**没有 `.expected`**，不在 golden 套件里）。

收窄规则后，本轮 TypeChecker 在全部 112 个文件上**零诊断**。

---

## 7. 验证结果（全部实测）

| 项 | 结果 |
|----|------|
| golden 套件（vm） | **74 passed / 0 failed** |
| `verify_typecheck.py` | **8 passed / 0 failed** |
| `verify_panic_input.py`（上一轮交付物，确认没被改坏） | **22 passed / 0 failed** |
| 全语料误报 | 112 个文件，**0 诊断** |
| 编译 | `g++ -std=c++17 -Wall -Wextra`，本轮两个文件**零 warning** |
| `check-encoding.ps1` | `OK no fatal encoding issues`（175 条 advisory 全是行尾，跨全仓库） |

golden 套件从我开工时的 73 个变成 74 个（并发 session 加了一个用例），
74 个全过。

**native 目标：71 passed / 2 failed**（`test_chan_type.eko`、
`test_channels.eko`，报「native backend 生成异常: 不支持的表达式类型」）。
**这两个失败不是本轮造成的** —— 用 20:52 的旧二进制（不含 TypeChecker）跑
同样两个文件，结果一模一样。native 后端正被 struct/chan 那条线改着。

---

## 8. 留在别人地盘上的两个 P0

这两个是**行为变更**（会改一批程序的运行结果），不是纯重构，所以本轮只记录、
不修。它们卡住 `TypeChecker` 的实际覆盖率：

1. **`Compiler::parseVar()` 丢弃带标注声明的初值**。读完名字后有
   `if (nextToken().kind != TokenKind::ASSIGN) return;`，带标注时下一个是
   `COLON`，于是直接 return，整条声明连同初值都不发射字节码。名字还能用只是
   因为 `prescanGlobals` 登记过它。修它要改 `Compiler.hpp`（M3-A 的）。
2. **`SemanticAnalyzer::atTypeAnnotation()` 不认 `COLON`**。于是
   `var x: int`（不带初值）报 `Variable 'int' not declared` —— 把类型名
   当变量查了。连带后果：**`any` 这个 §3.2 指定的逃逸出口今天根本写不出来**，
   `var x: any` 同样是那个报错。`test/typecheck/ok_dynamic_escape.eko` 的注释
   里记了这件事。

另外还有两个非 P0 的发现：

- **一次只报第一条诊断**：`Interpreter.hpp:494-499` 取的是
  `semantic_analyzer.getErrors()[0]`。TypeChecker 一轮能出多条
  （`var x: string = 42` 同时触发 TY001 与 TY002），用户只看得见第一条。
  `test/typecheck/bad_field_annot.eko` 与 `bad_field_drop.eko` 拆成两个文件
  就是为了绕开这个限制、让两条各自可验。
- **`--skip-semantic` 会连带跳过类型检查**：类型检查挂在 `analyze()` 里，
  所以那个 flag 一起关掉了。对 panic/input 的探测脚本无影响（已复测 22/22），
  但要知道有这个连带关系。

---

## 9. 交接给 M5 的具体起步点

按投入产出排序（都不是"要做的都列一遍"，是"下一刀砍哪"）：

1. **修 §8 的两个 P0**。不修的话 TypeChecker 的三个检查里有三个永远只能在
   测试用例里触发（因为全语料带标注的声明是 0 个）。
2. **从函数体用法反推形参类型**（`func addone(x) { return x + 1 }` ⇒ `x` 是数值）。
   这一步**不需要先有形参标注语法**，是让 53.8% 掉下来最直接的一刀 —— 形参类型
   一旦能推，989 个调用点的形参侧覆盖和 600 个"表达式动态"会一起动。
3. **泛型 / 接口重载解析**（§7.2 明确划给 M5，本轮未做）。

---

## 10. 踩到的坑（留给下一个人）

- **PowerShell 5.1 的 `Get-Content` 会少数行**。无 BOM 的 UTF-8 文件被按 ANSI
  解，中文注释里的多字节序列让它少算 7 行，我据此把测试的期望行号写错了。
  数行数用 Python，诊断位置以编译器报的为准。
- **`SemanticAnalyzer.hpp` / `Compiler.hpp` 的行号在并发 session 手下会漂**。
  本轮实测期间同一个洞从 1973 挪到 2023。所以代码注释和文档里**引函数名不引
  行号**；必须引行号的地方（本文件不改的那些）已逐个复核。
- **`interpreter/ekoc.exe` 被别的 session 占着**（`Permission denied`），
  本轮的实测用 `$env:TEMP` 下的构建 + `EKO_BIN` 环境变量（`run_all_expected.py:38`
  支持）。**交付时 `interpreter/ekoc.exe` 还是 20:52 的旧二进制，需要重跑一次
  构建把它换掉。**
