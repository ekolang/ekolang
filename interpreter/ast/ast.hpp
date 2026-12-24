#pragma once
// 2.1 AST 节点定义 —— 语法无关的树表示（header-only）
#include <string>
#include <memory>
#include <vector>
#include <iostream>
#include <sstream>
#include <variant>
#include <cstdint>

namespace ast {

// ───────────────────────── 前向声明 ─────────────────────────
struct AstVisitor; // 用于将来语义分析 / 编译（visitor 模式）

// ───────────────────────── 基础接口 ─────────────────────────
// 所有节点统一继承自 Node，提供位置信息与序列化能力。
struct Node {
    int line = 0;   // 起始行（1-based，来自词法器）
    int column = 0; // 起始列
    virtual ~Node() = default;
    virtual void accept(AstVisitor&) const = 0;
    // 序列化为可读 JSON（2.5 AST 序列化）
    virtual void toJson(std::ostream& os, int indent = 0) const = 0;

    // ── 语法细节（用于代码格式化工具，如 gofmt）──────────────────
    // 这些字段保留源码中的语法细节，AST 本身不依赖它们。
    // 解析器可以选择填充这些字段，格式化工具可以读取它们来保留原始语法。
    bool hasParens = false;           // 是否被括号包裹，如 (a + b)
    std::string leadingComment;       // 前导注释，如 // comment
    std::string trailingComment;      // 尾随注释，如 a + b // comment
};

// 表达式 / 语句的公共基类
struct Expr : Node {
    virtual std::unique_ptr<Expr> clone() const = 0;  // 深拷贝（复合赋值降格用）
};
struct Stmt : Node {};

// ───────────────────────── 小工具 ─────────────────────────
inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            case '\r': out += "\\r"; break;
            default:   out += c;
        }
    }
    return out;
}
inline void indentTo(std::ostream& os, int indent) {
    for (int i = 0; i < indent; ++i) os << "  ";
}
inline void kv(std::ostream& os, int indent, const std::string& key, const std::string& val) {
    indentTo(os, indent);
    os << "\"" << key << "\": \"" << jsonEscape(val) << "\"";
}

// ════════════════════ 表达式节点 ════════════════════

struct LiteralExpr : Expr {
    enum class Type { INT, FLOAT, STRING, BOOL, NONE } type;
    std::string value; // 原始文本（保留用于序列化/调试）

    // ── 预计算值 ────────────────────────────────────────────────────
    // 解析阶段即完成求值，避免每次求值重复解析字符串。
    // variant 按类型存储；NONE 用 monostate 占位。
    using PrecomputedValue = std::variant<std::monostate, int64_t, double, std::string, bool>;
    PrecomputedValue precomputed;

    LiteralExpr(Type t, std::string v) : type(t), value(std::move(v)) {
        precompute();
    }

    // ── 静态工厂（常量折叠结果构造用）────────────────────────────
    static std::unique_ptr<LiteralExpr> fromInt(int64_t v) {
        auto e = std::make_unique<LiteralExpr>(Type::INT, std::to_string(v));
        e->precomputed = v;
        return e;
    }
    static std::unique_ptr<LiteralExpr> fromFloat(double v) {
        auto e = std::make_unique<LiteralExpr>(Type::FLOAT, std::to_string(v));
        e->precomputed = v;
        return e;
    }
    static std::unique_ptr<LiteralExpr> fromBool(bool v) {
        auto e = std::make_unique<LiteralExpr>(Type::BOOL, v ? "true" : "false");
        e->precomputed = v;
        return e;
    }
    static std::unique_ptr<LiteralExpr> fromNone() {
        return std::make_unique<LiteralExpr>(Type::NONE, "none");
    }

    // ── 类型安全的取值辅助 ────────────────────────────────────────
    double asDouble() const {
        if (auto* p = std::get_if<int64_t>(&precomputed)) return static_cast<double>(*p);
        if (auto* p = std::get_if<double>(&precomputed)) return *p;
        return 0.0;
    }
    int64_t asInt() const {
        if (auto* p = std::get_if<int64_t>(&precomputed)) return *p;
        if (auto* p = std::get_if<double>(&precomputed)) return static_cast<int64_t>(*p);
        return 0;
    }
    bool asBool() const {
        if (auto* p = std::get_if<bool>(&precomputed)) return *p;
        return false;
    }
    const std::string& asString() const {
        static const std::string empty;
        if (auto* p = std::get_if<std::string>(&precomputed)) return *p;
        return empty;
    }

