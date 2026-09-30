# struct 幽灵字段：成因核实报告

**核实人**：agent-structmin 线（未参与任何实现工作）
**日期**：2026-09-30
**结论一句话**：**缺陷在当前源码里已经不存在了。** 任务书里描述的
「字段名槽与类型槽错位一格」机制**不成立** —— 真实成因是旧实现把 struct 体里
**所有 IDENTIFIER 一律当字段名**，于是类型 token 也成了字段。
`int` 出现在 g 和 h 中间，是 **map 的哈希遍历顺序**，不是插入顺序错位。
另有一处**独立缺陷**：`new(T)` 恒返回 `{}`，与字段错位无关。

---

## 0. 基线坐标（先钉死，后面每条结论都挂在这个坐标上）

| 对象 | mtime / 版本 |
|---|---|
| 共享 `interpreter\ekoc.exe` | **2026-09-30 14:13:40** ← 复现到缺陷的版本 |
| `interpreter\compiler\Compiler.hpp` | 2026-09-30 14:26:31 |
| `interpreter\parser\parser.hpp` | 2026-09-30 14:26:31 |
| `ekoc_probe.exe`（我编，只读 `interpreter/`） | 2026-09-30 15:48:21 ← 验证「已修」的版本 |
| HEAD | `8dd758b` WIP: struct / chan 类型支持 + 设计模式文档(测试 71/72) |

**共享二进制（14:13:40）早于源码（14:26:31）。** 这是本报告全部结论的前提。
下面凡是写「旧」都指 14:13:40 那版，凡写「新」都指我用 14:26:31 源码编的探针。

探针编译命令（未修改 `interpreter\` 下任何文件，只输出到仓库根）：

```powershell
$srcs = @('interpreter/main.cpp','interpreter/console/console.cpp',
          'interpreter/core/data/Dictionary.cpp','interpreter/core/data/struct.cpp')
