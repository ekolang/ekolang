#pragma once
// NativeBackend：把 eko AST 转译为 C++ 源码（原生后端，与 VM 后端并级）。
// 关键优化：局部数值类型推断（inferNumVars）+ 数值特化——
//   被推断为“永远是数值”的局部变量提升为原生 double，算术/比较直接生成机器指令，
//   绕开 EkoValue 装箱与 eko_add/eko_lt 等运行时动态分发，从而逼近手写 C++ 速度。
#include <string>
#include <vector>
#include <set>
#include <map>
#include <sstream>
#include <fstream>
#include <iostream>
#include <cmath>
#include <memory>
#include "compiler/Lexer.hpp"
#include "parser/parser.hpp"
#include "ast/ast.hpp"
#include "backends/eko_runtime.h"

namespace backends {

class NativeBackend {
public:
    // 表达式生成的带类型标记结果：用于决定能否走数值特化路径
    struct EmitRes {
        std::string code;
        enum Kind { VALUE, NUM, BOOL } kind;
    };

    // 入口：把 eko 源码转成 C++ 文件。成功返回 true，失败信息写入 err。
    static bool generate(const std::string& src, const std::string& cppPath, std::string& err) {
        try {
            Lexer lex;
            auto toks = lex.tokenize(src);
            bool hasErr = false;
            auto prog = parser::Parser::parse(toks, hasErr);
            if (hasErr) { err = "语法错误（parser 报 hadError）"; return false; }

            NativeBackend nb;
            std::vector<ast::FuncStmt*> funcs;
            std::vector<ast::Stmt*>     topStmts;
            for (auto& s : prog->statements) {
                if (auto* f = dynamic_cast<ast::FuncStmt*>(s.get())) funcs.push_back(f);
                else topStmts.push_back(s.get());
            }
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    nb.classNames.insert(c->name);
                    nb.classBases[c->name] = c->superclass;
                    nb.classMethods[c->name];
                    for (auto& st : c->body->statements) {
                        if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                            nb.classMethods[c->name].insert(m->name);
                            bool explicitSelf = !m->params.empty() && m->params[0] == "self";
                            nb.classMethodArity[c->name][m->name] =
                                m->params.size() - (explicitSelf ? 1 : 0);
                            if (m->isOverride) nb.classOverrides[c->name].insert(m->name);
                        } else if (auto* v = dynamic_cast<ast::VarStmt*>(st.get())) {
                            nb.classFieldInits[c->name].push_back({v->name, v->initializer.get()});
                        }
                    }
                }
            }
            std::string classErr = nb.validateClasses();
            if (!classErr.empty()) { err = classErr; return false; }

            std::ostringstream o;
            o << "#include <iostream>\n#include <string>\n#include <vector>\n"
                 "#include <map>\n#include <memory>\n#include <cmath>\n#include <sstream>\n";
            o << "#include \"eko_runtime.h\"\n\n";

            // 前向声明，支持函数互相递归调用
            for (auto* f : funcs) {
                o << "EkoValue " << f->name << "(";
                for (size_t i = 0; i < f->params.size(); ++i) { if (i) o << ", "; o << "EkoValue " << f->params[i]; }
                o << ");\n";
            }
            // 类方法前向声明（与 VM 对齐：方法以 ClassName_method 注册为全局函数）
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    for (auto& st : c->body->statements) {
                        if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                            o << "EkoValue " << (c->name + "_" + m->name) << "(" << nb.paramsCpp(*m, true) << ");\n";
                        }
                    }
                }
            }
            // 类字段初始化函数前向声明
            for (auto* s : topStmts)
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s))
                    o << "EkoValue eko_init_" << c->name << "(EkoValue self);\n";
            o << "\n";

            for (auto* f : funcs) {
                nb.applyVarTypes(nb.inferVarTypes(f->body->statements));
                o << nb.emitFuncDef(*f);
            }
            // 类方法定义（提到 main 之外，避免 C++ 不允许在函数内定义函数）
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    for (auto& st : c->body->statements) {
                        if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                            std::string fullName = c->name + "_" + m->name;
                            nb.applyVarTypes(nb.inferVarTypes(m->body->statements));
                            std::string savedSelf = nb.varClass["self"];
                            nb.varClass["self"] = c->name;
                            o << nb.emitFuncDef(*m, &fullName, true);
                            if (savedSelf.empty()) nb.varClass.erase("self");
                            else nb.varClass["self"] = savedSelf;
                        }
                    }
                }
            }

            // 类字段默认值初始化（按继承链 基类 -> 子类 依次写入实例）
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    nb.numVars.clear(); nb.arrVars.clear(); nb.mapVars.clear(); nb.varTypes.clear();
                    nb.varClass.clear();
                    o << "EkoValue eko_init_" << c->name << "(EkoValue self) {\n";
                    std::string base = nb.classBases.count(c->name) ? nb.classBases[c->name] : "";
                    if (!base.empty()) o << "    eko_init_" << base << "(self);\n";
                    for (const auto& fi : nb.classFieldInits[c->name]) {
                        std::string val = fi.second ? nb.emitExprVal(*fi.second) : "EkoValue::nil_()";
                        o << "    eko_set(self, EkoValue::string_(\""
                          << NativeBackend::escape(fi.first) << "\"), " << val << ");\n";
                    }
                    o << "    return self;\n}\n\n";
                }
            }

            // 每个类生成一份虚表分发函数（继承父类槽位，子类覆写同名槽位）
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    o << "EkoValue eko_dispatch_" << c->name
                      << "(const std::string& method, EkoValue self, const std::vector<EkoValue>& args) {\n";
                    for (const auto& kv : nb.classVTables[c->name]) {
                        std::string fn = kv.second + "_" + kv.first;
                        size_t arity = nb.classMethodArity[kv.second][kv.first];
                        o << "    if (method == \"" << NativeBackend::escape(kv.first) << "\") return "
                          << fn << "(self";
                        for (size_t i = 0; i < arity; ++i)
                            o << ", args.at(" << i << ")";
                        o << ");\n";
                    }
                    o << "    return EkoValue::nil_();\n}\n\n";
                }
            }

            nb.applyVarTypes(nb.inferVarTypes(topStmts));
            o << "int main() {\n";
            for (auto* s : topStmts)
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    o << "    eko_vtable_registry()[\"" << NativeBackend::escape(c->name)
                      << "\"] = &eko_dispatch_" << c->name << ";\n";
                    o << "    eko_init_registry()[\"" << NativeBackend::escape(c->name)
                      << "\"] = &eko_init_" << c->name << ";\n";
                }
            for (auto* s : topStmts) o << nb.emitStmt(*s, 1);
            o << "    return 0;\n}\n";

            std::ofstream out(cppPath);
            if (!out) { err = "无法写入 " + cppPath; return false; }
            out << o.str();
            return true;
        } catch (const std::exception& ex) {
            err = std::string("native backend 生成异常: ") + ex.what();
            return false;
        }
    }

