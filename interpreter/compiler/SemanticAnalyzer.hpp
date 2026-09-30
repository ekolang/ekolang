#ifndef SEMANTIC_ANALYZER_HPP
#define SEMANTIC_ANALYZER_HPP

#include "Lexer.hpp"
#include "../core/Builtins.hpp"
#include <vector>
#include <unordered_map>
#include <string>
#include <memory>
#include <functional>

enum class SymbolKind : uint8_t {
    VARIABLE,
    CONSTANT,
    FUNCTION,
    PARAMETER,
    CLASS,
};

enum class TypeKind : uint8_t {
    UNKNOWN,
    NIL,
    BOOL,
    INT,
    FLOAT,
    STRING,
    ARRAY,
    MAP,
    FUNCTION,
    CLASS,
};

struct Symbol {
    std::string name;
    SymbolKind kind;
    TypeKind type;
    TypeKind returnType; // 7.3 函数返回值类型推断
    int scope_level;
    int line;
    int column;
    // prescan 阶段登记的**占位**符号，见 prescanTopLevel()。真正 analyze 到
    // 这条声明时把类型补上，而不是报「重复声明」—— 占位符是我们自己刚建的，
    // 不是用户的重复声明。
    bool fromPrescan = false;

    Symbol() : kind(SymbolKind::VARIABLE), type(TypeKind::UNKNOWN),
               returnType(TypeKind::UNKNOWN),
               scope_level(0), line(0), column(0) {}
};

struct Scope {
    int level;
    Scope* parent;
    std::unordered_map<std::string, Symbol> symbols;

    Scope(int lvl, Scope* p) : level(lvl), parent(p) {}

    Symbol* find(const std::string& name) {
        auto it = symbols.find(name);
        if (it != symbols.end()) return &it->second;
        if (parent) return parent->find(name);
        return nullptr;
    }

    Symbol* findLocal(const std::string& name) {
        auto it = symbols.find(name);
        return it != symbols.end() ? &it->second : nullptr;
    }

    // 返回 false = 真的重复声明（调用方据此报错）。
    // prescan 建的占位符号不算重复：直接用新符号覆盖它，这样后面真正 analyze
    // 到这条声明时能把推断出的类型补上去，而不是被占位符挡成「已声明」。
    bool declare(const Symbol& sym) {
        if (Symbol* old = findLocal(sym.name)) {
            if (!old->fromPrescan) return false;
        }
        symbols[sym.name] = sym;
        return true;
    }
};

struct SemanticError {
    std::string message;
    int line;
    int column;

    SemanticError(const std::string& msg, int ln, int col)
        : message(msg), line(ln), column(col) {}
};

class SemanticAnalyzer {
public:
    using ErrorCallback = std::function<void(const SemanticError&)>;

private:
    std::vector<std::unique_ptr<Scope>> scopes;
    Scope* current_scope;
    std::vector<SemanticError> errors;
    ErrorCallback error_callback;
    int loop_depth;

    void pushScope() {
        int level = current_scope ? current_scope->level + 1 : 0;
        scopes.push_back(std::unique_ptr<Scope>(new Scope(level, current_scope)));
        current_scope = scopes.back().get();
    }

    void popScope() {
        if (current_scope && current_scope->parent) {
            current_scope = current_scope->parent;
        }
    }

    void addError(const std::string& msg, int line, int column) {
        errors.emplace_back(msg, line, column);
        if (error_callback) {
            error_callback(errors.back());
        }
    }

    TypeKind inferType(const Token& tok) {
        switch (tok.kind) {
            case TokenKind::INT:
        case TokenKind::FLOAT: return TypeKind::FLOAT;
            case TokenKind::STRING: return TypeKind::STRING;
            case TokenKind::TRUE:
            case TokenKind::FALSE: return TypeKind::BOOL;
            case TokenKind::NIL: return TypeKind::NIL;
            default: return TypeKind::UNKNOWN;
        }
    }

    bool isNumeric(TypeKind t) const {
        return t == TypeKind::INT || t == TypeKind::FLOAT;
    }

    bool isCompatible(TypeKind a, TypeKind b) const {
        if (a == TypeKind::UNKNOWN || b == TypeKind::UNKNOWN) return true;
        if (a == b) return true;
        if (isNumeric(a) && isNumeric(b)) return true;
        return false;
    }

    // 7.3 合并多 return 分支的类型（数值互通，未知被吸收，差异则降级 UNKNOWN）
    TypeKind combineType(TypeKind acc, TypeKind t) const {
        if (acc == TypeKind::UNKNOWN) return t;
        if (t == TypeKind::UNKNOWN) return acc;
        if (acc == t) return acc;
        if (isNumeric(acc) && isNumeric(t)) return TypeKind::FLOAT;
        return TypeKind::UNKNOWN;
    }

    // 7.3 扫描函数体，收集所有 return 表达式类型并合并
    TypeKind collectReturnType(const std::vector<Token>& tokens, size_t pos) {
        TypeKind acc = TypeKind::UNKNOWN;
        while (pos < tokens.size()) {
            const Token& t = tokens[pos];
            if (t.kind == TokenKind::FUNC) {
                // 跳过嵌套函数定义，避免误采集其内部 return
                int nest = 1;
                pos++;
                while (pos < tokens.size() && nest > 0) {
                    if (tokens[pos].kind == TokenKind::FUNC) nest++;
                    else if (tokens[pos].kind == TokenKind::LBRACE) nest++;
                    else if (tokens[pos].kind == TokenKind::RBRACE) nest--;
                    pos++;
                }
                continue;
            }
            if (t.kind == TokenKind::RETURN) {
                pos++;
                if (pos < tokens.size() && tokens[pos].kind != TokenKind::SEMICOLON
                    && tokens[pos].kind != TokenKind::RBRACE) {
                    // 仅做返回类型推断，不调用 analyzeExpression（避免对已出作用域的
                    // 标识符做作用域查找而误报 'not declared'）。直接根据首个有效 token 判断类型。
                    TypeKind rt = TypeKind::UNKNOWN;
                    const Token& v = tokens[pos];
                    switch (v.kind) {
                        case TokenKind::INT: rt = TypeKind::INT; break;
                        case TokenKind::FLOAT: rt = TypeKind::FLOAT; break;
                        case TokenKind::STRING: rt = TypeKind::STRING; break;
                        case TokenKind::TRUE: case TokenKind::FALSE: rt = TypeKind::BOOL; break;
                        case TokenKind::NIL: rt = TypeKind::NIL; break;
                        default: rt = TypeKind::UNKNOWN; break;
                    }
                    acc = combineType(acc, rt);
                } else {
                    acc = combineType(acc, TypeKind::NIL);
                }
                continue;
            }
            pos++;
        }
        return acc;
    }