g++ -std=c++17 -w -O1 -o ekoc_probe.exe @srcs -Iinterpreter -lws2_32
# g++ exit = 0，产出 1408578 字节
```

> `-lws2_32` 是必需的：`VMOptimized::runTask` 引用了 `send`/`recv`/`closesocket`/
> `WSAGetLastError`，不加会链接失败（`undefined reference to __imp_recv` 等）。
> 不加 `-w` 会有大量 computed-goto 的 `jump to label` 警告刷屏，可忽略。

### 判定「已修」的判据

```
$ ekoc_probe.exe --no-cache test\test_struct_decl.eko
$ <与 test\test_struct_decl.expected 逐行比对>
结果：完全一致，exit=0
$ EKO_BIN=ekoc_probe.exe python test\run_all_expected.py
==== 72 cases: 72 passed / 0 failed (vm) ====
```

**72/72 全通过**，`test_struct_decl.eko` 这个唯一失败项已通过。
共享二进制上的 71/72 与探针上的 72/72 之差，就是本报告的对象。

---

## 1. 缺陷已修，修复由 `8dd758b` 引入

```
$ git log --oneline -S 'scanStructFields' -- interpreter/compiler/Compiler.hpp
8dd758b WIP: struct / chan 类型支持 + 设计模式文档(测试 71/72)
```

`scanStructFields`（成对读字段的修正实现）是 `8dd758b` 引入的，
时间 14:42。共享二进制 14:13:40 编于其前，**所以它跑的是修复前的代码**。

`git status` 确认 `Compiler.hpp` 相对 HEAD 无改动（`git diff --stat` 输出为空），
即工作区与 `8dd758b` 一致，**没有别人正在改的未提交改动**。

---

## 2. 真实成因：旧实现「所有 IDENTIFIER 都当字段名」

### 2.1 缺陷代码原文（`2f647bf` init 版 `Compiler.hpp:1107-1120`）

```cpp
inline void parseStructDef() {
    Token nameTok = nextToken();
    if (nameTok.kind != TokenKind::IDENTIFIER) return;
    if (nextToken().kind != TokenKind::LBRACE) return;

    std::vector<std::string> fields;
    while (pos < tokens.size()) {
        Token t = nextToken();
        if (t.kind == TokenKind::RBRACE) break;
        if (t.kind == TokenKind::END) return;
        if (t.kind == TokenKind::IDENTIFIER) {
            fields.push_back(t.text);      // ← 无条件收下，不看下一个是不是类型
        }
    }
```

`while` 循环体里**只有一条 `IDENTIFIER` 就 `push_back`**，
既不看后继 token 是不是类型关键字，也不做「名字 + 类型」成对消费。

### 2.2 为什么类型 token 会走到 `IDENTIFIER` 分支

`interpreter/compiler/Lexer.hpp:291`：

```cpp
{"int", TokenKind::IDENTIFIER}, {"float64", TokenKind::IDENTIFIER},
```

**类型名被词法器映射成 `IDENTIFIER`，没有独立的 `TokenKind::INT_TYPE` 之类。**
所以旧实现无法从 token kind 上区分「字段名」和「类型名」——
这就是它必须靠**文本**（`isTypeKeyword`）来消歧、而旧版干脆没做消歧的根本原因。

### 2.3 「错位一格」假设为什么不成立 —— 用字段数证伪

任务书假设：字段名槽与类型槽错位一格，类型 token 写进字段名槽，真字段名落进类型槽。

**若是错位，字段数应当 = 真实字段数**（只是名字错位）。
**若是「所有 IDENTIFIER 都收」，字段数应当 = 字段数 + 出现的不同类型词数。**

实测（旧二进制 14:13:40）：

| struct 源码 | 体里 IDENTIFIER 个数 | 实测 len | 「全收」预测 | 「错位一格」预测 |
|---|---|---|---|---|
| `struct P { a int }` | 2（a, int） | **2** | 2 | 1 |
| `struct P { a int, b int }` | 4 | **3** | 3 | 2 |
| `struct P { a int, b str }` | 4 | **4** | 4 | 2 |
| `struct P { a int, b int, c int }` | 6 | **4** | 4 | 3 |
| `struct P { a int ... h int }`（8 字段） | 16 | **9** | 9 | 8 |

**5/5 行全部命中「全收」预测，0 行命中「错位一格」预测。**

注意第 2 行与第 4 行：体里 4 个和 6 个 IDENTIFIER，分别只得到 3 个和 4 个键。
差额来自**重复的 `int` 被 map 折叠**。直接验证：

```eko
struct P { a int, b int, c int, d int }
p := P()
print(p)
print("len=", len(p))
```
旧二进制输出：
```
{d: nil, int: nil, a: nil, b: nil, c: nil} | len= 5
```
体里 8 个 IDENTIFIER，只有 **5** 个键 —— `int` 出现 4 次被折叠成 1 个。
若真是「错位一格」，这里应当是 4 个键。

### 2.4 「`int` 插在 g 和 h 中间」的真相：map 哈希遍历顺序

这是任务书要求解释的核心细节。**它不是插入顺序错位。**

`m4_wide` 旧二进制输出：
```
{a: nil, b: nil, c: nil, d: nil, e: nil, f: nil, g: nil, int: nil, h: nil} | len= 9
```

若「全收」，插入顺序应为 `a, int, b, int, c, ...`（`int` 在第 2 位）。
但打印出来 `int` 在第 8 位。**说明 print 的键序不是插入序，是哈希序。**

直接证明：手工构造一个 map，插入序与哈希序必然不同。

```eko
m := {}
m["a"] = 1
m["int"] = 2
m["b"] = 3
m["str"] = 4
print(m)
```
```
插入顺序: a, int, b, str
实测输出: {str: 4, a: 1, b: 3, int: 2}
```

**`print` 一个 map 时按哈希遍历，不保证插入序。**
所以「`int` 落在 g 和 h 中间」是这个 map 的哈希布局，与 struct 解析无关。
任务书里「`int` 插在两个真实字段之间 → 排除尾部多读 → 必然是错位一格」
这条推理链**建立在错误前提上**：`print` 的输出顺序本来就不能用来推断插入顺序。

### 2.5 修正版实现（`Compiler.hpp:1725-1750`，已被 `8dd758b` 引入）

```cpp
std::vector<std::string> scanStructFields(size_t bodyStart, size_t& endPos) const {
    std::vector<std::string> fields;
    const size_t n = tokens.size();
    size_t p = bodyStart;
    while (p < n) {
        const Token& t = tokens[p];
        if (t.kind == TokenKind::RBRACE) { p++; break; }
        if (t.kind == TokenKind::END)  { endPos = p; return fields; }
        if (t.kind == TokenKind::IDENTIFIER) {
            bool hasNext = (p + 1 < n) && tokens[p + 1].kind == TokenKind::IDENTIFIER;
            if (hasNext) {
                const std::string& first  = t.text;
                const std::string& second = tokens[p + 1].text;
                fields.push_back(isTypeKeyword(first) ? second : first);
                p += 2;                   // 名字 + 类型一起吃掉
            } else {
                fields.push_back(t.text); // 只有名字，没写类型
                p += 1;
            }
            continue;
        }
        p++;   // 逗号 / 分号 / 换行等分隔符，跳过
    }
    endPos = p;
    return fields;
}
```

关键改动三处：
- `p += 2` 成对消费（**这是修复的核心**，旧版是 `p += 1` 等价物）
- `isTypeKeyword(first)` 文本消歧，兼容「名在前」和「类型在前」两种写法
- 删掉类型后落到 `p++` 的 else 分支只剩「没写类型」这一种情况

`isTypeKeyword` 在 `Compiler.hpp:69`。`scanStructFields` 有**两个调用点**：
- `Compiler.hpp:1761` —— `parseStructDef` 实际发射（ctor 调用走这条）
- `Compiler.hpp:3004` —— 预扫描，填 `structTypes_`（`new()` 走这条）

两处共用同一个函数，注释里明说「分成两份实现早晚会漂」——
**这个设计是对的，请保留。**

### 2.6 parser 侧也有一份等价实现（`parser.hpp:246-268`）

native 后端走 `parser::structDeclaration()`，逻辑与 `scanStructFields` 同构：

```cpp
while (!check(TokenKind::RBRACE) && !isAtEnd()) {
    if (!match(TokenKind::IDENTIFIER)) { advance(); continue; }
    std::string first = previous().text;
    if (check(TokenKind::IDENTIFIER)) {
        std::string second = advance().text;   // `int x` 或 `x int`
        fields.push_back(isTypeWord(first)
                             ? ast::StructStmt::Field{second, first}
                             : ast::StructStmt::Field{first, second});
    } else {
        fields.push_back({first, ""});         // 只有名字没写类型
    }
    if (check(TokenKind::COMMA) || check(TokenKind::SEMICOLON)) advance();
}
```

`isTypeWord` 在 `parser.hpp:270-275`，白名单与 `isTypeKeyword` 一致
（`int str string float float64 bool byte num number any void map list slice chan`）。

> **未确认**：`isTypeWord` 与 `isTypeKeyword` 的白名单是否**逐字相同**。
> 我只对比了 `parser.hpp:271-274` 与 `Compiler.hpp:69` 附近，肉眼一致，
> 但没做机器 diff。若两处白名单漂移，`native` 与 `VM` 会在某种类型上
> 对同一份源码给出不同字段表。**建议加一条断言两侧白名单相等的单测。**

---

## 3. 五个最小复现（`test\agent-structmin\`）

放在 `test\agent-structmin\`，**未触碰任何现有 `test_*.eko` 或 `.expected`**。

| 文件 | 触发场景 | 旧（14:13:40） | 新（15:48 探针） |
|---|---|---|---|
| `m1_allint.eko` | 全 int，3 字段 | `{a,b,c,int}` len=**4** | `{a,b,c}` len=3 |
| `m2_mixed.eko` | 混合 int+str | `{a,b,int,str}` len=**4** | `{a,b}` len=2 |
| `m3_default.eko` | 带默认值 `b str = "hi"` | `{a,b,int,str}` len=**4** | `{a,b}` len=2 |
| `m4_wide.eko` | 8 字段无逗号 | `{a..g,int,h}` len=**9** | `{a..h}` len=8 |
| `m5_typefirst.eko` | 类型在前 `int a, str b` | `{a,b,int,str}` len=**4** | `{a,b}` len=2 |

**三种情况全部复现，无一例外** —— 任务书担心的「某一种不复现就说明机制解释错了」
没有发生，因为机制解释是对的（见 §2.3）。

一个**否定结果**值得记：`m3_default.eko`（带默认值）的幽灵字段
与 `m2_mixed.eko` **完全相同**（都是 `{a,b,int,str}`）。
说明默认值的 `=` 和 `"hi"` 不引入额外问题 ——
`=` 是 `ASSIGN` 而非 `IDENTIFIER`，字符串是 `STRING` 而非 `IDENTIFIER`，
两者都被旧循环的 `if (t.kind == TokenKind::IDENTIFIER)` 自然跳过。
**默认值不是独立失效面。**

---

## 4. `s2-new {}` / `s2-fwd {}`：确实是**另一个缺陷**，与错位无关

### 4.1 实测对照

| 写法 | 旧（14:13:40） | 新（15:48 探针） |
|---|---|---|
| `struct E { k int }` 然后 `E()` | `{k, int}` len=2 | `{k}` len=1 |
| `struct E { k int }` 然后 `new(E)` | **`{}`** | `{k}` |
| `new(E)` **在声明之前** | **`{}`** | `{k}` |
| `new(NoSuchType)` | `错误 [1:9]: Variable 'NoSuchType' not declared` | 同左 |

**`new()` 在旧版恒返回 `{}`，与声明顺序无关，也与字段错位无关。**
注意第一行：`E()` 构造器调用有字段（虽然多了幽灵），`new(E)` 却完全没有。
**同一个 struct，两条路径结果不同** —— 这本身就说明是两个独立问题。

### 4.2 成因：旧版 `new()` 硬编码「0 个字段」

`59c152e`（struct 修复前）的 `Compiler.hpp:849-852`：

```cpp
} else if (name == "new") {
    // new(Type) - 创建零值对象
    emit(OP_STRUCT_NEW);
    emit(dst);
    emit(0); // 0 个字段
}
```

`emit(0)` —— 字段数**写死为 0**。
所以 `new(T)` 必然产出空对象，与 `struct T` 怎么声明完全无关。

### 4.3 证据链：填表代码是 `8dd758b` 才有的

```
$ git show <commit>:interpreter/compiler/Compiler.hpp | grep structTypes_
  2f647bf: 0 处
  a303c65: 0 处
  59c152e: 0 处
  8dd758b: 3 处
      auto it = structTypes_.find(typeName);
      structTypes_[nameTok.text] = fields;                        // 1767  ctor 路径
      structTypes_[tokens[i + 1].text] = scanStructFields(open, endPos);  // 3004  prescan
