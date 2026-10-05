#ifndef SEMANTIC_ANALYZER_HPP
#define SEMANTIC_ANALYZER_HPP

#include "Lexer.hpp"
#include "../core/Builtins.hpp"
// B0.3：只为拿到内置包名常量 GC_BUILTIN_MODULE（单一来源，见该文件末尾）。
// GcOptions.hpp 零项目依赖，include 它不会把 GC 实现拖进来。
#include "../core/GcOptions.hpp"
#include <vector>
#include <unordered_map>
// B0.3：checkNoGcLifetime 用它收集「被 return 出去的名字」。
#include <unordered_set>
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
    // 2026-09-30 新增。channel 类型。
    //
    // 为什么以前不需要：channel 表达式此前**从未**被语义分析过 ——
    // `make(chan int, 1)` 里的 `chan` 走的是 default 分支（pos++），
    // 后面的类型名被当成变量引用单独分析。`make(chan bool, 1)` 因此报
    // 「Variable 'bool' not declared」，而 `make(chan int, 1)` 能过
    // 只因为 int 恰好在内建转换函数表里。
    // 现在 `chan` 在这里被当成类型，channel 表达式才有类型可言。
    CHANNEL,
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

// ===========================================================================
// M4 类型检查的统计类型（规格书 §7.2）
//
// 为什么放在这里而不是 TypeChecker.hpp：`SemanticAnalyzer::tcStats_` 要用
// 它们，而 TypeChecker.hpp 必须在**本文件末尾**才被 include（它要实现本类
// 的成员函数）。定义跟着使用者走，是打破这个先后顺序的唯一办法。
//
// 只有一个使用者（TypeChecker），但统计是**接口的一部分**：外部要能读到
// 「这一遍判了多少个点、其中多少判不出来」，否则「判不出来不等于通过」只是
// 一句口号，没有可查的出口。
// ===========================================================================

// 「判不出来」的原因分类。
//
// 这一栏是方案 C（强类型核心 + 动态扩展区）的**唯一可审计出口**：
// 想知道语言实际退化成什么样，就看这里哪一项占大头。
enum class TyEscape : uint8_t {
    NO_ANNOTATION = 0,    // 变量没有类型标注 —— 动态区的主体
    DYNAMIC_EXPR,         // 表达式类型推不出来（用户函数返回值、复杂表达式…）
    ANY,                  // 显式 any —— 规格书 §3.2 指定的逃逸出口
    NIL,                  // nil 字面量，eko 里是动态的
    ANNOT_UNPARSED,       // 标注 / 形参标注语法本轮认不出
    UNSUPPORTED_TYPE,     // 标注里的类型名不在本轮支持集内（error / void）
    BUILTIN_NO_SIG,       // 调用的内建本轮没有签名表（协程 / 网络 / libm…）
    ESCAPE_COUNT,
};

inline const char* escapeName(TyEscape e) {
    switch (e) {
        case TyEscape::NO_ANNOTATION:    return "无标注";
        case TyEscape::DYNAMIC_EXPR:     return "表达式动态";
        case TyEscape::ANY:              return "显式 any";
        case TyEscape::NIL:              return "nil";
        case TyEscape::ANNOT_UNPARSED:   return "标注未解析";
        case TyEscape::UNSUPPORTED_TYPE: return "不支持的类型名";
        case TyEscape::BUILTIN_NO_SIG:   return "内建无签名";
        default:                         return "?";
    }
}

struct TypeCheckStats {
    int slots = 0;      // 判定点总数（两侧都尝试定类型的次数）
    int resolved = 0;   // 两侧都判出来且兼容
    int mismatches = 0; // 两侧都判出来且冲突 —— 每一个都变成一条诊断
    int unknown = 0;    // 判不出来。**不计入通过**，只计入 escapes

    int escapes[int(TyEscape::ESCAPE_COUNT)] = {0};

    // 覆盖率侧写（不参与 slots 统计，单独报）
    int annotatedDecls = 0;   // 带类型标注的 var/const/字段声明数
    int builtinArgSlots = 0;  // 内建实参检查点数
    int funcSignatures = 0;   // 记录到的用户函数签名数
    int userCallSites = 0;    // 用户函数调用点
    int paramCallSites = 0;   // 其中形参类型可判的调用点（实测恒为 0）
    int totalParams = 0;      // 所有用户函数的形参总数
    int typedParams = 0;      // 其中带类型标注的（实测恒为 0）

    // ── 「判为不匹配但**不报错**」的三类 ──────────────────────────────
    //
    // 这三项不是遗漏，是**查过证据之后决定不拦**的。理由逐条写在
    // TypeChecker.hpp 对应位置。它们是方案 C 退化程度最直接的度量：
    // 三个数除以 slots 就是「这份程序有多依赖动态行为」。
    int assignTypeChanges = 0;       // 同一变量被改成另一种已知类型
    int degradedBuiltinCalls = 0;    // len/has/delete/cap 收到非容器实参
    int retTypeConflicts = 0;        // 函数返回值类型与赋值目标冲突

    double unknownRatio() const {
        return slots > 0 ? static_cast<double>(unknown) / slots : 0.0;
    }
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

    // ── M4 类型检查的挂载点（规格书 §7.2）────────────────────────────
    //
    // 实现全部在 TypeChecker.hpp，这里只声明 —— 因为那个文件要在本头文件
    // 末尾被 include（它要用到本类的 analyze() 上下文），顺序反过来会撞上
    // include guard。这么分是为了让本文件与 TypeChecker.hpp 之间的依赖是
    // 单向的：TypeChecker 依赖 SemanticAnalyzer，反之不依赖。
    //
    // 为什么不把检查直接写进 analyzeStatement 系列：那些函数正在被 M3-A 改。
    // 独立一遍扫描 + 这里 3 行调用，冲突面最小。
    void runTypeCheck(const std::vector<Token>& tokens);
    const TypeCheckStats& getTypeCheckStats() const { return tcStats_; }