    // ── 常量折叠 ──────────────────────────────────────────────────
    // 尝试将 a op b 在编译期求值，返回折叠后的 LiteralExpr。
    // 无法折叠时返回 nullptr（调用方应保留原 BinaryExpr）。
    static std::unique_ptr<LiteralExpr> fold(const LiteralExpr& a,
                                              const std::string& op,
                                              const LiteralExpr& b) {
        auto isNumeric = [](const LiteralExpr& e) {
            return e.type == Type::INT || e.type == Type::FLOAT;
        };

        // 数值算术与比较
        if (isNumeric(a) && isNumeric(b)) {
            double av = a.asDouble();
            double bv = b.asDouble();

            if (op == "+") return fromFloat(av + bv);
            if (op == "-") return fromFloat(av - bv);
            if (op == "*") return fromFloat(av * bv);
            if (op == "/") {
                if (bv == 0.0) return nullptr; // 除零不折叠
                return fromFloat(av / bv);
            }
            if (op == "%") {
                if (bv == 0.0) return nullptr;
                if (a.type == Type::INT && b.type == Type::INT)
                    return fromInt(a.asInt() % b.asInt());
                return nullptr;
            }
            // 比较运算 → BOOL
            if (op == "<")  return fromBool(av < bv);
            if (op == ">")  return fromBool(av > bv);
            if (op == "<=") return fromBool(av <= bv);
            if (op == ">=") return fromBool(av >= bv);
            if (op == "==") return fromBool(av == bv);
            if (op == "!=") return fromBool(av != bv);
        }

        // BOOL 逻辑运算
        if (a.type == Type::BOOL && b.type == Type::BOOL) {
            bool av = a.asBool();
            bool bv = b.asBool();
            if (op == "and") return fromBool(av && bv);
            if (op == "or")  return fromBool(av || bv);
            if (op == "==") return fromBool(av == bv);
            if (op == "!=") return fromBool(av != bv);
        }

        // 字符串拼接
        if (a.type == Type::STRING && b.type == Type::STRING && op == "+") {
            return std::make_unique<LiteralExpr>(Type::STRING,
                a.asString() + b.asString());
        }

        return nullptr; // 无法折叠
    }

    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Literal\", \"type\": \"";
        switch (type) {
            case Type::INT:    os << "int"; break;
            case Type::FLOAT:  os << "float"; break;
            case Type::STRING: os << "string"; break;
            case Type::BOOL:   os << "bool"; break;
            case Type::NONE:   os << "none"; break;
        }
        os << "\", \"value\": \"" << jsonEscape(value) << "\"}";
    }
    std::unique_ptr<Expr> clone() const override {
        auto e = std::make_unique<LiteralExpr>(type, value);
        e->precomputed = precomputed;
        return e;
    }

private:
    // 构造时根据 type 解析 value 填充 precomputed
    void precompute() {
        switch (type) {
            case Type::INT: {
                try { precomputed = static_cast<int64_t>(std::stoll(value)); }
                catch (...) { /* 解析失败保持 monostate */ }
                break;
            }
            case Type::FLOAT: {
                try { precomputed = std::stod(value); }
                catch (...) { /* 解析失败保持 monostate */ }
                break;
            }
            case Type::BOOL:
                precomputed = (value == "true");
                break;
            case Type::STRING:
                precomputed = value;
                break;
            case Type::NONE:
            default:
                break; // monostate
        }
    }
};

struct VariableExpr : Expr {
    std::string name;
    explicit VariableExpr(std::string n) : name(std::move(n)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Variable\", \"name\": \"" << jsonEscape(name) << "\"}";
    }
    std::unique_ptr<Expr> clone() const override { return std::make_unique<VariableExpr>(name); }
};

// 成员访问：a.b.c（左结合）
struct MemberExpr : Expr {
    std::unique_ptr<Expr> object;
    std::string member;
    MemberExpr(std::unique_ptr<Expr> o, std::string m)
        : object(std::move(o)), member(std::move(m)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Member\", \"member\": \"" << jsonEscape(member) << "\", \"object\": ";
        object->toJson(os, indent);
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<MemberExpr>(object->clone(), member);
    }
};

// 索引访问：a[expr]
struct IndexExpr : Expr {
    std::unique_ptr<Expr> object;
    std::unique_ptr<Expr> index;
    IndexExpr(std::unique_ptr<Expr> o, std::unique_ptr<Expr> i)
        : object(std::move(o)), index(std::move(i)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Index\", \"object\": ";
        object->toJson(os, indent);
        os << ", \"index\": ";
        index->toJson(os, indent);
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<IndexExpr>(object->clone(), index->clone());
    }
};

// channel 接收：`<-ch`。
//
// 为什么是「表达式」而不是「语句」：接收必须能嵌在表达式里，
// 这是它和发送最根本的区别。VM 侧同样把它放在一元运算符的位置
// （Compiler.hpp 的 parseNot），所以 AST 这边也放在一元层。
//
// 形状对齐 UnaryExpr —— `<-ch` 就是「前缀运算符 + 单个操作数」，
// 没有理由自造一套。
//
// 2026-09-30 新增。**本节点只负责「能解析」，还不能执行**：
//   - native 后端还没有 emitExpr 分支，也没有 EkoChan 运行时
//     （eko_runtime.h 里 channel 函数数为 0）
//   - 造 channel 的 `make(chan T, N)` 也还解析不了 —— AST 缺整套类型语法，
//     `make([]int, 3)` 同样失败。详见 docs/tech/14-channel-ast-change-surface.md
//
// 也就是说：`ch <- 1` 能进 AST 了，但 `make(chan int, 1)` 还进不来，
// 所以**端到端的 channel 仍然跑不通**。这是分步实施的预期中间态。
struct RecvExpr : Expr {
    std::unique_ptr<Expr> channel; // 接收操作数（应求值为 channel）
    explicit RecvExpr(std::unique_ptr<Expr> c) : channel(std::move(c)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"ChanRecv\", \"channel\": ";
        if (channel) channel->toJson(os, indent); else os << "null";
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<RecvExpr>(channel ? channel->clone() : nullptr);
    }
};

