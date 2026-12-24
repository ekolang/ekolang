# ekolang 词法分析器与语法解析器设计缺陷报告

## 概述

本报告基于对 ekolang 语言实现的深入源码分析，对照 Lua 5.4.9 和 Go 1.27.2 的编译器设计，识别出词法分析器（Lexer）、语法解析器（Parser）和 AST 设计中的关键缺陷。

**分析范围**：
- ekolang：`interpreter/compiler/Lexer.hpp`、`interpreter/parser/parser.hpp`、`interpreter/ast/ast.hpp`、`keywords.json`
- Lua 5.4.9：`src/llex.c`、`src/lparser.c`
- Go 1.27.2：`src/cmd/compile/internal/syntax/scanner.go`、`parser.go`

---

## 缺陷清单

### 1. Unicode 标识符支持缺失

**严重程度**：高  
**位置**：`Lexer.hpp:440-454`

```cpp
bool isAlpha(char c) const {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
bool isDigit(char c) const {
    return c >= '0' && c <= '9';
}
```

**问题描述**：  
`isAlpha` 和 `isDigit` 仅支持 ASCII 字符（a-z, A-Z, 0-9, _）。这导致：
- 中文变量名（如 `变量`）无法识别
- Unicode 字母（如 `é`、`α`）无法识别
- 与 Go（使用 `unicode` 包）和 Lua（使用 `lislalpha` 宏支持 locale）相比，国际化支持严重不足

**对照**：
- Go `scanner.go:104`：`isLetter(s.ch) || s.ch >= utf8.RuneSelf && s.atIdentChar(true)` — 完整 Unicode 支持
- Lua `llex.c`：使用 `lislalpha` 宏，可配置 locale

**改进建议**：  
引入 `<cctype>` 或 `<unicode>` 库，使用 `std::iswalnum` 或自行实现 Unicode 字母判断。至少应支持 BMP 平面内的字母字符。

---

### 2. 字符串转义序列不完整

**严重程度**：高  
**位置**：`Lexer.hpp:763-775`

```cpp
case State::STRING_ESCAPE:
    switch (c) {
        case 'n': current_text += '\n'; break;
        case 't': current_text += '\t'; break;
        case 'r': current_text += '\r'; break;
        case '\\': current_text += '\\'; break;
        case '"': current_text += '"'; break;
        case '\'': current_text += '\''; break;
        default: current_text += c; break;  // 静默忽略未知转义
    }
```

