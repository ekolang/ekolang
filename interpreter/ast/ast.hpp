#pragma once
// 2.1 AST 节点定义 —— 语法无关的树表示（header-only）
#include <string>
#include <memory>
#include <vector>
#include <iostream>
#include <sstream>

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
    std::string value; // 原始文本（语义分析阶段再求值）
    LiteralExpr(Type t, std::string v) : type(t), value(std::move(v)) {}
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
    std::unique_ptr<Expr> clone() const override { return std::make_unique<LiteralExpr>(type, value); }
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

struct VarStmt : Stmt {
    std::string name;
    std::string typeAnnotation; // 空表示未标注（渐进迁移）
    bool isConst;
    bool isOwn = false;
    bool isWeak = false;
    std::unique_ptr<Expr> initializer; // 可空
    VarStmt(std::string n, bool c, std::unique_ptr<Expr> init, std::string ty = "",
            bool own = false, bool weak = false)
        : name(std::move(n)), typeAnnotation(std::move(ty)), isConst(c),
          isOwn(own), isWeak(weak), initializer(std::move(init)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"" << (isConst ? "Const" : "Var") << "\", \"name\": \""
           << jsonEscape(name) << "\", \"type\": \"" << jsonEscape(typeAnnotation)
           << "\", \"init\": ";
        if (initializer) initializer->toJson(os, indent);
        else os << "null";
        os << "}";
    }
};

struct FuncStmt : Stmt {
    std::string name;
    std::vector<std::string> params;
    std::vector<std::string> paramTypes; // 与 params 等长，空串表示未标注
    std::vector<bool> paramIsConst;      // 与 params 等长，const 形参不可写
    std::vector<bool> paramIsOwn;        // 与 params 等长，own 形参独占转移
    std::vector<bool> paramIsMut;        // 与 params 等长，mut 形参可变借用
    std::vector<std::string> typeParams; // 泛型类型参数 <T>（单态化实现）
    std::string returnType;              // 空表示未标注
    std::unique_ptr<BlockStmt> body;
    bool isOverride = false;
    FuncStmt(std::string n, std::vector<std::string> p, std::unique_ptr<BlockStmt> b,
             bool ov = false, std::vector<std::string> pt = {}, std::string rt = "",
             std::vector<bool> pic = {}, std::vector<bool> pio = {}, std::vector<bool> pim = {},
             std::vector<std::string> tps = {})
        : name(std::move(n)), params(std::move(p)), paramTypes(std::move(pt)),
          paramIsConst(std::move(pic)), paramIsOwn(std::move(pio)), paramIsMut(std::move(pim)),
          typeParams(std::move(tps)), returnType(std::move(rt)),
          body(std::move(b)), isOverride(ov) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Func\", \"name\": \"" << jsonEscape(name)
           << "\", \"override\": " << (isOverride ? "true" : "false") << ", \"params\": [";
        for (size_t i = 0; i < params.size(); ++i) {
            if (i) os << ", ";
            os << "{\"name\": \"" << jsonEscape(params[i]) << "\", \"type\": \""
               << jsonEscape(i < paramTypes.size() ? paramTypes[i] : "") << "\"}";
        }
        os << "], \"returnType\": \"" << jsonEscape(returnType) << "\", \"body\": ";
        body->toJson(os, indent);
        os << "}";
    }
};

struct ClassStmt : Stmt {
    std::string name;
    std::string superclass; // 单继承基类，空表示无基类
    std::unique_ptr<BlockStmt> body; // 方法定义在 body 中（FuncStmt）
    bool isStruct = false;  // struct 值类型（无继承、无虚表）
    std::vector<std::string> typeParams; // 泛型 struct 类型参数 <T>（单态化实现）
    ClassStmt(std::string n, std::unique_ptr<BlockStmt> b, std::string base = "",
              bool strct = false, std::vector<std::string> tps = {})
        : name(std::move(n)), body(std::move(b)), superclass(std::move(base)),
          isStruct(strct), typeParams(std::move(tps)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"" << (isStruct ? "Struct" : "Class")
           << "\", \"name\": \"" << jsonEscape(name)
           << "\", \"superclass\": \"" << jsonEscape(superclass) << "\", \"body\": ";
        body->toJson(os, indent);
        os << "}";
    }
};

struct IfStmt : Stmt {
    std::unique_ptr<Expr> condition;
    std::unique_ptr<Stmt> thenBranch;
    std::unique_ptr<Stmt> elseBranch; // 可空
    IfStmt(std::unique_ptr<Expr> c, std::unique_ptr<Stmt> t, std::unique_ptr<Stmt> e)
        : condition(std::move(c)), thenBranch(std::move(t)), elseBranch(std::move(e)) {}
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
    std::unique_ptr<BlockStmt> catchBlock; // 骨架；异常绑定在语义阶段
    TryStmt(std::unique_ptr<BlockStmt> t, std::unique_ptr<BlockStmt> c)
        : tryBlock(std::move(t)), catchBlock(std::move(c)) {}
    void accept(AstVisitor&) const override {}
    void toJson(std::ostream& os, int indent = 0) const override {
        indentTo(os, indent);
        os << "{\"kind\": \"Try\", \"try\": ";
        tryBlock->toJson(os, indent);
        os << ", \"catch\": ";
        catchBlock->toJson(os, indent);
        os << "}";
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
