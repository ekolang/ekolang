# 03 · 语义分析与类型（Semantic Analysis & Types）

> 实施对照文档（3/10）。主文档：[语言开发路线图](../语言开发路线图.md)。
> 模块位置：`interpreter/compiler/SemanticAnalyzer.hpp`、`semantic/semantic.c`、`semantic_main.c`

## 1. 定位
在 token 层做符号、作用域、类型检查。错误信息带 `[行:列]` 且可操作——这是 AI 友好的核心体验：模型把报错贴回上下文即可自修，类似 Python 的 traceback 文化。

## 2. 命名与位置规范

| 项 | 规范 |
|----|------|
| 文件夹 | `interpreter/compiler/`（C++ 分析器）、`semantic/`（C 版，规划废弃） |
| 文件 | `interpreter/compiler/SemanticAnalyzer.hpp`、`semantic/semantic.c`、`semantic/semantic.h`、`semantic/semantic_main.c` |
| 类名 | `SemanticAnalyzer`、`Symbol`、`Scope`、`SemanticError` |
| 枚举 | `SymbolKind`、`TypeKind` |
| 命名约定 | 类 PascalCase；枚举 PascalCase；错误结构 `SemanticError` 含 `message/line/column` |

## 3. 现状（对照代码）
- `SemanticAnalyzer.hpp` 已有：
  - `Symbol`：`name`/`kind`/`type`/`scope_level`/`line`/`column`。
  - `Scope`：含 `parent` 作用域链，提供 `find`（沿链向上）/`findLocal`（仅当前层）/`declare`（重复声明返回 false）。
  - `SemanticError`：`message/line/column`，经 `addError` 收集并触发 `error_callback`。
  - 枚举 `SymbolKind`（`VARIABLE/CONSTANT/FUNCTION/PARAMETER`）、`TypeKind`（`UNKNOWN/NIL/BOOL/INT/FLOAT/STRING/ARRAY/MAP/FUNCTION`）。
- 语句识别：`var`/`const`/`func`/`if`/`while`/`for`/`return`/`break`/`continue`/`print`/赋值/块（`{ }`）。
- **已实现的检查**：
  - 未声明变量（赋值与表达式引用均报 `Variable 'x' not declared`）。
  - 常量重赋值（`Cannot assign to constant 'x'`）。
  - 重复声明（`Variable 'x' already declared at line N` / `Function 'f' already declared`）。
  - `break/continue` 越界（`loop_depth == 0` 时报 `break/continue outside loop`）。
- 表达式按优先级爬升（`or → and → equality → comparison → add → mul → unary → primary`），对字面量做类型推断（INT/FLOAT→`FLOAT`、STRING→`STRING`、TRUE/FALSE→`BOOL`、NIL→`NIL`）。
- `semantic/semantic.c`：独立 C 版检查器，读 `keywords.json` 做 token 级分类/配对（括号、关键字计数），与 C++ 分析器职责重叠。

## 4. 缺口
1. **类型不匹配无报错**：`isCompatible` 已定义但未在赋值/运算处调用；`1 + "a"`、`if (1)`、`var x = 1; x = "s"` 均不报错。
2. **函数调用实参/形参未校验**：`analyzePrimaryExpr` 的调用分支只跳过实参，不比对签名（数量与类型）。
3. **两版分析器（C/C++）不一致**：结论可能冲突，需收敛。
4. **类型推断不完整**：`ARRAY/MAP/FUNCTION` 在 `TypeKind` 存在但无推断；`INT` 与 `FLOAT` 未区分（`inferType`/`analyzePrimaryExpr` 均归为 `FLOAT`）。
5. **小问题**：`analyzeFor` 中 `*(new TypeKind())` 内存泄漏；`analyzeFuncDecl` 重复声明报错后仍继续分析函数体。

## 5. 实施步骤（小阶段）
- **3.1 统一语义分析器**：以 `SemanticAnalyzer.hpp` 为权威，消费 AST（来自 02），废弃 C 版或收敛为 CLI。
- **3.2 类型检查规则**：在赋值/比较/算术处调用 `isCompatible`，对类型不匹配报错；区分 `INT`/`FLOAT`。
- **3.3 控制流校验**：`return` 在函数外报错、不可达代码告警（`break/continue` 越界已实现）。
- **3.4 函数签名检查**：形参/实参数量与类型匹配（接 `analyzeFuncDecl`，在调用点比对）。
- **3.5 未使用变量**：可选告警，提升生成代码质量；修复 `analyzeFor` 内存泄漏。

## 6. AI 友好性
- ✅ 带行号的错误 + 明确原因 → 模型可直接定位并修正（类 Python 报错文化）。
- ✅ 显式作用域/符号表 → 模型可推断「某名字在此处是否可见」。
- ⚠️ 当前缺类型不匹配与函数签名报错路径，模型生成错误代码时无反馈可学。
- 反例：C++ 模板/重载决议错误常产生数百行实例化回溯，模型难以归因；EKO 保持错误**局部、单因、可读**。