**问题描述**：  
仅支持 6 种基本转义序列（`\n`、`\t`、`\r`、`\\`、`\"`、`\'`），缺少：
- `\a`（响铃）、`\b`（退格）、`\f`（换页）、`\v`（垂直制表符）
- `\0`（空字符）
- `\xHH`（十六进制转义）
- `\uHHHH`（Unicode 转义）
- 行继续符 `\` + 换行

未知转义序列被静默忽略（`default: current_text += c`），这会导致 `\q` 被解析为 `q` 而不是报错，隐藏用户错误。

**对照**：
- Lua `llex.c:396-437`：完整支持 `\a \b \f \n \r \t \v \x \u \z` 及行继续符
- Go `scanner.go`：通过 `escape()` 函数支持完整转义序列

**改进建议**：  
补充完整转义序列，对未知转义序列报错而非静默忽略。

---

### 3. 浮点数解析精度丢失风险

**严重程度**：高  
**位置**：`Lexer.hpp:477-508`

```cpp
double numberValue(TokenKind& outKind) {
    // ...
    outKind = TokenKind::INT;
    try {
        current_ival = std::stoll(current_text);
        return static_cast<double>(current_ival);
    }
    catch (...) {
        try {
            double d = std::stod(current_text);
            current_ival = static_cast<int64_t>(d);  // 截断！
            return d;
        }
        catch (...) { current_ival = 0; return 0; }
    }
}
```

**问题描述**：  
当整数解析失败（如溢出）回退到浮点解析时，`current_ival` 被强制转换为 `int64_t`，导致：
- 小数部分被截断（`123.456` → `123`）
- 大整数精度丢失（`9007199254740993` → `9007199254740992`）
- Token 类型仍为 `INT`，但 `inum` 值不精确

**对照**：
- Lua `llex.c:247-255`：严格区分 `TK_INT` 和 `TK_FLT`，使用 `luaO_str2num` 精确解析
- Go `scanner.go`：通过 `LitKind` 区分 `IntLit`、`FloatLit` 等

**改进建议**：  
溢出时应将 Token 类型改为 `FLOAT`，或单独标记为 `OVERFLOW`，避免类型与值不匹配。

---

### 4. 运算符优先级硬编码，无优先级表

**严重程度**：中  
**位置**：`parser.hpp:884-1032`

```cpp
std::unique_ptr<ast::Expr> expression() { return assignment(); }
std::unique_ptr<ast::Expr> assignment() { /* ... */ }
std::unique_ptr<ast::Expr> ternary() { /* ... */ }
std::unique_ptr<ast::Expr> orExpr() { /* ... */ }
std::unique_ptr<ast::Expr> andExpr() { /* ... */ }
std::unique_ptr<ast::Expr> equality() { /* ... */ }
std::unique_ptr<ast::Expr> comparison() { /* ... */ }
std::unique_ptr<ast::Expr> term() { /* ... */ }
std::unique_ptr<ast::Expr> factor() { /* ... */ }
std::unique_ptr<ast::Expr> unary() { /* ... */ }
```

**问题描述**：  
运算符优先级通过函数调用层次隐式编码，而非显式优先级表。这导致：
- 添加新运算符需要插入新函数层，破坏现有结构
- 无法处理同一优先级内的结合性（左结合/右结合）
- 优先级顺序分散在多个函数中，难以维护
- 与 Lua 的 `priority[]` 表和 Go 的 `prec` 字段相比，可扩展性差

**对照**：
- Lua `lparser.c:1241-1252`：显式优先级表 `priority[]`，支持左右优先级分别定义
- Go `scanner.go:43`：`prec int` 字段，词法阶段即携带优先级信息

**改进建议**：  
引入优先级表结构，每个运算符定义 `(left_prec, right_prec)`，解析时循环查表。

---

### 5. 错误恢复机制粗糙

**严重程度**：中  
**位置**：`parser.hpp:174-183`

```cpp
void synchronize() {
    advance(); // 跳过触发错误的 token
    while (!isAtEnd()) {
        if (previous().kind == TokenKind::SEMICOLON) return;
        if (isAtStatementStart()) return;
        if (peek().kind == TokenKind::RBRACE) return;
        advance();
    }
}
```

**问题描述**：  
panic-mode 错误恢复过于简单：
- 同步集仅包含语句起始关键字，缺少更细粒度的同步点
- 没有 follow set 概念，可能跳过过多或过少
- 错误恢复后继续解析可能产生级联错误
- 没有错误计数限制，可能陷入无限循环

**对照**：
- Go `parser.go:326-375`：`stopset` 位掩码 + `followlist` 参数，精细控制同步点
- Lua `lparser.c`：无错误恢复（直接抛出异常），但错误信息精确

**改进建议**：  
引入 follow set 机制，针对不同语法结构定义合法后续 token 集合。

---

### 6. AST 缺少 Visitor 模式实现

**严重程度**：中  
**位置**：`ast.hpp:61-62`（所有节点）

```cpp
struct LiteralExpr : Expr {
    // ...
    void accept(AstVisitor&) const override {}  // 空实现
    // ...
};
```

**问题描述**：  
`accept` 方法全部为空实现，`AstVisitor` 前向声明但未定义。这导致：
- 无法遍历 AST 进行语义分析
- 无法实现常量折叠、死代码消除等优化
- 每个后端（VM/Native）必须自行递归遍历，代码重复
- 与 Go 的 `Walk`/`Visit` 模式和 Lua 的 `luaK_*` 函数相比，扩展性差

**对照**：
- Go `nodes.go`：完整的 `Walk` 模式，支持自定义 visitor
- Lua `lparser.c`：直接在解析时生成字节码，无独立 AST 遍历阶段

**改进建议**：  
定义 `AstVisitor` 基类，为每种节点类型实现 `visitXxx` 方法，提供默认遍历逻辑。

---

### 7. 缺少分号自动插入机制

**严重程度**：中  
**位置**：`parser.hpp`（全局）

**问题描述**：  
ekolang 要求显式分号，没有类似 Go 的自动分号插入（ASI）机制。这导致：
- 用户必须记住每条语句加分号
- 换行符无语义，与 Go/Lua 的「换行即分号」风格不符
- 从 Go 迁移代码时容易出错

**对照**：
- Go `scanner.go:33`：`nlsemi bool` — 跟踪是否需要插入分号
- Lua `llex.c:36`：`currIsNewline` — 换行符触发行号增加

**改进建议**：  
实现基于换行符的分号自动插入，或至少提供可选的宽松模式。

---

### 8. 类型系统不完整且重复定义

**严重程度**：中  
**位置**：`parser.hpp:316-321` 与 `Builtins.hpp`（推测）

```cpp
static bool isTypeWord(const std::string& s) {
    return s == "int" || s == "str" || s == "string" || s == "float" ||
           s == "float64" || s == "bool" || s == "byte" || s == "num" ||
           "number" || s == "any" || s == "void" || s == "map" ||
           s == "list" || s == "slice" || s == "chan";
}
```

**问题描述**：  
类型名列表在 parser 和 compiler 中重复定义，且不一致：
- `isTypeWord` 包含 `num`、`number`、`any`、`void` 等保留字
- 与 `Builtins.hpp` 的 `isTypeKeyword` 可能不同步
- 缺少泛型类型参数支持（`[]T`、`map[K]V`、`func(...) T`）

**对照**：
- Go `parser.go:1322-1541`：完整的 `type_()` 函数，支持所有类型语法
- Lua：无类型系统（动态类型）

**改进建议**：  
统一类型名定义到单一源（如 `keywords.json`），并扩展支持泛型类型。

---

### 9. 缺少原始字符串（Raw String）支持

**严重程度**：低  
**位置**：`Lexer.hpp:747-761`

**问题描述**：  
ekolang 仅支持短字符串（`"` 或 `'` 包围），缺少：
- 原始字符串（`` `...` ``）— 无需转义
- 长字符串（`[[...]]`）— 多行支持

