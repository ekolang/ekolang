// TypeChecker.hpp — M4 类型检查框架（GC-LIBRARY-REFACTOR-SPEC.md §7.2）
//
// ── 这个文件为什么存在 ──────────────────────────────────────────────
//
// 现状（实测 2026-09-30）：`SemanticAnalyzer::analyze()` 查得出**名字**没声明，
// 查不出**类型**不对。文档 §12 那一行「✅ 真实报错 / 未做完整类型推导」说的
// 就是这件事。后果是下面这几条全部 rc=0 静默通过：
//
//     var x: string = 42                 ->  x 变成 nil（初值被整条丢弃）
//     print(len(42))                     ->  0
//     print(append("a", 2))              ->  [2]     ← 字符串 "a" 被丢掉了
//     var n = 0 / func s() { return "x" } / n = s()   ->  n 变成 "x"
//
// 对照 Go：以上每一条都是**编译期**错误。这就是「替代 C++」的门槛所在 ——
// 简洁语法让人写得快，但让错误在编译期消失的从来不是简洁，是类型检查。
//
// ── 本轮范围（按 §7.2「只做第一步」）──────────────────────────────
//
// 做：变量 / struct 字段的**类型标注求值** + **函数签名检查**（内建实参
//     类型 + 用户函数返回值类型）+ 报错带行号列号与期望 / 实际类型 +
//     unknown 统计。
// 不做：完整推导、泛型、接口重载解析（M5+，已写进 docs §13）。
//
// ── 三条设计红线 ────────────────────────────────────────────────────
//
// 1. **判不出来 ≠ 通过。** 每一处判定都是一个 slot，落在 UNKNOWN 上就记进
//    escapes[] 分类计数，最后由 unknownRatio() 如实报出来。静默放过一个
//    「不知道」比放过一个「知道错了」更危险 —— 后者用户会撞到，前者撞不到。
// 2. **两侧都判出来才下结论。** 任何一侧 UNKNOWN 一律退化成 unknown，
//    绝不报「类型不匹配」。宁可漏报不可误报：误报会把 73 个通过的用例变红。
//    对比 `SemanticAnalyzer::isCompatible()`
//    是两态且「UNKNOWN 一律 true」—— 那在符号表推断场景下是刻意的宽松，
//    在**标注检查**场景下是危险的：标注是用户手写的主张，拿 UNKNOWN 放行
//    等于把主张当既成事实。
// 3. **不静默吞掉看不懂的语法。** 标注语法本轮认不出的形态（`[]int`、
//    `map[string]int`）记 ANNOT_UNPARSED，而不是当它合法。
//
// ── 为什么是独立的一遍扫描，而不是挂在 SemanticAnalyzer 的符号表上 ────
//
// 两条理由，第二条是硬的：
//   1. 现有两套前端在 `:` 上是**同一个漏洞**：`atTypeAnnotation()` 认 CHAN
//      和裸类型名，唯独不认 COLON，于是
//      `var x: int = 1` 的标注和初值**两边都没读**。要让类型检查看得见标注，
//      就得有一处按 COLON 解析 —— 要么改这两千行里的既有函数，要么新写一遍。
//      复用符号表的前提是先把符号表填对，而填符号表正是要改的地方。
//   2. `SemanticAnalyzer.hpp` 与 `Compiler.hpp` 正在被 M3-A 改。独立一遍扫描
//      意味着只在 `analyze()` 尾部加 3 行调用，不碰任何既有函数体。

#ifndef EKO_COMPILER_TYPECHECKER_HPP
#define EKO_COMPILER_TYPECHECKER_HPP

#include "SemanticAnalyzer.hpp"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// 诊断类别
// ---------------------------------------------------------------------------
enum class TyDiagKind : uint8_t {
    ANNOT_MISMATCH = 0,  // EKO-TY001 标注与初值类型不符
    INIT_DROPPED,        // EKO-TY002 标注声明的初值被编译器丢弃
    BUILTIN_ARG,         // EKO-TY003 内建函数实参类型不符（只对 append）
};

struct TyDiag {
    TyDiagKind kind = TyDiagKind::ANNOT_MISMATCH;
    SemanticError err;
    std::string expected;
    std::string actual;
};

// ---------------------------------------------------------------------------
// 「判不出来」的原因分类 / 统计
//
// 定义在 SemanticAnalyzer.hpp（紧挨 SemanticError 之后）—— 因为
// `SemanticAnalyzer::tcStats_` 要用它们，而本文件必须在 SemanticAnalyzer.hpp
// 的**末尾**才被 include。定义跟着使用者走。
// ---------------------------------------------------------------------------

// ---- 类型求值辅助 -------------------------------------------------------
class TypeChecker {
public:
    std::vector<TyDiag> run(const std::vector<Token>& tokens) {
        diags_.clear();
        stats_ = TypeCheckStats();
        globals_.clear();
        scopes_.clear();
        funcEnds_.clear();
        sigs_.clear();
        pendingPoison_.clear();
        structNames_.clear();
        scanRange(tokens, 0, tokens.size());
        return diags_;
    }

    const TypeCheckStats& stats() const { return stats_; }

    static const char* typeName(TypeKind t) {
        switch (t) {
            case TypeKind::UNKNOWN:  return "unknown";
            case TypeKind::NIL:      return "nil";
            case TypeKind::BOOL:     return "bool";
            case TypeKind::INT:      return "int";
            case TypeKind::FLOAT:    return "float64";
            case TypeKind::STRING:   return "string";
            case TypeKind::ARRAY:    return "array";
            case TypeKind::MAP:      return "map";
            case TypeKind::FUNCTION: return "func";
            case TypeKind::CLASS:    return "class";
            case TypeKind::CHANNEL:  return "chan";
        }
        return "unknown";
    }

private:
    // ---- 关系判定 -------------------------------------------------------
    enum class Rel { OK, MISMATCH, UNKNOWN };

    static bool isNumeric(TypeKind t) {
        return t == TypeKind::INT || t == TypeKind::FLOAT;
    }

    static Rel relate(TypeKind expected, TypeKind actual) {
        if (expected == TypeKind::UNKNOWN) return Rel::UNKNOWN;
        if (actual == TypeKind::UNKNOWN) return Rel::UNKNOWN;
        if (expected == actual) return Rel::OK;
        // nil 赋值：eko 中 nil 是动态的，可以赋给任何类型。
        // 但如果用户明确标注了类型（expected != UNKNOWN），
        // 赋值为 nil 应该给出警告而不是静默通过。
        if (actual == TypeKind::NIL) return Rel::OK;  // nil 可以赋给任何类型
        // int / float64 双向互通：实测 int(1.9) 截断、float64(1) 不报错，
        // `"a" + 1` 与 `1 + "a"` 也都得到字符串。
        if (isNumeric(expected) && isNumeric(actual)) return Rel::OK;
        return Rel::MISMATCH;
    }