// 切片：`a[low:high]`。任一端可以省略（`a[:2]` / `a[1:]` / `a[:]`），
// 省略的那一端在构造时存 nullptr，由各后端解释成「开头」/「结尾」。
//
// 为什么单独一个节点而不是给 IndexExpr 加两个字段：索引的语义是
// 「取一个元素」，切片是「造一个新容器」，两者在类型检查、赋值目标
// 判定（`a[0] = v` 合法、`a[1:2] = v` 不合法）、常量折叠上都不一样。
// 挤进一个节点的话，每个后端都要到处判「这次到底是哪种」，漏判了就是
// 静默走错分支。
// ── 类型 ──────────────────────────────────────────────────────────
//
// 2026-09-30 新增。语言里**曾经完全没有类型节点**：`make(chan int, 2)` 里那个
// `int` 是靠 parser 吃掉 token、不求值不建节点实现的（见 docs/tech/14 §2.2.1），
// `var ch chan int` 则直接报「Variable 'int' not declared」。
// 代价是类型信息在进后端之前就消失了 —— 后端拿到的只是「一个 int 大小的值」，
// 而且「哪些名字算类型」被内建转换函数表意外决定（bool/float/int64 全都失效）。
//
// 只有两种形状，因为语言里**只有**这两种类型语法：
//     NAMED   int / bool / string / ...   （内建类型名，core/Builtins.hpp 的
//                                         ekoIsTypeName 是唯一判据）
//     CHAN    chan T                     （T 本身是一个 TypeExpr）
//
// 刻意**不含** `[]T` / `map[K]V` / `func(...) T`：语言里没有这些语法，
// VM 也不支持，凭空加节点就是凭空发明语义。要加时先确认 VM 支持什么。
struct TypeExpr : Expr {
    enum class Kind : uint8_t { NAMED, CHAN };
    Kind kind;
    std::string name;              // NAMED：类型名（已校验是合法类型名）
    std::unique_ptr<Expr> elem;    // CHAN：元素类型（必填，是另一个 TypeExpr）
    TypeExpr(Kind k, std::string n, std::unique_ptr<Expr> e)
        : kind(k), name(std::move(n)), elem(std::move(e)) {}
    static std::unique_ptr<TypeExpr> named(std::string n) {
        return std::make_unique<TypeExpr>(Kind::NAMED, std::move(n), nullptr);
    }
    static std::unique_ptr<TypeExpr> channel(std::unique_ptr<Expr> e) {
        return std::make_unique<TypeExpr>(Kind::CHAN, std::string(), std::move(e));
    }
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        if (kind == Kind::NAMED) {
            os << "{\"kind\": \"TypeName\", \"name\": \"" << jsonEscape(name) << "\"}";
        } else {
            os << "{\"kind\": \"ChanType\", \"elem\": ";
            if (elem) elem->toJson(os, indent); else os << "null";
            os << "}";
        }
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<TypeExpr>(
            kind, name, elem ? elem->clone() : nullptr);
    }
};

// 造一个 channel：`make(chan T, n)` 与 `chan(T, n)` **归一成同一个节点**。
//
// 为什么两种写法一个节点：`chan(T, n)` 是 channel 字面量（你选定的语法），
// `make(chan T, n)` 是全语言唯一一处**历史上**存在的类型位置写法。
// 两者语义完全相同，后端不该为它们写两遍发射逻辑 —— 尤其是「缓冲区满了怎么办」
// 这种必须两端一致的行为，写两遍就一定会漂。所以在这里收敛成一个。
//
// `capacity` 可空：为空 = 无缓冲 channel。VM 的 OP_CHAN_MAKE 总是带一个 size
// 操作数（无缓冲就是 0），所以发射端负责把 null 补成常量 0。
struct MakeChanExpr : Expr {
    // 元素类型，**恒为 TypeExpr(Kind::NAMED)**。
    //
    // 这里刻意不让它装 ChanType：`make(chan int, 2)` 的类型位置整体是
    // `chan int`，但造出来的是**一个 int 的 channel**，所以这个字段记的是
    // 被包在里面的那个。若让它装 ChanType，同一个字段在
    // `make(chan int, 2)` 与 `chan(int, 2)` 两条路径上就是两种形状，
    // 每个后端都得写「是不是 ChanType？再取一层」，漏判一处就静默发射错。
    std::unique_ptr<Expr> elemType;
    std::unique_ptr<Expr> capacity; // 可空 = 无缓冲
    MakeChanExpr(std::unique_ptr<Expr> t, std::unique_ptr<Expr> cap)
        : elemType(std::move(t)), capacity(std::move(cap)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"MakeChan\", \"elemType\": ";
        if (elemType) elemType->toJson(os, indent); else os << "null";
        os << ", \"capacity\": ";
        if (capacity) capacity->toJson(os, indent); else os << "null";
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<MakeChanExpr>(
            elemType ? elemType->clone() : nullptr,
            capacity ? capacity->clone() : nullptr);
    }
};

