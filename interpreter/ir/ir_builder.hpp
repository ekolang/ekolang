#ifndef IR_BUILDER_HPP
#define IR_BUILDER_HPP

#include "ir.hpp"
#include "../ast/ast.hpp"
#include <memory>
#include <vector>
#include <string>
#include <unordered_map>

// ---------------------------------------------------------------------------
// IRBuilder：AST -> 语义 IR lowering（4.2）
//
// 消费真实 AST（ast/ast.hpp，ast:: 命名空间），将语法树降格为三地址码 IR：
//   * 作用域扁平化：变量统一映射为全局/局部名 + 临时寄存器 rN
//   * 控制流：if/while/for 降格为 LABEL + 条件跳转（for 在解析阶段已糖展开）
//   * 类型标注（4.3）：依据字面量 / 节点类型给每条指令打 IRType，
//     后端据此选择 INT / FLOAT / STRING 等字节码变体
//
// 与字节码后端解耦（见 4.1）：本文件不依赖任何 Opcode。
// ---------------------------------------------------------------------------

class IRBuilder {
public:
    explicit IRBuilder(IRModule& module) : m(module) {}

    // 顶层：转换整个 Program
    void build(const ast::Program& prog) {
        for (const auto& stmt : prog.statements)
            emitStmt(stmt.get());
        m.instructions.push_back(mk(IROpcode::HALT));
    }

private:
    IRModule& m;
    int nextReg = 0;
    std::unordered_map<std::string, IRType> globalType; // 全局名 -> 已知类型（类型传播）

    int allocReg() { return nextReg++; }

    IRInstruction mk(IROpcode op, int line = 0, int col = 0) {
        IRInstruction ins;
        ins.op = op;
        ins.line = line;
        ins.column = col;
        return ins;
    }

    int addConstant(const IRConstant& c) {
        m.constants.push_back(c);
        return (int)m.constants.size() - 1;
    }

    int addGlobal(const std::string& name) {
        for (size_t i = 0; i < m.globalNames.size(); i++)
            if (m.globalNames[i] == name) return (int)i;
        m.globalNames.push_back(name);
        return (int)m.globalNames.size() - 1;
    }

    int newLabel() {
        m.labels.push_back("L" + std::to_string(m.labels.size()));
        return (int)m.labels.size() - 1;
    }

    // ---- 4.3 类型标注辅助 ----
    static IRType litType(ast::LiteralExpr::Type t) {
        switch (t) {
            case ast::LiteralExpr::Type::INT: return IRType::INT;
            case ast::LiteralExpr::Type::FLOAT: return IRType::FLOAT;
            case ast::LiteralExpr::Type::STRING: return IRType::STRING;
            case ast::LiteralExpr::Type::BOOL: return IRType::BOOL;
            case ast::LiteralExpr::Type::NONE: return IRType::NIL;
        }
        return IRType::UNKNOWN;
    }

    static IRType mergeType(IRType x, IRType y) {
        if (x == IRType::FLOAT || y == IRType::FLOAT) return IRType::FLOAT;
        if (x == IRType::INT && y == IRType::INT) return IRType::INT;
        if (x == IRType::STRING || y == IRType::STRING) return IRType::STRING;
        return IRType::UNKNOWN;
    }