    void record(Rel r) {
        ++stats_.slots;
        switch (r) {
            case Rel::OK:       ++stats_.resolved; break;
            case Rel::MISMATCH: ++stats_.mismatches; break;
            case Rel::UNKNOWN:  ++stats_.unknown; break;
        }
    }

    void escape(TyEscape e) { ++stats_.escapes[int(e)]; }

    // 原有的 diag 方法保持不变，确保向后兼容
    void diag(TyDiagKind kind, const Token& at, const std::string& msg,
              const std::string& expected, const std::string& actual) {
        // 不能用 `TyDiag d;` —— SemanticError 没有默认构造函数，
        // 而 TyDiag 的默认成员初始化器会连带要求它。
        TyDiag d{kind, SemanticError(msg, at.line, at.column), expected, actual};
        diags_.push_back(d);
    }
    
    // 新增：支持更精确位置信息的 diag 重载
    void diag(TyDiagKind kind, const ErrorPosition& pos, const std::string& msg,
              const std::string& expected, const std::string& actual) {
        TyDiag d{kind, SemanticError(msg, pos.line, pos.column, 
                                         pos.endLine, pos.endColumn, pos.hasParens), 
                 expected, actual};
        diags_.push_back(d);
    }

    // ---- 变量类型表 -----------------------------------------------------
    //
    // 两级：globals_ 存顶层，scopes_ 是函数栈。查找先局部后全局。
    // 「污染」= 从表里删掉（之后一律 UNKNOWN）：变量遮蔽、类型被改写、
    // 同名重复声明 —— 这三种情况静态上都判不准，删掉是唯一安全的选择。
    // 保留跟踪换来的是覆盖率：实测 `var a = [1,2]` / `a = append(a,3)` /
    // `a[0] = 9` 这类写法在 73 个用例里很常见，全删等于什么都查不出。
    // **判据是实测**：`var a = [1,2]` / `a = append(a,3)` / `a[0] = 9`
    // 三个都编得过且结果正确（`[1,2,3]` / `[9,2]`），所以静态类型确实稳定；
    // 而 `var s = "a"` / `s = append(s,1)` 会变成 `[1]` —— 这种是靠
    // BUILTIN_ARG 检查抓，不靠类型表。

    TypeKind lookup(const std::string& name) const {
        if (!scopes_.empty()) {
            auto it = scopes_.back().find(name);
            if (it != scopes_.back().end()) return it->second;
        }
        auto g = globals_.find(name);
        return g != globals_.end() ? g->second : TypeKind::UNKNOWN;
    }

    void declare(const std::string& name, TypeKind t) {
        if (name.empty()) return;
        auto& tbl = scopes_.empty() ? globals_ : scopes_.back();
        if (tbl.count(name)) {
            tbl.erase(name);   // 同名重复 / 遮蔽：判不准，弃权
            return;
        }
        if (t != TypeKind::UNKNOWN) tbl[name] = t;
    }

    void poison(const std::string& name) {
        if (scopes_.empty()) globals_.erase(name);
        else scopes_.back().erase(name);
    }

    void noteAssign(const std::string& name, TypeKind rhs) {
        TypeKind cur = lookup(name);
        if (cur == TypeKind::UNKNOWN || rhs == TypeKind::UNKNOWN) return;
        if (relate(cur, rhs) == Rel::OK) return;
        poison(name);
    }

    // ---- token 分类 -----------------------------------------------------
    static bool isStmtKeyword(TokenKind k) {
        switch (k) {
            case TokenKind::VAR: case TokenKind::CONST:
            case TokenKind::FUNC: case TokenKind::CLASS:
            case TokenKind::STRUCT: case TokenKind::INTERFACE:
            case TokenKind::IF: case TokenKind::ELSE:
            case TokenKind::WHILE: case TokenKind::FOR:
            case TokenKind::SWITCH: case TokenKind::CASE: case TokenKind::DEFAULT:
            case TokenKind::RETURN: case TokenKind::BREAK: case TokenKind::CONTINUE:
            case TokenKind::IMPORT: case TokenKind::EXPORT:
            case TokenKind::SELECT: case TokenKind::TRY: case TokenKind::CATCH:
            case TokenKind::DEFER: case TokenKind::GO:
            case TokenKind::LOG: case TokenKind::PRINT:
            case TokenKind::TYPE: case TokenKind::RANGE:
                return true;
            default:
                return false;
        }
    }

    static bool isOperandEnd(TokenKind k) {
        switch (k) {
            case TokenKind::IDENTIFIER: case TokenKind::INT:
            case TokenKind::FLOAT: case TokenKind::STRING:
            case TokenKind::TRUE: case TokenKind::FALSE: case TokenKind::NIL:
            case TokenKind::RPAREN: case TokenKind::RBRACKET: case TokenKind::RBRACE:
            case TokenKind::PLUS_PLUS: case TokenKind::MINUS_MINUS:
                return true;
            default:
                return false;
        }
    }

    static bool isLiteralKind(TokenKind k) {
        switch (k) {
            case TokenKind::INT: case TokenKind::FLOAT: case TokenKind::STRING:
            case TokenKind::TRUE: case TokenKind::FALSE:
                return true;
            default:
                return false;
        }
    }

    // 二元运算符。注意 STAR_REF（指针解引用）按上下文区分，
    // 这里一律当乘法 —— 算不出就返回 UNKNOWN，不会误判。
    static bool isBinaryOp(TokenKind k) {
        switch (k) {
            case TokenKind::PLUS: case TokenKind::MINUS:
            case TokenKind::STAR: case TokenKind::STAR_REF:
            case TokenKind::SLASH: case TokenKind::PERCENT:
            case TokenKind::LT: case TokenKind::LE:
            case TokenKind::GT: case TokenKind::GE:
            case TokenKind::EQ: case TokenKind::NE:
            case TokenKind::AND: case TokenKind::OR:
            case TokenKind::PIPE: case TokenKind::CARET: case TokenKind::TILDE:
            case TokenKind::LSHIFT: case TokenKind::RSHIFT:
            case TokenKind::AMP_CARET:
            case TokenKind::ARROW: case TokenKind::CHAN_RECEIVE:
                return true;
            default:
                return false;
        }
    }