struct SliceExpr : Expr {
    std::unique_ptr<Expr> object;
    std::unique_ptr<Expr> low;   // nullptr = 从头
    std::unique_ptr<Expr> high;  // nullptr = 到尾
    SliceExpr(std::unique_ptr<Expr> o, std::unique_ptr<Expr> l,
              std::unique_ptr<Expr> h)
        : object(std::move(o)), low(std::move(l)), high(std::move(h)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Slice\", \"object\": ";
        object->toJson(os, indent);
        os << ", \"low\": ";
        if (low) low->toJson(os, indent); else os << "null";
        os << ", \"high\": ";
        if (high) high->toJson(os, indent); else os << "null";
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<SliceExpr>(
            object->clone(), low ? low->clone() : nullptr,
            high ? high->clone() : nullptr);
    }
};

// 后缀自增/自减 `x++` / `x--`。语义取「自增前的值」（与 VM 的
// parsePostfix 一致：先取旧值入表达式，再自增目标变量）。
struct IncDecrExpr : Expr {
    std::string op; // "++" / "--"
    std::unique_ptr<Expr> target;
    IncDecrExpr(std::string o, std::unique_ptr<Expr> t)
        : op(std::move(o)), target(std::move(t)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"IncDecr\", \"op\": \"" << jsonEscape(op) << "\", \"target\": ";
        target->toJson(os, indent);
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<IncDecrExpr>(op, target->clone());
    }
};

struct UnaryExpr : Expr {
    std::string op; // "not" / "-" / "!"
    std::unique_ptr<Expr> operand;
    UnaryExpr(std::string o, std::unique_ptr<Expr> e)
        : op(std::move(o)), operand(std::move(e)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Unary\", \"op\": \"" << jsonEscape(op) << "\", \"operand\": ";
        operand->toJson(os, indent);
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<UnaryExpr>(op, operand->clone());
    }
};

struct BinaryExpr : Expr {
    std::string op;
    std::unique_ptr<Expr> left;
    std::unique_ptr<Expr> right;
    BinaryExpr(std::string o, std::unique_ptr<Expr> l, std::unique_ptr<Expr> r)
        : op(std::move(o)), left(std::move(l)), right(std::move(r)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Binary\", \"op\": \"" << jsonEscape(op) << "\", \"left\": ";
        left->toJson(os, indent);
        os << ", \"right\": ";
        right->toJson(os, indent);
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<BinaryExpr>(op, left->clone(), right->clone());
    }
};

struct AssignExpr : Expr {
    std::unique_ptr<Expr> target;       // Variable / Member / Index
    std::unique_ptr<Expr> value;
    AssignExpr(std::unique_ptr<Expr> t, std::unique_ptr<Expr> v)
        : target(std::move(t)), value(std::move(v)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Assign\", \"target\": ";
        target->toJson(os, indent);
        os << ", \"value\": ";
        value->toJson(os, indent);
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<AssignExpr>(target->clone(), value->clone());
    }
};

struct CallExpr : Expr {
    std::unique_ptr<Expr> callee;
    std::vector<std::unique_ptr<Expr>> arguments;
    CallExpr(std::unique_ptr<Expr> c) : callee(std::move(c)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Call\", \"callee\": ";
        callee->toJson(os, indent);
        os << ", \"args\": [";
        for (size_t i = 0; i < arguments.size(); ++i) {
            if (i) os << ", ";
            arguments[i]->toJson(os, indent);
        }
        os << "]}";
    }
    std::unique_ptr<Expr> clone() const override {
        auto c = std::make_unique<CallExpr>(callee->clone());
        c->arguments.reserve(arguments.size());
        for (auto& a : arguments) c->arguments.push_back(a->clone());
        return c;
    }
};

struct TernaryExpr : Expr {
    std::unique_ptr<Expr> cond;
    std::unique_ptr<Expr> thenE;
    std::unique_ptr<Expr> elseE;
    TernaryExpr(std::unique_ptr<Expr> c, std::unique_ptr<Expr> t, std::unique_ptr<Expr> e)
        : cond(std::move(c)), thenE(std::move(t)), elseE(std::move(e)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Ternary\", \"cond\": ";
        cond->toJson(os, indent);
        os << ", \"then\": ";
        thenE->toJson(os, indent);
        os << ", \"else\": ";
        elseE->toJson(os, indent);
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        return std::make_unique<TernaryExpr>(cond->clone(), thenE->clone(), elseE->clone());
    }
};

struct MapExpr : Expr {
    std::vector<std::pair<std::unique_ptr<Expr>, std::unique_ptr<Expr>>> entries;
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Map\", \"entries\": [";
        for (size_t i = 0; i < entries.size(); ++i) {
            if (i) os << ", ";
            os << "{\"key\": ";
            entries[i].first->toJson(os, indent);
            os << ", \"value\": ";
            entries[i].second->toJson(os, indent);
            os << "}";
        }
        os << "]}";
    }
    std::unique_ptr<Expr> clone() const override {
        auto m = std::make_unique<MapExpr>();
        for (auto& kv : entries)
            m->entries.emplace_back(kv.first->clone(), kv.second->clone());
        return m;
    }
};

