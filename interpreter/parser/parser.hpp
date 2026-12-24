#pragma once
// 2.2 递归下降 Parser —— 从 token 流构建 AST
// 覆盖 keywords.json 全部结构（if/else/while/for/switch-case/class/func/var/const/
// import/return/break/continue/console/try-catch 骨架）。
// 2.3 语法错误：ParseError + panic-mode 错误恢复（同步到语句边界）。
// 2.4 语法糖降格：for -> while；x += e -> x = x + e。
#include <string>
#include <vector>
#include <memory>
#include <stdexcept>
#include <iostream>
#include <unordered_set>
#include "compiler/Lexer.hpp"
#include "ast/ast.hpp"
// ekoIsTypeName：类型名的唯一判据。类型位置**必须**查这张表，
// 否则 `chan bool` 里的 bool 会被当成变量引用（见 core/Builtins.hpp 的说明）。
#include "core/Builtins.hpp"

namespace parser {

// ───────────────────────── 2.3 语法错误 ─────────────────────────
struct ParseError : std::runtime_error {
    int line;
    int column;
    ParseError(const std::string& msg, int ln, int col)
        : std::runtime_error(msg), line(ln), column(col) {}
};

// Parser 内部异常：用于 panic-mode 恢复（非致命，可继续解析后续语句）
struct PanicError : ParseError {
    using ParseError::ParseError;
};

class Parser {
public:
    // 解析入口。hasError 指示是否存在语法错误（仍可产出部分 AST）。
    static std::unique_ptr<ast::Program> parse(const std::vector<Token>& tokens,
                                               bool& hasErrorOut) {
        Parser p(tokens);
        auto prog = p.parseProgram(hasErrorOut);
        return prog;
    }

private:
    const std::vector<Token>& tokens;
    size_t current = 0;
    bool hadError = false;
    int errorCount = 0;  // 连续错误计数，超过阈值时停止解析
    static constexpr int MAX_ERRORS = 10;  // 最大连续错误数，避免无限循环

    // 本文件里所有 `struct X` / `class X` / `interface X` 声明过的类型名。
    //
    // 为什么需要它：字段体的「类型在前 / 名在前」消歧，光靠内建类型白名单是不够的。
    //     struct Inner { k int }
    //     struct Outer { Inner a }     // 类型在前，类型是**自定义** struct
    // `Inner` 不在白名单里，于是消歧判它不是类型，把字段名读成 `Inner`、
    // 把真正的字段名 `a` 当成类型 —— 输出 {Inner: nil}，字段名整个丢了。
    // 这与已修的「幽灵字段」是同一类读槽错误（两个槽读反），只是触发条件不同。
    //
    // 构造时扫一遍全 token 收集：解析器一个文件只构造一次（见 parse），
    // 这次 O(n) 扫描换掉「每个 struct 体重扫一遍」。不区分嵌套层级 ——
    // 函数体里声明的 struct 同样是可用类型名，而「某个名字在文件某处是类型」
    // 就把它当类型，这个偏保守的方向是对的：语言本身对
    // `struct P { Foo Bar }`（字段 Foo、类型 Bar vs 字段 Bar、类型 Foo）
    // 存在真歧义，偏向「已声明的是类型」符合 Go 风格惯例。
    std::unordered_set<std::string> declaredTypeNames_;

    // 一个 token 是不是「类型声明的关键字」。
    //
    // interface 这一项**按文本判**，不写 TokenKind::INTERFACE：
    // Windows 侧的 `INTERFACE` 宏（经 VM/socket 头文件传递引入）会把它替换成
    // `IPrintDialogServices`，于是本文件里写 TokenKind::INTERFACE 会编译成
    //     error: 'IPrintDialogServices' is not a member of 'TokenKind'
    // 而同一个名字在 Compiler.hpp 里是**能**编译的 —— 因为 Interpreter.hpp
    // 先 include Compiler.hpp 再 include 本文件，宏在前者解析时尚未出现。
    // 这个「同一个 token kind 在一个头文件里能用、另一个里不能」的陷阱极难
    // 排查，故此处与 Compiler.hpp 一律走文本判定。
    static bool isTypeDeclKeyword(const Token& t) {
        if (t.kind == TokenKind::STRUCT || t.kind == TokenKind::CLASS) return true;
        return t.text == "interface";
    }

    explicit Parser(const std::vector<Token>& t) : tokens(t) {
        for (size_t k = 0; k + 1 < tokens.size(); ++k) {
            if (isTypeDeclKeyword(tokens[k]) &&
                tokens[k + 1].kind == TokenKind::IDENTIFIER) {
                declaredTypeNames_.insert(tokens[k + 1].text);
            }
        }
    }

    // ───────────────────────── 工具 ─────────────────────────
    const Token& peek() const {
        return tokens[current];
    }
    const Token& previous() const {
        return tokens[current > 0 ? current - 1 : 0];
    }
    bool isAtEnd() const {
        return peek().kind == TokenKind::END;
    }
    const Token& advance() {
        if (!isAtEnd()) current++;
        return previous();
    }
    // 前瞻第 n 个 token（n=0 即 peek()）。越界时返回最后一个 token（END），
    // 所以调用方不必自己判长度 —— 末尾只有 END 一个哨兵，越界也读得到它。
    const Token& peekAt(size_t n) const {
        size_t i = current + n;
        return i < tokens.size() ? tokens[i] : tokens.back();
    }
    bool check(TokenKind k) const {
        return !isAtEnd() && peek().kind == k;
    }
    bool match(TokenKind k) {
        if (check(k)) { advance(); return true; }
        return false;
    }

    // 解析「逗号分隔的若干元素」，元素由 parseOne 产生；closer 是收尾 token。
    // 紧跟 closer 时一个元素都不解析，返回 false。
    //
    // 为什么要有这个 helper：列表、map 字面量、调用实参、print 实参这四处是
    // 同一套「吃掉逗号 → 再看是不是收尾」的逻辑，而它极易写错 —— 把收尾检查
    // 放进 do-while 的循环条件会漏掉 `[3,]` 这种「逗号就是最后一个 token」的
    // 写法（那次循环条件为假，再也进不去，尾部那个 `,` 没人处理）。写成
    // 「先吃逗号、再查收尾」才对。集中一处后，新增语法糖不会重蹈覆辙。
    //
    // 尾随逗号必须是合法语法：VM 一直接受 `[1, 2, 3,]` 和 `f(a,)`，native
    // 之前直接报语法错误 —— 同一个源文件两个后端给出不同结果是最糟的一类
    // 分歧，比「都不支持」难查得多。
    template <class P>
    bool commaSeparated(TokenKind closer, P parseOne) {
        if (check(closer)) return false;
        do {
            parseOne();
            if (!match(TokenKind::COMMA)) break;   // 没有逗号 → 列表到此结束
            if (check(closer)) break;              // 尾随逗号 → 等价于没有
        } while (true);
        return true;
    }

    // 试探性解析失败时回退到某个位置（tryShortVarDecl / for-range 扫描用）
    void restoreTo(size_t pos) { if (pos < tokens.size()) current = pos; }
    // 期望某 token，否则报错（不影响后续恢复）
    const Token& consume(TokenKind k, const std::string& msg) {
        if (check(k)) return advance();
        error(peek(), msg);
        throw PanicError(msg, peek().line, peek().column);
    }
    // 辅助函数：推断当前语法上下文（向前扫描最近的 func/class/struct 声明）
    std::string inferContext() const {
        for (int i = static_cast<int>(current) - 1; i >= 0; --i) {
            const Token& t = tokens[i];
            if (t.kind == TokenKind::FUNC || t.kind == TokenKind::CLASS ||
                t.kind == TokenKind::STRUCT) {
                if (i + 1 < static_cast<int>(tokens.size()) &&
                    tokens[i + 1].kind == TokenKind::IDENTIFIER) {
                    std::string kind = (t.kind == TokenKind::FUNC) ? "函数" :
                                       (t.kind == TokenKind::CLASS) ? "类" : "结构体";
                    return "在" + kind + " " + tokens[i + 1].text + " 中";
                }
            }
        }
        return "";
    }

    // 辅助函数：格式化错误消息（包含遇到的 token 和语法上下文）
    std::string formatErrorMessage(const Token& tok, const std::string& msg) const {
        std::string result = "[" + std::to_string(tok.line) + ":" +
                             std::to_string(tok.column) + "] 语法错误: " + msg;
        result += " (遇到 '" + tok.text + "')";
        std::string ctx = inferContext();
        if (!ctx.empty()) {
            result += " " + ctx;
        }
        return result;
    }

    // 报错并标记失败，但不抛异常（panic-mode 外侧捕获）
    void error(const Token& tok, const std::string& msg) {
        hadError = true;
        std::cerr << formatErrorMessage(tok, msg) << "\n";
    }

    // 同步集：语句起始关键字。panic 时跳到这些 token 之后，恢复解析。
    bool isAtStatementStart() const {
        switch (peek().kind) {
            case TokenKind::IF: case TokenKind::WHILE: case TokenKind::FOR:
            case TokenKind::SWITCH: case TokenKind::MATCH:
            case TokenKind::FUNC: case TokenKind::VAR:
            case TokenKind::CONST: case TokenKind::CLASS: case TokenKind::IMPORT:
            case TokenKind::STRUCT:
            case TokenKind::RETURN: case TokenKind::BREAK: case TokenKind::CONTINUE:
            case TokenKind::TRY: case TokenKind::PRINT: case TokenKind::INPUT:
            case TokenKind::READ: case TokenKind::WRITE: case TokenKind::CLEAR:
            case TokenKind::PROMPT: case TokenKind::LOG: case TokenKind::IDENTIFIER:
            case TokenKind::GO: case TokenKind::DEFER:
            case TokenKind::LBRACE:
                return true;
            default:
                return false;
        }
    }
    // ───────────────────────── Follow Set 机制 ─────────────────────────
    // Follow set：在 panic 模式下可以安全恢复解析的 token 集合。
    // 相比简单的「语句起始」，follow set 更细粒度，能更快收敛到有效状态。
    bool isInFollowSet() const {
        switch (peek().kind) {
            // 语句分隔符：分号表示前一个语句结束
            case TokenKind::SEMICOLON:
            // 块边界：花括号表示块结束或开始
            case TokenKind::RBRACE:
            case TokenKind::LBRACE:
            // 括号/方括号边界：用于参数列表、数组、map 等
            case TokenKind::RPAREN:
            case TokenKind::RBRACKET:
            // switch 分支边界
            case TokenKind::CASE:
            case TokenKind::DEFAULT:
            // if-else 链的后续
            case TokenKind::ELSE:
            // try-catch 链的后续
            case TokenKind::CATCH:
            // 导出声明
            case TokenKind::EXPORT:
                return true;
            default:
                return false;
        }
    }