    // ---- 括号配平 -------------------------------------------------------
    size_t matchClose(const std::vector<Token>& t, size_t open) const {
        int depth = 0;
        for (size_t i = open; i < t.size(); ++i) {
            TokenKind k = t[i].kind;
            if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET ||
                k == TokenKind::LBRACE) {
                ++depth;
            } else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET ||
                       k == TokenKind::RBRACE) {
                if (--depth <= 0) return i;
            }
        }
        return t.size();
    }

    // ---- 表达式边界 -----------------------------------------------------
    //
    // eko 顶层语句可以**空格分隔**（实测 `var a = 1  var b = 2` 与换行等价），
    // 所以「表达式到哪结束」不是靠分号划界的。规则：括号配平 + 语句关键字
    // 断开 + 「操作数后面紧跟标识符」断开。最后一条是必须的：
    //     x = 1  y = 2
    // 若不在 `1` 后断开，`y = 2` 会被当成 `x` 的右值吞掉，那条赋值永远
    // 查不出来。只对 IDENTIFIER 断 —— `[` 紧跟操作数是下标不是新语句
    //（实测 `a[0] = 9` / `m["a"] = 9` / `c.a = 9` 都合法）。
    size_t exprEnd(const std::vector<Token>& t, size_t pos) const {
        int depth = 0;
        bool lastOperand = false;
        size_t i = pos;
        while (i < t.size()) {
            TokenKind k = t[i].kind;
            if (depth == 0) {
                if (k == TokenKind::SEMICOLON || k == TokenKind::END ||
                    k == TokenKind::COMMA || k == TokenKind::RPAREN ||
                    k == TokenKind::RBRACE || k == TokenKind::RBRACKET) {
                    break;
                }
                if (isStmtKeyword(k)) break;
                if (lastOperand && k == TokenKind::IDENTIFIER) break;
            }
            if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET ||
                k == TokenKind::LBRACE) {
                ++depth;
            } else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET ||
                       k == TokenKind::RBRACE) {
                if (depth == 0) break;
                --depth;
            }
            lastOperand = isOperandEnd(k);
            ++i;
        }
        return i;
    }

    // 在 [from, to) 的顶层找第一个二元运算符下标；找不到返回 to。
    size_t findBinaryOp(const std::vector<Token>& t, size_t from, size_t to) const {
        int depth = 0;
        for (size_t i = from; i < to; ++i) {
            TokenKind k = t[i].kind;
            if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET ||
                k == TokenKind::LBRACE) {
                ++depth;
            } else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET ||
                       k == TokenKind::RBRACE) {
                if (depth == 0) return to;
                --depth;
            } else if (depth == 0 && isBinaryOp(k)) {
                // 前缀一元：`-x + 1` 的开头那个 MINUS 不是二元
                if (i == from) continue;
                return i;
            }
        }
        return to;
    }

    // ---- 标注解析 -------------------------------------------------------
    //
    // COLON 之后才是标注 —— 现有两套前端在 `:` 上都收工（实测
    // `var x: int = 1` 的标注和初值两边都没读），所以这里是**唯一**一份实现。
    //
    // 返回 UNKNOWN 时 `why` 必被填上：调用方要记 escapes 而不是放行。
    // 「这个标注我没看懂」和「这个标注是对的」是两件事。
    TypeKind parseAnnotation(const std::vector<Token>& t, size_t& i,
                             TyEscape& why) {
        if (i >= t.size()) {
            why = TyEscape::ANNOT_UNPARSED;
            return TypeKind::UNKNOWN;
        }
        const Token& k = t[i];

        if (k.kind == TokenKind::CHAN) {
            ++i;
            if (i < t.size() && (t[i].kind == TokenKind::IDENTIFIER ||
                                 t[i].kind == TokenKind::CHAN)) {
                ++i;
            }
            return TypeKind::CHANNEL;
        }
        if (k.kind == TokenKind::LBRACKET) {
            // `[]int` —— 实测编译器不接受（"unexpected token '['"），
            // 但语法上是合法的类型标注，记为不支持而不是误报。
            why = TyEscape::ANNOT_UNPARSED;
            return TypeKind::UNKNOWN;
        }
        if (k.kind == TokenKind::IDENTIFIER) {
            const std::string n = k.text;
            if (n == "any") {
                ++i;
                why = TyEscape::ANY;
                return TypeKind::UNKNOWN;   // 规格书 §3.2 指定的显式逃逸出口
            }
            if (n == "error" || n == "void") {
                ++i;
                why = TyEscape::UNSUPPORTED_TYPE;
                return TypeKind::UNKNOWN;
            }
            if (ekoIsTypeName(n)) {
                ++i;
                if (n == "bool") return TypeKind::BOOL;
                if (n == "string") return TypeKind::STRING;
                if (n == "float" || n == "float32" || n == "float64")
                    return TypeKind::FLOAT;
                // int8..uint64 / byte / rune：语义上都是整数
                return TypeKind::INT;
            }
            why = TyEscape::ANNOT_UNPARSED;   // `map[string]int` 等
            return TypeKind::UNKNOWN;
        }
        why = TyEscape::ANNOT_UNPARSED;
        return TypeKind::UNKNOWN;
    }

    // ---- 类型求值 -------------------------------------------------------
    //
    // **这里是纯求值，不发任何诊断。** 诊断只在三个入口发：标注检查
    // (checkAnnotatedInit)、内建实参检查 (checkBuiltinArgs)、赋值检查
    // (scanIdent 的 ASSIGN 分支)。混进 exprType 会让同一个错误报两遍。
    //
    // 从数组字面量推断元素类型；从 map 字面量推断值类型。
    // isMap=false 时处理数组，isMap=true 时处理 map。
    TypeKind literalElementType(const std::vector<Token>& t, size_t from, size_t to, bool isMap) {
        if (to <= from) return TypeKind::UNKNOWN;
        TypeKind acc = TypeKind::UNKNOWN;
        int depth = 0;
        size_t elemFrom = from;
        for (size_t i = from; i <= to; ++i) {
            if (i == to) {
                if (elemFrom < to) {
                    if (isMap) {
                        for (size_t j = elemFrom; j < to; ++j) {
                            if (t[j].kind == TokenKind::COLON) {
                                size_t valEnd = 0;
                                TypeKind vt = exprType(t, j + 1, valEnd);
                                if (vt == TypeKind::UNKNOWN || vt == TypeKind::NIL) return TypeKind::UNKNOWN;
                                if (acc == TypeKind::UNKNOWN) acc = vt;
                                else if (relate(acc, vt) != Rel::OK) return TypeKind::UNKNOWN;
                                break;
                            }
                        }
                    } else {
                        size_t elemEnd = 0;
                        TypeKind et = exprType(t, elemFrom, elemEnd);
                        if (et == TypeKind::UNKNOWN || et == TypeKind::NIL) return TypeKind::UNKNOWN;
                        if (acc == TypeKind::UNKNOWN) acc = et;
                        else if (relate(acc, et) != Rel::OK) return TypeKind::UNKNOWN;
                    }
                }
                break;
            }
            TokenKind k = t[i].kind;
            if (k == TokenKind::LBRACKET || k == TokenKind::LBRACE ||
                k == TokenKind::LPAREN) {
                ++depth;
            } else if (k == TokenKind::RBRACKET || k == TokenKind::RBRACE ||
                       k == TokenKind::RPAREN) {
                if (--depth < 0) break;
            } else if (depth == 0 && k == TokenKind::COMMA) {
                if (isMap) {
                    for (size_t j = elemFrom; j < i; ++j) {
                        if (t[j].kind == TokenKind::COLON) {
                            size_t valEnd = 0;
                            TypeKind vt = exprType(t, j + 1, valEnd);
                            if (vt == TypeKind::UNKNOWN || vt == TypeKind::NIL) return TypeKind::UNKNOWN;
                            if (acc == TypeKind::UNKNOWN) acc = vt;
                            else if (relate(acc, vt) != Rel::OK) return TypeKind::UNKNOWN;
                            break;
                        }
                    }
                } else {
                    size_t elemEnd = 0;
                    TypeKind et = exprType(t, elemFrom, elemEnd);
                    if (et == TypeKind::UNKNOWN || et == TypeKind::NIL) return TypeKind::UNKNOWN;
                    if (acc == TypeKind::UNKNOWN) acc = et;
                    else if (relate(acc, et) != Rel::OK) return TypeKind::UNKNOWN;
                }
                elemFrom = i + 1;
            }
        }
        return acc;
    }

    // `operandType` 负责**单个操作数**，`exprType` 在此之上叠二元运算。
    // 两者必须分开 —— 若 exprType 的二元分支回头调 exprType 求左值，
    // `a + b` 会无限递归。
    TypeKind operandType(const std::vector<Token>& t, size_t from, size_t to) {
        if (to <= from) return TypeKind::UNKNOWN;
        if (to == from + 1) {
            const Token& k = t[from];
            if (isLiteralKind(k.kind)) {
                switch (k.kind) {
                    case TokenKind::INT:    return TypeKind::INT;
                    case TokenKind::FLOAT:  return TypeKind::FLOAT;
                    case TokenKind::STRING: return TypeKind::STRING;
                    default:                return TypeKind::BOOL;
                }
            }
            if (k.kind == TokenKind::NIL) return TypeKind::NIL;
            if (k.kind == TokenKind::IDENTIFIER) return lookup(t[from].text);
            return TypeKind::UNKNOWN;
        }
        const Token& head = t[from];
        const Token& tail = t[to - 1];
        if (head.kind == TokenKind::LPAREN && tail.kind == TokenKind::RPAREN) {
            // 括号内可能是复合表达式（如 (a + b)），用 exprType 递归推断
            size_t subEnd = 0;
            return exprType(t, from + 1, subEnd);
        }
        if (head.kind == TokenKind::LBRACKET && tail.kind == TokenKind::RBRACKET)
            return TypeKind::ARRAY;
        if (head.kind == TokenKind::LBRACE && tail.kind == TokenKind::RBRACE)
            return TypeKind::MAP;
        if (head.kind == TokenKind::IDENTIFIER && from + 1 < to &&
            t[from + 1].kind == TokenKind::LPAREN &&
            tail.kind == TokenKind::RPAREN) {
            return callReturnType(t, head.text, from + 2, to - 1);
        }
        // 一元运算符：-x / +x -> 保持数值类型
        if (head.kind == TokenKind::MINUS || head.kind == TokenKind::PLUS) {
            TypeKind operand = operandType(t, from + 1, to);
            if (isNumeric(operand)) return operand;
            return TypeKind::UNKNOWN;
        }
        // 下标访问 a[i] / m["key"]
        if (tail.kind == TokenKind::RBRACKET) {
            int depth = 0;
            for (size_t i = to - 1; i > from; --i) {
                TokenKind k = t[i].kind;
                if (k == TokenKind::RBRACKET) ++depth;
                else if (k == TokenKind::LBRACKET) {
                    if (--depth < 0) {
                        // i 是 LBRACKET 的位置
                        if (i > from + 1) {
                            // 字面量下标：[1,2,3][0] / {"a":1}["a"]
                            TypeKind container = operandType(t, from, i);
                            if (container == TypeKind::ARRAY || container == TypeKind::MAP)
                                return literalElementType(t, from + 1, i - 1, container == TypeKind::MAP);
                        }
                        break;
                    }
                }
            }
        }
        // 下标 / 成员：元素类型取决于容器元素类型，推不出来（M5+）
        return TypeKind::UNKNOWN;
    }

    TypeKind exprType(const std::vector<Token>& t, size_t pos, size_t& end) {
        end = exprEnd(t, pos);
        if (end <= pos) return TypeKind::UNKNOWN;

        size_t opAt = findBinaryOp(t, pos, end);
        if (opAt >= end) return operandType(t, pos, end);

        // 一元前缀：`-x` / `!x` / `-x + 1`
        if (pos + 1 >= opAt) {
            // `!x` 是逻辑取反，结果一定是 BOOL
            if (t[pos].kind == TokenKind::NOT) return TypeKind::BOOL;
            // `-x` 是算术取负，尝试递归推断操作数类型
            // 数值取负仍是数值，非数值返回 UNKNOWN（由调用方处理）
            if (t[pos].kind == TokenKind::MINUS && pos + 2 <= end) {
                size_t subEnd = 0;
                TypeKind operand = exprType(t, pos + 1, subEnd);
                if (isNumeric(operand)) return operand;
            }
            return operandType(t, pos, end);
        }

        TypeKind a = operandType(t, pos, opAt);
        TokenKind op = t[opAt].kind;
        size_t rhsEnd = 0;
        // 右操作数用 exprType 而非 operandType：后者对复合表达式（如 b * c）
        // 返回 UNKNOWN，导致 a + b * c 整体逃逸。exprType 能递归推断右操作数。
        TypeKind b = exprType(t, opAt + 1, rhsEnd);

        switch (op) {
            case TokenKind::PLUS:
                // 实测 "a" + 1 == "a1"，1 + "a" == "1a"：任一侧是字符串，
                // 结果就是字符串。数组相加实测返回 0，是缺陷，不猜。
                if (a == TypeKind::STRING || b == TypeKind::STRING)
                    return TypeKind::STRING;
                if (isNumeric(a) && isNumeric(b))
                    return (a == TypeKind::FLOAT || b == TypeKind::FLOAT)
                               ? TypeKind::FLOAT : TypeKind::INT;
                return TypeKind::UNKNOWN;
            case TokenKind::MINUS: case TokenKind::STAR: case TokenKind::STAR_REF:
            case TokenKind::SLASH: case TokenKind::PERCENT:
                if (isNumeric(a) && isNumeric(b))
                    return (a == TypeKind::FLOAT || b == TypeKind::FLOAT)
                               ? TypeKind::FLOAT : TypeKind::INT;
                return TypeKind::UNKNOWN;
            case TokenKind::LT: case TokenKind::LE:
            case TokenKind::GT: case TokenKind::GE:
            case TokenKind::EQ: case TokenKind::NE:
            case TokenKind::AND: case TokenKind::OR:
                return TypeKind::BOOL;
            // 位运算：PIPE(|) CARET(^) TILDE(~) LSHIFT(<<) RSHIFT(>>) AMP_CARET(&^)
            // 在 Go 系语言中都是整数运算，结果类型为 INT
            case TokenKind::PIPE: case TokenKind::CARET: case TokenKind::TILDE:
            case TokenKind::LSHIFT: case TokenKind::RSHIFT: case TokenKind::AMP_CARET:
                if (isNumeric(a) && isNumeric(b))
                    return TypeKind::INT;
                return TypeKind::UNKNOWN;
            default:
                (void)rhsEnd;
                return TypeKind::UNKNOWN;
        }
    }

    // ---- 函数签名 -------------------------------------------------------
    struct FuncSig {
        int params = 0;
        bool paramsTyped = false;  // 形参带标注（实测恒为 false，见 paramCallSites）
        TypeKind ret = TypeKind::UNKNOWN;
        bool retKnown = false;
    };

    TypeKind callReturnType(const std::vector<Token>& t, const std::string& name,
                            size_t argFrom, size_t argTo) {
        if (name == "len" || name == "cap") return TypeKind::INT;
        if (name == "has" || name == "delete") return TypeKind::BOOL;
        if (name == "int") return TypeKind::INT;
        if (name == "float64") return TypeKind::FLOAT;
        if (name == "string") return TypeKind::STRING;
        if (name == "append") {
            // append 只对数组有效（实测 append("a",2) == [2]，字符串被丢掉）。
            // 这里不报 —— 报在 BUILTIN_ARG 检查点。用 ARRAY 而不是 UNKNOWN
            // 是为了让 `var a = [1,2]; a = append(a,3)` 这种正确写法不报噪声。
            return TypeKind::ARRAY;
        }
        if (name == "make") {
            if (argFrom < argTo && t[argFrom].kind == TokenKind::CHAN)
                return TypeKind::CHANNEL;
            return TypeKind::ARRAY;
        }
        if (ekoIsBuiltin(name)) {
            // 协程 / 网络 / libm 等内建本轮没有签名表
            escape(TyEscape::BUILTIN_NO_SIG);
            return TypeKind::UNKNOWN;
        }
        auto it = sigs_.find(name);
        if (it != sigs_.end() && it->second.retKnown) return it->second.ret;
        return TypeKind::UNKNOWN;
    }

    // ---- 主扫描 ---------------------------------------------------------
    //
    // 刻意做成**逐 token 走**而不是「识别一条语句再跳过」：语句边界在 eko
    // 里可以靠空格划（见 exprEnd 的注释），靠跳过来划边界迟早会漏。
    // 逐 token 走还有个好处：一条语句内部嵌套的调用点因此也会被走到
    //（`var x = len(42)` 里的 len 照样被抓）。
    size_t scanRange(const std::vector<Token>& t, size_t from, size_t to) {
        size_t i = from;
        while (i < to) {
            while (!funcEnds_.empty() && i >= funcEnds_.back()) {
                if (!scopes_.empty()) scopes_.pop_back();
                funcEnds_.pop_back();
            }
            // 延迟执行的「污染」：赋值类型冲突时要等到右值扫完才能弃权，
            // 否则 `s = append(s, 1)` 里的 s 会先被弃权、append 的实参检查
            // 就查不出它是字符串了（第一次写完就是这个症状：
            // 统计显示 mismatch=1 却一条诊断都没报）。
            while (!pendingPoison_.empty() && i >= pendingPoison_.front().second) {
                poison(pendingPoison_.front().first);
                pendingPoison_.erase(pendingPoison_.begin());
            }
            if (i >= to) break;

            const Token& k = t[i];
            // 跳过 prelude。实测 prelude 全部被压在一个物理行上、行号 0，
            // 用户代码从行 1 开始（Prelude.hpp 顶部注释说明了行号约定）。
            if (k.line <= 0) { ++i; continue; }

            switch (k.kind) {
                case TokenKind::VAR:
                case TokenKind::CONST:
                    i = scanVarDecl(t, i);
                    break;
                case TokenKind::FUNC:
                    scanFunc(t, i);
                    ++i;
                    break;
                case TokenKind::STRUCT:
                    i = scanStruct(t, i);
                    break;
                case TokenKind::IDENTIFIER:
                    scanIdent(t, i);
                    ++i;
                    break;
                default:
                    ++i;
                    break;
            }
        }
        return i;
    }

    // var / const 声明
    //
    //     var x = 1        无标注 —— 记入类型表，不做标注检查
    //     var x: int = 1   带标注 —— 标注检查的入口
    //     var ch chan int  无冒号的 chan 标注
    //
    // 返回**下一个该扫的位置**，这个位置刻意停在 `=` 或初值的第一个 token 上
    // —— 不跳到表达式末尾。初值里嵌套的调用点（`var x = len(42)`）因此照样
    // 会被实参检查抓到。
    //
    // 但**标注的类型名必须吃掉**：否则主循环会走到 `int` 这个 IDENTIFIER，
    // 看到它后面跟 `=` 就当成一次赋值（`int = 1`），
    // 于是凭空多出一个 unknown 判定点、escape 里多一条「无标注」。
    // 第一次写完就是这样：`var x: int = 1` 报了两条统计，其中一条来自
    // 把类型名当变量。
    size_t scanVarDecl(const std::vector<Token>& t, size_t i) {
        if (i + 1 >= t.size() || t[i + 1].kind != TokenKind::IDENTIFIER) return i + 1;
        const Token nameTok = t[i + 1];
        size_t j = i + 2;
        if (j >= t.size()) return j;

        if (t[j].kind == TokenKind::CHAN) {   // var ch chan int
            declare(nameTok.text, TypeKind::CHANNEL);
            return j;   // chan 与元素类型都不该被当成语句
        }

        if (t[j].kind == TokenKind::COLON) {
            ++stats_.annotatedDecls;
            ++j;
            TyEscape why = TyEscape::NO_ANNOTATION;
            TypeKind declared = parseAnnotation(t, j, why);
            if (j < t.size() && t[j].kind == TokenKind::ASSIGN) {
                size_t end = 0;
                TypeKind actual = exprType(t, j + 1, end);
                checkAnnotatedInit(nameTok, declared, actual, why, true);
                return j + 1;   // 停在初值前一个位置
            }
            declare(nameTok.text, declared);
            escape(why);
            return j;
        }

        if (t[j].kind == TokenKind::ASSIGN || t[j].kind == TokenKind::COLON_ASSIGN) {
            size_t end = 0;
            TypeKind actual = exprType(t, j + 1, end);
            declare(nameTok.text, actual);
            return j + 1;   // 停在初值前一个位置
        }
        return j;
    }

    // 标注声明的两道检查：类型对不对 (TY001) + 初值活不活得下来 (TY002)
    void checkAnnotatedInit(const Token& nameTok, TypeKind declared,
                            TypeKind actual, TyEscape why, bool hasInit) {
        // EKO-TY001：标注与初值类型不符
        Rel r = relate(declared, actual);
        record(r);
        if (r == Rel::MISMATCH) {
            diag(TyDiagKind::ANNOT_MISMATCH, nameTok,
                 "类型标注与初值不符：'" + nameTok.text + "' 标注为 " +
                     typeName(declared) + "，初值是 " + typeName(actual) +
                     "\n建议修复：\n"
                     "  方案 1（改初值）：确保初值类型与标注一致\n"
                     "    var " + nameTok.text + " = " + 
                     (declared == TypeKind::STRING ? "\"hello\"" : 
                      declared == TypeKind::FLOAT ? "3.14" : "42") +
                     "\n"
                     "  方案 2（改标注）：将标注改为初值的实际类型\n"
                     "    var " + nameTok.text + ": " + typeName(actual) + 
                     " = <expr>\n"
                     "  方案 3（去标注）：让编译器自动推断\n"
                     "    var " + nameTok.text + " := <expr>",
                 typeName(declared), typeName(actual));
        } else if (r == Rel::UNKNOWN) {
            if (declared == TypeKind::UNKNOWN) escape(why);
            else escape(TyEscape::DYNAMIC_EXPR);
        } else if (r == Rel::OK && actual == TypeKind::NIL && declared != TypeKind::NIL) {
            // nil 赋值给明确标注的类型：虽然类型上合法（eko 中 nil 是动态的），
            // 但用户明确标注了类型，赋值为 nil 可能是错误。
            // 给出警告而不是错误，因为 eko 允许这种写法。
            diag(TyDiagKind::ANNOT_MISMATCH, nameTok,
                 "警告：'" + nameTok.text + "' 标注为 " + typeName(declared) +
                     "，但初值是 nil。nil 在 eko 中是动态的，可以赋给任何类型，"
                     "但这可能不是您的意图。如果想允许 nil，请使用 'any' 类型。",
                 typeName(declared), "nil");
        }

        // EKO-TY002：初值被丢弃。与类型匹不匹配无关 ——
        // `var x: int = 1` 标注和初值完全一致，x 一样是 nil。
        //
        // 实测：
        //     var x: int = 1            ->  print(x) 得到 nil
        //     struct P { a: int = 7 }   ->  p.a 得到 nil
        // 原因在 `Compiler::parseVar()`，它读完名字后有这一句：
        //     if (nextToken().kind != TokenKind::ASSIGN) return;
        // 带标注时下一个 token 是 COLON，于是直接 return —— 整条声明（含初值）
        // 不发射任何字节码。名字之所以还能用，只是因为 prescanGlobals
        // 登记过它。
        //
        // 这里引函数名而不引行号：Compiler.hpp 正被 M3-A 改，本轮实测期间
        // 同一个洞的行号就从 1973 挪到了 2023。指一个会漂的行号比不指更糟。
        if (hasInit) {
            diag(TyDiagKind::INIT_DROPPED, nameTok,
                 "带类型标注的声明 '" + nameTok.text +
                     "' 的初值会被编译器丢弃：Compiler::parseVar 读到 ':' 就"
                     "收工，整条声明不发射字节码，'" + nameTok.text +
                     "' 的运行期值是 nil 而不是初值（实测确认）。"
                     "这是编译器缺陷不是类型问题，修法见 docs/语言技术文档.md §13\n"
                     "临时解决方案（拆成两步）：\n"
                     "  var " + nameTok.text + ": " + typeName(declared) +
                     "\n  " + nameTok.text + " = <初值>",
                 typeName(declared), "nil");
        }
    }

    // 标识符：短声明 / 调用 / 赋值 / 复合赋值
    void scanIdent(const std::vector<Token>& t, size_t i) {
        if (i + 1 >= t.size()) return;
        const std::string name = t[i].text;
        TokenKind nx = t[i + 1].kind;

        // x := expr
        if (nx == TokenKind::COLON_ASSIGN) {
            if (i + 2 < t.size()) {
                size_t end = 0;
                declare(name, exprType(t, i + 2, end));
            }
            return;
        }
        // f(...)
        if (nx == TokenKind::LPAREN) {
            size_t close = matchClose(t, i + 1);
            if (ekoIsBuiltin(name)) {
                checkBuiltinArgs(t, name, t[i], i + 2, close);
            } else if (!structNames_.count(name)) {
                // struct 构造调用（`P()`）不是函数调用，不计入签名覆盖率 ——
                // 否则 paramCallSites 会虚高，而它恰恰是「形参侧覆盖」的分子。
                ++stats_.userCallSites;
                ++stats_.paramCallSites;
                // 形参侧覆盖恒为 0：eko 没有形参标注语法
                //（实测 `func f(a: int)` 报 "unexpected token ')' at statement
                // level"），签名的形参类型无从取得。显式记一笔，
                // 免得「实现了函数签名检查」被读成两侧都查了。
                escape(TyEscape::ANNOT_UNPARSED);
            }
            return;
        }
        // x = expr
        //
        // ── 这里**不报错**，只计数（assignTypeChanges）───────────────
        //
        // 判据是实测：`test/test_gcmark.eko:36-39`
        //     var cA = 0
        //     cA = [i, i + 1, i + 2]
        //     cA = nil
        // 是刻意用同一变量在 int / array / nil 之间来回换的 —— 那是 GC 压力
        // 测试的写法，不是笔误。eko 本身是动态类型，变量改类型是合法操作。
        //
        // 换个角度说：这条信号**恰恰是本轮最该报的数据**。变量被改类型、
        // 内建收非容器、返回值与目标类型冲突 —— 这三件事加起来就是
        // 「方案 C 实际退化成了动态语言」的量化答案（见 stats 里的三项）。
        // 把它变成编译错误既会撞上既有用例，也会把这个信号本身消灭掉。
        //
        // 真正当错误报的是**显式标注**被违反（checkAnnotatedInit）：
        // 标注是用户手写的主张，主张与事实不符必须拦；推断出来的类型
        // 只是猜测，不该拿来否定用户的代码。
        if (nx == TokenKind::ASSIGN) {
            if (i + 2 >= t.size()) return;
            size_t end = 0;
            TypeKind rhs = exprType(t, i + 2, end);
            TypeKind lhs = lookup(name);
            Rel r = relate(lhs, rhs);
            record(r);
            if (r == Rel::MISMATCH) {
                ++stats_.assignTypeChanges;
                // 右值是一次函数调用 -> 这是「函数签名返回值侧」的冲突，
                // 与「把字面量换个类型赋过去」不是一回事，分开计数：
                // 覆盖率问题在前者，动态习惯在后者。
                if (i + 2 < t.size() && t[i + 2].kind == TokenKind::IDENTIFIER &&
                    i + 3 < t.size() && t[i + 3].kind == TokenKind::LPAREN) {
                    ++stats_.retTypeConflicts;
                }
                pendingPoison_.push_back({name, end > i + 2 ? end : i + 2});
            } else if (r == Rel::UNKNOWN) {
                if (lhs == TypeKind::UNKNOWN) escape(TyEscape::NO_ANNOTATION);
                else escape(TyEscape::DYNAMIC_EXPR);
                noteAssign(name, rhs);
            } else {
                noteAssign(name, rhs);
            }
            return;
        }
        // x += expr 等：元素类型可能整体变化，弃权
        if (nx == TokenKind::PLUS_ASSIGN || nx == TokenKind::MINUS_ASSIGN ||
            nx == TokenKind::STAR_ASSIGN || nx == TokenKind::SLASH_ASSIGN) {
            poison(name);
        }
    }

    // 内建实参检查
    //
    // ── 只对 `append` 报错，另外三个只计数 ──────────────────────────
    //
    // 逐个查过文档与用例，结论是它们**不是缺陷，是规格**：
    //
    //   len / cap  docs:534「对非容器返回 0 且不报错（与 len(42) 同款降级）」
    //               test_cap_semantics.eko:52 专门断言 `len(42) == 0`
    //   has        docs:535「has 作用于 slice 时规格未定义，两边现均返回 false」
    //               docs:1397 记录了它还是 VM/native 分歧点（false vs true）
    //               test_has.eko:43 / test_has_scope.eko:20-25 逐个断言 false
    //   delete     docs:536「eko 的 delete 返回 bool，键不存在时返回 false」
    //               test_delete.eko:157-161 断言 delete(arr/string/nil) == false
    //
    // 这四个是**全函数**：对任何实参都给答案，不抛错。把它们改成编译错误
    // 不是加类型检查，是改语言语义，而且会直接推翻 4 个既有用例的断言。
    //
    // `append` 不在名单里：文档没写它对非数组的行为，全部 112 个 .eko 里
    // 也没有一处对非数组调 append（实测统计 degradedBuiltinCalls 时顺带
    // 核过）。而它的行为是**静默丢弃接收者**：
    //     append([1], 2)      -> [1, 2]
    //     append("a", 2)      -> [2]      ← "a" 没了
    //     append({"a":1}, 2)  -> [2]      ← 整个 map 没了
    //     append(nil, 2)      -> [2]
    // 返回 0/false 是「如实回答」，把接收者扔掉是「答非所问」—— 而且调用方
    // 通常把返回值又存回同一个变量（`s = append(s, x)`），污染会一路传下去。
    void checkBuiltinArgs(const std::vector<Token>& t, const std::string& name,
                          const Token& callTok, size_t from, size_t to) {
        bool isAppend = (name == "append");
        bool isLenLike = (name == "len" || name == "cap");
        bool isMapLike = (name == "has" || name == "delete");
        if (!isAppend && !isLenLike && !isMapLike) return;   // 其余内建无签名
        if (from >= to) return;
        ++stats_.builtinArgSlots;

        // 只取第 0 个实参的 span。后面几个实参的键类型/元素类型本轮无从判定
        //（`has([1,2], 1)` 的键该是什么类型，语言没定义），不猜。
        size_t a0to = to;
        int depth = 0;
        for (size_t k = from; k < to; ++k) {
            TokenKind kk = t[k].kind;
            if (kk == TokenKind::LPAREN || kk == TokenKind::LBRACKET ||
                kk == TokenKind::LBRACE) {
                ++depth;
            } else if (kk == TokenKind::RPAREN || kk == TokenKind::RBRACKET ||
                       kk == TokenKind::RBRACE) {
                if (depth == 0) break;
                --depth;
            } else if (depth == 0 && kk == TokenKind::COMMA) {
                a0to = k;
                break;
            }
        }
        TypeKind a0 = operandType(t, from, a0to);
        if (a0 == TypeKind::UNKNOWN || a0 == TypeKind::NIL) {
            escape(a0 == TypeKind::NIL ? TyEscape::NIL : TyEscape::DYNAMIC_EXPR);
            return;
        }

        if (isAppend) {
            Rel r = (a0 == TypeKind::ARRAY) ? Rel::OK : Rel::MISMATCH;
            record(r);
            if (r == Rel::MISMATCH) {
                diag(TyDiagKind::BUILTIN_ARG, callTok,
                     std::string("'append' 的第 1 个实参类型不对：期望 array，实际 ") +
                         typeName(a0) + "。实测 append 对非数组会**丢弃接收者**"
                         "（append(\"a\", 2) == [2]），"
                         "结果与调用方的意图无关",
                     "array", typeName(a0));
            }
            return;
        }

        // len / cap / has / delete：规格内的全函数降级，只记数不报错
        bool accepts;
        if (isLenLike) {
            accepts = (a0 == TypeKind::ARRAY || a0 == TypeKind::MAP ||
                       a0 == TypeKind::STRING || a0 == TypeKind::CHANNEL);
        } else {
            accepts = (a0 == TypeKind::MAP);
        }
        record(accepts ? Rel::OK : Rel::UNKNOWN);
        if (!accepts) ++stats_.degradedBuiltinCalls;
    }

    // ---- func -----------------------------------------------------------
    void scanFunc(const std::vector<Token>& t, size_t i) {
        if (i + 1 >= t.size() || t[i + 1].kind != TokenKind::IDENTIFIER) return;
        const std::string name = t[i + 1].text;

        FuncSig sig;
        size_t j = i + 2;
        if (j < t.size() && t[j].kind == TokenKind::LPAREN) {
            size_t close = matchClose(t, j);
            for (size_t k = j + 1; k < close; ++k) {
                if (t[k].kind != TokenKind::IDENTIFIER) continue;
                ++sig.params;
                ++stats_.totalParams;
                if (k + 1 < close && t[k + 1].kind == TokenKind::COLON) {
                    sig.paramsTyped = true;
                    ++stats_.typedParams;
                }
            }
            j = close < t.size() ? close + 1 : j;
        }
        if (j < t.size() && t[j].kind == TokenKind::LBRACE) {
            size_t bodyEnd = matchClose(t, j);
            sig.ret = inferReturnType(t, j + 1, bodyEnd);
            sig.retKnown = (sig.ret != TypeKind::UNKNOWN);
            scopes_.push_back({});
            funcEnds_.push_back(bodyEnd);
        }
        sigs_[name] = sig;
        ++stats_.funcSignatures;
    }

    // 从函数体收集所有 return 表达式的类型，全部一致才认。
    //
    // 一致性要求是硬的：实测 `func f() { if (true) { return }; return 5 }`
    // 打印 nil —— 有「无值 return」的函数，返回类型就是不确定的。
    TypeKind inferReturnType(const std::vector<Token>& t, size_t from, size_t to) {
        TypeKind acc = TypeKind::UNKNOWN;
        for (size_t i = from; i < to; ++i) {
            if (t[i].line <= 0) continue;
            if (t[i].kind == TokenKind::FUNC) {   // 嵌套函数：整段跳过
                size_t b = i;
                while (b < to && t[b].kind != TokenKind::LBRACE) ++b;
                if (b >= to) break;
                i = matchClose(t, b);
                continue;
            }
            if (t[i].kind != TokenKind::RETURN) continue;
            if (i + 1 >= to) return TypeKind::UNKNOWN;
            TokenKind nk = t[i + 1].kind;
            if (nk == TokenKind::SEMICOLON || nk == TokenKind::RBRACE ||
                nk == TokenKind::END) {
                return TypeKind::UNKNOWN;   // 无值 return
            }
            size_t end = 0;
            TypeKind rt = exprType(t, i + 1, end);
            for (size_t k = i + 1; k < end; ++k) {   // 多返回值 return 1, 2
                if (t[k].kind == TokenKind::COMMA) { rt = TypeKind::UNKNOWN; break; }
            }
            if (rt == TypeKind::UNKNOWN || rt == TypeKind::NIL)
                return TypeKind::UNKNOWN;
            if (acc == TypeKind::UNKNOWN) {
                acc = rt;
            } else if (relate(acc, rt) != Rel::OK) {
                return TypeKind::UNKNOWN;   // 返回值类型不一致 -> 不可知
            } else if (isNumeric(acc) && isNumeric(rt)) {
                acc = TypeKind::FLOAT;
            }
            if (end > i + 1) i = end - 1;
        }
        return acc;
    }

    // ---- struct ---------------------------------------------------------
    //
    // 实测：字段标注 `a: int = 7` 语法被接受，但初值同样被丢弃（p.a == nil）。
    // class 字段带初值根本不编译（"Variable 'a' not declared"），
    // 所以「字段」这一类只有 struct 需要处理。
    //
    // 返回**下一个该扫的位置**，停在字段初值之前 —— 与 scanVarDecl 同一个
    // 理由：初值里可能有需要检查的调用。
    size_t scanStruct(const std::vector<Token>& t, size_t i) {
        if (i + 1 < t.size() && t[i + 1].kind == TokenKind::IDENTIFIER)
            structNames_.insert(t[i + 1].text);
        size_t j = i;
        while (j < t.size() && t[j].kind != TokenKind::LBRACE) ++j;
        if (j >= t.size()) return i + 1;
        size_t close = matchClose(t, j);
        size_t k = j + 1;
        size_t resume = j + 1;
        while (k < close) {
            if (t[k].line <= 0 || t[k].kind != TokenKind::IDENTIFIER) { ++k; continue; }
            const Token nameTok = t[k];
            size_t m = k + 1;
            if (m < close && t[m].kind == TokenKind::COLON) {
                ++stats_.annotatedDecls;
                ++m;
                TyEscape why = TyEscape::NO_ANNOTATION;
                TypeKind declared = parseAnnotation(t, m, why);
                if (m < close && t[m].kind == TokenKind::ASSIGN) {
                    size_t end = 0;
                    TypeKind actual = exprType(t, m + 1, end);
                    checkAnnotatedInit(nameTok, declared, actual, why, true);
                    resume = m + 1;   // 主循环从字段初值继续
                } else {
                    escape(why);
                }
            }
            k = m;
        }
        return resume;
    }

    std::vector<TyDiag> diags_;
    TypeCheckStats stats_;
    std::map<std::string, TypeKind> globals_;
    std::vector<std::map<std::string, TypeKind>> scopes_;
    std::vector<size_t> funcEnds_;
    std::map<std::string, FuncSig> sigs_;
    std::vector<std::pair<std::string, size_t>> pendingPoison_;
    std::set<std::string> structNames_;
};

