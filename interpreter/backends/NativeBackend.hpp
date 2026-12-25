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
#include "compiler/SemanticAnalyzer.hpp"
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
            SemanticAnalyzer sema;
            if (!sema.analyze(toks)) {
                const auto& e = sema.getErrors().front();
                err = "语义错误 [" + std::to_string(e.line) + ":" +
                      std::to_string(e.column) + "]: " + e.message;
                return false;
            }
            bool hasErr = false;
            auto prog = parser::Parser::parse(toks, hasErr);
            // 与 VM 一致：parser panic-mode 恢复后，语义已通过则继续从恢复的 AST 生成
            (void)hasErr;

            // import "mod"; -> 加载 mod.eko，顶层声明加 mod_ 前缀并重写 mod.x 引用
            std::vector<std::string> modules;
            std::set<std::string> moduleVars;
            for (auto& s : prog->statements)
                if (auto* imp = dynamic_cast<ast::ImportStmt*>(s.get()))
                    modules.push_back(imp->module);
            for (const auto& mod : modules) {
                std::string path = resolveModuleFile(mod, cppPath);
                if (path.empty()) { err = "native backend: 无法找到模块 '" + mod + "'"; return false; }
                std::ifstream mf(path, std::ios::binary);
                std::string msrc((std::istreambuf_iterator<char>(mf)),
                                 std::istreambuf_iterator<char>());
                Lexer ml;
                bool mErr = false;
                auto mprog = parser::Parser::parse(ml.tokenize(msrc), mErr);
                for (auto& ms : mprog->statements) {
                    if (auto* mf = dynamic_cast<ast::FuncStmt*>(ms.get())) mf->name = mod + "_" + mf->name;
                    else if (auto* mv = dynamic_cast<ast::VarStmt*>(ms.get())) {
                        mv->name = mod + "_" + mv->name;
                        moduleVars.insert(mv->name);
                    }
                    else if (auto* mc = dynamic_cast<ast::ClassStmt*>(ms.get())) mc->name = mod + "_" + mc->name;
                    prog->statements.push_back(std::move(ms));
                }
                for (auto& s : prog->statements) rewriteStmt(s.get(), mod);
            }

            NativeBackend nb;
            std::vector<ast::FuncStmt*> funcs;
            std::vector<ast::Stmt*>     topStmts;
            std::map<std::string, std::string> hints;
            for (auto& s : prog->statements) {
                if (auto* f = dynamic_cast<ast::FuncStmt*>(s.get())) {
                    if (!f->typeParams.empty()) nb.genericFuncs[f->name] = f;
                    else funcs.push_back(f);
                } else {
                    if (auto* b = dynamic_cast<ast::BlockStmt*>(s.get())) {
                        if (b->statements.empty()) continue; // export 标记产生的空块
                    }
                    topStmts.push_back(s.get());
                }
            }
            nb.collectVarTypeHints(prog.get(), hints);
            nb.genericHints = hints;
            nb.collectGenericCalls(prog.get(), hints);
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    if (c->isStruct) {
                        if (!c->typeParams.empty()) {
                            nb.genericStructTemplates[c->name] = c;
                            // 先登记模板字段，供实例收集期按实参替换
                            int tslot = 0;
                            for (auto& st : c->body->statements) {
                                if (auto* v = dynamic_cast<ast::VarStmt*>(st.get())) {
                                    nb.structFields[c->name].push_back({v->name, v->typeAnnotation});
                                    nb.structFieldSlot[c->name][v->name] = tslot++;
                                    nb.structFieldType[c->name][v->name] = v->typeAnnotation;
                                    if (v->isOwn) nb.structFieldOwn[c->name].insert(v->name);
                                }
                            }
                            for (auto& st : c->body->statements) {
                                if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                                    nb.structMethods[c->name].insert(m->name);
                                    nb.sigParams[c->name + "_" + m->name] = nb.visibleParamTypes(*m);
                                    nb.sigReturn[c->name + "_" + m->name] = m->returnType;
                                    if (!m->params.empty() && m->params[0] == "self" &&
                                        m->paramTypes[0].empty()) {
                                        std::string selfTy = c->name;
                                        if (!c->typeParams.empty()) {
                                            selfTy += "<";
                                            for (size_t k = 0; k < c->typeParams.size(); ++k) {
                                                if (k) selfTy += ",";
                                                selfTy += c->typeParams[k];
                                            }
                                            selfTy += ">";
                                        }
                                        m->paramTypes[0] = selfTy;
                                    }
                                }
                            }
                            continue;
                        }
                        eko_layout::structTypes().insert(c->name);
                        nb.structNames.insert(c->name);
                        int slot = 0, size = 0, align = 1;
                        for (auto& st : c->body->statements) {
                            if (auto* v = dynamic_cast<ast::VarStmt*>(st.get())) {
                                nb.structFields[c->name].push_back({v->name, v->typeAnnotation});
                                nb.structFieldSlot[c->name][v->name] = slot++;
                                nb.structFieldType[c->name][v->name] = v->typeAnnotation;
                                if (v->isOwn) nb.structFieldOwn[c->name].insert(v->name);
                                int fs = 8, fa = 8;
                                if (!eko_layout::layoutOf(v->typeAnnotation.empty() ? "int"
                                                                                   : v->typeAnnotation,
                                                          fs, fa)) { fs = 24; fa = 8; }
                                size = ((size + fa - 1) / fa) * fa + fs;
                                align = std::max(align, fa);
                            }
                        }
                        size = ((size + align - 1) / align) * align;
                        eko_layout::structLayouts()[c->name] = {size, align};
                        for (auto& st : c->body->statements) {
                            if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                                nb.structMethods[c->name].insert(m->name);
                                nb.sigParams[c->name + "_" + m->name] = nb.visibleParamTypes(*m);
                                nb.sigReturn[c->name + "_" + m->name] = m->returnType;
                                if (!m->params.empty() && m->params[0] == "self" &&
                                    m->paramTypes[0].empty())
                                    m->paramTypes[0] = c->name;
                            }
                        }
                        continue;
                    }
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
                            nb.sigParams[c->name + "_" + m->name] = nb.visibleParamTypes(*m);
                            nb.sigReturn[c->name + "_" + m->name] = m->returnType;
                            if (!nb.methodSlots.count(m->name))
                                nb.methodSlots[m->name] = nb.nextMethodSlot++;
                        } else if (auto* v = dynamic_cast<ast::VarStmt*>(st.get())) {
                            nb.classFieldInits[c->name].push_back({v->name, v->initializer.get()});
                            nb.classDeclFields[c->name].push_back({v->name, v->typeAnnotation});
                            if (v->isWeak) nb.weakFields[c->name].insert(v->name);
                        }
                    }
                }
            }
            nb.seedAnnotVars(topStmts);
            nb.collectStructInstances();
            std::string classErr = nb.validateClasses();
            if (!classErr.empty()) { err = classErr; return false; }

            std::ostringstream o;
            o << "#include <iostream>\n#include <string>\n#include <vector>\n"
                 "#include <map>\n#include <memory>\n#include <cmath>\n#include <sstream>\n";
            o << "#include \"eko_runtime.h\"\n\n";

            // struct 值类型布局：编译期字段偏移，默认成员初始化，直接内联
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    if (!c->isStruct || !c->typeParams.empty()) continue;
                    o << "struct EkoStruct_" << c->name << " {\n";
                    for (const auto& f : nb.structFields[c->name]) {
                        std::string init;
                        for (auto& st : c->body->statements)
                            if (auto* v = dynamic_cast<ast::VarStmt*>(st.get()))
                                if (v->name == f.first && v->initializer)
                                    init = " = " + nb.toNativeExpr(f.second, *v->initializer);
                        bool owned = nb.structFieldOwn[c->name].count(f.first) > 0;
                        o << "    " << (owned ? nb.ownedListType(f.second)
                                              : nb.nativeType(f.second)) << " f"
                          << nb.structFieldSlot[c->name][f.first] << init << ";\n";
                    }
                    o << "};\n";
                }
            }
            // 泛型 struct 单态化实例：按实参替换字段类型后内联布局（与容器元素共用）
            for (const auto& name : nb.orderedStructInstances()) {
                const std::string& tmpl = nb.structInstances.at(name).first;
                o << "struct " << nb.structCppName(name) << " {\n";
                for (const auto& f : nb.structFields[name]) {
                    std::string init;
                    bool structField = eko_layout::structTypes().count(f.second) > 0;
                    for (auto& st : nb.genericStructTemplates[tmpl]->body->statements)
                        if (auto* v = dynamic_cast<ast::VarStmt*>(st.get()))
                            if (v->name == f.first && v->initializer) {
                                // 模板标量的字面量默认值（如 var v: T = 0）不适用于 struct 实例字段
                                if (structField && !dynamic_cast<const ast::CallExpr*>(v->initializer.get()))
                                    continue;
                                init = " = " + nb.toNativeExpr(f.second, *v->initializer);
                            }
                    bool owned = nb.structFieldOwn[name].count(f.first) > 0;
                    o << "    " << (owned ? nb.ownedListType(f.second)
                                          : nb.nativeType(f.second)) << " f"
                      << nb.structFieldSlot[name][f.first] << init << ";\n";
                }
                o << "};\n";
            }
            // P3 编译期类布局：按继承链展开字段，每个字段编译期固定偏移
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    if (c->isStruct) continue;
                    o << "struct EkoObj_" << c->name << " : EkoObject {\n";
                    for (const auto& f : nb.classFields[c->name]) {
                        bool weak = nb.weakFields[c->name].count(f.first) > 0;
                        o << "    " << (weak ? "std::weak_ptr<EkoObject>"
                                              : nb.nativeType(f.second)) << " f"
                          << nb.classFieldSlot[c->name][f.first] << ";\n";
                    }
                    o << "};\n";
                }
            }
            for (const auto& kv : nb.classIds)
                o << "const int EKO_ID_" << kv.first << " = " << kv.second << ";\n";
            for (const auto& kv : nb.methodSlots)
                o << "const int EKO_SLOT_" << kv.first << " = " << kv.second << ";\n";
            o << "\n";

            // 前向声明，支持函数互相递归调用
            for (auto* f : funcs) {
                nb.sigParams[f->name] = f->paramTypes;
                nb.sigReturn[f->name] = f->returnType;
                o << nb.nativeType(f->returnType) << " " << nb.cppFuncName(f->name) << "("
                  << nb.paramsCpp(*f, false) << ");\n";
            }
            // 泛型函数单态化实例前向声明（支持多类型参数与容器形参）
            for (const auto& gf : nb.genericFuncs) {
                const std::string& name = gf.first;
                ast::FuncStmt* f = gf.second;
                auto bit = nb.genericBindings.find(name);
                if (bit == nb.genericBindings.end() || f->typeParams.empty()) continue;
                for (const auto& types : bit->second) {
                    std::string mono = name + "__" + monoTag(types[0]);
                    for (size_t k = 1; k < types.size(); ++k) mono += "_" + monoTag(types[k]);
                    nb.genericMonoName[name + "|" + joinTypes(types)] = mono;
                    nb.activeTypeSubst.clear();
                    for (size_t k = 0; k < f->typeParams.size() && k < types.size(); ++k)
                        nb.activeTypeSubst[f->typeParams[k]] = types[k];
                    nb.sigParams[mono].clear();
                    for (const auto& pt : f->paramTypes)
                        nb.sigParams[mono].push_back(nb.substType(pt));
                    nb.sigReturn[mono] = nb.substType(f->returnType);
                    o << nb.nativeType(f->returnType) << " " << mono << "("
                      << nb.paramsCpp(*f, false) << ");\n";
                }
            }
            nb.activeTypeSubst.clear();
            // 类方法前向声明（与 VM 对齐：方法以 ClassName_method 注册为全局函数）
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    if (c->isStruct && !c->typeParams.empty()) continue;
                    for (auto& st : c->body->statements) {
                        if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                            o << nb.nativeType(m->returnType) << " " << (c->name + "_" + m->name)
                              << "(" << nb.paramsCpp(*m, true) << ");\n";
                        }
                    }
                }
            }
            // 泛型 struct 实例方法前向声明（按实参替换形参/返回类型）
            for (const auto& name : nb.orderedStructInstances()) {
                const std::string& tmpl = nb.structInstances.at(name).first;
                nb.activeTypeSubst = nb.structInstances.at(name).second;
                for (auto& st : nb.genericStructTemplates[tmpl]->body->statements) {
                    if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get()))
                        o << nb.nativeType(m->returnType) << " "
                          << nb.structMethodName(name, m->name) << "("
                          << nb.paramsCpp(*m, true) << ");\n";
                }
            }
            nb.activeTypeSubst.clear();
            // 类字段初始化函数 / 实例构造 / 固定槽位分发函数前向声明
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    if (c->isStruct) continue;
                    o << "EkoValue eko_init_" << c->name << "(EkoValue self);\n";
                    o << "EkoValue eko_new_" << c->name << "();\n";
                    for (const auto& m : nb.classMethods[c->name])
                        o << "EkoValue eko_slot_" << c->name << "_" << m
                          << "(EkoValue self, const std::vector<EkoValue>& args);\n";
                }
            }
            o << "\n";

            for (auto* f : funcs) {
                nb.selfClass.clear();
                nb.localFuncs.clear();
                nb.applyVarTypes(nb.inferVarTypes(f->body->statements));
                nb.seedAnnotVars(f->body->statements);
                o << nb.emitFuncDef(*f);
            }
            // 泛型函数单态化实例定义
            for (const auto& gf : nb.genericFuncs) {
                const std::string& name = gf.first;
                ast::FuncStmt* f = gf.second;
                auto bit = nb.genericBindings.find(name);
                if (bit == nb.genericBindings.end() || f->typeParams.empty()) continue;
                for (const auto& types : bit->second) {
                    std::string mono = nb.genericMonoName[name + "|" + joinTypes(types)];
                    nb.activeTypeSubst.clear();
                    for (size_t k = 0; k < f->typeParams.size() && k < types.size(); ++k)
                        nb.activeTypeSubst[f->typeParams[k]] = types[k];
                    nb.selfClass.clear();
                    nb.localFuncs.clear();
                    nb.applyVarTypes(nb.inferVarTypes(f->body->statements));
                    nb.seedAnnotVars(f->body->statements);
                    for (auto& av : nb.annotVars) av.second = nb.substType(av.second);
                    o << nb.emitFuncDef(*f, &mono, false);
                }
            }
            nb.activeTypeSubst.clear();
            // 类方法定义（提到 main 之外，避免 C++ 不允许在函数内定义函数）
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    if (c->isStruct && !c->typeParams.empty()) continue;
                    for (auto& st : c->body->statements) {
                        if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                            std::string fullName = c->name + "_" + m->name;
                            nb.applyVarTypes(nb.inferVarTypes(m->body->statements));
                            nb.seedAnnotVars(m->body->statements);
                            std::string savedSelf = nb.varClass["self"];
                            nb.varClass["self"] = c->name;
                            nb.selfClass = c->name;
                            o << nb.emitFuncDef(*m, &fullName, true);
                            nb.selfClass.clear();
                nb.localFuncs.clear();
                            if (savedSelf.empty()) nb.varClass.erase("self");
                            else nb.varClass["self"] = savedSelf;
                        }
                    }
                }
            }

            // 泛型 struct 实例方法定义
            for (const auto& name : nb.orderedStructInstances()) {
                const std::string& tmpl = nb.structInstances.at(name).first;
                nb.activeTypeSubst = nb.structInstances.at(name).second;
                for (auto& st : nb.genericStructTemplates[tmpl]->body->statements) {
                    if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                        std::string fn = nb.structMethodName(name, m->name);
                        nb.applyVarTypes(nb.inferVarTypes(m->body->statements));
                        nb.seedAnnotVars(m->body->statements);
                        for (auto& av : nb.annotVars) av.second = nb.substType(av.second);
                        std::string savedSelf = nb.varClass["self"];
                        nb.varClass["self"] = name;
                        nb.selfClass = name;
                        o << nb.emitFuncDef(*m, &fn, true);
                        nb.selfClass.clear();
                        nb.localFuncs.clear();
                        if (savedSelf.empty()) nb.varClass.erase("self");
                        else nb.varClass["self"] = savedSelf;
                        nb.annotVars.clear();
                    }
                }
            }
            nb.activeTypeSubst.clear();

            // 类字段默认值初始化（按继承链 基类 -> 子类，直接写编译期固定偏移）
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    if (c->isStruct) continue;
                    nb.numVars.clear(); nb.arrVars.clear(); nb.mapVars.clear(); nb.varTypes.clear();
                    nb.varClass.clear(); nb.annotVars.clear(); nb.curReturnType.clear();
                    nb.varClass["self"] = c->name; nb.selfClass = c->name;
                    o << "EkoValue eko_init_" << c->name << "(EkoValue self) {\n";
                    std::string base = nb.classBases.count(c->name) ? nb.classBases[c->name] : "";
                    if (!base.empty()) o << "    eko_init_" << base << "(self);\n";
                    for (const auto& fi : nb.classFieldInits[c->name]) {
                        std::string ty = nb.classFieldType[c->name].count(fi.first)
                                         ? nb.classFieldType[c->name][fi.first] : "";
                        std::string fld = "static_cast<EkoObj_" + c->name
                                          + "*>(self.objPtr.get())->f"
                                          + std::to_string(nb.classFieldSlot[c->name][fi.first]);
                        if (nb.weakFields[c->name].count(fi.first)) {
                            if (fi.second) {
                                std::string val = nb.toNative(ty, nb.emitExprRaw(*fi.second));
                                o << "    " << fld << " = (" << val << ").objPtr;\n";
                            } else {
                                o << "    " << fld << " = std::weak_ptr<EkoObject>();\n";
                            }
                            continue;
                        }
                        std::string val = fi.second ? nb.toNative(ty, nb.emitExprRaw(*fi.second))
                                                    : nb.defaultNative(ty);
                        o << "    " << fld << " = " << val << ";\n";
                    }
                    o << "    return self;\n}\n";
                    o << "EkoValue eko_new_" << c->name << "() {\n"
                      << "    return eko_init_" << c->name
                      << "(eko_new_instance<EkoObj_" << c->name << ">(EKO_ID_" << c->name
                      << "));\n}\n\n";
                }
            }

            // 每个方法生成固定槽位分发入口，虚表按整数槽位直接跳转（无方法名字符串查找）
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    if (c->isStruct) continue;
                    for (const auto& m : nb.classMethods[c->name]) {
                        std::string fn = c->name + "_" + m;
                        size_t arity = nb.classMethodArity[c->name][m];
                        o << "EkoValue eko_slot_" << fn
                          << "(EkoValue self, const std::vector<EkoValue>& args) {\n";
                        std::string call = fn + "(self";
                        auto pit = nb.sigParams.find(fn);
                        for (size_t i = 0; i < arity; ++i) {
                            std::string a = "args.at(" + std::to_string(i) + ")";
                            std::string ty = (pit != nb.sigParams.end() && i < pit->second.size())
                                             ? pit->second[i] : "";
                            call += ", " + nb.fromValue(ty, a);
                        }
                        call += ")";
                        o << "    return " << nb.toValue(nb.sigReturn[fn], call) << ";\n}\n";
                    }
                }
            }
            o << "\n";

            nb.applyVarTypes(nb.inferVarTypes(topStmts));
            nb.seedAnnotVars(topStmts);
            nb.curReturnType.clear();
            o << "int main() {\n";
            o << "    eko_vtables().resize(" << nb.classIds.size() << ");\n";
            o << "    for (auto& vt : eko_vtables()) vt.slots.assign("
              << nb.methodSlots.size() << ", nullptr);\n";
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    if (c->isStruct) continue;
                    for (const auto& kv : nb.classVTables[c->name])
                        o << "    eko_vtables()[EKO_ID_" << c->name << "].slots[EKO_SLOT_"
                          << kv.first << "] = &eko_slot_" << kv.second << "_" << kv.first << ";\n";
                }
            }
            for (auto* s : topStmts)
                if (auto* v = dynamic_cast<ast::VarStmt*>(s))
                    if (moduleVars.count(v->name)) o << nb.emitStmt(*s, 1);
            for (auto* s : topStmts)
                if (!(dynamic_cast<ast::VarStmt*>(s) &&
                      moduleVars.count(static_cast<ast::VarStmt*>(s)->name)))
                    o << nb.emitStmt(*s, 1);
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
    static std::string monoTag(const std::string& ty) {
        std::string s = ty;
        for (char& c : s)
            if (c == '<' || c == '>' || c == ',' || c == ' ') c = '_';
        return s;
    }
    static std::string trimTy(const std::string& s) {
        size_t a = s.find_first_not_of(" \t");
        size_t b = s.find_last_not_of(" \t");
        return a == std::string::npos ? "" : s.substr(a, b - a + 1);
    }
    // 拆分 T<A, B> -> ("T", {"A", "B"})；非模板返回 {"", {}}
    static std::pair<std::string, std::vector<std::string>> splitTemplate(const std::string& t) {
        auto lt = t.find('<');
        auto gt = t.rfind('>');
        if (lt == std::string::npos || gt == std::string::npos || gt <= lt)
            return { "", {} };
        std::string kind = trimTy(t.substr(0, lt));
        std::string inner = t.substr(lt + 1, gt - lt - 1);
        std::vector<std::string> args;
        int depth = 0;
        size_t start = 0;
        for (size_t i = 0; i < inner.size(); ++i) {
            if (inner[i] == '<') depth++;
            else if (inner[i] == '>') depth--;
            else if (inner[i] == ',' && depth == 0) {
                args.push_back(trimTy(inner.substr(start, i - start)));
                start = i + 1;
            }
        }
        args.push_back(trimTy(inner.substr(start)));
        return { kind, args };
    }
    static std::string replaceTypeParams(
            const std::string& t, const std::map<std::string, std::string>& subst) {
        if (subst.empty()) return t;
        auto it = subst.find(t);
        if (it != subst.end()) return it->second;
        auto sp = splitTemplate(t);
        if (sp.second.empty()) return t;
        std::string r = sp.first + "<";
        for (size_t i = 0; i < sp.second.size(); ++i) {
            if (i) r += ",";
            r += replaceTypeParams(sp.second[i], subst);
        }
        return r + ">";
    }
    std::string structCppName(const std::string& t) const {
        return eko_layout::structCppName(substType(t));
    }
    std::string structMethodName(const std::string& cls, const std::string& m) const {
        return structInstances.count(cls) ? structCppName(cls) + "_" + m : cls + "_" + m;
    }
    // 单态化实例按嵌套深度/名称长度排序，确保被嵌套的实例先生成定义
    std::vector<std::string> orderedStructInstances() const {
        std::vector<std::string> keys;
        for (const auto& kv : structInstances) keys.push_back(kv.first);
        auto depth = [](const std::string& s) {
            int d = 0;
            for (char c : s) if (c == '<') d++;
            return d;
        };
        std::sort(keys.begin(), keys.end(), [&](const std::string& a, const std::string& b) {
            if (depth(a) != depth(b)) return depth(a) < depth(b);
            if (a.size() != b.size()) return a.size() < b.size();
            return a < b;
        });
        return keys;
    }
    std::string inferArgType(const ast::Expr* e,
                             const std::map<std::string, std::string>& hints) const {
        if (!e) return "";
        if (auto* li = dynamic_cast<const ast::LiteralExpr*>(e)) {
            if (li->type == ast::LiteralExpr::Type::INT) return "int";
            if (li->type == ast::LiteralExpr::Type::FLOAT) return "float";
            if (li->type == ast::LiteralExpr::Type::BOOL) return "bool";
            if (li->type == ast::LiteralExpr::Type::STRING) return "str";
        }
        if (auto* ve = dynamic_cast<const ast::VariableExpr*>(e)) {
            auto it = hints.find(ve->name);
            if (it != hints.end()) return it->second;
        }
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                if (eko_layout::structTypes().count(ve->name) || classNames.count(ve->name))
                    return ve->name;
                std::string tmpl = ve->name.substr(0, ve->name.find('<'));
                if (genericStructTemplates.count(tmpl)) return ve->name;
                if (ve->name == "move" && !c->arguments.empty())
                    return inferArgType(c->arguments[0].get(), hints);
            }
        }
        if (auto* le = dynamic_cast<const ast::ListExpr*>(e)) {
            std::string elem;
            for (auto& el : le->elements) {
                std::string t = inferArgType(el.get(), hints);
                if (elem.empty()) elem = t;
                else if (elem != t) return "";
            }
            return "List<" + (elem.empty() ? "int" : elem) + ">";
        }
        return "";
    }

    static std::string joinTypes(const std::vector<std::string>& types) {
        std::string s;
        for (size_t i = 0; i < types.size(); ++i) {
            if (i) s += ",";
            s += types[i];
        }
        return s;
    }
    static void bindGenericType(const std::string& tp, const std::string& ty,
                                std::map<std::string, std::string>& subst) {
        auto it = subst.find(tp);
        if (it == subst.end()) subst[tp] = ty;
        else if (it->second != ty)
            throw std::runtime_error("generic type parameter '" + tp +
                                     "' bound to conflicting types '" + it->second +
                                     "' and '" + ty + "'");
    }
    // 按形参类型（支持 T、List<T>、Array<T,N>）推断本次调用的全部类型实参，并做跨实参一致性校验
    std::vector<std::string> inferGenericBindings(
            const ast::CallExpr& c, ast::FuncStmt* gf,
            const std::map<std::string, std::string>& hints) const {
        std::set<std::string> tps(gf->typeParams.begin(), gf->typeParams.end());
        std::map<std::string, std::string> subst;
        for (size_t i = 0; i < c.arguments.size(); ++i) {
            std::string pt = i < gf->paramTypes.size() ? gf->paramTypes[i] : "";
            if (pt.empty()) continue;
            const ast::Expr* arg = c.arguments[i].get();
            std::string pcKind, pcElem;
            int pcLen = -1;
            {
                auto lt = pt.find('<'), gt = pt.rfind('>');
                if (lt != std::string::npos && gt != std::string::npos && gt > lt) {
                    pcKind = pt.substr(0, lt);
                    std::string inner = pt.substr(lt + 1, gt - lt - 1);
                    auto comma = inner.find(',');
                    pcElem = comma == std::string::npos ? inner : inner.substr(0, comma);
                    if (pcKind == "Array" && comma != std::string::npos) {
                        try { pcLen = std::stoi(inner.substr(comma + 1)); } catch (...) {}
                    }
                }
            }
            if ((pcKind == "List" || pcKind == "Array") && tps.count(pcElem)) {
                // 泛型容器形参：List<T> / Array<T,N>
                std::string elemTy;
                std::string at = inferArgType(arg, hints);
                auto ac = eko_layout::parseContainer(at);
                if (ac.valid && ac.kind == pcKind &&
                    (pcKind != "Array" || (pcLen > 0 && ac.length == pcLen))) {
                    elemTy = ac.elem;
                } else if (auto* li = dynamic_cast<const ast::ListExpr*>(arg)) {
                    // 列表字面量可直接初始化 List<T> / Array<T,N>
                    for (auto& el : li->elements) {
                        std::string t = inferArgType(el.get(), hints);
                        if (t.empty()) continue;
                        if (elemTy.empty()) elemTy = t;
                        else if (elemTy != t)
                            throw std::runtime_error("generic type parameter '" + pcElem +
                                "' bound to conflicting types '" + elemTy + "' and '" + t + "'");
                    }
                } else {
                    throw std::runtime_error("native backend: cannot infer generic container '" +
                                             pt + "' from argument");
                }
                if (elemTy.empty())
                    throw std::runtime_error("native backend: cannot infer element type for '" +
                                             pt + "'");
                bindGenericType(pcElem, elemTy, subst);
            } else if (tps.count(pt)) {
                std::string at = inferArgType(arg, hints);
                if (at.empty())
                    throw std::runtime_error("native backend: cannot infer generic type parameter '" +
                                             pt + "'");
                bindGenericType(pt, at, subst);
            }
        }
        std::vector<std::string> order;
        for (const auto& tp : gf->typeParams) {
            auto it = subst.find(tp);
            if (it == subst.end())
                throw std::runtime_error("native backend: cannot infer generic type parameter '" +
                                         tp + "'");
            order.push_back(it->second);
        }
        return order;
    }
    void collectVarTypeHints(const ast::Program* p,
                             std::map<std::string, std::string>& hints) const {
        if (!p) return;
        for (auto& s : p->statements) collectVarTypeHintsStmt(s.get(), hints);
    }
    void collectVarTypeHintsStmt(const ast::Stmt* s,
                                 std::map<std::string, std::string>& hints) const {
        if (!s) return;
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s)) {
            if (!v->typeAnnotation.empty()) hints[v->name] = v->typeAnnotation;
            collectVarTypeHintsExpr(v->initializer.get(), hints);
        } else if (auto* f = dynamic_cast<const ast::FuncStmt*>(s)) {
            for (size_t i = 0; i < f->params.size() && i < f->paramTypes.size(); ++i)
                if (!f->paramTypes[i].empty()) hints[f->params[i]] = f->paramTypes[i];
            if (f->body) for (auto& st : f->body->statements)
                collectVarTypeHintsStmt(st.get(), hints);
        } else if (auto* c = dynamic_cast<const ast::ClassStmt*>(s)) {
            if (c->body) for (auto& st : c->body->statements)
                collectVarTypeHintsStmt(st.get(), hints);
        } else if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
            for (auto& st : b->statements) collectVarTypeHintsStmt(st.get(), hints);
        } else if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            collectVarTypeHintsStmt(i->thenBranch.get(), hints);
            collectVarTypeHintsStmt(i->elseBranch.get(), hints);
        } else if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) {
            collectVarTypeHintsStmt(w->body.get(), hints);
        } else if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
            collectVarTypeHintsStmt(f->initializer.get(), hints);
            collectVarTypeHintsStmt(f->body.get(), hints);
        } else if (auto* es = dynamic_cast<const ast::ExprStmt*>(s)) {
            collectVarTypeHintsExpr(es->expression.get(), hints);
        } else if (auto* rs = dynamic_cast<const ast::ReturnStmt*>(s)) {
            collectVarTypeHintsExpr(rs->value.get(), hints);
        } else if (auto* cs = dynamic_cast<const ast::ConsoleStmt*>(s)) {
            for (auto& arg : cs->arguments) collectVarTypeHintsExpr(arg.get(), hints);
        }
    }
    void collectVarTypeHintsExpr(const ast::Expr* e,
                                 std::map<std::string, std::string>& hints) const {
        if (!e) return;
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e)) {
            collectVarTypeHintsExpr(a->value.get(), hints);
        } else if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            for (auto& arg : c->arguments) collectVarTypeHintsExpr(arg.get(), hints);
        }
    }
    // ── 泛型 struct 单态化实例收集 ───────────────────────────────────
    void seedStructType(const std::string& t, std::set<std::string>& seeds) const {
        if (t.empty()) return;
        seeds.insert(t);
        auto sp = splitTemplate(t);
        for (const auto& a : sp.second) seedStructType(a, seeds);
    }
    void collectTypeInstances(const std::string& t) {
        if (t.empty()) return;
        auto sp = splitTemplate(t);
        if (sp.second.empty()) return;
        auto tit = genericStructTemplates.find(sp.first);
        if (tit != genericStructTemplates.end()) {
            ast::ClassStmt* tmpl = tit->second;
            if (sp.second.size() != tmpl->typeParams.size())
                throw std::runtime_error("generic struct '" + sp.first + "' expects " +
                    std::to_string(tmpl->typeParams.size()) + " type argument(s), got " +
                    std::to_string(sp.second.size()));
            std::map<std::string, std::string> subst;
            for (size_t k = 0; k < sp.second.size(); ++k)
                subst[tmpl->typeParams[k]] = sp.second[k];
            if (structInstances.emplace(t, std::make_pair(sp.first, subst)).second) {
                for (const auto& f : structFields[sp.first])
                    collectTypeInstances(replaceTypeParams(f.second, subst));
                for (const auto& m : structMethods[sp.first]) {
                    std::string fn = sp.first + "_" + m;
                    auto pit = sigParams.find(fn);
                    if (pit != sigParams.end())
                        for (const auto& pt : pit->second)
                            collectTypeInstances(replaceTypeParams(pt, subst));
                    auto rit = sigReturn.find(fn);
                    if (rit != sigReturn.end())
                        collectTypeInstances(replaceTypeParams(rit->second, subst));
                }
            }
        }
        for (const auto& a : sp.second) collectTypeInstances(a);
    }
    void collectStructInstances() {
        if (genericStructTemplates.empty()) return;
        std::set<std::string> seeds;
        for (const auto& kv : annotVars) seedStructType(kv.second, seeds);
        for (const auto& kv : genericHints) seedStructType(kv.second, seeds);
        for (const auto& kv : sigParams)
            for (const auto& t : kv.second) seedStructType(t, seeds);
        for (const auto& kv : sigReturn) seedStructType(kv.second, seeds);
        for (const auto& kv : structFields)
            for (const auto& f : kv.second) seedStructType(f.second, seeds);
        for (const auto& kv : classDeclFields)
            for (const auto& f : kv.second) seedStructType(f.second, seeds);
        for (const auto& kv : genericBindings)
            for (const auto& ts : kv.second)
                for (const auto& t : ts) seedStructType(t, seeds);
        for (const auto& t : seeds) collectTypeInstances(t);

        // 为每个实例生成编译期布局、字段类型替换、方法签名与 C++ 名称
        for (const auto& inst : structInstances) {
            const std::string& name = inst.first;       // Box<int>
            const std::string& tmpl = inst.second.first; // Box
            const auto& subst = inst.second.second;      // T -> int
            auto sp = splitTemplate(name);
            std::string tag = tmpl + "__" + monoTag(joinTypes(sp.second));
            eko_layout::structNativeNames()[name] = tag;
            eko_layout::structTypes().insert(name);
            structNames.insert(name);
            int slot = 0, size = 0, align = 1;
            for (const auto& f : structFields[tmpl]) {
                std::string ft = replaceTypeParams(f.second, subst);
                structFields[name].push_back({f.first, ft});
                structFieldSlot[name][f.first] = slot++;
                structFieldType[name][f.first] = ft;
                if (structFieldOwn[tmpl].count(f.first)) structFieldOwn[name].insert(f.first);
                int fs = 8, fa = 8;
                if (!eko_layout::layoutOf(ft, fs, fa)) { fs = 24; fa = 8; }
                size = ((size + fa - 1) / fa) * fa + fs;
                align = std::max(align, fa);
            }
            size = ((size + align - 1) / align) * align;
            eko_layout::structLayouts()[name] = {size, align};
            for (const auto& m : structMethods[tmpl]) {
                structMethods[name].insert(m);
                std::string fn = structMethodName(name, m);
                auto pit = sigParams.find(tmpl + "_" + m);
                if (pit != sigParams.end()) {
                    sigParams[fn].clear();
                    for (const auto& pt : pit->second)
                        sigParams[fn].push_back(replaceTypeParams(pt, subst));
                }
                auto rit = sigReturn.find(tmpl + "_" + m);
                if (rit != sigReturn.end())
                    sigReturn[fn] = replaceTypeParams(rit->second, subst);
            }
        }
    }
    void collectGenericCalls(const ast::Program* p,
                             const std::map<std::string, std::string>& hints) {
        if (!p) return;
        for (auto& s : p->statements) collectGenericCallsStmt(s.get(), hints);
    }
    void collectGenericCallsStmt(const ast::Stmt* s,
                                 const std::map<std::string, std::string>& hints) {
        if (!s) return;
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s)) {
            collectGenericCallsExpr(v->initializer.get(), hints);
        } else if (auto* f = dynamic_cast<const ast::FuncStmt*>(s)) {
            if (f->body) for (auto& st : f->body->statements)
                collectGenericCallsStmt(st.get(), hints);
        } else if (auto* c = dynamic_cast<const ast::ClassStmt*>(s)) {
            if (c->body) for (auto& st : c->body->statements)
                collectGenericCallsStmt(st.get(), hints);
        } else if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
            for (auto& st : b->statements) collectGenericCallsStmt(st.get(), hints);
        } else if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            collectGenericCallsExpr(i->condition.get(), hints);
            collectGenericCallsStmt(i->thenBranch.get(), hints);
            collectGenericCallsStmt(i->elseBranch.get(), hints);
        } else if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) {
            collectGenericCallsExpr(w->condition.get(), hints);
            collectGenericCallsStmt(w->body.get(), hints);
        } else if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
            collectGenericCallsStmt(f->initializer.get(), hints);
            collectGenericCallsExpr(f->condition.get(), hints);
            collectGenericCallsExpr(f->increment.get(), hints);
            collectGenericCallsStmt(f->body.get(), hints);
        } else if (auto* es = dynamic_cast<const ast::ExprStmt*>(s)) {
            collectGenericCallsExpr(es->expression.get(), hints);
        } else if (auto* rs = dynamic_cast<const ast::ReturnStmt*>(s)) {
            collectGenericCallsExpr(rs->value.get(), hints);
        } else if (auto* cs = dynamic_cast<const ast::ConsoleStmt*>(s)) {
            for (auto& arg : cs->arguments) collectGenericCallsExpr(arg.get(), hints);
        }
    }
    void collectGenericCallsExpr(const ast::Expr* e,
                                 const std::map<std::string, std::string>& hints) {
        if (!e) return;
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                if (genericFuncs.count(ve->name) && !c->arguments.empty()) {
                    try {
                        auto types = inferGenericBindings(*c, genericFuncs[ve->name], hints);
                        genericBindings[ve->name].insert(types);
                    } catch (const std::runtime_error& ex) {
                        // 实参冲突是确定性错误，必须报出；无法推断（如外层泛型 T）留到调用点单态化
                        if (std::string(ex.what()).find("conflicting types") != std::string::npos)
                            throw;
                    }
                }
            }
            for (auto& arg : c->arguments) collectGenericCallsExpr(arg.get(), hints);
        } else if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e)) {
            collectGenericCallsExpr(u->operand.get(), hints);
        } else if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e)) {
            collectGenericCallsExpr(b->left.get(), hints);
            collectGenericCallsExpr(b->right.get(), hints);
        } else if (auto* a = dynamic_cast<const ast::AssignExpr*>(e)) {
            collectGenericCallsExpr(a->value.get(), hints);
        } else if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e)) {
            collectGenericCallsExpr(t->cond.get(), hints);
            collectGenericCallsExpr(t->thenE.get(), hints);
            collectGenericCallsExpr(t->elseE.get(), hints);
        } else if (auto* l = dynamic_cast<const ast::ListExpr*>(e)) {
            for (auto& el : l->elements) collectGenericCallsExpr(el.get(), hints);
        } else if (auto* m = dynamic_cast<const ast::MapExpr*>(e)) {
            for (auto& kv : m->entries) {
                collectGenericCallsExpr(kv.first.get(), hints);
                collectGenericCallsExpr(kv.second.get(), hints);
            }
        } else if (auto* idx = dynamic_cast<const ast::IndexExpr*>(e)) {
            collectGenericCallsExpr(idx->object.get(), hints);
            collectGenericCallsExpr(idx->index.get(), hints);
        } else if (auto* mem = dynamic_cast<const ast::MemberExpr*>(e)) {
            collectGenericCallsExpr(mem->object.get(), hints);
        }
    }

    std::set<std::string> numVars; // 当前函数/作用域内“永远是数值”的变量名
    std::set<std::string> classNames;
    std::map<std::string, std::set<std::string>> classMethods;
    std::map<std::string, std::string> classBases; // 类名 -> 单继承基类
    std::map<std::string, std::string> varClass; // 变量名 -> 实例类名
    std::map<std::string, std::map<std::string, std::string>> classVTables; // 类名 -> 虚表（方法名 -> 定义该方法的类）
    std::map<std::string, std::map<std::string, size_t>> classMethodArity; // 类名 -> 方法名 -> 形参数
    std::map<std::string, std::set<std::string>> classOverrides; // 类名 -> 显式 override 方法
    std::map<std::string, std::vector<std::pair<std::string, const ast::Expr*>>> classFieldInits; // 类名 -> 字段默认值
    // P3 编译期类布局与固定虚表槽位
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> classDeclFields; // 类名 -> 本类字段(名, 标注类型)
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> classFields;     // 类名 -> 继承链展开字段
    std::map<std::string, std::map<std::string, int>> classFieldSlot;                        // 类名 -> 字段名 -> 编译期槽位
    std::map<std::string, std::map<std::string, std::string>> classFieldType;                // 类名 -> 字段名 -> 标注类型
    std::map<std::string, int> classIds;                                                     // 类名 -> 虚表 id
    std::map<std::string, int> methodSlots;                                                  // 方法名 -> 固定槽位
    int nextMethodSlot = 0;
    // P1：静态类型标注进入生成期（强制类型表；未标注仍走渐进迁移推导）
    std::map<std::string, std::string> annotVars;                 // 变量名 -> 标注类型
    std::set<std::string> ownVars;                                // own 独占变量名（P4.2）
    std::set<std::string> localFuncs;                             // 嵌套函数（局部 lambda）名
    std::map<std::string, std::set<std::string>> weakFields;      // 类 -> weak 字段名（P4.3）
    std::set<std::string> structNames;                            // struct 值类型名（含单态化实例）
    std::map<std::string, ast::ClassStmt*> genericStructTemplates; // 泛型 struct 模板名 -> AST
    std::map<std::string, std::pair<std::string, std::map<std::string, std::string>>> structInstances;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> structFields;
    std::map<std::string, std::map<std::string, int>> structFieldSlot;
    std::map<std::string, std::map<std::string, std::string>> structFieldType;
    std::map<std::string, std::set<std::string>> structFieldOwn;
    std::map<std::string, std::set<std::string>> structMethods;
    std::map<std::string, std::vector<std::string>> sigParams;    // 函数名(含 Class_method) -> 形参标注
    std::map<std::string, std::string> sigReturn;                 // 函数名 -> 返回标注
    std::string curReturnType;                                    // 当前函数返回标注

    static std::vector<std::string> visibleParamTypes(const ast::FuncStmt& f) {
        std::vector<std::string> pt = f.paramTypes;
        if (!f.params.empty() && f.params[0] == "self" && !pt.empty()) pt.erase(pt.begin());
        return pt;
    }
    std::map<std::string, std::string> activeTypeSubst;
    std::map<std::string, ast::FuncStmt*> genericFuncs;
    std::map<std::string, std::set<std::vector<std::string>>> genericBindings;
    std::map<std::string, std::string> genericMonoName;
    std::map<std::string, std::string> genericHints;

    // ── 索引优化（P0）：同表达式重复下标 CSE + 循环归纳变量范围证明（BCE）──
    struct LoopInduction {
        std::string var;           // 归纳变量名（C++ 名）
        long long constBound = -1; // 上界为编译期常量 N
        std::string lenObj;        // 上界为 len(xs) 时的容器变量名
    };
    struct StaticIdxInfo {
        std::string code;
        EmitRes::Kind kind = EmitRes::VALUE;
        std::string elemTy;
        std::string key;     // 非空表示可参与 CSE
        std::string objName; // 顶层容器变量名（用于 BCE）
    };
    const LoopInduction* loopInd = nullptr;
    std::map<std::string, std::string> idxCse; // CSE key -> 临时变量名
    int cseCounter = 0;

    std::string substType(const std::string& t) const {
        if (activeTypeSubst.empty()) return t;
        auto it = activeTypeSubst.find(t);
        if (it != activeTypeSubst.end()) return it->second;
        // 支持含泛型参数的容器类型：List<T> / Array<T,N>（T 尚未实例化，parseContainer 会判 invalid）
        auto lt = t.find('<');
        auto gt = t.rfind('>');
        if (lt != std::string::npos && gt != std::string::npos && gt > lt) {
            std::string kind = t.substr(0, lt);
            std::string inner = t.substr(lt + 1, gt - lt - 1);
            auto comma = inner.find(',');
            std::string elem = comma == std::string::npos ? inner : inner.substr(0, comma);
            std::string tail = comma == std::string::npos ? "" : inner.substr(comma);
            auto cit = activeTypeSubst.find(elem);
            if (cit != activeTypeSubst.end())
                return kind + "<" + cit->second + tail + ">";
        }
        return t;
    }
    std::string nativeType(const std::string& t) { return eko_layout::nativeType(substType(t)); }
    static std::string cppFuncName(const std::string& name) {
        return name == "main" ? "eko_user_main" : name; // 避开 C++ 入口 main
    }

    // import 模块解析与 <mod>.<member> -> <mod>_<member> 重写（native 无 VM 模块表）
    static std::string resolveModuleFile(const std::string& mod, const std::string& cppPath) {
        size_t sep = cppPath.find_last_of("/\\");
        std::string dir = sep == std::string::npos ? "." : cppPath.substr(0, sep);
        std::vector<std::string> paths = {
            dir + "/" + mod + ".eko", dir + "/lib/" + mod + ".eko",
            mod + ".eko", "lib/" + mod + ".eko"
        };
        for (const auto& p : paths) {
            std::ifstream f(p);
            if (f) return p;
        }
        return "";
    }
    static void rewriteExpr(std::unique_ptr<ast::Expr>& e, const std::string& mod) {
        if (!e) return;
        if (auto* m = dynamic_cast<ast::MemberExpr*>(e.get())) {
            if (auto* v = dynamic_cast<ast::VariableExpr*>(m->object.get())) {
                if (v->name == mod) {
                    auto nv = std::make_unique<ast::VariableExpr>(mod + "_" + m->member);
                    nv->line = m->line; nv->column = m->column;
                    e = std::move(nv);
                    return;
                }
            }
            rewriteExpr(m->object, mod);
        } else if (auto* c = dynamic_cast<ast::CallExpr*>(e.get())) {
            rewriteExpr(c->callee, mod);
            for (auto& a : c->arguments) rewriteExpr(a, mod);
        } else if (auto* b = dynamic_cast<ast::BinaryExpr*>(e.get())) {
            rewriteExpr(b->left, mod); rewriteExpr(b->right, mod);
        } else if (auto* u = dynamic_cast<ast::UnaryExpr*>(e.get())) {
            rewriteExpr(u->operand, mod);
        } else if (auto* a = dynamic_cast<ast::AssignExpr*>(e.get())) {
            rewriteExpr(a->target, mod); rewriteExpr(a->value, mod);
        } else if (auto* ix = dynamic_cast<ast::IndexExpr*>(e.get())) {
            rewriteExpr(ix->object, mod); rewriteExpr(ix->index, mod);
        } else if (auto* li = dynamic_cast<ast::ListExpr*>(e.get())) {
            for (auto& x : li->elements) rewriteExpr(x, mod);
        } else if (auto* mp = dynamic_cast<ast::MapExpr*>(e.get())) {
            for (auto& kv : mp->entries) { rewriteExpr(kv.first, mod); rewriteExpr(kv.second, mod); }
        } else if (auto* t = dynamic_cast<ast::TernaryExpr*>(e.get())) {
            rewriteExpr(t->cond, mod); rewriteExpr(t->thenE, mod); rewriteExpr(t->elseE, mod);
        }
    }
    static void rewriteStmt(ast::Stmt* s, const std::string& mod) {
        if (!s) return;
        if (auto* es = dynamic_cast<ast::ExprStmt*>(s)) rewriteExpr(es->expression, mod);
        else if (auto* b = dynamic_cast<ast::BlockStmt*>(s)) {
            for (auto& st : b->statements) rewriteStmt(st.get(), mod);
        } else if (auto* v = dynamic_cast<ast::VarStmt*>(s)) rewriteExpr(v->initializer, mod);
        else if (auto* f = dynamic_cast<ast::FuncStmt*>(s)) rewriteStmt(f->body.get(), mod);
        else if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) rewriteStmt(c->body.get(), mod);
        else if (auto* i = dynamic_cast<ast::IfStmt*>(s)) {
            rewriteExpr(i->condition, mod);
            rewriteStmt(i->thenBranch.get(), mod); rewriteStmt(i->elseBranch.get(), mod);
        } else if (auto* w = dynamic_cast<ast::WhileStmt*>(s)) {
            rewriteExpr(w->condition, mod); rewriteStmt(w->body.get(), mod);
        } else if (auto* fo = dynamic_cast<ast::ForStmt*>(s)) {
            rewriteStmt(fo->initializer.get(), mod);
            rewriteExpr(fo->condition, mod); rewriteExpr(fo->increment, mod);
            rewriteStmt(fo->body.get(), mod);
        } else if (auto* r = dynamic_cast<ast::ReturnStmt*>(s)) rewriteExpr(r->value, mod);
        else if (auto* sw = dynamic_cast<ast::SwitchStmt*>(s)) {
            rewriteExpr(sw->discriminant, mod);
            for (auto& cl : sw->cases) { rewriteExpr(cl.value, mod); rewriteStmt(cl.body.get(), mod); }
        } else if (auto* cs = dynamic_cast<ast::ConsoleStmt*>(s)) {
            for (auto& a : cs->arguments) rewriteExpr(a, mod);
        } else if (auto* tr = dynamic_cast<ast::TryStmt*>(s)) {
            rewriteStmt(tr->tryBlock.get(), mod); rewriteStmt(tr->catchBlock.get(), mod);
        }
    }
    std::string ownedListType(const std::string& t) {
        auto c = eko_layout::parseContainer(substType(t));
        if (c.valid && c.kind == "List") return "EkoList<" + nativeType(c.elem) + ", false>";
        return eko_layout::nativeType(substType(t));
    }
    static std::string toValue(const std::string& t, const std::string& code) {
        if (t == "int" || t == "float") return "EkoValue::number(" + code + ")";
        if (t == "bool") return "EkoValue::boolean_(" + code + ")";
        return code;
    }
    static std::string defaultNative(const std::string& t) {
        if (eko_layout::parseContainer(t).valid || eko_layout::structTypes().count(t)) return "{}";
        if (t == "int" || t == "float") return "0.0";
        if (t == "bool") return "false";
        return "EkoValue::nil_()";
    }
    static std::string fromValue(const std::string& t, const std::string& code) {
        if (eko_layout::parseContainer(t).valid) return code;
        if (t == "int" || t == "float") return "eko_to_num_float(" + code + ")";
        if (t == "bool") return "eko_truthy(" + code + ")";
        return code;
    }
    static std::string scalarToNative(const std::string& elem, const EmitRes& r) {
        if (eko_layout::structTypes().count(elem)) return r.code;
        if (elem == "bool")
            return r.kind == EmitRes::BOOL ? r.code : "eko_truthy(" + wrapVal(r) + ")";
        return r.kind == EmitRes::NUM ? r.code : "eko_to_num_float(" + wrapVal(r) + ")";
    }
    static std::string scalarDefault(const std::string& elem) {
        if (eko_layout::structTypes().count(elem)) return eko_layout::structCppName(elem) + "{}";
        return elem == "bool" ? "false" : "0.0";
    }
    std::string emitContainerInit(const std::string& ty, const ast::ListExpr& li, bool owned = false) {
        auto c = eko_layout::parseContainer(ty);
        std::string nt = owned ? ownedListType(ty) : nativeType(ty);
        std::ostringstream o;
        if (c.kind == "List") {
            o << nt << "{";
            for (size_t i = 0; i < li.elements.size(); ++i) {
                if (i) o << ", ";
                o << scalarToNative(c.elem, emitExprRaw(*li.elements[i]));
            }
            o << "}";
        } else {
            o << nt << "{{";
            for (int i = 0; i < c.length; ++i) {
                if (i) o << ", ";
                o << (i < (int)li.elements.size()
                      ? scalarToNative(c.elem, emitExprRaw(*li.elements[i]))
                      : scalarDefault(c.elem));
            }
            o << "}}";
        }
        return o.str();
    }
    std::string toNative(const std::string& t, const EmitRes& r) {
        if (eko_layout::parseContainer(t).valid) return wrapVal(r);
        if (t == "int" || t == "float")
            return r.kind == EmitRes::NUM ? r.code : "eko_to_num_float(" + wrapVal(r) + ")";
        if (t == "bool")
            return r.kind == EmitRes::BOOL ? r.code : "eko_truthy(" + wrapVal(r) + ")";
        return wrapVal(r);
    }
    std::string toNativeExpr(const std::string& t, const ast::Expr& e, bool owned = false) {
        if (eko_layout::parseContainer(t).valid)
            if (auto* li = dynamic_cast<const ast::ListExpr*>(&e))
                return emitContainerInit(t, *li, owned);
        return toNative(t, emitExprRaw(e));
    }
    std::string argFor(const std::string& fn, size_t idx, const ast::Expr& arg) {
        auto it = sigParams.find(fn);
        if (it != sigParams.end() && idx < it->second.size() && !it->second[idx].empty())
            return toNativeExpr(it->second[idx], arg);
        return emitExprVal(arg);
    }
    static EmitRes::Kind kindOf(const std::string& t) {
        if (t == "int" || t == "float") return EmitRes::NUM;
        if (t == "bool") return EmitRes::BOOL;
        return EmitRes::VALUE;
    }
    EmitRes::Kind kindFor(const std::string& fn) {
        auto it = sigReturn.find(fn);
        return kindOf(it == sigReturn.end() ? "" : it->second);
    }

    std::string selfClass; // 当前方法体的静态 self 类型
    std::string knownClassOf(const std::string& name) const {
        if (name == "self") return selfClass;
        auto ait = annotVars.find(name);
        if (ait != annotVars.end() &&
            (classNames.count(ait->second) || structNames.count(ait->second)))
            return ait->second;
        auto vit = varTypes.find(name);
        if (vit != varTypes.end() && vit->second.k == VarType::CLASS) return vit->second.cls;
        return "";
    }
    std::string classOfExpr(const ast::Expr* e) const {
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e))
            return knownClassOf((v->name == "this") ? "self" : v->name);
        if (auto* idx = dynamic_cast<const ast::IndexExpr*>(e)) {
            if (auto* ov = dynamic_cast<const ast::VariableExpr*>(idx->object.get())) {
                std::string obj = (ov->name == "this") ? "self" : ov->name;
                auto ait = annotVars.find(obj);
                if (ait != annotVars.end()) {
                    auto c = eko_layout::parseContainer(ait->second);
                    if (c.valid && structNames.count(c.elem)) return c.elem;
                }
            }
        }
        if (auto* m = dynamic_cast<const ast::MemberExpr*>(e)) {
            std::string cls = classOfExpr(m->object.get());
            if (cls.empty()) return "";
            std::string ft;
            if (structNames.count(cls)) {
                auto sit = structFieldType.find(cls);
                if (sit == structFieldType.end()) return "";
                auto fit = sit->second.find(m->member);
                if (fit == sit->second.end()) return "";
                ft = fit->second;
            } else {
                auto cit = classFieldType.find(cls);
                if (cit == classFieldType.end()) return "";
                auto fit = cit->second.find(m->member);
                if (fit == cit->second.end()) return "";
                ft = fit->second;
            }
            return (classNames.count(ft) || structNames.count(ft)) ? ft : "";
        }
        return "";
    }
    EmitRes directStructField(const ast::Expr& objExpr, const std::string& cls,
                              const std::string& field) {
        if (!structNames.count(cls)) return { "", EmitRes::VALUE };
        auto sit = structFieldSlot.find(cls);
        if (sit == structFieldSlot.end() || !sit->second.count(field))
            return { "", EmitRes::VALUE };
        std::string ty = structFieldType[cls][field];
        return { "(" + emitExprRaw(objExpr).code + ").f" + std::to_string(sit->second.at(field)),
                 kindOf(ty) };
    }
    // 已知类字段：编译期固定偏移直接访问（无字符串键、无 EkoMap 查找）
    EmitRes directField(const std::string& objCode, const std::string& cls,
                        const std::string& field) const {
        if (cls.empty()) return { "", EmitRes::VALUE };
        auto sit = classFieldSlot.find(cls);
        if (sit == classFieldSlot.end() || !sit->second.count(field))
            return { "", EmitRes::VALUE };
        std::string ty = classFieldType.at(cls).at(field);
        std::string code = "static_cast<EkoObj_" + cls + "*>(" + objCode
                           + ".objPtr.get())->f" + std::to_string(sit->second.at(field));
        auto wit = weakFields.find(cls);
        if (wit != weakFields.end() && wit->second.count(field))
            return { "([&]() -> EkoValue { auto __w = " + code +
                     ".lock(); return __w ? EkoValue::instance(__w) : EkoValue::nil_(); }())",
                     EmitRes::VALUE };
        return { code, kindOf(ty) };
    }
    std::string weakFieldAssign(const std::string& obj, const std::string& cls,
                                const std::string& field, const EmitRes& rhs) const {
        return "static_cast<EkoObj_" + cls + "*>(" + obj + ".objPtr.get())->f" +
               std::to_string(classFieldSlot.at(cls).at(field)) + " = (" + wrapVal(rhs) + ").objPtr";
    }

    // 收集局部标注变量；标注为类名的变量统一走虚表，避免推导静态绑定破坏多态
    static void collectAnnotVars(const ast::Stmt* s, std::map<std::string, std::string>& out,
                                 std::set<std::string>& own) {
        if (!s) return;
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s)) {
            if (!v->typeAnnotation.empty()) out[v->name] = v->typeAnnotation;
            if (v->isOwn) own.insert(v->name);
        } else if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
            for (auto& st : b->statements) collectAnnotVars(st.get(), out, own);
        } else if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            collectAnnotVars(i->thenBranch.get(), out, own);
            collectAnnotVars(i->elseBranch.get(), out, own);
        } else if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) {
            collectAnnotVars(w->body.get(), out, own);
        } else if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
            collectAnnotVars(f->initializer.get(), out, own);
            collectAnnotVars(f->body.get(), out, own);
        }
    }
    void applyAnnotGuard() {
        // 标注即强制类型表：覆盖编译期推导；类名标注统一走虚表以保住多态
        for (const auto& kv : annotVars) {
            varTypes.erase(kv.first);
            numVars.erase(kv.first);
            arrVars.erase(kv.first);
            mapVars.erase(kv.first);
            varClass.erase(kv.first);
        }
    }
    void seedAnnotVars(const std::vector<ast::Stmt*>& stmts) {
        annotVars.clear(); ownVars.clear();
        for (auto* s : stmts) collectAnnotVars(s, annotVars, ownVars);
        applyAnnotGuard();
    }
    void seedAnnotVars(const std::vector<std::unique_ptr<ast::Stmt>>& stmts) {
        annotVars.clear(); ownVars.clear();
        for (auto& s : stmts) collectAnnotVars(s.get(), annotVars, ownVars);
        applyAnnotGuard();
    }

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
                    std::string bf = owner + "_" + method, df = cls + "_" + method;
                    const auto& bp = sigParams[bf];
                    const auto& dp = sigParams[df];
                    for (size_t i = 0; i < bp.size() && i < dp.size(); ++i)
                        if (!bp[i].empty() && !dp[i].empty() && bp[i] != dp[i])
                            return "override method '" + cls + "." + method + "' parameter type mismatch";
                    if (!sigReturn[bf].empty() && !sigReturn[df].empty() &&
                        sigReturn[bf] != sigReturn[df])
                        return "override method '" + cls + "." + method + "' return type mismatch";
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
            // 按继承链展开字段，同名沿用基类槽位（对齐 VM 的 map 覆盖语义）
            std::vector<std::pair<std::string, std::string>> fields;
            std::map<std::string, int> slot;
            for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                for (const auto& f : classDeclFields[*it]) {
                    auto sit = slot.find(f.first);
                    if (sit != slot.end()) fields[sit->second].second = f.second;
                    else { slot[f.first] = (int)fields.size(); fields.push_back(f); }
                    if (weakFields[*it].count(f.first)) weakFields[cls].insert(f.first);
                    else weakFields[cls].erase(f.first);
                }
            }
            classFields[cls] = fields;
            classFieldSlot[cls] = slot;
            for (const auto& f : fields) classFieldType[cls][f.first] = f.second;
        }
        int cid = 0;
        for (const auto& cls : classNames) classIds[cls] = cid++;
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

    std::string paramsCpp(const ast::FuncStmt& f, bool withSelf) {
        bool explicitSelf = !f.params.empty() && f.params[0] == "self";
        std::string ps = (withSelf && !explicitSelf) ? "EkoValue self" : "";
        for (size_t i = 0; i < f.params.size(); ++i) {
            if (i || !ps.empty()) ps += ", ";
            std::string ty = (i < f.paramTypes.size() && !f.paramTypes[i].empty())
                             ? nativeType(f.paramTypes[i]) : "EkoValue";
            if (i < f.paramIsOwn.size() && f.paramIsOwn[i] &&
                i < f.paramTypes.size() && !f.paramTypes[i].empty()) {
                auto ct = eko_layout::parseContainer(f.paramTypes[i]);
                if (ct.valid && ct.kind == "List")
                    ty = "EkoList<" + nativeType(ct.elem) + ", false>";
            }
            bool isConst = i < f.paramIsConst.size() && f.paramIsConst[i];
            bool isMut = i < f.paramIsMut.size() && f.paramIsMut[i];
            bool nonScalar = ty != "double" && ty != "bool";
            bool byRef = nonScalar && (isConst || isMut);
            ps += (isConst && byRef ? "const " : "") + ty + (byRef ? "&" : "") + " " + f.params[i];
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

    // ── 索引优化：静态容器下标统一生成 + CSE + BCE ─────────────────────
    static bool isPureIndexExpr(const ast::Expr* e) {
        if (!e) return false;
        if (dynamic_cast<const ast::LiteralExpr*>(e) ||
            dynamic_cast<const ast::VariableExpr*>(e)) return true;
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return isPureIndexExpr(u->operand.get());
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e))
            return isPureIndexExpr(b->left.get()) && isPureIndexExpr(b->right.get());
        return false;
    }

    static const ast::VariableExpr* asVarExpr(const ast::Expr* e) {
        return dynamic_cast<const ast::VariableExpr*>(e);
    }

    // 尝试把 IndexExpr 编译为静态容器下标；成功返回 true 并填 out。
    // 所有静态容器读下标（变量 / struct 字段容器）都经由此处，保证 CSE 与 BCE 一致。
    bool tryStaticIndex(const ast::IndexExpr& idx, StaticIdxInfo& out) {
        eko_layout::ContainerType c;
        std::string objCode, objName;
        if (auto* mem = dynamic_cast<const ast::MemberExpr*>(idx.object.get())) {
            std::string cls = classOfExpr(mem->object.get());
            if (structNames.count(cls)) {
                auto fit = structFieldType[cls].find(mem->member);
                if (fit == structFieldType[cls].end()) return false;
                c = eko_layout::parseContainer(fit->second);
                if (!c.valid) return false;
                objCode = directStructField(*mem->object, cls, mem->member).code;
                objName.clear(); // 成员容器不做 BCE（别名分析保守）
            }
        } else if (auto* ov = asVarExpr(idx.object.get())) {
            objName = (ov->name == "this") ? "self" : ov->name;
            auto ait = annotVars.find(objName);
            if (ait == annotVars.end()) return false;
            c = eko_layout::parseContainer(ait->second);
            if (!c.valid) return false;
            objCode = objName;
        }
        if (!c.valid) return false;

        std::string i = vecIdxExpr(idx.index.get());
        out.kind = kindOf(c.elem);
        out.elemTy = c.elem;
        out.objName = objName;
        out.key.clear();

        // 循环归纳变量范围证明：0 <= i < N 已由循环头保证，消除冗余检查
        bool bce = false;
        if (loopInd) {
            if (auto* iv = asVarExpr(idx.index.get())) {
                std::string ivName = (iv->name == "this") ? "self" : iv->name;
                if (ivName == loopInd->var) {
                    if (c.kind == "Array" && loopInd->constBound == c.length) bce = true;
                    if (c.kind == "List" && !loopInd->lenObj.empty() &&
                        loopInd->lenObj == objName) bce = true;
                }
            }
        }
        if (bce) {
            out.code = objCode + (c.kind == "Array" ? ".data[(size_t)" : ".ptr.get()[(size_t)")
                       + i + "]";
            if (isPureIndexExpr(idx.index.get())) out.key = objCode + "#" + i;
            return true;
        }

        if (c.kind == "Array") {
            if (auto* li = dynamic_cast<const ast::LiteralExpr*>(idx.index.get()))
                if (li->type == ast::LiteralExpr::Type::INT) {
                    int k = std::stoi(li->value);
                    if (k >= 0 && k < c.length) {
                        out.code = objCode + ".data[" + std::to_string(k) + "]";
                        return true;
                    }
                }
            out.code = "((long long)" + i + " >= 0 && (long long)" + i + " < " +
                       std::to_string(c.length) + " ? " + objCode + ".data[(size_t)" + i +
                       "] : " + scalarDefault(c.elem) + ")";
        } else {
            out.code = "((long long)" + i + " >= 0 && (long long)" + i + " < (long long)" +
                       objCode + ".len ? " + objCode + ".ptr.get()[(size_t)" + i +
                       "] : " + scalarDefault(c.elem) + ")";
        }
        if (isPureIndexExpr(idx.index.get())) out.key = objCode + "#" + i;
        return true;
    }

    // 收集写目标子树中出现的下标 key：这些 key 禁止参与 CSE（避免把写目标替成 const 副本）
    void collectWriteTargetKeys(const ast::Expr* e, std::set<std::string>& blocked) {
        if (!e) return;
        if (auto* ix = dynamic_cast<const ast::IndexExpr*>(e)) {
            StaticIdxInfo info;
            if (tryStaticIndex(*ix, info) && !info.key.empty()) blocked.insert(info.key);
            collectWriteTargetKeys(ix->object.get(), blocked);
            collectWriteTargetKeys(ix->index.get(), blocked);
            return;
        }
        if (auto* m = dynamic_cast<const ast::MemberExpr*>(e)) {
            collectWriteTargetKeys(m->object.get(), blocked); return;
        }
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e)) {
            collectWriteTargetKeys(u->operand.get(), blocked); return;
        }
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e)) {
            collectWriteTargetKeys(b->left.get(), blocked);
            collectWriteTargetKeys(b->right.get(), blocked); return;
        }
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e)) {
            collectWriteTargetKeys(a->target.get(), blocked);
            collectWriteTargetKeys(a->value.get(), blocked); return;
        }
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            for (auto& arg : c->arguments) collectWriteTargetKeys(arg.get(), blocked);
            return;
        }
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e)) {
            collectWriteTargetKeys(t->thenE.get(), blocked);
            collectWriteTargetKeys(t->elseE.get(), blocked); return;
        }
        if (auto* li = dynamic_cast<const ast::ListExpr*>(e)) {
            for (auto& el : li->elements) collectWriteTargetKeys(el.get(), blocked);
            return;
        }
        if (auto* mp = dynamic_cast<const ast::MapExpr*>(e)) {
            for (auto& kv : mp->entries) {
                collectWriteTargetKeys(kv.first.get(), blocked);
                collectWriteTargetKeys(kv.second.get(), blocked);
            }
        }
    }

    void scanCseExpr(const ast::Expr* e,
                     std::map<std::string, std::pair<int, StaticIdxInfo>>& found,
                     std::set<std::string>& blocked, bool inTarget) {
        if (!e) return;
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e)) {
            collectWriteTargetKeys(a->target.get(), blocked);
            scanCseExpr(a->target.get(), found, blocked, true);
            scanCseExpr(a->value.get(), found, blocked, false);
            return;
        }
        if (auto* ix = dynamic_cast<const ast::IndexExpr*>(e)) {
            if (!inTarget) {
                StaticIdxInfo info;
                if (tryStaticIndex(*ix, info) && !info.key.empty() && !blocked.count(info.key)) {
                    auto& slot = found[info.key];
                    slot.first++;
                    slot.second = info;
                }
            }
            scanCseExpr(ix->object.get(), found, blocked, inTarget);
            scanCseExpr(ix->index.get(), found, blocked, inTarget);
            return;
        }
        if (auto* m = dynamic_cast<const ast::MemberExpr*>(e)) {
            scanCseExpr(m->object.get(), found, blocked, inTarget); return;
        }
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e)) {
            scanCseExpr(u->operand.get(), found, blocked, inTarget); return;
        }
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e)) {
            scanCseExpr(b->left.get(), found, blocked, inTarget);
            scanCseExpr(b->right.get(), found, blocked, inTarget); return;
        }
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            scanCseExpr(c->callee.get(), found, blocked, inTarget);
            for (auto& arg : c->arguments) scanCseExpr(arg.get(), found, blocked, inTarget);
            return;
        }
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e)) {
            scanCseExpr(t->cond.get(), found, blocked, inTarget);
            scanCseExpr(t->thenE.get(), found, blocked, inTarget);
            scanCseExpr(t->elseE.get(), found, blocked, inTarget); return;
        }
        if (auto* li = dynamic_cast<const ast::ListExpr*>(e)) {
            for (auto& el : li->elements) scanCseExpr(el.get(), found, blocked, inTarget);
            return;
        }
        if (auto* mp = dynamic_cast<const ast::MapExpr*>(e)) {
            for (auto& kv : mp->entries) {
                scanCseExpr(kv.first.get(), found, blocked, inTarget);
                scanCseExpr(kv.second.get(), found, blocked, inTarget);
            }
        }
    }

    // 单次表达式求值作用域：把出现 >=2 次的纯读下标提升为 const 临时变量
    struct CseScope {
        NativeBackend& nb;
        std::map<std::string, std::string> saved;
        CseScope(NativeBackend& backend, const ast::Expr* e, int ind, std::string& preamble)
            : nb(backend), saved(backend.idxCse) {
            nb.idxCse.clear();
            std::map<std::string, std::pair<int, StaticIdxInfo>> found;
            std::set<std::string> blocked;
            nb.scanCseExpr(e, found, blocked, false);
            std::ostringstream o;
            for (auto& kv : found) {
                if (kv.second.first < 2 || blocked.count(kv.first)) continue;
                std::string var = "__cse" + std::to_string(++nb.cseCounter);
                o << I(ind) << "const " << nb.nativeType(kv.second.second.elemTy) << " " << var
                  << " = " << kv.second.second.code << ";\n";
                nb.idxCse[kv.first] = var;
            }
            preamble = o.str();
        }
        ~CseScope() { nb.idxCse = saved; }
    };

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
                return { (l->value == "true" ? "true" : "false"), EmitRes::BOOL };
            if (l->type == ast::LiteralExpr::Type::STRING)
                return { "EkoValue::string_(\"" + escape(l->value) + "\")", EmitRes::VALUE };
            return { "EkoValue::nil_()", EmitRes::VALUE }; // NONE
        }
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(&e)) {
            std::string name = (v->name == "this") ? "self" : v->name;
            auto ait = annotVars.find(name);
            if (ait != annotVars.end()) {
                auto k = kindOf(ait->second);
                if (k != EmitRes::VALUE) return { name, k };
            }
            if (numVars.count(name)) return { name, EmitRes::NUM };
            return { name, EmitRes::VALUE };
        }
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(&e)) {
            EmitRes op = emitExprRaw(*u->operand);
            if (u->op == "-") {
                if (op.kind == EmitRes::NUM) return { "(-" + op.code + ")", EmitRes::NUM };
                return { "eko_neg(" + wrapVal(op) + ")", EmitRes::VALUE };
            }
            if (op.kind == EmitRes::BOOL) return { "(!" + op.code + ")", EmitRes::BOOL };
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
            std::string code = emitAssign(*a);
            if (auto* v = dynamic_cast<const ast::VariableExpr*>(a->target.get())) {
                auto ait = annotVars.find(v->name);
                if (ait != annotVars.end()) return { toValue(ait->second, "(" + code + ")"), EmitRes::VALUE };
                if (numVars.count(v->name)) return { "EkoValue::number(" + code + ")", EmitRes::VALUE };
            }
            return { code, EmitRes::VALUE };
        }
        if (auto* c = dynamic_cast<const ast::CallExpr*>(&e)) {
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                if (genericFuncs.count(ve->name) && !c->arguments.empty()) {
                    auto types = inferGenericBindings(*c, genericFuncs[ve->name], genericHints);
                    auto it = genericMonoName.find(ve->name + "|" + joinTypes(types));
                    if (it != genericMonoName.end()) {
                        const std::string& fn = it->second;
                        std::string args;
                        for (size_t i = 0; i < c->arguments.size(); ++i) {
                            if (i) args += ", ";
                            args += argFor(fn, i, *c->arguments[i]);
                        }
                        return { fn + "(" + args + ")", kindFor(fn) };
                    }
                }
                if (ve->name == "move" && c->arguments.size() == 1)
                    return { "std::move(" + emitExprRaw(*c->arguments[0]).code + ")", EmitRes::VALUE };
                if (structNames.count(ve->name))
                    return { eko_layout::structCppName(ve->name) + "{}", EmitRes::VALUE };
                std::string gbase = ve->name.substr(0, ve->name.find('<'));
                if (genericStructTemplates.count(gbase)) {
                    std::string instName = ve->name;
                    if (instName == gbase) {
                        // 无显式实参时，从已标注变量/类型提示中查找该模板的实例
                        for (const auto& kv : annotVars) {
                            if (kv.second.find(gbase + "<") == std::string::npos) continue;
                            auto sp = splitTemplate(kv.second);
                            for (const auto& a : sp.second)
                                if (a.find(gbase + "<") == 0) { instName = a; break; }
                            if (instName != gbase) break;
                        }
                        if (instName == gbase) {
                            for (const auto& kv : genericHints) {
                                if (kv.second.find(gbase + "<") == std::string::npos) continue;
                                auto sp = splitTemplate(kv.second);
                                for (const auto& a : sp.second)
                                    if (a.find(gbase + "<") == 0) { instName = a; break; }
                                if (instName != gbase) break;
                            }
                        }
                    }
                    if (structInstances.count(instName))
                        return { eko_layout::structCppName(instName) + "{}", EmitRes::VALUE };
                }
                if (classNames.count(ve->name))
                    return { "eko_new_" + ve->name + "()", EmitRes::VALUE };
                // 静态容器的 len / append 原生直连（Array 长度编译期常量折叠）
                if ((ve->name == "len" && c->arguments.size() == 1) ||
                    (ve->name == "append" && c->arguments.size() == 2)) {
                    const ast::Expr* first = c->arguments[0].get();
                    bool movedSrc = false;
                    if (auto* mc = dynamic_cast<const ast::CallExpr*>(first)) {
                        if (auto* mv = dynamic_cast<const ast::VariableExpr*>(mc->callee.get()))
                            if (mv->name == "move" && mc->arguments.size() == 1) {
                                first = mc->arguments[0].get();
                                movedSrc = true;
                            }
                    }
                    if (auto* ov = dynamic_cast<const ast::VariableExpr*>(first)) {
                        std::string obj = (ov->name == "this") ? "self" : ov->name;
                        std::string src = movedSrc ? "std::move(" + obj + ")" : obj;
                        auto ait = annotVars.find(obj);
                        if (ait != annotVars.end()) {
                            auto ct = eko_layout::parseContainer(ait->second);
                            if (ct.valid) {
                                if (ve->name == "len")
                                    return { ct.kind == "Array" ? std::to_string(ct.length) + ".0"
                                                                : obj + ".len", EmitRes::NUM };
                                if (ct.kind == "List") {
                                    bool owned = movedSrc || ownVars.count(obj) > 0;
                                    std::string rt = owned ? ownedListType(ait->second)
                                                           : eko_layout::nativeType(ait->second);
                                    return { "([&]() { " + rt + " __r = " + src + "; __r.push("
                                             + scalarToNative(ct.elem, emitExprRaw(*c->arguments[1]))
                                             + "); return __r; }())", EmitRes::VALUE };
                                }
                            }
                        }
                    }
                }
            } else if (auto* me = dynamic_cast<const ast::MemberExpr*>(c->callee.get())) {
                std::string objCls = classOfExpr(me->object.get());
                if (structNames.count(objCls) && structMethods[objCls].count(me->member)) {
                    std::string fn = structMethodName(objCls, me->member);
                    std::string sargs;
                    for (size_t i = 0; i < c->arguments.size(); ++i) {
                        if (i) sargs += ", ";
                        sargs += argFor(fn, i, *c->arguments[i]);
                    }
                    return { fn + "(" + emitExprRaw(*me->object).code +
                             (sargs.empty() ? "" : ", " + sargs) + ")", kindFor(fn) };
                }
                std::string args;
                for (size_t i = 0; i < c->arguments.size(); ++i) {
                    if (i) args += ", ";
                    args += emitExprVal(*c->arguments[i]);
                }
                // 编译期已知具体类且非 self（避免破坏多态）→ 静态绑定，跳过槽位分发
                if (auto* ov = dynamic_cast<const ast::VariableExpr*>(me->object.get())) {
                    std::string objName = (ov->name == "this") ? "self" : ov->name;
                    auto vit = varTypes.find(objName);
                    if (objName != "self" && vit != varTypes.end() && vit->second.k == VarType::CLASS) {
                        std::string owner = resolveMethod(vit->second.cls, me->member);
                        if (!owner.empty()) {
                            std::string fn = owner + "_" + me->member;
                            std::string sargs;
                            for (size_t i = 0; i < c->arguments.size(); ++i) {
                                if (i) sargs += ", ";
                                sargs += argFor(fn, i, *c->arguments[i]);
                            }
                            std::string code = fn + "(" + objName
                                               + (sargs.empty() ? "" : ", " + sargs) + ")";
                            return { code, kindFor(fn) };
                        }
                    }
                }
                std::string vec = args.empty() ? "{}" : "{" + args + "}";
                auto sit = methodSlots.find(me->member);
                int slot = sit == methodSlots.end() ? -1 : sit->second;
                return { "eko_invoke_slot(" + emitExprVal(*me->object) + ", "
                         + std::to_string(slot) + ", " + vec + ")", EmitRes::VALUE };
            }
            std::string callee;
            EmitRes::Kind resKind = EmitRes::VALUE;
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                std::string name = ve->name;
                if (name == "print")      callee = "eko_println";
                else if (name == "input") callee = "eko_input";
                else if (name == "len")   { callee = "eko_len"; resKind = EmitRes::NUM; }
                else if (name == "append") callee = "eko_append";
                else if (name == "split") callee = "eko_split";
                else if (name == "has")   callee = "eko_has";
                else if (name == "string") callee = "eko_to_string_val";
                else if (name == "bool")  callee = "eko_to_bool";
                else if (name == "int")   { callee = "eko_to_num_int"; resKind = EmitRes::NUM; }
                else if (name == "float64") { callee = "eko_to_num_float"; resKind = EmitRes::NUM; }
                else                      callee = cppFuncName(name); // 用户函数
            } else {
                callee = emitExprVal(*c->callee);
            }
            std::string cname = callee;
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get()))
                cname = ve->name;
            std::string args;
            for (size_t i = 0; i < c->arguments.size(); ++i) {
                if (i) args += ", ";
                args += argFor(cname, i, *c->arguments[i]);
            }
            if (c->arguments.empty() && (callee == "eko_to_num_int" || callee == "eko_to_num_float"))
                args = "EkoValue::nil_()";
            std::string code = callee + "(" + args + ")";
            if (resKind == EmitRes::NUM && callee == "eko_len") code += ".num";
            auto rit = sigReturn.find(cname);
            if (rit != sigReturn.end() && !rit->second.empty()) resKind = kindOf(rit->second);
            return { code, resKind };
        }
        if (auto* idx = dynamic_cast<const ast::IndexExpr*>(&e)) {
            StaticIdxInfo sinfo;
            if (tryStaticIndex(*idx, sinfo)) {
                if (!sinfo.key.empty()) {
                    auto cit = idxCse.find(sinfo.key);
                    if (cit != idxCse.end()) return { cit->second, sinfo.kind };
                }
                return { sinfo.code, sinfo.kind };
            }
            if (auto* ov = asVarExpr(idx->object.get())) {
                std::string obj = (ov->name == "this") ? "self" : ov->name;
                auto vit = varTypes.find(obj);
                if (vit != varTypes.end() && vit->second.k == VarType::ARR) {
                    std::string i = vecIdxExpr(idx->index.get());
                    return { "((long long)" + i + " >= 0 && (long long)" + i + " < (long long)"
                             + obj + ".vecPtr->items.size() ? " + obj + ".vecPtr->items[(size_t)" + i
                             + "] : EkoValue::nil_())", EmitRes::VALUE };
                }
                std::string cls = knownClassOf(obj);
                if (!cls.empty()) {
                    if (auto* li = dynamic_cast<const ast::LiteralExpr*>(idx->index.get()))
                        if (li->type == ast::LiteralExpr::Type::STRING) {
                            EmitRes f = directField(obj, cls, li->value);
                            if (!f.code.empty()) return f;
                        }
                    return { "EkoValue::nil_()", EmitRes::VALUE };
                }
                if (vit != varTypes.end() && vit->second.k == VarType::MAP)
                    return { mapFindExpr(obj, mapKeyExpr(idx->index.get())), EmitRes::VALUE };
            }
            return { "eko_index(" + emitExprVal(*idx->object) + ", " + emitExprVal(*idx->index) + ")", EmitRes::VALUE };
        }
        if (auto* mem = dynamic_cast<const ast::MemberExpr*>(&e)) {
            std::string objCls = classOfExpr(mem->object.get());
            if (structNames.count(objCls)) {
                EmitRes sf = directStructField(*mem->object, objCls, mem->member);
                if (!sf.code.empty()) return sf;
            }
            if (auto* ov = dynamic_cast<const ast::VariableExpr*>(mem->object.get())) {
                std::string obj = (ov->name == "this") ? "self" : ov->name;
                EmitRes f = directField(obj, knownClassOf(obj), mem->member);
                if (!f.code.empty()) return f;
                auto vit = varTypes.find(obj);
                if (vit != varTypes.end() && vit->second.k == VarType::MAP)
                    return { mapFindExpr(obj, "\"" + escape(mem->member) + "\""), EmitRes::VALUE };
            } else {
                std::string cls = classOfExpr(mem->object.get());
                if (!cls.empty()) {
                    EmitRes f = directField(emitExprVal(*mem->object), cls, mem->member);
                    if (!f.code.empty()) return f;
                }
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
            std::string name = (v->name == "this") ? "self" : v->name;
            auto ait = annotVars.find(name);
            if (ait != annotVars.end()) {
                if (eko_layout::parseContainer(ait->second).valid)
                    return name + " = " + toNativeExpr(ait->second, *a.value,
                                                       ownVars.count(name) > 0);
                return name + " = " + toNative(ait->second, rhs);
            }
            if (numVars.count(name)) {
                if (rhs.kind == EmitRes::NUM) return name + " = " + rhs.code;
                return name + " = eko_to_num_float(" + wrapVal(rhs) + ")";
            }
            return name + " = " + wrapVal(rhs);
        }
        if (auto* idx = dynamic_cast<const ast::IndexExpr*>(a.target.get())) {
            if (auto* ov = dynamic_cast<const ast::VariableExpr*>(idx->object.get())) {
                std::string obj = (ov->name == "this") ? "self" : ov->name;
                auto ait = annotVars.find(obj);
                if (ait != annotVars.end() && eko_layout::parseContainer(ait->second).valid) {
                    auto c = eko_layout::parseContainer(ait->second);
                    std::string i = vecIdxExpr(idx->index.get());
                    std::string sv = scalarToNative(c.elem, rhs);
                    std::string cond = "(long long)" + i + " >= 0 && (long long)" + i + " < ";
                    std::string loc;
                    if (c.kind == "Array") {
                        if (auto* li = dynamic_cast<const ast::LiteralExpr*>(idx->index.get()))
                            if (li->type == ast::LiteralExpr::Type::INT) {
                                int k = std::stoi(li->value);
                                if (k >= 0 && k < c.length)
                                    return obj + ".data[" + std::to_string(k) + "] = " + sv;
                            }
                        cond += std::to_string(c.length);
                        loc = obj + ".data[(size_t)" + i + "]";
                    } else {
                        cond += "(long long)" + obj + ".len";
                        loc = obj + ".ptr.get()[(size_t)" + i + "]";
                    }
                    return "([&]() { if (" + cond + ") " + loc + " = " + sv + "; }())";
                }
                std::string cls = knownClassOf(obj);
                if (!cls.empty()) {
                    if (auto* li = dynamic_cast<const ast::LiteralExpr*>(idx->index.get()))
                        if (li->type == ast::LiteralExpr::Type::STRING) {
                            EmitRes f = directField(obj, cls, li->value);
                            if (!f.code.empty()) {
                                if (weakFields[cls].count(li->value))
                                    return weakFieldAssign(obj, cls, li->value, rhs);
                                return f.code + " = " + toNative(classFieldType[cls][li->value], rhs);
                            }
                        }
                    return "(void)0";
                }
                auto vit = varTypes.find(obj);
                if (vit != varTypes.end() && vit->second.k == VarType::MAP)
                    return obj + ".mapPtr->items[" + mapKeyExpr(idx->index.get()) + "] = " + wrapVal(rhs);
            }
            return "eko_set(" + emitExprVal(*idx->object) + ", " + emitExprVal(*idx->index) + ", " + wrapVal(rhs) + ")";
        }
        if (auto* mem = dynamic_cast<const ast::MemberExpr*>(a.target.get())) {
            std::string objCls = classOfExpr(mem->object.get());
            if (structNames.count(objCls)) {
                if (auto* idx = dynamic_cast<const ast::IndexExpr*>(mem->object.get())) {
                    if (auto* ov = dynamic_cast<const ast::VariableExpr*>(idx->object.get())) {
                        std::string obj = (ov->name == "this") ? "self" : ov->name;
                        auto ait = annotVars.find(obj);
                        if (ait != annotVars.end()) {
                            auto c = eko_layout::parseContainer(ait->second);
                            if (c.valid && structNames.count(c.elem)) {
                                std::string i = vecIdxExpr(idx->index.get());
                                std::string cond = "(long long)" + i + " >= 0 && (long long)" + i +
                                                   (c.kind == "Array"
                                                    ? " < " + std::to_string(c.length)
                                                    : " < (long long)" + obj + ".len");
                                std::string loc = c.kind == "Array"
                                    ? obj + ".data[(size_t)" + i + "]"
                                    : obj + ".ptr.get()[(size_t)" + i + "]";
                                return "([&]() { if (" + cond + ") " + loc + ".f" +
                                       std::to_string(structFieldSlot[objCls][mem->member]) +
                                       " = " + toNative(structFieldType[objCls][mem->member], rhs) +
                                       "; }())";
                            }
                        }
                    }
                }
                EmitRes sf = directStructField(*mem->object, objCls, mem->member);
                if (!sf.code.empty()) {
                    bool owned = structFieldOwn[objCls].count(mem->member) > 0;
                    return sf.code + " = " + toNativeExpr(structFieldType[objCls][mem->member],
                                                          *a.value, owned);
                }
            }
            if (auto* ov = dynamic_cast<const ast::VariableExpr*>(mem->object.get())) {
                std::string obj = (ov->name == "this") ? "self" : ov->name;
                std::string cls = knownClassOf(obj);
                if (!cls.empty()) {
                    EmitRes f = directField(obj, cls, mem->member);
                    if (!f.code.empty()) {
                        if (weakFields[cls].count(mem->member))
                            return weakFieldAssign(obj, cls, mem->member, rhs);
                        return f.code + " = " + toNative(classFieldType[cls][mem->member], rhs);
                    }
                }
                auto vit = varTypes.find(obj);
                if (vit != varTypes.end() && vit->second.k == VarType::MAP)
                    return obj + ".mapPtr->items[\"" + escape(mem->member) + "\"] = " + wrapVal(rhs);
            }
            return "eko_set(" + emitExprVal(*mem->object) + ", EkoValue::string_(\"" + escape(mem->member) + "\"), " + wrapVal(rhs) + ")";
        }
        throw std::runtime_error("native backend: 仅支持对简单变量 / 索引 / 成员的赋值");
    }

    // 保守检查：循环体内不得改写归纳变量，也不得通过别名/传参改变 len(guardObj)
    static std::string cppVarName(const ast::VariableExpr* v) {
        return (v->name == "this") ? "self" : v->name;
    }
    bool exprWritesVar(const ast::Expr* e, const std::string& var) const {
        if (!e) return false;
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e)) return cppVarName(v) == var;
        if (auto* m = dynamic_cast<const ast::MemberExpr*>(e)) return exprWritesVar(m->object.get(), var);
        if (auto* ix = dynamic_cast<const ast::IndexExpr*>(e)) return exprWritesVar(ix->object.get(), var);
        return false;
    }
    bool loopExprSafe(const ast::Expr* e, const std::string& var,
                      const std::string& guardObj, bool allowGuardObj = false) const {
        if (!e) return true;
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e)) {
            std::string n = cppVarName(v);
            if (n == guardObj && !allowGuardObj) return false;
            return true;
        }
        if (auto* ix = dynamic_cast<const ast::IndexExpr*>(e))
            return loopExprSafe(ix->object.get(), var, guardObj, true) &&
                   loopExprSafe(ix->index.get(), var, guardObj, false);
        if (auto* m = dynamic_cast<const ast::MemberExpr*>(e))
            return loopExprSafe(m->object.get(), var, guardObj, true);
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return loopExprSafe(u->operand.get(), var, guardObj, allowGuardObj);
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e))
            return loopExprSafe(b->left.get(), var, guardObj, allowGuardObj) &&
                   loopExprSafe(b->right.get(), var, guardObj, allowGuardObj);
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e)) {
            if (exprWritesVar(a->target.get(), var)) return false;
            return loopExprSafe(a->target.get(), var, guardObj, false) &&
                   loopExprSafe(a->value.get(), var, guardObj, false);
        }
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            if (!loopExprSafe(c->callee.get(), var, guardObj, false)) return false;
            for (auto& arg : c->arguments)
                if (!loopExprSafe(arg.get(), var, guardObj, false)) return false;
            return true;
        }
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e))
            return loopExprSafe(t->cond.get(), var, guardObj, allowGuardObj) &&
                   loopExprSafe(t->thenE.get(), var, guardObj, allowGuardObj) &&
                   loopExprSafe(t->elseE.get(), var, guardObj, allowGuardObj);
        if (auto* li = dynamic_cast<const ast::ListExpr*>(e)) {
            for (auto& el : li->elements)
                if (!loopExprSafe(el.get(), var, guardObj, false)) return false;
            return true;
        }
        if (auto* mp = dynamic_cast<const ast::MapExpr*>(e)) {
            for (auto& kv : mp->entries)
                if (!loopExprSafe(kv.first.get(), var, guardObj, false) ||
                    !loopExprSafe(kv.second.get(), var, guardObj, false)) return false;
            return true;
        }
        return true;
    }
    bool loopStmtSafe(const ast::Stmt* s, const std::string& var,
                      const std::string& guardObj) const {
        if (!s) return true;
        if (dynamic_cast<const ast::FuncStmt*>(s)) return false; // 嵌套函数可能捕获并改写容器
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
            for (auto& st : b->statements)
                if (!loopStmtSafe(st.get(), var, guardObj)) return false;
            return true;
        }
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s))
            return loopExprSafe(v->initializer.get(), var, guardObj, false);
        if (auto* es = dynamic_cast<const ast::ExprStmt*>(s))
            return loopExprSafe(es->expression.get(), var, guardObj, false);
        if (auto* cs = dynamic_cast<const ast::ConsoleStmt*>(s)) {
            for (auto& a : cs->arguments)
                if (!loopExprSafe(a.get(), var, guardObj, false)) return false;
            return true;
        }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s))
            return loopExprSafe(i->condition.get(), var, guardObj, false) &&
                   loopStmtSafe(i->thenBranch.get(), var, guardObj) &&
                   loopStmtSafe(i->elseBranch.get(), var, guardObj);
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s))
            return loopExprSafe(w->condition.get(), var, guardObj, false) &&
                   loopStmtSafe(w->body.get(), var, guardObj);
        if (auto* f = dynamic_cast<const ast::ForStmt*>(s))
            return loopStmtSafe(f->initializer.get(), var, guardObj) &&
                   loopExprSafe(f->condition.get(), var, guardObj, false) &&
                   loopExprSafe(f->increment.get(), var, guardObj, false) &&
                   loopStmtSafe(f->body.get(), var, guardObj);
        if (auto* r = dynamic_cast<const ast::ReturnStmt*>(s))
            return loopExprSafe(r->value.get(), var, guardObj, false);
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            if (!loopExprSafe(sw->discriminant.get(), var, guardObj, false)) return false;
            for (auto& cl : sw->cases) {
                if (!loopExprSafe(cl.value.get(), var, guardObj, false)) return false;
                if (!loopStmtSafe(cl.body.get(), var, guardObj)) return false;
            }
            return true;
        }
        return true; // break / continue / import 等
    }

    // 识别 for (var i: int = 0; i < N; i = i + 1)，N 为常量或 len(xs)
    LoopInduction analyzeLoopInduction(const ast::ForStmt& f) const {
        LoopInduction none;
        auto* init = dynamic_cast<const ast::VarStmt*>(f.initializer.get());
        if (!init || init->isConst || !init->initializer) return none;
        auto* z = dynamic_cast<const ast::LiteralExpr*>(init->initializer.get());
        if (!z || z->type != ast::LiteralExpr::Type::INT || z->value != "0") return none;
        std::string var = (init->name == "this") ? "self" : init->name;
        auto ait = annotVars.find(var);
        if (ait != annotVars.end()) {
            std::string t = ait->second;
            if (t != "int" && t != "float" && t != "num") return none;
        } else if (!numVars.count(var)) return none;

        auto* cond = dynamic_cast<const ast::BinaryExpr*>(f.condition.get());
        if (!cond || cond->op != "<") return none;
        auto* lv = dynamic_cast<const ast::VariableExpr*>(cond->left.get());
        if (!lv || cppVarName(lv) != var) return none;
        LoopInduction info;
        info.var = var;
        if (auto* num = dynamic_cast<const ast::LiteralExpr*>(cond->right.get())) {
            if (num->type != ast::LiteralExpr::Type::INT) return none;
            info.constBound = std::stoll(num->value);
            if (info.constBound <= 0) return none;
        } else if (auto* call = dynamic_cast<const ast::CallExpr*>(cond->right.get())) {
            auto* cv = dynamic_cast<const ast::VariableExpr*>(call->callee.get());
            if (!cv || cv->name != "len" || call->arguments.size() != 1) return none;
            auto* ov = dynamic_cast<const ast::VariableExpr*>(call->arguments[0].get());
            if (!ov) return none;
            info.lenObj = cppVarName(ov);
        } else return none;

        auto* inc = dynamic_cast<const ast::AssignExpr*>(f.increment.get());
        if (!inc) return none;
        auto* iv = dynamic_cast<const ast::VariableExpr*>(inc->target.get());
        if (!iv || cppVarName(iv) != var) return none;
        auto* plus = dynamic_cast<const ast::BinaryExpr*>(inc->value.get());
        if (!plus || plus->op != "+") return none;
        auto* pv = dynamic_cast<const ast::VariableExpr*>(plus->left.get());
        auto* one = dynamic_cast<const ast::LiteralExpr*>(plus->right.get());
        if (!pv || cppVarName(pv) != var) return none;
        if (!one || one->type != ast::LiteralExpr::Type::INT || one->value != "1") return none;

        if (!loopStmtSafe(f.body.get(), var, info.lenObj)) return none;
        // increment 本身负责推进 i，只需确认它不触动 guardObj
        if (!loopExprSafe(f.increment.get(), "", info.lenObj, false)) return none;
        return info;
    }

    // ─────────────────── 语句生成 ───────────────────
    std::string emitStmt(const ast::Stmt& s, int ind) {
        std::string t = I(ind);
        if (dynamic_cast<const ast::ImportStmt*>(&s))
            return ""; // import 已由 preprocessImports 内联，生成期跳过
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
            std::string csePre;
            CseScope cse(*this, v->initializer.get(), ind, csePre);
            if (auto* initCall = v->initializer ? dynamic_cast<const ast::CallExpr*>(v->initializer.get()) : nullptr)
                if (auto* ve = dynamic_cast<const ast::VariableExpr*>(initCall->callee.get()))
                    if (classNames.count(ve->name)) varClass[v->name] = ve->name;
            if (auto* ve = v->initializer ? dynamic_cast<const ast::VariableExpr*>(v->initializer.get()) : nullptr) {
                auto it = varClass.find(ve->name);
                if (it != varClass.end()) varClass[v->name] = it->second;
            }
            auto ait = annotVars.find(v->name);
            if (ait != annotVars.end()) {
                const std::string& ty = ait->second;
                std::string cppTy = v->isOwn ? ownedListType(ty) : nativeType(ty);
                std::string init = v->initializer ? toNativeExpr(ty, *v->initializer, v->isOwn)
                                                  : (v->isOwn ? "{}" : defaultNative(ty));
                return t + csePre + cppTy + " " + v->name + " = " + init + ";\n";
            }
            if (numVars.count(v->name)) {
                if (v->initializer) {
                    EmitRes r = emitExprRaw(*v->initializer);
                    if (r.kind == EmitRes::NUM)
                        return t + csePre + "double " + v->name + " = " + r.code + ";\n";
                    return t + csePre + "double " + v->name + " = eko_to_num_float(" + wrapVal(r) + ");\n";
                }
                // 推断与实情不符的极少数情况：回退为 EkoValue
                return t + "EkoValue " + v->name + " = EkoValue::nil_();\n";
            }
            if (v->initializer)
                return t + csePre + "EkoValue " + v->name + " = " + wrapVal(emitExprRaw(*v->initializer)) + ";\n";
            return t + "EkoValue " + v->name + " = EkoValue::nil_();\n";
        }
        if (auto* es = dynamic_cast<const ast::ExprStmt*>(&s)) {
            std::string csePre;
            CseScope cse(*this, es->expression.get(), ind, csePre);
            if (auto* a = dynamic_cast<const ast::AssignExpr*>(es->expression.get()))
                return t + csePre + emitAssign(*a) + ";\n";
            // 语句位置 append(xs, v)：原地写回原 List（等价于 xs = append(xs, v)）
            if (auto* c = dynamic_cast<const ast::CallExpr*>(es->expression.get())) {
                if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                    if (ve->name == "append" && c->arguments.size() == 2) {
                        if (auto* ov = dynamic_cast<const ast::VariableExpr*>(c->arguments[0].get())) {
                            std::string obj = (ov->name == "this") ? "self" : ov->name;
                            auto ait = annotVars.find(obj);
                            if (ait != annotVars.end()) {
                                auto ct = eko_layout::parseContainer(ait->second);
                                if (ct.valid && ct.kind == "List")
                                    return t + csePre + obj + ".push("
                                           + scalarToNative(ct.elem,
                                                            emitExprRaw(*c->arguments[1]))
                                           + ");\n";
                            }
                        }
                    }
                }
            }
            return t + csePre + emitExprVal(*es->expression) + ";\n";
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
            std::string csePre, cond;
            { CseScope cse(*this, i->condition.get(), ind, csePre);
              cond = emitCond(*i->condition); }
            o << csePre << t << "if (" << cond << ") {\n";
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
            LoopInduction induction = analyzeLoopInduction(*f);
            const LoopInduction* savedInd = loopInd;
            loopInd = nullptr;
            std::string cond = f->condition ? emitCond(*f->condition) : "true";
            loopInd = induction.var.empty() ? nullptr : &induction;
            o << t << "while (" << cond << ") {\n";
            o << emitStmt(*f->body, ind + 1);
            if (f->increment) {
                if (auto* a = dynamic_cast<const ast::AssignExpr*>(f->increment.get()))
                    o << I(ind + 1) << emitAssign(*a) << ";\n";
                else
                    o << I(ind + 1) << emitExprVal(*f->increment) << ";\n";
            }
            o << t << "}\n";
            loopInd = savedInd;
            return o.str();
        }
        if (auto* r = dynamic_cast<const ast::ReturnStmt*>(&s)) {
            std::string csePre;
            CseScope cse(*this, r->value.get(), ind, csePre);
            if (r->value)
                return t + csePre + "return " + toNative(curReturnType, emitExprRaw(*r->value)) + ";\n";
            return t + "return " + defaultNative(curReturnType) + ";\n";
        }
        if (dynamic_cast<const ast::BreakStmt*>(&s))    return t + "break;\n";
        if (dynamic_cast<const ast::ContinueStmt*>(&s)) return t + "continue;\n";
        if (auto* nf = dynamic_cast<const ast::FuncStmt*>(&s)) {
            // 嵌套函数：生成捕获外层局部变量的 C++ lambda，对齐 VM 闭包语义
            localFuncs.insert(nf->name);
            auto savedAnnot = annotVars;
            auto savedOwn = ownVars;
            std::string savedRet = curReturnType;
            for (size_t i = 0; i < nf->params.size(); ++i) {
                if (i < nf->paramTypes.size() && !nf->paramTypes[i].empty())
                    annotVars[nf->params[i]] = substType(nf->paramTypes[i]);
                else annotVars.erase(nf->params[i]);
            }
            curReturnType = nf->returnType;
            std::ostringstream o;
            o << t << "auto " << nf->name << " = [&](" << paramsCpp(*nf, false)
              << ") -> " << nativeType(curReturnType) << " {\n";
            for (auto& st : nf->body->statements) o << emitStmt(*st, ind + 1);
            o << t << "    return " << defaultNative(curReturnType) << ";\n";
            o << t << "};\n";
            annotVars = savedAnnot;
            ownVars = savedOwn;
            curReturnType = savedRet;
            return o.str();
        }
        // 7.7 类定义：与 VM 对齐 —— 扁平化为“类名 + 方法函数”。
        // 方法以 "ClassName.method" 注册（首参 self 当作普通形参），类体内其它语句当普通语句处理。
        if (auto* c = dynamic_cast<const ast::ClassStmt*>(&s)) {
            if (c->isStruct) return "";
            // 方法已在全局阶段 emit（见 emitProgram），此处只 emit 类体内非方法语句
            std::ostringstream o;
            for (auto& st : c->body->statements) {
                if (dynamic_cast<const ast::FuncStmt*>(st.get())) continue;
                o << emitStmt(*st, ind);
            }
            return o.str();
        }
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(&s)) {
            std::string csePre, disc;
            { CseScope cse(*this, sw->discriminant.get(), ind, csePre);
              disc = emitExprVal(*sw->discriminant); }
            std::ostringstream o;
            o << csePre;
            bool first = true;
            std::string defBody;
            for (const auto& cl : sw->cases) {
                std::string body;
                for (auto& st : cl.body->statements) body += emitStmt(*st, ind + 1);
                if (!cl.value) { defBody = body; continue; }
                o << t << (first ? "if (" : "else if (") << "eko_truthy(eko_eq("
                  << disc << ", " << emitExprVal(*cl.value) << "))) {\n"
                  << body << t << "}\n";
                first = false;
            }
            if (!defBody.empty())
                o << t << (first ? "" : "else ") << "{\n" << defBody << t << "}\n";
            return o.str();
        }
        throw std::runtime_error("native backend: 不支持的语句类型");
    }

    std::string emitFuncDef(const ast::FuncStmt& f, const std::string* nameOverride = nullptr, bool isMethod = false) {
        auto savedAnnot = annotVars;
        auto savedOwn = ownVars;
        std::string savedRet = curReturnType;
        const LoopInduction* savedLoopInd = loopInd;
        loopInd = nullptr;
        std::string fname = nameOverride ? *nameOverride : f.name;
        auto rit = sigReturn.find(fname);
        curReturnType = (rit != sigReturn.end()) ? rit->second : f.returnType;
        for (size_t i = 0; i < f.params.size(); ++i) {
            if (i < f.paramTypes.size() && !f.paramTypes[i].empty())
                annotVars[f.params[i]] = substType(f.paramTypes[i]);
            else annotVars.erase(f.params[i]);
            if (i < f.paramIsOwn.size() && f.paramIsOwn[i]) ownVars.insert(f.params[i]);
            else ownVars.erase(f.params[i]);
        }
        std::ostringstream o;
        o << nativeType(curReturnType) << " " << cppFuncName(fname) << "("
          << paramsCpp(f, isMethod) << ") {\n";
        for (auto& st : f.body->statements) o << emitStmt(*st, 1);
        o << "    return " << defaultNative(curReturnType) << ";\n}\n\n";
        annotVars = savedAnnot;
        ownVars = savedOwn;
        curReturnType = savedRet;
        loopInd = savedLoopInd;
        return o.str();
    }
};

} // namespace backends