    // ───────────────────────── Panic-Mode 错误恢复 ─────────────────────────
    // 改进的 synchronize：follow set + 错误计数限制，避免无限循环和级联错误。
    //
    // 关键改进：
    // 1. Follow set 包含更细粒度的同步点（分号、括号、case/default、else/catch、
    //    块边界），比原实现只认「语句起始 + RBRACE」收敛更快，跳过更少 token。
    // 2. 错误计数限制：每次 synchronize 被调用本身代表「又发生一次需要恢复的
    //    错误」。连续 panic 恢复超过 MAX_ERRORS 次，说明解析已进入错误风暴
    //    （恢复→再错→再恢复的级联），此时放弃剩余解析、直接跳到 EOF，
    //    避免无限循环和无意义的满屏错误。
    // 3. 智能跳过策略：遇到分号立即停止（前一个语句已结束）；遇到 follow set
    //    或语句起始关键字时停在该 token 上，由后续解析器处理。
    void synchronize() {
        // 错误计数：本次恢复记一次；超限则放弃剩余解析
        if (++errorCount >= MAX_ERRORS) {
            while (!isAtEnd()) advance();
            return;
        }

        // 跳过触发错误的 token
        advance();

        // 主循环：向前扫描直到找到同步点
        while (!isAtEnd()) {
            // 优先级1：遇到分号立即停止（前一个语句已结束，可安全恢复）
            if (previous().kind == TokenKind::SEMICOLON) return;

            // 优先级2：遇到 follow set 中的 token 停止（细粒度同步点）
            // 注意：遇到 RBRACE / LBRACE 时不 advance，把边界交回调用者处理
            if (isInFollowSet()) return;

            // 优先级3：遇到语句起始关键字停止（原有逻辑）
            if (isAtStatementStart()) return;

            // 跳过当前 token，继续向前扫描
            advance();
        }
    }

    // ───────────────────────── 程序 / 语句 ─────────────────────────
    std::unique_ptr<ast::Program> parseProgram(bool& hasErrorOut) {
        auto prog = std::make_unique<ast::Program>();
        while (!isAtEnd()) {
            try {
                if (isAtEnd()) break;
                prog->statements.push_back(declaration());
            } catch (const PanicError&) {
                synchronize();
            }
        }
        hasErrorOut = hadError;
        return prog;
    }

    // 顶层声明或语句
    std::unique_ptr<ast::Stmt> declaration() {
        if (match(TokenKind::FUNC))   return funcDeclaration();
        if (match(TokenKind::CLASS))  return classDeclaration();
        if (match(TokenKind::STRUCT)) return structDeclaration();
        if (match(TokenKind::IMPORT)) return importDeclaration();
        if (match(TokenKind::EXPORT)) return exportDeclaration();
        if (match(TokenKind::VAR))    return varDeclaration(false);
        if (match(TokenKind::CONST))  return varDeclaration(true);
        return statement();
    }

    // `export add;` / `export mod.a;` / `export add, PI;`
    // export 本身不产生运行期语义，只是给模块加载阶段收集导出用；VM 编译器
    // （Compiler.hpp）对 EXPORT 的处理就是「跳到 ; 为止」。parser 必须也认它，
    // 否则 module.eko 里的 export 行会被当成表达式语句报 "期望表达式"。
    std::unique_ptr<ast::Stmt> exportDeclaration() {
        auto tok = previous();
        auto s = std::make_unique<ast::ExportStmt>("");
        s->line = tok.line; s->column = tok.column;
        if (match(TokenKind::SEMICOLON)) return s;      // 裸 `export;` 容忍
        std::string first = consume(TokenKind::IDENTIFIER, "export 后期望名字").text;
        if (match(TokenKind::DOT)) {
            // 限定名：只留最后一段，模块名由 import 语句提供
            std::string member = consume(TokenKind::IDENTIFIER, "'.' 后期望成员名").text;
            s->members.push_back(first);
            first = member;
        }
        s->name = first;
        while (match(TokenKind::COMMA)) {
            s->members.push_back(consume(TokenKind::IDENTIFIER, "',' 后期望名字").text);
        }
        if (check(TokenKind::SEMICOLON)) advance();
        return s;
    }

