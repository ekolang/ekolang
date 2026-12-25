#ifndef SEMANTIC_ANALYZER_HPP
#define SEMANTIC_ANALYZER_HPP

#include "Lexer.hpp"
#include <vector>
#include <map>
#include <set>
#include <unordered_map>
#include <string>
#include <memory>
#include <functional>
#include <algorithm>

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
    ANY, // 逃生舱：显式动态类型，不向静态类型隐式流动
};

struct Symbol {
    std::string name;
    SymbolKind kind;
    TypeKind type;
    TypeKind returnType; // 7.3 函数返回值类型推断
    int scope_level;
    int line;
    int column;
    bool explicitType = false;                 // 是否来自源码类型标注
    std::string className;                     // CLASS 类型名
    std::vector<TypeKind> paramTypes;          // 形参标注类型（UNKNOWN 表示未标注）
    std::vector<std::string> paramClassNames;  // 形参类名
    std::vector<bool> paramIsOwn;              // own 独占形参（P4.2）
    std::vector<bool> paramIsBorrow;           // 借用形参（P4.2 / P5）
    std::vector<bool> paramIsBorrowMut;        // mut 借用形参（P5）
    std::vector<std::string> paramLifetimes;   // 形参生命周期标注（P5）
    std::set<std::string> funcLifetimes;       // 函数生命周期参数（P5）
    TypeKind declaredReturn = TypeKind::UNKNOWN; // 函数声明返回类型
    std::string returnClassName;
    bool isOwn = false;       // 独占所有权（P4.2）
    bool isMoved = false;     // 已通过 move 转移（P4.2）
    bool isBorrowMut = false; // mut 可变借用形参（P4.2）
    bool isWeak = false;      // weak 弱引用字段（P4.3）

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
    TypeKind currentReturnType = TypeKind::UNKNOWN;
    std::string currentReturnClass;
    bool hasCurrentReturn = false;
    // P3 类强签名校验：继承链与方法签名表
    struct MethodSig {
        std::vector<TypeKind> paramTypes;
        std::vector<std::string> paramClassNames;
        TypeKind retType = TypeKind::UNKNOWN;
        std::string retClassName;
    };
    std::map<std::string, std::string> classBaseNames;
    std::map<std::string, std::map<std::string, MethodSig>> classMethodSigs;
    struct FieldSig {
        TypeKind type = TypeKind::UNKNOWN;
        std::string className;
        bool isConst = false;
        bool isWeak = false;
    };
    std::map<std::string, std::map<std::string, FieldSig>> classFieldSigs;
    std::string currentClassName;
    std::set<std::string> structNames;   // struct 值类型名（P5）
    std::set<std::string> ownStructs;    // 含 own 字段的 struct，须显式 move
    std::map<std::string, std::vector<std::string>> structFieldOrder;
    std::set<std::string> genericFuncs;  // 泛型函数名（调用点单态化）
    std::set<std::string> genericStructTemplates; // 泛型 struct 模板名
    std::map<std::string, std::vector<std::string>> genericStructTypeParams; // 模板 -> 类型参数

    // P5 借用状态机：显式 &x / &mut x 为词法作用域借用，隐式调用借用仅存活于该次调用
    struct BorrowRecord {
        std::string name;
        bool isMut;
        int scopeLevel; // -1 表示调用期临时借用
    };
    std::vector<BorrowRecord> activeBorrows;
    static const int TEMP_BORROW_SCOPE = -1;
    std::string lastBorrowName;   // 最近一次显式 &x / &mut x 的目标
    bool lastBorrowIsMut = false;
    bool inBorrowExpr = false;    // 正在分析借用目标，交由 checkBorrowCreate 统一报错

    int borrowCount(const std::string& name, bool isMut) const {
        int n = 0;
        for (const auto& b : activeBorrows)
            if (b.name == name && b.isMut == isMut) n++;
        return n;
    }
    void addBorrow(const std::string& name, bool isMut, int scopeLevel) {
        activeBorrows.push_back({name, isMut, scopeLevel});
    }
    void releaseBorrowsAt(int scopeLevel) {
        std::vector<BorrowRecord> kept;
        for (const auto& b : activeBorrows)
            if (b.scopeLevel != scopeLevel) kept.push_back(b);
        activeBorrows.swap(kept);
    }
    // 借用冲突检查；返回是否有冲突（已负责报错）
    bool checkBorrowCreate(const std::string& name, bool isMut,
                           const Token& tok) {
        Symbol* s = current_scope ? current_scope->find(name) : nullptr;
        if (!s) return false;
        if (s->isMoved) {
            addError("Use of moved value '" + name + "'", tok.line, tok.column);
            return true;
        }
        if (isMut) {
            if (s->kind == SymbolKind::CONSTANT) {
                addError("Cannot mutably borrow constant '" + name + "'", tok.line, tok.column);
                return true;
            }
            if (borrowCount(name, false) > 0 || borrowCount(name, true) > 0) {
                addError("Cannot borrow '" + name +
                         "' as mutable: already borrowed", tok.line, tok.column);
                return true;
            }
        } else if (borrowCount(name, true) > 0) {
            addError("Cannot borrow '" + name +
                     "' as immutable: mutably borrowed", tok.line, tok.column);
            return true;
        }
        return false;
    }
    void checkBorrowUse(const std::string& name, const Token& tok) {
        if (borrowCount(name, true) > 0)
            addError("Cannot use '" + name + "' while mutably borrowed",
                     tok.line, tok.column);
    }
    void checkBorrowWrite(const std::string& name, const Token& tok) {
        if (!activeBorrows.empty())
            for (const auto& b : activeBorrows)
                if (b.name == name) {
                    addError("Cannot write to '" + name + "' while borrowed",
                             tok.line, tok.column);
                    return;
                }
    }

    std::string classOfSymbol(const std::string& name) const {
        if (name == "self" || name == "this") return currentClassName;
        Symbol* s = current_scope ? current_scope->find(name) : nullptr;
        if (s && s->type == TypeKind::CLASS) return s->className;
        return "";
    }
    const FieldSig* findClassField(const std::string& cls, const std::string& field) const {
        std::string cur = cls;
        for (int guard = 0; !cur.empty() && guard < 64; ++guard) {
            auto it = classFieldSigs.find(cur);
            if (it != classFieldSigs.end()) {
                auto fit = it->second.find(field);
                if (fit != it->second.end()) return &fit->second;
            }
            auto bit = classBaseNames.find(cur);
            cur = bit == classBaseNames.end() ? "" : bit->second;
        }
        return nullptr;
    }

