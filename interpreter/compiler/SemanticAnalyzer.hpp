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

// 可见性控制：public 可从外部模块访问，private 仅在声明模块内可见
enum class Visibility : uint8_t {
    PUBLIC,
    PRIVATE,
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
    size_t paramCount = 0; // T06: 函数参数数量，用于重载解析
    // 形参的**声明类型**（与参数位置对齐；UNKNOWN = 未标注 / 不检查）。
    // 只在调用点对「孤立的字面量实参」做比对，非字面量一律不猜。
    std::vector<TypeKind> paramTypes;
    // `func f(...) int` 里写明的返回类型（UNKNOWN = 没写 / 不检查）。
    // 与 returnType（7.3 的推断结果）分开：推断是「猜」，这个是「用户说的」。
    TypeKind declaredReturn = TypeKind::UNKNOWN;
    // `var x <类型> = ...` / 形参标注里**用户写明的**类型（UNKNOWN = 没写）。
    // 后续赋值 `x = <字面量>` 会拿它比对；没标注的变量保持动态，不检查。
    TypeKind declaredType = TypeKind::UNKNOWN;
    // 容器标注：`[]T` / `[N]T` 的 T、`map[K]V` 的 K / V（UNKNOWN = 不检查）。
    TypeKind elemType = TypeKind::UNKNOWN;
    TypeKind keyType = TypeKind::UNKNOWN;
    // 当初始值是 `Point()` / `new(Point)` 时记下结构体名，用于 `p.x = 字面量`
    // 的字段类型检查（空 = 不知道是哪个结构体）。
    std::string structName;
    Visibility visibility = Visibility::PUBLIC; // 默认可见性：public
    // 前向引用：prescanTopLevel() 在正式 analyze 之前登记的**占位**符号。
    //
    // 为什么必须有它：函数体可以引用后面才声明的全局量（test_forward_ref），
    // 类可以是先声明哪用谁（test_state_machine 里 class Red 的方法 return
    // Green()），struct 名可以先 new 再声明（test_struct_decl 的 new(Early)）。
    // 这些都要求「引用点走在声明点之前」也能查到名字。
    //
    // analyze 走到真正的声明时把类型/种类补上并覆盖占位符，而不是报
    // 「重复声明」—— 占位符是我们自己刚建的，不是用户的重复声明。
    // （T05 曾把 prescan 换成只收函数签名的 FUNCTION 签名表，但普通
    // 标识符解析只走 current_scope->find()，那张表没有一个查找者会读，
    // 顶层 var/const 与 class/struct 名的前向引用因此整个失效 —— 回归四连挂。）
    bool fromPrescan = false;

    Symbol() : kind(SymbolKind::VARIABLE), type(TypeKind::UNKNOWN),
               returnType(TypeKind::UNKNOWN),
               scope_level(0), line(0), column(0), paramCount(0),
               visibility(Visibility::PUBLIC) {}
};

// ===========================================================================
// T05: 函数签名表（全局，支持前向引用）
//
// 为什么需要：函数体可能引用后面才声明的函数（互递归），需要在 analyze 前
// 收集所有函数签名。
//
// 与原来的 fromPrescan 占位符机制的区别：
// - 原机制：预扫描阶段把所有名字（包括变量）放入全局作用域，掩盖重复声明
// - 新机制：只收集函数签名到独立表，作用域仍按顺序严格检查
//
// 这样既支持前向引用，又能严格检测重复声明。
// ===========================================================================
struct FunctionSignature {
    SymbolKind kind;
    size_t paramCount;
    int line;
    int column;
};

struct Scope {
    int level;
    Scope* parent;
    std::unordered_map<std::string, Symbol> symbols;
    // 模块导入表：模块别名 -> 模块名（用于 module.name 路径限定符解析）
    std::unordered_map<std::string, std::string> moduleImports;
    // T05: 块级作用域泄漏检测 - 记录块内声明的变量名
    std::unordered_set<std::string> blockLocals;
    // 标记是否是块级作用域（if/while/for/switch 等，level > 1）
    bool isBlockScope = false;

    Scope(int lvl, Scope* p) : level(lvl), parent(p) {}

    // 在指定模块中查找符号（用于 module.name 路径限定符）
    // 简化实现：在当前作用域链中查找模块变量，然后在其关联作用域中查找成员
    Symbol* findInModule(const std::string& moduleName, const std::string& name) {
        // 1. 检查模块是否已导入
        auto importIt = moduleImports.find(moduleName);
        if (importIt == moduleImports.end()) {
            if (parent) return parent->findInModule(moduleName, name);
            return nullptr;
        }
        
        // 2. 在当前作用域链中查找模块符号
        Scope* s = this;
        while (s) {
            auto symIt = s->symbols.find(importIt->second);
            if (symIt != s->symbols.end()) {
                // 找到模块，现在查找模块内的成员
                // 简化实现：假设模块的所有导出符号都在模块所在作用域的 symbols 中
                // 实际实现可能需要更复杂的模块作用域管理
                // 这里我们直接在模块符号所在的作用域查找成员
                auto memberIt = s->symbols.find(name);
                if (memberIt != s->symbols.end()) {
                    // 检查可见性：模块内成员必须是 public 才能从外部访问
                    if (memberIt->second.visibility == Visibility::PUBLIC) {
                        return &memberIt->second;
                    }
                }
                return nullptr;
            }
            s = s->parent;
        }
        
        if (parent) return parent->findInModule(moduleName, name);
        return nullptr;
    }

    // 解析路径限定符（如 "module.name"），返回最终符号和更新后的位置
    // 如果 name 包含 '.'，尝试作为限定名解析
    Symbol* findQualified(const std::string& qualifiedName) {
        size_t dotPos = qualifiedName.find('.');
        if (dotPos == std::string::npos) {
            // 不是限定名，使用普通查找
            return find(qualifiedName);
        }
        
        std::string moduleName = qualifiedName.substr(0, dotPos);
        std::string memberName = qualifiedName.substr(dotPos + 1);
        
        // 尝试作为模块成员查找
        Symbol* result = findInModule(moduleName, memberName);
        if (result) return result;
        
        // 如果不是模块限定符，回退到普通查找（可能是变量名包含点，虽然不应该）
        return find(qualifiedName);
    }

    // 查找符号（支持可见性检查）
    // requestingScope 用于判断是否有权访问 private 符号
    Symbol* find(const std::string& name, Scope* requestingScope = nullptr) {
        auto it = symbols.find(name);
        if (it != symbols.end()) {
            // 可见性检查：如果没有指定请求作用域，或者符号是 public，
            // 或者请求作用域是当前作用域的子作用域（可以访问父作用域的 private）
            if (requestingScope == nullptr || 
                it->second.visibility == Visibility::PUBLIC ||
                isDescendantOf(requestingScope)) {
                return &it->second;
            }
            // 不可见，继续向上查找（可能父作用域有同名 public 符号）
        }
        if (parent) return parent->find(name, requestingScope);
        return nullptr;
    }

    // 检查当前作用域是否是 requestingScope 的祖先（用于 private 可见性判断）
    bool isDescendantOf(Scope* requestingScope) const {
        Scope* s = requestingScope;
        while (s) {
            if (s == this) return true;
            s = s->parent;
        }
        return false;
    }

    Symbol* findLocal(const std::string& name) {
        auto it = symbols.find(name);
        return it != symbols.end() ? &it->second : nullptr;
    }

    // 重复声明检查：同名符号**在同一层**已存在则返回 false。
    //
    // 唯一的例外是 fromPrescan 占位符：它是 prescanTopLevel() 自己建的
    // （不是用户重复声明的），真正的声明走到时应当覆盖它 —— 所以返回
    // true 并用新符号替换。没有这一步，任何顶层 var/func/class 的首次
    // 声明都会被自己的 prescan 挡成「重复声明」。
    bool declare(const Symbol& sym) {
        if (Symbol* old = findLocal(sym.name)) {
            if (!old->fromPrescan) return false;
        }
        symbols[sym.name] = sym;
        // T05: 块级作用域泄漏检测 - 记录块内声明的变量名
        if (isBlockScope && (sym.kind == SymbolKind::VARIABLE || 
                             sym.kind == SymbolKind::CONSTANT ||
                             sym.kind == SymbolKind::PARAMETER)) {
            blockLocals.insert(sym.name);
        }
        return true;
    }

    // 注册模块导入（别名 -> 模块名）
    void registerModuleImport(const std::string& alias, const std::string& moduleName) {
        moduleImports[alias] = moduleName;
    }

    // 判断 alias 是否是（沿作用域链向上找到的）已导入模块的别名。
    // 与 findInModule 的第一步用同一张表、同一条走链规则，所以
    // findInModule 能查到的成员限定名，这里也认；查不到就不把它
    // 当模块限定名（交给普通变量/成员读取路径）。
    std::string* findModuleImport(const std::string& alias) {
        auto it = moduleImports.find(alias);
        if (it != moduleImports.end()) return &it->second;
        if (parent) return parent->findModuleImport(alias);
        return nullptr;
    }
};

struct SemanticError {
    std::string message;
    int line;
    int column;
    
    // 扩展的位置信息（用于更精确的错误定位）
    int endLine = 0;      // 结束行（0 表示未设置）
    int endColumn = 0;    // 结束列（0 表示未设置）
    bool hasParens = false; // 是否被括号包裹（来自 AST 节点）

    SemanticError(const std::string& msg, int ln, int col)
        : message(msg), line(ln), column(col) {}
    
    // 支持 AST 节点位置信息的构造函数
    SemanticError(const std::string& msg, int ln, int col, 
                  int eLn, int eCol, bool parens)
        : message(msg), line(ln), column(col), 
          endLine(eLn), endColumn(eCol), hasParens(parens) {}
};

// ===========================================================================
// 错误位置辅助结构 —— 用于从不同来源（Token 或 AST 节点）提取位置信息
// ===========================================================================
struct ErrorPosition {
    int line;
    int column;
    int endLine;
    int endColumn;
    bool hasParens;

    ErrorPosition() : line(0), column(0), endLine(0), endColumn(0), hasParens(false) {}
    
    explicit ErrorPosition(int ln, int col) 
        : line(ln), column(col), endLine(0), endColumn(0), hasParens(false) {}
    
    ErrorPosition(int ln, int col, int eLn, int eCol, bool parens)
        : line(ln), column(col), endLine(eLn), endColumn(eCol), hasParens(parens) {}
    
    // 从 Token 构造
    static ErrorPosition fromToken(const Token& tok) {
        return ErrorPosition(tok.line, tok.column, tok.line, 
                             tok.column + static_cast<int>(tok.text.length()), false);
    }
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
    // 当前所在函数写明的返回类型栈（UNKNOWN = 没写，不检查）。
    // 嵌套函数/匿名函数各自压一层，所以 `return` 的检查不会串到外层。
    std::vector<TypeKind> declaredReturnStack_;
    // struct 字段表：结构体名 → (字段名 → 声明类型)。
    // 只用于 `p.x = <孤立字面量>` 的检查；字段读、嵌套字段一律不查。
    std::unordered_map<std::string,
                       std::unordered_map<std::string, TypeKind>> structFields_;
    // 文件内**稳定**的变量类型：所有赋值都是同一类型的字面量（或同一 struct 的实例）。
    // 用于 `var b int = a` / `x = a` / `var b int = p.x` 的零误报检查。
    // 任何一个非字面量赋值都会把这个名字标成「不稳定」，之后一律不猜。
    std::unordered_map<std::string, TypeKind> stableTypes_;
    std::unordered_map<std::string, std::string> stableStructs_;
    // T05: 函数签名表（全局，支持前向引用）
    std::unordered_map<std::string, FunctionSignature> functionSignatures_;
    // 模块循环依赖检测：记录当前正在分析的模块调用栈
    std::vector<std::string> moduleStack_;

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

    // 原有的 addError 方法保持不变，确保向后兼容
    void addError(const std::string& msg, int line, int column) {
        errors.emplace_back(msg, line, column);
        if (error_callback) {
            error_callback(errors.back());
        }
    }
    
    // 新增：支持更精确位置信息的 addError 重载
    void addError(const std::string& msg, const ErrorPosition& pos) {
        errors.emplace_back(msg, pos.line, pos.column, 
                           pos.endLine, pos.endColumn, pos.hasParens);
        if (error_callback) {
            error_callback(errors.back());
        }
    }
    
