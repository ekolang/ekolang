# 01 · 词法与配置驱动（Lexer & Config-Driven）

> 实施对照文档（1/10）。主文档：[语言开发路线图](../语言开发路线图.md)。
> 模块位置：`interpreter/compiler/Lexer.hpp` `interpreter/compiler/Compiler.hpp` `interpreter/SemanticAnalyzer.hpp` `interpreter/Interpreter.hpp` `keywords.json`

> 状态：**实施已完成**（1.1–1.5 全部落地，见第 5 节）。本文件原为「现状 + 计划」，现更新为「现状 + 已完成对照」。

## 1. 定位
词法分析是 EKO 的「门面」。其特点是以 `keywords.json` 为**唯一配置源**驱动 token 生成——这是 AI 友好的关键：当模型需要新增语法，只改 JSON 而非 C++ 即可，且所有合法 token 集合可被静态枚举，便于 LLM 在生成代码时自校验。

## 2. 命名与位置规范

| 项 | 规范 |
|----|------|
| 文件夹 | `interpreter/compiler/`（统一词法器 + 编译器）、`interpreter/`（解释器主程序）、根目录 `keywords.json` |
| 文件 | `interpreter/compiler/Lexer.hpp`（统一词法器）、`interpreter/compiler/Compiler.hpp`（复用词法器）、`interpreter/Interpreter.hpp`（header-only）、`keywords.json` |
| 类名 | `Lexer`、`Token` |
| 枚举 | `TokenKind`（统一 token 类型，已实现） |
| 命名约定 | 头文件小写蛇形 `.hpp`；类名 PascalCase；枚举 PascalCase；成员小写驼峰 |

## 3. 现状（对照代码）
- `keywords.json` 含五类：`keywords`（if/else/while/for/switch/case/default/break/continue/return/func/class/var/const/import/true/false/none/and/or/not）、`operators`、`delimiters`、`console`（print/input/read/write/clear/prompt）、`debug`（try/catch/log）。
- `interpreter/compiler/Lexer.hpp`：**统一词法器**，以 `keywords.json` 为唯一配置源（缺失时回退内建默认值）。定义单一 `TokenKind` 枚举（`END`/`ERROR`/`IDENTIFIER`/`INT`/`FLOAT`/`STRING` + 各关键字 kind），被解释器主程序、`Compiler`、演示程序共用。
- `LexerConfig`：由 JSON 填充 `keywordKinds`/`keywordWords`/`operators` 等；`kindForWord()` 将单词映射为 `TokenKind`，并**同时接受 `none` 与 `nil`**，二者统一为 `NIL`。
- 数字扫描区分 `INT`/`FLOAT`：支持十六进制（`0x..`）与科学计数法（含 `e`/`E`），按是否有小数点/指数决定产出 `INT` 还是 `FLOAT`；字符串支持 `\n \t \\ \"` 转义。
- `Compiler.hpp` 复用统一词法器：删除全部内联 `scanXxx`（`scanIdentifier`/`scanNumber`/`scanString`…），改为 `lexer.tokenize(src)` 取 token 流。
- `SemanticAnalyzer.hpp`：`inferType`/`analyzePrimaryExpr` 处理 `INT`/`FLOAT`（统一归 `FLOAT`，契合 VM 全浮点模型）。
- `Interpreter.hpp`：词法错误提示含非法字符，如 `Lexical error: 非法字符 '...'`，附 `[行:列]`。

## 4. 缺口（已全部闭合）
1. ~~两套词法器并存~~ → 已解决：统一词法器 `interpreter/compiler/Lexer.hpp` 被 `Compiler`、解释器、演示共用，`Compiler` 经 `keywords.json` 驱动。
2. ~~命名不一致~~ → 已解决：`kindForWord()` 同时登记 `none`/`nil` 且均映射 `NIL`，规范名统一。
3. ~~类型未标~~ → 已解决：数字在 token 层区分 `INT`/`FLOAT`，字符串标 `STRING`。
4. ~~错误弱~~ → 已解决：非法字符产出 `ERROR` token，附 `[行:列]` 与 `非法字符` 提示。

## 5. 实施步骤（小阶段，已完成 ✅）
- **1.1 统一 Token 模型** ✅：`interpreter/compiler/Lexer.hpp` 定义单一 `TokenKind` 枚举，解释器/编译器/演示共用，消除字符串 `category` 与枚举双表示。
- **1.2 配置驱动词法器** ✅：`Lexer.hpp` 以 `keywords.json` 为权威，支持五类全量；`capability`/`skipDepth` 进入 `LexerConfig` 结构化字段。
- **1.3 字面量语义化** ✅：数字区分 `INT`/`FLOAT`，字符串标 `STRING`，支持十六进制与科学计数法。
- **1.4 错误恢复** ✅：非法字符报 `[行:列] 非法字符`（见 `Interpreter.hpp` / `Lexer` 的 `ERROR` token）。
- **1.5 去冗余** ✅：`Compiler` 复用统一词法器，删除全部内联 `scanXxx`，改用 `tokenize()` token 流。

## 6. AI 友好性
- ✅ 全部关键字/运算符可从 `keywords.json` 程序化枚举 → LLM 可在上下文注入「合法 token 表」避免幻觉。
- ✅ 单一权威词法器（`Lexer.hpp`）→ 生成代码后有确定性的 token 校验路径。
- ✅ `none`/`nil` 双名已统一为 `NIL`，显著降低模型混用风险。
- ✅ 非法字符带 `[行:列]` 报错 → 模型可由错误信息定点修正生成内容。
- 反例（为何不学 C++）：C++ 的 token 经宏/模板展开后语义随上下文巨变，难以被模型静态预测；EKO 保持「文本→token」映射是**上下文无关**的。
