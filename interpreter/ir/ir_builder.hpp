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
        curInsns().push_back(mk(IROpcode::HALT));
    }

private:
    IRModule& m;
    int nextReg = 0;
    // T06 寄存器回收：RAII guard 在 emitStmt 边界保存/恢复 nextReg。
    // 每条语句的临时寄存器独立分配、用后即回收，不再全局单调递增。
    struct RegGuard {
        int& nextReg;
        int saved;
        RegGuard(int& r) : nextReg(r), saved(r) {}
        ~RegGuard() { nextReg = saved; }
    };
    std::unordered_map<std::string, IRType> globalType; // 全局名 -> 已知类型（类型传播）
    std::unordered_map<int, IRType> regType; // 寄存器 -> 类型缓存（O(1) 查询）

    // ---- T09：函数上下文（独立指令流 + 局部变量）----
    int currentFuncIdx = -1; // 当前函数在 m.functions 中的下标；-1 = 模块级
    std::unordered_map<std::string, int> localVars; // 局部变量名 -> 槽位
    std::unordered_map<std::string, IRType> localType; // 局部变量名 -> 类型
    int nextLocal = 0; // 下一个局部槽位
    // 进入 / 退出函数时保存 / 恢复模块级状态（支持嵌套函数）
    int savedFuncIdx = 0;
    std::unordered_map<std::string, int> savedLocalVars;
    std::unordered_map<std::string, IRType> savedLocalType;
    int savedNextLocal = 0;

    // 当前指令流：函数内 -> 函数指令流；模块级 -> m.instructions
    std::vector<IRInstruction>& curInsns() {
        return currentFuncIdx >= 0 ? m.functions[currentFuncIdx].instructions : m.instructions;
    }
    std::vector<IRConstant>& curConsts() {
        return currentFuncIdx >= 0 ? m.functions[currentFuncIdx].constants : m.constants;
    }
    std::vector<std::string>& curLabels() {
        return currentFuncIdx >= 0 ? m.functions[currentFuncIdx].labels : m.labels;
    }

    int allocReg() {
        regType[nextReg] = IRType::UNKNOWN;
        return nextReg++;
    }

    IRInstruction mk(IROpcode op, int line = 0, int col = 0) {
        IRInstruction ins;
        ins.op = op;
        ins.line = line;
        ins.column = col;
        return ins;
    }

    int addConstant(const IRConstant& c) {
        curConsts().push_back(c);
        return (int)curConsts().size() - 1;
    }

    int addGlobal(const std::string& name) {
        for (size_t i = 0; i < m.globalNames.size(); i++)
            if (m.globalNames[i] == name) return (int)i;
        m.globalNames.push_back(name);
        return (int)m.globalNames.size() - 1;
    }

    int newLabel() {
        curLabels().push_back("L" + std::to_string(curLabels().size()));
        return (int)curLabels().size() - 1;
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
        regType[rd] = c.type;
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
        curInsns().push_back(ins);
        return rd;
    }

    int emitVar(const ast::VariableExpr* n) {
        // T09：函数内优先查找局部变量 -> LOAD_LOCAL
        if (currentFuncIdx >= 0) {
            auto it = localVars.find(n->name);
            if (it != localVars.end()) {
                int rd = allocReg();
                IRInstruction ins = mk(IROpcode::LOAD_LOCAL, n->line, n->column);
                ins.dest = rd; ins.a = it->second; ins.name = n->name;
                auto tit = localType.find(n->name);
                if (tit != localType.end()) ins.type = tit->second;
                regType[rd] = ins.type;
                curInsns().push_back(ins);
                return rd;
            }
        }
        // 模块级 / 非局部变量 -> LOAD_GLOBAL
        int gi = addGlobal(n->name);
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::LOAD_GLOBAL, n->line, n->column);
        ins.dest = rd; ins.aux = gi; ins.name = n->name;
        auto it = globalType.find(n->name);
        if (it != globalType.end()) ins.type = it->second;
        regType[rd] = ins.type;
        curInsns().push_back(ins);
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
        // ---- 常量折叠：两个操作数都是字面量时，编译期计算 ----
        if (auto* la = dynamic_cast<const ast::LiteralExpr*>(n->left.get())) {
            if (auto* rb = dynamic_cast<const ast::LiteralExpr*>(n->right.get())) {
                if (auto folded = ast::LiteralExpr::fold(*la, n->op, *rb)) {
                    return emitLiteral(folded.get());
                }
            }
        }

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
        regType[rd] = ins.type;
        curInsns().push_back(ins);
        return rd;
    }

    // 依据已有指令推断某寄存器当前类型（用于合并）
    IRType constType(int reg) {
        auto it = regType.find(reg);
        if (it != regType.end()) return it->second;
        return IRType::UNKNOWN;
    }

    int emitUnary(const ast::UnaryExpr* n) {
        int ra = emitExpr(n->operand.get());
        IROpcode op = (n->op == "not" || n->op == "!") ? IROpcode::NOT : IROpcode::NEG;
        int rd = allocReg();
        IRInstruction ins = mk(op, n->line, n->column);
        ins.dest = rd; ins.a = ra;
        ins.type = (op == IROpcode::NOT) ? IRType::BOOL : constType(ra);
        regType[rd] = ins.type;
        curInsns().push_back(ins);
        return rd;
    }

    int emitAssign(const ast::AssignExpr* n) {
        int rhs = emitExpr(n->value.get());
        const ast::Expr* lhs = n->target.get();
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(lhs)) {
            // T09：函数内局部变量 -> STORE_LOCAL
            if (currentFuncIdx >= 0) {
                auto it = localVars.find(v->name);
                if (it != localVars.end()) {
                    IRInstruction ins = mk(IROpcode::STORE_LOCAL, lhs->line, lhs->column);
                    ins.b = rhs; ins.a = it->second; ins.name = v->name;
                    localType[v->name] = constType(rhs);
                    curInsns().push_back(ins);
                    return rhs;
                }
            }
            // 模块级 / 非局部变量 -> STORE_GLOBAL
            int gi = addGlobal(v->name);
            IRInstruction ins = mk(IROpcode::STORE_GLOBAL, lhs->line, lhs->column);
            ins.a = rhs; ins.aux = gi; ins.name = v->name;
            globalType[v->name] = constType(rhs);
            curInsns().push_back(ins);
        } else if (auto* mem = dynamic_cast<const ast::MemberExpr*>(lhs)) {
            int obj = emitExpr(mem->object.get());
            IRInstruction ins = mk(IROpcode::SET_FIELD, lhs->line, lhs->column);
            ins.a = obj; ins.b = rhs; ins.name = mem->member;
            curInsns().push_back(ins);
        } else if (auto* idx = dynamic_cast<const ast::IndexExpr*>(lhs)) {
            int arr = emitExpr(idx->object.get());
            int i = emitExpr(idx->index.get());
            IRInstruction ins = mk(IROpcode::SET_ELEM, lhs->line, lhs->column);
            ins.a = arr; ins.b = i; ins.c = rhs;
            curInsns().push_back(ins);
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
            curInsns().push_back(p);
        }
        IRInstruction ins = mk(IROpcode::CALL, n->callee->line, 0);
        ins.dest = rd; ins.a = callee; ins.aux = (int)args.size();
        curInsns().push_back(ins);
        return rd;
    }

    int emitMember(const ast::MemberExpr* n) {
        int obj = emitExpr(n->object.get());
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::GET_FIELD, n->line, n->column);
        ins.dest = rd; ins.a = obj; ins.name = n->member;
        curInsns().push_back(ins);
        return rd;
    }

    int emitIndex(const ast::IndexExpr* n) {
        int arr = emitExpr(n->object.get());
        int idx = emitExpr(n->index.get());
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::GET_ELEM, n->line, n->column);
        ins.dest = rd; ins.a = arr; ins.b = idx;
        curInsns().push_back(ins);
        return rd;
    }

    int emitList(const ast::ListExpr* n) {
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::NEW_ARRAY, n->line, n->column);
        ins.dest = rd; ins.aux = (int)n->elements.size();
        curInsns().push_back(ins);
        for (size_t i = 0; i < n->elements.size(); i++) {
            int e = emitExpr(n->elements[i].get());
            IRInstruction set = mk(IROpcode::SET_ELEM, n->line, n->column);
            set.a = rd; set.b = allocConstInt((int)i); set.c = e;
            curInsns().push_back(set);
        }
        return rd;
    }

    int emitMap(const ast::MapExpr* n) {
        // NEW_OBJECT：创建空 map 对象寄存器
        int rd = allocReg();
        IRInstruction ins = mk(IROpcode::NEW_OBJECT, n->line, n->column);
        ins.dest = rd;
        curInsns().push_back(ins);
        // 每个 key:string -> value 对：先 emit value，再 SET_FIELD (rd, val, key)
        for (const auto& kv : n->entries) {
            // 键为字符串字面量（parser 已在 663 行限定键须为字符串）
            const ast::LiteralExpr* keyLit =
                dynamic_cast<const ast::LiteralExpr*>(kv.first.get());
            std::string key = keyLit ? keyLit->value : "";
            int val = emitExpr(kv.second.get());
            IRInstruction set = mk(IROpcode::SET_FIELD, n->line, n->column);
            set.a = rd; set.b = val; set.name = key;
            curInsns().push_back(set);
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
        regType[rd] = IRType::INT;
        curInsns().push_back(ins);
        return rd;
    }

    // ---- 语句 lowering ----
    void emitStmt(const ast::Stmt* n) {
        if (!n) return;
        // T06 寄存器回收：RAII guard 在语句边界保存/恢复 nextReg。
        // 每条语句的临时寄存器独立分配、用后即回收，不再全局单调递增。
        // 安全性：emitExpr 返回的寄存器只在当前语句内作为操作数使用，
        // 语句结束后不再被引用；嵌套语句（if/while/for/block）各自有独立
        // 的 emitStmt 层级，guard 逐层恢复互不干扰。
        RegGuard regGuard(nextReg);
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
                // T09：函数内变量声明 -> 分配局部槽位 + STORE_LOCAL
                if (currentFuncIdx >= 0) {
                    int slot = nextLocal++;
                    localVars[p->name] = slot;
                    localType[p->name] = constType(rhs);
                    IRInstruction ins = mk(IROpcode::STORE_LOCAL, p->line, p->column);
                    ins.b = rhs; ins.a = slot; ins.name = p->name;
                    curInsns().push_back(ins);
                } else {
                    // 模块级 -> STORE_GLOBAL
                    int gi = addGlobal(p->name);
                    IRInstruction ins = mk(IROpcode::STORE_GLOBAL, p->line, p->column);
                    ins.a = rhs; ins.aux = gi; ins.name = p->name;
                    globalType[p->name] = constType(rhs);
                    curInsns().push_back(ins);
                }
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
            curInsns().push_back(ins);
            return;
        }
        if (auto* p = dynamic_cast<const ast::ConsoleStmt*>(n)) {
            if (p->command == "print" || p->command == "write" || p->command == "prompt") {
                for (const auto& a : p->arguments) {
                    int r = emitExpr(a.get());
                    IRInstruction ins = mk(IROpcode::PRINT, p->line, p->column);
                    ins.a = r;
                    curInsns().push_back(ins);
                }
            } else if (p->command == "input" || p->command == "read") {
                int rd = allocReg();
                IRInstruction ins = mk(IROpcode::INPUT, p->line, p->column);
                ins.dest = rd;
                curInsns().push_back(ins);
            }
            return;
        }
        if (auto* p = dynamic_cast<const ast::FuncStmt*>(n)) {
            // T09：函数定义 -> 创建 IRFunction，emit 函数体到独立指令流
            // 保存模块级状态（支持嵌套函数）
            savedFuncIdx = currentFuncIdx;
            savedLocalVars = std::move(localVars);
            savedLocalType = std::move(localType);
            savedNextLocal = nextLocal;
            localVars.clear();
            localType.clear();
            nextLocal = 0;

            // 形参注册为局部变量槽位 0..n-1
            for (const auto& param : p->params)
                localVars[param] = nextLocal++;

            // 创建 IRFunction 并切换到函数指令流
            IRFunction func;
            func.name = p->name;
            func.params = p->params;
            m.functions.push_back(std::move(func));
            currentFuncIdx = (int)m.functions.size() - 1;

            // emit 函数体到函数独立指令流
            if (p->body) emitStmt(p->body.get());

            // 恢复模块级状态
            currentFuncIdx = savedFuncIdx;
            localVars = std::move(savedLocalVars);
            localType = std::move(savedLocalType);
            nextLocal = savedNextLocal;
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
            // 异常控制流 lowering：
            //   TRY_BEGIN(catchLabel)  注册异常处理器（aux = catch 入口标签）
            //   <try 块>
            //   TRY_END                注销处理器
            //   JUMP endLabel          正常完成 → 跳过 catch
            //   catchLabel: (NOP)      异常跳转目标（catch 块入口）
            //   <catch 块>
            //   endLabel:   (NOP)
            int catchLabel = newLabel();
            int endLabel = newLabel();
            IRInstruction tb = mk(IROpcode::TRY_BEGIN);
            tb.aux = catchLabel;
            tb.auxKind = IRAuxKind::LABEL_IDX;
            curInsns().push_back(tb);
            if (p->tryBlock) emitStmt(p->tryBlock.get());
            IRInstruction te = mk(IROpcode::TRY_END);
            curInsns().push_back(te);
            IRInstruction j = mk(IROpcode::JUMP);
            j.aux = endLabel;
            curInsns().push_back(j);
            bindLabel(catchLabel);
            if (p->catchBlock) emitStmt(p->catchBlock.get());
            bindLabel(endLabel);
            return;
        }
        if (auto* p = dynamic_cast<const ast::SwitchStmt*>(n)) {
            int disc = emitExpr(p->discriminant.get());
            int endLabel = newLabel();
            int caseCount = (int)p->cases.size();
            std::vector<int> cmpLabels(caseCount, -1);
            std::vector<int> bodyLabels(caseCount, -1);
            for (int i = 0; i < caseCount; i++) {
                if (p->cases[i].value) cmpLabels[i] = newLabel();
                bodyLabels[i] = newLabel();
            }
            for (int i = 0; i < caseCount; i++) {
                if (p->cases[i].value) {
                    bindLabel(cmpLabels[i]);
                    int v = emitExpr(p->cases[i].value.get());
                    int rd = allocReg();
                    IRInstruction eq = mk(IROpcode::EQ, p->line, 0);
                    eq.dest = rd; eq.a = disc; eq.b = v; eq.type = IRType::BOOL;
                    regType[rd] = IRType::BOOL;
                    curInsns().push_back(eq);
                    int nextLabel = endLabel;
                    for (int j = i + 1; j < caseCount; j++) {
                        if (p->cases[j].value) { nextLabel = cmpLabels[j]; break; }
                        else { nextLabel = bodyLabels[j]; break; }
                    }
                    IRInstruction jf = mk(IROpcode::JUMP_IF_FALSE, p->line, 0);
                    jf.a = rd; jf.aux = nextLabel;
                    curInsns().push_back(jf);
                }
            }
            for (int i = 0; i < caseCount; i++) {
                bindLabel(bodyLabels[i]);
                if (p->cases[i].body) emitStmt(p->cases[i].body.get());
                IRInstruction jmp = mk(IROpcode::JUMP, p->line, 0);
                jmp.aux = endLabel;
                curInsns().push_back(jmp);
            }
            bindLabel(endLabel);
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
        curInsns().push_back(jf);
        if (n->thenBranch) emitStmt(n->thenBranch.get());
        IRInstruction j = mk(IROpcode::JUMP);
        j.aux = endLabel;
        curInsns().push_back(j);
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
        curInsns().push_back(jf);
        if (n->body) emitStmt(n->body.get());
        IRInstruction back = mk(IROpcode::LOOP);
        back.aux = headLabel;
        curInsns().push_back(back);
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
            curInsns().push_back(jf);
        }
        if (n->body) emitStmt(n->body.get());
        if (n->increment) emitExpr(n->increment.get());
        IRInstruction back = mk(IROpcode::LOOP);
        back.aux = headLabel;
        curInsns().push_back(back);
        bindLabel(endLabel);
    }

    // 标签落点：插入 NOP 锚点（aux 标记 label 索引），供 resolveLabels 使用
    void bindLabel(int labelIdx) {
        IRInstruction anchor = mk(IROpcode::NOP);
        anchor.aux = labelIdx;
        curInsns().push_back(anchor);
    }
};

#endif
