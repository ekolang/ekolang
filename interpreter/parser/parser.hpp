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
#include "compiler/Lexer.hpp"
#include "ast/ast.hpp"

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

    explicit Parser(const std::vector<Token>& t) : tokens(t) {}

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
    bool check(TokenKind k) const {
        return !isAtEnd() && peek().kind == k;
    }
    bool match(TokenKind k) {
        if (check(k)) { advance(); return true; }
        return false;
    }
    // 期望某 token，否则报错（不影响后续恢复）
    const Token& consume(TokenKind k, const std::string& msg) {
        if (check(k)) return advance();
        error(peek(), msg);
        throw PanicError(msg, peek().line, peek().column);
    }
    // 报错并标记失败，但不抛异常（panic-mode 外侧捕获）
    void error(const Token& tok, const std::string& msg) {
        hadError = true;
        std::cerr << "[" << tok.line << ":" << tok.column << "] 语法错误: "
                  << msg << " (遇到 '" << tok.text << "')\n";
    }

    // 同步集：语句起始关键字。panic 时跳到这些 token 之后，恢复解析。
    bool isAtStatementStart() const {
        switch (peek().kind) {
            case TokenKind::IF: case TokenKind::WHILE: case TokenKind::FOR:
            case TokenKind::SWITCH: case TokenKind::FUNC: case TokenKind::VAR:
            case TokenKind::CONST: case TokenKind::CLASS: case TokenKind::STRUCT:
            case TokenKind::IMPORT:
            case TokenKind::RETURN: case TokenKind::BREAK: case TokenKind::CONTINUE:
            case TokenKind::TRY: case TokenKind::PRINT: case TokenKind::INPUT:
            case TokenKind::READ: case TokenKind::WRITE: case TokenKind::CLEAR:
            case TokenKind::PROMPT: case TokenKind::LOG: case TokenKind::IDENTIFIER:
            case TokenKind::LBRACE:
                return true;
            default:
                return false;
        }
    }
    // panic-mode：丢弃 token 直到同步点（语句起始或块尾）
    void synchronize() {
        advance(); // 跳过触发错误的 token
        while (!isAtEnd()) {
            if (previous().kind == TokenKind::SEMICOLON) return;
            if (isAtStatementStart()) return;
            if (peek().kind == TokenKind::RBRACE) return;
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
        if (match(TokenKind::CLASS))  return classDeclaration(false);
        if (match(TokenKind::STRUCT)) return classDeclaration(true);
        if (match(TokenKind::IMPORT)) return importDeclaration();
        if (match(TokenKind::EXPORT)) { // export ident; — 声明标记，生成期跳过
            while (!check(TokenKind::SEMICOLON) && !isAtEnd()) advance();
            if (check(TokenKind::SEMICOLON)) advance();
            auto b = std::make_unique<ast::BlockStmt>();
            return b;
        }
        if (match(TokenKind::VAR))    return varDeclaration(false, false);
        if (match(TokenKind::CONST))  return varDeclaration(true, false);
        // Go 风格短变量声明：x := expr
        if (check(TokenKind::IDENTIFIER) && current + 1 < tokens.size() &&
            tokens[current + 1].kind == TokenKind::COLON_ASSIGN) {
            auto tok = advance();
            advance(); // :=
            auto init = expression();
            if (check(TokenKind::SEMICOLON)) advance();
            auto v = std::make_unique<ast::VarStmt>(tok.text, false, std::move(init), "");
            v->line = tok.line; v->column = tok.column;
            return v;
        }
        if (check(TokenKind::IDENTIFIER) && peek().text == "own" &&
            current + 1 < tokens.size() && tokens[current + 1].kind == TokenKind::IDENTIFIER) {
            advance();
            return varDeclaration(false, true, false);
        }
        if (check(TokenKind::IDENTIFIER) && peek().text == "weak" &&
            current + 1 < tokens.size() && tokens[current + 1].kind == TokenKind::IDENTIFIER) {
            advance();
            return varDeclaration(false, false, true);
        }
        return statement();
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

    std::string parseTypeAnnotation() {
        if (!match(TokenKind::COLON)) return "";
        if (match(TokenKind::AMPERSAND)) {
            if (match(TokenKind::LIFETIME)) {}
            if (check(TokenKind::IDENTIFIER) && peek().text == "mut") advance();
        }
        std::string name = consume(TokenKind::IDENTIFIER, "':' 后期望类型名").text;
        if (match(TokenKind::LT)) {
            std::string inner;
            int depth = 1;
            while (depth > 0 && !isAtEnd()) {
                if (check(TokenKind::LT)) depth++;
                else if (check(TokenKind::GT)) depth--;
                if (depth == 0) { advance(); break; }
                inner += peek().text;
                advance();
            }
            if (depth != 0) consume(TokenKind::GT, "期望 '>' 结束类型参数");
            name += "<" + inner + ">";
        }
        return name;
    }

    std::unique_ptr<ast::Stmt> funcDeclaration() {
        bool isOverride = false;
        auto tok = previous();
        std::string name = consume(TokenKind::IDENTIFIER, "期望函数名").text;
        std::vector<std::string> typeParams;
        if (match(TokenKind::LT)) {
            do {
                if (match(TokenKind::LIFETIME)) continue;
                typeParams.push_back(consume(TokenKind::IDENTIFIER, "期望类型参数名").text);
            } while (match(TokenKind::COMMA));
            consume(TokenKind::GT, "期望 '>' 结束类型参数列表");
        }
        consume(TokenKind::LPAREN, "函数名后期望 '('");
        std::vector<std::string> params, paramTypes;
        std::vector<bool> paramIsConst, paramIsOwn, paramIsMut;
        if (!check(TokenKind::RPAREN)) {
            do {
                bool pConst = match(TokenKind::CONST);
                bool pOwn = false, pMut = false;
                if (!pConst && check(TokenKind::IDENTIFIER) &&
                    (peek().text == "own" || peek().text == "mut") &&
                    current + 1 < tokens.size() &&
                    tokens[current + 1].kind == TokenKind::IDENTIFIER) {
                    pOwn = peek().text == "own";
                    pMut = !pOwn;
                    advance();
                }
                params.push_back(consume(TokenKind::IDENTIFIER, "期望参数名").text);
                paramIsConst.push_back(pConst);
                paramIsOwn.push_back(pOwn);
                paramIsMut.push_back(pMut);
                paramTypes.push_back(parseTypeAnnotation());
            } while (match(TokenKind::COMMA));
        }
        consume(TokenKind::RPAREN, "期望 ')' 结束参数列表");
        std::string returnType = parseTypeAnnotation();
        auto body = blockStatement();
        auto f = std::make_unique<ast::FuncStmt>(name, params, std::move(body),
                                                 isOverride, std::move(paramTypes), returnType,
                                                 std::move(paramIsConst), std::move(paramIsOwn),
                                                 std::move(paramIsMut), std::move(typeParams));
        f->line = tok.line; f->column = tok.column;
        return f;
    }

    std::unique_ptr<ast::Stmt> classDeclaration(bool isStruct) {
        auto tok = previous();
        std::string name = consume(TokenKind::IDENTIFIER, "期望类名").text;
        std::vector<std::string> typeParams;
        if (isStruct && match(TokenKind::LT)) {
            do {
                typeParams.push_back(consume(TokenKind::IDENTIFIER, "期望泛型 struct 类型参数名").text);
            } while (match(TokenKind::COMMA));
            consume(TokenKind::GT, "期望 '>' 结束类型参数列表");
        }
        std::string superclass;
        if (!isStruct && (match(TokenKind::COLON) ||
            (check(TokenKind::IDENTIFIER) && peek().text == "extends" && (advance(), true)))) {
            superclass = consume(TokenKind::IDENTIFIER, "期望基类名").text;
        }
        if (isStruct && (check(TokenKind::COLON) ||
            (check(TokenKind::IDENTIFIER) && peek().text == "extends"))) {
            error(peek(), "struct 不支持继承");
            throw PanicError("struct 不支持继承", peek().line, peek().column);
        }
        consume(TokenKind::LBRACE, "类体期望 '{'");
        auto body = std::make_unique<ast::BlockStmt>();
        while (!check(TokenKind::RBRACE) && !isAtEnd()) {
            try {
                // 类体：方法（func / override func）或直接语句（按成员处理）
                if (check(TokenKind::IDENTIFIER) && peek().text == "override" && isStruct) {
                    error(peek(), "struct 不支持 override");
                    throw PanicError("struct 不支持 override", peek().line, peek().column);
                }
                if (match(TokenKind::FUNC)) {
                    body->statements.push_back(funcInClass(false));
                } else if (check(TokenKind::IDENTIFIER) && peek().text == "override") {
                    advance();
                    consume(TokenKind::FUNC, "override 后期望 'func'");
                    body->statements.push_back(funcInClass(true));
                } else {
                    body->statements.push_back(declaration());
                }
            } catch (const PanicError&) {
                synchronize();
            }
        }
        consume(TokenKind::RBRACE, "期望 '}' 结束类体");
        auto c = std::make_unique<ast::ClassStmt>(name, std::move(body), superclass, isStruct,
                                                  std::move(typeParams));
        c->line = tok.line; c->column = tok.column;
        return c;
    }

    // 类内方法：省略 static 等修饰，直接 func 声明
    std::unique_ptr<ast::Stmt> funcInClass(bool isOverride) {
        auto tok = previous();
        std::string name = consume(TokenKind::IDENTIFIER, "期望方法名").text;
        std::vector<std::string> typeParams;
        if (match(TokenKind::LT)) {
            do {
                if (match(TokenKind::LIFETIME)) continue;
                typeParams.push_back(consume(TokenKind::IDENTIFIER, "期望类型参数名").text);
            } while (match(TokenKind::COMMA));
            consume(TokenKind::GT, "期望 '>' 结束类型参数列表");
        }
        consume(TokenKind::LPAREN, "方法名后期望 '('");
        std::vector<std::string> params, paramTypes;
        std::vector<bool> paramIsConst, paramIsOwn, paramIsMut;
        if (!check(TokenKind::RPAREN)) {
            do {
                bool pConst = match(TokenKind::CONST);
                bool pOwn = false, pMut = false;
                if (!pConst && check(TokenKind::IDENTIFIER) &&
                    (peek().text == "own" || peek().text == "mut") &&
                    current + 1 < tokens.size() &&
                    tokens[current + 1].kind == TokenKind::IDENTIFIER) {
                    pOwn = peek().text == "own";
                    pMut = !pOwn;
                    advance();
                }
                params.push_back(consume(TokenKind::IDENTIFIER, "期望参数名").text);
                paramIsConst.push_back(pConst);
                paramIsOwn.push_back(pOwn);
                paramIsMut.push_back(pMut);
                paramTypes.push_back(parseTypeAnnotation());
            } while (match(TokenKind::COMMA));
        }
        consume(TokenKind::RPAREN, "期望 ')' 结束参数列表");
        std::string returnType = parseTypeAnnotation();
        auto body = blockStatement();
        auto f = std::make_unique<ast::FuncStmt>(name, params, std::move(body),
                                                 isOverride, std::move(paramTypes), returnType,
                                                 std::move(paramIsConst), std::move(paramIsOwn),
                                                 std::move(paramIsMut), std::move(typeParams));
        f->line = tok.line; f->column = tok.column;
        return f;
    }

    std::unique_ptr<ast::Stmt> varDeclaration(bool isConst, bool isOwn = false,
                                              bool isWeak = false) {
        auto tok = previous();
        std::string name = consume(TokenKind::IDENTIFIER, "期望变量名").text;
        std::string typeAnnotation = parseTypeAnnotation();
        std::unique_ptr<ast::Expr> init;
        if (match(TokenKind::ASSIGN)) {
            init = expression();
        }
        if (check(TokenKind::SEMICOLON)) advance();
        auto v = std::make_unique<ast::VarStmt>(name, isConst, std::move(init), typeAnnotation,
                                                isOwn, isWeak);
        v->line = tok.line; v->column = tok.column;
        return v;
    }

    // 语句（非声明）
    std::unique_ptr<ast::Stmt> statement() {
        if (match(TokenKind::IF))       return ifStatement();
        if (match(TokenKind::WHILE))    return whileStatement();
        if (match(TokenKind::FOR))      return forStatement();
        if (match(TokenKind::SWITCH))   return switchStatement();
        if (match(TokenKind::RETURN))   return returnStatement();
        if (match(TokenKind::BREAK))    return breakStatement();
        if (match(TokenKind::CONTINUE)) return continueStatement();
        if (match(TokenKind::TRY))      return tryStatement();
        if (match(TokenKind::DEFER))    return deferStatement();
        if (match(TokenKind::GO))       throw std::runtime_error("native parser: go 语句暂不支持");
        if (check(TokenKind::IDENTIFIER) && current + 1 < tokens.size() &&
            (tokens[current + 1].kind == TokenKind::PLUS_PLUS ||
             tokens[current + 1].kind == TokenKind::MINUS_MINUS)) {
            auto nameTok = advance();
            auto opTok = advance();
            if (check(TokenKind::SEMICOLON)) advance();
            auto lhs = std::make_unique<ast::VariableExpr>(nameTok.text);
            lhs->line = nameTok.line; lhs->column = nameTok.column;
            auto one = std::make_unique<ast::LiteralExpr>(ast::LiteralExpr::Type::INT, "1");
            auto bin = std::make_unique<ast::BinaryExpr>(
                opTok.kind == TokenKind::PLUS_PLUS ? "+" : "-", std::move(lhs), std::move(one));
            auto target = std::make_unique<ast::VariableExpr>(nameTok.text);
            target->line = nameTok.line; target->column = nameTok.column;
            auto assign = std::make_unique<ast::AssignExpr>(std::move(target), std::move(bin));
            auto s = std::make_unique<ast::ExprStmt>(std::move(assign));
            s->line = nameTok.line; s->column = nameTok.column;
            return s;
        }
        if (match(TokenKind::LBRACE))   return blockStatement();
        if (match(TokenKind::PRINT) || match(TokenKind::INPUT) ||
            match(TokenKind::READ) || match(TokenKind::WRITE) ||
            match(TokenKind::CLEAR) || match(TokenKind::PROMPT) || match(TokenKind::LOG)) {
            return consoleStatement();
        }
        return expressionStatement();
    }

    // defer 语句：VM 仅记录 DEFER_PUSH 未执行，native 侧同步为空操作以对齐双端输出
    std::unique_ptr<ast::Stmt> deferStatement() {
        auto tok = previous();
        if (check(TokenKind::IDENTIFIER)) advance();
        if (match(TokenKind::LPAREN)) {
            int depth = 1;
            while (!isAtEnd() && depth > 0) {
                if (check(TokenKind::LPAREN)) depth++;
                else if (check(TokenKind::RPAREN)) depth--;
                advance();
            }
        }
        if (check(TokenKind::SEMICOLON)) advance();
        auto b = std::make_unique<ast::BlockStmt>();
        b->line = tok.line; b->column = tok.column;
        return b;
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

    std::unique_ptr<ast::Stmt> ifStatement() {
        auto tok = previous();
        consume(TokenKind::LPAREN, "if 后期望 '('");
        auto cond = expression();
        consume(TokenKind::RPAREN, "期望 ')' 结束条件");
        auto thenB = statement();
        std::unique_ptr<ast::Stmt> elseB;
        if (match(TokenKind::ELSE)) {
            elseB = statement();
        }
        auto s = std::make_unique<ast::IfStmt>(std::move(cond), std::move(thenB), std::move(elseB));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    std::unique_ptr<ast::Stmt> whileStatement() {
        auto tok = previous();
        consume(TokenKind::LPAREN, "while 后期望 '('");
        auto cond = expression();
        consume(TokenKind::RPAREN, "期望 ')' 结束条件");
        auto body = statement();
        auto s = std::make_unique<ast::WhileStmt>(std::move(cond), std::move(body));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    // 2.4 语法糖：for -> while（解析阶段保留 ForStmt，执行/编译按 while 展开）
    std::unique_ptr<ast::Stmt> forStatement() {
        auto tok = previous();
        consume(TokenKind::LPAREN, "for 后期望 '('");

        std::unique_ptr<ast::Stmt> init;
        if (!check(TokenKind::SEMICOLON)) {
            if (match(TokenKind::VAR)) {
                init = varDeclaration(false); // 自带分号已消费
            } else if (match(TokenKind::CONST)) {
                init = varDeclaration(true);   // 自带分号已消费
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
        if (!check(TokenKind::RPAREN)) {
            inc = expression();
        }
        consume(TokenKind::RPAREN, "for 后期望 ')'");

        auto body = statement();
        auto s = std::make_unique<ast::ForStmt>(std::move(init), std::move(cond),
                                                 std::move(inc), std::move(body));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    std::unique_ptr<ast::Stmt> switchStatement() {
        auto tok = previous();
        consume(TokenKind::LPAREN, "switch 后期望 '('");
        auto disc = expression();
        consume(TokenKind::RPAREN, "期望 ')' 结束 switch 表达式");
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

    std::unique_ptr<ast::Stmt> returnStatement() {
        auto tok = previous();
        std::unique_ptr<ast::Expr> val;
        if (!check(TokenKind::SEMICOLON) && !isAtEnd()) {
            val = expression();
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
        if (check(TokenKind::IDENTIFIER)) advance();
        consume(TokenKind::LBRACE, "catch 体期望 '{'");
        auto catchB = blockStatement();
        auto s = std::make_unique<ast::TryStmt>(std::move(tryB), std::move(catchB));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    std::unique_ptr<ast::Stmt> consoleStatement() {
        auto tok = previous();
        std::string cmd = tok.text;
        auto s = std::make_unique<ast::ConsoleStmt>(cmd);
        s->line = tok.line; s->column = tok.column;
        // print/read/write/prompt 后可有 '(' 参数列表，也可直接跟表达式
        if (match(TokenKind::LPAREN)) {
            if (!check(TokenKind::RPAREN)) {
                do { s->arguments.push_back(expression()); }
                while (match(TokenKind::COMMA));
            }
            consume(TokenKind::RPAREN, "期望 ')' 结束参数");
        } else if (!check(TokenKind::SEMICOLON) && !isAtEnd()) {
            s->arguments.push_back(expression());
        }
        if (check(TokenKind::SEMICOLON)) advance();
        return s;
    }

    std::unique_ptr<ast::Stmt> expressionStatement() {
        auto tok = peek();
        auto expr = expression();
        if (check(TokenKind::SEMICOLON)) advance();
        auto s = std::make_unique<ast::ExprStmt>(std::move(expr));
        s->line = tok.line; s->column = tok.column;
        return s;
    }

    // ───────────────────────── 表达式（优先级爬升） ─────────────────────────
    // 最低：赋值
    std::unique_ptr<ast::Expr> expression() {
        return assignment();
    }

    std::unique_ptr<ast::Expr> assignment() {
        auto tok = peek();
        auto expr = ternary();

        if (match(TokenKind::ASSIGN)) {
            auto value = assignment();
            return makeAssign(std::move(expr), std::move(value), tok);
        }
        // 2.4 复合赋值降格：x += e -> x = x + e
        if (match(TokenKind::PLUS_ASSIGN)) {
            auto value = assignment();
            return makeCompoundAssign("+", std::move(expr), std::move(value), tok);
        }
        if (match(TokenKind::MINUS_ASSIGN)) {
            auto value = assignment();
            return makeCompoundAssign("-", std::move(expr), std::move(value), tok);
        }
        if (match(TokenKind::STAR_ASSIGN)) {
            auto value = assignment();
            return makeCompoundAssign("*", std::move(expr), std::move(value), tok);
        }
        if (match(TokenKind::SLASH_ASSIGN)) {
            auto value = assignment();
            return makeCompoundAssign("/", std::move(expr), std::move(value), tok);
        }
        return expr;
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

    // 三元 ? :   cond ? then : else
    std::unique_ptr<ast::Expr> ternary() {
        auto cond = orExpr();
        if (match(TokenKind::QUESTION)) {
            auto thenE = assignment();
            consume(TokenKind::COLON, "期望 ':' (三元运算符)");
            auto elseE = assignment();
            auto t = std::make_unique<ast::TernaryExpr>(
                std::move(cond), std::move(thenE), std::move(elseE));
            t->line = previous().line; t->column = previous().column;
            return t;
        }
        return cond;
    }

    std::unique_ptr<ast::Expr> orExpr() {
        auto left = andExpr();
        while (match(TokenKind::OR)) {
            auto right = andExpr();
            auto b = std::make_unique<ast::BinaryExpr>("||", std::move(left), std::move(right));
            b->line = previous().line; b->column = previous().column;
            left = std::move(b);
        }
        return left;
    }

    std::unique_ptr<ast::Expr> andExpr() {
        auto left = equality();
        while (match(TokenKind::AND)) {
            auto right = equality();
            auto b = std::make_unique<ast::BinaryExpr>("&&", std::move(left), std::move(right));
            b->line = previous().line; b->column = previous().column;
            left = std::move(b);
        }
        return left;
    }

    std::unique_ptr<ast::Expr> equality() {
        auto left = comparison();
        while (match(TokenKind::EQ) || match(TokenKind::NE)) {
            std::string op = previous().text;
            auto right = comparison();
            auto b = std::make_unique<ast::BinaryExpr>(op, std::move(left), std::move(right));
            b->line = previous().line; b->column = previous().column;
            left = std::move(b);
        }
        return left;
    }

    std::unique_ptr<ast::Expr> comparison() {
        auto left = term();
        while (match(TokenKind::LT) || match(TokenKind::LE) ||
               match(TokenKind::GT) || match(TokenKind::GE)) {
            std::string op = previous().text;
            auto right = term();
            auto b = std::make_unique<ast::BinaryExpr>(op, std::move(left), std::move(right));
            b->line = previous().line; b->column = previous().column;
            left = std::move(b);
        }
        return left;
    }

    std::unique_ptr<ast::Expr> term() {
        auto left = factor();
        while (match(TokenKind::PLUS) || match(TokenKind::MINUS)) {
            std::string op = previous().text;
            auto right = factor();
            auto b = std::make_unique<ast::BinaryExpr>(op, std::move(left), std::move(right));
            b->line = previous().line; b->column = previous().column;
            left = std::move(b);
        }
        return left;
    }

    std::unique_ptr<ast::Expr> factor() {
        auto left = unary();
        while (match(TokenKind::STAR) || match(TokenKind::SLASH) || match(TokenKind::PERCENT)) {
            std::string op = previous().text;
            auto right = unary();
            auto b = std::make_unique<ast::BinaryExpr>(op, std::move(left), std::move(right));
            b->line = previous().line; b->column = previous().column;
            left = std::move(b);
        }
        return left;
    }

    std::unique_ptr<ast::Expr> unary() {
        if (match(TokenKind::NOT) || match(TokenKind::MINUS)) {
            std::string op = previous().text;
            auto operand = unary();
            auto u = std::make_unique<ast::UnaryExpr>(op, std::move(operand));
            u->line = previous().line; u->column = previous().column;
            return u;
        }
        return call();
    }

    std::unique_ptr<ast::Expr> call() {
        auto expr = primary();
        while (true) {
            if (match(TokenKind::LPAREN)) {
                auto call = std::make_unique<ast::CallExpr>(std::move(expr));
                call->line = previous().line; call->column = previous().column;
                if (!check(TokenKind::RPAREN)) {
                    do { call->arguments.push_back(expression()); }
                    while (match(TokenKind::COMMA));
                }
                consume(TokenKind::RPAREN, "期望 ')' 结束调用参数");
                expr = std::move(call);
            } else if (match(TokenKind::DOT)) {
                std::string member = consume(TokenKind::IDENTIFIER, "期望成员名").text;
                auto m = std::make_unique<ast::MemberExpr>(std::move(expr), member);
                m->line = previous().line; m->column = previous().column;
                expr = std::move(m);
            } else if (match(TokenKind::LBRACKET)) {
                auto idx = expression();
                consume(TokenKind::RBRACKET, "期望 ']' 结束索引");
                auto ix = std::make_unique<ast::IndexExpr>(std::move(expr), std::move(idx));
                ix->line = previous().line; ix->column = previous().column;
                expr = std::move(ix);
            } else {
                break;
            }
        }
        return expr;
    }

    std::unique_ptr<ast::Expr> primary() {
        auto tok = peek();
        if (check(TokenKind::IDENTIFIER) &&
            (peek().text == "size_of" || peek().text == "align_of") &&
            current + 2 < tokens.size() && tokens[current + 1].kind == TokenKind::LT) {
            std::string kw = peek().text;
            std::string ty;
            size_t end = current;
            if (eko_layout::parseLayoutTypeFromTokens(tokens, current, end, ty)) {
                int size = 0, align = 0;
                if (eko_layout::layoutOf(ty, size, align)) {
                    current = end;
                    auto e = std::make_unique<ast::LiteralExpr>(
                        ast::LiteralExpr::Type::INT,
                        std::to_string(kw == "size_of" ? size : align));
                    e->line = tok.line; e->column = tok.column;
                    return e;
                }
            }
            // 未知类型：交给常规解析，由 SemanticAnalyzer 给出可读错误
        }
        // 泛型 struct 构造调用：Box<int>(...) -> CallExpr(VariableExpr("Box<int>"), ...)
        if (check(TokenKind::IDENTIFIER) && current + 1 < tokens.size() &&
            tokens[current + 1].kind == TokenKind::LT) {
            size_t p = current + 2;
            int depth = 1;
            std::string args;
            bool closed = false;
            while (p < tokens.size()) {
                if (tokens[p].kind == TokenKind::LT) depth++;
                else if (tokens[p].kind == TokenKind::GT) {
                    depth--;
                    if (depth == 0) { p++; closed = true; break; }
                }
                args += tokens[p].kind == TokenKind::COMMA ? "," : tokens[p].text;
                p++;
            }
            if (closed && p < tokens.size() && tokens[p].kind == TokenKind::LPAREN) {
                std::string callName = tok.text + "<" + args + ">";
                current = p;
                auto e = std::make_unique<ast::VariableExpr>(callName);
                e->line = tok.line; e->column = tok.column;
                return e;
            }
        }
        if (match(TokenKind::AMPERSAND)) { // 显式借用 &x / &mut x 零开销透传
            if (check(TokenKind::IDENTIFIER) && peek().text == "mut") advance();
            return primary();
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
                do { list->elements.push_back(expression()); }
                while (match(TokenKind::COMMA));
            }
            consume(TokenKind::RBRACKET, "期望 ']' 结束列表");
            return list;
        }
        if (match(TokenKind::LBRACE)) {
            auto map = std::make_unique<ast::MapExpr>();
            map->line = previous().line; map->column = previous().column;
            if (!check(TokenKind::RBRACE)) {
                do {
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
                } while (match(TokenKind::COMMA));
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