    // 新增：便捷方法，从 Token 构造 ErrorPosition
    void addError(const std::string& msg, const Token& tok) {
        addError(msg, ErrorPosition::fromToken(tok));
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

    enum class ConversionCompatibility : uint8_t {
        SAFE,       // 无精度损失：相同类型，或 int 隐式提升为 FLOAT
        WARNING,    // 可能丢精度/范围：FLOAT 隐式降为 INT
        UNKNOWN,    // 动态类型无法在编译期判断
        INCOMPATIBLE,
    };

    ConversionCompatibility conversionCompatibility(TypeKind to, TypeKind from) const {
        if (to == TypeKind::UNKNOWN || from == TypeKind::UNKNOWN) {
            return ConversionCompatibility::UNKNOWN;
        }
        if (to == from) return ConversionCompatibility::SAFE;
        if (to == TypeKind::FLOAT && from == TypeKind::INT) {
            return ConversionCompatibility::SAFE;
        }
        if (to == TypeKind::INT && from == TypeKind::FLOAT) {
            return ConversionCompatibility::WARNING;
        }
        return ConversionCompatibility::INCOMPATIBLE;
    }

    bool isCompatible(TypeKind a, TypeKind b) const {
        // 该谓词供既有类型检查复用；narrowing 通过下方单独的 warningConversion 报告。
        if (a == TypeKind::UNKNOWN || b == TypeKind::UNKNOWN) return true;
        if (a == b) return true;
        return conversionCompatibility(a, b) != ConversionCompatibility::INCOMPATIBLE;
    }

    // 只报告已能确定两侧类型的 narrowing conversion，避免因 UNKNOWN 而制造噪声。
    void warnNarrowingConversion(TypeKind to, TypeKind from,
                                const Token& context) {
        if (conversionCompatibility(to, from) == ConversionCompatibility::WARNING) {
            addError("隐式 narrowing 转换：float 赋值给 int 可能丢失精度或溢出",
                     context.line, context.column);
        }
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

    // ── 循环依赖检测 ──────────────────────────────────────────────────────
    // 模块循环依赖检测：在模块加载前调用，检测是否形成循环
    // 返回 true 表示检测到循环依赖
    bool checkModuleCircularDep(const std::string& moduleName) {
        for (const auto& m : moduleStack_) {
            if (m == moduleName) return true;
        }
        return false;
    }

    // 将模块压入调用栈（开始分析）
    void pushModule(const std::string& moduleName) {
        moduleStack_.push_back(moduleName);
    }

    // 将模块弹出调用栈（分析完成）
    void popModule() {
        if (!moduleStack_.empty()) {
            moduleStack_.pop_back();
        }
    }

    // 获取当前模块栈的字符串表示（用于错误信息）
    std::string getModuleStackStr() const {
        std::string result;
        for (size_t i = 0; i < moduleStack_.size(); ++i) {
            if (i > 0) result += " -> ";
            result += moduleStack_[i];
        }
        return result;
    }

    // ===========================================================================
    // T05: 阶段1 - 收集函数签名（支持前向引用）
    //
    // 与原来的 prescanTopLevel() 的区别：
    // - 原机制：把所有名字（函数、变量）放入全局作用域，掩盖重复声明
    // - 新机制：只收集函数签名到独立表，不干扰作用域检查
    //
    // 为什么只收集函数：
    // - 函数可以互递归（A 调 B，B 调 A），需要前向引用
    // - 变量声明不做前向引用，保持严格顺序检查
    // ===========================================================================
    void collectFunctionSignatures(const std::vector<Token>& tokens) {
        const size_t n = tokens.size();
        // 「新语句从这里开始」吗？用于给 var 扫描划边界。
        //
        // 除了关键字形式，还要认**裸赋值** `x := 1` / `x = 1` —— 它以标识符
        // 开头，没有关键字可认。漏了它的话，`var a = 1` 那条扫描会越过
        // `b := 2` 继续往文件末尾走，把 b 漏登记（b 前面是 := 不是逗号，
        // 不满足「声明的名字」那个条件），于是 b 又报「未声明」。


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
                    const std::string& name = tokens[i + 1].text;

                    // 计算参数数量（用于重载检查）
                    size_t paramCount = 0;
                    size_t tempPos = i + 2;
                    if (tempPos < n && tokens[tempPos].kind == TokenKind::LPAREN) {
                        tempPos++;
                        while (tempPos < n && tokens[tempPos].kind != TokenKind::RPAREN) {
                            if (tokens[tempPos].kind == TokenKind::IDENTIFIER) {
                                paramCount++;
                            }
                            tempPos++;
                            if (tempPos < n && tokens[tempPos].kind == TokenKind::COMMA) {
                                tempPos++;
                            }
                        }
                    }

                    // 记录函数签名（不放入作用域，避免掩盖重复声明）
                    FunctionSignature sig;
                    sig.kind = (k == TokenKind::FUNC) ? SymbolKind::FUNCTION
                                                     : SymbolKind::CLASS;
                    sig.paramCount = paramCount;
                    sig.line = tokens[i + 1].line;
                    sig.column = tokens[i + 1].column;
                    functionSignatures_[name] = sig;
                }
                size_t body = findBodyBrace(i + 1);
                if (body >= n) break;
                i = skipBraces(body) + 1;
                continue;
            }

            i++;
        }
    }