struct ListExpr : Expr {
    std::vector<std::unique_ptr<Expr>> elements;
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"List\", \"elements\": [";
        for (size_t i = 0; i < elements.size(); ++i) {
            if (i) os << ", ";
            elements[i]->toJson(os, indent);
        }
        os << "]}";
    }
    std::unique_ptr<Expr> clone() const override {
        auto l = std::make_unique<ListExpr>();
        for (auto& e : elements) l->elements.push_back(e->clone());
        return l;
    }
};

// ════════════════════ 语句节点 ════════════════════

struct ExprStmt : Stmt {
    std::unique_ptr<Expr> expression;
    explicit ExprStmt(std::unique_ptr<Expr> e) : expression(std::move(e)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"ExprStmt\", \"expr\": ";
        expression->toJson(os, indent);
        os << "}";
    }
};

struct BlockStmt : Stmt {
    std::vector<std::unique_ptr<Stmt>> statements;
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Block\", \"stmts\": [";
        for (size_t i = 0; i < statements.size(); ++i) {
            if (i) os << ", ";
            statements[i]->toJson(os, indent);
        }
        os << "]}";
    }
};

// ── M1 / G1：匿名函数字面量 `func(a, b) { ... }` ──────────────────
//
// **为什么排在 BlockStmt 之后**（而其他 Expr 都排在 ExprStmt 之前）：
// 它有一个 `std::unique_ptr<BlockStmt> body` 成员，toJson() 与析构都要在
// BlockStmt **完整定义**之后才能实例化。放在 ExprStmt 之前只有两条路：
// 前向声明 + 把 toJson 挪出类体（多一处声明/定义分离的样板），
// 或者挪到这里。选后者，与文件里既有的「定义顺序 = 依赖顺序」惯例一致。
//
// 为什么必须是**独立的 Expr 节点**而不能复用 FuncStmt：FuncStmt 是语句，
// 一旦在语句里复用，`f := func(...) {...}` 就得先建语句再拆出来，而 AST
// 里没有「取语句里的那个函数」这条路（unique_ptr 是单向所有权）。
//
// 为什么 params / body 直接存而不指回 FuncStmt：LambdaExpr 要能出现在
// 表达式里的任何位置（map 的值、列表元素、实参、赋值右值），存一份
// 自己的形参表与函数体最省事，也不会因为 FuncStmt 被复用/移动而失效。
struct LambdaExpr : Expr {
    std::vector<std::string> params;
    std::unique_ptr<BlockStmt> body;
    LambdaExpr() = default;
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Lambda\", \"params\": [";
        for (size_t i = 0; i < params.size(); ++i) {
            if (i) os << ", ";
            os << "\"" << params[i] << "\"";
        }
        os << "], \"body\": ";
        if (body) body->toJson(os, indent); else os << "null";
        os << "}";
    }
    std::unique_ptr<Expr> clone() const override {
        auto l = std::make_unique<LambdaExpr>();
        l->params = params;
        // 函数体**深拷贝**才能保证两个 lambda 不共享一份可改的 AST，而 AST
        // 的所有权是 unique_ptr —— 之后对函数体的任何改写（复合赋值降格就是
        // 改写）会同时打到两个 lambda 上。
        //
        // BlockStmt::statements 里装的是 Stm，而 **Stmt 没有 clone 方法**
        // （只有 Expr 有，见 Expr::clone 的注释「复合赋值降格用」）。所以这里
        // 做不到深拷贝，只能明确失败，而不是静默共享。
        //
        // 触发条件说明白：`clone()` 目前只有复合赋值降格在用
        // （parser.hpp:925 makeCompoundAssign），而那里 clone 的是
        // MemberExpr / IndexExpr / VariableExpr 三种目标。lambda 出现在赋值
        // 目标位置是语法错误，所以**这条路径对 lambda 不可达**。万一将来有人
        // 让它可达，会立刻撞上这个 throw，而不是静默共享 AST。
        if (body) {
            throw std::logic_error(
                "LambdaExpr::clone 尚未实现（lambda 函数体的深拷贝需要 "
                "Stmt 层的 clone 能力）。当前唯一调用者是复合赋值降格，"
                "它不会把 lambda 当作赋值目标，所以这是不可达路径。");
        }
        return l;
    }
};