```

`structTypes_` 这个表**在 `8dd758b` 之前根本不存在**。
旧版 `new()` 无从查表，只能 `emit(0)`。

### 4.4 预扫描（`Compiler.hpp:2998-3004`）就是为 `new()` 补的

```cpp
if (t.kind == TokenKind::STRUCT && i + 1 < n &&
    tokens[i + 1].kind == TokenKind::IDENTIFIER) {
    size_t open = (i + 2 < n && tokens[i + 2].kind == TokenKind::LBRACE)
                      ? i + 3 : n;
    size_t endPos = open;
    if (open < n)
        structTypes_[tokens[i + 1].text] = scanStructFields(open, endPos);
}
```

这就是为什么 `new(E)` **写在 `struct E` 之前**也能工作：
预扫描在编译前扫全文件，先把字段表填好。
探针实测（`8dd758b` 源码）：

```eko
r := new(E)
print("A=", r)
struct E { k int }
r2 := new(E)
print("B=", r2)
```
```
旧: A= {} | B= {}
新: A= {k: nil} | B= {k: nil}
```

`A` 和 `B` 都对 —— 预扫描生效，与声明顺序无关。

### 4.5 副作用：未声明类型的报错信息具有误导性

`new(NoSuchType)` 在新旧两版都报：
```
错误 [1:9]: Variable 'NoSuchType' not declared
```

**注意这条错误来自 `SemanticAnalyzer` 的未声明变量检查，不是 `Compiler.hpp:1098`
的 `new(...)：未声明的 struct 类型`。** 后者在旧版根本到不了
（`structTypes_` 不存在 → 查不到 → 但那时连查表代码都没有）。

`Compiler.hpp:1090-1094` 的注释写了这个设计意图：
> 查不到类型名时报错而不是静默发 0 字段：`new(Foo)` 里 Foo 没声明过
> 是用户能修的笔误，静默给一个空对象会让人以为「struct 就是要先赋值才有字段」。

**这个意图在 `8dd758b` 已实现，但被分析器抢先报错挡住了，用户永远看不到它。**
这是**未确认**项：我没有验证「若类型名同时是一个已声明变量会怎样」，
也没查 `SemanticAnalyzer` 里 `new` 实参的具体检查规则。
若要修，得让分析器对 `new(X)` 的实参走「struct 类型」检查而非「变量」检查。

---

## 5. 修复建议

### 5.1 幽灵字段：**无需再改，已修**

`scanStructFields`（`Compiler.hpp:1725`）的 `p += 2` 成对消费是正确的修复。
共享二进制只是没编进去。**请调度方重建 `ekoc.exe`，72/72 即会通过。**

建议补一条**机制性**回归断言（现有 `test_struct_decl.expected` 只覆盖具名字段）：

```eko
// 断言「类型 token 不进字段表」，而不是只断言最终 map 的内容
struct P { a int, b int, c int }
p := P()
print(len(p))     // 必须是 3。旧缺陷下体里 6 个 IDENTIFIER 会得到 4 个键
```

理由：现有 golden 测的是 `{x, y}` 这类**具名**用例，
而幽灵字段的本质是**类型 token 泄漏**。用「同类型多字段」才能压住它 ——
`{a int, b str}`（异类型）恰好因为 `int`/`str` 各只出现一次，键数与错位假设巧合一致，
**区分力弱**。`m1_allint.eko` 的区分力最强（6 个 IDENTIFIER → 旧版 4 键 / 正确 3 键）。

### 5.2 `new(T)` 恒 `{}`：**已修，但报错信息有残留问题**

`Compiler.hpp:1104-1110` 的查表实现已正确。残留问题：

**建议改动 `SemanticAnalyzer` 对 `new(X)` 实参的检查**（我未定位到具体行号，**未确认**），
让「未声明的 struct 类型」这条更准确的错误能真正送达用户，
而不是被笼统的 `Variable 'X' not declared` 抢先。

**明确不建议**动 `Compiler.hpp:1096-1103` —— 那段逻辑本身是对的。

### 5.3 建议补的测试

| 用例 | 断言 | 挡住什么 |
|---|---|---|
| `m1_allint.eko` | `len == 3` | 类型 token 泄漏（同类型，区分力最强）|
| `m2_mixed.eko` | `len == 2` | 同上（异类型）|
| `m3_default.eko` | `len == 2` | 默认值不影响字段表 |
| `m4_wide.eko` | `len == 8` | 无逗号分隔的多字段 |
| `m5_typefirst.eko` | `len == 2` | 「类型在前」写法 |
| `new` 前后顺序各一例 | 字段都在 | 预扫描是否仍生效 |
| `isTypeWord` vs `isTypeKeyword` 白名单相等断言 | 逐字相等 | 两份实现漂移（**§2.6 未确认项**）|

**这五个 `.eko` 已在 `test\agent-structmin\`。**
我**没有**为它们生成 `.expected`，也没接进 `run_all_expected.py` ——
按纪律「不给已知错误行为写 `.expected`」，而当前源码下它们全过，
所以是否入库、叫什么名字，请调度方决定。

---

## 6. 纪律遵守情况

- **只读** `interpreter\`：未修改该目录下任何文件。探针只**读**源码，
  输出到仓库根 `ekoc_probe.exe`（编译完已保留，供调度方复核）
- 未触碰 `test\test_struct_decl.expected`（golden 保持原样）
- 未触碰任何现有 `test_*.eko`
- 新增文件仅在 `test\agent-structmin\`（5 个 `.eko`）与本文件
- 未执行 `git add` / `commit` / `reset` / `stash`
- 全部文件经 Write 工具写入（无 `Set-Content` / `Out-File` / `>` 重定向）
- 编码自检结果见 §7

---

## 7. 待调度方确认的三项

1. **`isTypeWord` 与 `isTypeKeyword` 白名单是否逐字相同** —— 肉眼一致，未机器 diff。
   若漂移，`native` 与 `VM` 会在某类型上分歧（§2.6）
2. **`SemanticAnalyzer` 里 `new(X)` 实参的检查规则** —— 我没定位到行号，
   §4.5 的修复建议因此无法给出行号（§4.5）
3. **共享 `ekoc.exe` 是否可重建** —— 源码已含修复，二进制滞后。
   重建后请以 `run_all_expected.py` 72/72 为验收判据（§1）

## 8. 一条方法论备注

本任务的核心细节（`int` 出现在 g 和 h 中间）本应直接指向「错位一格」，
但**那个细节其实什么都不能证明** —— 因为 `print` 一个 map 时按哈希遍历，
输出顺序与插入顺序无关（§2.4 有直接反证）。

**症状里那些「位置」「顺序」类的信息，在涉及哈希容器的输出里一律不可用作证据。**
本案里只有**字段数**（`len`）是可靠观测量，而它恰好指向
「所有 IDENTIFIER 都收」而非「错位一格」。

这一条与 `13-syntax-coverage-and-defects.md` §18.3 的判据同源：
**优先找两侧一致或可计数的事实，别拿顺序当证据。**
