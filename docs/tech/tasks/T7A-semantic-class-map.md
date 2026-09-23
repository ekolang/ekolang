# T7A · 语义分析层使能 class / map / 成员（并行子任务 A）

> 属 T7 系列。共享现状表与根因总览见 [T7-class-map-object.md](T7-class-map-object.md)。本文件只写 T7A 这一个代码路径的实施细节。

## 目标
修复 `SemanticAnalyzer`（token 流分析器）对三类语言结构的**误报拦截**，使 map 字面量、成员读写（`obj.x`）、`class` 语句不再报 `Variable not declared`。同时补齐运行路径 `Compiler.hpp` 对点成员与 `class` 的解析（见下方背景）。

## 背景（T7A 专属证据）
- `SemanticAnalyzer` 与 `parser` **双轨并行**，各自独立扫一遍 token；`run()` 开头先跑语义分析，出错即终止，是运行路径的**唯一拦截点**。
  - `--skip-semantic` 实测：`var o={"x":1}; print(o.x);` 不再报错（输出 `<object>`）→ 证明 Compiler/VM 的 map 通路已活，只差语义放行。
  - 但反汇编显示：`Compiler.hpp` 对 `o.x`（点成员）**未解析**（`print(o.x)` 被降为 `LOAD_GLOBAL o + PRINT`，成员赋值后代码全被吞）；`class` 关键字在 `parseStatement` 无分支（编出**只有 HALT**）。→ 运行路径需在 Compiler 层补齐点成员与 class。

## 范围
1. **`SemanticAnalyzer.hpp`**：
   - `analyzeAssignment`（485 行）：识别复合赋值目标 `IDENTIFIER (. IDENTIFIER | [ expr ])+ = expr` —— 只对最左基名 `find` 查符号表，成员名/下标表达式不查。
   - `analyzePrimaryExpr`（644 行）：加 `TokenKind::LBRACE` case —— 递归分析 `STRING : expr` 对，类型推断 `MAP`。
   - `analyzeStatement`（216 行）：加 `TokenKind::CLASS` case → `analyzeClass`（注册类名符号 `SymbolKind::CLASS`，pushScope 分析 body，类内 `func` 方法第一个参数 `self` 入作用域）。
   - `TypeKind` 增加 `MAP`（已有 ARRAY）与 `CLASS`；`SymbolKind` 增加 `CLASS`。
2. **`Compiler.hpp`**（运行路径，实际出字节码）：
   - `parsePrimary` / 后缀解析：支持 `. IDENTIFIER` → `GET_FIELD`/`SET_FIELD`（VM 已实现 OP，只差发射）。
   - `parseStatement`：加 `TokenKind::CLASS` 分支 → 解析类名 + 方法函数体（方法体函数登记，供 VM 调用）。
   - 核对 `parseCompoundAssign` 对 `obj.x += 1` 的展开（先读 `GET_FIELD` 再 `SET_FIELD`）。

## 涉及文件
- 改：`interpreter/compiler/SemanticAnalyzer.hpp`（analyzeStatement / analyzeAssignment / analyzePrimaryExpr / TypeKind / SymbolKind）
- 改：`interpreter/compiler/Compiler.hpp`（parsePrimary 点成员 / parseStatement CLASS）

## 实现步骤
1. 读 `SemanticAnalyzer.hpp` 的 `analyzeAssignment` / `analyzePrimaryExpr` / `analyzeStatement` 现状，标出确切入点。
2. `analyzeAssignment`：读基名后循环消费 `. IDENTIFIER` / `[ expr ]` 后缀，再校验 `=`；只用 `find(基名)`，成员名/下标表达式走 `analyzeExpression` 但不查符号。
   - **兼容 for 头**：`for (i = 0; i < n; i = i + 1)` 也走本函数，后缀循环遇到非 `.`/`[` 即停，不得破坏普通赋值。