    // ---- 表达式 lowering：返回结果寄存器 ----
    int emitExpr(const ast::Expr* n) {
        if (!n) return -1;
        // 借助 toJson 不便区分类型，这里用 dynamic_cast 分派
        if (auto* p = dynamic_cast<const ast::LiteralExpr*>(n)) return emitLiteral(p);
        if (auto* p = dynamic_cast<const ast::VariableExpr*>(n)) return emitVar(p);
        if (auto* p = dynamic_cast<const ast::BinaryExpr*>(n)) return emitBinary(p);
        if (auto* p = dynamic_cast<const ast::UnaryExpr*>(n)) return emitUnary(p);
        if (auto* p = dynamic_cast<const ast::AssignExpr*>(n)) return emitAssign(p);
        if (auto* p = dynamic_cast<const ast::CallExpr*>(n)) return emitCall(p);
        if (auto* p = dynamic_cast<const ast::MemberExpr*>(n)) return emitMember(p);
        if (auto* p = dynamic_cast<const ast::IndexExpr*>(n)) return emitIndex(p);
        if (auto* p = dynamic_cast<const ast::ListExpr*>(n)) return emitList(p);
        if (auto* p = dynamic_cast<const ast::MapExpr*>(n)) return emitMap(p);
        // 未知表达式节点：降级为 -1（校验阶段会报未定义）
        return -1;
    }

