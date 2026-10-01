# 用户错误信息清单（P1 实测）

9 类、每类 2 例以上，共 31 例。每条都跑了 VM 与 native 两个后端，
下面记的是**当时的真实输出**，未做美化。标准与遗留项见
`doc/error-message-quality.md`，可执行断言见 `test/verify_errmsg.py`。

**修前**一栏是本轮改动前的输出，**修后**是现状。清单先于修复采集，
所以「修前」是真实测量值而非回忆。

---

## 1. 漏分号

| 用例 | 修前 | 修后 |
|---|---|---|
| `a := 1` 后直接换行 | rc=0，输出 `1`。**不报错** | 同前 |
| `var a = 1` 后直接换行 | rc=0，输出 `1` | 同前 |
| `print(1)` / `print(2)` 之间无分号 | rc=0，两条都输出 | 同前 |
| `import "gc"` 无分号 | VM rc=1：`错误 [1:1]: import "gc" 后面缺少分号 ';'。没有分号时编译器会把后面整段程序当成 import 的一部分跳过，程序会静默不执行` | 同前 |
| `a = 1`（未声明就赋值） | rc=1：`Variable 'a' not declared` | rc=1：`错误 [2:5]: 变量 'a' 未声明` |

**评价：漏分号的提示做得很好。** 唯一真正会静默跳过的地方就是 `import`，
而且提示直接说清了后果。

**但用户问的「同样的静默跳过在别的语句上是否也成立」——答案是：不成立。**
`:=`、`var`、赋值、函数调用后面漏分号，两端都正常执行。三条用例已钉住这个结论，
防止将来收紧分号规则时无声改掉行为。

native 在 `import "gc"` 上报「无法找到模块: gc.eko」，把漏分号误判成模块缺失（遗留项 L5）。

---

## 2. 错的方法名 / 非函数调用

**用户报的第一条就在这里。**

### 2.1 `a.append([1,2])`（`a := []`）

修前（VM）：

```
OP_CALL_VALUE: non-integer function index
```

修后（VM）：

```
运行期错误: 试图调用一个不是函数的值（这里是 nil）。eko 里函数只能以 `func 名(...)` 直接调用，或以 `接收者.方法(...)` 调用，变量本身不可调用。若你写的是 `x.y(...)`，那是 y 不是任何类型上的方法名；内建函数不带点，例如 append 的写法是 append(x, 1)。
```

native 修前修后都是 `no method 'append' on type 'array'` —— 内容准确，但是英文（遗留项 L6）。

**根因**：`append` 是**内建函数** `append(arr, x)`，从来不是 array 的方法。
实测 `append(a, 3)` 正常返回 `[1, 2, 3]`。所以 `a.append(3)` 在**语句和表达式
两种形式、两端都失败** —— VM 侧 TypeChecker 还会误报
`'append' 的第 1 个实参类型不对：期望 array，实际 int`（把方法调用当成了
内建函数调用，忘了接收者占第 1 个参数位）。新文案明确点了这个区别。

顺带查明了语句级方法调用的根因：`Compiler::parseStatement`（约 L2853-2884）
有一条**独立于表达式路径的老路径**，它先 `OP_GET_FIELD` 把方法名当字段读出来、
再 `OP_CALL_VALUE` 当函数值调用。语言里没有一等函数值，那条路必然失败。
`parseIndexPostfix`（表达式路径）早已改用 `OP_METHOD_CALL`，语句路径没跟上。
本轮**未改**（改它要动发射的指令，属于语义改动），记录在此。

### 2.2 方法名拼错 `a.appendn(1)` / `a.appendn(3)`

修前（VM）：`OP_CALL_VALUE: non-integer function index`
修后（VM）：与 2.1 同一条文案。
native：`no method 'appendn' on type 'map'` / `on type 'array'`。

### 2.3 接收者未声明 `a.append(1)`

修前 VM rc=1：`Variable 'a' not declared`
修后 VM rc=1：`错误 [2:5]: 变量 'a' 未声明`

native 修前把 g++ 原文连同生成的 C++ 一起透出：

```
error: 'a' was not declared in this scope
   90 |     eko_method_call(a, "append", std::vector<EkoValue>{EkoValue::integer(1LL)});
```

修后 eko 层诊断在前，g++ 原文框起来：

```
C++ 编译失败 (rc=1)，中间文件已保留: <路径>.gen.cpp
  （在系统临时目录下，进程退出后不会自动清理，定位完请自行删除整个 eko-native-* 目录）
  -> eko 层诊断: 变量 'a' 未声明。若它是函数，确认已用 func 声明；若本意是赋值，少写了 := 或 =。
---- 以下是 g++ 的原始输出，供开发者定位 <路径>.gen.cpp 里的问题；上面的 eko 层提示才是给你看的 ----
<g++ 原文>
--------------------------
```

### 2.4 把变量当函数 `f := 5; f(1)`