struct VarStmt : Stmt {
    std::string name;
    bool isConst;
    std::unique_ptr<Expr> initializer; // 可空
    // 类型标注：`var ch chan int` 的 `chan int`。可空 = 没写标注。
    //
    // 2026-09-30 新增。**标注本身不产生任何运行期语义** —— 本语言是动态类型，
    // 变量真正的类型由初始化器决定。所以这个字段的作用只有一个：
    // 让 `var ch chan int` 能**被解析**，且解析器不会把 `chan int` 当成
    // 初始化表达式去求值（那正是它此前报「Variable 'int' not declared」的原因）。
    // 后端可以选择忽略它。
    std::unique_ptr<Expr> typeAnnotation;
    // 第 4 个参数带默认值：parser.hpp 之外的构造点（以及将来）不用改。
    VarStmt(std::string n, bool c, std::unique_ptr<Expr> init,
            std::unique_ptr<Expr> typeAnn = nullptr)
        : name(std::move(n)), isConst(c), initializer(std::move(init)),
          typeAnnotation(std::move(typeAnn)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"" << (isConst ? "Const" : "Var") << "\", \"name\": \""
           << jsonEscape(name) << "\", \"type\": ";
        if (typeAnnotation) typeAnnotation->toJson(os, indent);
        else os << "null";
        os << ", \"init\": ";
        if (initializer) initializer->toJson(os, indent);
        else os << "null";
        os << "}";
    }
};

struct FuncStmt : Stmt {
    std::string name;
    std::vector<std::string> params;
    std::unique_ptr<BlockStmt> body;
    FuncStmt(std::string n, std::vector<std::string> p, std::unique_ptr<BlockStmt> b)
        : name(std::move(n)), params(std::move(p)), body(std::move(b)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Func\", \"name\": \"" << jsonEscape(name) << "\", \"params\": [";
        for (size_t i = 0; i < params.size(); ++i) {
            if (i) os << ", ";
            os << "\"" << jsonEscape(params[i]) << "\"";
        }
        os << "], \"body\": ";
        body->toJson(os, indent);
        os << "}";
    }
};

// `struct Name { a int, b str }`
//
// 与 ClassStmt 的关键差别：class 体里装**方法**（运行期有函数体），
// struct 体里装**字段声明**（只有名字和类型，自身不产生任何运行期代码）。
// 字段存成有序 vector 而不是 map：实例化时要按声明顺序往实例里塞键，
// 顺序错了会和 VM 侧的插入顺序不一致，print 的输出就分叉。
struct StructStmt : Stmt {
    struct Field {
        std::string name;
        std::string type;   // 原文照抄，不做校验 —— 类型系统还没有
    };
    std::string name;
    std::vector<Field> fields;
    StructStmt(std::string n, std::vector<Field> f)
        : name(std::move(n)), fields(std::move(f)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Struct\", \"name\": \"" << jsonEscape(name)
           << "\", \"fields\": [";
        for (size_t i = 0; i < fields.size(); ++i) {
            if (i) os << ", ";
            os << "{\"name\": \"" << jsonEscape(fields[i].name)
               << "\", \"type\": \"" << jsonEscape(fields[i].type) << "\"}";
        }
        os << "]}";
    }
};

struct ClassStmt : Stmt {
    std::string name;
    std::unique_ptr<BlockStmt> body; // 方法定义在 body 中（FuncStmt）
    ClassStmt(std::string n, std::unique_ptr<BlockStmt> b)
        : name(std::move(n)), body(std::move(b)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Class\", \"name\": \"" << jsonEscape(name) << "\", \"body\": ";
        body->toJson(os, indent);
        os << "}";
    }
};

struct IfStmt : Stmt {
    // `if x := f(); x > 0 { ... }` 的初始化子句，可空。
    // 有了它 `if data, err := f(); err != nil` 才能表达 —— 条件表达式本身
    // 装不下这条赋值。
    std::unique_ptr<Stmt> init;
    std::unique_ptr<Expr> condition;
    std::unique_ptr<Stmt> thenBranch;
    std::unique_ptr<Stmt> elseBranch; // 可空
    IfStmt(std::unique_ptr<Expr> c, std::unique_ptr<Stmt> t, std::unique_ptr<Stmt> e)
        : condition(std::move(c)), thenBranch(std::move(t)), elseBranch(std::move(e)) {}
    IfStmt(std::unique_ptr<Stmt> i, std::unique_ptr<Expr> c,
           std::unique_ptr<Stmt> t, std::unique_ptr<Stmt> e)
        : init(std::move(i)), condition(std::move(c)),
          thenBranch(std::move(t)), elseBranch(std::move(e)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"If\", \"cond\": ";
        condition->toJson(os, indent);
        os << ", \"then\": ";
        thenBranch->toJson(os, indent);
        os << ", \"else\": ";
        if (elseBranch) elseBranch->toJson(os, indent);
        else os << "null";
        os << "}";
    }
};

struct WhileStmt : Stmt {
    std::unique_ptr<Expr> condition;
    std::unique_ptr<Stmt> body;
    WhileStmt(std::unique_ptr<Expr> c, std::unique_ptr<Stmt> b)
        : condition(std::move(c)), body(std::move(b)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"While\", \"cond\": ";
        condition->toJson(os, indent);
        os << ", \"body\": ";
        body->toJson(os, indent);
        os << "}";
    }
};