    void setErrorCallback(ErrorCallback cb) {
        error_callback = std::move(cb);
    }

    // 「从 pos 开始是否是一个字面量零」—— 是则返回那个数字 token 的下标，
    // 否则返回 npos。这是 P0-2 除数判据的**唯一定义**，必须与
    // NativeBackend::checkLiteralZeroDivisor 逐字对齐。
    //
    // 为什么要下钻括号：native 侧的 AST **不保留括号**（parser 的 primary()
    // 命中 LPAREN 时直接返回内层表达式，不套任何节点），所以 `1 / (0)` 在
    // native 上就是一个右操作数为 LiteralExpr(0) 的 BinaryExpr，会被判成
    // 「除数是字面量 0」。如果 VM 这边只认紧邻的数字字面量，`1 / (0)` 就会
    // 在 native 上编译期报错、在 VM 上放行到运行期 panic —— 又一处两端不一致。
    //
    // 括号内必须**只有**一个零字面量（零字面量后面紧跟 ')'），否则
    // `1 / (0 + 1)` 会被误报，而真正的除数是 1。
    static size_t zeroLiteralIndex(const std::vector<Token>& ts, size_t pos,
                                   int depth = 0) {
        // 深度上限只是防跑飞；正常表达式到不了 8 层括号。
        if (depth > 8 || pos >= ts.size()) return std::string::npos;
        if (ts[pos].kind == TokenKind::MINUS)
            return zeroLiteralIndex(ts, pos + 1, depth + 1);
        if (ts[pos].kind == TokenKind::LPAREN) {
            size_t inner = zeroLiteralIndex(ts, pos + 1, depth + 1);
            if (inner == std::string::npos) return std::string::npos;
            size_t after = inner + 1;
            if (after >= ts.size() || ts[after].kind != TokenKind::RPAREN)
                return std::string::npos;      // 括号里不止一个零字面量
            return inner;
        }
        const Token& v = ts[pos];
        const bool zero = (v.kind == TokenKind::INT && v.inum == 0) ||
                          (v.kind == TokenKind::FLOAT && v.number == 0.0);
        return zero ? pos : std::string::npos;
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
            // ---- P0-2：除数为字面量 0 ----
            //
            // 除零以前在两个后端都**静默返回 0**（VM 的 op_div_int/op_mod_int 与
            // eko_runtime.h 的 eko_div/eko_mod 各自的 `divisor != 0 ? … : 0`），
            // 两端逐字节相同，所以差分工具看不见 —— 而 `total / count` 在
            // count==0 时把答案变成 0，与「真的等于 0」不可区分。
            // C++ 里整数除零是 UB，迁移者第一天就会踩且没有任何提示。
            //
            // 放在**编译期**是因为除数是字面量：值在扫描 token 时就已知，
            // 没有理由留到运行期。动态除数由 Compiler 发射运行期守卫兜底
            // （Compiler.hpp emitDivZeroGuard），两侧共用同一条消息。
            //
            // 报在**除数**的位置而不是运算符上：要改的是那个 0。
            if (t.kind == TokenKind::SLASH || t.kind == TokenKind::PERCENT ||
                t.kind == TokenKind::SLASH_ASSIGN) {
                const size_t d = zeroLiteralIndex(tokens, i + 1);
                if (d != std::string::npos) {
                    addError("除数是字面量 0：除零是错误，不能静默返回 0"
                             "（C++ 中整数除零是未定义行为）",
                             tokens[d].line, tokens[d].column);
                    return false;
                }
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

        // M4：类型检查。放在语句分析之后 —— 前面的检查负责「名字/语法对不对」，
        // 这一遍负责「类型对不对」，后者依赖前者不报错才有意义。
        runTypeCheck(tokens);

        // B0.3 编译期检查（§3.3 四项里的第 1 项）。放在语句分析之后，
        // 因为它要看「这个函数里有哪些局部对象、哪个 map 被 return 出去」，
        // 这些信息只有走完整遍函数体才有。
        checkNoGcLifetime(tokens);

        return errors.empty();
    }

    // ════════════════════════════════════════════════════════════════════
    // B0.3 编译期检查 1/4：局部对象被存进「要返回的 map」
    // ════════════════════════════════════════════════════════════════════
    //
    // ## 为什么必须编译期拦
    //
    // 无 GC 模式下局部对象活不过它的作用域（B1 的逃逸分析判定「不逃逸」→
    // 栈分配，作用域退出即释放）。把一个局部数组/对象塞进一个会被 return
    // 出去的 map，等于让那个 map 持有一个**已释放的指针**。
    // 这类错误不会抛异常、不会崩 —— 它静默读到野数据（更改文档 §5
    // 「静默数据损坏」那一类，最难查的一类）。
    //
    // ## 门控：只在程序**真的要跑无 GC 模式**时检查
    //
    //     if (gcOptions().strategy == GcStrategy::MarkSweep) return;   // 有 GC，不拦
    //
    // 有 GC 时这段代码完全正确，拦住它是误报 —— 误报会把好程序判死，
    // 比漏报严重得多（任务书原话：宁可少拦也不要误报）。
    // `import "gc"` 会把 strategy 改回 MarkSweep（GcOptions.hpp 的
    // applyGcImportToOptions），所以这一个条件就同时表达了
    // 「无 import 且未开 GC」这一种情形。
    //
    // ## 刻意保守：只报最窄的那一种写法
    //
    //     m := {}                 // m 在本函数内声明为 map
    //     x := [1, 2, 3]          // x 是本函数内的局部「对象」
    //     m["k"] = x              // 右边**就是一个裸的局部标识符**
    //     return m                // m 被 return 出去
    //
    // 以下情形**一律不报**（留给 B1 的逃逸分析，本轮不猜）：
    //   · m["k"] = f(x) / m["k"] = x[0] / m["k"].sub = x / m[k] = y.z
    //   · return 的是参数、返回值或全局 map
    //   · 存进去的是全局变量（全局活到程序结束，本来就安全）
    //   · 局部是用 new(T) 造的（同样是对象，但本轮不覆盖，见下）
    //
    // ## 与除零错误同族
    //
    // 走 addError(msg, line, column)，报在**出问题那个标识符**上
    // （与「除零报在除数的位置而不是运算符上」同一条规矩），
    // 消息里说明「为什么错」而不只是「错了」。渲染成
    //     错误 [行:列]: …
    struct NoGcLifetimeHit {
        std::string localName;
        std::string mapName;
        int line;
        int column;
    };

    void checkNoGcLifetime(const std::vector<Token>& tokens) {
        // 门控：GC 已开 → 本检查不适用
        if (gcOptions().strategy == GcStrategy::MarkSweep) return;
        if (tokens.empty()) return;

        // 从 tokens[i]（指向 '{'）跳到配对的 '}'，返回其下标；找不到返回 n。
        auto matchBrace = [&](size_t i) -> size_t {
            int depth = 0;
            for (; i < tokens.size(); ++i) {
                if (tokens[i].kind == TokenKind::LBRACE) depth++;
                else if (tokens[i].kind == TokenKind::RBRACE) {
                    if (--depth == 0) return i;
                }
            }
            return tokens.size();
        };

        for (size_t f = 0; f < tokens.size(); ++f) {
            if (tokens[f].kind != TokenKind::FUNC) continue;

            // 函数体：从 FUNC 之后第一个 '{' 到它配对的 '}'
            size_t open = f + 1;
            while (open < tokens.size() && tokens[open].kind != TokenKind::LBRACE &&
                   tokens[open].kind != TokenKind::SEMICOLON) {
                ++open;
            }
            if (open >= tokens.size() || tokens[open].kind != TokenKind::LBRACE) continue;
            const size_t close = matchBrace(open);
            if (close >= tokens.size()) continue;   // 括号不配对，交给别的检查报

            // ── 遍 1：收集本函数内的局部 map / 局部对象 / 被 return 的名字 ──
            std::unordered_map<std::string, size_t> localMaps;    // 名 → 声明处下标
            std::unordered_map<std::string, size_t> localObjects; // 名 → 声明处下标
            std::unordered_set<std::string> returnedNames;

            for (size_t i = open + 1; i < close; ++i) {
                const TokenKind k = tokens[i].kind;

                // return <名字>;
                if (k == TokenKind::RETURN && i + 1 < close &&
                    tokens[i + 1].kind == TokenKind::IDENTIFIER) {
                    returnedNames.insert(tokens[i + 1].text);
                    continue;
                }

                // 声明：`名字 := <字面量>` 或 `var 名字 = <字面量>`
                size_t nameAt = std::string::npos;
                if (k == TokenKind::COLON_ASSIGN && i > 0 &&
                    tokens[i - 1].kind == TokenKind::IDENTIFIER) {
                    nameAt = i - 1;
                } else if (k == TokenKind::VAR && i + 1 < close &&
                           tokens[i + 1].kind == TokenKind::IDENTIFIER &&
                           i + 2 < close &&
                           (tokens[i + 2].kind == TokenKind::ASSIGN ||
                            tokens[i + 2].kind == TokenKind::COLON_ASSIGN)) {
                    nameAt = i + 1;
                }
                if (nameAt == std::string::npos) continue;

                const size_t valAt = (k == TokenKind::VAR) ? i + 3 : i + 1;
                if (valAt >= close) continue;
                if (tokens[valAt].kind == TokenKind::LBRACE) {
                    localMaps[tokens[nameAt].text] = nameAt;      // 局部 map
                } else if (tokens[valAt].kind == TokenKind::LBRACKET) {
                    localObjects[tokens[nameAt].text] = nameAt;   // 局部数组（对象）
                }
            }

            if (localMaps.empty() || localObjects.empty() || returnedNames.empty()) continue;

            // ── 遍 2：找 `<被return的局部map>[...] = <局部对象>` ──
            for (size_t i = open + 1; i + 3 < close; ++i) {
                if (tokens[i].kind != TokenKind::IDENTIFIER) continue;
                const std::string& mapName = tokens[i].text;
                if (!localMaps.count(mapName)) continue;      // 必须是本函数的局部 map
                if (!returnedNames.count(mapName)) continue;  // 且它被 return 出去
                if (tokens[i + 1].kind != TokenKind::LBRACKET) continue;

                // 找到配对的 ']'
                size_t rb = i + 1;
                int depth = 0;
                for (; rb < close; ++rb) {
                    if (tokens[rb].kind == TokenKind::LBRACKET) depth++;
                    else if (tokens[rb].kind == TokenKind::RBRACKET && --depth == 0) break;
                }
                if (rb >= close) continue;
                if (rb + 1 >= close || tokens[rb + 1].kind != TokenKind::ASSIGN) continue;
                if (tokens[rb + 2].kind != TokenKind::IDENTIFIER) continue;

                const std::string& localName = tokens[rb + 2].text;
                if (!localObjects.count(localName)) continue;  // 必须是本函数的局部对象
                if (localName == mapName) continue;

                // 报在**被存进去的那个局部标识符**上：用户要改的是它。
                addError("不能把局部对象 \"" + localName + "\"（数组）存进要返回的 map \"" +
                         mapName + "\"" + "：当前程序没有 import \"gc\"，局部对象活不过它的"
                         "作用域，函数返回后 \"" + mapName + "\"[\"...\"] 里是一个已释放的"
                         "指针，读取它不会报错而是静默返回错数据。\n"
                         "    两种改法：(1) 顶部加 import \"gc\" 切回 GC；\n"
                         "              (2) 不把局部对象存进返回的 map（例如在外层构造、"
                         "或只存标量）。",
                         tokens[rb + 2].line, tokens[rb + 2].column);
            }
        }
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
                //
                // B0.3：形状必须严格（import "名字" ;）。Compiler 与
                // Interpreter::preprocessImports 也会各查一遍，但这里报的是
                // 「这个变量从哪来」这一层的问题，位置最贴近用户的源码。
                size_t p = pos + 1;
                if (p >= tokens.size() || tokens[p].kind != TokenKind::STRING) {
                    addError("import 后面必须是带引号的模块名（语义分析）。写法：import \"gc\";",
                             tokens[pos].line, tokens[pos].column);
                    return p;
                }
                const std::string moduleName = tokens[p].text;
                ++p;
                if (p < tokens.size() && tokens[p].kind != TokenKind::SEMICOLON) {
                    addError("import \"" + moduleName + "\" 后面缺少分号 ';'",
                             tokens[pos].line, tokens[pos].column);
                }

                // B0.3：`import "gc"` **不**注册成变量。
                //
                // 它是运行期策略声明，不提供任何值。若照样注册一个名叫 gc 的
                // MAP 全局，会同时造成两件坏事：
                //   · 遮蔽用户自己叫 gc 的变量/函数；
                //   · `gc.foo` 变成对 nil map 取键，得到 nil 而不是
                //     「gc 未声明」这个真实原因。
                // 不注册的话，`gc.foo` 报 "Variable 'gc' not declared" —— 诚实。
                if (!isGcBuiltinModule(moduleName)) {
                    Symbol sym;
                    sym.name = moduleName;
                    sym.kind = SymbolKind::VARIABLE;
                    sym.type = TypeKind::MAP;
                    sym.scope_level = current_scope->level;
                    current_scope->declare(sym);
                }

                while (p < tokens.size() && tokens[p].kind != TokenKind::SEMICOLON) p++;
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
                // 裸函数调用语句：`f(a, b)`。判据只有「名字后面紧跟 (」——
                // 赋值目标是 `x = ...`、短声明是 `x := ...`，第二个 token
                // 都不是 LPAREN，所以这个判据不会误伤那两条路。
                //
                // 以前**所有** `name(...)` 都掉进 analyzeAssignment：它把 name
                // 当赋值目标查了一遍（这步有用，能报「函数没定义」），然后遇到
                // `(` 就 break，把实参 token 留在原地。语句循环接着把 `a` `,`
                // `b` 当成一条条新语句重扫 —— 实参里的标识符于是被当成变量引用：
                //     f("a", "go".Loud())  ->  错误: Variable 'Loud' not declared
                // 报的是 `Loud` 没声明，真因却是**实参从来没被当成表达式分析过**。
                // 内建还是用户函数都一样，因为漏的是实参，不是函数名。
                //
                // 互递归（`func isEven` 调 `isOdd`）以前能过也是同一个侥幸：
                // 实参 `n - 1` 里没有标识符，被重扫成噪声刚好无害。
                if (pos + 1 < tokens.size() &&
                    tokens[pos + 1].kind == TokenKind::LPAREN) {
                    // 函数名本身仍要查：调了个不存在的函数是真实错误，
                    // 不能因为改成表达式分析就放过去。
                    if (!ekoIsBuiltin(tok.text) && !ekoIsTypeName(tok.text) &&
                        !current_scope->find(tok.text)) {
                        addError("变量 '" + tok.text + "' 未声明",
                                 tok.line, tok.column);
                    }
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
                // 语句位置的 `chan`：吃掉**整个**类型，不是只跳过 chan 这一个
                // token。原实现是 `return pos + 1`，把类型名留在原地，
                // 于是它被外层当成一个变量引用去查符号表 ->
                // `var ch chan int` 报「Variable 'int' not declared」。
                return skipTypeExpr(tokens, pos);

            case TokenKind::RANGE:
                return pos + 1; // 简化：跳过 range

            default:
                return pos + 1;
        }
    }

    // ── 类型位置 ──────────────────────────────────────────────────
    //
    // 本语言里类型语法只有两种：`chan T` 与裸类型名。这里是**唯一**的实现，
    // 三个调用点共用：`make` 的类型实参、`var` 的类型标注、`chan(T,n)` 字面量。
    //
    // 关键设计：**按 ekoIsTypeName 判定类型名，而不是「见标识符就吃」**。
    // 这正是 `make(chan bool, 1)` 报「Variable 'bool' not declared」的根因：
    // 此前根本没有类型位置的概念，`chan` 走 default 分支被跳过，
    // 紧跟其后的 `bool` 就被当成一个待求值的变量引用，于是查符号表落空。
    // （`int` / `float64` / `string` 能过，纯粹因为它们同时是内建转换函数。）
    size_t skipTypeExpr(const std::vector<Token>& tokens, size_t pos) {
        if (pos >= tokens.size()) return pos;

        if (tokens[pos].kind == TokenKind::CHAN) {
            size_t start = pos;
            pos++;
            // `chan(T, n)` 字面量：chan 后面跟的是 '(' 而不是类型名
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
                int depth = 0;
                while (pos < tokens.size() && tokens[pos].kind != TokenKind::END) {
                    if (tokens[pos].kind == TokenKind::LPAREN) depth++;
                    else if (tokens[pos].kind == TokenKind::RPAREN) {
                        depth--;
                        if (depth == 0) { pos++; break; }
                    }
                    pos++;
                }
                return pos;
            }
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER &&
                ekoIsTypeName(tokens[pos].text)) {
                pos++;
            } else {
                // chan 是关键字，一定是类型位置，所以这里必须给出可操作的报错，
                // 而不是让后面的 token 继续被当成变量引用（那会报出
                // 「Variable 'xxx' not declared」这种指不到问题的消息）。
                addError("chan 后面必须跟一个类型名（int / string / bool …）",
                         tokens[pos].line, tokens[pos].column);
            }
            (void)start;
            return pos;
        }