    static bool sigTypeCompatible(TypeKind base, TypeKind derived,
                                  const std::string& baseCls, const std::string& derivedCls) {
        if (base == TypeKind::UNKNOWN || derived == TypeKind::UNKNOWN) return true;
        if (base == derived && baseCls == derivedCls) return true;
        if (base == TypeKind::ANY || derived == TypeKind::ANY) return true;
        return false;
    }

    void pushScope() {
        int level = current_scope ? current_scope->level + 1 : 0;
        scopes.push_back(std::unique_ptr<Scope>(new Scope(level, current_scope)));
        current_scope = scopes.back().get();
    }

    void popScope() {
        if (current_scope && current_scope->parent) {
            releaseBorrowsAt(current_scope->level);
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

    static const char* typeName(TypeKind t) {
        switch (t) {
            case TypeKind::NIL: return "nil";
            case TypeKind::BOOL: return "bool";
            case TypeKind::INT: return "int";
            case TypeKind::FLOAT: return "float";
            case TypeKind::STRING: return "str";
            case TypeKind::ARRAY: return "array";
            case TypeKind::MAP: return "map";
            case TypeKind::FUNCTION: return "func";
            case TypeKind::CLASS: return "class";
            case TypeKind::ANY: return "any";
            default: return "unknown";
        }
    }

    // 静态类型兼容：UNKNOWN 为存量未标注代码（渐进迁移）；ANY 只进不出，保证静态代码不降级
    bool isCompatible(TypeKind target, TypeKind src,
                      const std::string& targetCls = "", const std::string& srcCls = "") const {
        if (target == TypeKind::ANY || target == TypeKind::UNKNOWN ||
            src == TypeKind::UNKNOWN) return true;
        if (src == TypeKind::ANY) return false;
        if (target == TypeKind::CLASS && src == TypeKind::CLASS) {
            if (!targetCls.empty() && !srcCls.empty() && targetCls != srcCls) {
                return false; // 继承链向上兼容留待 P3
            }
            return true;
        }
        if (target == src) return true;
        return target == TypeKind::FLOAT && src == TypeKind::INT;
    }

    // 泛型容器形参占位（List<T> / Array<T,N>），T/U 为当前函数声明的类型参数
    bool isGenericContainerPlaceholder(const std::string& tyName) const {
        auto lt = tyName.find('<');
        auto gt = tyName.rfind('>');
        if (lt == std::string::npos || gt == std::string::npos || gt <= lt) return false;
        std::string kind = tyName.substr(0, lt);
        if (kind != "List" && kind != "Array") return false;
        std::string inner = tyName.substr(lt + 1, gt - lt - 1);
        auto comma = inner.find(',');
        std::string elem = comma == std::string::npos ? inner : inner.substr(0, comma);
        if (!current_scope) return false;
        auto* sym = current_scope->find(elem);
        return sym && sym->kind == SymbolKind::CLASS && sym->type == TypeKind::UNKNOWN;
    }

    // 解析 ': Type' 标注；支持 P5 借用引用 '&'a [mut] Type'
    bool parseType(const std::vector<Token>& tokens, size_t& pos,
                   TypeKind& ty, std::string& cls,
                   std::string* lifeOut = nullptr, bool* refMutOut = nullptr) {
        ty = TypeKind::UNKNOWN;
        cls.clear();
        if (lifeOut) lifeOut->clear();
        if (refMutOut) *refMutOut = false;
        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::COLON) return false;
        size_t p = pos + 1;
        if (p < tokens.size() && tokens[p].kind == TokenKind::AMPERSAND) {
            p++;
            if (p < tokens.size() && tokens[p].kind == TokenKind::LIFETIME) {
                if (lifeOut) *lifeOut = tokens[p].text;
                p++;
            }
            if (p < tokens.size() && tokens[p].kind == TokenKind::IDENTIFIER &&
                tokens[p].text == "mut") {
                if (refMutOut) *refMutOut = true;
                p++;
            }
        }
        if (p >= tokens.size() || tokens[p].kind != TokenKind::IDENTIFIER) {
            addError("Expected type name after ':'", tokens[p < tokens.size() ? p : pos].line,
                     tokens[p < tokens.size() ? p : pos].column);
            pos = p;
            return true;
        }
        const Token& tt = tokens[p];
        pos = p + 1;
        std::string tyName = tt.text;
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LT) {
            pos++;
            tyName += "<";
            int depth = 1;
            while (pos < tokens.size() && depth > 0 && tokens[pos].kind != TokenKind::END) {
                if (tokens[pos].kind == TokenKind::LT) depth++;
                else if (tokens[pos].kind == TokenKind::GT) depth--;
                if (depth == 0) { pos++; tyName += ">"; break; }
                tyName += tokens[pos].text;
                pos++;
            }
        }
        if (tt.text == "int") ty = TypeKind::INT;
        else if (tt.text == "float") ty = TypeKind::FLOAT;
        else if (tt.text == "bool") ty = TypeKind::BOOL;
        else if (tt.text == "str" || tt.text == "string") ty = TypeKind::STRING;
        else if (tt.text == "any") ty = TypeKind::ANY;
        else if (eko_layout::parseContainer(tyName).valid) { ty = TypeKind::ARRAY; cls = tyName; }
        else if (isGenericContainerPlaceholder(tyName)) {
            ty = TypeKind::UNKNOWN; // 泛型容器形参占位，单态化实例校验
            cls.clear();
        }
        else if (genericStructTemplates.count(tt.text) && tyName.find('<') != std::string::npos) {
            ty = TypeKind::UNKNOWN; // 泛型 struct 单态化实例，编译期布局校验
            cls = tyName;
        }
        else if (current_scope && current_scope->find(tt.text) &&
                 current_scope->find(tt.text)->kind == SymbolKind::CLASS) {
            if (current_scope->find(tt.text)->type == TypeKind::UNKNOWN) {
                ty = TypeKind::UNKNOWN; // 泛型类型参数占位，单态化实例校验
                auto git = genericStructTypeParams.find(currentClassName);
                cls = (git != genericStructTypeParams.end() &&
                       std::find(git->second.begin(), git->second.end(), tt.text) != git->second.end())
                      ? tt.text : "";
            } else {
                ty = TypeKind::CLASS;
                cls = tt.text;
            }
        } else {
            addError("Unknown type '" + tyName + "'", tt.line, tt.column);
        }
        return true;
    }