这导致包含引号或换行的字符串难以书写，如正则表达式、HTML 模板。

**对照**：
- Go `scanner.go:130-134`：`` ` `` 原始字符串和 `'` rune 字面量
- Lua `llex.c:476-485`：`[[...]]` 长字符串和 `[==[...]==]` 变体

**改进建议**：  
至少添加 `` ` `` 原始字符串支持，参考 Go 的实现。

---

### 10. 行号计算硬编码假设

**严重程度**：低  
**位置**：`Lexer.hpp:851`

```cpp
line = 1 - eko_prelude::lineOffset();
```

**问题描述**：  
行号计算假设 `eko_prelude::lineOffset()` 恒为 0 或 1。这很脆弱：
- 如果 prelude 被压成多行，行号会整体偏移
- 用户根据错误信息定位代码时会看到错误的行号
- 与 Go 的 `PosBase` 机制相比，缺乏灵活性

**对照**：
- Go `positions.go`：`PosBase` 机制，支持文件包含和行号映射
- Lua `lparser.c`：简单的行号计数器，无 prelude 概念

**改进建议**：  
改为相对于文件开头的绝对行号，或在 prelude 插入时记录偏移量。

---

### 11. 缺少前瞻 Token（Lookahead）机制

**严重程度**：低  
**位置**：`Lexer.hpp`（全局）

**问题描述**：  
Lexer 每次只处理当前 token，没有前瞻缓冲区。这导致：
- `tryShortVarDecl` 等需要回溯的场景必须保存/恢复位置
- 无法高效处理需要多 token 前瞻的语法（如 `a.b.c.d`）
- 与 Go 的 `scanner` 和 Lua 的 `lookahead` 相比，解析效率低

**对照**：
- Lua `llex.c:172`：`ls->lookahead` 支持单 token 前瞻
- Go `scanner.go`：流式处理，但 parser 有 `peek()` 机制

**改进建议**：  
添加单 token 前瞻缓冲区，减少回溯需求。

---

### 12. 错误信息缺乏上下文

**严重程度**：低  
**位置**：`parser.hpp:150-154`

```cpp
void error(const Token& tok, const std::string& msg) {
    hadError = true;
    std::cerr << "[" << tok.line << ":" << tok.column << "] 语法错误: "
              << msg << " (遇到 '" << tok.text << "')\n";
}
```

**问题描述**：  
错误信息仅包含行列号和当前 token，缺少：
- 期望的 token 列表（如 `期望 ';' 或 ')'`）
- 错误发生的语法上下文（如 `在函数 foo 中`）
- 与 Lua 的 `luaG_addinfo` 和 Go 的 `syntaxErrorAt` 相比，用户体验差

**对照**：
- Lua `llex.c:111-116`：`lexerror` 包含行列号和 token 上下文
- Go `parser.go:239-297`：`syntaxErrorAt` 提供详细的错误位置和消息

**改进建议**：  
增强错误消息，包含期望的 token 类型和语法上下文。

---

### 13. 注释不作为 Token 报告

**严重程度**：低  
**位置**：`Lexer.hpp:777-796`

**问题描述**：  
注释被直接跳过，不产生任何 token。这导致：
- 无法实现文档提取工具（如 Go 的 `godoc`）
- 无法保留注释信息用于调试
- 与 Go 的 `comments` mode flag 相比，功能受限

**对照**：
- Go `scanner.go:22-28`：`comments` 和 `directives` mode flags，可选择性报告注释
- Lua：无注释保留机制

**改进建议**：  
添加注释 token 类型，支持可选的注释保留模式。

---

### 14. 缺少常量折叠和编译时求值

**严重程度**：：低  
**位置**：`ast.hpp:57-75`

```cpp
struct LiteralExpr : Expr {
    enum class Type { INT, FLOAT, STRING, BOOL, NONE } type;
    std::string value; // 原始文本（语义分析阶段再求值）
    // ...
};
```

**问题描述**：  
`LiteralExpr` 仅存储原始文本，没有预计算值。这导致：
- 无法在解析阶段进行常量折叠（如 `2 + 3` → `5`）
- 每次求值都需要重复解析字符串
- 与 Go 的常量表达式求值相比，性能差

**对照**：
- Go `parser.go`：常量表达式在解析时求值
- Lua：无编译时求值（动态类型）

**改进建议**：  
在 `LiteralExpr` 中添加预计算值字段，或在语义分析阶段统一求值。

---

### 15. 缺少解析树（CST）与 AST 的区分

**严重程度**：低  
**位置**：`ast.hpp`（全局）

**问题描述**：  
ekolang 只有 AST，没有 CST（具体语法树）。这导致：
- 无法实现代码格式化工具（如 `gofmt`）
- 无法保留语法细节（如括号、注释）
- 与 Go 的 `syntax.Parse` 返回 CST 相比，功能受限

**对照**：
- Go `parser.go`：返回完整的 CST，包含所有语法细节
- Lua：无独立 CST（直接生成字节码）

**改进建议**：  
如果需要支持代码格式化或语法高亮，考虑保留 CST 或添加语法细节字段。

---

## 总结表格

| 编号 | 缺陷 | 严重程度 | 类别 | 影响 |
|:---:|:---|:---:|:---:|:---|
| 1 | Unicode 标识符支持缺失 | 高 | Lexer | 限制国际化使用 |
| 2 | 字符串转义序列不完整 | 高 | Lexer | 功能缺失，隐藏错误 |
| 3 | 浮点数解析精度丢失 | 高 | Lexer | 数据精度问题 |
| 4 | 运算符优先级硬编码 | 中 | Parser | 可维护性差 |
| 5 | 错误恢复机制粗糙 | 中 | Parser | 用户体验差 |
| 6 | AST 缺少 Visitor 模式 | 中 | AST | 扩展性差 |
| 7 | 缺少分号自动插入 | 中 | Parser | 语法冗余 |
| 8 | 类型系统不完整 | 中 | Parser | 功能缺失 |
| 9 | 缺少原始字符串支持 | 低 | Lexer | 便利性差 |
| 10 | 行号计算硬编码 | 低 | Lexer | 调试困难 |
| 11 | 缺少前瞻 Token 机制 | 低 | Lexer | 性能问题 |
| 12 | 错误信息缺乏上下文 | 低 | Parser | 用户体验差 |
| 13 | 注释不作为 Token 报告 | 低 | Lexer | 工具支持受限 |
| 14 | 缺少常量折叠 | 低 | AST | 性能问题 |
| 15 | 缺少 CST 与 AST 区分 | 低 | AST | 工具支持受限 |

**缺陷统计**：
- 高严重度：3 个
- 中严重度：5 个
- 低严重度：7 个
- 总计：15 个

**最高严重程度**：高（Unicode 支持、字符串转义、浮点精度）

**优先修复建议**：
1. 立即修复浮点数精度问题（#3）— 影响数据正确性
2. 补充字符串转义序列（#2）— 影响功能完整性
3. 添加 Unicode 支持（#1）— 影响国际化
4. 实现 Visitor 模式（#6）— 提升代码可维护性
5. 引入优先级表（#4）— 提升可扩展性

---

**报告生成时间**：2026-10-11  
**分析工具版本**：ekolang 当前源码  
**对照版本**：Lua 5.4.9、Go 1.27.2