    int emitLiteral(const ast::LiteralExpr* n) {
        IRConstant c;
        c.type = litType(n->type);
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::LOAD_CONST, n->line, n->column);
        ins.dest = rd;
        ins.type = c.type;
        switch (n->type) {
            case ast::LiteralExpr::Type::INT:
                c.number = std::stod(n->value); break;
            case ast::LiteralExpr::Type::FLOAT:
                c.number = std::stod(n->value); break;
            case ast::LiteralExpr::Type::STRING:
                c.text = n->value; break;
            case ast::LiteralExpr::Type::BOOL:
                c.boolean = (n->value == "true"); break;
            default: break;
        }
        int ci = addConstant(c);
        ins.aux = ci;
        m.instructions.push_back(ins);
        return rd;
    }

    int emitVar(const ast::VariableExpr* n) {
        int gi = addGlobal(n->name);
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::LOAD_GLOBAL, n->line, n->column);
        ins.dest = rd; ins.aux = gi; ins.name = n->name;
        auto it = globalType.find(n->name);
        if (it != globalType.end()) ins.type = it->second;
        m.instructions.push_back(ins);
        return rd;
    }

    IROpcode binOp(const std::string& op) {
        if (op == "+") return IROpcode::ADD;
        if (op == "-") return IROpcode::SUB;
        if (op == "*") return IROpcode::MUL;
        if (op == "/") return IROpcode::DIV;
        if (op == "%") return IROpcode::MOD;
        if (op == "==") return IROpcode::EQ;
        if (op == "!=") return IROpcode::NE;
        if (op == "<")  return IROpcode::LT;
        if (op == "<=") return IROpcode::LE;
        if (op == ">")  return IROpcode::GT;
        if (op == ">=") return IROpcode::GE;
        if (op == "and" || op == "&&") return IROpcode::AND;
        if (op == "or" || op == "||") return IROpcode::OR;
        if (op == "..") return IROpcode::CONCAT; // 字符串拼接
        return IROpcode::ADD;
    }

    int emitBinary(const ast::BinaryExpr* n) {
        int ra = emitExpr(n->left.get());
        int rb = emitExpr(n->right.get());
        IROpcode op = binOp(n->op);
        int rd = allocReg();
        IRInstruction ins = mk(op, n->line, n->column);
        ins.dest = rd; ins.a = ra; ins.b = rb;
        bool arith = (op == IROpcode::ADD || op == IROpcode::SUB ||
                      op == IROpcode::MUL || op == IROpcode::DIV ||
                      op == IROpcode::MOD || op == IROpcode::CONCAT);
        ins.type = arith ? mergeType(
                constType(ra), constType(rb)) : IRType::BOOL;
        m.instructions.push_back(ins);
        return rd;
    }

    // 依据已有指令推断某寄存器当前类型（用于合并）
    IRType constType(int reg) {
        for (auto it = m.instructions.rbegin(); it != m.instructions.rend(); ++it) {
            if (it->dest == reg) return it->type;
        }
        return IRType::UNKNOWN;
    }

    int emitUnary(const ast::UnaryExpr* n) {
        int ra = emitExpr(n->operand.get());
        IROpcode op = (n->op == "not" || n->op == "!") ? IROpcode::NOT : IROpcode::NEG;
        int rd = allocReg();
        IRInstruction ins = mk(op, n->line, n->column);
        ins.dest = rd; ins.a = ra;
        ins.type = (op == IROpcode::NOT) ? IRType::BOOL : constType(ra);
        m.instructions.push_back(ins);
        return rd;
    }

    int emitAssign(const ast::AssignExpr* n) {
        int rhs = emitExpr(n->value.get());
        const ast::Expr* lhs = n->target.get();
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(lhs)) {
            int gi = addGlobal(v->name);
            IRInstruction ins = mk(IROpcode::STORE_GLOBAL, lhs->line, lhs->column);
            ins.a = rhs; ins.aux = gi; ins.name = v->name;
            globalType[v->name] = constType(rhs);
            m.instructions.push_back(ins);
        } else if (auto* mem = dynamic_cast<const ast::MemberExpr*>(lhs)) {
            int obj = emitExpr(mem->object.get());
            IRInstruction ins = mk(IROpcode::SET_FIELD, lhs->line, lhs->column);
            ins.a = obj; ins.b = rhs; ins.name = mem->member;
            m.instructions.push_back(ins);
        } else if (auto* idx = dynamic_cast<const ast::IndexExpr*>(lhs)) {
            int arr = emitExpr(idx->object.get());
            int i = emitExpr(idx->index.get());
            IRInstruction ins = mk(IROpcode::SET_ELEM, lhs->line, lhs->column);
            ins.a = arr; ins.b = i; ins.c = rhs;
            m.instructions.push_back(ins);
        }
        return rhs;
    }

    int emitCall(const ast::CallExpr* n) {
        int callee = emitExpr(n->callee.get());
        std::vector<int> args;
        for (const auto& a : n->arguments) args.push_back(emitExpr(a.get()));
        int rd = allocReg();
        for (int a : args) {
            IRInstruction p = mk(IROpcode::PUSH, n->callee->line, 0);
            p.a = a;
            m.instructions.push_back(p);
        }
        IRInstruction ins = mk(IROpcode::CALL, n->callee->line, 0);
        ins.dest = rd; ins.a = callee; ins.aux = (int)args.size();
        m.instructions.push_back(ins);
        return rd;
    }

    int emitMember(const ast::MemberExpr* n) {
        int obj = emitExpr(n->object.get());
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::GET_FIELD, n->line, n->column);
        ins.dest = rd; ins.a = obj; ins.name = n->member;
        m.instructions.push_back(ins);
        return rd;
    }

    int emitIndex(const ast::IndexExpr* n) {
        int arr = emitExpr(n->object.get());
        int idx = emitExpr(n->index.get());
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::GET_ELEM, n->line, n->column);
        ins.dest = rd; ins.a = arr; ins.b = idx;
        m.instructions.push_back(ins);
        return rd;
    }

    int emitList(const ast::ListExpr* n) {
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::NEW_ARRAY, n->line, n->column);
        ins.dest = rd; ins.aux = (int)n->elements.size();
        m.instructions.push_back(ins);
        for (size_t i = 0; i < n->elements.size(); i++) {
            int e = emitExpr(n->elements[i].get());
            IRInstruction set = mk(IROpcode::SET_ELEM, n->line, n->column);
            set.a = rd; set.b = allocConstInt((int)i); set.c = e;
            m.instructions.push_back(set);
        }
        return rd;
    }

    int emitMap(const ast::MapExpr* n) {
        // NEW_OBJECT：创建空 map 对象寄存器
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::NEW_OBJECT, n->line, n->column);
        ins.dest = rd;
        m.instructions.push_back(ins);
        // 每个 key:string -> value 对：先 emit value，再 SET_FIELD (rd, val, key)
        for (const auto& kv : n->entries) {
            // 键为字符串字面量（parser 已在 663 行限定键须为字符串）
            const ast::LiteralExpr* keyLit =
                dynamic_cast<const ast::LiteralExpr*>(kv.first.get());
            std::string key = keyLit ? keyLit->value : "";
            int val = emitExpr(kv.second.get());
            IRInstruction set = mk(IROpcode::SET_FIELD, n->line, n->column);
            set.a = rd; set.b = val; set.name = key;
            m.instructions.push_back(set);
        }
        return rd;
    }

    // 数组下标常量（1,2,...）作为 LOAD_CONST 整数
    int allocConstInt(int v) {
        IRConstant c; c.type = IRType::INT; c.number = v;
        int ci = addConstant(c);
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::LOAD_CONST);
        ins.dest = rd; ins.aux = ci; ins.type = IRType::INT;
        m.instructions.push_back(ins);
        return rd;
    }

    // ---- 语句 lowering ----
    void emitStmt(const ast::Stmt* n) {
        if (!n) return;
        if (auto* p = dynamic_cast<const ast::ExprStmt*>(n)) {
            if (p->expression) emitExpr(p->expression.get());
            return;
        }
        if (auto* p = dynamic_cast<const ast::BlockStmt*>(n)) {
            for (const auto& s : p->statements) emitStmt(s.get());
            return;
        }
        if (auto* p = dynamic_cast<const ast::VarStmt*>(n)) {
            if (p->initializer) {
                int rhs = emitExpr(p->initializer.get());
                int gi = addGlobal(p->name);
                IRInstruction ins = mk(IROpcode::STORE_GLOBAL, p->line, p->column);
                ins.a = rhs; ins.aux = gi; ins.name = p->name;
                globalType[p->name] = constType(rhs);
                m.instructions.push_back(ins);
            }
            return;
        }
        if (auto* p = dynamic_cast<const ast::IfStmt*>(n)) return emitIf(p);
        if (auto* p = dynamic_cast<const ast::WhileStmt*>(n)) return emitWhile(p);
        if (auto* p = dynamic_cast<const ast::ForStmt*>(n)) return emitFor(p);
        if (auto* p = dynamic_cast<const ast::ReturnStmt*>(n)) {
            int r = p->value ? emitExpr(p->value.get()) : -1;
            IRInstruction ins = mk(IROpcode::RETURN, p->line, p->column);
            ins.a = r;
            m.instructions.push_back(ins);
            return;
        }
        if (auto* p = dynamic_cast<const ast::ConsoleStmt*>(n)) {
            if (p->command == "print" || p->command == "write" || p->command == "prompt") {
                for (const auto& a : p->arguments) {
                    int r = emitExpr(a.get());
                    IRInstruction ins = mk(IROpcode::PRINT, p->line, p->column);
                    ins.a = r;
                    m.instructions.push_back(ins);
                }
            } else if (p->command == "input" || p->command == "read") {
                int rd = allocReg();
                IRInstruction ins = mk(IROpcode::INPUT, p->line, p->column);
                ins.dest = rd;
                m.instructions.push_back(ins);
            }
            return;
        }
        if (auto* p = dynamic_cast<const ast::FuncStmt*>(n)) {
            // 函数定义：登记全局名 + 直接顺序 emit 函数体（扁平化，无闭包）
            int gi = addGlobal(p->name);
            (void)gi;
            if (p->body) emitStmt(p->body.get());
            return;
        }
        if (auto* p = dynamic_cast<const ast::ClassStmt*>(n)) {
            // 登记类名符号（类名作为全局名，便于后续方法分派 / 调试）
            addGlobal(p->name);
            // 顺序 emit 类内方法函数体（扁平化约定：类方法与全局函数一致，可被调用）
            if (p->body) emitStmt(p->body.get());
            return;
        }
        if (dynamic_cast<const ast::BreakStmt*>(n) ||
            dynamic_cast<const ast::ContinueStmt*>(n)) {
            // 占位：需外层循环标签栈，校验阶段会捕获未解析跳转
            return;
        }
        if (auto* p = dynamic_cast<const ast::TryStmt*>(n)) {
            if (p->tryBlock) emitStmt(p->tryBlock.get());
            if (p->catchBlock) emitStmt(p->catchBlock.get());
            return;
        }
        if (auto* p = dynamic_cast<const ast::SwitchStmt*>(n)) {
            int disc = emitExpr(p->discriminant.get());
            for (const auto& cs : p->cases) {
                if (cs.value) {
                    int v = emitExpr(cs.value.get());
                    int endLabel = newLabel();
                    int rd = allocReg();
                    IRInstruction eq = mk(IROpcode::EQ, p->line, 0);
                    eq.dest = rd; eq.a = disc; eq.b = v; eq.type = IRType::BOOL;
                    m.instructions.push_back(eq);
                    IRInstruction jf = mk(IROpcode::JUMP_IF_FALSE, p->line, 0);
                    jf.a = rd; jf.aux = endLabel;
                    m.instructions.push_back(jf);
                    if (cs.body) emitStmt(cs.body.get());
                    bindLabel(endLabel);
                } else {
                    if (cs.body) emitStmt(cs.body.get()); // default
                }
            }
            return;
        }
        if (auto* p = dynamic_cast<const ast::ImportStmt*>(n)) {
            // 导入：登记模块名常量（实际绑定在语义阶段）
            IRConstant c; c.type = IRType::STRING; c.text = p->module;
            addConstant(c);
            return;
        }
    }

    void emitIf(const ast::IfStmt* n) {
        int cond = emitExpr(n->condition.get());
        int elseLabel = newLabel();
        int endLabel = newLabel();
        IRInstruction jf = mk(IROpcode::JUMP_IF_FALSE, n->condition->line, 0);
        jf.a = cond; jf.aux = elseLabel;
        m.instructions.push_back(jf);
        if (n->thenBranch) emitStmt(n->thenBranch.get());
        IRInstruction j = mk(IROpcode::JUMP);
        j.aux = endLabel;
        m.instructions.push_back(j);
        bindLabel(elseLabel);
        if (n->elseBranch) emitStmt(n->elseBranch.get());
        bindLabel(endLabel);
    }

    void emitWhile(const ast::WhileStmt* n) {
        int headLabel = newLabel();
        int endLabel = newLabel();
        bindLabel(headLabel);
        int cond = emitExpr(n->condition.get());
        IRInstruction jf = mk(IROpcode::JUMP_IF_FALSE, n->condition->line, 0);
        jf.a = cond; jf.aux = endLabel;
        m.instructions.push_back(jf);
        if (n->body) emitStmt(n->body.get());
        IRInstruction back = mk(IROpcode::LOOP);
        back.aux = headLabel;
        m.instructions.push_back(back);
        bindLabel(endLabel);
    }

    void emitFor(const ast::ForStmt* n) {
        if (n->initializer) emitStmt(n->initializer.get());
        int headLabel = newLabel();
        int endLabel = newLabel();
        bindLabel(headLabel);
        if (n->condition) {
            int cond = emitExpr(n->condition.get());
            IRInstruction jf = mk(IROpcode::JUMP_IF_FALSE);
            jf.a = cond; jf.aux = endLabel;
            m.instructions.push_back(jf);
        }
        if (n->body) emitStmt(n->body.get());
        if (n->increment) emitExpr(n->increment.get());
        IRInstruction back = mk(IROpcode::LOOP);
        back.aux = headLabel;
        m.instructions.push_back(back);
        bindLabel(endLabel);
    }

    // 标签落点：插入 NOP 锚点（aux 标记 label 索引），供 resolveLabels 使用
    void bindLabel(int labelIdx) {
        IRInstruction anchor = mk(IROpcode::NOP);
        anchor.aux = labelIdx;
        m.instructions.push_back(anchor);
    }
};

#endif
