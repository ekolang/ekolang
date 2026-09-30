# 02 · AST 与解析（Parser & AST）

> 实施对照文档（2/10）。主文档：[语言开发路线图](../语言开发路线图.md)。
> 模块位置：规划 `interpreter/ast/`、`interpreter/parser/`。**parser 尚未接入 `Compiler.hpp` 编译流程**。

> **实测核查（2026-09-29）**：这不是遗漏而是**原设计** —— 路线图第 31 行把「`Compiler`
> 不解析源码文本，只消费 `Lexer.tokenize` 的 token」列为**已完成的架构决定**。
> 因此 VM 与 native 走**两条互不相通的前端**：`Compiler.hpp`（2810 行，扫 token）中
> `ast::` 出现 **0 次**，`NativeBackend.hpp`（1634 行）中 `ast::` 出现 **208 次**。
>
> 合并两条前端的前提是 AST 表达能力足够 —— 实测**尚不够**，缺口与「AST 虚高」节点
> 逐条列在 [`docs/tech/12-ast-expressiveness.md`](12-ast-expressiveness.md)。

## 1. 定位
独立的递归下降 Parser 产出 AST，解耦「识别语法」与「生成字节码」。AST 是模型理解程序结构的**显式中间形态**——比直接读字节码或原始文本更易被 LLM 推理（参考 Python 的 `ast` 模块被广泛用于代码分析/转换）。

## 2. 命名与位置规范

| 项 | 规范 |
|----|------|
| 文件夹 | `interpreter/ast/`（AST 节点）、`interpreter/parser/`（Parser） |
| 文件 | `interpreter/ast/ast.hpp`、`interpreter/parser/parser.hpp` |
| 类名 | `AstNode`（基类）、`Stmt`、`Expr`、`Parser`、`ParseError` |
| 节点子类 | `VarDeclStmt`、`FuncDeclStmt`、`IfStmt`、`WhileStmt`、`ForStmt`、`BinaryExpr`、`CallExpr`、`LiteralExpr` |
| 命名约定 | 目录小写；文件小写蛇形 `.hpp`；节点类 PascalCase 且以 `Stmt`/`Expr` 结尾 |

## 3. 现状（对照代码）
- **已完成独立 Parser**：`Compiler.hpp` 仍保留边解析边发射的通道（VM 执行路径），但新增 `interpreter/parser/parser.hpp` 与 `interpreter/ast/ast.hpp` 提供独立的 AST 通道。
- `Parser` 已识别 `keywords.json` 全部结构：`print/if/else/while/for/var/const/func/class/switch/case/default/import/return/break/continue/try/catch/true/false/nil` 及 `console.*` 命令。
- 已提供 AST 节点类型与 `--dump-ast`（见 `src/main.cpp`）。

## 4. 缺口（已解决）
1. ✅ AST 数据结构已建立，可做语法级变换/校验/序列化。
2. ✅ 语法结构已全覆盖（`switch/class/import/try` 均有解析分支，`try/catch` 为骨架，异常绑定留待语义阶段）。
3. ✅ 语法错误具备 panic-mode 恢复（同步到语句边界继续诊断）。

## 5. 实施步骤（小阶段）
- **2.1 AST 节点定义**：`interpreter/ast/ast.hpp` 定义 `Stmt`/`Expr` 基类，节点包括 `VarStmt`/`ConstStmt`/`FuncStmt`/`ClassStmt`/`IfStmt`/`WhileStmt`/`ForStmt`/`SwitchStmt`/`ReturnStmt`/`BreakStmt`/`ContinueStmt`/`TryStmt`/`ImportStmt`/`ConsoleStmt`/`BlockStmt`/`ExprStmt`，表达式含 `LiteralExpr`/`VariableExpr`/`MemberExpr`/`IndexExpr`/`UnaryExpr`/`BinaryExpr`/`AssignExpr`/`CallExpr`/`ListExpr`，并统一 `toJson()` 序列化。
- **2.2 递归下降 Parser**：`interpreter/parser/parser.hpp` 从 `Lexer` 的统一 token 流构造 AST，覆盖 `keywords.json` 全部结构（`switch/case`、`class`、`try/catch` 建骨架）。
- **2.3 语法错误报告**：期望 token 缺失抛带行号 `PanicError`（含 `line`/`column`），`synchronize()` 跳至语句边界继续诊断；`ParseError` 为可复用基类。
- **2.4 语法糖降格**：解析阶段保留 `ForStmt` 节点（执行/编译按 `while` 展开）；`+=`/`-=`/`*=`/`/=` 在 AST 层展开为 `Assign{target, Binary{op, target, value}}`；序列化中 `for` 仍保留原语义便于阅读。
- **2.5 AST 序列化**：`--dump-ast` 输出可读 JSON 树（`src/main.cpp` 接入），供快照测试与模型消费。

## 6. AI 友好性
- ✅ 显式 AST 让模型可对「代码 ↔ 结构」双向映射（生成、改写、解释都更稳）。
- ✅ `--dump-ast` 提供**可验证中间产物**：模型生成代码后可比对 AST 是否符合意图。
- ✅ 独立的文件级可解析 Parser（无上下文）已落地，模型可在编译前获得结构化反馈。
- 反例：C++ 的解析依赖模板/宏/ADL 的全局上下文，单一文件无法独立解析；EKO 的 Parser 保持**无上下文文件级可解析**。

## 7. 用法
```bash
# 仅解析并输出 AST（JSON），不执行
eko.exe test/test_ast.eko --dump-ast

# 复合赋值降格示例：x += 5  →  {Assign x {Binary + x 5}}
# 错误恢复示例：遇语法错误打印 [行:列] 并跳过到下一语句继续解析
```

## 8. 下一步
- Phase 3（语义分析）将消费本 AST，在 `try/catch` 处补齐异常绑定，并做类型/作用域校验。
