#ifndef SEMANTIC_ANALYZER_HPP
#define SEMANTIC_ANALYZER_HPP

#include "Lexer.hpp"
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

    bool declare(const Symbol& sym) {
        if (findLocal(sym.name)) return false;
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

        pushScope();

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

        // 单继承：跳过 ': Base' / 'extends Base'
        if (pos < tokens.size() &&
            (tokens[pos].kind == TokenKind::COLON ||
             (tokens[pos].kind == TokenKind::IDENTIFIER && tokens[pos].text == "extends"))) {
            pos++;
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) pos++;
        }

        if (pos < tokens.size() && tokens[pos].kind != TokenKind::LBRACE) {
            return pos; // 期望类体，缺失则停止
        }
        pos++; // 消费 '{'

        pushScope();

        while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
            if (tokens[pos].kind == TokenKind::FUNC) {
                pos = analyzeFuncDecl(tokens, pos);
            } else if (tokens[pos].kind == TokenKind::IDENTIFIER && tokens[pos].text == "override") {
                pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::FUNC)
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

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            pos++;
            if (tokens[pos].kind == TokenKind::VAR) {
                pos = analyzeVarDecl(tokens, pos);
            } else {
                pos = analyzeAssignment(tokens, pos);
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
                    pos++;
                }
            }

            TypeKind condType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, condType);
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
                pos++;
            }

            pos = analyzeAssignment(tokens, pos);
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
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
        if (!sym && nameTok.text != "this" && nameTok.text != "self") {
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
                // 内置函数不报未声明错误
                static const std::unordered_set<std::string> builtins = {
                    "len", "has", "append", "make", "panic", "recover",
                    "new", "delete", "cap", "int", "float64", "string", "bool", "this", "self", "print"
                };
                if (builtins.count(tok.text) == 0) {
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