修前 VM rc=1：`未定义的函数 'f'`（可接受，但「未定义」是误导 —— `f` 定义了，只是不该被调用）
native 修前：`no match for call to '(EkoValue) (EkoValue)'` —— 裸 C++ 模板报错。
修后 native：`-> eko 层诊断: 试图调用一个不可调用的值。eko 里函数只能以 func 名(...) 直接调用，或以 接收者.方法(...) 调用；把变量当函数调用（f := 5; f(1)）不成立。`

---

## 3. 括号不匹配

### 3.1 多一个 `)`：`print(1))`

修前 VM rc=1：`错误 [2:13]: unexpected token ')' at statement level`（英文）
修后 VM rc=1：

```
错误 [2:13]: 这一行不该出现 )（它出现在语句位置上）。若它本该属于上一条语句，多半是上一句少了收尾符号：检查这一行之前每个 '(' 都有配对的 ')'、每个 '{' 都有配对的 '}'、每个 '[' 都有配对的 ']'，以及上一句末尾的分号 ';'。
```

native：`[2:13] 语法错误: 期望表达式 (遇到 ')')` —— 带行列且点名实际字符，已达标。

### 3.2 未闭合 `(`：`print((a + b)`

**VM rc=0，且无任何输出。** native rc=1 报：

```
[5:1] 语法错误: 期望 ')' 结束参数 (遇到 '}')
[6:6] 语法错误: 期望 '}' 结束语句块 (遇到 ')')
```

### 3.3 未闭合 `{`：缺 `}`

**VM rc=0，无输出。** native rc=1。

### 3.4 未闭合 `[`：`print(a[0)`

**VM rc=0，无输出。** native rc=1。

**3.2–3.4 是本轮最严重的发现，比文案难看严重得多**：VM 上括号不闭合会让程序
**看起来成功跑完了，实际一行都没执行**，rc 还是 0。用户会怀疑自己的代码，
不会怀疑编译器。已用三条用例钉住现状（遗留项 L2）。

---

## 4. 类型混用（语言本身不报错的那类）

| 用例 | 修前 | 修后 |
|---|---|---|
| `1 + "a"` | rc=0，输出 `1a`（静默拼接） | 同前 |
| `1 / "abc"` | rc=0，输出 `0` | 同前 |
| `1 + true` | rc=0，输出 `1`（bool 当 0） | 同前 |

**评价：不报错是既有设计，不是本轮范围。** 语言没有类型错误机制，
这些属于类型错误而非语法错误。三条已钉住现状，防止将来「顺手」加报错
而不同步文档。`1 / "abc"` 与 `verify_divzero.py` 的 `nonnum_*` 互为呼应。

---

## 5. 未定义变量

| 用例 | 修前 | 修后 |
|---|---|---|
| `print(undefinedVar)` | `错误 [2:11]: Variable 'undefinedVar' not declared`（英文） | `错误 [2:11]: 变量 'undefinedVar' 未声明` |
| `x := nope2 + 1` | `Variable 'nope2' not declared` | `变量 'nope2' 未声明`（位置落在真正未声明的名字上） |
| `print(countr)`（`counter` 存在） | VM `Variable 'countr' not declared`；native 借 g++ 给出 `did you mean 'counter'?` | VM 仍无建议（遗留项 L4） |

修前位置是对的（落在出错的标识符上），只是措辞是英文。全仓 11 处英文
`addError` 已统一为中文。

---

## 6. 关键字误用

| 用例 | 修前 | 修后 |
|---|---|---|
| `func := 1` | `错误 [2:10]: Expected function name`（英文） | 中文并点明 `func` 是关键字 |
| `if := 3` | `错误 [2:8]: 期望表达式（遇到 'UNKNOWN'）` | `期望表达式（遇到 ':='）` |
| `for := 3` | `错误 [2:9]: Variable ':' not declared` | `变量 ':' 未声明`（遗留项 L3） |
| 顶层 `return 1` | **VM rc=0，无输出**；native 报 `cannot convert 'EkoValue' to 'int' in return` | native 侧已翻译成 eko 层诊断；VM 静默未修 |

### 6.1 `'UNKNOWN'` 这一条值得单说

`'UNKNOWN'` 不是 opcode，是 `Lexer::kindToString` 的 `default` 分支返回值。
检查发现它有 **19 个未覆盖的 token kind**，凡是落到 default 的都在错误信息里
显示成 `'UNKNOWN'`。`if := 3` 里的 `:=` 是 `COLON_ASSIGN`，正好没被覆盖。

已补齐全部 13 个词法器**会产出**的 kind。剩下 6 个
（`STAR_REF` / `CARET` / `TILDE` / `LSHIFT` / `RSHIFT` / `AMP_CARET`）
在枚举里声明了但 `nextToken()` 从不产出，硬编造拼写反而是错的，所以不补。

`default` 本身也改了：原来返回 `"UNKNOWN"`（一个看起来像 token 的假名字，
用户会以为是自己写的），现在返回
`<未覆盖的 token kind N>`（带 kind 数值，一眼看出是覆盖缺口，且不可能被误认）。