// ═══════════════════════════════════════════════════════════════════════
// 前向引用：prescan 顶层名字（恢复 HEAD 的 fromPrescan 占位符机制）
//
// 预登记**顶层**的名字，让「函数体引用后面才声明的全局量」「类先声明
// 哪用谁（test_state_machine 的 return Green()）」「struct 先 new 再
// 声明（test_struct_decl 的 new(Early)）」都能通过 —— 这三类每一个都
// 只靠上面的 collectFunctionSignatures() 接不住：普通标识符解析只走
// current_scope->find()，那张签名表没有任何查找者会读。
//
// 为什么必须回到 HEAD 的机制（fromPrescan 占位符 + 覆盖式 declare），
// 而不是给查找加一条回查 functionSignatures_ 的路：
//
//   * 只回查函数/类名，接不住变量：test_forward_ref 的 `later()` 引用
//     后面才声明的 `var top`、`bv = 44`、`sv := 33` 一类，编译器侧
//     （Compiler::prescanGlobals）一直承认这种写法，语义层拒绝它就是
//     「参考实现比后端宽松」的分歧 —— 而 test_forward_ref 恰恰钉住
//     语义层必须与参考实现一致。
//   * 真重复声明的红线不受损：占位符只在 analyze 前存在，真正的
//     声明第一次进来就覆盖它；第二次则撞上**实**符号，declare()
//     返回 false 照样报错（Scope::declare 的注释）。
//
// 只登记顶层：函数体内的局部量由 pushScope/declareLocal 管，把它们提到
// 全局会掩盖真正的「未声明」错误。判定「顶层」靠跳声明体 —— 和
// Compiler::prescanGlobals 同一套办法。
// ═══════════════════════════════════════════════════════════════════════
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
                // FUNC 占位符带上真实参数数：T06 的重载判据读
                // existingFunc->paramCount == paramCount，占位符若是 0，
                // 零参函数的真正声明会被误判成重名提前报错。
                // collectFunctionSignatures() 在 analyze() 里恰好先跑，
                // 这张表的 paramCount 就是最省的数法。
                auto it = functionSignatures_.find(s.name);
                if (it != functionSignatures_.end()) {
                    s.paramCount = it->second.paramCount;
                }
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
    //
    // ── 2026-10-11 重构：类型检查集成到遍历中 ──────────────────────────
    //
    // 【原设计】独立的一遍扫描（runTypeCheck）重新遍历整个 token 流，导致：
    //   1. 重复遍历（O(2n)）
    //   2. 信息丢失（无法利用已构建的作用域链和符号表）
    //   3. 不一致风险（两套类型系统可能产生不同结论）
    //
    // 【新设计】类型检查已通过以下机制集成到遍历中：
    //   1. 类型推断：analyzeExpression 系列函数在遍历表达式时推断类型，
    //      通过 TypeKind& type 出参返回，并存入符号表（Symbol::type）
    //   2. 作用域共享：所有类型信息存储在 Scope 结构的 Symbol 中，
    //      通过 current_scope->find() 查找，无需独立类型表
    //   3. 实时检查：analyzeVarDecl / analyzeAssignment / analyzeReturn
    //      等函数在遍历过程中实时调用 analyzeExpression 并检查类型
    //
    // 【变更】runTypeCheck 的实现保留在 TypeChecker.hpp 中（作为可选工具），
    // 但不再从 analyze() 中调用。如需启用高级检查（标注检查、内建实参检查），
    // 可通过环境变量 EKO_TYPE_STATS=1 或外部调用 getTypeCheckStats() 获取统计。
    //
    // 【验证】以下测试用例验证类型检查已集成：
    //   - var x = 1; print(x)              → x 类型为 INT，通过符号表查找
    //   - var s = "a"; s = append(s, 1)    → append 实参检查（可选）
    //   - func f() { return 5 }            → 返回类型推断并存入符号表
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

        // ---- 预检：除数为字面量 0 ----
        //
        // （select 已支持，见 analyzeSelect；try/catch 见 analyzeTry。）
        for (size_t i = 0; i < tokens.size(); ++i) {
            const Token& t = tokens[i];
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
                    // 使用 ErrorPosition 传递更精确的位置信息
                    addError("除数是字面量 0：除零是错误，不能静默返回 0"
                             "（C++ 中整数除零是未定义行为）",
                             ErrorPosition::fromToken(tokens[d]));
                    return false;
                }
            }
        }

        pushScope();

        // 阶段1：收集函数签名（支持前向引用）
        // 只收集函数/类签名到独立表，不干扰作用域检查
        collectFunctionSignatures(tokens);

        // 阶段1.5：预登记顶层名字（变量 / 函数 / 类 / struct）为占位符，
        // 让「函数体引用后面才声明的全局量」能解析。必须在 pushScope()
        // 之后（要写进当前这一层）、内建符号与主循环之前 —— 与 HEAD 的
        // 顺序一致。占位符会在 analyze 走到真正的声明时被覆盖（不报重名）。
        prescanTopLevel(tokens);

        // 阶段1.6：struct 字段表 + 「稳定类型」预扫（变量到变量 / 字段读检查用）。
        prescanStableTypes(tokens);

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

        // M4：类型检查已集成到遍历中（2026-10-11 重构）
        //
        // 【原设计】在这里调用 runTypeCheck(tokens) 独立扫描一遍 token 流。
        // 【新设计】类型检查已通过以下机制集成到上述遍历中：
        //   1. analyzeVarDecl / analyzeShortVarDecl 在遍历变量声明时调用
        //      analyzeExpression 推断类型，并存入符号表（Symbol::type）
        //   2. analyzeAssignment 在遍历赋值语句时调用 analyzeExpression
        //      检查右侧表达式类型，并与符号表中的类型对比
        //   3. analyzeReturn 在遍历 return 语句时调用 analyzeExpression
        //      推断返回类型，供后续函数签名检查使用
        //   4. 所有类型信息存储在 Scope 结构的 Symbol 中，通过
        //      current_scope->find() 查找，无需独立类型表
        //
        // 因此，遍历时已实时完成类型检查和推断，无需额外的独立扫描。
        // 如需启用高级检查（标注检查、内建实参检查），设置环境变量：
        //   EKO_TYPE_STATS=1 ./ekoc prog.eko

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

            case TokenKind::TRY:
                return analyzeTry(tokens, pos);

            case TokenKind::SELECT:
                return analyzeSelect(tokens, pos);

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
                    sym.visibility = Visibility::PUBLIC; // 模块默认公开
                    current_scope->declare(sym);
                    
                    // 注册模块导入，支持 module.name 路径限定符
                    current_scope->registerModuleImport(moduleName, moduleName);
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

            case TokenKind::MATCH:
                // L7 模式匹配。见 analyzeMatch 的注释：为什么这里必须专门处理，
                // 而不是让 default 分支的 `return pos + 1` 蒙过去。
                return analyzeMatch(tokens, pos);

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

    // ── 类型标注检查（第一刀：只查字面量初始值）──
    //
    // 本语言是动态类型：`var x int = "s"` 在运行期就是字符串，标注只是注释。
    // 这里对**字面量初始值**做一次零误报的检查：标注与字面量类型不同就报错。
    // 非字面量（函数调用、变量）一律不猜 —— 与项目「宁可少拦不要误报」一致。
    static TypeKind annotationKind(const Token& t) {
        if (t.kind != TokenKind::IDENTIFIER) return TypeKind::UNKNOWN;
        const std::string& s = t.text;
        if (s == "int" || s == "int8" || s == "int16" || s == "int32" ||
            s == "int64" || s == "uint" || s == "uint8" || s == "uint16" ||
            s == "uint32" || s == "uint64" || s == "byte" || s == "rune")
            return TypeKind::INT;
        if (s == "float" || s == "float32" || s == "float64") return TypeKind::FLOAT;
        if (s == "string" || s == "str") return TypeKind::STRING;
        if (s == "bool") return TypeKind::BOOL;
        return TypeKind::UNKNOWN;   // any / chan / map / list / ... 不检查
    }
    static TypeKind literalKind(const Token& t) {
        switch (t.kind) {
            case TokenKind::INT:    return TypeKind::INT;
            case TokenKind::FLOAT:  return TypeKind::FLOAT;
            case TokenKind::STRING: return TypeKind::STRING;
            case TokenKind::TRUE: case TokenKind::FALSE: return TypeKind::BOOL;
            case TokenKind::NIL:    return TypeKind::NIL;
            default:                return TypeKind::UNKNOWN;
        }
    }
    static const char* typeKindName(TypeKind k) {
        switch (k) {
            case TypeKind::NIL:    return "nil";
            case TypeKind::BOOL:   return "bool";
            case TypeKind::INT:    return "int";
            case TypeKind::FLOAT:  return "float";
            case TypeKind::STRING: return "string";
            default:               return "unknown";
        }
    }

    // 形参列表：`(name [Type], name [Type], ...)` → 名字 + 声明类型。
    //
    // 以前这个循环把**每个** IDENTIFIER 都登记成形参，于是
    //     func f(a int) { ... }
    // 里 `int` 也成了一个形参（paramCount 变成 2），而且 `int` 的标注
    // 根本没被记录。这里把「名字 + 可选类型」拆开，判据与 skipTypeExpr 一致：
    // 类型位置只认内建类型名 / chan / 已声明的 class。
    static bool looksLikeParamType(const std::vector<Token>& tokens, size_t at,
                                   Scope* scope) {
        if (at >= tokens.size()) return false;
        if (tokens[at].kind == TokenKind::CHAN) return true;
        if (tokens[at].kind != TokenKind::IDENTIFIER) return false;
        if (ekoIsTypeName(tokens[at].text)) return true;
        Symbol* s = scope ? scope->find(tokens[at].text) : nullptr;
        return s && s->kind == SymbolKind::CLASS;
    }

    size_t parseParamList(const std::vector<Token>& tokens, size_t pos,
                          std::vector<std::pair<std::string, TypeKind>>& out) {
        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::LPAREN) return pos;
        ++pos;
        while (pos < tokens.size() && tokens[pos].kind != TokenKind::RPAREN) {
            if (tokens[pos].kind != TokenKind::IDENTIFIER) { ++pos; continue; }
            Token ptok = tokens[pos];
            ++pos;
            TypeKind pk = TypeKind::UNKNOWN;
            AnnType pa = parseAnnType(tokens, pos);
            if (pa.kind != TypeKind::UNKNOWN) {
                pk = pa.kind;
                pos = pa.next;
            }
            out.push_back({ptok.text, pk});
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) ++pos;
        }
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) ++pos;
        return pos;
    }

    // 初始值里能**确定**的类型，只认两种形状：
    //   · 单个字面量                    `var x int = 1`
    //   · 一次已知返回类型的调用        `var x int = f()` / `var x int = int(y)`
    // 变量 / 任意表达式一律 UNKNOWN：本语言是动态类型，变量可以被改成别的
    // 类型，按「声明时的类型」猜会产生误报。
    TypeKind callResultType(const std::string& name) const {
        Symbol* s = const_cast<Scope*>(current_scope)->find(name);
        if (s && s->kind == SymbolKind::FUNCTION) return s->declaredReturn;
        // 内建转换函数：返回值就是转换目标类型
        if (name == "int" || name == "int8" || name == "int16" || name == "int32" ||
            name == "int64" || name == "uint" || name == "uint8" ||
            name == "uint16" || name == "uint32" || name == "uint64" ||
            name == "byte" || name == "rune")
            return TypeKind::INT;
        if (name == "float" || name == "float32" || name == "float64")
            return TypeKind::FLOAT;
        if (name == "string") return TypeKind::STRING;
        return TypeKind::UNKNOWN;
    }
    TypeKind initializerKnownType(const std::vector<Token>& tokens, size_t start,
                                  size_t end) const {
        if (start >= end) return TypeKind::UNKNOWN;
        if (end - start == 1) {
            TypeKind lit = literalKind(tokens[start]);
            if (lit != TypeKind::UNKNOWN) return lit;
            // 变量：只有「全文件所有赋值都是同一类型字面量」时才认（见 prescanStableTypes）
            if (tokens[start].kind == TokenKind::IDENTIFIER) {
                auto it = stableTypes_.find(tokens[start].text);
                if (it != stableTypes_.end()) return it->second;
            }
            return TypeKind::UNKNOWN;
        }
        // `p.x`：p 的类型稳定且字段类型已知才认
        if (end - start == 3 && tokens[start].kind == TokenKind::IDENTIFIER &&
            tokens[start + 1].kind == TokenKind::DOT &&
            tokens[start + 2].kind == TokenKind::IDENTIFIER) {
            auto sit = stableStructs_.find(tokens[start].text);
            if (sit != stableStructs_.end()) {
                auto fit = structFields_.find(sit->second);
                if (fit != structFields_.end()) {
                    auto f = fit->second.find(tokens[start + 2].text);
                    if (f != fit->second.end()) return f->second;
                }
            }
            return TypeKind::UNKNOWN;
        }
        if (tokens[start].kind == TokenKind::IDENTIFIER &&
            start + 1 < end && tokens[start + 1].kind == TokenKind::LPAREN) {
            int depth = 0;
            for (size_t q = start + 1; q < end; ++q) {
                if (tokens[q].kind == TokenKind::LPAREN) ++depth;
                else if (tokens[q].kind == TokenKind::RPAREN) {
                    if (--depth == 0)
                        return (q + 1 == end) ? callResultType(tokens[start].text)
                                              : TypeKind::UNKNOWN;
                }
            }
        }
        return TypeKind::UNKNOWN;
    }

    // 调用点的**字面量实参**检查：只比对「位置对齐、整段就是一个字面量」
    // 的实参。非字面量一律不猜（动态类型下变量类型随时可变）。
    void checkCallArgLiterals(const std::vector<Token>& tokens, size_t lparen,
                              const Symbol* fn) {
        if (!fn || fn->kind != SymbolKind::FUNCTION || fn->paramTypes.empty()) return;
        std::vector<std::pair<size_t, size_t>> spans;
        size_t p = lparen + 1;
        int depth = 0;
        size_t start = p;
        while (p < tokens.size()) {
            TokenKind k = tokens[p].kind;
            if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET ||
                k == TokenKind::LBRACE) ++depth;
            else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET ||
                     k == TokenKind::RBRACE) {
                if (depth == 0) { spans.push_back({start, p}); break; }
                --depth;
            } else if (k == TokenKind::COMMA && depth == 0) {
                spans.push_back({start, p});
                start = p + 1;
            }
            ++p;
        }
        if (spans.size() != fn->paramTypes.size()) return;   // 可能是重载
        for (size_t i = 0; i < spans.size(); ++i) {
            TypeKind want = fn->paramTypes[i];
            if (want == TypeKind::UNKNOWN) continue;
            size_t s = spans[i].first, e = spans[i].second;
            if (s >= e || e - s != 1) continue;              // 只认单 token 字面量
            TypeKind got = literalKind(tokens[s]);
            if (got == TypeKind::UNKNOWN || got == want) continue;
            addError("实参类型不匹配：函数 '" + fn->name + "' 的第 " +
                     std::to_string(i + 1) + " 个参数声明为 " + typeKindName(want) +
                     "，这里传入 " + typeKindName(got),
                     tokens[s].line, tokens[s].column);
        }
    }

    // 初始值是某个 struct 的实例吗？只认两种**精确形状**：
    //     Point()        三个 token
    //     new(Point)     四个 token
    // 其余写法一律返回空 —— 猜错会拿别的结构体的字段表去比，产生误报。
    std::string structInstanceOf(const std::vector<Token>& tokens, size_t start,
                                 size_t end) const {
        auto isStruct = [&](const std::string& n) {
            return structFields_.count(n) > 0;
        };
        if (end - start == 3 &&
            tokens[start].kind == TokenKind::IDENTIFIER &&
            tokens[start + 1].kind == TokenKind::LPAREN &&
            tokens[start + 2].kind == TokenKind::RPAREN &&
            isStruct(tokens[start].text))
            return tokens[start].text;
        if (end - start == 4 &&
            tokens[start].kind == TokenKind::IDENTIFIER &&
            tokens[start].text == "new" &&
            tokens[start + 1].kind == TokenKind::LPAREN &&
            tokens[start + 2].kind == TokenKind::IDENTIFIER &&
            tokens[start + 3].kind == TokenKind::RPAREN &&
            isStruct(tokens[start + 2].text))
            return tokens[start + 2].text;
        return {};
    }

    // `append` 的第一个实参必须是数组：只拦「孤立的标量字面量」。
    //
    // 为什么只查 append：`len/has/cap/delete` 对非容器的**降级返回值**是
    // **被测试钉死的语言行为**（test_cap_semantics §9 明确写「非容器返回 0，
    // 不报错（与 len 同款降级）」，test_delete 甚至专门测 delete("abc", 0)
    // 和 delete(nil, 0)）。把它们改判成错误会推翻既有语义。
    //
    // 而 `append("s", 1)` 是另一回事：实测得到 `[1]` —— 原字符串被**丢掉**，
    // 既不是降级也不是保留，只是静默给出一个与输入无关的结果。没有正当写法
    // 需要这个行为。`append(nil, x)` 放行（对应 Go 的「向 nil 切片追加」）。
    void checkBuiltinArgKinds(const std::string& name,
                              const std::vector<Token>& tokens, size_t lparen) {
        if (name != "append") return;
        size_t p = lparen + 1;
        int depth = 0;
        size_t end = tokens.size();
        while (p < tokens.size()) {
            TokenKind k = tokens[p].kind;
            if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET ||
                k == TokenKind::LBRACE) ++depth;
            else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET ||
                     k == TokenKind::RBRACE) {
                if (depth == 0) { end = p; break; }
                --depth;
            } else if (k == TokenKind::COMMA && depth == 0) {
                end = p;
                break;
            }
            ++p;
        }
        if (end == tokens.size() || end != lparen + 2) return;   // 只认单 token 实参
        TypeKind got = literalKind(tokens[lparen + 1]);
        if (got == TypeKind::UNKNOWN || got == TypeKind::NIL) return;
        addError("实参类型不匹配：'append' 的第 1 个实参应当是数组，这里传入 " +
                 std::string(typeKindName(got)) +
                 "。append 不会报错，只会丢掉这个值、返回一个只含新元素的数组",
                 tokens[lparen + 1].line, tokens[lparen + 1].column);
    }

    // ── 类型标注解析（标量 / chan / []T / [N]T / map[K]V）──
    //
    // 返回「标注结构 + 结束下标」。kind==UNKNOWN 表示这里不是类型。
    // 容器标注是本轮新增的**语法**能力：`var a []int = [1,2]`。
    struct AnnType {
        TypeKind kind = TypeKind::UNKNOWN;
        TypeKind elem = TypeKind::UNKNOWN;   // 数组元素 / map 值
        TypeKind key = TypeKind::UNKNOWN;    // map 键
        size_t next = 0;
    };
    AnnType parseAnnType(const std::vector<Token>& tokens, size_t pos) const {
        AnnType a;
        a.next = pos;
        if (pos >= tokens.size()) return a;
        if (tokens[pos].kind == TokenKind::LBRACKET) {
            size_t p = pos + 1;
            if (p < tokens.size() && tokens[p].kind == TokenKind::INT) ++p;   // [N]
            if (p >= tokens.size() || tokens[p].kind != TokenKind::RBRACKET) {
                a.next = pos;
                return a;
            }
            ++p;
            AnnType inner = parseAnnType(tokens, p);
            if (inner.kind == TypeKind::UNKNOWN) { a.next = pos; return a; }
            a.next = inner.next;
            a.kind = TypeKind::ARRAY;
            a.elem = (inner.kind == TypeKind::ARRAY || inner.kind == TypeKind::MAP)
                         ? TypeKind::UNKNOWN : inner.kind;
            return a;
        }
        if (tokens[pos].kind == TokenKind::IDENTIFIER && tokens[pos].text == "map" &&
            pos + 1 < tokens.size() && tokens[pos + 1].kind == TokenKind::LBRACKET) {
            size_t p = pos + 2;
            AnnType k = parseAnnType(tokens, p);
            if (k.kind == TypeKind::UNKNOWN || k.next >= tokens.size() ||
                tokens[k.next].kind != TokenKind::RBRACKET) {
                a.next = pos;
                return a;
            }
            AnnType v = parseAnnType(tokens, k.next + 1);
            if (v.kind == TypeKind::UNKNOWN) { a.next = pos; return a; }
            a.next = v.next;
            a.kind = TypeKind::MAP;
            a.key = k.kind;
            a.elem = (v.kind == TypeKind::ARRAY || v.kind == TypeKind::MAP)
                         ? TypeKind::UNKNOWN : v.kind;
            return a;
        }
        if (tokens[pos].kind == TokenKind::CHAN) {
            size_t p = pos + 1;
            if (p < tokens.size() && tokens[p].kind == TokenKind::IDENTIFIER &&
                ekoIsTypeName(tokens[p].text)) ++p;
            a.next = p;
            a.kind = TypeKind::CHANNEL;
            return a;
        }
        if (tokens[pos].kind == TokenKind::IDENTIFIER && ekoIsTypeName(tokens[pos].text)) {
            a.kind = annotationKind(tokens[pos]);
            a.next = pos + 1;
            return a;
        }
        return a;
    }
    static bool annEndsDecl(const std::vector<Token>& tokens, size_t at) {
        if (at >= tokens.size()) return true;
        TokenKind k = tokens[at].kind;
        return k == TokenKind::ASSIGN || k == TokenKind::SEMICOLON ||
               k == TokenKind::END || k == TokenKind::RBRACE;
    }

    // 数组字面量元素检查：`[a, b, c]` 里每个**孤立字面量**元素与 elem 比对。
    void checkArrayLiteral(const std::vector<Token>& tokens, size_t start,
                           size_t end, TypeKind elem, const Token& at) {
        if (elem == TypeKind::UNKNOWN) return;
        if (start >= end || tokens[start].kind != TokenKind::LBRACKET) return;
        int depth = 0;
        size_t elemStart = start + 1;
        for (size_t p = start; p < end; ++p) {
            TokenKind k = tokens[p].kind;
            if (k == TokenKind::LBRACKET || k == TokenKind::LPAREN ||
                k == TokenKind::LBRACE) { ++depth; continue; }
            if (k == TokenKind::RBRACKET || k == TokenKind::RPAREN ||
                k == TokenKind::RBRACE) {
                --depth;
                if (depth == 0) {
                    checkLiteralSpan(tokens, elemStart, p, elem, at, "数组元素");
                    return;
                }
                continue;
            }
            if (k == TokenKind::COMMA && depth == 1) {
                checkLiteralSpan(tokens, elemStart, p, elem, at, "数组元素");
                elemStart = p + 1;
            }
        }
    }
    // map 字面量：`{"k": v, ...}`；键/值都只查孤立字面量。
    void checkMapLiteral(const std::vector<Token>& tokens, size_t start,
                         size_t end, TypeKind key, TypeKind val, const Token& at) {
        if (key == TypeKind::UNKNOWN && val == TypeKind::UNKNOWN) return;
        if (start >= end || tokens[start].kind != TokenKind::LBRACE) return;
        int depth = 0;
        size_t entryStart = start + 1;
        auto checkEntry = [&](size_t s, size_t e) {
            if (s >= e) return;
            // key : value
            size_t colon = e;
            int d = 0;
            for (size_t p = s; p < e; ++p) {
                if (tokens[p].kind == TokenKind::LPAREN ||
                    tokens[p].kind == TokenKind::LBRACKET ||
                    tokens[p].kind == TokenKind::LBRACE) ++d;
                else if (tokens[p].kind == TokenKind::RPAREN ||
                         tokens[p].kind == TokenKind::RBRACKET ||
                         tokens[p].kind == TokenKind::RBRACE) --d;
                else if (tokens[p].kind == TokenKind::COLON && d == 0) { colon = p; break; }
            }
            if (colon == e) return;
            checkLiteralSpan(tokens, s, colon, key, at, "map 键");
            checkLiteralSpan(tokens, colon + 1, e, val, at, "map 值");
        };
        for (size_t p = start; p < end; ++p) {
            TokenKind k = tokens[p].kind;
            if (k == TokenKind::LBRACE || k == TokenKind::LPAREN ||
                k == TokenKind::LBRACKET) { ++depth; continue; }
            if (k == TokenKind::RBRACE || k == TokenKind::RPAREN ||
                k == TokenKind::RBRACKET) {
                --depth;
                if (depth == 0) { checkEntry(entryStart, p); return; }
                continue;
            }
            if (k == TokenKind::COMMA && depth == 1) {
                checkEntry(entryStart, p);
                entryStart = p + 1;
            }
        }
    }
    void checkLiteralSpan(const std::vector<Token>& tokens, size_t s, size_t e,
                          TypeKind want, const Token& at, const char* what) {
        if (want == TypeKind::UNKNOWN || e <= s || e - s != 1) return;
        TypeKind got = literalKind(tokens[s]);
        if (got == TypeKind::UNKNOWN || got == want) return;
        addError(std::string(what) + "类型不匹配：声明为 " + typeKindName(want) +
                 "，这里是 " + typeKindName(got),
                 tokens[s].line > 0 ? tokens[s].line : at.line,
                 tokens[s].line > 0 ? tokens[s].column : at.column);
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

        // 可选类型标注：标量 / chan / []T / [N]T / map[K]V。
        // 容器标注是本轮新增语法；标量标注沿用原判定（标注后必须紧跟 `=` 等）。
        AnnType ann;
        {
            AnnType probe = parseAnnType(tokens, pos);
            if (probe.kind != TypeKind::UNKNOWN && annEndsDecl(tokens, probe.next))
                ann = probe;
        }
        TypeKind annKind = ann.kind;
        if (ann.kind != TypeKind::UNKNOWN) pos = ann.next;

        Symbol sym;
        sym.name = nameTok.text;
        sym.kind = isConst ? SymbolKind::CONSTANT : SymbolKind::VARIABLE;
        sym.scope_level = current_scope->level;
        sym.line = nameTok.line;
        sym.column = nameTok.column;
        sym.declaredType = annKind;
        sym.elemType = ann.elem;
        sym.keyType = ann.key;

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::ASSIGN) {
            pos++;
            size_t initStart = pos;
            TypeKind exprType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, exprType);
            sym.type = exprType;
            sym.structName = structInstanceOf(tokens, initStart, pos);
            TypeKind known = initializerKnownType(tokens, initStart, pos);
            if (ann.kind == TypeKind::ARRAY)
                checkArrayLiteral(tokens, initStart, pos, ann.elem, nameTok);
            else if (ann.kind == TypeKind::MAP)
                checkMapLiteral(tokens, initStart, pos, ann.key, ann.elem, nameTok);
            if (annKind != TypeKind::UNKNOWN && known != TypeKind::UNKNOWN &&
                annKind != known) {
                addError("类型不匹配：变量 '" + sym.name + "' 标注为 " +
                         typeKindName(annKind) + "，初始值是 " +
                         typeKindName(known) +
                         "。本语言按初始值决定运行期类型；要么改初始值，要么去掉标注",
                         nameTok.line, nameTok.column);
            }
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
        size_t initStart = pos;
        pos = analyzeExpression(tokens, pos, exprType);
        sym.type = exprType;
        sym.structName = structInstanceOf(tokens, initStart, pos);

        // Go 风格 `:=` 的重复声明判定。
        //
        // 和 analyzeVarDecl 不同的一点：VM 与 native 的运行时语义里，
        // `:=` 对**同层已存在的普通变量**就是重新赋值（实测
        // `x := 1; x := 2` 用 --skip-semantic 编译运行，正确打出 2；
        // HEAD 语义层报重名纯粹是「检查器比三套实现都严」的分歧）。
        // test_multi_assign 的 q1/q2 双行正好踩在这里：
        //     q1, q2 := two()   ← 第 64 行先解构出 q2
        //     var p2, q2 := side()   ← 第 109 行按普通 := 重新绑定 q2
        // 所以普通 VARIABLE 同层重名不报错，直接覆盖（重开类型也要跟着
        // 初始化式走）。其余种类照旧红线：const 重赋值、函数/类名重绑
        // 都是真实错误。
        Symbol* existing = current_scope->findLocal(sym.name);
        if (existing && existing->kind == SymbolKind::VARIABLE && !existing->fromPrescan) {
            // 同层普通变量：`:=` = 重新赋值。类型交给本次初始化式。
            existing->type = sym.type;
            existing->structName = sym.structName;
        } else if (!current_scope->declare(sym)) {
            Symbol* old = current_scope->findLocal(sym.name);
            addError("变量 '" + sym.name + "' 已经在第 " +
                     std::to_string(old->line) + " 行声明过了，不能重复声明",
                     sym.line, sym.column);
        }

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
            pos++;
        }

        return pos;
    }

    // ── L3：内建函数名是保留名（06 号报告 docs/tech/13 §11.1）─────────
    //
    // 从 pos（**函数名之后**、参数表之前）跳到函数体配对 '}' 的下一个 token，
    // 用来在「已经决定这个 func 声明要报错」之后干净地跳过整条声明 ——
    // 直接 return pos 会让外层语句循环从参数表中间接着分析，吐出一串
    // 由错误位置派生出来的假诊断。括号不配对时退化成扫到末尾，
    // 与 checkNoGcLifetime 里的 matchBrace 同策略（那里也是把括号问题
    // 交给别的检查去报）。
    static size_t skipFuncDeclRest(const std::vector<Token>& tokens, size_t pos) {
        size_t open = pos;
        while (open < tokens.size() && tokens[open].kind != TokenKind::LBRACE &&
               tokens[open].kind != TokenKind::SEMICOLON) {
            ++open;
        }
        // 没有函数体（`func port(b, v)` 后面直接换行）：跳过分号即可。
        if (open >= tokens.size() || tokens[open].kind != TokenKind::LBRACE) {
            return (open < tokens.size() && tokens[open].kind == TokenKind::SEMICOLON)
                       ? open + 1 : open;
        }
        int depth = 0;
        for (; open < tokens.size(); ++open) {
            if (tokens[open].kind == TokenKind::LBRACE) {
                depth++;
            } else if (tokens[open].kind == TokenKind::RBRACE && --depth == 0) {
                return open + 1;
            }
        }
        return tokens.size();
    }

    // isMethod = true 表示这是 `class` 体里的方法（由 analyzeClass 传进来）。
    //
    // 为什么方法要豁免：类方法只能经 `obj.name(...)` 调用，而那条路在
    // Compiler::parsePostfix 里直接发 OP_METHOD_CALL（Compiler.hpp:1210），
    // **完全不经过 parseBuiltinCall**，也就完全不看内建名字表。所以
    // `class C { func close(c) { ... } }` 现在是能正常工作的，
    // 用内建名报错就是误伤（requirement：只对真正的内建名报错）。
    // 反过来，裸名函数（包括嵌套在函数体里的 func）在解析调用点时
    // 一律按名字查表，顶不掉就是静默替换，必须拦。
    size_t analyzeFuncDecl(const std::vector<Token>& tokens, size_t pos,
                           bool isMethod = false) {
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

        // ── 保留名检查：与内建函数同名 ─────────────────────────────────
        //
        // 症状（docs/tech/13 §11.1）：
        //     func port(b, v) { b["port"] = v  return b }
        //     var r = port({}, 1)
        //     print(r)          // -1，不是 {port: 1}
        // 声明照常通过，调用点却被编译成内建 `port`（OP_TASK_PORT，返回
        // 当前协程端口号，没有就是 -1）。无报错、无警告 —— 症状是
        // 「函数被调用了，但返回了莫名其妙的东西」，排查方向极易跑偏。
        //
        // 判据取 `ekoIsBuiltin()`（core/Builtins.hpp 的**唯一**内建名表），
        // 而不是查符号表：`Compiler::isBuiltinName()` 就是这个函数，
        // `parseTerm` 里「标识符后面紧跟 '('」的分支（Compiler.hpp:965）
        // 靠它决定走不走 parseBuiltinCall。也就是说凡是这张表里的名字，
        // 裸名调用**必然**编译成内建调用，没有例外 —— 所以要拦的集合
        // 恰好等于这张表，不多报也不少报。
        // `ekoMathArity`（libm）是这张表的子集，不另作判据。
        if (!isMethod && ekoIsBuiltin(nameTok.text)) {
            addError("函数名 '" + nameTok.text + "' 与内建函数冲突，请改名。"
                     "内建函数名是保留名：编译器把所有 `名字(...)` 形式的调用"
                     "一律编译成内建调用（同名的用户函数会被静默顶掉），"
                     "所以这里必须换个名字，比如 'setPort' / 'myClose'。"
                     "想保留这个名字的话，用变量而不是函数"
                     "（变量只在不带括号时按变量解析）",
                     nameTok.line, nameTok.column);
            return skipFuncDeclRest(tokens, pos);
        }

        Symbol funcSym;
        funcSym.name = nameTok.text;
        funcSym.kind = SymbolKind::FUNCTION;
        funcSym.type = TypeKind::FUNCTION;
        funcSym.scope_level = current_scope->level;
        funcSym.line = nameTok.line;
        funcSym.column = nameTok.column;

        // T06: 重载解析 - 先解析参数列表，收集参数数量
        //
        // VERSION: 形参可以带类型标注（`func f(a int, b string) int`）。
        // 老实现按 IDENTIFIER 数个数，`a int` 会被数成 2 个形参；同时类型名
        // 会被登记成形参。现在统一走 parseParamList：它把「名字 + 可选类型」
        // 拆开，并把类型记进 funcSym.paramTypes（供调用点检查）。
        std::vector<std::pair<std::string, TypeKind>> params;
        size_t afterParams = parseParamList(tokens, pos, params);
        size_t paramCount = params.size();

        // 可选返回类型：`)` 后面紧跟类型表达式、再跟 `{`。
        TypeKind retAnn = TypeKind::UNKNOWN;
        {
            AnnType ra = parseAnnType(tokens, afterParams);
            if (ra.kind != TypeKind::UNKNOWN) {
                retAnn = ra.kind;
                afterParams = ra.next;
            }
        }

        // T06: 检查同名函数是否存在，比较参数数量
        // fromPrescan 占位符不算：它就是本函数自己的 prescan 登记，
        // 而 prescan 的 paramCount 正是照本函数数出来的 —— 不排除的
        // 话，每个顶层函数的首次声明都会被自己的占位符误判成重名。
        Symbol* existingFunc = current_scope->find(funcSym.name);
        if (existingFunc && existingFunc->kind == SymbolKind::FUNCTION &&
            !existingFunc->fromPrescan) {
            // 同名函数存在，检查参数数量是否相同
            // 注意：当前 ekolang 不支持参数类型声明，只能用参数数量区分
            // 如果参数数量相同，认为是真正的重复声明
            if (existingFunc->paramCount == paramCount) {
                addError("函数 '" + funcSym.name + "' 已经声明过了，不能重复声明",
                         funcSym.line, funcSym.column);
                return pos; // 直接返回，不继续执行
            }
            // 否则允许重载（参数数量不同）
        }

        // T06: 存储参数数量到函数符号
        funcSym.paramCount = paramCount;
        // 形参声明类型 + 返回类型标注（UNKNOWN = 不检查）
        for (const auto& p : params) funcSym.paramTypes.push_back(p.second);
        funcSym.declaredReturn = retAnn;

        if (!current_scope->declare(funcSym)) {
            // declare 失败但不是因为参数数量相同，可能是其他原因（如 prescan 占位符）
            // 这里不报错，让 declare 处理
        }

        pushScope();
        // T05: 函数作用域不是块级作用域（只有 if/while/for/switch 等才是）
        current_scope->isBlockScope = false;

        pos = afterParams;   // 跳过形参列表和（可选的）返回类型
        for (const auto& p : params) {
            Symbol param;
            param.name = p.first;
            param.kind = SymbolKind::PARAMETER;
            param.type = p.second;          // 声明类型：调用点检查要用
            param.declaredType = p.second;  // 函数体内赋值也用同一份
            param.scope_level = current_scope->level;
            param.line = nameTok.line;
            param.column = nameTok.column;
            current_scope->declare(param);
        }

        size_t bodyStart = pos;
        declaredReturnStack_.push_back(retAnn);
        pos = analyzeBlock(tokens, pos);
        declaredReturnStack_.pop_back();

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
                // isMethod = true：方法走 `obj.name(...)`，不发 OP_METHOD_CALL
                // 之外还要过内建名表，所以豁免保留名检查（见 analyzeFuncDecl 注释）。
                pos = analyzeFuncDecl(tokens, pos, /*isMethod=*/true);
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

        // 单条件形式：`for cond { }` / `for (cond) { }` / 无限循环 `for { }`。
        // 判据同 Compiler::parseFor：到循环体 '{' 之前没有 ';'。
        {
            size_t q = pos;
            if (q < tokens.size() && tokens[q].kind == TokenKind::LPAREN) ++q;
            int depth = 0;
            bool single = true;
            for (; q < tokens.size(); ++q) {
                TokenKind k = tokens[q].kind;
                if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET) ++depth;
                else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET) {
                    if (depth > 0) --depth;
                } else if (k == TokenKind::LBRACE && depth == 0) {
                    break;
                } else if (k == TokenKind::SEMICOLON && depth == 0) {
                    single = false;
                    break;
                }
            }
            if (single) {
                bool par = (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN);
                if (par) pos++;
                if (pos < tokens.size() && tokens[pos].kind != TokenKind::LBRACE) {
                    TypeKind condType = TypeKind::UNKNOWN;
                    pos = analyzeExpression(tokens, pos, condType);
                }
                if (par && pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) pos++;
                loop_depth++;
                pos = analyzeStatement(tokens, pos);
                loop_depth--;
                popScope();
                return pos;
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

        // 返回类型标注检查：只对**孤立的字面量**比对（`return 1.5` 对
        // `func f() int`），非字面量一律不猜 —— 与 var 标注检查同一口径。
        // 表达式后面必须紧跟 ';' / '}' / 文件结束，确保「这整个返回值就是
        // 一个字面量」而不是某个表达式的一部分。
        if (!declaredReturnStack_.empty()) {
            TypeKind want = declaredReturnStack_.back();
            if (want != TypeKind::UNKNOWN && pos < tokens.size()) {
                TypeKind got = literalKind(tokens[pos]);
                size_t after = pos + 1;
                bool isolated = (after >= tokens.size()) ||
                                tokens[after].kind == TokenKind::SEMICOLON ||
                                tokens[after].kind == TokenKind::RBRACE ||
                                tokens[after].kind == TokenKind::END;
                if (got != TypeKind::UNKNOWN && isolated && got != want) {
                    addError("返回值类型不匹配：函数标注返回 " +
                             std::string(typeKindName(want)) + "，这里返回 " +
                             typeKindName(got),
                             tokens[pos].line, tokens[pos].column);
                }
            }
        }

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
        // T05: 标记为块级作用域（用于泄漏检测）
        current_scope->isBlockScope = true;

        while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
            pos = analyzeStatement(tokens, pos);
        }

        popScope();

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACE) {
            pos++;
        }

        return pos;
    }

    // try { ... } catch e { ... } / catch { ... }
    //
    // catch 绑定名在 catch 作用域里声明为 STRING（错误消息）。
    size_t analyzeTry(const std::vector<Token>& tokens, size_t pos) {
        size_t p = pos + 1;
        if (p >= tokens.size() || tokens[p].kind != TokenKind::LBRACE) {
            addError("try 后面必须跟 '{'", tokens[pos].line, tokens[pos].column);
            return p;
        }
        p = analyzeBlock(tokens, p);
        if (p >= tokens.size() || tokens[p].kind != TokenKind::CATCH) {
            addError("try 块后面必须跟 catch", tokens[pos].line, tokens[pos].column);
            return p;
        }
        ++p;
        std::string name;
        if (p < tokens.size() && tokens[p].kind == TokenKind::IDENTIFIER) {
            name = tokens[p].text;
            ++p;
        }
        if (p >= tokens.size() || tokens[p].kind != TokenKind::LBRACE) {
            addError("catch 后面必须跟 '{'", tokens[pos].line, tokens[pos].column);
            return p;
        }
        pushScope();
        if (!name.empty()) {
            Symbol s;
            s.name = name;
            s.kind = SymbolKind::VARIABLE;
            s.type = TypeKind::STRING;
            s.scope_level = current_scope->level;
            s.line = tokens[pos].line;
            s.column = tokens[pos].column;
            current_scope->declare(s);
        }
        ++p; // '{'
        while (p < tokens.size() && tokens[p].kind != TokenKind::RBRACE) {
            p = analyzeStatement(tokens, p);
        }
        if (p < tokens.size() && tokens[p].kind == TokenKind::RBRACE) ++p;
        popScope();
        return p;
    }

    // select 分支体：`{ ... }` 或语句列表（到下一个 case / default / `}`）。
    size_t analyzeSelectBody(const std::vector<Token>& tokens, size_t p) {
        if (p < tokens.size() && tokens[p].kind == TokenKind::LBRACE)
            return analyzeBlock(tokens, p);
        while (p < tokens.size() && tokens[p].kind != TokenKind::CASE &&
               tokens[p].kind != TokenKind::DEFAULT &&
               tokens[p].kind != TokenKind::RBRACE) {
            size_t before = p;
            p = analyzeStatement(tokens, p);
            if (p == before) ++p;   // 进度守卫
        }
        return p;
    }

    // select { case v := <-ch: ... default: ... }
    //
    // 只做结构检查 + 声明 case 绑定名；通道表达式不在语义层深挖（v1 保守）。
    size_t analyzeSelect(const std::vector<Token>& tokens, size_t pos) {
        size_t p = pos + 1;
        if (p >= tokens.size() || tokens[p].kind != TokenKind::LBRACE) {
            addError("select 后面必须跟 '{'", tokens[pos].line, tokens[pos].column);
            return p;
        }
        ++p; // '{'
        while (p < tokens.size() && tokens[p].kind != TokenKind::RBRACE) {
            if (tokens[p].kind == TokenKind::DEFAULT) {
                ++p;
                if (p < tokens.size() && tokens[p].kind == TokenKind::COLON) ++p;
                p = analyzeSelectBody(tokens, p);
                continue;
            }
            if (tokens[p].kind != TokenKind::CASE) {
                addError("select 里只允许 case / default",
                         tokens[p].line, tokens[p].column);
                break;
            }
            ++p;
            std::string var;
            std::string okVar;
            if (p < tokens.size() && tokens[p].kind == TokenKind::IDENTIFIER) {
                size_t save = p;
                std::string name = tokens[p].text;
                ++p;
                if (p + 1 < tokens.size() && tokens[p].kind == TokenKind::COMMA &&
                    tokens[p + 1].kind == TokenKind::IDENTIFIER) {
                    // `case v, ok := <-ch`
                    var = name;
                    okVar = tokens[p + 1].text;
                    p = save;
                } else if (p < tokens.size() && tokens[p].kind == TokenKind::COLON_ASSIGN) {
                    ++p;           // :=
                    var = name;    // 绑定名
                } else {
                    p = save;      // 不是绑定，是通道表达式的一部分
                }
            }
            // 跳到 ':'（通道/值表达式不深挖）
            while (p < tokens.size() && tokens[p].kind != TokenKind::COLON &&
                   tokens[p].kind != TokenKind::RBRACE) ++p;
            if (p < tokens.size() && tokens[p].kind == TokenKind::COLON) ++p;
            pushScope();
            for (const std::string& bind : {var, okVar}) {
                if (bind.empty()) continue;
                Symbol s;
                s.name = bind;
                s.kind = SymbolKind::VARIABLE;
                s.type = TypeKind::UNKNOWN;
                s.scope_level = current_scope->level;
                s.line = tokens[pos].line;
                s.column = tokens[pos].column;
                current_scope->declare(s);
            }
            p = analyzeSelectBody(tokens, p);
            popScope();
        }
        if (p < tokens.size() && tokens[p].kind == TokenKind::RBRACE) ++p;
        return p;
    }

    size_t analyzeAssignment(const std::vector<Token>& tokens, size_t pos) {
        const Token& nameTok = tokens[pos];
        pos++;

        // 7.7 目标可以是简单名、成员访问 (obj.x) 或下标 (arr[i] / map["k"])
        // 仅对最左基础名做声明检查；成员名不查、下标表达式需分析
        Symbol* sym = current_scope->find(nameTok.text);
        bool hadMember = false;        // 目标里有 `.成员`
        bool hadIndex = false;         // 目标里有 `[下标]`
        std::string memberName;
        if (!sym) {
            addError("变量 '" + nameTok.text + "' 未声明\n"
                     "建议修复：\n"
                     "  1. 先声明变量再使用：var " + nameTok.text + " = <值>\n"
                     "  2. 检查变量名拼写是否正确\n"
                     "  3. 确认变量在使用前已声明且在同一作用域内",
                     nameTok.line, nameTok.column);
        }

        // 跳过成员访问 / 下标后缀
        while (pos < tokens.size()) {
            if (tokens[pos].kind == TokenKind::DOT) {
                pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
                    hadMember = true;
                    memberName = tokens[pos].text;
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
                hadIndex = true;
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
            const bool plainAssign = tokens[pos].kind == TokenKind::ASSIGN;
            if (!sym) {
                // 已在上面报错
            } else if (sym->kind == SymbolKind::CONSTANT) {
                addError("常量 '" + nameTok.text + "' 不能赋值",
                         nameTok.line, nameTok.column);
            } else if (sym->kind == SymbolKind::FUNCTION) {
                // M1 / G1：`add = 5` —— 给函数名赋值。
                //
                // 这条**必须**在这里（analyzeAssignment），而不能只靠
                // analyzePrimaryExpr 里的 isAssignTarget：`add = 5` 是**语句**，
                // 走的是 analyzeAssignment，压根不经过 analyzePrimaryExpr
                // —— 判据放在那边实测 rc=0、VM 打出 `<func add>`
                // （赋值被静默丢掉：函数值是编译期 OP_CLOSURE 造的，
                //   运行期那个全局量从来没被赋过值）。
                //
                // 语义上也不该允许：eko 没有「给函数名重新绑定一个值」这回事，
                // 真要换名字写 `var f = add`（函数值），真要换实现就重新定义
                // 一个别的函数。
                addError("'" + nameTok.text + "' 是函数名，不能被赋值。"
                         "eko 没有「给函数名重新绑定一个值」这回事："
                         "函数名在编译期就被解析成函数本身了，"
                         "所以 `" + nameTok.text + " = ...` 要么被静默丢掉，"
                         "要么就得凭空发明一套重绑定语义。"
                         "想换个名字用，写成 `var f = " + nameTok.text +
                         "`（函数值）；想换实现，重新定义一个别的函数。",
                         nameTok.line, nameTok.column);
            }
            pos++;

            size_t rhsStart = pos;
            TypeKind exprType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, exprType);

            // ── 赋值类型检查（零误报口径）──
            //   · 普通 `=`（不是 += 等复合赋值）
            //   · 标量：右值是**单个孤立字面量**
            //   · 容器：右值是数组/字面量，逐元素只查孤立字面量
            //   · 左值是「有显式标注的简单变量」或「已知结构体的字段」
            // 变量/任意表达式一律不猜：本语言是动态类型，运行期类型随时可改。
            if (plainAssign && sym) {
                TypeKind want = TypeKind::UNKNOWN;
                std::string what;
                if (hadMember && !hadIndex && !sym->structName.empty()) {
                    auto sit = structFields_.find(sym->structName);
                    if (sit != structFields_.end()) {
                        auto fit = sit->second.find(memberName);
                        if (fit != sit->second.end()) {
                            want = fit->second;
                            what = "字段 '" + sym->structName + "." +
                                   memberName + "'";
                        }
                    }
                } else if (!hadMember && !hadIndex &&
                           sym->declaredType != TypeKind::UNKNOWN) {
                    want = sym->declaredType;
                    what = "变量 '" + sym->name + "'";
                }
                if (want == TypeKind::ARRAY) {
                    checkArrayLiteral(tokens, rhsStart, pos, sym->elemType, nameTok);
                } else if (want == TypeKind::MAP) {
                    checkMapLiteral(tokens, rhsStart, pos, sym->keyType,
                                    sym->elemType, nameTok);
                } else if (want != TypeKind::UNKNOWN) {
                    TypeKind got = initializerKnownType(tokens, rhsStart, pos);
                    if (got != TypeKind::UNKNOWN && got != want) {
                        addError("赋值类型不匹配：" + what + " 声明为 " +
                                 typeKindName(want) + "，这里赋 " +
                                 typeKindName(got),
                                 tokens[rhsStart].line, tokens[rhsStart].column);
                    }
                }
            }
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
        Symbol* fn = current_scope->find(tokens[pos].text);
        if (pos + 1 < tokens.size() && tokens[pos + 1].kind == TokenKind::LPAREN)
            checkBuiltinArgKinds(tokens[pos].text, tokens, pos + 1);
        pos++;   // 消费函数名
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            checkCallArgLiterals(tokens, pos, fn);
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

    // ── M0 的历史：函数名当值曾被当成编译错误，现在 G1 落地了 ──────────
    //
    // 下面 isFunctionCalledAt / isNilComparisonOperand 这两个判据是 M0
    // 留下的。G1（设计模式计划 §6 M1）落地后，「函数名出现在值位置」是
    // **合法**的（`var g = add`），所以主检查已撤（见 analyzePrimaryExpr）。
    //
    // 这两个判据**没有随之删掉**，它们现在服务于一个新的、范围更窄的检查：
    // 「函数名被当成裸语句」（`add` 单独一行）。那条写法在任何语言里都没
    // 有意义（Go 是 "f evaluated but not used"），Compiler 侧本来就有
    // 独立检查，但**原生后端不跑 Compiler**，只跑本文件 —— 所以这条检查
    // 留在语义层才能让两侧一致。isNilComparisonOperand 则是
    // `add == nil` 的豁免：与 nil 比较不构成「使用」，必须放行。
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

    // ── 「函数名单独成句」的判据 ──────────────────────────────────────
    //
    // **为什么必须同时看前后两个 token**：eko 的换行不是 token。
    //     var g = add
    //     print(g)
    // 在 token 流里是 `... add print ( g ) ...` —— 只看下一个 token 的话，
    // `add` 后面跟着 `print`（一个 IDENTIFIER），看起来既不是 ';' 也不是
    // 任何运算符，于是被误判成「单独成句」。这正是实测到的情况：
    // `var g = add` / `f := add` 全被自己的检查器拒了。
    //
    // 所以判据改成两个独立的问题，各答各的：
    //   atStmtStart：它是不是一条语句的**第一个** token？
    //               （上一个 token 是语句分隔符，或者它**在另一行**）
    //   atExprEnd  ：这个表达式是不是到**这里**就完了？
    //               （下一个 token 是收尾符号，或者它**在下一行**）
    // 两者同时成立 = 这个标识符确实独占一条语句。
    //
    // 为什么用行号当判据之一而不是引入 NEWLINE token：Lexer 出一份 token
    // 流给两个后端，改它就要同时改 VM 的 Compiler 与 native 的 parser 两套
    // 恢复逻辑，代价与收益不成比例。行号本来就在每个 token 上（`Token::line`），
    // 用它当「语句边界」的代理是这份文件里已有的做法（collectReturnType 就是
    // 靠 token 类别而不是靠换行切的）。
    static bool atStmtStart(const std::vector<Token>& ts, size_t pos) {
        if (pos == 0) return true;
        const Token& p = ts[pos - 1];
        switch (p.kind) {
            case TokenKind::SEMICOLON:
            case TokenKind::LBRACE:
            case TokenKind::RBRACE:
            case TokenKind::END:
                return true;
            default:
                break;
        }
        // 上一个 token 在别的行 ⇒ 这一行是新的语句起点。
        return ts[pos].line > p.line;
    }

    static bool atExprEnd(const std::vector<Token>& ts, size_t pos) {
        if (pos + 1 >= ts.size()) return true;
        const Token& n = ts[pos + 1];
        switch (n.kind) {
            case TokenKind::SEMICOLON:
            case TokenKind::RBRACE:
            case TokenKind::RPAREN:
            case TokenKind::RBRACKET:
            case TokenKind::END:
                return true;
            default:
                break;
        }
        // 下一个 token 在别的行 ⇒ 这个表达式到这里就结束了。
        // 注意方向：换行既可能是「表达式结束」，也可能是**继续**
        //     f\n(1)      ← 极少数人这么写，当调用处理（靠 LPAREN 集合）
        //     a +\n  b     ← 运算符开头的下一行，不影响这里（下一个 token 是 '+'）
        // 唯一会误判成「结束」的是 `f` 单独一行、下一行以 `(` 开头的写法，
        // 那本来就不是能读懂的代码，报「不能单独作为语句」比静默接受更好。
        return n.line > ts[pos].line;
    }

    static bool isBareValueStatement(const std::vector<Token>& ts, size_t pos) {
        return atStmtStart(ts, pos) && atExprEnd(ts, pos);
    }

    // 函数名出现在**赋值目标**位置 —— `add = 5`。
    //
    // 为什么必须单独拦：G1 之后 `add` 成了一个函数**值**，而值的赋值语义是
    // 「把这个变量重新绑定」。名字是函数值这件事发生在**编译期**（OP_CLOSURE），
    // 运行期那个全局量从来没被赋过值 —— 所以 `add = 5` 要么被静默丢掉
    // （实测 VM 就是这样：`add = 5; print(add)` 打出 `<func add>`，
    // 既没报错也没真的改掉），要么就得发明一套「重绑定函数名」的语义。
    // 两条都不是 M1 该做的事，判据原样留着、明确报错。
    static bool isAssignTarget(const std::vector<Token>& ts, size_t pos) {
        if (pos + 1 >= ts.size()) return false;
        switch (ts[pos + 1].kind) {
            case TokenKind::ASSIGN:
            case TokenKind::PLUS_ASSIGN:
            case TokenKind::MINUS_ASSIGN:
            case TokenKind::STAR_ASSIGN:
            case TokenKind::SLASH_ASSIGN:
            case TokenKind::PLUS_PLUS:
            case TokenKind::MINUS_MINUS:
                return true;
            default:
                return false;
        }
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

    // ── L6：表达式导向的 if（语义侧） ────────────────────────────────────
    //
    // 判据 / 语义与 Compiler.hpp 的 isValueBlockExprStart / parseValueBlockBody /
    // parseIfExpr 保持同一份（两侧必须同形，理由见那边注释）。语义不猜分支
    // 取值类型：分支值可能是 int / string / nil 的混合，type 统一 UNKNOWN，
    // 让赋值目标按值类型自由推断，避免把混合分支误报成类型不符。
    static bool ekoIsValueBlockExprStart(const std::vector<Token>& tokens, size_t pos) {
        const Token& t0 = tokens[pos];
        // t1 缺省（块外）时用 t0 自身冒充，谓词里没有任何分支能命中
        // 「t1 == t0」的合法组合，效果与「当作块外」一致。
        const Token& t1 = (pos + 1 < tokens.size()) ? tokens[pos + 1] : t0;
        switch (t0.kind) {
            case TokenKind::INT: case TokenKind::FLOAT: case TokenKind::STRING:
            case TokenKind::NIL: case TokenKind::TRUE: case TokenKind::FALSE:
            case TokenKind::NOT: case TokenKind::MINUS: case TokenKind::PLUS:
            case TokenKind::LBRACKET: case TokenKind::CHAN_RECEIVE:
            case TokenKind::IF:
                return true;
            case TokenKind::FUNC:
                return t1.kind == TokenKind::LPAREN;
            case TokenKind::IDENTIFIER:
                switch (t1.kind) {
                    case TokenKind::COLON_ASSIGN: case TokenKind::ASSIGN:
                    case TokenKind::PLUS_ASSIGN: case TokenKind::MINUS_ASSIGN:
                    case TokenKind::STAR_ASSIGN: case TokenKind::SLASH_ASSIGN:
                    case TokenKind::PLUS_PLUS: case TokenKind::MINUS_MINUS:
                    case TokenKind::LBRACKET: case TokenKind::DOT:
                    case TokenKind::COMMA: case TokenKind::CHAN_RECEIVE:
                        return false;
                    default:
                        return true;
                }
            default:
                return false;
        }
    }

    // 解析一个「值块」的语句序列；调用前 '{' 已消费，这里负责消费到
    // 配对的 '}'。每条值语句的类型写入 type（块里最后一条值语句生效）。
    // 分支内声明进独立作用域（两个分支各自 var 同名不冲突）。
    size_t analyzeValueBlockBody(const std::vector<Token>& tokens, size_t pos,
                                 TypeKind& type) {
        pushScope();
        current_scope->isBlockScope = true;

        while (pos < tokens.size()) {
            if (tokens[pos].kind == TokenKind::RBRACE) { pos++; break; }
            if (tokens[pos].kind == TokenKind::END) break;
            if (ekoIsValueBlockExprStart(tokens, pos)) {
                // 与 Compiler 侧同一约定：不预先消费，analyzeExpression
                // 自己消费首 token。
                TypeKind v = TypeKind::UNKNOWN;
                pos = analyzeExpression(tokens, pos, v);
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
                    pos++;
                }
                type = v;
                continue;
            }
            pos = analyzeStatement(tokens, pos);
        }

        popScope();
        return pos;
    }

    // 表达式 if。pos 指在 IF token 上（analyzePrimaryExpr 的 case 分派约定）。
    // 结构与 Compiler::parseIfExpr 逐层对应：可选括号 → 条件 → { 值块 } →
    // else if 链 / else { 值块 }；无 else 时 type 保持 UNKNOWN（不捏造 NIL）。
    size_t analyzeIfExpression(const std::vector<Token>& tokens, size_t pos,
                               TypeKind& type) {
        pos++; // 消费 'if'
        for (;;) {
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
                pos++;
            }
            TypeKind condType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, condType);
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                pos++;
            }

            if (pos < tokens.size() && tokens[pos].kind == TokenKind::LBRACE) {
                pos++;
                pos = analyzeValueBlockBody(tokens, pos, type);
            } else {
                addError("表达式位置的 if，then 分支必须是 '{ ... }' 值块："
                         "var x = if 条件 { 值 } else { 值 }",
                         tokens[pos - 1].line, tokens[pos - 1].column);
                break;
            }

            if (pos < tokens.size() && tokens[pos].kind == TokenKind::ELSE) {
                pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::IF) {
                    pos++; // 消费 else 后的 'if' 再续链：漏掉这一步的话，
                           // 下一轮 loop 头的 cond 解析会从 'if' 重新开始，
                           // 把整条 else if 链当成一个表达式吞进去
                           //（实测 [1:67] 报在最后一个 '}' 上的假错）。
                    continue; // else if 链
                }
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::LBRACE) {
                    pos++;
                    pos = analyzeValueBlockBody(tokens, pos, type);
                } else {
                    addError("表达式位置的 if，else 分支必须是 '{ ... }' 值块",
                             tokens[pos - 1].line, tokens[pos - 1].column);
                }
            }
            break;
        }
        return pos;
    }

    size_t analyzePrimaryExpr(const std::vector<Token>& tokens, size_t pos, TypeKind& type) {
        if (pos >= tokens.size()) return pos;

        const Token& tok = tokens[pos];
        // 调用点实参检查用：只有「标识符直接接 (」这一种形状才记住被调符号。
        const Symbol* callableForArgs = nullptr;
        std::string calleeName;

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

            case TokenKind::MATCH:
                // L7。match 是**语句**，不是表达式，所以这里不是「分析它」，
                // 而是「整块跳过 + 说清为什么不行」。
                //
                // 为什么必须在这里挡一道：否则 analyzePrimaryExpr 的兜底会
                // 只吃掉 `match` 一个 token，被匹配表达式被当成独立表达式继续
                // 走，而分支里的通配符 `_` 是 IDENTIFIER，会报出
                //     变量 '_' 未声明
                // —— 对「var s = match x { ... }」这个真实错误来说完全指错地方
                // （实测：用户看到的是 '_' 没声明，而不是「match 不能当表达式」）。
                // 真正的原因留给 Compiler 的 parseMatch 去讲，这里先把整块吃掉
                // 保证不产生级联报错。
                addError("match 目前只能是语句，不能当表达式用"
                         "（不能写 'var s = match x { ... }'）",
                         tok.line, tok.column);
                pos = analyzeMatch(tokens, pos);
                type = TypeKind::UNKNOWN;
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

            // L6：表达式位置的 if（`var x = if c { a } else { b }` 等）。
            // 语句位置的 if 不经过本函数（analyzeStatement 分派给 analyzeIf），
            // 所以这里的 IF 一定是值位置，没有歧义。
            case TokenKind::IF: {
                pos = analyzeIfExpression(tokens, pos, type);
                break;
            }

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

            // ── M1 / G1：函数字面量 `func(a, b) { ... }` ────────────────────
            //
            // 之前没有这个 case：FUNC 落到 default 只 pos++，于是
            //     f := func(a, b) { return a + b }
            // 里的 `a` 随后被 analyzeExpression 当普通变量引用独立分析，报
            //     变量 'a' 未声明
            // —— 报错点还落在**形参**上，比「不支持匿名函数」更难懂。这正是
            // G1 之前实测到的 `变量 'a' 未声明`。
            //
            // 这里做的事与 analyzeFuncDecl 里那一份**同形**（作用域开闭、
            // 形参登记成 PARAMETER、体交给 analyzeBlock），区别只有两处，
            // 且都是「匿名」本身要求的：
            //   1. 不登记函数名符号 —— `func` 后面直接是 '('，没有名字；
            //   2. 不猜返回类型并回填 —— 没有符号可回填，且 lambda 的
            //      返回类型在语法上无从得知（TypeKind::FUNCTION 已足够）。
            //
            // 放在这里而不是 analyzeExpression：analyzePrimaryExpr 是**两个**
            // 后端共用的语义入口，而原生后端**不跑 Compiler**（见
            // NativeBackend.hpp:77 记录的这条），所以只要判据在这条路径上，
            // 两端就一定同时接受/同时拒绝。
            case TokenKind::FUNC: {
                pos++;  // 消费 func
                pushScope();
                std::vector<std::pair<std::string, TypeKind>> lparams;
                pos = parseParamList(tokens, pos, lparams);
                for (const auto& p : lparams) {
                    Symbol param;
                    param.name = p.first;
                    param.kind = SymbolKind::PARAMETER;
                    param.type = p.second;
                    param.declaredType = p.second;
                    param.scope_level = current_scope->level;
                    param.line = tok.line;
                    param.column = tok.column;
                    current_scope->declare(param);
                }
                // 匿名函数也允许写返回类型：`func(a) int { ... }`
                TypeKind lret = TypeKind::UNKNOWN;
                {
                    AnnType ra = parseAnnType(tokens, pos);
                    if (ra.kind != TypeKind::UNKNOWN) {
                        lret = ra.kind;
                        pos = ra.next;
                    }
                }
                // 形参之后的 token 必须是 '{'。不是就报一条**形状**错
                // （而不是让它掉进 analyzeBlock 去报个位置更差的错）：
                // `func(a, b)` 少写花括号是这类写法最常见的笔误。
                if (pos >= tokens.size() || tokens[pos].kind != TokenKind::LBRACE) {
                    addError("匿名函数后面必须是 '{' 开始的函数体。"
                             "写法：func(a, b) { return a + b }",
                             tok.line, tok.column);
                    popScope();
                    type = TypeKind::FUNCTION;
                    return pos;
                }
                declaredReturnStack_.push_back(lret);
                pos = analyzeBlock(tokens, pos);
                declaredReturnStack_.pop_back();
                popScope();
                type = TypeKind::FUNCTION;
                break;
            }

            case TokenKind::IDENTIFIER: {
                calleeName = tok.text;
                // 内置函数不报未声明错误。判定复用 core/Builtins.hpp 的唯一清单，
                // 保证「编译器认为是内置」与「语义分析认为已声明」永远一致。
                //
                // 类型名同样不报未声明：它是一个**类型标注**，
                // 不是对某个变量的引用。判据是 ekoIsTypeName（类型表），
                // 与上面那份内建函数表**刻意分开** —— 两者历史上是同一份，
                // 于是「哪些名字算类型」被「哪些名字能当函数调」意外决定了。
                if (!ekoIsBuiltin(tok.text) && !ekoIsTypeName(tok.text)) {
                    // ── 路径限定符支持：检测 module.name 形式 ──────────────
                    // 如果当前是 IDENTIFIER 且后面是 DOT 再 IDENTIFIER，
                    // 尝试作为模块限定名解析（如 math.sqrt、io.println）
                    //
                    // 门条件必须是「这个名字真的是 import 进来的模块」——
                    // 查 moduleImports 表（走作用域链），**不能**用
                    // `find(name) != nullptr && kind == VARIABLE` 充当门：
                    // import 除了登记 moduleImports 还会注册一个名叫
                    // 模块名的 VARIABLE 符号（见 import 分支），于是普通
                    // 结构体/map 变量的 `obj.field` 读取也会被当成模块
                    // 限定名，报「模块 'obj' 中没有公开成员 'field'」，
                    // 导致 `obj.arr[i]` 这类链式成员访问整个用不了
                    // （06 号报告 L4 的 obj.arr[i] = v 正是这个形式）。
                    if (pos + 2 < tokens.size() &&
                        tokens[pos + 1].kind == TokenKind::DOT &&
                        tokens[pos + 2].kind == TokenKind::IDENTIFIER &&
                        current_scope->findModuleImport(tok.text) != nullptr) {
                        const std::string& moduleName = tok.text;
                        const std::string& memberName = tokens[pos + 2].text;
                        
                        // 检查模块是否已导入
                        Symbol* moduleSym = current_scope->find(moduleName);
                        if (moduleSym && moduleSym->kind == SymbolKind::VARIABLE) {
                            // 模块已导入，查找模块成员
                            Symbol* memberSym = current_scope->findInModule(moduleName, memberName);
                            if (memberSym) {
                                // 找到模块成员，使用其类型
                                type = memberSym->type;
                                pos += 3; // 消费 module.name
                                break;
                            }
                            // 模块已导入但语义层查不到成员 —— **不报错，回退**。
                            //
                            // 原来这里 addError「模块 'math' 中没有公开成员 …」。
                            // 错在两处，都使这一分支自己也立不住：
                            //   · 模块的导出符号在**运行期**才装进
                            //     Interpreter::moduleExports_（模块文件此刻
                            //     还没被读进来），语义层根本无从校验 —— 查
                            //     不到 ≠ 不存在，把「查不到」当「不存在」
                            //     报错，等于 import 路径整个被拒
                            //     （test_import.eko 的 math.add(1,2) 原本
                            //     能编、运行期按命名空间分派，全被拦死）；
                            //   · 同文件下方自己的注释就写着「不是模块时
                            //     回退到普通变量查找」—— 查不到成员时也
                            //     应当走同一条回退，特别是 obj.field 这类
                            //     结构体/map 成员读取（06 号报告 L4 需要
                            //     它活着）。
                            // 回退后由 Compiler 的 loadName / parseIndexPostfix
                            // 照旧处理：map 结构体发 GET_FIELD，模块命名
                            // 空间在运行期由 VM 兜底分派。
                            // 落到外面时 pos 未推进 —— 下面的普通变量查找
                            // 会重新分析 IDENTIFIER，'.' 后缀交给原有的
                            // 成员/后缀路径照原样处理。
                        }
                    }
                    
                    Symbol* sym = current_scope->find(tok.text);
                    if (!sym) {
                        // T05: 块级作用域泄漏检测 - 检查变量是否在块级作用域中声明
                        Scope* blockScope = nullptr;
                        Scope* s = current_scope;
                        while (s) {
                            if (s->blockLocals.count(tok.text)) {
                                blockScope = s;
                                break;
                            }
                            s = s->parent;
                        }
                        if (blockScope) {
                            addError("变量 '" + tok.text + "' 在块级作用域中声明，不能在块外使用",
                                     tok.line, tok.column);
                        } else {
                            addError("变量 '" + tok.text + "' 未声明", tok.line, tok.column);
                        }
                    } else {
                        // ── M1 / G1：函数名当值现在**合法**了 ───────────
                        //
                        // M0 时这里报「不能直接当值用：eko 还没有一等函数
                        // 值」。G1 落地后函数名取值是语言能力（`var g = add`
                        // / `ops := {"add": add}`），所以那条检查**必须撤** ——
                        // 留着就是拿 M0 的判据否定 M1 的能力，等于「为了变绿
                        // 而弱化判据」，方向正好反了。
                        //
                        // 换上去的是一条**更窄**、且真的还成立的检查：函数名
                        // 单独成句。判据是「它后面既不是 '('（调用）也不是
                        // 二元运算符 / '=' / '[' / '.' 之类**继续使用这个值**
                        // 的 token」。这是 Go 的 "evaluated but not used"，
                        // 在 eko 里同样有意义：`add` 单独一行什么也没做，
                        // 写的人以为调用了它。
                        //
                        // 之所以必须在这里（而不是只靠 Compiler）：原生后端
                        // **不跑 Compiler**（NativeBackend.hpp:77 的注释记
                        // 录了这条），只跑 SemanticAnalyzer。判据在两侧必须
                        // 同形，否则同一个文件两个后端一个报错一个不报。
                        if (sym->kind == SymbolKind::FUNCTION &&
                            isAssignTarget(tokens, pos)) {
                            addError("'" + tok.text + "' 是函数名，不能被赋值。"
                                     "eko 没有「给函数名重新绑定一个值」这回事："
                                     "函数名在编译期就被解析成函数本身了，"
                                     "所以 `" + tok.text + " = ...` 要么被静默丢掉，"
                                     "要么就得凭空发明一套重绑定语义。"
                                     "想换个名字用，写成 `var f = " + tok.text +
                                     "`（函数值）；想换实现，重新定义一个别的函数。",
                                     tok.line, tok.column);
                        } else if (sym->kind == SymbolKind::FUNCTION &&
                            !isFunctionCalledAt(tokens, pos) &&
                            !isNilComparisonOperand(tokens, pos) &&
                            isBareValueStatement(tokens, pos)) {
                            addError("'" + tok.text + "' 不能单独作为语句"
                                     "（它没有产生任何效果；"
                                     "是不是想写成 '" + tok.text + "()' 或 "
                                     "'" + tok.text + " = ...'？"
                                     "要把它当值传出去，写成 `var f = " +
                                     tok.text + "` 或放进容器）。",
                                     tok.line, tok.column);
                        }
                        type = sym->type;
                        callableForArgs = sym;   // 供下面的 '(' 分支检查实参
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
                if (callableForArgs) {
                    checkCallArgLiterals(tokens, pos, callableForArgs);
                }
                if (!calleeName.empty()) checkBuiltinArgKinds(calleeName, tokens, pos);
                TypeKind declaredRet = TypeKind::UNKNOWN;
                if (callableForArgs && callableForArgs->kind == SymbolKind::FUNCTION)
                    declaredRet = callableForArgs->declaredReturn;
                callableForArgs = nullptr;   // 只对这一次调用检查
                calleeName.clear();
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
                type = declaredRet;   // 有返回类型标注就是它，否则 UNKNOWN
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

    // L7 模式匹配（限定子集）的分析：只做**结构化跳过**，不做类型检查。
    //
    // 为什么这里**必须**有这一段，而不能让 analyzeStatement 的
    // `default: return pos + 1` 蒙过去（那条路是本文件里绝大多数未实现
    // 构造的默认命运）：
    //   · `default: return pos + 1` 只吃掉 `match` 这一个 token，
    //     于是**被匹配的表达式**被当成一条独立的表达式语句去分析 ——
    //     `x` 是 IDENTIFIER，走到 analyzeAssignment，行为基本无害但纯属侥幸。
    //   · 真正炸的是通配符 `_`：它也是 IDENTIFIER，同样走 analyzeAssignment，
    //     然后报 `Variable '_' not declared` —— 一个**假的**语义错误，
    //     用户完全无从下手（`_` 在 Go 里是合法的空白标识符）。
    //   · 再往后 `=>` 是 analyzeStatement / analyzeExpression 都不认识的
    //     token，只能靠 `pos + 1` 一个一个跳，跳错了就满屏级联报错。
    //
    // 所以这里照 analyzeSwitch 的形状把它整块吃掉：主体表达式照常分析
    // （它本来就该被分析），模式与分支体只按 token 结构跳过。
    // 模式类型与被匹配值类型是否可比，属于类型检查器的活，不在这里做。
    size_t analyzeMatch(const std::vector<Token>& tokens, size_t pos) {
        pos++; // 消费 match

        // 「从 at 开始处是一个新分支的模式」的判据：一个模式 token（或 '-' + 数字）
        // 之后（允许中间夹 ASI 分号）就是 '=>'。
        //
        // 为什么需要它：分支体写成裸语句（没写花括号）时，本函数靠「遇到 ','
        // 或 '}' 为止」收尾。**漏写逗号**的写法 `1 => print("a")` 换行 `_ => ...`
        // 就永远遇不到逗号，于是 `_` 被当成分支体里的语句去 analyzeStatement，
        // 报出「变量 '_' 未声明」—— 一个完全指错地方的假错误（实测踩过）。
        // 有这个判据，两种写法（带逗号 / 不带逗号）都能正确收尾，
        // 真正的问题交给 Compiler 的 parseMatch 报（它说的是「漏了 ','」）。
        auto isArmStart = [&](size_t at) -> bool {
            if (at >= tokens.size()) return false;
            TokenKind k = tokens[at].kind;
            size_t j = at;
            if (k == TokenKind::IDENTIFIER) {
                if (tokens[at].text != "_") return false;
                j = at + 1;
            } else if (k == TokenKind::INT || k == TokenKind::FLOAT ||
                       k == TokenKind::STRING || k == TokenKind::TRUE ||
                       k == TokenKind::FALSE || k == TokenKind::NIL) {
                j = at + 1;
            } else if (k == TokenKind::MINUS) {
                if (at + 1 >= tokens.size()) return false;
                TokenKind nk = tokens[at + 1].kind;
                if (nk != TokenKind::INT && nk != TokenKind::FLOAT) return false;
                j = at + 2;
            } else {
                return false;
            }
            while (j < tokens.size() && tokens[j].kind == TokenKind::SEMICOLON) j++;
            return j < tokens.size() && tokens[j].kind == TokenKind::FAT_ARROW;
        };

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
            pos++;
            TypeKind subjectType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, subjectType);
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::RPAREN) {
                pos++;
            }
        } else if (pos < tokens.size()) {
            TypeKind subjectType = TypeKind::UNKNOWN;
            pos = analyzeExpression(tokens, pos, subjectType);
        }

        // '{' 之前可能有 ASI 插进来的虚拟分号
        while (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) pos++;

        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LBRACE) {
            pos++;
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
                // 模式：一个字面量 token，或 '_'（也可能是 -1 这种两段式）
                if (tokens[pos].kind == TokenKind::MINUS) pos++;
                if (pos < tokens.size()) pos++;
                // '=>'
                while (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::FAT_ARROW) pos++;

                // 分支体：花括号块整块跳过，其余是若干条语句
                while (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::LBRACE) {
                    int depth = 1;
                    pos++;
                    while (pos < tokens.size() && depth > 0) {
                        if (tokens[pos].kind == TokenKind::LBRACE) depth++;
                        else if (tokens[pos].kind == TokenKind::RBRACE) depth--;
                        pos++;
                    }
                } else {
                    while (pos < tokens.size()) {
                        while (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) pos++;
                        if (pos >= tokens.size()) break;
                        if (tokens[pos].kind == TokenKind::COMMA ||
                            tokens[pos].kind == TokenKind::RBRACE) break;
                        if (isArmStart(pos)) break;   // 下一个分支（可能漏了逗号）
                        size_t before = pos;
                        pos = analyzeStatement(tokens, pos);
                        if (pos == before) pos++; // 进度守卫：不让 while 空转
                    }
                }

                // 分支分隔符 ','
                while (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) pos++;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) pos++;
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
    // 扫描 struct 体，填字段表；返回 '}' 之后的位置。
    // analyzeStruct 与 prescanStableTypes 共用（两处各写一份必然漂移）。
    size_t scanStructFields(const std::vector<Token>& tokens, size_t pos,
                            std::unordered_map<std::string, TypeKind>& fields) {
        if (pos >= tokens.size() || tokens[pos].kind != TokenKind::LBRACE) return pos;
        ++pos;
        while (pos < tokens.size() && tokens[pos].kind != TokenKind::RBRACE) {
            if (tokens[pos].kind != TokenKind::IDENTIFIER) { pos++; continue; }
            std::string a = tokens[pos].text;
            pos++;
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
                std::string b = tokens[pos].text;
                pos++;
                Token ta; ta.kind = TokenKind::IDENTIFIER; ta.text = a;
                Token tb; tb.kind = TokenKind::IDENTIFIER; tb.text = b;
                if (ekoIsTypeName(a))      fields[b] = annotationKind(ta);
                else if (ekoIsTypeName(b)) fields[a] = annotationKind(tb);
            }
            if (pos < tokens.size() &&
                (tokens[pos].kind == TokenKind::COMMA ||
                 tokens[pos].kind == TokenKind::SEMICOLON)) pos++;
        }
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::RBRACE) pos++;
        return pos;
    }

    // 预扫「稳定类型」：一个名字在**整个文件**里的所有赋值都是同一类型的
    // 字面量（或同一 struct 的实例）时，才认为它的类型稳定。
    //
    // 判据是「所有赋值都一致」，与执行顺序/分支无关，所以不会因为
    // 「if 里赋了别的类型」而误判。任何一处非字面量赋值（`x = f()`、
    // `x = a + 1`、形参）都会把它标成不稳定，之后一律不猜 —— 零误报优先。
    void prescanStableTypes(const std::vector<Token>& tokens) {
        stableTypes_.clear();
        stableStructs_.clear();
        // 1) struct 字段表（struct 可能声明在任意位置）
        for (size_t i = 0; i + 1 < tokens.size(); ++i) {
            if (tokens[i].kind != TokenKind::STRUCT) continue;
            if (tokens[i + 1].kind != TokenKind::IDENTIFIER) continue;
            size_t j = i + 2;
            if (j < tokens.size() && tokens[j].kind == TokenKind::LBRACE) {
                std::unordered_map<std::string, TypeKind> f;
                scanStructFields(tokens, j, f);
                structFields_[tokens[i + 1].text] = std::move(f);
            }
        }
        // 2) 每个名字的「赋值类型一致性」
        std::unordered_set<std::string> poisoned;
        auto note = [&](const std::string& name, TypeKind k, const std::string& sname) {
            if (poisoned.count(name)) return;
            if (!sname.empty()) {
                auto it = stableStructs_.find(name);
                if (it == stableStructs_.end()) stableStructs_[name] = sname;
                else if (it->second != sname) {
                    poisoned.insert(name);
                    stableStructs_.erase(name);
                }
                return;
            }
            if (k == TypeKind::UNKNOWN) {
                poisoned.insert(name);
                stableTypes_.erase(name);
                return;
            }
            auto it = stableTypes_.find(name);
            if (it == stableTypes_.end()) stableTypes_[name] = k;
            else if (it->second != k) {
                poisoned.insert(name);
                stableTypes_.erase(name);
            }
        };
        auto endsValue = [&](size_t p) {
            if (p >= tokens.size()) return true;
            TokenKind k = tokens[p].kind;
            return k == TokenKind::SEMICOLON || k == TokenKind::RBRACE ||
                   k == TokenKind::COMMA || k == TokenKind::RPAREN ||
                   k == TokenKind::RBRACKET || k == TokenKind::END;
        };
        auto classify = [&](const std::string& name, size_t rhs) {
            if (rhs >= tokens.size()) { note(name, TypeKind::UNKNOWN, {}); return; }
            TypeKind lit = literalKind(tokens[rhs]);
            if (lit != TypeKind::UNKNOWN && endsValue(rhs + 1)) {
                note(name, lit, {});
                return;
            }
            if (rhs + 2 < tokens.size() &&
                tokens[rhs].kind == TokenKind::IDENTIFIER &&
                tokens[rhs + 1].kind == TokenKind::LPAREN &&
                tokens[rhs + 2].kind == TokenKind::RPAREN &&
                structFields_.count(tokens[rhs].text)) {
                note(name, TypeKind::UNKNOWN, tokens[rhs].text);
                return;
            }
            if (rhs + 3 < tokens.size() &&
                tokens[rhs].kind == TokenKind::IDENTIFIER &&
                tokens[rhs].text == "new" &&
                tokens[rhs + 1].kind == TokenKind::LPAREN &&
                tokens[rhs + 2].kind == TokenKind::IDENTIFIER &&
                tokens[rhs + 3].kind == TokenKind::RPAREN &&
                structFields_.count(tokens[rhs + 2].text)) {
                note(name, TypeKind::UNKNOWN, tokens[rhs + 2].text);
                return;
            }
            note(name, TypeKind::UNKNOWN, {});
        };
        for (size_t i = 0; i < tokens.size(); ++i) {
            if (tokens[i].kind == TokenKind::VAR && i + 1 < tokens.size() &&
                tokens[i + 1].kind == TokenKind::IDENTIFIER) {
                size_t p = i + 2;
                AnnType a = parseAnnType(tokens, p);
                if (a.kind != TypeKind::UNKNOWN && annEndsDecl(tokens, a.next)) p = a.next;
                if (p < tokens.size() && (tokens[p].kind == TokenKind::ASSIGN ||
                                          tokens[p].kind == TokenKind::COLON_ASSIGN))
                    classify(tokens[i + 1].text, p + 1);
                continue;
            }
            if (tokens[i].kind != TokenKind::IDENTIFIER) continue;
            if (i > 0 && (tokens[i - 1].kind == TokenKind::DOT ||
                          tokens[i - 1].kind == TokenKind::VAR)) continue;
            if (i + 1 >= tokens.size()) continue;
            TokenKind nk = tokens[i + 1].kind;
            if (nk != TokenKind::ASSIGN && nk != TokenKind::COLON_ASSIGN) continue;
            classify(tokens[i].text, i + 2);
        }
    }

    size_t analyzeStruct(const std::vector<Token>& tokens, size_t pos) {
        pos++; // 消费 struct
        std::string structName;
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::IDENTIFIER) {
            structName = tokens[pos].text;
            Symbol classSym;
            classSym.name = structName;
            classSym.kind = SymbolKind::CLASS;
            classSym.type = TypeKind::CLASS;
            classSym.scope_level = current_scope->level;
            classSym.line = tokens[pos].line;
            classSym.column = tokens[pos].column;
            current_scope->declare(classSym);
            pos++;
        }
        if (pos < tokens.size() && tokens[pos].kind == TokenKind::LBRACE) {
            // 收集字段表（名 → 声明类型），供 `p.x = <字面量>` / `p.x` 读取检查。
            // 与 prescanStableTypes 共用同一段扫描，两处不会漂移。
            std::unordered_map<std::string, TypeKind> fields;
            pos = scanStructFields(tokens, pos, fields);
            if (!structName.empty()) structFields_[structName] = std::move(fields);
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