3. `analyzePrimaryExpr`：加 `LBRACE` case，循环 `STRING (analyzeExpression as value) (, | })`，返回 `type = MAP`；空 `{}` 也算 MAP。
4. `analyzeStatement`：加 `CLASS` case → 消费类名（注册符号），`{` 后 pushScope，逐条分析类内语句（`func` 方法的第一个参数 `self` `declareLocal`），结束后 popScope。
5. `Compiler.hpp`：给 `parsePrimary` 的 IDENTIFIER 后缀加 `.` 分支发射 `GET_FIELD`；`parseStatement` 加 CLASS 分支发射方法体（复用现有函数发射），类名登记到 global。
6. 用 `--skip-semantic` 交叉验证：语义修复后，`obj.x`/map/class 用例在**不开** skip 时也应通过；`--disassemble` 确认 `GET_FIELD`/`SET_FIELD` 出现。

## 验收（T7A 局部）
- `var o={"x":1}; print(o.x); o.x+=10; print(o.x);`：不开 `--skip-semantic`，输出 `1` / `11`，无 `Variable not declared`。
- `class Counter { func inc(self){...} }`：不开 `--skip-semantic`，不报错，`--disassemble` 见方法体字节码。
- 既有用例（for 头 var、数组、函数、字符串）语义分析不回归。

## 风险 / 注意
- **token 流双轨**：`SemanticAnalyzer` 与 `Compiler` 是两套独立扫描。修复 Semantic 后运行路径仍可能因 Compiler 未解析点成员而错误——**T7A 必须同时改两处**，缺一不可。
- for 头赋值兼容（见步骤 2）。
- 类方法绑定 `c.inc(c)` 的 `self` 传参属后续（见 T7 索引「不建议本次做」）；类定义 + 显式 self 风格即可。

## 完成状态（实施记录）
> - 改动的文件与行号：
>   - `interpreter/compiler/SemanticAnalyzer.hpp`：`SymbolKind` 加 `CLASS`；`TypeKind` 加 `CLASS`；`analyzeStatement` 加 `CLASS → analyzeClass`；新增 `analyzeClass`（类名登记 `SymbolKind::CLASS`、pushScope 分析类体、`func` 方法首参 `self` 入作用域）；`analyzeAssignment` 重写为目标后缀（`. IDENTIFIER` / `[ expr ]`）+ 复合赋值（`+=`/`-=`/`*=`/`/=`）识别，仅对基名 `find`；`analyzePrimaryExpr` 加 `LBRACE` map 字面量 case（`STRING : expr` 对，type=MAP）；`analyze()` 全局作用域预声明内建 `len`/`has`。
>   - `interpreter/compiler/Compiler.hpp`：`parseIndexPostfix` 加 `. IDENTIFIER → GET_FIELD` 分支；`parseStatement` 加 `CLASS → parseClassDef` 分支；新增 `parseClassDef`（解析类名+类体，`func` 方法转 `parseMethod`）；新增 `parseMethod`（以 `"类名.方法名"` 登记函数，首参 `self` 当普通形参，方法体跳过顶层）；`parseStatement` IDENTIFIER 分支加 `DOT` 成员赋值路径；新增 `parseMemberAssignment`（`obj.x = v` / `obj.x += v` / `obj.x[idx] = v`）。
> - `--disassemble` 样例（含 `GET_FIELD`/`SET_FIELD`/class 方法体）：`var o={"x":1}; o.x+=10;` 反汇编含 `SET_FIELD`；`class Counter{func inc(self){return self.count+n;}}` 反汇编方法体位于顶层 `JUMP` 之后，含 `LOAD_LOCAL self` → `GET_FIELD count` → `ADD_FLOAT` → `RETURN`。
> - 局部验收结果：
>   - `var o={"x":1}; print(o.x); o.x+=10; print(o.x);` → 输出 `1` / `11`，不开 `--skip-semantic` 无报错。
>   - `test/test_t7a.eko`（map 成员读/复合赋值/下标/类方法）VM 输出 `1 11 9 100 300 9 7 10`，与 `.expected` 一致。
>   - 回归：`test_runner` **25/25 全部通过**（含既有 for 头 var、数组、函数、字符串用例，语义分析未回归）。
>   - 注意：`run()` 字节码缓存按源码哈希存于 CWD（`.lgg_cache_<hash>.bc`，相对路径），旧缓存会掩盖本次改动——测试前须 `Remove-Item .lgg_cache_*.bc` 或加 `--no-cache`。