    // 预登记**顶层**的名字，让「函数体引用后面才声明的全局量」能通过。
    //
    // 为什么需要：Compiler::prescanGlobals() 已经这么干了（所以字节码那一侧
    // 本来就能编译这种程序），但语义分析这一侧是顺序遍历 + 作用域查找，
    // 走到函数体时 `top` 还没进全局作用域，于是报
    //     Variable 'top' not declared
    // 同一个程序 native 后端能跑（它自己做了 prescan），VM 却编译不过 ——
    // 这种「后端比参考实现宽松」的分歧方向很糟：用户按 VM 的报错改代码，
    // 结果 native 那边根本不认这套写法。
    //
    // 只登记顶层：函数体内的局部量由 pushScope/declareLocal 管，把它们提到
    // 全局会掩盖真正的「未声明」错误（比如在函数里用只在外层声明过的名字）。
    // 判定「顶层」靠跳声明体 —— 和 Compiler::prescanGlobals 同一套办法。
    void prescanTopLevel(const std::vector<Token>& tokens) {
        const size_t n = tokens.size();
        // 「新语句从这里开始」吗？用于给 var 扫描划边界。
        //
        // 除了关键字形式，还要认**裸赋值** `x := 1` / `x = 1` —— 它以标识符
        // 开头，没有关键字可认。漏了它的话，`var a = 1` 那条扫描会越过
        // `b := 2` 继续往文件末尾走，把 b 漏登记（b 前面是 := 不是逗号，
        // 不满足「声明的名字」那个条件），于是 b 又报「未声明」。
        auto isStmtStart = [&](size_t at) -> bool {
            if (at >= n) return true;
            switch (tokens[at].kind) {
                case TokenKind::VAR: case TokenKind::CONST:
                case TokenKind::FUNC: case TokenKind::CLASS:
                case TokenKind::STRUCT: case TokenKind::INTERFACE:
                case TokenKind::IF: case TokenKind::WHILE:
                case TokenKind::FOR: case TokenKind::RETURN:
                case TokenKind::PRINT: case TokenKind::IMPORT:
                case TokenKind::EXPORT: case TokenKind::BREAK:
                case TokenKind::CONTINUE: case TokenKind::SWITCH:
                case TokenKind::CASE: case TokenKind::DEFAULT:
                case TokenKind::TRY: case TokenKind::CATCH:
                case TokenKind::DEFER: case TokenKind::GO:
                case TokenKind::TYPE: case TokenKind::ELSE:
                case TokenKind::END:
                    return true;
                case TokenKind::IDENTIFIER:
                    return at + 1 < n &&
                           (tokens[at + 1].kind == TokenKind::COLON_ASSIGN ||
                            tokens[at + 1].kind == TokenKind::ASSIGN);
                default:
                    return false;
            }
        };

        // 跳到 tokens[i] 之后**配对**的那个 '}'（i  指向 '{'），返回其下标。
        auto skipBraces = [&](size_t i) -> size_t {
            int depth = 0;
            for (; i < tokens.size(); ++i) {
                if (tokens[i].kind == TokenKind::LBRACE) depth++;
                else if (tokens[i].kind == TokenKind::RBRACE) {
                    if (--depth == 0) return i;
                }
            }
            return tokens.size();
        };
        // 找 tokens[i] 之后第一个不在 ()/[] 里的 '{'（函数/类体的开括号）。
        auto findBodyBrace = [&](size_t i) -> size_t {
            int depth = 0;
            for (; i < tokens.size(); ++i) {
                TokenKind k = tokens[i].kind;
                if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET) depth++;
                else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET) depth--;
                else if (k == TokenKind::LBRACE && depth == 0) return i;
                else if (k == TokenKind::SEMICOLON && depth == 0) return tokens.size();
            }
            return tokens.size();
        };

        size_t i = 0;
        while (i < n) {
            TokenKind k = tokens[i].kind;

            if (k == TokenKind::FUNC || k == TokenKind::CLASS ||
                k == TokenKind::STRUCT || k == TokenKind::INTERFACE) {
                if (i + 1 < n && tokens[i + 1].kind == TokenKind::IDENTIFIER) {
                    Symbol s;
                    s.name = tokens[i + 1].text;
                    s.kind = (k == TokenKind::FUNC) ? SymbolKind::FUNCTION
                                                    : SymbolKind::CLASS;
                    // 类型先留 UNKNOWN：真正 analyze 到这条声明时会补上
                    // （见 Scope::declare 对 fromPrescan 的处理）。
                    s.type = TypeKind::UNKNOWN;
                    s.scope_level = 0;
                    s.line = tokens[i + 1].line;
                    s.column = tokens[i + 1].column;
                    s.fromPrescan = true;
                    if (!current_scope->declare(s)) {
                        // 与 prescanGlobals 一致：真重复的函数名**不在这里报**，
                        // 留给 analyzeFuncDecl 报，它的消息里带行号更有用。
                        Symbol* old = current_scope->findLocal(s.name);
                        if (!old || !old->fromPrescan) continue;
                    }
                }
                size_t body = findBodyBrace(i + 1);
                if (body >= n) break;
                i = skipBraces(body) + 1;
                continue;
            }

            if (k == TokenKind::VAR || k == TokenKind::CONST) {
                // var a = 1, b = 2：一条声明里可能有多个名字。走到本条的
                // SEMICOLON 为止，把 depth==0 的标识符都登记成顶层名。
                size_t j = i + 1;
                int depth = 0;
                while (j < n) {
                    TokenKind kk = tokens[j].kind;
                    if (kk == TokenKind::LBRACE || kk == TokenKind::LPAREN ||
                        kk == TokenKind::LBRACKET) {
                        if (kk == TokenKind::LBRACE) { j = skipBraces(j) + 1; continue; }
                        depth++;
                    } else if (kk == TokenKind::RPAREN || kk == TokenKind::RBRACKET) {
                        depth--;
                    } else if (kk == TokenKind::SEMICOLON && depth == 0) {
                        break;
                    } else if (depth == 0 && isStmtStart(j)) {
                        // 没有分号时（本语言允许省），下一条语句从这里开始。
                        // 不在这里停的话，扫描会一路吃到文件末尾，把后面的
                        // 声明整条吞掉 —— 实测 `var b1 = 10` / `var b2 = 20`
                        // 两行会让 b2 报「未声明」。
                        break;
                    } else if (depth == 0 && kk == TokenKind::IDENTIFIER &&
                               j > i && tokens[j - 1].kind != TokenKind::DOT &&
                               // 跳过 `var` 后紧跟的第一个名字以外的所有标识符：
                               // 初始化式里的名字不是声明。
                               (j == i + 1 || tokens[j - 1].kind == TokenKind::COMMA)) {
                        Symbol s;
                        s.name = tokens[j].text;
                        s.kind = (k == TokenKind::CONST) ? SymbolKind::CONSTANT
                                                          : SymbolKind::VARIABLE;
                        s.type = TypeKind::UNKNOWN;
                        s.scope_level = 0;
                        s.line = tokens[j].line;
                        s.column = tokens[j].column;
                        s.fromPrescan = true;
                        current_scope->declare(s);
                    }
                    j++;
                }
                i = j;
                continue;
            }

            // 顶层裸赋值 `name = ...` / `name := ...` 也是全局声明。
            if (k == TokenKind::IDENTIFIER && i + 1 < n &&
                (tokens[i + 1].kind == TokenKind::COLON_ASSIGN ||
                 tokens[i + 1].kind == TokenKind::ASSIGN)) {
                Symbol s;
                s.name = tokens[i].text;
                s.kind = SymbolKind::VARIABLE;
                s.type = TypeKind::UNKNOWN;
                s.scope_level = 0;
                s.line = tokens[i].line;
                s.column = tokens[i].column;
                s.fromPrescan = true;
                current_scope->declare(s);
                i += 2;
                continue;
            }

            i++;
        }
    }