private:
    std::set<std::string> numVars; // 当前函数/作用域内“永远是数值”的变量名
    std::set<std::string> classNames;
    std::map<std::string, std::set<std::string>> classMethods;
    std::map<std::string, std::string> classBases; // 类名 -> 单继承基类
    std::map<std::string, std::string> varClass; // 变量名 -> 实例类名
    std::map<std::string, std::map<std::string, std::string>> classVTables; // 类名 -> 虚表（方法名 -> 定义该方法的类）
    std::map<std::string, std::map<std::string, size_t>> classMethodArity; // 类名 -> 方法名 -> 形参数
    std::map<std::string, std::set<std::string>> classOverrides; // 类名 -> 显式 override 方法
    std::map<std::string, std::vector<std::pair<std::string, const ast::Expr*>>> classFieldInits; // 类名 -> 字段默认值

    std::string validateClasses() {
        for (const auto& kv : classBases) {
            const std::string& cls = kv.first;
            const std::string& base = kv.second;
            if (base.empty()) continue;
            if (!classNames.count(base))
                return "Undefined base class '" + base + "' for class '" + cls + "'";
            std::set<std::string> seen;
            std::string cur = cls;
            while (!cur.empty()) {
                if (!seen.insert(cur).second)
                    return "Cyclic inheritance detected involving class '" + cls + "'";
                auto it = classBases.find(cur);
                cur = (it == classBases.end()) ? "" : it->second;
            }
        }
        for (const auto& kv : classNames) {
            const std::string& cls = kv;
            auto ovIt = classOverrides.find(cls);
            if (ovIt != classOverrides.end()) {
                for (const auto& method : ovIt->second) {
                    std::string owner;
                    std::string base = classBases.count(cls) ? classBases[cls] : "";
                    while (!base.empty()) {
                        if (classMethods[base].count(method)) { owner = base; break; }
                        auto bit = classBases.find(base);
                        base = (bit == classBases.end()) ? "" : bit->second;
                    }
                    if (owner.empty())
                        return "override method '" + method + "' not found in base classes of '" + cls + "'";
                    size_t derivedArity = classMethodArity[cls][method];
                    size_t baseArity = classMethodArity[owner][method];
                    if (derivedArity != baseArity)
                        return "override method '" + cls + "." + method + "' signature mismatch: expected "
                               + std::to_string(baseArity) + " args, got " + std::to_string(derivedArity);
                }
            }
            std::vector<std::string> chain;
            std::set<std::string> seen;
            std::string cur = cls;
            while (!cur.empty() && seen.insert(cur).second) {
                chain.push_back(cur);
                auto bit = classBases.find(cur);
                cur = (bit == classBases.end()) ? "" : bit->second;
            }
            std::map<std::string, std::string> vtable;
            for (auto it = chain.rbegin(); it != chain.rend(); ++it)
                for (const auto& m : classMethods[*it]) vtable[m] = *it;
            classVTables[cls] = vtable;
        }
        return "";
    }

    // 沿单继承链查找方法定义所属的类
    std::string resolveMethod(const std::string& cls, const std::string& method) const {
        std::set<std::string> seen;
        std::string cur = cls;
        while (!cur.empty() && seen.insert(cur).second) {
            auto it = classMethods.find(cur);
            if (it != classMethods.end() && it->second.count(method)) return cur;
            auto bit = classBases.find(cur);
            cur = (bit == classBases.end()) ? "" : bit->second;
        }
        return "";
    }

    static std::string I(int n) { return std::string((size_t)n * 4, ' '); }

    static std::string paramsCpp(const ast::FuncStmt& f, bool withSelf) {
        bool explicitSelf = !f.params.empty() && f.params[0] == "self";
        std::string ps = (withSelf && !explicitSelf) ? "EkoValue self" : "";
        for (size_t i = 0; i < f.params.size(); ++i) {
            if (i || !ps.empty()) ps += ", ";
            ps += "EkoValue " + f.params[i];
        }
        return ps;
    }

    static std::string escape(const std::string& s) {
        std::string o; o.reserve(s.size());
        for (char c : s) {
            switch (c) {
                case '\n': o += "\\n"; break;
                case '\r': o += "\\r"; break;
                case '\t': o += "\\t"; break;
                case '\\': o += "\\\\"; break;
                case '"':  o += "\\\""; break;
                case '\'': o += "\\'"; break;
                default:   o += c;
            }
        }
        return o;
    }

    // 把任意 EmitRes 包成“EkoValue 上下文可用”的表达式
    static std::string wrapVal(const EmitRes& r) {
        if (r.kind == EmitRes::NUM)  return "EkoValue::number(" + r.code + ")";
        if (r.kind == EmitRes::BOOL) return "EkoValue::boolean_(" + r.code + ")";
        return r.code;
    }
    std::string emitExprVal(const ast::Expr& e) { return wrapVal(emitExprRaw(e)); }

    // 条件上下文：返回可直接用于 if/while 的 C++ 布尔表达式
    std::string emitCond(const ast::Expr& e) {
        EmitRes r = emitExprRaw(e);
        if (r.kind == EmitRes::BOOL) return r.code;
        return "eko_truthy(" + wrapVal(r) + ")";
    }

    // ─────────────────── 局部数值类型推断 ───────────────────
    // 一个表达式在给定 num 集合下是否一定是“数值类型”
    static bool isNumExpr(const ast::Expr* e, const std::set<std::string>& num) {
        if (!e) return false;
        if (auto* l = dynamic_cast<const ast::LiteralExpr*>(e))
            return l->type == ast::LiteralExpr::Type::INT || l->type == ast::LiteralExpr::Type::FLOAT;
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return u->op == "-" && isNumExpr(u->operand.get(), num);
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e)) {
            static const std::set<std::string> arith = {"+","-","*","/","%"};
            if (arith.count(b->op))
                return isNumExpr(b->left.get(), num) && isNumExpr(b->right.get(), num);
            return false; // 比较/逻辑运算结果非数值
        }
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e))
            return num.count(v->name) > 0;
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e))
            if (auto* callee = dynamic_cast<const ast::VariableExpr*>(c->callee.get()))
                return c->arguments.size() == 1 &&
                       (callee->name == "len" || callee->name == "int" || callee->name == "float64");
        return false;
    }

    // 收集函数体内所有“简单变量的赋值定义”，并登记候选变量名
    static void collectDefs(const ast::Stmt* s,
                            std::vector<std::pair<std::string, const ast::Expr*>>& defs,
                            std::set<std::string>& candidates) {
        if (!s) return;
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s)) {
            candidates.insert(v->name);
            if (v->initializer) defs.push_back({v->name, v->initializer.get()});
        } else if (auto* a = dynamic_cast<const ast::AssignExpr*>(s)) {
            if (auto* tgt = dynamic_cast<const ast::VariableExpr*>(a->target.get())) {
                candidates.insert(tgt->name);
                defs.push_back({tgt->name, a->value.get()});
            }
        } else if (auto* es = dynamic_cast<const ast::ExprStmt*>(s)) {
            collectDefs(es->expression.get(), defs, candidates);
        } else if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
            for (auto& st : b->statements) collectDefs(st.get(), defs, candidates);
        } else if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            collectDefs(i->thenBranch.get(), defs, candidates);
            collectDefs(i->elseBranch.get(), defs, candidates);
        } else if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) {
            collectDefs(w->body.get(), defs, candidates);
        } else if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
            collectDefs(f->initializer.get(), defs, candidates);
            if (f->increment) collectDefs((const ast::Expr*)f->increment.get(), defs, candidates);
            collectDefs(f->body.get(), defs, candidates);
        } else if (auto* c = dynamic_cast<const ast::ConsoleStmt*>(s)) {
            // input x; → x 被赋值为字符串，永远不是数值
            if (c->command == "input" && !c->arguments.empty())
                if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->arguments[0].get())) {
                    candidates.insert(ve->name);
                    defs.push_back({ve->name, nullptr});
                }
        }
        // FuncStmt/ClassStmt/SwitchStmt/TryStmt/ReturnStmt/Break/Continue：不产生简单变量定义
    }

    // 表达式版收集（处理 for 的 increment 等裸表达式赋值）
    static void collectDefs(const ast::Expr* e,
                            std::vector<std::pair<std::string, const ast::Expr*>>& defs,
                            std::set<std::string>& candidates) {
        if (!e) return;
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e)) {
            if (auto* tgt = dynamic_cast<const ast::VariableExpr*>(a->target.get())) {
                candidates.insert(tgt->name);
                defs.push_back({tgt->name, a->value.get()});
            }
        }
    }

    // 定点求“永远是数值”的变量集合：只要某变量存在一处非数值赋值，即剔除
    static std::set<std::string> solveNum(
            const std::vector<std::pair<std::string, const ast::Expr*>>& defs,
            std::set<std::string> num) {
        bool changed = true;
        while (changed) {
            changed = false;
            for (auto& d : defs) {
                if (num.count(d.first) && !isNumExpr(d.second, num)) {
                    num.erase(d.first);
                    changed = true;
                }
            }
        }
        return num;
    }
    static std::set<std::string> inferNumVars(const std::vector<std::unique_ptr<ast::Stmt>>& stmts) {
        std::vector<std::pair<std::string, const ast::Expr*>> defs;
        std::set<std::string> candidates;
        for (const auto& s : stmts) collectDefs(s.get(), defs, candidates);
        return solveNum(defs, candidates);
    }
    static std::set<std::string> inferNumVars(const std::vector<ast::Stmt*>& stmts) {
        std::vector<std::pair<std::string, const ast::Expr*>> defs;
        std::set<std::string> candidates;
        for (auto* s : stmts) collectDefs(s, defs, candidates);
        return solveNum(defs, candidates);
    }

    // ─────────────────── P0 编译期类型推导（只服务代码生成，运行时擦除）───────────────────
    struct VarType {
        enum K { NUM, ARR, MAP, CLASS, UNKNOWN } k = UNKNOWN;
        std::string cls; // k == CLASS 时的类名
    };
    std::map<std::string, VarType> varTypes;
    std::set<std::string> arrVars;
    std::set<std::string> mapVars;

    static VarType mergeType(const VarType& a, const VarType& b) {
        if (a.k == VarType::UNKNOWN || b.k == VarType::UNKNOWN || a.k != b.k) return {};
        if (a.k == VarType::CLASS && a.cls != b.cls) return {};
        return a;
    }

    VarType inferExprType(const ast::Expr* e, const std::map<std::string, VarType>& vt) const {
        if (!e) return {};
        if (auto* l = dynamic_cast<const ast::LiteralExpr*>(e)) {
            return (l->type == ast::LiteralExpr::Type::INT || l->type == ast::LiteralExpr::Type::FLOAT)
                   ? VarType{VarType::NUM, ""} : VarType{};
        }
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return u->op == "-" ? inferExprType(u->operand.get(), vt) : VarType{};
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e)) {
            static const std::set<std::string> arith = {"+","-","*","/","%"};
            if (arith.count(b->op)) {
                VarType L = inferExprType(b->left.get(), vt);
                VarType R = inferExprType(b->right.get(), vt);
                return mergeType(L, R).k == VarType::NUM ? VarType{VarType::NUM, ""} : VarType{};
            }
            return {};
        }
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e)) {
            auto it = vt.find(v->name);
            return it == vt.end() ? VarType{} : it->second;
        }
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                if (classNames.count(ve->name)) return VarType{VarType::CLASS, ve->name};
                if (c->arguments.size() == 1 &&
                    (ve->name == "len" || ve->name == "int" || ve->name == "float64"))
                    return VarType{VarType::NUM, ""};
            }
            return {};
        }
        if (dynamic_cast<const ast::ListExpr*>(e)) return VarType{VarType::ARR, ""};
        if (dynamic_cast<const ast::MapExpr*>(e)) return VarType{VarType::MAP, ""};
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e))
            return mergeType(inferExprType(t->thenE.get(), vt), inferExprType(t->elseE.get(), vt));
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e))
            return inferExprType(a->value.get(), vt);
        return {};
    }

    std::map<std::string, VarType> inferVarTypes(
            const std::vector<std::pair<std::string, const ast::Expr*>>& defs,
            const std::set<std::string>& candidates) const {
        std::map<std::string, VarType> vt;
        std::map<std::string, std::vector<const ast::Expr*>> byName;
        for (const auto& d : defs) {
            if (candidates.count(d.first)) byName[d.first].push_back(d.second);
        }
        for (const auto& kv : byName)
            vt[kv.first] = inferExprType(kv.second[0], {});
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& kv : byName) {
                VarType merged = inferExprType(kv.second[0], vt);
                for (size_t i = 1; i < kv.second.size(); ++i)
                    merged = mergeType(merged, inferExprType(kv.second[i], vt));
                if (!(merged.k == vt[kv.first].k && merged.cls == vt[kv.first].cls)) {
                    vt[kv.first] = merged;
                    changed = true;
                }
            }
        }
        return vt;
    }

    void applyVarTypes(const std::map<std::string, VarType>& vt) {
        varTypes = vt;
        numVars.clear(); arrVars.clear(); mapVars.clear();
        for (const auto& kv : vt) {
            if (kv.second.k == VarType::NUM)       numVars.insert(kv.first);
            else if (kv.second.k == VarType::ARR)  arrVars.insert(kv.first);
            else if (kv.second.k == VarType::MAP)  mapVars.insert(kv.first);
            else if (kv.second.k == VarType::CLASS) varClass[kv.first] = kv.second.cls;
        }
    }

    static std::string mapFindExpr(const std::string& obj, const std::string& key) {
        return "((" + obj + ".mapPtr->items.find(" + key + ") != " + obj
               + ".mapPtr->items.end()) ? " + obj + ".mapPtr->items.at(" + key + ") : EkoValue::nil_())";
    }

    std::string mapKeyExpr(const ast::Expr* key) {
        if (auto* l = dynamic_cast<const ast::LiteralExpr*>(key))
            if (l->type == ast::LiteralExpr::Type::STRING)
                return "\"" + escape(l->value) + "\"";
        return "eko_to_string(" + emitExprVal(*key) + ")";
    }

    std::string vecIdxExpr(const ast::Expr* idx) {
        EmitRes r = emitExprRaw(*idx);
        return r.kind == EmitRes::NUM ? "(" + r.code + ")"
                                      : "((" + wrapVal(r) + ").num)";
    }

    std::map<std::string, VarType> inferVarTypes(const std::vector<ast::Stmt*>& stmts) const {
        std::vector<std::pair<std::string, const ast::Expr*>> defs;
        std::set<std::string> candidates;
        for (auto* s : stmts) collectDefs(s, defs, candidates);
        return inferVarTypes(defs, candidates);
    }
    std::map<std::string, VarType> inferVarTypes(const std::vector<std::unique_ptr<ast::Stmt>>& stmts) const {
        std::vector<std::pair<std::string, const ast::Expr*>> defs;
        std::set<std::string> candidates;
        for (const auto& s : stmts) collectDefs(s.get(), defs, candidates);
        return inferVarTypes(defs, candidates);
    }

    // ─────────────────── 表达式生成（带类型标记）───────────────────
    EmitRes emitExprRaw(const ast::Expr& e) {
        if (auto* l = dynamic_cast<const ast::LiteralExpr*>(&e)) {
            if (l->type == ast::LiteralExpr::Type::INT)
                return { l->value + ".0", EmitRes::NUM }; // 以 double 字面量输出，避免整型溢出
            if (l->type == ast::LiteralExpr::Type::FLOAT)
                return { l->value, EmitRes::NUM };
            if (l->type == ast::LiteralExpr::Type::BOOL)
                return { std::string("EkoValue::boolean_(") + (l->value == "true" ? "true" : "false") + ")", EmitRes::VALUE };
            if (l->type == ast::LiteralExpr::Type::STRING)
                return { "EkoValue::string_(\"" + escape(l->value) + "\")", EmitRes::VALUE };
            return { "EkoValue::nil_()", EmitRes::VALUE }; // NONE
        }
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(&e)) {
            std::string name = (v->name == "this") ? "self" : v->name;
            if (numVars.count(name)) return { name, EmitRes::NUM };
            return { name, EmitRes::VALUE };
        }
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(&e)) {
            EmitRes op = emitExprRaw(*u->operand);
            if (u->op == "-") {
                if (op.kind == EmitRes::NUM) return { "(-" + op.code + ")", EmitRes::NUM };
                return { "eko_neg(" + wrapVal(op) + ")", EmitRes::VALUE };
            }
            return { "eko_not(" + wrapVal(op) + ")", EmitRes::VALUE };
        }
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(&e)) {
            EmitRes L = emitExprRaw(*b->left);
            EmitRes R = emitExprRaw(*b->right);
            static const std::set<std::string> arith = {"+","-","*","/","%"};
            if (arith.count(b->op)) {
                // 两端都是数值 → 直接原生 double 运算（绕开 eko_add 与装箱）
                if (L.kind == EmitRes::NUM && R.kind == EmitRes::NUM)
                    return { "(" + L.code + ") " + b->op + " (" + R.code + ")", EmitRes::NUM };
                static const std::map<std::string,std::string> fn = {
                    {"+","eko_add"},{"-","eko_sub"},{"*","eko_mul"},{"/","eko_div"},{"%","eko_mod"}};
                return { fn.at(b->op) + "(" + wrapVal(L) + ", " + wrapVal(R) + ")", EmitRes::VALUE };
            }
            static const std::set<std::string> cmp = {"==","!=","<","<=",">",">="};
            if (cmp.count(b->op)) {
                // 两端都是数值 → 直接原生比较，结果是 C++ bool（可在 if/while 中原生使用）
                if (L.kind == EmitRes::NUM && R.kind == EmitRes::NUM)
                    return { "(" + L.code + ") " + b->op + " (" + R.code + ")", EmitRes::BOOL };
                static const std::map<std::string,std::string> fn = {
                    {"==","eko_eq"},{"!=","eko_ne"},{"<","eko_lt"},{"<=","eko_le"},{">","eko_gt"},{">=","eko_ge"}};
                return { fn.at(b->op) + "(" + wrapVal(L) + ", " + wrapVal(R) + ")", EmitRes::VALUE };
            }
            // 逻辑 and/or：非短路（与既有行为一致）
            if (b->op == "and" || b->op == "&&")
                return { "(eko_truthy(" + wrapVal(L) + ") ? (" + wrapVal(R) + ") : (" + wrapVal(L) + "))", EmitRes::VALUE };
            if (b->op == "or" || b->op == "||")
                return { "(eko_truthy(" + wrapVal(L) + ") ? (" + wrapVal(L) + ") : (" + wrapVal(R) + "))", EmitRes::VALUE };
            throw std::runtime_error("native backend: 未知二元运算符 " + b->op);
        }
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(&e)) {
            return { emitAssign(*a), EmitRes::VALUE };
        }
        if (auto* c = dynamic_cast<const ast::CallExpr*>(&e)) {
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                if (classNames.count(ve->name))
                    return { "eko_new_instance(\"" + escape(ve->name) + "\")", EmitRes::VALUE };
            } else if (auto* me = dynamic_cast<const ast::MemberExpr*>(c->callee.get())) {
                std::string args;
                for (size_t i = 0; i < c->arguments.size(); ++i) {
                    if (i) args += ", ";
                    args += emitExprVal(*c->arguments[i]);
                }
                // 编译期已知具体类且非 self（避免破坏多态）→ 静态绑定，跳过 __vptr dispatch
                if (auto* ov = dynamic_cast<const ast::VariableExpr*>(me->object.get())) {
                    std::string objName = (ov->name == "this") ? "self" : ov->name;
                    auto vit = varTypes.find(objName);
                    if (objName != "self" && vit != varTypes.end() && vit->second.k == VarType::CLASS) {
                        std::string owner = resolveMethod(vit->second.cls, me->member);
                        if (!owner.empty())
                            return { owner + "_" + me->member + "(" + objName
                                     + (args.empty() ? "" : ", " + args) + ")", EmitRes::VALUE };
                    }
                }
                std::string vec = args.empty() ? "{}" : "{" + args + "}";
                return { "eko_invoke_virtual(" + emitExprVal(*me->object) + ", \""
                         + escape(me->member) + "\", " + vec + ")", EmitRes::VALUE };
            }
            std::string callee;
            EmitRes::Kind resKind = EmitRes::VALUE;
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                std::string name = ve->name;
                if (name == "print")      callee = "eko_println";
                else if (name == "input") callee = "eko_input";
                else if (name == "len")   { callee = "eko_len"; resKind = EmitRes::NUM; }
                else if (name == "split") callee = "eko_split";
                else if (name == "has")   callee = "eko_has";
                else if (name == "string") callee = "eko_to_string_val";
                else if (name == "bool")  callee = "eko_to_bool";
                else if (name == "int")   { callee = "eko_to_num_int"; resKind = EmitRes::NUM; }
                else if (name == "float64") { callee = "eko_to_num_float"; resKind = EmitRes::NUM; }
                else                      callee = name; // 用户函数
            } else {
                callee = emitExprVal(*c->callee);
            }
            std::string args;
            for (size_t i = 0; i < c->arguments.size(); ++i) {
                if (i) args += ", ";
                args += emitExprVal(*c->arguments[i]);
            }
            if (c->arguments.empty() && (callee == "eko_to_num_int" || callee == "eko_to_num_float"))
                args = "EkoValue::nil_()";
            std::string code = callee + "(" + args + ")";
            if (resKind == EmitRes::NUM && callee == "eko_len") code += ".num";
            return { code, resKind };
        }
        if (auto* idx = dynamic_cast<const ast::IndexExpr*>(&e)) {
            if (auto* ov = dynamic_cast<const ast::VariableExpr*>(idx->object.get())) {
                std::string obj = (ov->name == "this") ? "self" : ov->name;
                auto vit = varTypes.find(obj);
                if (vit != varTypes.end() && vit->second.k == VarType::ARR) {
                    std::string i = vecIdxExpr(idx->index.get());
                    return { "((long long)" + i + " >= 0 && (long long)" + i + " < (long long)"
                             + obj + ".vecPtr->items.size() ? " + obj + ".vecPtr->items[(size_t)" + i
                             + "] : EkoValue::nil_())", EmitRes::VALUE };
                }
                if (vit != varTypes.end() &&
                    (vit->second.k == VarType::MAP || vit->second.k == VarType::CLASS))
                    return { mapFindExpr(obj, mapKeyExpr(idx->index.get())), EmitRes::VALUE };
            }
            return { "eko_index(" + emitExprVal(*idx->object) + ", " + emitExprVal(*idx->index) + ")", EmitRes::VALUE };
        }
        if (auto* mem = dynamic_cast<const ast::MemberExpr*>(&e)) {
            if (auto* ov = dynamic_cast<const ast::VariableExpr*>(mem->object.get())) {
                std::string obj = (ov->name == "this") ? "self" : ov->name;
                auto vit = varTypes.find(obj);
                if (vit != varTypes.end() &&
                    (vit->second.k == VarType::MAP || vit->second.k == VarType::CLASS))
                    return { mapFindExpr(obj, "\"" + escape(mem->member) + "\""), EmitRes::VALUE };
            }
            return { "eko_get(" + emitExprVal(*mem->object) + ", \"" + escape(mem->member) + "\")", EmitRes::VALUE };
        }
        if (auto* li = dynamic_cast<const ast::ListExpr*>(&e)) {
            std::ostringstream o;
            o << "([&]() -> EkoValue { EkoVec* __v = new EkoVec(); ";
            for (auto& el : li->elements) o << "__v->items.push_back(" << emitExprVal(*el) << "); ";
            o << "return EkoValue::vec(__v); })()";
            return { o.str(), EmitRes::VALUE };
        }
        if (auto* mp = dynamic_cast<const ast::MapExpr*>(&e)) {
            std::ostringstream o;
            o << "([&]() -> EkoValue { EkoMap* __m = new EkoMap(); ";
            for (auto& kv : mp->entries)
                o << "__m->items[eko_to_string(" << emitExprVal(*kv.first) << ")] = " << emitExprVal(*kv.second) << "; ";
            o << "return EkoValue::map(__m); })()";
            return { o.str(), EmitRes::VALUE };
        }
        if (auto* te = dynamic_cast<const ast::TernaryExpr*>(&e)) {
            return { "(eko_truthy(" + emitExprVal(*te->cond) + ") ? (" + emitExprVal(*te->thenE)
                     + ") : (" + emitExprVal(*te->elseE) + "))", EmitRes::VALUE };
        }
        throw std::runtime_error("native backend: 不支持的表达式类型");
    }

    // 赋值表达式（返回赋值表达式字符串，调用方负责结尾 ';'）
    std::string emitAssign(const ast::AssignExpr& a) {
        EmitRes rhs = emitExprRaw(*a.value);
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(a.target.get())) {
            if (numVars.count(v->name)) {
                if (rhs.kind == EmitRes::NUM) return v->name + " = " + rhs.code;
                return v->name + " = " + wrapVal(rhs); // 极少数推断与实情不符 → 回退装箱
            }
            return v->name + " = " + wrapVal(rhs);
        }
        if (auto* idx = dynamic_cast<const ast::IndexExpr*>(a.target.get())) {
            if (auto* ov = dynamic_cast<const ast::VariableExpr*>(idx->object.get())) {
                std::string obj = (ov->name == "this") ? "self" : ov->name;
                auto vit = varTypes.find(obj);
                if (vit != varTypes.end() &&
                    (vit->second.k == VarType::MAP || vit->second.k == VarType::CLASS))
                    return obj + ".mapPtr->items[" + mapKeyExpr(idx->index.get()) + "] = " + wrapVal(rhs);
            }
            return "eko_set(" + emitExprVal(*idx->object) + ", " + emitExprVal(*idx->index) + ", " + wrapVal(rhs) + ")";
        }
        if (auto* mem = dynamic_cast<const ast::MemberExpr*>(a.target.get())) {
            if (auto* ov = dynamic_cast<const ast::VariableExpr*>(mem->object.get())) {
                std::string obj = (ov->name == "this") ? "self" : ov->name;
                auto vit = varTypes.find(obj);
                if (vit != varTypes.end() &&
                    (vit->second.k == VarType::MAP || vit->second.k == VarType::CLASS))
                    return obj + ".mapPtr->items[\"" + escape(mem->member) + "\"] = " + wrapVal(rhs);
            }
            return "eko_set(" + emitExprVal(*mem->object) + ", EkoValue::string_(\"" + escape(mem->member) + "\"), " + wrapVal(rhs) + ")";
        }
        throw std::runtime_error("native backend: 仅支持对简单变量 / 索引 / 成员的赋值");
    }

    // ─────────────────── 语句生成 ───────────────────
    std::string emitStmt(const ast::Stmt& s, int ind) {
        std::string t = I(ind);
        if (auto* c = dynamic_cast<const ast::ClassStmt*>(&s)) {
            // 类定义在 generate() 的预处理阶段已展开为各方法函数（ClassName_method）；
            // 在此不产生任何主体运行时代码，避免重复或崩溃。
            (void)c;
            return "";
        }
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(&s)) {
            std::ostringstream o;
            for (auto& st : b->statements) o << emitStmt(*st, ind);
            return o.str();
        }
        if (auto* v = dynamic_cast<const ast::VarStmt*>(&s)) {
            if (auto* initCall = v->initializer ? dynamic_cast<const ast::CallExpr*>(v->initializer.get()) : nullptr)
                if (auto* ve = dynamic_cast<const ast::VariableExpr*>(initCall->callee.get()))
                    if (classNames.count(ve->name)) varClass[v->name] = ve->name;
            if (auto* ve = v->initializer ? dynamic_cast<const ast::VariableExpr*>(v->initializer.get()) : nullptr) {
                auto it = varClass.find(ve->name);
                if (it != varClass.end()) varClass[v->name] = it->second;
            }
            if (numVars.count(v->name)) {
                if (v->initializer) {
                    EmitRes r = emitExprRaw(*v->initializer);
                    if (r.kind == EmitRes::NUM) return t + "double " + v->name + " = " + r.code + ";\n";
                }
                // 推断与实情不符的极少数情况：回退为 EkoValue
                return t + "EkoValue " + v->name + " = "
                       + (v->initializer ? wrapVal(emitExprRaw(*v->initializer)) : "EkoValue::nil_()") + ";\n";
            }
            if (v->initializer)
                return t + "EkoValue " + v->name + " = " + wrapVal(emitExprRaw(*v->initializer)) + ";\n";
            return t + "EkoValue " + v->name + " = EkoValue::nil_();\n";
        }
        if (auto* es = dynamic_cast<const ast::ExprStmt*>(&s)) {
            if (auto* a = dynamic_cast<const ast::AssignExpr*>(es->expression.get()))
                return t + emitAssign(*a) + ";\n";
            return t + emitExprVal(*es->expression) + ";\n";
        }
        if (auto* cs = dynamic_cast<const ast::ConsoleStmt*>(&s)) {
            if (cs->command == "print") {
                if (cs->arguments.empty())
                    return t + "eko_println(EkoValue::nil_());\n";
                if (cs->arguments.size() == 1)
                    return t + "eko_println(" + emitExprVal(*cs->arguments[0]) + ");\n";
                std::string expr = "eko_println_str(";
                for (size_t i = 0; i < cs->arguments.size(); ++i) {
                    if (i) expr += " + ";
                    expr += "eko_to_string(" + emitExprVal(*cs->arguments[i]) + ")";
                }
                return t + expr + ");\n";
            }
            if (cs->command == "input") {
                if (cs->arguments.empty()) return t + "eko_input();\n";
                if (auto* ve = dynamic_cast<const ast::VariableExpr*>(cs->arguments[0].get()))
                    return t + ve->name + " = eko_input();\n";
                return t + "eko_input(" + emitExprVal(*cs->arguments[0]) + ");\n";
            }
            return t + "/* 原生后端暂不支持的控制台命令: " + cs->command + " */\n";
        }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(&s)) {
            std::ostringstream o;
            o << t << "if (" << emitCond(*i->condition) << ") {\n";
            o << emitStmt(*i->thenBranch, ind + 1);
            o << t << "}\n";
            if (i->elseBranch) {
                o << t << "else {\n";
                o << emitStmt(*i->elseBranch, ind + 1);
                o << t << "}\n";
            }
            return o.str();
        }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(&s)) {
            std::ostringstream o;
            o << t << "while (" << emitCond(*w->condition) << ") {\n";
            o << emitStmt(*w->body, ind + 1);
            o << t << "}\n";
            return o.str();
        }
        if (auto* f = dynamic_cast<const ast::ForStmt*>(&s)) {
            std::ostringstream o;
            if (f->initializer) o << emitStmt(*f->initializer, ind);
            std::string cond = f->condition ? emitCond(*f->condition) : "true";
            o << t << "while (" << cond << ") {\n";
            o << emitStmt(*f->body, ind + 1);
            if (f->increment) {
                if (auto* a = dynamic_cast<const ast::AssignExpr*>(f->increment.get()))
                    o << I(ind + 1) << emitAssign(*a) << ";\n";
                else
                    o << I(ind + 1) << emitExprVal(*f->increment) << ";\n";
            }
            o << t << "}\n";
            return o.str();
        }
        if (auto* r = dynamic_cast<const ast::ReturnStmt*>(&s)) {
            if (r->value) return t + "return " + emitExprVal(*r->value) + ";\n";
            return t + "return EkoValue::nil_();\n";
        }
        if (dynamic_cast<const ast::BreakStmt*>(&s))    return t + "break;\n";
        if (dynamic_cast<const ast::ContinueStmt*>(&s)) return t + "continue;\n";
        if (dynamic_cast<const ast::FuncStmt*>(&s))
            throw std::runtime_error("native backend: 不支持嵌套函数定义");
        // 7.7 类定义：与 VM 对齐 —— 扁平化为“类名 + 方法函数”。
        // 方法以 "ClassName.method" 注册（首参 self 当作普通形参），类体内其它语句当普通语句处理。
        if (auto* c = dynamic_cast<const ast::ClassStmt*>(&s)) {
            // 方法已在全局阶段 emit（见 emitProgram），此处只 emit 类体内非方法语句
            std::ostringstream o;
            for (auto& st : c->body->statements) {
                if (dynamic_cast<const ast::FuncStmt*>(st.get())) continue;
                o << emitStmt(*st, ind);
            }
            return o.str();
        }
        throw std::runtime_error("native backend: 不支持的语句类型");
    }

    std::string emitFuncDef(const ast::FuncStmt& f, const std::string* nameOverride = nullptr, bool isMethod = false) {
        std::ostringstream o;
        std::string fname = nameOverride ? *nameOverride : f.name;
        o << "EkoValue " << fname << "(" << paramsCpp(f, isMethod) << ") {\n";
        for (auto& st : f.body->statements) o << emitStmt(*st, 1);
        o << "    return EkoValue::nil_();\n}\n\n";
        return o.str();
    }
};

} // namespace backends