        if (tokens[pos].kind == TokenKind::IDENTIFIER &&
            ekoIsTypeName(tokens[pos].text)) {
            pos++;
        }
        return pos;
    }

    // `var name` 之后是不是一个类型标注？
    //
    // 必须确认「标注后面是 = 或语句结束」再吃，否则 `var a b` 这种
    // 本该报错的写法会被静默接受成「a 是 b 类型」。
    bool atTypeAnnotation(const std::vector<Token>& tokens, size_t pos) const {
        if (pos >= tokens.size()) return false;
        auto endsDecl = [&](size_t at) {
            if (at >= tokens.size()) return true;
            TokenKind k = tokens[at].kind;
            return k == TokenKind::ASSIGN || k == TokenKind::SEMICOLON ||
                   k == TokenKind::END || k == TokenKind::RBRACE;
        };
        if (tokens[pos].kind == TokenKind::CHAN) {
            // `var ch chan int = …`：chan、T 都要在，后面的那个才是判定点
            return (pos + 2 < tokens.size() && endsDecl(pos + 2)) ||
                   (pos + 2 >= tokens.size());
        }
        if (tokens[pos].kind == TokenKind::IDENTIFIER &&
            ekoIsTypeName(tokens[pos].text)) {
            return endsDecl(pos + 1);
        }
        return false;
    }

    size_t analyzeVarDecl(const std::vector<Token>& tokens, size_t pos) {
        bool isConst = tokens[pos].kind == TokenKind::CONST;
        pos++;

        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::IDENTIFIER) {
            addError("'var' / 'const' 后面必须是变量名，这里不是。"
                 "写法：var x = 1  或  const x = 1",
                 tokens[pos].line, tokens[pos].column);
            return pos;
        }

        const Token& nameTok = tokens[pos];
        pos++;

        // `var ch chan int` / `var x bool = true` 的可选类型标注。
        //
        // 标注**不产生运行期语义**（本语言是动态类型，类型由初始化器决定），
        // 这里只是把它**吃掉**：此前 `var ch chan int` 里的 `int` 会被
        // 当成初始化表达式去查符号表，于是报「Variable 'int' not declared」。
        // atTypeAnnotation() 要求标注后面必须是 `=` 或语句结束，
        // 所以 `var a = 1` / `var a` 两条既有路径一个 token 都不会被多吃。
        if (atTypeAnnotation(tokens, pos)) {
            pos = skipTypeExpr(tokens, pos);
        }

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
            addError("变量 '" + sym.name + "' 已经在第 " +
                     std::to_string(existing->line) + " 行声明过了，不能重复声明",
                     sym.line, sym.column);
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
            addError("这里期望 ':='（声明并赋值），实际不是。"
                 "新变量用 x := 值；给已存在的变量赋值用 x = 值",
                 tokens[pos].line, tokens[pos].column);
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
            addError("变量 '" + sym.name + "' 已经在第 " +
                     std::to_string(existing->line) + " 行声明过了，不能重复声明",
                     sym.line, sym.column);
        }

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
            pos++;
        }

        return pos;
    }

    size_t analyzeFuncDecl(const std::vector<Token>& tokens, size_t pos) {
        pos++;

        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::IDENTIFIER) {
            addError("'func' 后面必须是函数名，这里不是。"
                 "写法：func myFunc() { ... }。"
                 "注意 'func' 是关键字，不能当变量名用",
                 tokens[pos].line, tokens[pos].column);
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
            addError("函数 '" + funcSym.name + "' 已经声明过了，不能重复声明",
                     funcSym.line, funcSym.column);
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
            addError("'class' 后面必须是类名，这里不是。"
                 "写法：class MyClass { ... }",
                 tokens[pos].line, tokens[pos].column);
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
            addError("类 '" + classSym.name + "' 已经声明过了，不能重复声明",
                     classSym.line, classSym.column);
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
            // 三段**各自都允许为空**（Go 允许）。原来三段无条件丢给
            // analyzeAssignment / analyzeExpression，一进空段就把 `;` 或 `{`
            // 当成表达式/赋值目标去解析，报出来的是莫名其妙且指不到位置的
            //   「Variable ';' not declared」（指向第 5 列的 `;`，而用户
            //   在那一列上什么都没写）。
            //
            // 编译器侧（Compiler::parseFor）早就分段判空修好了，只差语义分析这一侧，
            // 于是 `--skip-semantic` 能跑、正常跑不能 —— 表现为「编译器已修好」
            // 的假象。详见 13 步文档 §4.5。
            //
            // 判空只加在每段的**入口**，非空路径一个字节不动。

            // init 段：`for ; cond; update {` —— 空段只吃掉 ';'，不解析
            //
            // 注意四条分支对**尾部分号**的处理不一样，这里不能统一写
            // 「解析完再 if (SEMICOLON) pos++」：
            //   analyzeVarDecl      —— 不吃 ';'
            //   analyzeAssignment   —— 不吃 ';'
            //   analyzeShortVarDecl —— **吃掉了尾部的 ';'**
            // 原来那一句无条件 pos++ 是按前两者写的。碰到 `for i := 0; ; i = i + 1`
            // 这种空 cond 时，init 已经把第一�� ';' 吃掉了，再 pos++ 就把
            // **cond 段的 ';'** 吃掉，于是 cond 被拿去解析 post 段的 `i`，
            // 报错落在 post 的 '=' 上：「Variable '=' not declared」——
            // 错误信息既不指向真正的原因（空 cond），也不指向出问题的段。
            if (tokens[pos].kind == TokenKind::SEMICOLON) {
                pos++;                                     // 空段：吃掉本段的分号
            } else if (tokens[pos].kind == TokenKind::VAR) {
                pos = analyzeVarDecl(tokens, pos);
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) pos++;
            } else if (tokens[pos].kind == TokenKind::IDENTIFIER &&
                       pos + 1 < tokens.size() &&
                       tokens[pos + 1].kind == TokenKind::COLON_ASSIGN) {
                // Go 风格短变量声明：for i := 0; i < n; i = i + 1
                //
                // 曾经直接走 analyzeAssignment，于是 for-init 里的 `i` 从未被
                // declare()，紧接着的条件表达式引用 i 就报
                // "Variable 'i' not declared"（只有 `for (var i = 0; ...)`
                // 那条路能用，因为 analyzeVarDecl 会 declare）。
                pos = analyzeShortVarDecl(tokens, pos);     // 已含尾部分号
            } else {
                pos = analyzeAssignment(tokens, pos);
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) pos++;
            }

            // cond 段：`for init; ; update {` —— 空段不解析
            if (pos < tokens.size() && tokens[pos].kind != TokenKind::SEMICOLON) {
                TypeKind condType = TypeKind::UNKNOWN;
                pos = analyzeExpression(tokens, pos, condType);
            }
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
                pos++;
            }

            // post 段：`for init; cond; {` —— 空段不解析
            if (pos < tokens.size() && tokens[pos].kind != TokenKind::SEMICOLON &&
                tokens[pos].kind != TokenKind::LBRACE &&
                tokens[pos].kind != TokenKind::RPAREN) {
                pos = analyzeAssignment(tokens, pos);
            }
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
            addError("'break' / 'continue' 只能出现在循环里",
                     tokens[pos].line, tokens[pos].column);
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
            addError("变量 '" + nameTok.text + "' 未声明",
                     nameTok.line, nameTok.column);
        }

        // 跳过成员访问 / 下标后缀
        while (pos < tokens.size()) {
            if (tokens[pos].kind == TokenKind::DOT) {
                pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
                    pos++;
                    // `recv.M(args)` 作为一条独立语句：成员名后面紧跟 `(`。
                    // 不吃掉实参的话，实参里的标识符会被语句循环当变量引用 ——
                    // 和上面 `name(...)` 那条是同一个漏洞的第二个入口。
                    // 注意这**不影响** `obj.M = v`（赋值目标）：那时下一个
                    // token 是 `=` 不是 `(`，下面的赋值分支照常处理。
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
                        pos = skipCallArgs(tokens, pos);
                        break;
                    }
                } else {
                    break;
                }
            } else if (tokens[pos].kind == TokenKind::LBRACKET) {
                pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::COLON) {
                    // 出现在**赋值左侧**的切片：`a[1:2] = v`。
                    // 这不是合法的赋值目标（切出的是新容器，改它没有意义），
                    // 所以明确报错，而不是把它当普通下标跳过去 ——
                    // 那样会留下 ':' 让后面的解析整体错位，
                    // 报出来的位置和真正的问题对不上。
                    addError("不能给切片赋值", tokens[pos].line,
                             tokens[pos].column);
                    // 仍然把这一段吃完，好让恢复点落在语句边界。
                    pos++;
                    if (pos < tokens.size() &&
                        tokens[pos].kind != TokenKind::RBRACKET) {
                        TypeKind highType = TypeKind::UNKNOWN;
                        pos = analyzeExpression(tokens, pos, highType);
                    }
                    if (pos < tokens.size() &&
                        tokens[pos].kind == TokenKind::RBRACKET) {
                        pos++;
                    }
                    break;
                }
                TypeKind indexType = TypeKind::UNKNOWN;
                pos = analyzeExpression(tokens, pos, indexType);
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACKET) {
                    pos++;
                }
            } else {
                break;
            }
        }

        // 自增/自减作为语句：`i++` / `i--`
        //
        // 这里原来什么都没有，于是 `i++` 是**侥幸**能跑的：
        // analyzeAssignment 查完名字、发现下一个 token 既不是赋值也不是 ';'，
        // 就把位置留在 `++` 上返回；块级语句循环再把 `++` 当不认识的 token
        // 逐个跳过。语句级 `i++` 因此碰巧正确。
        //
        // 但 `for` 的 update 段要求返回位置**精确落在循环体的 `{` 上**，
        // 留在 `++` 上就整个错位：`for i := 0; i < n; i++ {` 会被解析成
        // update 段是 `i`（没有运算符），后面 `++ { ... }` 全部当噪声，
        // 最终报出一个指向别处的
        //     错误 [6:20]: Variable 'i' not declared
        // —— 行 6 列 20 是分号，'i' 却在别处。
        //
        // native 侧（parser + AST）四个 ++/-- 写法全都正确，所以这是
        // 语义分析侧独有的缺陷。语义分析此前对 PLUS_PLUS / MINUS_MINUS
        // 的出现次数是 0。
        if (pos < tokens.size() &&
            (tokens[pos].kind == TokenKind::PLUS_PLUS ||
             tokens[pos].kind == TokenKind::MINUS_MINUS)) {
            if (!sym) {
                // 已在上面报过 "not declared"
            } else if (sym->kind == SymbolKind::CONSTANT) {
                addError("常量 '" + nameTok.text + "' 不能赋值",
                         nameTok.line, nameTok.column);
            }
            pos++;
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
                addError("常量 '" + nameTok.text + "' 不能赋值",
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

    // 吃掉 `(` 已消费之后剩下的实参列表，返回**右括号之后**的位置。
    // pos 指向 '('。
    //
    // 实参逐个按表达式分析（和 Compiler 侧 parseCall 一致），所以嵌套的
    // `f(g(x), y.M(z))` 里那些标识符会被正常解析，不会掉到语句循环里被
    // 当成新语句重扫。
    //
    // 与 analyzeBuiltinCallStatement 里那段循环是同一套逻辑，抽出来是因为
    // 「调用语句」有两个入口（裸函数名、成员名），两份拷贝意味着两处都得
    // 记得同步。
    size_t skipCallArgs(const std::vector<Token>& tokens, size_t pos) {
        pos++;   // 消费 '('
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
            return pos + 1;   // 空参数列表
        }
        while (pos < tokens.size() && tokens[pos].kind != TokenKind::RPAREN) {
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
        return pos;
    }

    // 把 `name(a, b, c)` 当作表达式语句分析：实参逐个按表达式分析，
    // 返回值丢弃。pos 指向 name 本身。
    size_t analyzeBuiltinCallStatement(const std::vector<Token>& tokens, size_t pos) {
        pos++;   // 消费函数名
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            pos = skipCallArgs(tokens, pos);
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
            // **逐个实参**分析。之前只分析了第一个就往下走，返回位置落在逗号上；
            // 语句循环从逗号继续，把后面的实参 token 当成一条条新语句重扫 ——
            // 实参里的标识符于是被当成未声明变量：
            //     print("a", "go".Loud())  ->  Variable 'Loud' not declared
            // 报的是第二个实参里的方法名，真因是第二个实参从没被当表达式看过。
            // 只扫第一个就返回这件事以前没暴露过，是因为普通实参（数字、字符串、
            // 已声明的变量）被重扫时都是「不认识的 token 逐个跳过」的无害结果。
            //
            // 循环结构与 Compiler::parsePrint 对齐，包括尾逗号（`print(1, 2,)`）。
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                pos++;   // 空参数列表 print()
            } else {
                for (;;) {
                    TypeKind exprType = TypeKind::UNKNOWN;
                    pos = analyzeExpression(tokens, pos, exprType);
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) {
                        pos++;
                        if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                            pos++;   // 尾逗号：print(1, 2,)
                            break;
                        }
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

    // ── M0：函数名当值（设计模式计划 §6）────────────────────────────
    //
    // ## 为什么要有这条
    //
    // eko 还没有一等函数值（G1 未落地）。于是一个**函数名出现在值位置**
    //     func add(a, b) { return a + b }
    //     var g = add
    //     print(g)              // -> nil, rc=0
    // 编译期一路放行，运行期读一个不存在的全局量得 nil，**rc 仍是 0**。
    //
    // 为什么这个静默 nil 特别贵：G1 之前的每一次「用函数当值」的设计模式
    // 尝试（策略 / 观察者 / 责任链 …）都会**悄悄失败** —— 程序能跑、输出看着
    // 合理（nil 参与比较通常还是 false），而你以为你在用函数。先把它变成
    // 明确的编译错误，G1 的验收才有干净的基线。
    //
    // ## 判据：符号种类 + 不是调用点
    //
    // 触发条件三个同时成立：
    //   1. 这个标识符在符号表里查到，且 `sym->kind == SymbolKind::FUNCTION`
    //      （只看**用户声明的函数**。内建名 `len` / `has` / `sqrt` … 由
    //      ekoIsBuiltin 在上面一步就短路掉了，压根不进符号表查找 ——
    //      这不是漏判，是刻意把内建排除在外，理由见下方「为什么内建不算」）
    //   2. 它的下一个 token **不是** LPAREN —— 是 `(` 就是调用，那正是
    //      这个语言今天唯一支持的用法（`add(1, 2)`）
    //   3. 它不是「与 nil 比较」的那个操作数 —— 见下方豁免
    //
    // ## 唯一的豁免：`x == nil` / `x != nil`（规格 §6 M0 验收 ②）
    //
    // 计划明确要求 `print(add == nil)` 仍 rc=0。这条豁免就是为它存在的：
    // 与 nil 比较是**唯一**能问出「这个名字现在是不是 nil」的写法，M0 不把它
    // 堵死。代价是这条路径上的静默 nil 还在（`add == nil` 仍为 true），
    // G1 落地后它会变成 false —— 这一点在计划里被当作 G1 的验收信号使用。
    //
    // 这个取舍是**有代价的**：只堵住「把函数名存进变量」而不堵住
    // 「拿函数名跟 nil 比」，两种写法给出的信号是相反的。本实现选择照抄
    // 规格，并在这里把代价写清楚，而不是悄悄扩大或缩小范围。
    //
    // ## 为什么内建函数名不算（刻意排除，不是漏判）
    //
    // `len` / `has` 被登记成 SymbolKind::FUNCTION 的符号（analyze() 里那段），
    // 但 analyzePrimaryExpr 在查符号表**之前**先用 ekoIsBuiltin 短路，所以本检查
    // 看不到它们。这与「内建不走符号表查找」是同一件事，两处判据一致。
    // 把内建也纳入需要另开一条判据（`var f = len` 今天同样是静默 nil），
    // 那会扩大本轮的回归面 —— 不在 M0 的验收里，不做。
    //
    // ## 这条检查覆盖不到的地方（如实记录，不是「已堵住」）
    //
    //   · **语句位置**的裸函数名（`add;` 单独一行）走 analyzeAssignment，
    //     不经过 analyzePrimaryExpr，仍静默
    //   · `add = 5`（给函数名赋值）同上
    //   · 类名当值（`var c = MyClass`）判据是 SymbolKind::CLASS，不在触发条件里
    //   · `--skip-semantic` 整个跳过本文件
    //
    // **最大的一个洞：import 进来的模块文件根本不经过本文件。**
    // Interpreter::loadModule（Interpreter.hpp:154）只做词法 + Compiler.compile，
    // 从不调用 semantic_analyzer.analyze；native 侧的 loadImports
    // （NativeBackend.hpp:570）同样只 Parser::parse。所以
    //     // mod_m0.eko
    //     func add(a, b) { return a + b }
    //     var modAlias = add          // 模块里这样写不会被拦
    //     export add, modAlias
    // 实测（2026-10-05，`import "mod_m0"; print(mod_m0.modAlias)`）：
    // M0 前后都是 `nil` / rc=0。这不是本轮引入的，也不是本轮能修的 ——
    // 给模块补语义分析是独立的一批工作，不在 M0 的验收里。
    // 写在这里是为了不让下一个人以为「M0 已经堵住了函数名当值」。
    static bool isFunctionCalledAt(const std::vector<Token>& ts, size_t pos) {
        return pos + 1 < ts.size() && ts[pos + 1].kind == TokenKind::LPAREN;
    }

    static bool isNilComparisonOperand(const std::vector<Token>& ts, size_t pos) {
        auto isEqNe = [](TokenKind k) {
            return k == TokenKind::EQ || k == TokenKind::NE;
        };
        // `add == nil` —— 函数名在左侧
        if (pos + 2 < ts.size() && isEqNe(ts[pos + 1].kind) &&
            ts[pos + 2].kind == TokenKind::NIL) {
            return true;
        }
        // `nil == add` —— 函数名在右侧
        if (pos >= 2 && isEqNe(ts[pos - 1].kind) &&
            ts[pos - 2].kind == TokenKind::NIL) {
            return true;
        }
        return false;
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

            case TokenKind::CHAN:
                // `chan T` / `chan(T, n)` —— 这是**类型**，不是变量引用。
                //
                // 此前没有这个 case：CHAN 落到下面的 default 只 pos++，
                // 紧跟其后的类型名随后被 analyzeExpression 当成变量引用
                // 独立分析，于是 `make(chan bool, 1)` 报
                // 「Variable 'bool' not declared」（int/float64/string 能过
                // 只因为它们同时是内建转换函数）。
                pos = skipTypeExpr(tokens, pos);
                type = TypeKind::CHANNEL;
                break;

            case TokenKind::IDENTIFIER: {
                // 内置函数不报未声明错误。判定复用 core/Builtins.hpp 的唯一清单，
                // 保证「编译器认为是内置」与「语义分析认为已声明」永远一致。
                //
                // 类型名同样不报未声明：它是一个**类型标注**，
                // 不是对某个变量的引用。判据是 ekoIsTypeName（类型表），
                // 与上面那份内建函数表**刻意分开** —— 两者历史上是同一份，
                // 于是「哪些名字算类型」被「哪些名字能当函数调」意外决定了。
                if (!ekoIsBuiltin(tok.text) && !ekoIsTypeName(tok.text)) {
                    Symbol* sym = current_scope->find(tok.text);
                    if (!sym) {
                        addError("变量 '" + tok.text + "' 未声明", tok.line, tok.column);
                    } else {
                        // M0：函数名当值 -> 明确的编译错误（判据见上方注释）。
                        //
                        // 报在**函数名自己**的位置，与「除零报在除数上」、
                        // 「常量不能赋值报在常量名上」同一条规矩：要改的是它。
                        if (sym->kind == SymbolKind::FUNCTION &&
                            !isFunctionCalledAt(tokens, pos) &&
                            !isNilComparisonOperand(tokens, pos)) {
                            addError("函数名 '" + tok.text +
                                     "' 不能直接当值用：eko 还没有一等函数值。"
                                     "这里会静默变成 nil（rc 仍是 0）。"
                                     "要调用它请写 " + tok.text + "(...)。",
                                     tok.line, tok.column);
                        }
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
                // 切片的 low **可以省略**（`a[:2]`），所以不能无条件直接
                // analyzeExpression —— 那样会在 ':' 上走错分支。
                // 与 Compiler::parseIndexPostfix 里那段同样的判定顺序。
                if (pos < tokens.size() && tokens[pos].kind != TokenKind::COLON) {
                    TypeKind indexType = TypeKind::UNKNOWN;
                    pos = analyzeExpression(tokens, pos, indexType);
                }
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::COLON) {
                    pos++;                       // 消费 ':'
                    if (pos < tokens.size() &&
                        tokens[pos].kind != TokenKind::RBRACKET) {
                        TypeKind highType = TypeKind::UNKNOWN;
                        pos = analyzeExpression(tokens, pos, highType);
                    }
                }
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

private:
    // M4 类型检查的统计（由 TypeChecker.hpp 填充）。
    // 单独 private 而不是放在 public 段后面，是为了让上面那些
    // public 成员的位置不因本轮改动整体位移 —— M3-A 正在同一片区域动手。
    TypeCheckStats tcStats_;
};

// TypeChecker.hpp 要用本类（runTypeCheck 是本类的成员函数），所以必须放在
// 本头文件末尾。此时本类已完整定义，include guard 保证它内部
// `#include "SemanticAnalyzer.hpp"` 不会递归。
#include "TypeChecker.hpp"

#endif