    std::unique_ptr<ast::Stmt> importDeclaration() {
        auto tok = previous();
        std::string module;
        if (check(TokenKind::STRING)) {
            module = advance().text;
        } else if (check(TokenKind::IDENTIFIER)) {
            module = advance().text;
        } else {
            error(peek(), "import 期望模块名");
            throw PanicError("import", tok.line, tok.column);
        }
        if (check(TokenKind::SEMICOLON)) advance();
        auto s = std::make_unique<ast::ImportStmt>(module);
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    // 形参列表：`(name [Type], ...)`。类型标注不参与运行期语义，只跳过。
    // 判断用 isTypeName（内建 + 本文件声明过的类型），与 struct 字段消歧同源。
    bool isTypeNameTok(const Token& t) const {
        return t.kind == TokenKind::CHAN ||
               (t.kind == TokenKind::IDENTIFIER && isTypeName(t.text));
    }
    void skipTypeAnnotation() {
        size_t e = typeExprEndAt(current);
        if (e != current) current = e;
    }
    std::vector<std::string> parseParamNames() {
        std::vector<std::string> params;
        if (check(TokenKind::RPAREN)) return params;
        do {
            params.push_back(consume(TokenKind::IDENTIFIER, "期望参数名").text);
            skipTypeAnnotation();
        } while (match(TokenKind::COMMA));
        return params;
    }

    std::unique_ptr<ast::Stmt> funcDeclaration() {
        auto tok = previous();
        std::string name = consume(TokenKind::IDENTIFIER, "期望函数名").text;
        consume(TokenKind::LPAREN, "函数名后期望 '('");
        std::vector<std::string> params = parseParamNames();
        consume(TokenKind::RPAREN, "期望 ')' 结束参数列表");
        skipTypeAnnotation();   // 返回类型：`func f() int { ... }`
        auto body = blockStatement();
        auto f = std::make_unique<ast::FuncStmt>(name, params, std::move(body));
        f->line = tok.line; f->column = tok.column;
        return f;
    }

    // `struct Name { a int, b str }`
    //
    // 之前 native parser **完全不认识 struct 关键字**，于是
    //     struct P { x int }
    // 掉到 expressionStatement -> ... -> primary() 的兜底，报
    //     语法错误: 期望表达式 (遇到 'struct')
    // 更糟的是 isAtStatementStart() 里原本也没有 STRUCT，panic 之后
    // synchronize() **找不到任何同步点**，把整个文件剩下的内容一起吃掉，
    // 一次笔误变成满屏错误。
    //
    // 字段体同时认两种顺序（仓库里两种都真实存在）：
    //     struct P { x int }         名在前 —— test_struct_decl.eko
    //     struct P { int x, int y }  类型在前 —— interpreter/test/struct_test
    // 消歧规则和 Compiler::scanStructFields 一致：第一个 token 是类型
    // 关键字就取第二个当字段名，否则取第一个。两处必须同规则，否则
    // `p.x` 在一个后端存在、在另一个不存在。
    std::unique_ptr<ast::Stmt> structDeclaration() {
        auto tok = previous();
        std::string name = consume(TokenKind::IDENTIFIER, "期望 struct 名").text;
        consume(TokenKind::LBRACE, "struct 体期望 '{'");
        std::vector<ast::StructStmt::Field> fields;
        while (!check(TokenKind::RBRACE) && !isAtEnd()) {
            if (!match(TokenKind::IDENTIFIER)) { advance(); continue; }
            std::string first = previous().text;
            if (check(TokenKind::IDENTIFIER)) {
                std::string second = advance().text;   // `int x` 或 `x int`
                fields.push_back(isTypeName(first)
                                     ? ast::StructStmt::Field{second, first}
                                     : ast::StructStmt::Field{first, second});
            } else {
                fields.push_back({first, ""});         // 只有名字没写类型
            }
            if (check(TokenKind::COMMA) || check(TokenKind::SEMICOLON)) advance();
        }
        consume(TokenKind::RBRACE, "期望 '}' 结束 struct 体");
        auto s = std::make_unique<ast::StructStmt>(name, std::move(fields));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    // 字段的类型位置上的名字：内建类型关键字 **或** 本文件声明过的类型。
    // 非 static —— 要查 declaredTypeNames_。
    bool isTypeName(const std::string& s) const {
        return isTypeWord(s) || declaredTypeNames_.count(s) > 0;
    }

    // 内建类型名的**单一源**是 Builtins.hpp 的 ekoIsTypeName —— parser 与
    // compiler 两侧都从这里取，不再各写一份硬编码白名单。原先两处各写一份，
    // 已经漂移：parser 侧有 str/num/number/map/list/slice/chan，compiler 侧
    // 没有 int8/uint*/rune/float32/error，同一份源码在 VM 与 native 两侧会
    // 解析出**不同的字段表**，症状是「某个字段在一边存在、另一边不存在」
    // —— 极难定位。
    //
    // 本函数在 ekoIsTypeName 之上补一层**泛型类型表达式**的识别，让
    // `[]T` / `map[K]V` / `func(...) T` 这类复合类型也能在类型位置被认出。
    static bool isTypeWord(const std::string& s) {
        // 1. 基础内建类型名 + struct 字段消歧别名（单一源，与 VM 侧共用）
        if (ekoIsStructFieldTypeName(s)) return true;
        // 2. 泛型类型表达式：
        //    []T —— slice / array
        if (s.size() > 2 && s[0] == '[' && s[1] == ']') {
            return isTypeWord(s.substr(2));
        }
        //    map[K]V
        if (s.rfind("map[", 0) == 0) {
            auto close = s.find(']', 4);
            if (close != std::string::npos && close > 4) {
                return isTypeWord(s.substr(4, close - 4)) &&
                       isTypeWord(s.substr(close + 1));
            }
        }
        //    func(...) T —— 返回类型在末尾
        if (s.rfind("func(", 0) == 0) {
            auto close = s.rfind(')');
            if (close != std::string::npos && close > 5) {
                return isTypeWord(s.substr(close + 1));
            }
        }
        return false;
    }

    std::unique_ptr<ast::Stmt> classDeclaration() {
        auto tok = previous();
        std::string name = consume(TokenKind::IDENTIFIER, "期望类名").text;
        consume(TokenKind::LBRACE, "类体期望 '{'");
        auto body = std::make_unique<ast::BlockStmt>();
        while (!check(TokenKind::RBRACE) && !isAtEnd()) {
            try {
                // 类体：方法（func）或直接语句（按成员处理）
                if (match(TokenKind::FUNC)) {
                    body->statements.push_back(funcInClass());
                } else {
                    body->statements.push_back(declaration());
                }
            } catch (const PanicError&) {
                synchronize();
            }
        }
        consume(TokenKind::RBRACE, "期望 '}' 结束类体");
        auto c = std::make_unique<ast::ClassStmt>(name, std::move(body));
        c->line = tok.line; c->column = tok.column;
        return c;
    }

    // 类内方法：省略 static 等修饰，直接 func 声明
    std::unique_ptr<ast::Stmt> funcInClass() {
        auto tok = previous();
        std::string name = consume(TokenKind::IDENTIFIER, "期望方法名").text;
        consume(TokenKind::LPAREN, "方法名后期望 '('");
        std::vector<std::string> params = parseParamNames();
        consume(TokenKind::RPAREN, "期望 ')' 结束参数列表");
        skipTypeAnnotation();   // 返回类型
        auto body = blockStatement();
        auto f = std::make_unique<ast::FuncStmt>(name, params, std::move(body));
        f->line = tok.line; f->column = tok.column;
        return f;
    }

    // 丢弃变量的名字。`var n := expr` 要「求值 expr 但丢掉结果」，而 AST 里
    // ExprStmt 只接受赋值、裸调用会报错，所以唯一能表达的形状是绑定到一个
    // 没人读的名字上。按行列号命名而不是全局计数器：同一个位置在 AST 里只会
    // 出现一次（parser 每轮都新建），所以行列号天然唯一，重复 parse 也不会撞。
    static std::string discardName(const Token& tok) {
        return "__var_discard_" + std::to_string(tok.line) + "_" +
               std::to_string(tok.column);
    }

    std::unique_ptr<ast::Stmt> varDeclaration(bool isConst) {
        auto tok = previous();
        std::string name = consume(TokenKind::IDENTIFIER, "期望变量名").text;
        // `var ch chan int` / `var x bool = true` 的可选类型标注。
        //
        // atTypeAnnotation() 要求「标注后面必须是 = 或语句结束」，
        // 所以 `var a = 1`、`var a, b := f()`、`var a` 三条既有路径
        // 一个 token 都不会被多吃掉。
        std::unique_ptr<ast::Expr> typeAnn;
        if (atTypeAnnotation()) typeAnn = typeExpr();
        std::unique_ptr<ast::Expr> init;
        // `var a, b := expr` —— VM 上这**不是**解构，而是被拆成两段独立语句：
        //   1. `var a`     Compiler::parseVar（Compiler.hpp:1509）只认
        //                  `var name = expr`，看到逗号就直接 return。所以 a
        //                  从未被声明也从未被赋值 —— 读它得到 nil。
        //   2. `b := expr` 一条完全普通的短变量声明，自己重新解析。
        // VM 实测确认了这个拆法：
        //     func two()   { return 1, 2 }
        //     func three() { return 7, 8, 9 }
        //     var a, b := two()          → nil [1, 2]    剩下 1 个名字 → 拿整个值
        //     var c, d, e := two()       → nil 1 2        剩下 2 个 → 按下标解构
        //     var f, g, h, i := three()  → nil 7 8 9
        //     var w := two()             → nil           剩下 0 个 → 什么都不赋
        // 一句话：**第一个名字永远是 nil，其余名字按普通 `:=` 处理**
        // （1 个就整体绑定，≥2 个才解构）。
        // 第一个名字被丢掉这件事是 VM 的疏漏（`var` 的多变量形式压根没实现），
        // 但它是**可观察行为**，差分测试就是按这个比的，所以只能照抄。
        //
        // 照抄的方式：丢掉的第一个名字发成「无初始化器的 VarStmt」—— 它的 codegen
        // 正是 `EkoValue a = EkoValue::nil_();`，与 VM 读未声明量得 nil 一致；
        // 剩下的名字发成正常的 ShortVarDeclStmt，多变量解构已经支持。
        // 入口条件是「`:=` 或 `,`」而不是只判 `,`：`var n := expr` 是单名字的
        // 短声明，根本没有逗号。
        if (check(TokenKind::COLON_ASSIGN) || check(TokenKind::COMMA)) {
            const size_t save = current;
            std::vector<std::string> names;
            names.push_back(name);
            bool namesOk = true;
            while (match(TokenKind::COMMA)) {
                if (!check(TokenKind::IDENTIFIER)) { namesOk = false; break; }
                names.push_back(advance().text);
            }
            if (namesOk && match(TokenKind::COLON_ASSIGN)) {
                std::vector<std::unique_ptr<ast::Expr>> values;
                values.push_back(expression());
                while (match(TokenKind::COMMA)) values.push_back(expression());
                if (check(TokenKind::SEMICOLON)) advance();

                // 单名字的 `var n := expr`：所有名字都拿不到值 —— VM 实测
                //     var w := side()    → 打印 SIDE，然后 w 是 nil
                // 也就是说**表达式照常求值（副作用保留），但结果被丢弃**。
                // 这个形式 VM 其实压根不支持（Compiler::parseVar 只认
                // `var name = expr`），它能跑通纯属错误恢复的巧合：RHS 是调用
                // 时凑巧执行了，RHS 是字面量时直接报
                // 「unexpected token '0' at statement level」。
                // 所以这里不是「照抄 VM 语义」，而是 native 单方面按
                // 「求值后丢弃 + 变量为 nil」实现。native 本来就比 VM 宽松
                // （多处如此），宽松方向不会制造差分测试要抓的分歧。
                //
                // 抛掉的值必须真的求值，否则 `var w := side()` 会把 side() 的
                // 副作用一起弄丢 —— 那才是真的和 VM 分歧。发成「绑定到一个按位置
                // 命名的丢弃变量」是当前 AST 里唯一能表达「求值并丢弃」的形状
                // （ExprStmt 只接受赋值，裸调用会报错）。
                if (names.size() == 1) {
                    auto blk  = std::make_unique<ast::BlockStmt>();
                    auto toss = std::make_unique<ast::ShortVarDeclStmt>(
                        std::vector<std::string>{discardName(tok)},
                        std::move(values));
                    toss->line = tok.line; toss->column = tok.column;
                    blk->statements.push_back(std::move(toss));
                    auto nilv = std::make_unique<ast::LiteralExpr>(
                        ast::LiteralExpr::Type::NONE, std::string());
                    auto keep = std::make_unique<ast::VarStmt>(names[0], isConst,
                                                               std::move(nilv));
                    keep->line = tok.line; keep->column = tok.column;
                    blk->statements.push_back(std::move(keep));
                    return blk;
                }

                // 被丢掉的第一个名字必须**带一个显式的 nil 定义**，不能只发一个
                // 无初始化器的 VarStmt：NativeBackend 的 collectDefs 会把无初始化
                // 的 VarStmt 收进数值候选，于是 `var a, b := two()` 里的 a 被推成
                // int，使用点发成 `EkoValue::integer(a)`，而声明发成 `EkoValue a`
                // —— g++ 报 cannot convert 'EkoValue' to 'long long int'。
                // 给了 nil 定义之后推断能证明它永远不是数值，两边就一致了。
                auto nilv = std::make_unique<ast::LiteralExpr>(
                    ast::LiteralExpr::Type::NONE, std::string());
                auto blk  = std::make_unique<ast::BlockStmt>();
                auto drop = std::make_unique<ast::VarStmt>(names[0], isConst,
                                                          std::move(nilv));
                drop->line = tok.line; drop->column = tok.column;
                blk->statements.push_back(std::move(drop));
                auto sv = std::make_unique<ast::ShortVarDeclStmt>(
                    std::vector<std::string>(names.begin() + 1, names.end()),
                    std::move(values));
                sv->line = tok.line; sv->column = tok.column;
                blk->statements.push_back(std::move(sv));
                return blk;
            }
            // 不是 `:=` 形式：这不是多变量 var，退回单变量路径，
            // 让后面的错误路径按老样子报错（VM 同样在语句级拒绝逗号）。
            restoreTo(save);
        }

        if (match(TokenKind::ASSIGN)) {
            init = expression();
        }
        if (check(TokenKind::SEMICOLON)) advance();
        auto v = std::make_unique<ast::VarStmt>(name, isConst, std::move(init),
                                                std::move(typeAnn));
        v->line = tok.line; v->column = tok.column;
        return v;
    }

    // `a := 1` / `a, b := f()`。左侧先按「标识符 (, 标识符)*」扫出来，
    // 见到 ':=' 才确认这是短声明 —— 扫失败就把位置复位，交给普通表达式解析。
    // 之所以不把 := 接进 expression()，是因为它只允许出现在语句位置，
    // 混进表达式优先级链会让 `if x := 1; ...` 之类的边界变得含糊。
    std::unique_ptr<ast::Stmt> tryShortVarDecl() {
        size_t start = current;
        if (!check(TokenKind::IDENTIFIER)) return nullptr;
        std::vector<std::string> names;
        names.push_back(advance().text);
        while (match(TokenKind::COMMA)) {
            if (!check(TokenKind::IDENTIFIER)) { restoreTo(start); return nullptr; }
            names.push_back(advance().text);
        }
        if (!match(TokenKind::COLON_ASSIGN)) { restoreTo(start); return nullptr; }
        auto tok = previous();
        std::vector<std::unique_ptr<ast::Expr>> values;
        values.push_back(expression());
        while (match(TokenKind::COMMA)) values.push_back(expression());
        // 不在这里吃掉尾随 ';'：for 初始化需要调用方自己消费，语句位置则不需要。
        auto s = std::make_unique<ast::ShortVarDeclStmt>(std::move(names), std::move(values));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    // 语句（非声明）
    std::unique_ptr<ast::Stmt> statement() {
        if (match(TokenKind::IF))       return ifStatement();
        if (match(TokenKind::WHILE))    return whileStatement();
        if (match(TokenKind::FOR))      return forStatement();
        if (match(TokenKind::SWITCH))   return switchStatement();
        if (match(TokenKind::MATCH))    return matchStatement();
        if (match(TokenKind::RETURN))   return returnStatement();
        if (match(TokenKind::BREAK))    return breakStatement();
        if (match(TokenKind::CONTINUE)) return continueStatement();
        if (match(TokenKind::TRY))      return tryStatement();
        if (match(TokenKind::SELECT))   return selectStatement();
        if (match(TokenKind::GO))       return goStatement();
        if (match(TokenKind::DEFER))    return deferStatement();
        if (match(TokenKind::LBRACE))   return blockStatement();
        if (match(TokenKind::PRINT) || match(TokenKind::INPUT) ||
            match(TokenKind::READ) || match(TokenKind::WRITE) ||
            match(TokenKind::CLEAR) || match(TokenKind::PROMPT) || match(TokenKind::LOG)) {
            return consoleStatement();
        }
        if (auto svd = tryShortVarDecl()) {   // 必须在 expressionStatement 之前
            if (check(TokenKind::SEMICOLON)) advance();
            return svd;
        }
        return expressionStatement();
    }

    std::unique_ptr<ast::Stmt> goStatement() {
        auto tok = previous();
        auto call = expression();
        if (check(TokenKind::SEMICOLON)) advance();
        auto s = std::make_unique<ast::GoStmt>(std::move(call));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    std::unique_ptr<ast::Stmt> deferStatement() {
        auto tok = previous();
        auto call = expression();
        if (check(TokenKind::SEMICOLON)) advance();
        auto s = std::make_unique<ast::DeferStmt>(std::move(call));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    // select 分支体：`{ ... }` 或语句列表（到下一个 case / default / `}`）。
    std::unique_ptr<ast::BlockStmt> selectBody() {
        if (check(TokenKind::LBRACE)) return blockStatement();
        auto blk = std::make_unique<ast::BlockStmt>();
        blk->line = peek().line; blk->column = peek().column;
        while (!check(TokenKind::CASE) && !check(TokenKind::DEFAULT) &&
               !check(TokenKind::RBRACE) && !isAtEnd()) {
            blk->statements.push_back(declaration());
        }
        return blk;
    }

    // `select { case v := <-ch: { ... } case ch <- v: { ... } default: { ... } }`
    //
    // 接收与发送都支持。无 default 时阻塞等待（VM 用 scheduler park，
    // native 用全局条件变量），不是忙等。
    std::unique_ptr<ast::Stmt> selectStatement() {
        auto tok = previous();
        consume(TokenKind::LBRACE, "select 体期望 '{'");
        auto s = std::make_unique<ast::SelectStmt>();
        s->line = tok.line; s->column = tok.column;
        while (!check(TokenKind::RBRACE) && !isAtEnd()) {
            ast::SelectCase c;
            if (match(TokenKind::DEFAULT)) {
                consume(TokenKind::COLON, "default 后期望 ':'");
                c.body = selectBody();
                s->cases.push_back(std::move(c));
                continue;
            }
            consume(TokenKind::CASE, "select 里期望 case 或 default");
            if (check(TokenKind::IDENTIFIER)) {
                size_t save = current;
                std::string name = advance().text;
                // `case v, ok := <-ch:`
                if (match(TokenKind::COMMA)) {
                    if (!check(TokenKind::IDENTIFIER))
                        throw PanicError("case 的第二个绑定名缺失",
                                         peek().line, peek().column);
                    c.okVar = advance().text;
                    consume(TokenKind::COLON_ASSIGN, "case 绑定名后期望 ':='");
                    consume(TokenKind::CHAN_RECEIVE, "case 绑定名后期望 '<-'");
                    c.var = name;
                    c.channel = expression();
                } else if (match(TokenKind::COLON_ASSIGN)) {
                    consume(TokenKind::CHAN_RECEIVE, "case 绑定名后期望 '<-'");
                    c.var = name;
                    c.channel = expression();
                } else {
                    restoreTo(save);
                    c.channel = expression();
                    // `case ch <- v:`：箭头后面是发送值
                    if (match(TokenKind::CHAN_RECEIVE))
                        c.sendValue = expression();
                }
            } else if (match(TokenKind::CHAN_RECEIVE)) {
                c.channel = expression();
            } else {
                throw PanicError(
                    "select 的 case 只能是 `<-ch` / `v := <-ch` / `ch <- v`",
                    peek().line, peek().column);
            }
            consume(TokenKind::COLON, "case 后期望 ':'");
            c.body = selectBody();
            s->cases.push_back(std::move(c));
        }
        consume(TokenKind::RBRACE, "select 体期望 '}'");
        return s;
    }

    std::unique_ptr<ast::BlockStmt> blockStatement() {
        // 当前 token 应为 '{'（调用方已 match 或此处消费）
        if (previous().kind != TokenKind::LBRACE) {
            consume(TokenKind::LBRACE, "期望 '{' 开始语句块");
        }
        auto block = std::make_unique<ast::BlockStmt>();
        block->line = previous().line; block->column = previous().column;
        while (!check(TokenKind::RBRACE) && !isAtEnd()) {
            try {
                block->statements.push_back(declaration());
            } catch (const PanicError&) {
                synchronize();
            }
        }
        consume(TokenKind::RBRACE, "期望 '}' 结束语句块");
        return block;
    }

    // `if init; cond` 的 init 子句：VAR/CONST 声明、`:=` 短声明，
    // 或任意简单语句（`if data, err := f(); err != nil` 走短声明分支）。
    std::unique_ptr<ast::Stmt> ifInitClause() {
        if (match(TokenKind::VAR))   return varDeclaration(false);
        if (match(TokenKind::CONST)) return varDeclaration(true);
        if (auto svd = tryShortVarDecl()) return svd;
        return expressionStatement();
    }

    std::unique_ptr<ast::Stmt> ifStatement() {
        auto tok = previous();
        // 括号是可选的：`if (c) { }` 与 `if c { }` 都合法。
        // 与 forStatement() 同一套理由 —— VM 的编译器本来就接受无括号写法
        // （测试里 test_net / test_net_concurrent 大量使用），native parser
        // 强制要求 '(' 会让同一份源码在两条后端上结果不同。
        bool paren = match(TokenKind::LPAREN);
        // 先按「无 init」解析条件；若紧接着是 ';'，说明第一个分号前是 init。
        // 用位置回退实现，避免在条件解析里引入额外状态。
        size_t afterLParen = current;
        std::unique_ptr<ast::Stmt> init;
        std::unique_ptr<ast::Expr> cond;
        {
            std::unique_ptr<ast::Expr> first = expression();
            if (check(TokenKind::SEMICOLON)) {
                advance();                       // 吃掉 ';'
                init = ifInitClause();
                consume(TokenKind::SEMICOLON, "if 初始化后期望 ';'");
                cond = expression();
            } else {
                cond = std::move(first);
            }
        }
        (void)afterLParen;
        if (paren) consume(TokenKind::RPAREN, "期望 ')' 结束条件");
        auto thenB = statement();
        std::unique_ptr<ast::Stmt> elseB;
        if (match(TokenKind::ELSE)) {
            elseB = statement();
        }
        auto s = init ? std::make_unique<ast::IfStmt>(std::move(init), std::move(cond),
                                                      std::move(thenB), std::move(elseB))
                      : std::make_unique<ast::IfStmt>(std::move(cond), std::move(thenB),
                                                      std::move(elseB));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    std::unique_ptr<ast::Stmt> whileStatement() {
        auto tok = previous();
        // 括号可选，同 ifStatement()。
        bool paren = match(TokenKind::LPAREN);
        auto cond = expression();
        if (paren) consume(TokenKind::RPAREN, "while 后期望 ')'");
        auto body = statement();
        auto s = std::make_unique<ast::WhileStmt>(std::move(cond), std::move(body));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    // 2.4 语法糖：for -> while（解析阶段保留 ForStmt，执行/编译按 while 展开）
    std::unique_ptr<ast::Stmt> forStatement() {
        auto tok = previous();

        // 先试 `for k, v := range coll`（无括号）。识别不了就原样回退到
        // 经典三段式 for，位置由 restoreTo 保证。
        size_t start = current;
        {
            std::string k1, k2;
            bool sawAny = false;
            if (check(TokenKind::IDENTIFIER)) { k1 = advance().text; sawAny = true; }
            if (sawAny && check(TokenKind::COMMA)) {
                advance();
                if (check(TokenKind::IDENTIFIER)) k2 = advance().text;
                else { restoreTo(start); }
            }
            if (check(TokenKind::COLON_ASSIGN)) {
                advance();
                if (check(TokenKind::RANGE)) {
                    advance();
                    auto coll = expression();
                    auto body = statement();
                    // 语义与 Go 相反：只写一个变量时它是**值**，写两个时
                    // 第一个才是下标。映射到 keyVar/valueVar 上：
                    //   for v := range c   → keyVar="",   valueVar=v
                    //   for k, v := range c→ keyVar=k,   valueVar=v
                    std::string keyVar, valVar;
                    if (k2.empty()) { keyVar = ""; valVar = k1; }
                    else            { keyVar = k1; valVar = k2; }
                    auto s = std::make_unique<ast::RangeStmt>(keyVar, valVar,
                                                              std::move(coll), std::move(body));
                    s->line = tok.line; s->column = tok.column;
                    return s;
                }
            }
            restoreTo(start);
        }

        // 括号是可选的：`for (i := 0; ...)` 与 `for i := 0; ...` 都合法。
        // 强制要求 '(' 会让无括号写法（Go 风格，也是本语言测试里大量使用的
        // 形式）直接报 "for 后期望 '('"。
        bool paren = match(TokenKind::LPAREN);

        // 单条件形式：`for cond { }` / `for (cond) { }`（与 while 等价）。
        // 判据：到循环体 '{' 之前没有 ';'。range 形式已在上面 return。
        bool singleCond = true;
        {
            int depth = 0;
            for (size_t q = current; q < tokens.size(); ++q) {
                TokenKind k = tokens[q].kind;
                if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET) ++depth;
                else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET) {
                    if (depth > 0) --depth;
                } else if (k == TokenKind::LBRACE && depth == 0) {
                    break;
                } else if (k == TokenKind::SEMICOLON && depth == 0) {
                    singleCond = false;
                    break;
                }
            }
        }
        if (singleCond) {
            std::unique_ptr<ast::Expr> cond;
            if (!check(TokenKind::LBRACE)) cond = expression();   // `for { }` → 恒真
            if (paren) consume(TokenKind::RPAREN, "for 后期望 ')'");
            auto body = statement();
            auto s = std::make_unique<ast::ForStmt>(
                nullptr, std::move(cond), nullptr, std::move(body));
            s->line = tok.line; s->column = tok.column;
            return s;
        }

        std::unique_ptr<ast::Stmt> init;
        if (!check(TokenKind::SEMICOLON) && !check(TokenKind::LBRACE)) {
            if (match(TokenKind::VAR)) {
                init = varDeclaration(false); // varDeclaration 自己吃掉尾随的 ';'
            } else if (match(TokenKind::CONST)) {
                init = varDeclaration(true);
            } else if (auto svd = tryShortVarDecl()) {
                init = std::move(svd);         // `for i := 0; ...`
                consume(TokenKind::SEMICOLON, "for 初始化后期望 ';'");
            } else {
                init = std::make_unique<ast::ExprStmt>(expression());
                consume(TokenKind::SEMICOLON, "for 初始化后期望 ';'");
            }
        } else {
            consume(TokenKind::SEMICOLON, "for 初始化后期望 ';'");
        }

        std::unique_ptr<ast::Expr> cond;
        if (!check(TokenKind::SEMICOLON)) {
            cond = expression();
        }
        consume(TokenKind::SEMICOLON, "for 条件后期望 ';'");

        std::unique_ptr<ast::Expr> inc;
        if (!check(TokenKind::RPAREN) && !check(TokenKind::LBRACE)) {
            inc = expression();
        }
        if (paren) consume(TokenKind::RPAREN, "for 后期望 ')'");

        auto body = statement();
        auto s = std::make_unique<ast::ForStmt>(std::move(init), std::move(cond),
                                                 std::move(inc), std::move(body));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    std::unique_ptr<ast::Stmt> switchStatement() {
        auto tok = previous();
        // 括号是可选的：`switch (x) { }` 与 `switch x { }` 都合法。
        // 与 ifStatement() / whileStatement() 同一套逻辑 —— 有就吃掉，
        // 没有就直接解析条件表达式（Go 风格）。
        bool paren = match(TokenKind::LPAREN);
        auto disc = expression();
        if (paren) consume(TokenKind::RPAREN, "期望 ')' 结束 switch 表达式");
        consume(TokenKind::LBRACE, "switch 体期望 '{'");

        auto s = std::make_unique<ast::SwitchStmt>(std::move(disc));
        s->line = tok.line; s->column = tok.column;
        while (!check(TokenKind::RBRACE) && !isAtEnd()) {
            ast::SwitchStmt::CaseClause clause;
            if (match(TokenKind::CASE)) {
                clause.value = expression();
                consume(TokenKind::COLON, "case 后期望 ':'");
            } else if (match(TokenKind::DEFAULT)) {
                clause.value = nullptr;
                consume(TokenKind::COLON, "default 后期望 ':'");
            } else {
                error(peek(), "switch 体内期望 case 或 default");
                throw PanicError("switch-case", tok.line, tok.column);
            }
            // case 体：收集语句直到下一个 case/default 或 '}'
            auto body = std::make_unique<ast::BlockStmt>();
            while (!check(TokenKind::CASE) && !check(TokenKind::DEFAULT) &&
                   !check(TokenKind::RBRACE) && !isAtEnd()) {
                try {
                    body->statements.push_back(declaration());
                } catch (const PanicError&) {
                    synchronize();
                }
            }
            clause.body = std::move(body);
            s->cases.push_back(std::move(clause));
        }
        consume(TokenKind::RBRACE, "期望 '}' 结束 switch 体");
        return s;
    }

    // ══════════════════════════════════════════════════════════════════
    // L7 模式匹配（限定子集）—— **native 端：脱糖成 SwitchStmt**
    // ══════════════════════════════════════════════════════════════════
    //
    //     match <表达式> {
    //         <字面量> => <语句> | { ... }
    //         _        => <语句> | { ... }
    //     }
    //
    // 与 VM 端（Compiler.hpp::parseMatch）**同一套语法、同一套限制**：
    // 模式只支持字面量（int/float/string/bool/nil/负数）与通配符 `_`；
    // 不支持绑定变量、解构、范围、守卫、穷尽性检查；
    // match 是语句不是表达式。
    //
    // 为什么脱糖成 SwitchStmt 而不是新增 ast::MatchStmt：
    //   · SwitchStmt 的 CaseClause 恰好就是「一个值表达式 + 一个语句块」，
    //     与 match 分支**逐字段对得上**（`_` 映射到 value==nullptr，即 default）。
    //   · NativeBackend.hpp 里对 SwitchStmt 有 **10 处**独立的处理
    //     （break/continue 归属、作用域、变量定义收集、C++ 代码生成 …）。
    //     新增一个 AST 节点意味着这 10 处全都要各写一遍；漏掉任何一处都会
    //     生成「能编译但语义错」的 C++。脱糖则一处都不用改。
    //   · 与 VM 端一样**不新增 opcode / 不改后端**。
    //
    // 「无匹配且没有 '_'」的行为也刻意与 VM 端对齐：补一条 default 分支，
    // 体是 `panic("match 没有匹配到任何分支，且没有 '_' 通配分支兜底")`。
    // 不对齐的后果是 VM 报错而 native 静默跳过 —— 「两个后端对同一段源码
    // 行为不一致」是本仓最贵的一类缺陷，安静地不一致比大声地不支持更糟。
    void skipMatchSemisNative() {
        while (check(TokenKind::SEMICOLON)) advance();
    }

    // 「当前位置开始是一个新分支的模式」：一个模式 token（或 '-' + 数字）之后
    // （允许中间夹 ASI 分号）就是 '=>'。
    //
    // 存在的理由：分支体写成裸语句时靠「遇到 ',' 或 '}' 为止」收尾，
    // **漏写逗号**的写法就永远遇不到逗号，下一个分支的模式会被当成分支体里的
    // 语句去解析，报出指不到根因的错误。与 SemanticAnalyzer::analyzeMatch
    // 里的 isArmStart 是同一条判据，两端必须一样。
    bool isMatchArmStart() {
        TokenKind k = peek().kind;
        size_t j;
        if (k == TokenKind::IDENTIFIER) {
            if (peek().text != "_") return false;
            j = 1;
        } else if (k == TokenKind::INT || k == TokenKind::FLOAT ||
                   k == TokenKind::STRING || k == TokenKind::TRUE ||
                   k == TokenKind::FALSE || k == TokenKind::NIL) {
            j = 1;
        } else if (k == TokenKind::MINUS) {
            TokenKind nk = peekAt(1).kind;
            if (nk != TokenKind::INT && nk != TokenKind::FLOAT) return false;
            j = 2;
        } else {
            return false;
        }
        while (peekAt(j).kind == TokenKind::SEMICOLON) j++;
        return peekAt(j).kind == TokenKind::FAT_ARROW;
    }

    std::unique_ptr<ast::Stmt> matchStatement() {
        auto tok = previous();
        // 括号可选，与 switchStatement() 同一套理由。
        bool paren = match(TokenKind::LPAREN);
        auto disc = expression();
        if (paren) consume(TokenKind::RPAREN, "期望 ')' 结束 match 的被匹配表达式");
        skipMatchSemisNative();
        consume(TokenKind::LBRACE, "match 体期望 '{'");

        auto s = std::make_unique<ast::SwitchStmt>(std::move(disc));
        s->line = tok.line; s->column = tok.column;
        bool hasWildcard = false;

        while (!check(TokenKind::RBRACE) && !isAtEnd()) {
            skipMatchSemisNative();
            if (match(TokenKind::COMMA)) continue;
            if (check(TokenKind::RBRACE) || isAtEnd()) break;

            ast::SwitchStmt::CaseClause clause;
            if (check(TokenKind::IDENTIFIER) && peek().text == "_") {
                advance();
                clause.value = nullptr;   // 与 default 同一形状
                hasWildcard = true;
            } else {
                // 模式必须是字面量。先用 token 种类判掉其余一切形状，
                // 再借 expression() 去解析 —— 字面量的构造规则（转义、
                // 预计算值、true/false/nil 的表示）全都在那一条路上，
                // 这里**不重复实现**一遍。
                TokenKind k = peek().kind;
                bool ok = k == TokenKind::INT || k == TokenKind::FLOAT ||
                          k == TokenKind::STRING || k == TokenKind::TRUE ||
                          k == TokenKind::FALSE || k == TokenKind::NIL;
                if (k == TokenKind::MINUS) {
                    // 负数：'-' 必须紧跟一个数字 token，否则 '-' 是别的运算符。
                    const Token& n = peekAt(1);
                    ok = n.kind == TokenKind::INT || n.kind == TokenKind::FLOAT;
                }
                if (!ok) {
                    error(peek(), "match 的模式只支持**字面量**和通配符 '_'："
                                  "绑定变量、解构、范围、守卫都还没实现");
                    throw PanicError("match-pattern", tok.line, tok.column);
                }
                clause.value = expression();
            }

            skipMatchSemisNative();
            consume(TokenKind::FAT_ARROW, "match 模式后期望 '=>'");
            skipMatchSemisNative();

            // 分支体：花括号块整块吃掉；否则收集语句直到 ',' 或 '}'。
            std::unique_ptr<ast::BlockStmt> body;
            if (check(TokenKind::LBRACE)) {
                body = blockStatement();
            } else {
                body = std::make_unique<ast::BlockStmt>();
                body->line = previous().line; body->column = previous().column;
                while (!check(TokenKind::COMMA) && !check(TokenKind::RBRACE) &&
                       !isAtEnd()) {
                    skipMatchSemisNative();
                    if (check(TokenKind::COMMA) || check(TokenKind::RBRACE) ||
                        isAtEnd()) break;
                    // 下一个分支的开头（可能是漏了 ',' 的写法）。
                    // 不看这一眼，`_` 会被当成分支体里的表达式去 declaration()，
                    // 报出「'=' 之类指不到根因」的错误。见 Compiler 侧同款注释。
                    if (isMatchArmStart()) break;
                    try {
                        body->statements.push_back(declaration());
                    } catch (const PanicError&) {
                        synchronize();
                    }
                }
            }
            // '_' 必须是最后一个分支：它匹配一切，写在它后面的分支是死代码。
            // 与 VM 端 parseMatch 的同名检查逐条对齐。
            //
            // 判据必须在 `std::move(clause)` **之前**取：`clause.value` 是
            // unique_ptr，move 之后它必然是 nullptr，于是「是不是通配分支」
            // 这个判断恒为真，每一个分支都会被误判成 '_'（实测：合法的
            // `1 => print("a")` 后接 `_ => print("b")` 被 native 拒绝，
            // 而 VM 接受 —— 正是本仓最贵的那类「两端不一致」）。
            bool armIsWildcard = (clause.value == nullptr);
            clause.body = std::move(body);
            s->cases.push_back(std::move(clause));

            skipMatchSemisNative();
            if (armIsWildcard && !check(TokenKind::RBRACE) && !isAtEnd()) {
                error(peek(), "match 的 '_' 通配分支必须是最后一个："
                              "它匹配一切，写在他后面的分支永远不会执行");
                throw PanicError("match-wildcard", tok.line, tok.column);
            }
        }
        consume(TokenKind::RBRACE, "期望 '}' 结束 match 体");

        if (!hasWildcard) {
            // 补 default：panic(...)，与 VM 端字节码里的 OP_PANIC 同义。
            ast::SwitchStmt::CaseClause clause;
            clause.value = nullptr;
            clause.body = std::make_unique<ast::BlockStmt>();
            clause.body->line = tok.line; clause.body->column = tok.column;
            auto call = std::make_unique<ast::CallExpr>(
                std::make_unique<ast::VariableExpr>("panic"));
            call->arguments.push_back(std::make_unique<ast::LiteralExpr>(
                ast::LiteralExpr::Type::STRING,
                "match 没有匹配到任何分支，且没有 '_' 通配分支兜底"));
            call->line = tok.line; call->column = tok.column;
            auto st = std::make_unique<ast::ExprStmt>(std::move(call));
            st->line = tok.line; st->column = tok.column;
            clause.body->statements.push_back(std::move(st));
            s->cases.push_back(std::move(clause));
        }
        return s;
    }

    std::unique_ptr<ast::Stmt> returnStatement() {
        auto tok = previous();
        std::unique_ptr<ast::Expr> val;
        // RBRACE 必须一并排除：`return` 后面紧跟 `}`（裸 return）时，
        // 只看 SEMICOLON / isAtEnd() 会误判成「后面有表达式」，
        // 于是 expression() 去解析 '}' 报「期望表达式」。
        // 这是 native 侧独有的暴露：裸 return 是 Go 式常用写法，
        // `if cond { return }` 这种早退在 native 下直接解析不过。
        if (!check(TokenKind::SEMICOLON) && !check(TokenKind::RBRACE) && !isAtEnd()) {
            val = expression();
            // 多返回值 `return a, b, c`：**打包成数组**，不是发成元组。
            //
            // 这不是权宜之计，是 VM 的模型本身：Compiler::parseReturn 走
            // OP_MULTI_RETURN，把 N 个值 PUSH 进栈再打包成一个数组返回。
            // 钉住这个形状的证据是 VM 的可观察行为 ——
            //     func two() { return 1, 2 }
            //     print(two())     → [1, 2]    整体返回就是数组
            //     a, b := two()    → 1 2       按下标解构
            //     n, o := one()    → nil nil   单返回值按 0/1 取都是 nil
            // 既然「多返回值」就是「一个数组」，AST 里既没必要也没位置放第二个
            // 表达式；存成 ListExpr 后 `return a, b` 与 `return [a, b]` 走同一条
            // codegen，不用为多返回值单开一套。
            //
            // 之前这里是直接不管逗号的，于是 native 在 `return 1, 2` 上报
            // 「期望表达式(遇到 ',')」—— 而同一个文件 VM 编译通过。两后端用
            // 的是两套 parser（native 走 parser/parser.hpp，VM 走
            // compiler/Compiler.hpp 里那套手写的），所以这是 native 独有的坑。
            if (match(TokenKind::COMMA)) {
                auto list = std::make_unique<ast::ListExpr>();
                list->elements.push_back(std::move(val));
                while (true) {
                    list->elements.push_back(expression());
                    if (!match(TokenKind::COMMA)) break;
                }
                val = std::move(list);
            }
        }
        if (check(TokenKind::SEMICOLON)) advance();
        auto s = std::make_unique<ast::ReturnStmt>(std::move(val));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    std::unique_ptr<ast::Stmt> breakStatement() {
        auto tok = previous();
        if (check(TokenKind::SEMICOLON)) advance();
        auto s = std::make_unique<ast::BreakStmt>();
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    std::unique_ptr<ast::Stmt> continueStatement() {
        auto tok = previous();
        if (check(TokenKind::SEMICOLON)) advance();
        auto s = std::make_unique<ast::ContinueStmt>();
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    // 2.1 骨架：try/catch 在语义阶段补齐异常绑定，此处仅解析块结构
    std::unique_ptr<ast::Stmt> tryStatement() {
        auto tok = previous();
        consume(TokenKind::LBRACE, "try 体期望 '{'");
        auto tryB = blockStatement();
        consume(TokenKind::CATCH, "期望 catch 跟随 try");
        // catch 形式：catch <name> { ... } 或 catch { ... }
        std::string catchVar;
        if (check(TokenKind::IDENTIFIER)) catchVar = advance().text;
        consume(TokenKind::LBRACE, "catch 体期望 '{'");
        auto catchB = blockStatement();
        auto s = std::make_unique<ast::TryStmt>(std::move(tryB), std::move(catchB),
                                                std::move(catchVar));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    std::unique_ptr<ast::Stmt> consoleStatement() {
        auto tok = previous();
        std::string cmd = tok.text;
        auto s = std::make_unique<ast::ConsoleStmt>(cmd);
        s->line = tok.line; s->column = tok.column;
        // print/read/write/prompt 后可有 '(' 参数列表，也可直接跟表达式。
        // 两种形式都允许多个实参：`print 1, 2` 和 `print(1, 2)` 等价。
        if (match(TokenKind::LPAREN)) {
            if (!check(TokenKind::RPAREN)) {
                commaSeparated(TokenKind::RPAREN, [&] {
                    s->arguments.push_back(expression());
                });
            }
            consume(TokenKind::RPAREN, "期望 ')' 结束参数");
        } else if (!check(TokenKind::SEMICOLON) && !isAtEnd()) {
            // 无括号形式：靠逗号判断实参结束。但循环必须同时盯着 ';'/EOF，
            // 否则 `print 1; print 2` 里第二个 print 的首行表达式会把前一条
            // 语句的分号当成逗号继续往下吃。
            do {
                s->arguments.push_back(expression());
                if (!match(TokenKind::COMMA)) break;
            } while (!check(TokenKind::SEMICOLON) && !isAtEnd());
        }
        if (check(TokenKind::SEMICOLON)) advance();
        return s;
    }

    std::unique_ptr<ast::Stmt> expressionStatement() {
        auto tok = peek();
        auto expr = expression();

        // channel 发送 `ch <- v`。
        //
        // 放在这里（而不是在 statement() 里靠 peek 关键字猜）的原因：
        // `<-` 是 CHAN_RECEIVE token，**没有任何关键字能标识它**，
        // 只能先把左值表达式吃掉再看下一个 token 是不是 `<-`。
        //
        // 放这里还有个好处：左值可以是一般表达式而不只是裸变量名 ——
        // `arr[i] <- v` 会自然地解析成 IndexExpr 作 channel，
        // 不需要为它单开一条规则。
        //
        // 歧义说明：`a<-b` 会被 Lexer 词法分析成 `a` `<-` `b`（单个 CHAN_RECEIVE
        // token），而 `a < -b` 是 `a` `<` `-` `b` 三个 token ——
        // 靠空格区分，与 Go 完全一样。我们不引入额外规则。
        if (match(TokenKind::CHAN_RECEIVE)) {
            auto value = expression();
            if (check(TokenKind::SEMICOLON)) advance();
            auto s = std::make_unique<ast::SendStmt>(std::move(expr), std::move(value));
            s->line = tok.line; s->column = tok.column;
            return s;
        }

        if (check(TokenKind::SEMICOLON)) advance();
        auto s = std::make_unique<ast::ExprStmt>(std::move(expr));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    // ───────────────────────── 表达式（优先级爬升） ─────────────────────────
    // 显式优先级表：每个二元运算符定义 (leftPrec, rightPrec)。
    // - leftPrec < rightPrec → 左结合（如 +, -, *, /）
    // - leftPrec = rightPrec → 右结合（如 =, +=, -=, *=, /=）
    // 优先级值越大，绑定越紧。
    
    struct BinOpInfo {
        int leftPrec;
        int rightPrec;
        std::string opText;
        bool valid = false;
    };
    
    static BinOpInfo getBinaryOp(TokenKind kind) {
        BinOpInfo info;
        switch (kind) {
            // 赋值类（右结合：left = right）
            case TokenKind::ASSIGN:       info = {1, 1, "="};  info.valid = true; break;
            case TokenKind::PLUS_ASSIGN:  info = {1, 1, "+="}; info.valid = true; break;
            case TokenKind::MINUS_ASSIGN: info = {1, 1, "-="}; info.valid = true; break;
            case TokenKind::STAR_ASSIGN:  info = {1, 1, "*="}; info.valid = true; break;
            case TokenKind::SLASH_ASSIGN: info = {1, 1, "/="}; info.valid = true; break;
            // 或/与（左结合：left < right）
            case TokenKind::OR:  info = {5, 6, "||"}; info.valid = true; break;
            case TokenKind::AND: info = {7, 8, "&&"}; info.valid = true; break;
            // 相等（左结合）
            case TokenKind::EQ: info = {9, 10, "=="}; info.valid = true; break;
            case TokenKind::NE: info = {9, 10, "!="}; info.valid = true; break;
            // 比较（左结合）
            case TokenKind::LT: info = {11, 12, "<"};  info.valid = true; break;
            case TokenKind::LE: info = {11, 12, "<="}; info.valid = true; break;
            case TokenKind::GT: info = {11, 12, ">"};  info.valid = true; break;
            case TokenKind::GE: info = {11, 12, ">="}; info.valid = true; break;
            // 加减（左结合）
            case TokenKind::PLUS:  info = {13, 14, "+"}; info.valid = true; break;
            case TokenKind::MINUS: info = {13, 14, "-"}; info.valid = true; break;
            // 乘除模（左结合）
            case TokenKind::STAR:    info = {15, 16, "*"}; info.valid = true; break;
            case TokenKind::SLASH:   info = {15, 16, "/"}; info.valid = true; break;
            case TokenKind::PERCENT: info = {15, 16, "%"}; info.valid = true; break;
            default: break;
        }
        return info;
    }
    
    // 优先级爬升核心。minPrec 是调用方能接受的最低左优先级。
    std::unique_ptr<ast::Expr> parseBinary(int minPrec) {
        auto left = unary();
        while (true) {
            auto tok = peek();
            
            // 三元运算符 ? : —— 特殊处理，优先级在赋值和或之间
            if (tok.kind == TokenKind::QUESTION && 3 >= minPrec) {
                advance();
                auto thenE = assignment();
                consume(TokenKind::COLON, "期望 ':' (三元运算符)");
                auto elseE = assignment();
                auto t = std::make_unique<ast::TernaryExpr>(
                    std::move(left), std::move(thenE), std::move(elseE));
                t->line = previous().line; t->column = previous().column;
                left = std::move(t);
                continue;
            }

            auto opInfo = getBinaryOp(tok.kind);
            if (!opInfo.valid || opInfo.leftPrec < minPrec) break;
            advance();
            
            // 赋值和复合赋值
            if (tok.kind == TokenKind::ASSIGN ||
                tok.kind == TokenKind::PLUS_ASSIGN ||
                tok.kind == TokenKind::MINUS_ASSIGN ||
                tok.kind == TokenKind::STAR_ASSIGN ||
                tok.kind == TokenKind::SLASH_ASSIGN) {
                auto value = parseBinary(opInfo.rightPrec);
                if (tok.kind == TokenKind::ASSIGN) {
                    left = makeAssign(std::move(left), std::move(value), tok);
                } else {
                    std::string op = opInfo.opText.substr(0, 1);
                    left = makeCompoundAssign(op, std::move(left), std::move(value), tok);
                }
                continue;
            }
            
            // 普通二元运算符
            auto right = parseBinary(opInfo.rightPrec);
            auto b = std::make_unique<ast::BinaryExpr>(opInfo.opText, 
                std::move(left), std::move(right));
            b->line = previous().line; b->column = previous().column;
            left = std::move(b);
        }
        return left;
    }
    
    // 入口：最低优先级
    std::unique_ptr<ast::Expr> expression() {
        return parseBinary(1);
    }
    
    // 赋值（保持与 expression 相同语义，供三元 then/else 调用）
    std::unique_ptr<ast::Expr> assignment() {
        return parseBinary(1);
    }
    
    std::unique_ptr<ast::Expr> makeAssign(std::unique_ptr<ast::Expr> target,
                                          std::unique_ptr<ast::Expr> value,
                                          const Token&) {
        auto a = std::make_unique<ast::AssignExpr>(std::move(target), std::move(value));
        a->line = previous().line; a->column = previous().column;
        return a;
    }
    std::unique_ptr<ast::Expr> makeCompoundAssign(const std::string& op,
                                                  std::unique_ptr<ast::Expr> target,
                                                  std::unique_ptr<ast::Expr> value,
                                                  const Token& tok) {
        // target = target op value
        std::unique_ptr<ast::Expr> rhs;
        if (auto* v = dynamic_cast<ast::VariableExpr*>(target.get())) {
            rhs = std::make_unique<ast::BinaryExpr>(op,
                std::make_unique<ast::VariableExpr>(v->name), std::move(value));
        } else if (auto* m = dynamic_cast<ast::MemberExpr*>(target.get())) {
            auto obj = std::make_unique<ast::MemberExpr>(m->object->clone(), m->member);
            rhs = std::make_unique<ast::BinaryExpr>(op, std::move(obj), std::move(value));
        } else if (auto* ix = dynamic_cast<ast::IndexExpr*>(target.get())) {
            auto obj = std::make_unique<ast::IndexExpr>(ix->object->clone(), ix->index->clone());
            rhs = std::make_unique<ast::BinaryExpr>(op, std::move(obj), std::move(value));
        } else {
            rhs = std::make_unique<ast::BinaryExpr>(op, std::move(target), std::move(value));
        }
        auto a = std::make_unique<ast::AssignExpr>(std::move(target), std::move(rhs));
        a->line = tok.line; a->column = tok.column;
        return a;
    }

    std::unique_ptr<ast::Expr> unary() {
        if (match(TokenKind::NOT) || match(TokenKind::MINUS)) {
            std::string op = previous().text;
            auto operand = unary();
            auto u = std::make_unique<ast::UnaryExpr>(op, std::move(operand));
            u->line = previous().line; u->column = previous().column;
            return u;
        }
        // channel 接收 `<-ch`。
        //
        // 放在一元层而不是 primary()：接收要能参与运算（`n := <-ch + 1`），
        // 优先级应与 `!` / `-` 同级。这与 VM 侧一致 ——
        // Compiler.hpp 的 parseNot() 就是在同一位置处理 CHAN_RECEIVE。
        if (match(TokenKind::CHAN_RECEIVE)) {
            auto tok = previous();
            auto operand = unary();   // 递归，支持 `<-<-ch`（嵌套 channel）
            auto r = std::make_unique<ast::RecvExpr>(std::move(operand));
            r->line = tok.line; r->column = tok.column;
            return r;
        }
        return call();
    }

    std::unique_ptr<ast::Expr> call() {
        auto expr = primary();
        while (true) {
            if (match(TokenKind::LPAREN)) {
                // `make(chan T, n)` —— 全语言唯一一处历史上的类型位置写法。
                //
                // 在这里分派而不是让 `chan` 走到 primary()：`make` 的实参列表
                // 是用 commaSeparated 逐个 expression() 解析的，而类型不是表达式。
                // 归一成 MakeChanExpr（与 `chan(T,n)` 字面量**同一个节点**），
                // 这样后端只需要写一遍发射逻辑。
                //
                // `make` 后面必须是 '('（已经在上面的 match 里消费掉了），
                // 第一个实参是 chan 才走这条路径；`make([]int,3)` 之类
                // 仍按普通实参解析并由后端决定如何处理。
                if (auto* v = dynamic_cast<ast::VariableExpr*>(expr.get())) {
                    if (v->name == "make" && check(TokenKind::CHAN)) {
                        auto t = typeExpr();          // 吃掉 `chan T`
                        // 归一化：MakeChanExpr::elemType **恒为元素类型**
                        // （一个 TypeExpr(NAMED)），而不是 ChanType。
                        // 不剥掉这层的话，同一个字段在两条路径上就是两种形状：
                        //     make(chan int, 2)  -> elemType = ChanType{int}
                        //     chan(int, 2)       -> elemType = TypeName int
                        // 后端于是要写 `if (是 ChanType) 再取一层`，
                        // 漏判一处就静默按错类型发射 —— 正是 ast.hpp 里
                        // 反复警告的「一个节点挤两种语义」那类坑。
                        std::unique_ptr<ast::Expr> elem;
                        if (auto* ct = dynamic_cast<ast::TypeExpr*>(t.get())) {
                            if (ct->kind == ast::TypeExpr::Kind::CHAN) {
                                elem = std::move(ct->elem);
                            } else {
                                elem = std::move(t);
                            }
                        } else {
                            elem = std::move(t);
                        }
                        std::unique_ptr<ast::Expr> cap;
                        if (match(TokenKind::COMMA)) {
                            if (!check(TokenKind::RPAREN)) cap = expression();
                        }
                        consume(TokenKind::RPAREN, "期望 ')' 结束 make");
                        auto mc = std::make_unique<ast::MakeChanExpr>(
                            std::move(elem), std::move(cap));
                        mc->line = v->line; mc->column = v->column;
                        expr = std::move(mc);
                        continue;
                    }
                }
                auto call = std::make_unique<ast::CallExpr>(std::move(expr));
                call->line = previous().line; call->column = previous().column;
                if (!check(TokenKind::RPAREN)) {
                    commaSeparated(TokenKind::RPAREN, [&] {
                        call->arguments.push_back(expression());
                    });
                }
                consume(TokenKind::RPAREN, "期望 ')' 结束调用参数");
                expr = std::move(call);
            } else if (match(TokenKind::DOT)) {
                std::string member = consume(TokenKind::IDENTIFIER, "期望成员名").text;
                auto m = std::make_unique<ast::MemberExpr>(std::move(expr), member);
                m->line = previous().line; m->column = previous().column;
                expr = std::move(m);
            } else if (match(TokenKind::LBRACKET)) {
                // `[` 之后先看是不是切片：**切片的 low 可以省略**，
                // 所以不能像原来那样无条件先 expression()。
                //     a[1:3]   a[:2]   a[1:]   a[:]
                // 一上来就 expression() 的话，`a[:2]` 会在 ':' 上报错。
                std::unique_ptr<ast::Expr> lo, hi;
                if (!check(TokenKind::COLON)) lo = expression();
                if (match(TokenKind::COLON)) {
                    // ':' 之后若不是 ']'，就是 high；`a[1:]` 的 high 是空的。
                    if (!check(TokenKind::RBRACKET)) hi = expression();
                    consume(TokenKind::RBRACKET, "期望 ']' 结束切片");
                    auto sl = std::make_unique<ast::SliceExpr>(
                        std::move(expr), std::move(lo), std::move(hi));
                    sl->line = previous().line; sl->column = previous().column;
                    expr = std::move(sl);
                } else {
                    consume(TokenKind::RBRACKET, "期望 ']' 结束索引");
                    if (!lo) {
                        // `a[]` —— 空索引不是合法表达式。给个定位明确的报错，
                        // 别让下游拿 nullptr 当表达式解引用，崩在没有信息的地方。
                        error(previous(), "索引表达式为空");
                        return expr;
                    }
                    auto ix = std::make_unique<ast::IndexExpr>(std::move(expr),
                                                                std::move(lo));
                    ix->line = previous().line; ix->column = previous().column;
                    expr = std::move(ix);
                }
            } else if (check(TokenKind::PLUS_PLUS) || check(TokenKind::MINUS_MINUS)) {
                // 后缀自增/自减。放在 call() 之后、优先级最低处，保证
                // `a[i]++`、`f()++` 都能解析。
                std::string op = advance().text;
                auto d = std::make_unique<ast::IncDecrExpr>(op, std::move(expr));
                d->line = previous().line; d->column = previous().column;
                expr = std::move(d);
            } else {
                break;
            }
        }
        return expr;
    }

    // ── 类型位置 ──────────────────────────────────────────────────
    //
    // `chan T` 或裸类型名。**类型语法在全语言只有这一个实现**，三个调用点共用：
    //     make(chan T, n)   make 的类型参数位置
    //     var ch chan T     变量声明的类型标注
    //     chan(T, n)        channel 字面量
    //
    // 与 2026-09-30 之前最大的区别是**这里校验类型名**（ekoIsTypeName），
    // 而不再是「看到标识符就吃掉」。此前 `make(chan bool, 1)` 之所以报
    // 「Variable 'bool' not declared」，根因就是类型名从未被识别：
    // `bool` 被当成一个待求值的变量引用送去了语义分析，而它恰好不在
    // 内建转换函数表里（int/float64/string 在，所以那两个能蒙混过关）。
    // 现在它在**语法层**就被认出是类型名。
    //
    // 返回 nullptr 表示「这里不是类型位置」，由调用方决定怎么报错 ——
    // `chan` 后面跟错东西要报错（chan 是关键字，一定是类型位置），
    // 而 `var a b` 里的 b 不是类型名，应该走原有的报错路径。
    // 类型表达式结束后的**绝对 token 下标**；不是类型则返回 p。
    // 支持：标量 / chan T / []T / [N]T / map[K]V。
    size_t typeExprEndAt(size_t p) const {
        if (p >= tokens.size()) return p;
        if (tokens[p].kind == TokenKind::LBRACKET) {
            size_t q = p + 1;
            if (q < tokens.size() && tokens[q].kind == TokenKind::INT) ++q;   // [N]
            if (q >= tokens.size() || tokens[q].kind != TokenKind::RBRACKET) return p;
            return typeExprEndAt(q + 1);
        }
        if (tokens[p].kind == TokenKind::IDENTIFIER && tokens[p].text == "map" &&
            p + 1 < tokens.size() && tokens[p + 1].kind == TokenKind::LBRACKET) {
            size_t q = typeExprEndAt(p + 2);
            if (q >= tokens.size() || tokens[q].kind != TokenKind::RBRACKET) return p;
            return typeExprEndAt(q + 1);
        }
        if (tokens[p].kind == TokenKind::CHAN) {
            size_t q = p + 1;
            if (q < tokens.size() && tokens[q].kind == TokenKind::IDENTIFIER &&
                ekoIsTypeName(tokens[q].text)) ++q;
            return q;
        }
        if (tokens[p].kind == TokenKind::IDENTIFIER && ekoIsTypeName(tokens[p].text))
            return p + 1;
        return p;
    }

    std::unique_ptr<ast::Expr> typeExpr() {
        if (check(TokenKind::CHAN)) {
            auto tok = advance();
            // chan 是关键字，走到这儿必然是类型位置，所以必须给出可操作的报错，
            // 而不是回退到「期望表达式」那种指不到问题的消息。
            if (!check(TokenKind::IDENTIFIER) || !ekoIsTypeName(peek().text)) {
                error(peek(), "chan 后面必须跟一个类型名（int / string / bool …）");
                throw PanicError("type", peek().line, peek().column);
            }
            std::string elem = advance().text;
            auto t = ast::TypeExpr::channel(ast::TypeExpr::named(elem));
            t->line = tok.line; t->column = tok.column;
            return t;
        }
        size_t e = typeExprEndAt(current);
        if (e == current) return nullptr;
        size_t start = current;
        current = e;
        // 容器标注（[]T / map[K]V）没有运行期语义，后端也不读它；
        // 这里只把源文本拼成一个可读名字存进 TypeExpr，供 --dump-ast 看。
        std::string name;
        for (size_t i = start; i < e; ++i) name += tokens[i].text;
        return ast::TypeExpr::named(name.empty() ? "any" : name);
    }

    // 当前位置能不能开始一个类型标注？`var` 的名字后面用。
    //
    // 必须确认「标注后面是 `=` 或语句结束」再吃，否则 `var a b` 这种
    // 原本就应该报错的写法会被静默接受成「a 声明为 b 类型」。
    bool atTypeAnnotation() const {
        size_t e = typeExprEndAt(current);
        if (e == current) return false;
        TokenKind k = (e < tokens.size()) ? tokens[e].kind : TokenKind::END;
        return k == TokenKind::ASSIGN || k == TokenKind::SEMICOLON ||
               k == TokenKind::END || k == TokenKind::RBRACE;
    }

    // ── M1 / G1：匿名函数字面量 `func(a, b) { ... }` ──────────────────
    //
    // 入口在 primary()，**不在** unary() 或 call()：`func` 是关键字，
    // 没有标识符可匹配，只能按 token 类别分派；而它在优先级上就是一个
    // 原子（`func(){...}` 整体可被 `()` 括起来、后缀可接 `()` 调用），
    // 所以 primary() 正是它的位置。
    //
    // 与 funcDeclaration / funcInClass 的区别只有一处：函数名。
    //   func name(a) { }   声明式，名字后面是 '('，且**不在表达式位置**
    //   func(a) { }        字面量，'(' 紧跟 'func'
    // 这个区分是逐 token 的、无歧义的（Lexer 把两者都产出 TokenKind::FUNC，
    // 靠下一个 token 判）。
    std::unique_ptr<ast::Expr> lambdaLiteral() {
        auto tok = previous();          // FUNC 已被 primary() 消费
        consume(TokenKind::LPAREN, "'func' 后面必须是 '('");
        std::vector<std::string> params = parseParamNames();
        consume(TokenKind::RPAREN, "期望 ')' 结束参数列表");
        skipTypeAnnotation();   // 返回类型
        auto body = blockStatement();   // 消费 '{' ... '}'
        auto l = std::make_unique<ast::LambdaExpr>();
        l->params = std::move(params);
        l->body = std::move(body);
        l->line = tok.line; l->column = tok.column;
        return l;
    }

    std::unique_ptr<ast::Expr> primary() {
        auto tok = peek();
        // `func` 出现在**表达式**位置 = 函数字面量。声明式 `func name()`
        // 由 declaration() 提前 match(FUNC) 吃掉了，走不到这里。
        if (check(TokenKind::FUNC)) {
            advance();                  // 消费 FUNC
            // 后缀（`(...)` / `[...]` / `.field`）**不在这里**接：call() 已经
            // 在 primary() 之后统一跑那个循环，所以 `func(){...}(1)` 会自然
            // 变成 CallExpr(LambdaExpr)。在这里自己再接一遍后缀会造成
            // 「lambda 的 callee 不是 CallExpr/LambdaExpr」这种后端接不住的形状。
            return lambdaLiteral();
        }
        if (match(TokenKind::INT)) {
            auto e = std::make_unique<ast::LiteralExpr>(ast::LiteralExpr::Type::INT, tok.text);
            e->line = tok.line; e->column = tok.column; return e;
        }
        if (match(TokenKind::FLOAT)) {
            auto e = std::make_unique<ast::LiteralExpr>(ast::LiteralExpr::Type::FLOAT, tok.text);
            e->line = tok.line; e->column = tok.column; return e;
        }
        if (match(TokenKind::STRING)) {
            auto e = std::make_unique<ast::LiteralExpr>(ast::LiteralExpr::Type::STRING, tok.text);
            e->line = tok.line; e->column = tok.column; return e;
        }
        if (match(TokenKind::TRUE)) {
            auto e = std::make_unique<ast::LiteralExpr>(ast::LiteralExpr::Type::BOOL, "true");
            e->line = tok.line; e->column = tok.column; return e;
        }
        if (match(TokenKind::FALSE)) {
            auto e = std::make_unique<ast::LiteralExpr>(ast::LiteralExpr::Type::BOOL, "false");
            e->line = tok.line; e->column = tok.column; return e;
        }
        if (match(TokenKind::NIL)) {
            auto e = std::make_unique<ast::LiteralExpr>(ast::LiteralExpr::Type::NONE, "none");
            e->line = tok.line; e->column = tok.column; return e;
        }
        if (match(TokenKind::LPAREN)) {
            auto expr = expression();
            consume(TokenKind::RPAREN, "期望 ')' 结束括号表达式");
            return expr;
        }
        if (match(TokenKind::LBRACKET)) {
            auto list = std::make_unique<ast::ListExpr>();
            list->line = previous().line; list->column = previous().column;
            if (!check(TokenKind::RBRACKET)) {
                commaSeparated(TokenKind::RBRACKET, [&] {
                    list->elements.push_back(expression());
                });
            }
            consume(TokenKind::RBRACKET, "期望 ']' 结束列表");
            return list;
        }
        // channel 字面量 `chan(T, n)`，以及裸类型表达式 `chan T`。
        //
        // 放在 primary() 而不是 call()：chan 是**关键字**不是函数名，
        // 它没有标识符可匹配，只能在词法类别上分派。
        if (match(TokenKind::CHAN)) {
            auto tok = previous();
            if (match(TokenKind::LPAREN)) {
                auto elem = typeExpr();   // 已消费 LPAREN，typeExpr 只取 T
                std::unique_ptr<ast::Expr> cap;
                if (match(TokenKind::COMMA)) {
                    if (!check(TokenKind::RPAREN)) cap = expression();
                }
                consume(TokenKind::RPAREN, "期望 ')' 结束 chan 字面量");
                auto mc = std::make_unique<ast::MakeChanExpr>(std::move(elem),
                                                              std::move(cap));
                mc->line = tok.line; mc->column = tok.column;
                return mc;
            }
            // 裸 `chan T`：这是**类型**不是值。仍然建出 TypeExpr，
            // 让类型信息在 AST 里留痕（后端可以忽略，也可以报错）。
            // 这里刻意不把它变成 MakeChanExpr —— `ch := chan int` 不该
            // 悄悄造一个无缓冲 channel，那会凭空发明语义。
            if (check(TokenKind::IDENTIFIER) && ekoIsTypeName(peek().text)) {
                std::string elem = advance().text;
                auto t = ast::TypeExpr::channel(ast::TypeExpr::named(elem));
                t->line = tok.line; t->column = tok.column;
                return t;
            }
            error(peek(), "chan 后面必须跟一个类型名（int / string / bool …）"
                          "或 chan(T, n)");
            throw PanicError("type", peek().line, peek().column);
        }
        if (match(TokenKind::LBRACE)) {
            auto map = std::make_unique<ast::MapExpr>();
            map->line = previous().line; map->column = previous().column;
            if (!check(TokenKind::RBRACE)) {
                commaSeparated(TokenKind::RBRACE, [&] {
                    if (!match(TokenKind::STRING)) {
                        error(peek(), "map 字面量键必须是字符串字面量");
                        throw PanicError("map-key", peek().line, peek().column);
                    }
                    std::string keyText = previous().text; // 不带引号
                    consume(TokenKind::COLON, "期望 ':' (map 字面量键值对)");
                    auto value = expression();
                    auto keyExpr = std::make_unique<ast::LiteralExpr>(
                        ast::LiteralExpr::Type::STRING, keyText);
                    map->entries.emplace_back(std::move(keyExpr), std::move(value));
                });
            }
            consume(TokenKind::RBRACE, "期望 '}' 结束 map 字面量");
            return map;
        }
        if (match(TokenKind::IDENTIFIER)) {
            auto e = std::make_unique<ast::VariableExpr>(tok.text);
            e->line = tok.line; e->column = tok.column; return e;
        }
        error(tok, "期望表达式");
        throw PanicError("expression", tok.line, tok.column);
    }
};

} // namespace parser