    static std::string typeLabel(TypeKind ty, const std::string& cls) {
        return eko_layout::parseContainer(cls).valid ? cls : std::string(typeName(ty));
    }

    // 容器标注精确匹配；非容器（含未标注 UNKNOWN）不在此处拦截，保持渐进迁移
    bool containerCompatible(const std::string& target, const std::string& src) const {
        if (!eko_layout::parseContainer(target).valid || !eko_layout::parseContainer(src).valid)
            return true;
        return target == src;
    }

    // struct 值拷贝契约：含 own 字段时必须显式 move
    void checkStructCopy(const std::vector<Token>& tokens, size_t exprPos,
                         const std::string& targetStruct, int line, int col) {
        std::string baseTarget = targetStruct.substr(0, targetStruct.find('<'));
        if (baseTarget.empty() || !ownStructs.count(baseTarget)) return;
        if (exprPos < tokens.size() && tokens[exprPos].kind == TokenKind::IDENTIFIER) {
            const std::string& name = tokens[exprPos].text;
            std::string baseName = name.substr(0, name.find('<'));
            if (name == "move" || structNames.count(name) || structNames.count(baseName)) return;
            Symbol* s = current_scope ? current_scope->find(name) : nullptr;
            if (s && s->className == targetStruct) {
                addError("struct '" + targetStruct + "' contains own fields; use move(...)",
                         line, col);
            }
        }
    }