// for 循环在解析阶段即降格为 while（2.4 语法糖展开）
struct ForStmt : Stmt {
    std::unique_ptr<Stmt> initializer; // Var/Const/ExprStmt，可空
    std::unique_ptr<Expr> condition;   // 可空（缺省为 true）
    std::unique_ptr<Expr> increment;   // 循环末表达式，可空
    std::unique_ptr<Stmt> body;
    ForStmt(std::unique_ptr<Stmt> i, std::unique_ptr<Expr> c,
            std::unique_ptr<Expr> inc, std::unique_ptr<Stmt> b)
        : initializer(std::move(i)), condition(std::move(c)),
          increment(std::move(inc)), body(std::move(b)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        // 序列化时保留 for 语义，便于阅读；编译/执行层仍按 while 处理
        indentTo(os, indent);
        os << "{\"kind\": \"For\", \"init\": ";
        if (initializer) initializer->toJson(os, indent); else os << "null";
        os << ", \"cond\": ";
        if (condition) condition->toJson(os, indent); else os << "{\"kind\":\"Literal\",\"type\":\"bool\",\"value\":\"true\"}";
        os << ", \"inc\": ";
        if (increment) increment->toJson(os, indent); else os << "null";
        os << ", \"body\": ";
        body->toJson(os, indent);
        os << "}";
    }
};

// `a := 1` 与 `a, b := f()`。名字与右侧表达式数量可以不等（f 返回多值时
// 右侧只有一个表达式），由各后端按「右边给几个就用几个」处理。
struct ShortVarDeclStmt : Stmt {
    std::vector<std::string> names;
    std::vector<std::unique_ptr<Expr>> values;
    ShortVarDeclStmt(std::vector<std::string> n, std::vector<std::unique_ptr<Expr>> v)
        : names(std::move(n)), values(std::move(v)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"ShortVarDecl\", \"names\": [";
        for (size_t i = 0; i < names.size(); ++i) { if (i) os << ", "; os << "\"" << names[i] << "\""; }
        os << "], \"values\": [";
        for (size_t i = 0; i < values.size(); ++i) { if (i) os << ", "; values[i]->toJson(os); }
        os << "]}";
    }
};

// `for k, v := range coll`。keyVar/valueVar 为空表示该位置未命名。
// 语义**与 Go 一致**（06 号报告 L2 已修）：单变量形式（keyVar 为空）绑定的是
// **键** —— map 的键、序列的下标、字符串各码点起点的字节下标。
// 注意这是**解析器记下的名字位置**，不是最终绑定：单变量时那个名字在名字位置上
// 是 valueVar，但后端把它绑到键位上。要值必须写两变量。
// 见 backends/NativeBackend.hpp 的 RangeStmt 分支与 vm/VMOptimized.hpp 的
// op_range_next。
struct RangeStmt : Stmt {
    std::string keyVar, valueVar;
    std::unique_ptr<Expr> collection;
    std::unique_ptr<Stmt>  body;
    RangeStmt(std::string k, std::string v, std::unique_ptr<Expr> c, std::unique_ptr<Stmt> b)
        : keyVar(std::move(k)), valueVar(std::move(v)),
          collection(std::move(c)), body(std::move(b)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Range\", \"key\": \"" << keyVar
           << "\", \"value\": \"" << valueVar << "\", \"collection\": ";
        collection->toJson(os);
        os << ", \"body\": ";
        body->toJson(os);
        os << "}";
    }
};

// `go f(x)` / `defer f(x)`。body 存被调用的表达式（通常是 CallExpr）。
struct GoStmt : Stmt {
    std::unique_ptr<Expr> call;
    explicit GoStmt(std::unique_ptr<Expr> c) : call(std::move(c)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Go\", \"call\": ";
        call->toJson(os);
        os << "}";
    }
};

struct DeferStmt : Stmt {
    std::unique_ptr<Expr> call;
    explicit DeferStmt(std::unique_ptr<Expr> c) : call(std::move(c)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Defer\", \"call\": ";
        call->toJson(os);
        os << "}";
    }
};

// channel 发送：`ch <- v`。
//
// 为什么是「语句」而不是「表达式」：发送是有副作用的动作，
// 它的值没有意义（VM 侧也只在语句层处理，Compiler.hpp 的 CHAN_RECEIVE 分支）。
// 接收则是表达式（见 RecvExpr）—— 一收一发，位置不同。
//
// 形状对齐 GoStmt / DeferStmt：「动词 + 表达式」，三者是一类。
//
// channel 字段存操作数本身（通常是 VariableExpr），而不是把它摊平成
// 「channel 名字字符串」。这样 `arr[i] <- v` 这种将来可能的形态
// 不用改节点结构。
//
// 2026-09-30 新增。限制同 RecvExpr：**只负责能解析，还不能执行**
// （native 侧无 emitStmt 分支、无 EkoChan 运行时）。
struct SendStmt : Stmt {
    std::unique_ptr<Expr> channel; // 左值：应求值为 channel
    std::unique_ptr<Expr> value;   // 右值：要发出去的东西
    SendStmt(std::unique_ptr<Expr> c, std::unique_ptr<Expr> v)
        : channel(std::move(c)), value(std::move(v)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"ChanSend\", \"channel\": ";
        if (channel) channel->toJson(os, indent); else os << "null";
        os << ", \"value\": ";
        if (value) value->toJson(os, indent); else os << "null";
        os << "}";
    }
};