// ===========================================================================
// 挂载点实现
// ===========================================================================
//
// 为什么统计走环境变量而不是命令行开关：`interpreter/main.cpp` 本轮不能动
//（M2-A 在改），加 flag 得先改它。环境变量是这个约束下唯一不动别人文件的
// 做法，而且它有一个命令行开关没有的好处：**不会有人忘了加**。
//
// 用法：
//     EKO_TYPE_STATS=1 ekoc prog.eko            （Windows: $env:EKO_TYPE_STATS=1）
// 输出走 stderr，不污染 stdout —— golden 判定是逐字节比 stdout 的。
inline void SemanticAnalyzer::runTypeCheck(const std::vector<Token>& tokens) {
    TypeChecker tc;
    const std::vector<TyDiag> diags = tc.run(tokens);
    tcStats_ = tc.stats();

    for (const TyDiag& d : diags) {
        errors.emplace_back(d.err.message, d.err.line, d.err.column);
        if (error_callback) error_callback(errors.back());
    }

    if (!std::getenv("EKO_TYPE_STATS")) return;

    const TypeCheckStats& s = tcStats_;
    std::fprintf(stderr,
        "[typecheck] slots=%d resolved=%d unknown=%d mismatch=%d "
        "unknown_ratio=%.1f%%\n",
        s.slots, s.resolved, s.unknown, s.mismatches, s.unknownRatio() * 100.0);
    std::fprintf(stderr,
        "[typecheck] annotated_decls=%d builtin_arg_slots=%d "
        "func_signatures=%d user_call_sites=%d param_typed_call_sites=%d\n",
        s.annotatedDecls, s.builtinArgSlots, s.funcSignatures,
        s.userCallSites, s.paramCallSites);
    std::fprintf(stderr,
        "[typecheck] params total=%d typed=%d  "
        "(typed==0 => 形参类型全不可知 => 大多数函数返回值类型也推不出)\n",
        s.totalParams, s.typedParams);
    std::fprintf(stderr,
        "[typecheck] dynamic-dependence assign_type_changes=%d "
        "degraded_builtin_calls=%d ret_type_conflicts=%d\n",
        s.assignTypeChanges, s.degradedBuiltinCalls, s.retTypeConflicts);
    for (int i = 0; i < int(TyEscape::ESCAPE_COUNT); ++i) {
        if (s.escapes[i]) {
            std::fprintf(stderr, "[typecheck] escape %-16s %d\n",
                         escapeName(TyEscape(i)), s.escapes[i]);
        }
    }
}

#endif  // EKO_COMPILER_TYPECHECKER_HPP