    // 从表达式起始 token 粗判其容器标注（字面量或已标注变量）
    std::string exprContainerType(const std::vector<Token>& tokens, size_t pos,
                                  const std::string& expected = "") const {
        if (pos >= tokens.size()) return "";
        if (tokens[pos].kind == TokenKind::LBRACKET) {
            pos++;
            std::string elem;
            int count = 0;
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACKET) {
                if (tokens[pos].kind == TokenKind::COMMA) { pos++; continue; }
                std::string t;
                if (tokens[pos].kind == TokenKind::INT) t = "int";
                else if (tokens[pos].kind == TokenKind::FLOAT) t = "float";
                else if (tokens[pos].kind == TokenKind::TRUE || tokens[pos].kind == TokenKind::FALSE) t = "bool";
                else return "";
                if (elem.empty()) elem = t;
                else if (elem != t) return "";
                count++;
                pos++;
            }
            if (elem.empty()) return expected;
            auto ec = eko_layout::parseContainer(expected);
            if (ec.valid && ec.kind == "Array" && ec.elem == elem && count == ec.length)
                return expected;
            return "List<" + elem + ">";
        }
        if (tokens[pos].kind == TokenKind::IDENTIFIER && current_scope) {
            Symbol* s = current_scope->find(tokens[pos].text);
            if (s && eko_layout::parseContainer(s->className).valid) return s->className;
        }
        return "";
    }

    // 从表达式起始位置粗判其类名（用于 var p: Point = Point(); 这类构造赋值）
    std::string exprClassName(const std::vector<Token>& tokens, size_t pos) const {
        if (pos + 2 < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER &&
            tokens[pos + 1].kind == TokenKind::LPAREN && tokens[pos + 2].kind == TokenKind::RPAREN &&
            current_scope) {
            Symbol* s = current_scope->find(tokens[pos].text);
            if (s && s->kind == SymbolKind::CLASS) return s->name;
        }
        return "";
    }

    // 7.3 合并多 return 分支的类型（数值互通，未知被吸收，差异则降级 UNKNOWN）
    TypeKind combineType(TypeKind acc, TypeKind t) const {
        if (acc == TypeKind::UNKNOWN) return t;
        if (t == TypeKind::UNKNOWN) return acc;
        if (acc == t) return acc;
        if (isNumeric(acc) && isNumeric(t))
            return (acc == TypeKind::INT && t == TypeKind::INT) ? TypeKind::INT : TypeKind::FLOAT;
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
        structNames.clear();
        ownStructs.clear();
        structFieldOrder.clear();
        genericFuncs.clear();
        genericStructTemplates.clear();
        genericStructTypeParams.clear();
        eko_layout::genericStructTemplates().clear();
        eko_layout::structNativeNames().clear();
        eko_layout::structTypes().clear();
        eko_layout::structLayouts().clear();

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
            Symbol appendSym;
            appendSym.name = "append";
            appendSym.kind = SymbolKind::FUNCTION;
            appendSym.type = TypeKind::UNKNOWN;
            appendSym.scope_level = 0;
            appendSym.line = 0;
            appendSym.column = 0;
            current_scope->declare(appendSym);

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
                if ((tok.text == "own" || tok.text == "weak") && pos + 1 < tokens.size() &&
                    tokens[pos + 1].kind == TokenKind::IDENTIFIER) {
                    if (tok.text == "weak" && currentClassName.empty())
                        addError("'weak' is only allowed on class fields", tok.line, tok.column);
                    return analyzeVarDecl(tokens, pos);
                }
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
                return analyzeClass(tokens, pos);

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
        bool isOwn = tokens[pos].kind == TokenKind::IDENTIFIER && tokens[pos].text == "own";
        bool isWeak = tokens[pos].kind == TokenKind::IDENTIFIER && tokens[pos].text == "weak";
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
        sym.isOwn = isOwn;
        sym.isWeak = isWeak;
        sym.scope_level = current_scope->level;
        sym.line = nameTok.line;
        sym.column = nameTok.column;
        sym.explicitType = parseType(tokens, pos, sym.type, sym.className);
        if (isWeak && sym.explicitType &&
            sym.type != TypeKind::CLASS && sym.type != TypeKind::ARRAY &&
            sym.type != TypeKind::MAP)
            addError("'weak' requires a reference type (class or container)",
                     nameTok.line, nameTok.column);

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::ASSIGN) {
            pos++;
            size_t initPos = pos;
            TypeKind exprType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, exprType);
            if (!sym.explicitType) {
                sym.type = exprType;
            } else if (!isCompatible(sym.type, exprType, sym.className,
                                     exprClassName(tokens, initPos)) ||
                       !containerCompatible(sym.className, exprContainerType(tokens, initPos, sym.className))) {
                addError("Type mismatch: cannot assign '" +
                         typeLabel(exprType, exprContainerType(tokens, initPos, sym.className)) +
                         "' to '" + typeLabel(sym.type, sym.className) + "' variable '" +
                         sym.name + "'", nameTok.line, nameTok.column);
            }
            if (isOwn && tokens[initPos].kind == TokenKind::IDENTIFIER) {
                Symbol* srcSym = current_scope->find(tokens[initPos].text);
                if (srcSym && srcSym->isOwn && !srcSym->isMoved)
                    addError("Cannot copy own value '" + srcSym->name + "'; use move(" +
                             srcSym->name + ")", nameTok.line, nameTok.column);
            }
            checkStructCopy(tokens, initPos, sym.className, nameTok.line, nameTok.column);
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

        std::set<std::string> declaredLifetimes;
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LT) {
            pos++;
            bool hasTypeParam = false;
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::GT &&
                   tokens[pos].kind != TokenKind::LPAREN) {
                if (tokens[pos].kind == TokenKind::LIFETIME) {
                    if (!declaredLifetimes.insert(tokens[pos].text).second)
                        addError("Duplicate lifetime parameter '" + tokens[pos].text + "'",
                                 tokens[pos].line, tokens[pos].column);
                } else if (tokens[pos].kind == TokenKind::IDENTIFIER) {
                    hasTypeParam = true;
                    Symbol tp;
                    tp.name = tokens[pos].text;
                    tp.kind = SymbolKind::CLASS;
                    tp.type = TypeKind::UNKNOWN;
                    tp.className = tokens[pos].text;
                    tp.scope_level = current_scope->level;
                    tp.line = tokens[pos].line;
                    tp.column = tokens[pos].column;
                    current_scope->declare(tp);
                }
                pos++;
            }
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::GT) pos++;
            if (hasTypeParam) genericFuncs.insert(nameTok.text);
        }

        std::vector<TypeKind> paramTypes;
        std::vector<std::string> paramClassNames;
        std::vector<bool> paramIsOwn, paramIsBorrow, paramIsBorrowMut;
        std::vector<std::string> paramLifetimes;
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            pos++;
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::RPAREN) {
                bool paramIsConst = tokens[pos].kind == TokenKind::CONST;
                bool pOwn = tokens[pos].kind == TokenKind::IDENTIFIER &&
                            tokens[pos].text == "own";
                bool paramIsMut = tokens[pos].kind == TokenKind::IDENTIFIER &&
                                  tokens[pos].text == "mut";
                if (paramIsConst || pOwn || paramIsMut) pos++;
                if (tokens[pos].kind == TokenKind::IDENTIFIER) {
                    Symbol param;
                    param.name = tokens[pos].text;
                    param.kind = paramIsConst ? SymbolKind::CONSTANT : SymbolKind::PARAMETER;
                    param.isOwn = pOwn;
                    param.isBorrowMut = paramIsMut;
                    param.scope_level = current_scope->level;
                    param.line = tokens[pos].line;
                    param.column = tokens[pos].column;
                    pos++;
                    std::string pLife;
                    bool pRefMut = false;
                    param.explicitType = parseType(tokens, pos, param.type, param.className,
                                                   &pLife, &pRefMut);
                    if (!pLife.empty() && !declaredLifetimes.count(pLife))
                        addError("Undeclared lifetime '" + pLife + "'",
                                 tokens[pos].line, tokens[pos].column);
                    bool isBorrow = !pOwn && (paramIsConst || paramIsMut || !pLife.empty());
                    if (isBorrow && paramIsMut && !pLife.empty())
                        addError("Use '&'a mut T' instead of 'mut x: &'a mut T'",
                                 tokens[pos].line, tokens[pos].column);
                    paramTypes.push_back(param.type);
                    paramClassNames.push_back(param.className);
                    paramIsOwn.push_back(pOwn);
                    paramIsBorrow.push_back(isBorrow);
                    paramIsBorrowMut.push_back(paramIsMut || pRefMut);
                    paramLifetimes.push_back(pLife);
                    current_scope->declare(param);
                    continue;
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
        if (Symbol* decl = current_scope->parent ? current_scope->parent->find(funcSym.name)
                                                 : current_scope->find(funcSym.name)) {
            decl->paramIsOwn = paramIsOwn;
            decl->paramIsBorrow = paramIsBorrow;
            decl->paramIsBorrowMut = paramIsBorrowMut;
            decl->paramLifetimes = paramLifetimes;
            decl->funcLifetimes = declaredLifetimes;
        }
        TypeKind declaredRet = TypeKind::UNKNOWN;
        std::string declaredRetCls;
        size_t retPos = pos;
        bool retHasRef = pos < tokens.size() && tokens[pos].kind == TokenKind::COLON &&
                         pos + 1 < tokens.size() && tokens[pos + 1].kind == TokenKind::AMPERSAND;
        std::string retLife;
        bool retRefMut = false;
        if (parseType(tokens, pos, declaredRet, declaredRetCls, &retLife, &retRefMut)) {
            if (retHasRef)
                addError("Borrowed return type is not allowed: references do not escape functions",
                         tokens[retPos].line, tokens[retPos].column);
            Symbol* fs = current_scope->parent ? current_scope->parent->find(funcSym.name)
                                               : current_scope->find(funcSym.name);
            if (fs) {
                fs->declaredReturn = declaredRet;
                fs->paramTypes = paramTypes;
                fs->paramClassNames = paramClassNames;
                fs->returnClassName = declaredRetCls;
            }
        }

        TypeKind savedRet = currentReturnType;
        std::string savedRetCls = currentReturnClass;
        bool savedHasRet = hasCurrentReturn;
        currentReturnType = declaredRet;
        currentReturnClass = declaredRetCls;
        hasCurrentReturn = declaredRet != TypeKind::UNKNOWN;

        size_t bodyStart = pos;
        pos = analyzeBlock(tokens, pos);

        currentReturnType = savedRet;
        currentReturnClass = savedRetCls;
        hasCurrentReturn = savedHasRet;

        // 7.3 推断函数返回类型，回填到函数符号
        TypeKind rt = collectReturnType(tokens, bodyStart);
        Symbol* fs = current_scope->parent ? current_scope->parent->find(funcSym.name)
                                           : current_scope->find(funcSym.name);
        if (fs) {
            if (fs->declaredReturn != TypeKind::UNKNOWN) fs->returnType = fs->declaredReturn;
            else {
                fs->returnType = rt;
                fs->paramTypes = paramTypes;
                fs->paramClassNames = paramClassNames;
            }
        }

        popScope();

        return pos;
    }

    // 7.7 类定义：登记类名符号，类体方法（func）首参 self 进入作用域
    size_t analyzeClass(const std::vector<Token>& tokens, size_t pos) {
        bool isStruct = tokens[pos].kind == TokenKind::STRUCT;
        pos++; // 消费 class / struct

        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::IDENTIFIER) {
            addError("Expected class name", tokens[pos].line, tokens[pos].column);
            return pos;
        }

        const Token& nameTok = tokens[pos];
        pos++;

        std::vector<std::string> typeParams;
        if (isStruct && pos < tokens.size() && tokens[pos].kind == TokenKind::LT) {
            pos++;
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::GT &&
                   tokens[pos].kind != TokenKind::LBRACE) {
                if (tokens[pos].kind == TokenKind::IDENTIFIER) {
                    typeParams.push_back(tokens[pos].text);
                }
                pos++;
            }
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::GT) pos++;
        }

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
        if (isStruct) {
            structNames.insert(nameTok.text);
            eko_layout::structTypes().insert(nameTok.text);
            if (!typeParams.empty()) {
                genericStructTemplates.insert(nameTok.text);
                genericStructTypeParams[nameTok.text] = typeParams;
                eko_layout::genericStructTemplates().insert(nameTok.text);
            }
        }

        // 单继承：跳过 ': Base' / 'extends Base'
        std::string baseName;
        if (pos < tokens.size() &&
            (tokens[pos].kind == TokenKind::COLON ||
             (tokens[pos].kind == TokenKind::IDENTIFIER && tokens[pos].text == "extends"))) {
            if (isStruct)
                addError("struct cannot inherit", tokens[pos].line, tokens[pos].column);
            pos++;
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
                baseName = tokens[pos].text;
                pos++;
            }
        }
        classBaseNames[classSym.name] = baseName;

        if (pos < tokens.size() && tokens[pos].kind != TokenKind::LBRACE) {
            return pos; // 期望类体，缺失则停止
        }
        pos++; // 消费 '{'

        std::string savedClassName = currentClassName;
        currentClassName = classSym.name;
        pushScope();

        for (const auto& tp : typeParams) {
            Symbol tpSym;
            tpSym.name = tp;
            tpSym.kind = SymbolKind::CLASS;
            tpSym.type = TypeKind::UNKNOWN;
            tpSym.className = tp;
            tpSym.scope_level = current_scope->level;
            tpSym.line = nameTok.line;
            tpSym.column = nameTok.column;
            current_scope->declare(tpSym);
        }

        while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
            bool isOverride = false;
            if (tokens[pos].kind == TokenKind::IDENTIFIER && tokens[pos].text == "override") {
                isOverride = true;
                pos++;
            }
            if (tokens[pos].kind == TokenKind::FUNC) {
                Token mTok = pos + 1 < tokens.size() ? tokens[pos + 1] : tokens[pos];
                pos = analyzeFuncDecl(tokens, pos);
                if (!isStruct && mTok.kind == TokenKind::IDENTIFIER) {
                    Symbol* ms = current_scope ? current_scope->find(mTok.text) : nullptr;
                    if (ms) {
                        MethodSig sig;
                        sig.paramTypes = ms->paramTypes;
                        sig.paramClassNames = ms->paramClassNames;
                        sig.retType = ms->declaredReturn != TypeKind::UNKNOWN ? ms->declaredReturn : ms->returnType;
                        sig.retClassName = ms->returnClassName;
                        if (isOverride) {
                            std::string base = baseName;
                            bool found = false;
                            for (int guard = 0; !base.empty() && guard < 64; ++guard) {
                                auto bit = classMethodSigs.find(base);
                                if (bit == classMethodSigs.end()) break;
                                auto mit = bit->second.find(mTok.text);
                                if (mit == bit->second.end()) {
                                    auto bnit = classBaseNames.find(base);
                                    base = bnit == classBaseNames.end() ? "" : bnit->second;
                                    continue;
                                }
                                found = true;
                                const MethodSig& bs = mit->second;
                                if (bs.paramTypes.size() != sig.paramTypes.size()) {
                                    addError("override '" + classSym.name + "." + mTok.text +
                                             "' parameter count mismatch", mTok.line, mTok.column);
                                } else {
                                    for (size_t i = 0; i < sig.paramTypes.size(); ++i) {
                                        if (!sigTypeCompatible(bs.paramTypes[i], sig.paramTypes[i],
                                                               bs.paramClassNames[i], sig.paramClassNames[i]))
                                            addError("override '" + classSym.name + "." + mTok.text +
                                                     "' parameter " + std::to_string(i) +
                                                     " type mismatch", mTok.line, mTok.column);
                                    }
                                }
                                if (!sigTypeCompatible(bs.retType, sig.retType,
                                                      bs.retClassName, sig.retClassName))
                                    addError("override '" + classSym.name + "." + mTok.text +
                                             "' return type mismatch", mTok.line, mTok.column);
                                break;
                            }
                            if (!found && !baseName.empty())
                                addError("override method '" + mTok.text +
                                         "' not found in base classes of '" + classSym.name +
                                         "'", mTok.line, mTok.column);
                        }
                        classMethodSigs[classSym.name][mTok.text] = sig;
                    }
                }
            } else {
                std::string fname = pos + 1 < tokens.size() &&
                                    tokens[pos + 1].kind == TokenKind::IDENTIFIER
                                    ? tokens[pos + 1].text : "";
                pos = analyzeStatement(tokens, pos);
                if (!fname.empty()) {
                    Symbol* fs = current_scope ? current_scope->find(fname) : nullptr;
                    if (fs) {
                        classFieldSigs[classSym.name][fname] =
                            {fs->type, fs->className, fs->kind == SymbolKind::CONSTANT, fs->isWeak};
                        if (isStruct) structFieldOrder[nameTok.text].push_back(fname);
                        if (isStruct && fs->isWeak)
                            addError("'weak' is only allowed on class fields",
                                     fs->line, fs->column);
                        if (isStruct && fs->isOwn) ownStructs.insert(nameTok.text);
                    }
                }
            }
        }
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACE) {
            pos++;
        }

        if (isStruct && typeParams.empty()) {
            int size = 0, align = 1;
            for (const auto& fname : structFieldOrder[nameTok.text]) {
                const FieldSig& fsig = classFieldSigs[nameTok.text][fname];
                std::string ft = fsig.className.empty()
                                 ? std::string(typeName(fsig.type)) : fsig.className;
                int fs = 0, fa = 1;
                if (!eko_layout::layoutOf(ft, fs, fa)) { fs = 24; fa = 8; }
                size = ((size + fa - 1) / fa) * fa + fs;
                align = std::max(align, fa);
            }
            size = ((size + align - 1) / align) * align;
            eko_layout::structLayouts()[nameTok.text] = {size, align};
        }

        popScope();
        currentClassName = savedClassName;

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
            size_t exprPos = pos;
            if (tokens[pos].kind == TokenKind::AMPERSAND)
                addError("Cannot return a borrowed reference: references do not escape functions",
                         tokens[pos].line, tokens[pos].column);
            TypeKind retType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, retType);
            if (hasCurrentReturn && (!isCompatible(currentReturnType, retType,
                                                  currentReturnClass, exprClassName(tokens, exprPos)) ||
                                     !containerCompatible(currentReturnClass,
                                                          exprContainerType(tokens, exprPos, currentReturnClass)))) {
                addError("Return type mismatch: expected '" +
                         typeLabel(currentReturnType, currentReturnClass) + "', got '" +
                         typeLabel(retType, exprContainerType(tokens, exprPos, currentReturnClass)) + "'",
                         tokens[exprPos].line, tokens[exprPos].column);
            }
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

        bool isSimpleTarget = true;
        std::string fieldName, fieldOwnerCls;
        bool chainConst = false;
        std::string curCls = classOfSymbol(nameTok.text);
        // 跳过成员访问 / 下标后缀
        while (pos < tokens.size()) {
            if (tokens[pos].kind == TokenKind::DOT) {
                isSimpleTarget = false;
                pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
                    fieldOwnerCls = curCls;
                    fieldName = tokens[pos].text;
                    const FieldSig* cfs = curCls.empty() ? nullptr
                                                         : findClassField(curCls, fieldName);
                    if (cfs && cfs->isConst) chainConst = true;
                    curCls = cfs ? cfs->className : "";
                    pos++;
                } else {
                    break;
                }
            } else if (tokens[pos].kind == TokenKind::LBRACKET) {
                isSimpleTarget = false;
                pos++;
                TypeKind indexType = TypeKind::UNKNOWN;
                pos = analyzeExpression(tokens, pos, indexType);
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACKET) {
                    pos++;
                }
                auto ct = eko_layout::parseContainer(curCls);
                if (ct.valid && structNames.count(ct.elem)) curCls = ct.elem;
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
            checkBorrowWrite(nameTok.text, nameTok);
            pos++;

            size_t rhsPos = pos;
            TypeKind exprType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, exprType);
            if (sym && isSimpleTarget) {
                if (sym->isOwn && tokens[rhsPos].kind == TokenKind::IDENTIFIER) {
                    Symbol* srcSym = current_scope->find(tokens[rhsPos].text);
                    if (srcSym && srcSym->isOwn && !srcSym->isMoved)
                        addError("Cannot copy own value '" + srcSym->name + "'; use move(" +
                                 srcSym->name + ")", nameTok.line, nameTok.column);
                }
                if (sym->isMoved) sym->isMoved = false;
                if (sym->explicitType)
                    checkStructCopy(tokens, rhsPos, sym->className, nameTok.line, nameTok.column);
            }
            if (sym && sym->explicitType && isSimpleTarget &&
                (!isCompatible(sym->type, exprType, sym->className, exprClassName(tokens, rhsPos)) ||
                 !containerCompatible(sym->className, exprContainerType(tokens, rhsPos, sym->className)))) {
                addError("Type mismatch: cannot assign '" +
                         typeLabel(exprType, exprContainerType(tokens, rhsPos, sym->className)) +
                         "' to '" + typeLabel(sym->type, sym->className) + "' variable '" +
                         nameTok.text + "'", nameTok.line, nameTok.column);
            }
            if (!isSimpleTarget && !fieldName.empty()) {
                const FieldSig* fs = fieldOwnerCls.empty() ? nullptr
                                                           : findClassField(fieldOwnerCls, fieldName);
                if ((chainConst || (fs && fs->isConst)) &&
                    !(sym && sym->kind == SymbolKind::CONSTANT))
                    addError("Cannot assign to const field '" + fieldName + "'",
                             nameTok.line, nameTok.column);
                if (fs && fs->type != TypeKind::UNKNOWN &&
                    !eko_layout::parseContainer(fs->className).valid &&
                    !isCompatible(fs->type, exprType, fs->className,
                                  exprClassName(tokens, rhsPos))) {
                    addError("Type mismatch: cannot assign '" +
                             std::string(typeName(exprType)) + "' to '" +
                             std::string(typeName(fs->type)) + "' field '" +
                             fieldName + "'", nameTok.line, nameTok.column);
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
            const Token& opTok = tokens[pos];
            pos++;
            TypeKind rightType = TypeKind::UNKNOWN;
            pos = analyzeMulExpr(tokens, pos, rightType);
            if (!isNumeric(type) && type != TypeKind::UNKNOWN && type != TypeKind::ANY &&
                !isNumeric(rightType) && rightType != TypeKind::UNKNOWN && rightType != TypeKind::ANY) {
                addError("Operator '" + opTok.text + "' requires numeric operands, got '" +
                         std::string(typeName(type)) + "' and '" + std::string(typeName(rightType)) + "'",
                         opTok.line, opTok.column);
            }
            if (isNumeric(type) && isNumeric(rightType)) {
                type = (type == TypeKind::INT && rightType == TypeKind::INT)
                       ? TypeKind::INT : TypeKind::FLOAT;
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
            const Token& opTok = tokens[pos];
            pos++;
            TypeKind rightType = TypeKind::UNKNOWN;
            pos = analyzeUnaryExpr(tokens, pos, rightType);
            if (!isNumeric(type) && type != TypeKind::UNKNOWN && type != TypeKind::ANY &&
                !isNumeric(rightType) && rightType != TypeKind::UNKNOWN && rightType != TypeKind::ANY) {
                addError("Operator '" + opTok.text + "' requires numeric operands, got '" +
                         std::string(typeName(type)) + "' and '" + std::string(typeName(rightType)) + "'",
                         opTok.line, opTok.column);
            }
            if (isNumeric(type) && isNumeric(rightType)) {
                type = (type == TypeKind::INT && rightType == TypeKind::INT)
                       ? TypeKind::INT : TypeKind::FLOAT;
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

    // 泛型 struct 实例编译期布局（与 NativeBackend 单态化规则一致）
    bool computeGenericStructLayout(const std::string& ty, int& size, int& align) {
        auto lt = ty.find('<'), gt = ty.rfind('>');
        if (lt == std::string::npos || gt == std::string::npos || gt <= lt) return false;
        std::string tmpl = ty.substr(0, lt);
        auto pit = genericStructTypeParams.find(tmpl);
        if (pit == genericStructTypeParams.end()) return false;
        std::string inner = ty.substr(lt + 1, gt - lt - 1);
        std::vector<std::string> args;
        int depth = 0;
        size_t start = 0;
        auto trim = [](const std::string& s) {
            size_t a = s.find_first_not_of(" \t");
            size_t b = s.find_last_not_of(" \t");
            return a == std::string::npos ? "" : s.substr(a, b - a + 1);
        };
        for (size_t i = 0; i < inner.size(); ++i) {
            if (inner[i] == '<') depth++;
            else if (inner[i] == '>') depth--;
            else if (inner[i] == ',' && depth == 0) {
                args.push_back(trim(inner.substr(start, i - start)));
                start = i + 1;
            }
        }
        args.push_back(trim(inner.substr(start)));
        if (args.size() != pit->second.size()) return false;
        std::map<std::string, std::string> subst;
        for (size_t k = 0; k < args.size(); ++k) subst[pit->second[k]] = args[k];
        int s = 0, a = 1;
        for (const auto& fname : structFieldOrder[tmpl]) {
            std::string ft = classFieldSigs[tmpl][fname].className;
            auto sit = subst.find(ft);
            if (sit != subst.end()) ft = sit->second;
            else {
                auto ilt = ft.find('<'), igt = ft.rfind('>');
                if (ilt != std::string::npos && igt != std::string::npos && igt > ilt) {
                    auto eit = subst.find(ft.substr(ilt + 1, igt - ilt - 1));
                    if (eit != subst.end())
                        ft = ft.substr(0, ilt + 1) + eit->second + ft.substr(igt);
                }
            }
            int fs = 0, fa = 1;
            if (!eko_layout::layoutOf(ft, fs, fa)) { fs = 24; fa = 8; }
            s = ((s + fa - 1) / fa) * fa + fs;
            a = std::max(a, fa);
        }
        s = ((s + a - 1) / a) * a;
        size = s; align = a;
        eko_layout::structLayouts()[ty] = {s, a};
        return true;
    }

    size_t analyzePrimaryExpr(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        if (pos >= tokens.size()) return pos;

        if (pos + 3 < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER &&
            (tokens[pos].text == "size_of" || tokens[pos].text == "align_of") &&
            tokens[pos + 1].kind == TokenKind::LT) {
            std::string kw = tokens[pos].text;
            std::string ty;
            size_t end = pos;
            if (eko_layout::parseLayoutTypeFromTokens(tokens, pos, end, ty)) {
                int size = 0, align = 0;
                if (!eko_layout::layoutOf(ty, size, align) &&
                    !computeGenericStructLayout(ty, size, align))
                    addError("Unknown compile-time layout type '" + ty + "' for " + kw,
                             tokens[pos].line, tokens[pos].column);
                type = TypeKind::INT;
                return end;
            }
        }

        const Token& tok = tokens[pos];
        Symbol* callSym = nullptr;
        std::string baseName;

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

            case TokenKind::AMPERSAND: {
                pos++;
                bool isMut = false;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER &&
                    tokens[pos].text == "mut") { isMut = true; pos++; }
                size_t targetPos = pos;
                TypeKind targetType = TypeKind::UNKNOWN;
                bool savedBorrowExpr = inBorrowExpr;
                inBorrowExpr = true;
                pos = analyzePrimaryExpr(tokens, pos, targetType);
                inBorrowExpr = savedBorrowExpr;
                type = targetType;
                lastBorrowName.clear();
                lastBorrowIsMut = isMut;
                if (targetPos < tokens.size() &&
                    tokens[targetPos].kind == TokenKind::IDENTIFIER) {
                    const std::string& name = tokens[targetPos].text;
                    if (!checkBorrowCreate(name, isMut, tok))
                        addBorrow(name, isMut, current_scope ? current_scope->level : 0);
                    lastBorrowName = name;
                } else {
                    addError("Borrow expression requires a variable", tok.line, tok.column);
                }
                break;
            }

            case TokenKind::IDENTIFIER: {
                baseName = tok.text;
                // 内置函数不报未声明错误
                static const std::unordered_set<std::string> builtins = {
                    "len", "has", "append", "make", "panic", "recover",
                    "new", "delete", "cap", "int", "float64", "string", "bool", "this", "self", "print", "move"
                };
                if (builtins.count(tok.text) == 0) {
                    Symbol* sym = current_scope->find(tok.text);
                    if (!sym) {
                        addError("Variable '" + tok.text + "' not declared", tok.line, tok.column);
                    } else {
                        if (sym->isMoved)
                            addError("Use of moved value '" + tok.text + "'", tok.line, tok.column);
                        if (sym->kind != SymbolKind::FUNCTION && !inBorrowExpr)
                            checkBorrowUse(tok.text, tok);
                        type = sym->type;
                        if (sym->kind == SymbolKind::FUNCTION) callSym = sym;
                    }
                }
                // 泛型 struct 构造调用 Box<int>(...)：跳过尖括号类型实参，避免按比较表达式误报
                if (genericStructTemplates.count(tok.text) && pos + 1 < tokens.size() &&
                    tokens[pos + 1].kind == TokenKind::LT) {
                    size_t p = pos + 2;
                    int depth = 1;
                    while (p < tokens.size() && depth > 0) {
                        if (tokens[p].kind == TokenKind::LT) depth++;
                        else if (tokens[p].kind == TokenKind::GT) depth--;
                        p++;
                    }
                    if (depth == 0) pos = p;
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
                const Token& callTok = tokens[pos];
                size_t firstArgPos = pos + 1;
                pos++;
                size_t argIdx = 0;
                std::map<std::string, std::pair<std::string, int>> lifeBindings;
                while (pos < tokens.size() && tokens[pos].kind != TokenKind::RPAREN) {
                    size_t argPos = pos;
                    TypeKind argType = TypeKind::UNKNOWN;
                    lastBorrowName.clear();
                    lastBorrowIsMut = false;
                    pos = analyzeExpression(tokens, pos, argType);
                    // P5：显式借用已由 &x / &mut x 登记；隐式借用按形参只读/可变属性在调用期存活
                    bool explicitBorrow = !lastBorrowName.empty();
                    std::string targetName = explicitBorrow ? lastBorrowName
                                             : (tokens[argPos].kind == TokenKind::IDENTIFIER
                                                ? tokens[argPos].text : "");
                    bool paramBorrow = callSym && argIdx < callSym->paramIsBorrow.size() &&
                                       callSym->paramIsBorrow[argIdx];
                    bool paramBorrowMut = callSym && argIdx < callSym->paramIsBorrowMut.size() &&
                                          callSym->paramIsBorrowMut[argIdx];
                    if (!explicitBorrow && paramBorrow && !targetName.empty()) {
                        if (!checkBorrowCreate(targetName, paramBorrowMut, tokens[argPos]))
                            addBorrow(targetName, paramBorrowMut, TEMP_BORROW_SCOPE);
                    }
                    if (callSym && argIdx < callSym->paramLifetimes.size() &&
                        !callSym->paramLifetimes[argIdx].empty()) {
                        const std::string& life = callSym->paramLifetimes[argIdx];
                        int lvl = current_scope ? current_scope->level : 0;
                        if (!targetName.empty()) {
                            Symbol* ts = current_scope ? current_scope->find(targetName) : nullptr;
                            if (ts) lvl = ts->scope_level;
                        }
                        auto it = lifeBindings.find(life);
                        if (it == lifeBindings.end()) {
                            if (targetName.empty())
                                addError("Lifetime '" + life + "' requires a borrowed variable",
                                         tokens[argPos].line, tokens[argPos].column);
                            else lifeBindings[life] = {targetName, lvl};
                        } else if (it->second.second != lvl) {
                            addError("Lifetime mismatch for '" + life + "'",
                                     tokens[argPos].line, tokens[argPos].column);
                        }
                    }
                    if (callSym && !callSym->paramTypes.empty()) {
                        if (argIdx >= callSym->paramTypes.size()) {
                            addError("Too many arguments to '" + callSym->name + "'",
                                     callTok.line, callTok.column);
                        } else if (!genericFuncs.count(callSym->name) &&
                                   (!isCompatible(callSym->paramTypes[argIdx], argType,
                                                 callSym->paramClassNames[argIdx],
                                                 exprClassName(tokens, argPos)) ||
                                   !containerCompatible(callSym->paramClassNames[argIdx],
                                                        exprContainerType(tokens, argPos,
                                                                          callSym->paramClassNames[argIdx])))) {
                            addError("Argument " + std::to_string(argIdx + 1) + " of '" +
                                     callSym->name + "' expects '" +
                                     typeLabel(callSym->paramTypes[argIdx],
                                               callSym->paramClassNames[argIdx]) +
                                     "', got '" +
                                     typeLabel(argType,
                                               exprContainerType(tokens, argPos,
                                                                 callSym->paramClassNames[argIdx])) + "'",
                                     tokens[argPos].line, tokens[argPos].column);
                        }
                    }
                    if (callSym && argIdx < callSym->paramClassNames.size())
                        checkStructCopy(tokens, argPos, callSym->paramClassNames[argIdx],
                                        tokens[argPos].line, tokens[argPos].column);
                    if (callSym && argIdx < callSym->paramIsOwn.size() &&
                        callSym->paramIsOwn[argIdx] &&
                        tokens[argPos].kind == TokenKind::IDENTIFIER) {
                        Symbol* argSym = current_scope->find(tokens[argPos].text);
                        if (argSym && argSym->isOwn && !argSym->isMoved)
                            addError("Cannot copy own value '" + argSym->name + "'; use move(" +
                                     argSym->name + ")", tokens[argPos].line, tokens[argPos].column);
                    }
                    if (baseName == "append" && argIdx == 0 &&
                        tokens[firstArgPos].kind == TokenKind::IDENTIFIER) {
                        const std::string& an = tokens[firstArgPos].text;
                        Symbol* as = current_scope->find(an);
                        bool constTarget = as && as->kind == SymbolKind::CONSTANT;
                        if (!constTarget && firstArgPos + 2 < tokens.size() &&
                            tokens[firstArgPos + 1].kind == TokenKind::DOT &&
                            tokens[firstArgPos + 2].kind == TokenKind::IDENTIFIER) {
                            const FieldSig* afs = findClassField(classOfSymbol(an),
                                                                 tokens[firstArgPos + 2].text);
                            constTarget = afs && afs->isConst;
                        }
                        if (constTarget)
                            addError("Cannot call append on constant '" + an + "'",
                                     tokens[firstArgPos].line, tokens[firstArgPos].column);
                    }
                    argIdx++;
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) {
                        pos++;
                    }
                }
                if (callSym && !callSym->paramTypes.empty() &&
                    argIdx < callSym->paramTypes.size()) {
                    addError("Too few arguments to '" + callSym->name + "'",
                             callTok.line, callTok.column);
                }
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                    pos++;
                }
                releaseBorrowsAt(TEMP_BORROW_SCOPE);
                type = callSym && callSym->declaredReturn != TypeKind::UNKNOWN &&
                       !genericFuncs.count(callSym->name)
                       ? callSym->declaredReturn : TypeKind::UNKNOWN;
                if (baseName == "move" && tokens[firstArgPos].kind == TokenKind::IDENTIFIER) {
                    Symbol* ms = current_scope->find(tokens[firstArgPos].text);
                    if (ms) {
                        if (!ms->isOwn && !ownStructs.count(ms->className))
                            addError("move requires an own value '" + ms->name + "'",
                                     tokens[firstArgPos].line, tokens[firstArgPos].column);
                        else {
                            checkBorrowWrite(ms->name, tokens[firstArgPos]);
                            ms->isMoved = true;
                        }
                        type = ms->type;
                    }
                }
            } else if (tokens[pos].kind == TokenKind::DOT) {
                pos++;
                std::string fld;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
                    fld = tokens[pos].text;
                    pos++;
                }
                bool isCall = pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN;
                const FieldSig* fs = (!isCall && !fld.empty())
                                     ? findClassField(classOfSymbol(baseName), fld) : nullptr;
                if (fs && fs->type != TypeKind::UNKNOWN &&
                    !eko_layout::parseContainer(fs->className).valid)
                    type = fs->type;
                else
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