struct ReturnStmt : Stmt {
    std::unique_ptr<Expr> value; // 可空
    explicit ReturnStmt(std::unique_ptr<Expr> v) : value(std::move(v)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Return\", \"value\": ";
        if (value) value->toJson(os, indent); else os << "null";
        os << "}";
    }
};

struct BreakStmt : Stmt {
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Break\"}";
    }
};

struct ContinueStmt : Stmt {
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Continue\"}";
    }
};

struct SwitchStmt : Stmt {
    std::unique_ptr<Expr> discriminant;
    struct CaseClause {
        std::unique_ptr<Expr> value; // 可空 => default
        std::unique_ptr<BlockStmt> body;
    };
    std::vector<CaseClause> cases;
    SwitchStmt(std::unique_ptr<Expr> d) : discriminant(std::move(d)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Switch\", \"discriminant\": ";
        discriminant->toJson(os, indent);
        os << ", \"cases\": [";
        for (size_t i = 0; i < cases.size(); ++i) {
            if (i) os << ", ";
            indentTo(os, indent + 1);
            os << "{\"value\": ";
            if (cases[i].value) cases[i].value->toJson(os, indent + 1);
            else os << "null";
            os << ", \"body\": ";
            cases[i].body->toJson(os, indent + 1);
            os << "}";
        }
        os << "]}";
    }
};

struct ImportStmt : Stmt {
    std::string module; // 模块路径（裸字符串，路径解析在语义阶段）
    explicit ImportStmt(std::string m) : module(std::move(m)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Import\", \"module\": \"" << jsonEscape(module) << "\"}";
    }
};

struct ExportStmt : Stmt {
    std::string name;          // 被导出的顶层名（`export add;` → "add"）
    std::vector<std::string> members;  // `export mod.a, mod.b;` 形式（可选）
    explicit ExportStmt(std::string n) : name(std::move(n)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Export\", \"name\": \"" << jsonEscape(name) << "\"}";
    }
};

struct ConsoleStmt : Stmt {
    std::string command; // print/input/read/write/clear/prompt
    std::vector<std::unique_ptr<Expr>> arguments;
    ConsoleStmt(std::string c) : command(std::move(c)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Console\", \"command\": \"" << jsonEscape(command) << "\", \"args\": [";
        for (size_t i = 0; i < arguments.size(); ++i) {
            if (i) os << ", ";
            arguments[i]->toJson(os, indent);
        }
        os << "]}";
    }
};

struct TryStmt : Stmt {
    std::unique_ptr<BlockStmt> tryBlock;
    std::unique_ptr<BlockStmt> catchBlock;
    // `catch e { ... }` 的绑定名（空 = `catch { ... }`）。catch 块里 e 是
    // 一个普通局部变量，值为错误消息字符串。
    std::string catchVar;
    TryStmt(std::unique_ptr<BlockStmt> t, std::unique_ptr<BlockStmt> c,
            std::string cv = {})
        : tryBlock(std::move(t)), catchBlock(std::move(c)),
          catchVar(std::move(cv)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Try\", \"catchVar\": \"" << jsonEscape(catchVar)
           << "\", \"try\": ";
        tryBlock->toJson(os, indent);
        os << ", \"catch\": ";
        catchBlock->toJson(os, indent);
        os << "}";
    }
};
// （catch 绑定名现在保存在 `TryStmt::catchVar`，上面那条「绑定没有被保存」的
//   旧注释已过时，2026-11-04 删除。）

struct SelectCase {
    // channel == nullptr 表示 default。
    std::unique_ptr<Expr> channel;   // recv: `<-ch` 的 ch；send: `ch <- v` 的 ch
    // 非空 = 发送分支 `case ch <- v:`（与 channel 成对）
    std::unique_ptr<Expr> sendValue;
    std::string var;                 // `case v := <-ch` 的 v（可空）
    // `case v, ok := <-ch` 的 ok（空 = 不绑定）
    std::string okVar;
    std::unique_ptr<BlockStmt> body;
    bool isSend() const { return sendValue != nullptr; }
};
struct SelectStmt : Stmt {
    std::vector<SelectCase> cases;
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Select\", \"cases\": [";
        for (size_t i = 0; i < cases.size(); ++i) {
            if (i) os << ", ";
            os << "{\"var\": \"" << jsonEscape(cases[i].var)
               << "\", \"okVar\": \"" << jsonEscape(cases[i].okVar)
               << "\", \"channel\": ";
            if (cases[i].channel) cases[i].channel->toJson(os, indent);
            else os << "null";
            os << ", \"sendValue\": ";
            if (cases[i].sendValue) cases[i].sendValue->toJson(os, indent);
            else os << "null";
            os << ", \"body\": ";
            cases[i].body->toJson(os, indent);
            os << "}";
        }
        os << "]}";
    }
};

struct Program {
    std::vector<std::unique_ptr<Stmt>> statements;
    void toJson(std::ostream& os, int indent = 0) const {
        indentTo(os, indent);
        os << "{\"kind\": \"Program\", \"body\": [";
        for (size_t i = 0; i < statements.size(); ++i) {
            if (i) os << ", ";
            statements[i]->toJson(os, indent + 1);
        }
        os << "]}";
    }
};

} // namespace ast