public:
    SemanticAnalyzer() : current_scope(nullptr), loop_depth(0) {}

    void setErrorCallback(ErrorCallback cb) {
        error_callback = std::move(cb);
    }

    bool analyze(const std::vector<Token>& tokens) {
        scopes.clear();
        errors.clear();
        current_scope = nullptr;
        loop_depth = 0;

        // ---- 预检：try / catch / select 是保留字但没有实现 ----
        //
        // 必须在这里拦，**不能**只靠 Compiler.hpp 的语句分派报错。
        // 原因：isStatementStart()（本文件 230 行）把 TRY/CATCH 列为语句起始，
        // 于是 `catch e { ... }` 里的 `e` 被当成「一条表达式语句」，
        // 紧接着的未声明变量检查先报出
        //     [3:9]: Variable 'e' not declared
        // —— 用户完全看不出「这个语言没有 try/catch」，只以为自己少声明了个变量。
        //
        // 在任何语句分析之前拦下，才能给出真正有用的信息。
        for (size_t i = 0; i < tokens.size(); ++i) {
            const Token& t = tokens[i];
            if (t.kind == TokenKind::SELECT) {
                addError("'select' 尚未实现（它依赖 channel，"
                         "而 channel 的 AST 节点也还不存在）", t.line, t.column);
                return false;
            }
            if (t.kind == TokenKind::TRY || t.kind == TokenKind::CATCH) {
                addError("'try/catch' 不受支持：eko 语言不提供异常捕获，"
                         "请用 error 返回值 + panic/recover", t.line, t.column);
                return false;
            }
        }

        pushScope();

        // 先把顶层名字登记成占位符，让「函数体引用后面才声明的全局量」能解析。
        // 必须在 pushScope() 之后（要写进当前这一层），且在主循环之前。
        prescanTopLevel(tokens);

        // 内建函数声明：len / has 由编译器识别为内建调用
        {
            Symbol lenSym;
            lenSym.name = "len";
            lenSym.kind = SymbolKind::FUNCTION;
            lenSym.type = TypeKind::INT;
            lenSym.scope_level = 0;
            lenSym.line = 0;
            lenSym.column = 0;
            current_scope->declare(lenSym);

            Symbol hasSym;
            hasSym.name = "has";
            hasSym.kind = SymbolKind::FUNCTION;
            hasSym.type = TypeKind::BOOL;
            hasSym.scope_level = 0;
            hasSym.line = 0;
            hasSym.column = 0;
            current_scope->declare(hasSym);
        }

        size_t pos = 0;
        while (pos < tokens.size()) {
            pos = analyzeStatement(tokens, pos);
            if (!errors.empty() && errors.back().message.find("fatal") != std::string::npos) {
                break;
            }
        }

        return errors.empty();
    }

    size_t analyzeStatement(const std::vector<Token>& tokens, size_t pos) {
        if (pos >= tokens.size()) return pos;

        const Token& tok = tokens[pos];

        switch (tok.kind) {
            case TokenKind::VAR:
            case TokenKind::CONST:
                return analyzeVarDecl(tokens, pos);

            case TokenKind::FUNC:
                return analyzeFuncDecl(tokens, pos);

            case TokenKind::CLASS:
                return analyzeClass(tokens, pos);

            case TokenKind::IF:
                return analyzeIf(tokens, pos);

            case TokenKind::WHILE:
                return analyzeWhile(tokens, pos);

            case TokenKind::FOR:
                return analyzeFor(tokens, pos);

            case TokenKind::RETURN:
                return analyzeReturn(tokens, pos);

            case TokenKind::BREAK:
            case TokenKind::CONTINUE:
                return analyzeBreakContinue(tokens, pos);

            case TokenKind::LBRACE:
                return analyzeBlock(tokens, pos);

            case TokenKind::IMPORT: {
                // import "moduleName"; — 在语义分析阶段将模块名注册为全局变量
                size_t p = pos + 1;
                while (p < tokens.size() && tokens[p].kind != TokenKind::SEMICOLON) {
                    if (tokens[p].kind == TokenKind::STRING) {
                        Symbol sym;
                        sym.name = tokens[p].text;
                        sym.kind = SymbolKind::VARIABLE;
                        sym.type = TypeKind::MAP;
                        sym.scope_level = current_scope->level;
                        current_scope->declare(sym);
                    }
                    p++;
                }
                if (p < tokens.size()) p++;
                return p;
            }

            case TokenKind::EXPORT: {
                // export ident; — 跳过
                size_t p = pos + 1;
                while (p < tokens.size() && tokens[p].kind != TokenKind::SEMICOLON) p++;
                if (p < tokens.size()) p++;
                return p;
            }

            case TokenKind::IDENTIFIER:
                // 多返回值解构：a, b := func()
                if (pos + 1 < tokens.size() && tokens[pos + 1].kind == TokenKind::COMMA) {
                    size_t p = pos + 2;
                    while (p < tokens.size() && tokens[p].kind == TokenKind::IDENTIFIER) p++;
                    if (p < tokens.size() && tokens[p].kind == TokenKind::COLON_ASSIGN) {
                        // 声明所有变量
                        for (size_t i = pos; i < p; i += 2) {
                            if (tokens[i].kind == TokenKind::IDENTIFIER) {
                                Symbol sym;
                                sym.name = tokens[i].text;
                                sym.kind = SymbolKind::VARIABLE;
                                sym.scope_level = current_scope->level;
                                sym.line = tokens[i].line;
                                sym.column = tokens[i].column;
                                current_scope->declare(sym);
                            }
                        }
                        // 跳过整个语句到行尾
                        size_t q = p + 1;
                        while (q < tokens.size() && tokens[q].kind != TokenKind::SEMICOLON && tokens[q].kind != TokenKind::END) q++;
                        return q + 1;
                    }
                }
                // Go 风格短变量声明：x := expr
                if (pos + 1 < tokens.size() && tokens[pos + 1].kind == TokenKind::COLON_ASSIGN) {
                    return analyzeShortVarDecl(tokens, pos);
                }
                // 内置函数作为独立语句：close(conn)、write(c, "x")、yield() 等。
                // 这些语句丢弃返回值，形式上却是「函数调用」而不是赋值 ——
                // 若继续走 analyzeAssignment，会去找名为 close/write 的变量，
                // 于是报 "Variable 'close' not declared"。
                // print/input/read/write 等被词法器识别成关键字，走各自的
                // case 分支；这里只处理仍是 IDENTIFIER 的那批内置名。
                if (pos + 1 < tokens.size() &&
                    tokens[pos + 1].kind == TokenKind::LPAREN &&
                    ekoIsBuiltin(tokens[pos].text)) {
                    return analyzeBuiltinCallStatement(tokens, pos);
                }
                return analyzeAssignment(tokens, pos);

            case TokenKind::PRINT:
                return analyzePrint(tokens, pos);

            case TokenKind::SWITCH:
                return analyzeSwitch(tokens, pos);

            case TokenKind::DEFER:
                return analyzeDefer(tokens, pos);

            case TokenKind::STRUCT:
                return analyzeStruct(tokens, pos);

            case TokenKind::TYPE:
                return analyzeType(tokens, pos);

            case TokenKind::INTERFACE:
                return analyzeInterface(tokens, pos);

            case TokenKind::GO:
                return analyzeGo(tokens, pos);

            case TokenKind::CHAN:
                return pos + 1; // 简化：跳过 chan 声明

            case TokenKind::RANGE:
                return pos + 1; // 简化：跳过 range

            default:
                return pos + 1;
        }
    }

    size_t analyzeVarDecl(const std::vector<Token>& tokens, size_t pos) {
        bool isConst = tokens[pos].kind == TokenKind::CONST;
        pos++;

        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::IDENTIFIER) {
            addError("Expected identifier after var/const", tokens[pos].line, tokens[pos].column);
            return pos;
        }

        const Token& nameTok = tokens[pos];
        pos++;

        Symbol sym;
        sym.name = nameTok.text;
        sym.kind = isConst ? SymbolKind::CONSTANT : SymbolKind::VARIABLE;
        sym.scope_level = current_scope->level;
        sym.line = nameTok.line;
        sym.column = nameTok.column;

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::ASSIGN) {
            pos++;
            TypeKind exprType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, exprType);
            sym.type = exprType;
        }

        if (!current_scope->declare(sym)) {
            Symbol* existing = current_scope->findLocal(sym.name);
            addError("Variable '" + sym.name + "' already declared at line " +
                     std::to_string(existing->line), sym.line, sym.column);
        }

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
            pos++;
        }

        return pos;
    }

    // Go 风格短变量声明：x := expr
    size_t analyzeShortVarDecl(const std::vector<Token>& tokens, size_t pos) {
        const Token& nameTok = tokens[pos];
        pos++; // 消费变量名

        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::COLON_ASSIGN) {
            addError("Expected ':='", tokens[pos].line, tokens[pos].column);
            return pos;
        }
        pos++; // 消费 :=

        Symbol sym;
        sym.name = nameTok.text;
        sym.kind = SymbolKind::VARIABLE;
        sym.scope_level = current_scope->level;
        sym.line = nameTok.line;
        sym.column = nameTok.column;

        TypeKind exprType = TypeKind::UNKNOWN;
        pos = analyzeExpression(tokens, pos, exprType);
        sym.type = exprType;

        if (!current_scope->declare(sym)) {
            Symbol* existing = current_scope->findLocal(sym.name);
            addError("Variable '" + sym.name + "' already declared at line " +
                     std::to_string(existing->line), sym.line, sym.column);
        }

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
            pos++;
        }

        return pos;
    }

    size_t analyzeFuncDecl(const std::vector<Token>& tokens, size_t pos) {
        pos++;

        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::IDENTIFIER) {
            addError("Expected function name", tokens[pos].line, tokens[pos].column);
            return pos;
        }

        const Token& nameTok = tokens[pos];
        pos++;

        Symbol funcSym;
        funcSym.name = nameTok.text;
        funcSym.kind = SymbolKind::FUNCTION;
        funcSym.type = TypeKind::FUNCTION;
        funcSym.scope_level = current_scope->level;
        funcSym.line = nameTok.line;
        funcSym.column = nameTok.column;

        if (!current_scope->declare(funcSym)) {
            addError("Function '" + funcSym.name + "' already declared", funcSym.line, funcSym.column);
        }

        pushScope();

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            pos++;
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::RPAREN) {
                if (tokens[pos].kind == TokenKind::IDENTIFIER) {
                    Symbol param;
                    param.name = tokens[pos].text;
                    param.kind = SymbolKind::PARAMETER;
                    param.scope_level = current_scope->level;
                    param.line = tokens[pos].line;
                    param.column = tokens[pos].column;
                    current_scope->declare(param);
                }
                pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) {
                    pos++;
                }
            }
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                pos++;
            }
        }

        size_t bodyStart = pos;
        pos = analyzeBlock(tokens, pos);

        // 7.3 推断函数返回类型，回填到函数符号
        TypeKind rt = collectReturnType(tokens, bodyStart);
        funcSym.returnType = rt;
        if (rt != TypeKind::UNKNOWN) {
            Symbol* fs = current_scope->parent ? current_scope->parent->find(funcSym.name)
                                               : current_scope->find(funcSym.name);
            if (fs) fs->returnType = rt;
        }

        popScope();

        return pos;
    }

    // 7.7 类定义：登记类名符号，类体方法（func）首参 self 进入作用域
    size_t analyzeClass(const std::vector<Token>& tokens, size_t pos) {
        pos++; // 消费 class

        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::IDENTIFIER) {
            addError("Expected class name", tokens[pos].line, tokens[pos].column);
            return pos;
        }

        const Token& nameTok = tokens[pos];
        pos++;

        Symbol classSym;
        classSym.name = nameTok.text;
        classSym.kind = SymbolKind::CLASS;
        classSym.type = TypeKind::CLASS;
        classSym.scope_level = current_scope->level;
        classSym.line = nameTok.line;
        classSym.column = nameTok.column;

        if (!current_scope->declare(classSym)) {
            addError("Class '" + classSym.name + "' already declared", classSym.line, classSym.column);
        }

        if (pos < tokens.size() && tokens[pos].kind != TokenKind::LBRACE) {
            return pos; // 期望类体，缺失则停止
        }
        pos++; // 消费 '{'

        pushScope();

        while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
            if (tokens[pos].kind == TokenKind::FUNC) {
                pos = analyzeFuncDecl(tokens, pos);
            } else {
                pos = analyzeStatement(tokens, pos);
            }
        }
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACE) {
            pos++;
        }

        popScope();

        return pos;
    }

    size_t analyzeIf(const std::vector<Token>& tokens, size_t pos) {
        pos++;

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            pos++;
            TypeKind condType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, condType);
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                pos++;
            }
        }

        pos = analyzeStatement(tokens, pos);

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::ELSE) {
            pos++;
            pos = analyzeStatement(tokens, pos);
        }

        return pos;
    }

    size_t analyzeWhile(const std::vector<Token>& tokens, size_t pos) {
        pos++;

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            pos++;
            TypeKind condType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, condType);
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                pos++;
            }
        }

        loop_depth++;
        pos = analyzeStatement(tokens, pos);
        loop_depth--;

        return pos;
    }

    size_t analyzeFor(const std::vector<Token>& tokens, size_t pos) {
        pos++;

        pushScope();

        // Check for Go-style: for x := range collection { ... }
        // or for k, v := range collection { ... }
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
            size_t peek = pos + 1;
            if (peek < tokens.size() && tokens[peek].kind == TokenKind::COLON_ASSIGN) {
                // for x := range collection { ... }
                size_t afterAssign = peek + 1;
                if (afterAssign < tokens.size() && tokens[afterAssign].kind == TokenKind::RANGE) {
                    Symbol sym;
                    sym.name = tokens[pos].text;
                    sym.kind = SymbolKind::VARIABLE;
                    sym.scope_level = current_scope->level;
                    sym.line = tokens[pos].line;
                    sym.column = tokens[pos].column;
                    current_scope->declare(sym);
                    pos = afterAssign + 1;
                    TypeKind dummy;
                    pos = analyzeExpression(tokens, pos, dummy);
                    loop_depth++;
                    pos = analyzeStatement(tokens, pos);
                    loop_depth--;
                    popScope();
                    return pos;
                }
            } else if (peek < tokens.size() && tokens[peek].kind == TokenKind::COMMA) {
                // for k, v := range collection { ... }
                size_t afterComma = peek + 1;
                if (afterComma < tokens.size() && tokens[afterComma].kind == TokenKind::IDENTIFIER) {
                    size_t afterVar2 = afterComma + 1;
                    if (afterVar2 < tokens.size() && tokens[afterVar2].kind == TokenKind::COLON_ASSIGN) {
                        size_t afterAssign2 = afterVar2 + 1;
                        if (afterAssign2 < tokens.size() && tokens[afterAssign2].kind == TokenKind::RANGE) {
                            Symbol sym1;
                            sym1.name = tokens[pos].text;
                            sym1.kind = SymbolKind::VARIABLE;
                            sym1.scope_level = current_scope->level;
                            sym1.line = tokens[pos].line;
                            sym1.column = tokens[pos].column;
                            current_scope->declare(sym1);
                            Symbol sym2;
                            sym2.name = tokens[afterComma].text;
                            sym2.kind = SymbolKind::VARIABLE;
                            sym2.scope_level = current_scope->level;
                            sym2.line = tokens[afterComma].line;
                            sym2.column = tokens[afterComma].column;
                            current_scope->declare(sym2);
                            pos = afterAssign2 + 1;
                            TypeKind dummy;
                            pos = analyzeExpression(tokens, pos, dummy);
                            loop_depth++;
                            pos = analyzeStatement(tokens, pos);
                            loop_depth--;
                            popScope();
                            return pos;
                        }
                    }
                }
            }
        }

        // 三段式 for：括号可有可无。编译器（Compiler::parseFor）本来就把括号
        // 当作可选处理，这里曾经硬要求 LPAREN，于是无括号写法
        // `for i := 0; i < n; i = i + 1 {` 整条 for 被漏掉，init 里的 i 从未
        // declare，紧接着的条件表达式就报 "Variable 'i' not declared"。
        bool hasParen = (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN);
        if (hasParen) pos++;

        if (pos < tokens.size() && tokens[pos].kind != TokenKind::LBRACE) {
            if (tokens[pos].kind == TokenKind::VAR) {
                pos = analyzeVarDecl(tokens, pos);
            } else if (tokens[pos].kind == TokenKind::IDENTIFIER &&
                       pos + 1 < tokens.size() &&
                       tokens[pos + 1].kind == TokenKind::COLON_ASSIGN) {
                // Go 风格短变量声明：for i := 0; i < n; i = i + 1
                //
                // 曾经直接走 analyzeAssignment，于是 for-init 里的 `i` 从未被
                // declare()，紧接着的条件表达式引用 i 就报
                // "Variable 'i' not declared"（只有 `for (var i = 0; ...)`
                // 那条路能用，因为 analyzeVarDecl 会 declare）。
                pos = analyzeShortVarDecl(tokens, pos);
            } else {
                pos = analyzeAssignment(tokens, pos);
            }
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
                pos++;
            }

            TypeKind condType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, condType);
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
                pos++;
            }

            pos = analyzeAssignment(tokens, pos);
            if (hasParen && pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                pos++;
            }
        }

        loop_depth++;
        pos = analyzeStatement(tokens, pos);
        loop_depth--;

        popScope();

        return pos;
    }

    size_t analyzeReturn(const std::vector<Token>& tokens, size_t pos) {
        pos++;

        if (pos < tokens.size() && tokens[pos].kind != TokenKind::SEMICOLON &&
            tokens[pos].kind != TokenKind::RBRACE) {
            TypeKind retType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, retType);
        }

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
            pos++;
        }

        return pos;
    }

    size_t analyzeBreakContinue(const std::vector<Token>& tokens, size_t pos) {
        if (loop_depth == 0) {
            addError("break/continue outside loop", tokens[pos].line, tokens[pos].column);
        }
        pos++;

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
            pos++;
        }

        return pos;
    }

    size_t analyzeBlock(const std::vector<Token>& tokens, size_t pos) {
        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::LBRACE) {
            return pos;
        }
        pos++;

        pushScope();

        while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
            pos = analyzeStatement(tokens, pos);
        }

        popScope();

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACE) {
            pos++;
        }

        return pos;
    }

    size_t analyzeAssignment(const std::vector<Token>& tokens, size_t pos) {
        const Token& nameTok = tokens[pos];
        pos++;

        // 7.7 目标可以是简单名、成员访问 (obj.x) 或下标 (arr[i] / map["k"])
        // 仅对最左基础名做声明检查；成员名不查、下标表达式需分析
        Symbol* sym = current_scope->find(nameTok.text);
        if (!sym) {
            addError("Variable '" + nameTok.text + "' not declared",
                     nameTok.line, nameTok.column);
        }

        // 跳过成员访问 / 下标后缀
        while (pos < tokens.size()) {
            if (tokens[pos].kind == TokenKind::DOT) {
                pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
                    pos++;
                } else {
                    break;
                }
            } else if (tokens[pos].kind == TokenKind::LBRACKET) {
                pos++;
                TypeKind indexType = TypeKind::UNKNOWN;
                pos = analyzeExpression(tokens, pos, indexType);
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACKET) {
                    pos++;
                }
            } else {
                break;
            }
        }

        // 赋值运算符：= 或复合赋值 (+= -= *= /=)
        if (pos < tokens.size() &&
            (tokens[pos].kind == TokenKind::ASSIGN ||
             tokens[pos].kind == TokenKind::PLUS_ASSIGN ||
             tokens[pos].kind == TokenKind::MINUS_ASSIGN ||
             tokens[pos].kind == TokenKind::STAR_ASSIGN ||
             tokens[pos].kind == TokenKind::SLASH_ASSIGN)) {
            if (!sym) {
                // 已在上面报错
            } else if (sym->kind == SymbolKind::CONSTANT) {
                addError("Cannot assign to constant '" + nameTok.text + "'",
                         nameTok.line, nameTok.column);
            }
            pos++;

            TypeKind exprType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, exprType);
        }

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
            pos++;
        }

        return pos;
    }

    // 把 `name(a, b, c)` 当作表达式语句分析：实参逐个按表达式分析，
    // 返回值丢弃。pos 指向 name 本身。
    size_t analyzeBuiltinCallStatement(const std::vector<Token>& tokens, size_t pos) {
        pos++;   // 消费函数名
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            pos++;   // 消费 '('
            // 空参数列表
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                pos++;
            } else {
                while (pos < tokens.size()) {
                    TypeKind argType = TypeKind::UNKNOWN;
                    pos = analyzeExpression(tokens, pos, argType);
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) {
                        pos++;
                        continue;
                    }
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                        pos++;
                    }
                    break;
                }
            }
        }
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
            pos++;
        }
        return pos;
    }

    size_t analyzePrint(const std::vector<Token>& tokens, size_t pos) {
        pos++;

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            pos++;
            TypeKind exprType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, exprType);
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                pos++;
            }
        }

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
            pos++;
        }

        return pos;
    }

    size_t analyzeExpression(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        pos = analyzeOrExpr(tokens, pos, type);
        return pos;
    }

    size_t analyzeOrExpr(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        pos = analyzeAndExpr(tokens, pos, type);

        while (pos < tokens.size() && tokens[pos].kind == TokenKind::OR) {
            pos++;
            TypeKind rightType = TypeKind::UNKNOWN;
            pos = analyzeAndExpr(tokens, pos, rightType);
            type = TypeKind::BOOL;
        }

        return pos;
    }

    size_t analyzeAndExpr(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        pos = analyzeEqualityExpr(tokens, pos, type);

        while (pos < tokens.size() && tokens[pos].kind == TokenKind::AND) {
            pos++;
            TypeKind rightType = TypeKind::UNKNOWN;
            pos = analyzeEqualityExpr(tokens, pos, rightType);
            type = TypeKind::BOOL;
        }

        return pos;
    }

    size_t analyzeEqualityExpr(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        pos = analyzeComparisonExpr(tokens, pos, type);

        while (pos < tokens.size() &&
               (tokens[pos].kind == TokenKind::EQ || tokens[pos].kind == TokenKind::NE)) {
            pos++;
            TypeKind rightType = TypeKind::UNKNOWN;
            pos = analyzeComparisonExpr(tokens, pos, rightType);
            type = TypeKind::BOOL;
        }

        return pos;
    }

    size_t analyzeComparisonExpr(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        pos = analyzeAddExpr(tokens, pos, type);

        while (pos < tokens.size() &&
               (tokens[pos].kind == TokenKind::LT || tokens[pos].kind == TokenKind::LE ||
                tokens[pos].kind == TokenKind::GT || tokens[pos].kind == TokenKind::GE)) {
            pos++;
            TypeKind rightType = TypeKind::UNKNOWN;
            pos = analyzeAddExpr(tokens, pos, rightType);
            type = TypeKind::BOOL;
        }

        return pos;
    }

    size_t analyzeAddExpr(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        pos = analyzeMulExpr(tokens, pos, type);

        while (pos < tokens.size() &&
               (tokens[pos].kind == TokenKind::PLUS || tokens[pos].kind == TokenKind::MINUS)) {
            pos++;
            TypeKind rightType = TypeKind::UNKNOWN;
            pos = analyzeMulExpr(tokens, pos, rightType);
            if (isNumeric(type) && isNumeric(rightType)) {
                type = TypeKind::FLOAT;
            } else {
                type = TypeKind::UNKNOWN;
            }
        }

        return pos;
    }

    size_t analyzeMulExpr(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        pos = analyzeUnaryExpr(tokens, pos, type);

        while (pos < tokens.size() &&
               (tokens[pos].kind == TokenKind::STAR ||
                tokens[pos].kind == TokenKind::SLASH ||
                tokens[pos].kind == TokenKind::PERCENT)) {
            pos++;
            TypeKind rightType = TypeKind::UNKNOWN;
            pos = analyzeUnaryExpr(tokens, pos, rightType);
            if (isNumeric(type) && isNumeric(rightType)) {
                type = TypeKind::FLOAT;
            } else {
                type = TypeKind::UNKNOWN;
            }
        }

        return pos;
    }

    size_t analyzeUnaryExpr(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        if (pos < tokens.size() &&
            (tokens[pos].kind == TokenKind::NOT ||
             tokens[pos].kind == TokenKind::MINUS)) {
            pos++;
            pos = analyzeUnaryExpr(tokens, pos, type);
            if (tokens[pos - 1].kind == TokenKind::NOT) {
                type = TypeKind::BOOL;
            }
        } else {
            pos = analyzePrimaryExpr(tokens, pos, type);
        }

        return pos;
    }

    size_t analyzePrimaryExpr(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        if (pos >= tokens.size()) return pos;

        const Token& tok = tokens[pos];

        switch (tok.kind) {
            case TokenKind::INT:
                type = TypeKind::INT;
                pos++;
                break;

            case TokenKind::FLOAT:
                type = TypeKind::FLOAT;
                pos++;
                break;

            case TokenKind::STRING:
                type = TypeKind::STRING;
                pos++;
                break;

            case TokenKind::TRUE:
            case TokenKind::FALSE:
                type = TypeKind::BOOL;
                pos++;
                break;

            case TokenKind::LBRACKET: { // 7.3 数组字面量 → 推断为 ARRAY
                pos++;
                while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACKET) {
                    TypeKind elemType = TypeKind::UNKNOWN;
                    pos = analyzeExpression(tokens, pos, elemType);
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) {
                        pos++;
                    }
                }
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACKET) {
                    pos++;
                }
                type = TypeKind::ARRAY;
                break;
            }

            case TokenKind::LBRACE: { // 7.7 映射字面量 {"k": v, ...} → MAP
                pos++;
                while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
                    // 键：字符串字面量
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::STRING) {
                        pos++;
                    }
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::COLON) {
                        pos++;
                    }
                    TypeKind valType = TypeKind::UNKNOWN;
                    pos = analyzeExpression(tokens, pos, valType);
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) {
                        pos++;
                    }
                }
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACE) {
                    pos++;
                }
                type = TypeKind::MAP;
                break;
            }

            case TokenKind::NIL:
                type = TypeKind::NIL;
                pos++;
                break;

            case TokenKind::IDENTIFIER: {
                // 内置函数不报未声明错误。判定复用 core/Builtins.hpp 的唯一清单，
                // 保证「编译器认为是内置」与「语义分析认为已声明」永远一致。
                if (!ekoIsBuiltin(tok.text)) {
                    Symbol* sym = current_scope->find(tok.text);
                    if (!sym) {
                        addError("Variable '" + tok.text + "' not declared", tok.line, tok.column);
                    } else {
                        type = sym->type;
                    }
                }
                pos++;
                break;
            }

            case TokenKind::LPAREN:
                pos++;
                pos = analyzeExpression(tokens, pos, type);
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                    pos++;
                }
                break;

            default:
                pos++;
                break;
        }

        while (pos < tokens.size() &&
               (tokens[pos].kind == TokenKind::LPAREN ||
                tokens[pos].kind == TokenKind::DOT ||
                tokens[pos].kind == TokenKind::LBRACKET)) {
            if (tokens[pos].kind == TokenKind::LPAREN) {
                pos++;
                while (pos < tokens.size() && tokens[pos].kind != TokenKind::RPAREN) {
                    TypeKind argType = TypeKind::UNKNOWN;
                    pos = analyzeExpression(tokens, pos, argType);
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) {
                        pos++;
                    }
                }
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                    pos++;
                }
                type = TypeKind::UNKNOWN;
            } else if (tokens[pos].kind == TokenKind::DOT) {
                pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
                    pos++;
                }
                type = TypeKind::UNKNOWN;
            } else if (tokens[pos].kind == TokenKind::LBRACKET) {
                pos++;
                TypeKind indexType = TypeKind::UNKNOWN;
                pos = analyzeExpression(tokens, pos, indexType);
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACKET) {
                    pos++;
                }
                type = TypeKind::UNKNOWN;
            }
        }

        return pos;
    }

    // Go 风格 switch 语句分析
    size_t analyzeSwitch(const std::vector<Token>& tokens, size_t pos) {
        pos++; // 消费 switch

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            pos++;
            TypeKind condType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, condType);
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                pos++;
            }
        }

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LBRACE) {
            pos++;
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
                if (tokens[pos].kind == TokenKind::CASE) {
                    pos++;
                    TypeKind caseType = TypeKind::UNKNOWN;
                    pos = analyzeExpression(tokens, pos, caseType);
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::COLON) {
                        pos++;
                    }
                    while (pos < tokens.size() && tokens[pos].kind != TokenKind::CASE &&
                           tokens[pos].kind != TokenKind::DEFAULT && tokens[pos].kind != TokenKind::RBRACE) {
                        pos = analyzeStatement(tokens, pos);
                    }
                } else if (tokens[pos].kind == TokenKind::DEFAULT) {
                    pos++;
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::COLON) {
                        pos++;
                    }
                    while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
                        pos = analyzeStatement(tokens, pos);
                    }
                } else {
                    pos++;
                }
            }
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACE) {
                pos++;
            }
        }
        return pos;
    }

    // Go 风格 defer 语句分析
    size_t analyzeDefer(const std::vector<Token>& tokens, size_t pos) {
        pos++; // 消费 defer
        if (pos < tokens.size()) {
            pos = analyzeStatement(tokens, pos);
        }
        return pos;
    }

    // Go 风格 struct 定义分析
    size_t analyzeStruct(const std::vector<Token>& tokens, size_t pos) {
        pos++; // 消费 struct
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
            Symbol classSym;
            classSym.name = tokens[pos].text;
            classSym.kind = SymbolKind::CLASS;
            classSym.type = TypeKind::CLASS;
            classSym.scope_level = current_scope->level;
            classSym.line = tokens[pos].line;
            classSym.column = tokens[pos].column;
            current_scope->declare(classSym);
            pos++;
        }
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LBRACE) {
            pos++;
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
                pos++;
            }
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACE) {
                pos++;
            }
        }
        return pos;
    }

    // Go 风格 type 定义分析
    size_t analyzeType(const std::vector<Token>& tokens, size_t pos) {
        pos++; // 消费 type
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
            pos++;
        }
        // 跳过类型定义
        while (pos < tokens.size() && tokens[pos].kind != TokenKind::SEMICOLON &&
               tokens[pos].kind != TokenKind::RBRACE) {
            pos++;
        }
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
            pos++;
        }
        return pos;
    }

    // Go 风格 interface 定义分析
    size_t analyzeInterface(const std::vector<Token>& tokens, size_t pos) {
        pos++; // 消费 interface
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
            pos++;
        }
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LBRACE) {
            pos++;
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
                pos++;
            }
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACE) {
                pos++;
            }
        }
        return pos;
    }

    // Go 风格 go 语句分析
    size_t analyzeGo(const std::vector<Token>& tokens, size_t pos) {
        pos++; // 消费 go
        if (pos < tokens.size()) {
            pos = analyzeStatement(tokens, pos);
        }
        return pos;
    }

    const std::vector<SemanticError>& getErrors() const { return errors; }
    bool hasErrors() const { return !errors.empty(); }
};

#endif