这修的是**一整类**问题，不是一个实例。

---

## 7. 字符串未闭合

### 7.1 `print("abc)`

修前 VM：

```
错误 [2:11]: Lexical error: 非法字符 'abc)
}
main()
'
```

**整个文件剩余部分被当成「非法字符」打印出来了** —— 因为未闭合字符串一路扫到
EOF，ERROR token 的文本就是从引号到文件末尾的全部内容。

修后 VM：

```
错误 [2:11]: 字符串没有闭合：引号之后一直到文件末尾都没找到配对的引号，词法器把后面 3 行都当成了字符串内容。请给这个字符串补上收尾的引号（开头内容："abc)..."）
```

修前 native：**rc=3221225477（0xC0000005 访问违例，段错误）**，
且报错里的位置是 `[1869438176:505]` 这种读越界得到的垃圾值。

根因：`NativeBackend::generate` 拿到 token 后**从不检查 ERROR token**，
直接喂给 `parser::Parser::parse`，parser 的错误恢复越界读。
VM 路径（`Interpreter::run`）有这一步检查，native 路径没有。

**本轮已修**：在 `NativeBackend::generate` 里补上检查。现在 native 也 rc=1 并给出
与 VM 同一句话的诊断（分类逻辑抽成 `Lexer::describeErrorToken`，
**唯一实现，5 处调用点**，避免两份实现各自漂移）。

7.2、7.3（`x := "no end`、`x := "abc;`）同样修后双端一致，其中 7.2 / 7.3
原本在 native 上也是段错误。

---

## 8. import

| 用例 | 修前 | 修后 |
|---|---|---|
| `import "nosuch";` | VM `无法加载模块...`；native `无法找到模块: nosuch.eko` | 同前，两端都说清 |
| `import "gc/nope";` | 同上 | 同前 |
| `import gc;`（漏引号） | VM `import 后面必须是带引号的模块名，实际遇到 'gc'。写法：import "gc";`；native `无法找到模块: gc.eko` | VM 未变（**全仓最好的错误信息范例**：说清期望、点名实际、给出正确写法）；native 仍误判（遗留项 L5） |
| `import "gc";`（**合法**） | VM rc=0 正常；**native rc=1 报「无法找到模块: gc.eko」** | 同前，未修 |

最后一条是功能缺口：同一段合法代码两端结论不同。已钉住现状。

---

## 9. 常量池溢出

400 个互不相同的字面量。

修前 VM：`错误 [254:12]: constant pool overflow: too many constants (max 256)`
修后 VM：

```
错误 [254:12]: 常量池已满（本编译单元的字面量超过 256 个）。所有字面量——数字、字符串等——共用这一张表，上限 256 是因为常量在字节码里用单字节下标寻址；目前没有开关可以调大。可用的办法：把重复出现的字面量提成变量再引用（值相同的常量本来就会去重，只占一个名额）
```

**回答用户问的三个子问题：**

- **上限是多少**：256。
- **有没有别的常量池**：没有别的。`addConstant` 与 `addStringConstant`
  共用同一个 `constants` 表。修前的文案分成「too many constants」和
  「too many string constants」两种说法，会让人误以为有两个独立配额 ——
  实测字符串会**挤掉**数字常量的名额。
- **能不能调大、调大什么代价**：不能靠配置调大。常量在字节码里用
  **单字节**（`uint8_t`）下标寻址，`MAX_REGISTERS` 同样是 255/256 的量级。
  要调大得改字节码格式（操作数字宽），那是格式变更不是改个数字。

另外顺带修正了 `register overflow`（上限 255）的文案，并说明一个容易误解的点：
寄存器**不做回收**（`nextReg` 单调递增），所以限制的是**整个文件的语句总数**，
而不是表达式有多复杂 —— 与嵌套深度无关。

**native 侧 rc=0 且无任何输出**（遗留项 L7）：native 没有常量池这个结构，
字面量直接内联进生成的 C++。

---

## 指标汇总

| 指标 | 修前 | 修后 |
|---|---|---|
| `OP_XXX` opcode 名 | 3 | **0** |
| `'UNKNOWN'` 词法器占位名 | 1 | **0** |
| `Lexical error:` 英文前缀 | 3 | **0** |
| `EkoValue::` C++ API | 5 | **0** |
| `eko_method_call` | 1 | **0** |
| `std::vector<EkoValue>` | 1 | **0** |
| native 段错误（rc=3221225477） | 2 | **0** |
| `constant pool overflow` 英文 | 1 | **0** |
| `at statement level` 英文 | 1 | **0** |

仍存在的 `was not declared in this scope`（6）与 `no match for call`（2）
只出现在**明确框为「供开发者定位用」的 g++ 原文块**里，其上方必有 eko 层诊断。
`verify_errmsg.py` 的禁词检查只对用户可见部分生效（VM 整段、
native 仅 `-> eko 层诊断:` 行），两者范围不同是有意的。