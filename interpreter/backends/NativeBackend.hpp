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
#include <cstdlib>
#include <memory>
#include "compiler/Lexer.hpp"
#include "compiler/SemanticAnalyzer.hpp"
#include "core/GcOptions.hpp"   // isGcBuiltinModule：`import "gc"` 是内置策略模块
#include "parser/parser.hpp"
#include "ast/ast.hpp"
#include "backends/eko_runtime.h"

namespace backends {

class NativeBackend {
public:
    // 表达式生成的带类型标记结果：用于决定能否走数值特化路径
    //
    // kind == NUM 时 code 是一段**未装箱**的原生算术表达式，可直接进 C++
    // 运算。isInt 决定它的原生类型是 long long 还是 double —— 这是必需的，
    // 因为语言的除法语义依赖它：int/int 要向零截断，float 参与则不截断。
    struct EmitRes {
        std::string code;
        enum Kind { VALUE, NUM, BOOL } kind;
        bool isInt = false;   // 仅当 kind == NUM 时有意义
    };

    // 函数体（具名函数 / 嵌套 func / lambda）深度守卫：>0 表示当前在某个
    // 函数体内，`var x` 必须声明成局部量，不能写进同名全局。
    struct FuncDepthGuard {
        int& d;
        explicit FuncDepthGuard(int& x) : d(x) { ++d; }
        ~FuncDepthGuard() { --d; }
    };

    // 若 expr 是纯字符串字面量的拼接，返回折叠后的内容（out）并返回 true。
    // 把 `"ab" + "cd"` 在编译期折成 `"abcd"`：少一次 eko_add 与一次字面量
    // 分配（str 探针从 3 次分配/轮降到 1 次）。
    static bool foldStringConcat(const ast::Expr* e, std::string& out) {
        if (auto* l = dynamic_cast<const ast::LiteralExpr*>(e)) {
            if (l->type == ast::LiteralExpr::Type::STRING) { out = l->value; return true; }
            return false;
        }
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e)) {
            if (b->op != "+") return false;
            std::string a, c;
            if (!foldStringConcat(b->left.get(), a)) return false;
            if (!foldStringConcat(b->right.get(), c)) return false;
            out = a + c;
            return true;
        }
        return false;
    }

    // 入口：把 eko 源码转成 C++ 文件。成功返回 true，失败信息写入 err。
    //
    // srcDir 是被编译的 .eko 文件所在目录，用来解析 `import "m"`：
    // 先找 srcDir/m.eko，再找 srcDir/lib/m.eko（与 Interpreter::resolveModulePath
    // 的前两条规则一致）。为空时退回 CWD。
    static bool generate(const std::string& src, const std::string& cppPath,
                         std::string& err, const std::string& srcDir = "",
                         const std::string& srcFileName = "") {
        try {
            Lexer lex;
            auto toks = lex.tokenize(src);
            // 词法错误必须在进 parser **之前**拦下。
            //
            // 这里曾经完全没有这一步，ERROR token 被直接喂给
            // parser::Parser::parse，后果实测有两个，都很难看：
            //   1. 报错把「非法字符」的内容显示成从出错点到文件末尾的**全部
            //      源码**（因为未闭合字符串的 ERROR token 文本就是那一整段）。
            //   2. 更糟：parser 的错误恢复会**越界读**，ekoc 直接段错误退出。
            //      实测 `x := "no end` 在 native 后端 rc=3221225477
            //      （0xC0000005 访问违例），且错误信息里的行列号是
            //      `[1869438176:505]` 这种读越界得到的垃圾值。
            // 两端的词法错误现在由同一个 Lexer::describeErrorToken 描述，
            // 所以对同一段源码，VM 与 native 会给出同一句话。
            if (!toks.empty() && toks.back().kind == TokenKind::ERROR) {
                err = "词法错误: " + Lexer::describeErrorToken(toks.back());
                return false;
            }

            // ── 缺陷二（2026-10-03）：语义前置检查 ──
            //
            // 以前 native 只共用 Lexer，**不跑** SemanticAnalyzer：`break` /
            // `continue` 不在循环内、变量未声明这类**语言级**错误不会被拦下，
            // 而是被原样发射成非法 C++，交由 g++ 报
            //     error: break statement not within loop or switch
            // 后果有二：
            //   1. 本应带行:列的语言诊断降级成 C++ 编译器错误，用户看到的是
            //      .gen.cpp 的行号（与 .eko 源码没有可推导映射）；
            //   2. 差分工具 error_site() 从 stderr 抠不到 [行:列]，只能判
            //      「两侧都拒绝（不比对位置）」，丢掉了位置一致性这个信号。
            //
            // 选择方案 (a)：**复用 VM 的 SemanticAnalyzer**（同一份实现、
            // 同一批消息），保证同一段非法程序在两端由**同一个位置**、
            // **同一句话**拒绝。运行点与 VM 一致：词法之后、语法/发射之前
            //（语义分析只需要 token 流，本后端此时已有 toks）。
            //
            // 注意：source 已被 main.cpp 注入内建数学库前置，VM 分析的也是
            // 同一份文本，所以这里不会把 prelude 误判成「未声明」。
            {
                SemanticAnalyzer sa;
                if (!sa.analyze(toks)) {
                    const auto& es = sa.getErrors();
                    if (!es.empty()) {
                        err = "错误 [" + std::to_string(es.front().line) + ":" +
                              std::to_string(es.front().column) + "]: " +
                              es.front().message;
                    } else {
                        err = "语义错误（SemanticAnalyzer 报错但未给出细节）";
                    }
                    return false;
                }
            }

            bool hasErr = false;
            auto prog = parser::Parser::parse(toks, hasErr);
            if (hasErr) { err = "语法错误（parser 报 hadError）"; return false; }

            // ── 顶层语句位置检查（2026-10-05 补，见下面长注释）──
            if (!checkTopLevelStmtPosition(toks, err)) return false;

            // ── 块内语句位置检查（2026-10-06 补，见下面长注释）──
            if (!checkBareLiteralInStmts(toks, prog->statements, 0, err)) return false;

            NativeBackend nb;
            std::vector<ast::FuncStmt*> funcs;
            std::vector<ast::Stmt*>     topStmts;
            // 模块 AST 必须活到 emitFuncDef 全部跑完（下面只存裸指针），
            // 所以所有权集中在这一个 vector 里。
            std::vector<std::unique_ptr<ast::Program>> moduleAsts;
            // ── import 预处理 ──
            // native 产物是**单个** C++ TU，没有 VM 那套"模块跑在另一个 VM 里、
            // 再把导出注入主 VM"的机制。等价实现是：把模块的顶层函数提到本文件
            // 作用域，名字加模块前缀；模块顶层语句（var 初始化等副作用）内联到
            // main() 里 import 语句的位置。
            nb.srcDir = srcDir;
            nb.srcFile_ = srcFileName;
            if (!nb.loadImports(prog.get(), moduleAsts, err)) return false;
            // 源里自己声明了 func main() 时，把它改名成 eko_main：
            // 否则生成的 `EkoValue main()` 会与 C++ 入口 `int main()` 撞名，
            // 报 '::main' must return 'int' / redefinition of 'int main()'。
            // 语义仍对齐 VM —— 用户 main 照样在程序入口被调用一次。
            ast::FuncStmt* userMain = nullptr;
            for (auto& s : prog->statements) {
                if (auto* f = dynamic_cast<ast::FuncStmt*>(s.get())) {
                    if (f->name == "main") userMain = f;
                    funcs.push_back(f);
                } else {
                    topStmts.push_back(s.get());
                }
            }

            // ── 过程间签名推断（形参/返回去装箱）──
            // 必须在**前向声明与任何发射之前**：声明、定义、调用点三处
            // 必须用同一份签名，否则 g++ 报参数/返回值类型不符。
            nb.planFuncSigs(funcs, topStmts, nb.modules);

            // struct 字段表必须在**任何**发射之前登记完：函数体（emitFuncDef）
            // 和模块初始化都在后面，而它们的函数体里完全可能出现
            // `new(P)` / `P()`。晚一步登记，那些构造点就查不到类型名。
            nb.collectStructs(topStmts);
            // 顶层 func **不在** topStmts 里（上面分流时 func 进了 funcs），
            // 所以必须单独喂一遍。只喂 topStmts 时
            //     func makeLocal() { struct Made { v int } return Made() }
            // 里的 Made 查不到，g++ 报 'Made' was not declared in this scope。
            for (auto* f : funcs) nb.collectStructsIn(f);
            for (const auto& m : nb.modules) {
                nb.collectStructs(m.topStmts);
                for (auto* mf : m.funcs) nb.collectStructsIn(mf);
            }

            // ── M1 / G1：登记「本 TU 里真的发射了哪些顶层函数」────────────
            //
            // 必须在**任何**发射之前做完：`emitExprRaw` 的 VariableExpr 分支
            // 靠 isTopLevelFunc 决定发不发函数值，而 emitFuncDef 在上面那两圈
            // 循环里就已经开始发射函数体了 —— 晚一步登记，`var g = add` 落在
            // 第一个函数体里时会查不到 add，发出裸 C++ 名 `add`，g++ 报
            //     invalid conversion from 'EkoValue (*)(...)' to 'EkoValue'
            // 而这个错误信息对 eko 用户毫无指向性。
            //
            // 登记的是**源码名**（不带模块前缀）：模块体里写的是裸名 add，
            // 发射时由 vname() 加前缀变成 math__add，所以键必须是 add。
            // 两边都登记（带前缀与不带）会让模块体内的裸名查不到 —— currentAlias
            // 只在发射模块代码时才非空，登记期它是空的。
            //
            // main 的键也要登记成 `eko_main`：改名发生在发射期（emitFuncDef 的
            // nameOverride），但 isTopLevelFunc 查的是**源码名**，所以按源码名
            // `main` 登记、发射时靠 vname 拿不到改名 —— 见下面 VariableExpr
            // 分支里对 userMain 的单独处理。
            for (const auto& m : nb.modules) {
                for (auto* f : m.funcs) {
                    nb.registerTopFunc(f->name, f->params.size());
                    nb.registerTopFunc(m.prefix + f->name, f->params.size());
                }
            }
            for (auto* f : funcs) nb.registerTopFunc(f->name, f->params.size());
            nb.userMainName = userMain ? userMain->name : std::string();

            // 程序是否用到 eko 的 try / go：决定要不要保留 C++ 异常与线程运行时。
            // 两者都不用（绝大多数短程序）时，生成的 exe 不链接 libstdc++ /
            // libgcc / libwinpthread，启动从 ~6.5ms 降到 ~5.2ms（与纯 C 持平）。
            bool progHasTry = false, progHasGo = false;
            for (auto* f : funcs) { progHasTry |= stmtHasTry(f); progHasGo |= stmtHasGo(f); }
            for (auto* s : topStmts) { progHasTry |= stmtHasTry(s); progHasGo |= stmtHasGo(s); }
            for (const auto& m : nb.modules) {
                for (auto* f : m.funcs) { progHasTry |= stmtHasTry(f); progHasGo |= stmtHasGo(f); }
                for (auto* s : m.topStmts) { progHasTry |= stmtHasTry(s); progHasGo |= stmtHasGo(s); }
            }

            std::ostringstream o;
            // 这里**只能有一个 include**：g++ 的预编译头只在「包含点之前没有
            // 任何其它 include」时才生效（实测：先 include 五个标准头再 include
            // PCH 头，hello 编译从 1.47s 退回 3.27s，且 g++ 只在 -Winvalid-pch
            // 时才提示）。标准头已经进了变体头（pch/rt_*.h），所以这里不再重复。
            // 无 try → 致命错误直接 stderr + exit(1)（不链接异常运行时）；
            // 无 go  → print 不加锁、不建调度器（不链接线程运行时）。
            //
            // `__has_include` 兜底：发布包可以只带 `eko_runtime.h` 而**不带**
            // `pch/` 目录（老包、手工拷贝、或想自己换运行时的人）。那时退回旧的
            // 「宏 + 标准头 + eko_runtime.h」写法，只是慢（2.7s vs 1.2s），
            // 不会编译失败。实测这个 `#if` 不会让 PCH 失效（1.21s vs 1.24s）：
            // 它没有在包含点之前 include 任何东西、也没有改宏。
            const std::string pchName = std::string("rt_") + (progHasTry ? "exc" : "noexc")
                                        + (progHasGo ? "_go" : "_nogo");
            o << "#if __has_include(\"pch/" << pchName << ".h\")\n"
                 "#include \"pch/" << pchName << ".h\"\n"
                 "#else\n";
            if (!progHasTry) o << "#define EKO_NO_EXCEPTIONS 1\n";
            if (!progHasGo)  o << "#define EKO_NO_THREADS 1\n";
            o << "#include <string>\n"
                 "#include <vector>\n"
                 "#include <map>\n"
                 "#include <memory>\n"
                 "#include <cmath>\n"
                 "#include \"eko_runtime.h\"\n"
                 "#endif\n\n";

            // 模块函数前向声明。放在最前面：模块之间可以互相调用，
            // 也可能被导入方的函数调用，单靠定义顺序排不开。
            for (const auto& m : nb.modules) {
                for (auto* f : m.funcs) {
                    auto sigIt = nb.funcSigs_.find(m.prefix + f->name);
                    const FuncSig* sig = sigIt != nb.funcSigs_.end() ? &sigIt->second : nullptr;
                    o << (sig ? cppKind(sig->ret) : "EkoValue") << " " << m.prefix << f->name << "(";
                    for (size_t i = 0; i < f->params.size(); ++i) {
                        if (i) o << ", ";
                        o << (sig ? cppKind(sig->params[i]) : "EkoValue") << " " << f->params[i];
                    }
                    o << ");\n";
                }
            }
            // 前向声明，支持函数互相递归调用
            for (auto* f : funcs) {
                // 与函数定义保持同一套改名规则，否则这里会声明出 EkoValue main();
                auto sigIt = nb.funcSigs_.find(f->name);
                auto cppIt = nb.funcCpp_.find(f);
                const FuncSig* sig = (sigIt != nb.funcSigs_.end() &&
                                      cppIt != nb.funcCpp_.end() &&
                                      cppIt->second == f->name) ? &sigIt->second : nullptr;
                o << (sig ? cppKind(sig->ret) : "EkoValue") << " "
                  << (f == userMain ? std::string("eko_main") : f->name) << "(";
                for (size_t i = 0; i < f->params.size(); ++i) {
                    if (i) o << ", ";
                    o << (sig ? cppKind(sig->params[i]) : "EkoValue") << " " << f->params[i];
                }
                o << ");\n";
            }
            // 类方法前向声明（与 VM 对齐：方法以 ClassName_method 注册为全局函数）
            // 外加**零参构造器** ClassName()：`class C { }` 之后 `C()` 要能造出
            // 一个带 `__type: "C"` 的实例，否则 class 只是个空壳。
            // 以前 class 在 native 侧什么也不产生，`C()` 直接是未声明标识符。
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    o << "EkoValue " << c->name << "();\n";
                    for (auto& st : c->body->statements) {
                        if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                            o << "EkoValue " << (c->name + "_" + m->name) << "(";
                            for (size_t i = 0; i < m->params.size(); ++i) { if (i) o << ", "; o << "EkoValue " << m->params[i]; }
                            o << ");\n";
                        }
                    }
                }
            }
            o << "\n";

            // 顶层 var 必须是**文件作用域**的全局量，函数体才能引用。
            // 以前它们被声明成 main 的局部变量，于是任何「顶层定义常量 +
            // 函数里用它」的写法都生成不出可编译的 C++（test_astar 里的
            // W / H / grid 全是这样），报 'H' was not declared in this scope。
            // 统一声明为 EkoValue：跨函数可见性优先于数值特化，代价是
            // 顶层数值变量走装箱路径。
            std::set<std::string> globals;
            for (auto* s : topStmts) {
                if (auto* v = dynamic_cast<ast::VarStmt*>(s)) {
                    globals.insert(v->name);
                } else if (auto* sv = dynamic_cast<ast::ShortVarDeclStmt*>(s)) {
                    // 顶层 `arr := [10,20]` 引入的名字同样是全局量。
                    // 漏掉的话 for-range 里的赋值会生成 `v = __v;` 而 v 未声明。
                    globals.insert(sv->names.begin(), sv->names.end());
                } else if (auto* es = dynamic_cast<ast::ExprStmt*>(s)) {
                    // 顶层**裸赋值** `x = 44`（既没 var 也没 :=）引入的名字
                    // 同样是全局量：VM 的 prescanGlobals 明确把 `NAME =` 记进
                    // globalNames_，所以它是个可被函数体引用的全局。
                    //
                    // 漏掉的话生成的是 `EkoValue readBare() { return bv; }` 而
                    // 文件作用域没有 bv，g++ 报
                    //     'bv' was not declared in this scope; did you mean 'sv'?
                    // 只提了赋值目标，所以顶层自己那次赋值和 main 里那次都会编不过。
                    if (auto* asg = dynamic_cast<ast::AssignExpr*>(es->expression.get()))
                        if (auto* v = dynamic_cast<ast::VariableExpr*>(asg->target.get()))
                            globals.insert(v->name);
                }
            }
            // 计算「可安全特化为裸数值的顶层全局」：从未出现在任何函数 /
            // lambda 体内的全局。它们只被顶层脚本使用，函数层不碰，所以把
            // 声明/使用改成 long long/double 不会与任何函数的 EkoValue 冲突。
            {
                std::set<std::string> funcRefs;
                static const std::set<std::string> pre = {
                    "abs", "min", "max", "clamp", "sign", "floor", "ceil", "trunc", "round"};
                for (size_t i = 0; i < toks.size(); ++i) {
                    if (toks[i].kind != TokenKind::FUNC) continue;
                    size_t nm = i + 1;
                    if (nm < toks.size() && toks[nm].kind == TokenKind::IDENTIFIER &&
                        pre.count(toks[nm].text)) {
                        continue;   // prelude 函数：局部量名不应误伤用户全局名
                    }
                    size_t k = nm;
                    while (k < toks.size() && toks[k].kind != TokenKind::LBRACE) ++k;
                    if (k >= toks.size()) continue;
                    int depth = 1;
                    for (++k; k < toks.size() && depth > 0; ++k) {
                        if (toks[k].kind == TokenKind::LBRACE) ++depth;
                        else if (toks[k].kind == TokenKind::RBRACE) --depth;
                        else if (toks[k].kind == TokenKind::IDENTIFIER)
                            funcRefs.insert(toks[k].text);
                    }
                }
                nb.specializedGlobals.clear();
                for (const auto& g : globals)
                    if (!funcRefs.count(g)) nb.specializedGlobals.insert(g);
            }
            nb.globals = globals;
            nb.keepSpecialized_ = true;
            if (!topStmts.empty()) nb.analyze(topStmts);
            nb.keepSpecialized_ = false;
            if (!globals.empty()) {
                o << "// 顶层全局量（对齐 VM 的全局表；可证明的数值全局走裸类型）\n";
                for (const auto& g : globals) {
                    if (nb.intVars.count(g))        o << "long long " << g << ";\n";
                    else if (nb.floatVars.count(g)) o << "double " << g << ";\n";
                    else                            o << "EkoValue " << g << ";\n";
                }
                o << "\n";
            }
            // 模块全局量同理，声明成带前缀的文件作用域 EkoValue。
            if (!nb.modules.empty()) {
                o << "// 模块全局量（import 展开，带模块前缀）\n";
                for (const auto& m : nb.modules)
                    for (const auto& a : m.varAliases) o << "EkoValue " << a << ";\n";
                o << "\n";
            }

            nb.globals = globals;   // 必须早于任何 analyze()，见 demoteGlobals 说明

            // 模块函数定义。currentAlias 让模块体里的裸名（add / PI）指向
            // 带前缀的 C++ 名；globals 临时并入模块的顶层量，使它们被降级为
            // 装箱路径 —— 它们的 C++ 声明就是 EkoValue。
            for (const auto& m : nb.modules) {
                auto savedAlias = nb.currentAlias;
                std::set<std::string> g = globals;
                g.insert(m.varNames.begin(), m.varNames.end());
                nb.currentAlias = m.alias;
                nb.globals = g;
                for (auto* f : m.funcs) {
                    std::string full = m.prefix + f->name;
                    nb.setParams(f->params, full);
                    nb.analyze(f->body->statements);
                    o << nb.emitFuncDef(*f, &full);
                }
                nb.currentAlias = savedAlias;
                nb.globals = globals;
            }

            for (auto* f : funcs) {
                nb.setParams(f->params, f->name);
                nb.analyze(f->body->statements);
                if (f == userMain) {
                    std::string renamed = "eko_main";
                    o << nb.emitFuncDef(*f, &renamed);
                } else {
                    o << nb.emitFuncDef(*f);
                }
            }
            // 类方法定义（提到 main 之外，避免 C++ 不允许在函数内定义函数）
            // 同一个循环里顺带生成零参构造器：本体就一句 eko_make_type。
            int classCount = 0;
            for (auto* s : topStmts) {
                if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                    ++classCount;
                    o << "EkoValue " << c->name << "() { return eko_make_type(\""
                      << escape(c->name) << "\"); }\n";
                    for (auto& st : c->body->statements) {
                        if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                            std::string fullName = c->name + "_" + m->name;
                            nb.setParams(m->params);
                            nb.analyze(m->body->statements);
                            o << nb.emitFuncDef(*m, &fullName);
                        }
                    }
                }
            }
            // 方法注册表：`Class::method -> 实现`，供 eko_method_call 运行期查。
            //
            // 必须在方法**定义**之后（lambda 里要调 C_M），在 main 之前
            // （main 开头就调它注册，晚于任何用户代码）。
            if (classCount > 0) {
                o << "\n// 方法分派表（对齐 VM 的 methodIndex_）\n";
                o << "static void __eko_register_methods() {\n";
                for (auto* s : topStmts) {
                    if (auto* c = dynamic_cast<ast::ClassStmt*>(s)) {
                        for (auto& st : c->body->statements) {
                            if (auto* m = dynamic_cast<ast::FuncStmt*>(st.get())) {
                                // 第一个形参是接收者，剩下的是显式实参。实参个数
                                // 在编译期已知，所以直接按下标取；越界给 nil
                                // （运行期 arity 检查交给 VM 侧，这里保持宽松）。
                                o << "    eko_register_method(\"" << escape(c->name)
                                  << "\", \"" << escape(m->name) << "\",\n"
                                  << "        [](const EkoValue& self, const std::vector<EkoValue>& a) -> EkoValue {\n"
                                  << "            return " << c->name << "_" << m->name << "(";
                                for (size_t i = 0; i < m->params.size(); ++i) {
                                    if (i) o << ", ";
                                    if (i == 0) o << "self";
                                    else o << "(a.size() > " << (i - 1) << " ? a[" << (i - 1) << "] : EkoValue())";
                                }
                                o << ");\n        });\n";
                            }
                        }
                    }
                }
                o << "}\n\n";
            }

            o << "int main() {\n";
            // 整个程序体裹进 try：运行期错误（比如 `x.M()` 找不到方法）通过
            // 抛异常上报。VM 那边是把错误打到 **stderr** 然后**正常退出**，
            // 不抛不终止；不接住的话 C++ 会 terminate，输出变成
            //     terminate called after throwing an instance of 'std::runtime_error'
            // 外加 abort 的非零退出码 —— 和 VM 完全对不上，差分测试直接炸。
            // 所以这里把异常转成同样的「stderr 一行 + 退出码 0」。
            if (progHasTry) o << "    try {\n";
            // 方法注册要先于**任何**用户代码（包括模块顶层初始化）：模块顶层
            // 里就可能 `C().M()`，那时表还没填就找不到方法了。
            if (classCount > 0) o << "    __eko_register_methods();\n";
            // 模块的顶层副作用先跑：VM 里模块是在 import 那一刻就跑完的
            // （loadModule 跑一个独立 VM），所以模块顶层语句必须排在导入方语句
            // 之前。modules 已是依赖序，被依赖者在前。
            // defer 栈声明必须排在**所有**顶层语句之前 —— 模块顶层语句排在
            // 本文件顶层语句之前，而模块顶层也可能有 defer，两者共用同一个
            // __ds（都是 main() 的函数级 defer 栈）。先扫一遍再决定要不要声明。
            bool anyTopDefer = bodyHasDefer(topStmts);
            for (const auto& m : nb.modules)
                if (bodyHasDefer(m.topStmts)) anyTopDefer = true;
            if (anyTopDefer) o << "    eko_defer_stack __ds;\n";
            // main 的 C++ 作用域栈：模块顶层与主程序顶层共用 main 的函数体作用域。
            nb.varScopes.clear();
            nb.varScopes.push_back({});
            for (const auto& m : nb.modules) {
                if (m.topStmts.empty()) continue;
                auto savedAlias = nb.currentAlias;
                std::set<std::string> g = globals;
                g.insert(m.varNames.begin(), m.varNames.end());
                nb.currentAlias = m.alias;
                nb.globals = g;
                nb.setParams({});
                nb.analyze(m.topStmts);
                o << "    // 模块 " << m.name << " 的顶层初始化\n";
                for (auto* s : m.topStmts) o << nb.emitStmt(*s, 1);
                nb.currentAlias = savedAlias;
                nb.globals = globals;
            }
            // 注意不自动调用 eko_main：VM 从不隐式执行 func main —— 实测
            // 源里只有 func main(){...} 时 VM 不输出任何东西，main 只能由
            // 源码显式调用。早先这里在入口补一次 eko_main()，导致 main 被
            // 多调一遍（test_sample 打印两次 10 而 VM 只打印一次）。
            nb.setParams({});
            nb.keepSpecialized_ = true;
            nb.analyze(topStmts);
            nb.keepSpecialized_ = false;
            for (auto* s : topStmts) o << nb.emitStmt(*s, 1);
            // `go` 起的是真线程（见 eko_runtime.h 的协程运行时）。main 返回
            // 之前必须 drain，否则进程会在协程跑到一半时退出，表现为「输出
            // 少一半」。对应 VM 侧的 waitAllDone()。
            o << "    eko_join_all();\n";
            if (progHasTry) {
            o << "    } catch (const EkoPanic& p) {\n";
            // 必须排在下面那个 catch(std::exception&) **之前**：EkoPanic 是它的
            // 基类，反了就永远走不到。单独一个分支是为了退出码 ——
            // panic 的正确退出码是 1（与 VM 的 main.cpp 错误分支一致）。
            //
            // ⚠ 这一段原来写着「而『方法找不到』那类运行期错误实测两端都是 0」。
            //   那句在 2026-10-06 **已经不成立**：那是 VM 与 native 共同的缺陷
            //   （诊断打了、退出码却是 0），两端都已修成 1。若留着这句，
            //   下一个人会拿它当「有意为之」的依据。
            // p.what() 自带 `错误 [0:0]: panic: ` 前缀，与 VM 逐字节相同。
            o << "        std::fprintf(stderr, \"错误 [%d:%d]: \", eko_cur_line(), eko_cur_col()); std::fputs(p.what(), stderr); std::fputc('\\n', stderr);\n";
            o << "        return 1;\n";
            o << "    } catch (const std::exception& ex) {\n";
            o << "        std::fprintf(stderr, \"错误 [%d:%d]: \", eko_cur_line(), eko_cur_col()); std::fputs(ex.what(), stderr); std::fputc('\\n', stderr);\n";
            // 2026-10-06：这一支原来只打诊断、然后掉到下面的 `return 0` ——
            // 与 VM 侧同一个缺陷（「诊断说了失败，退出码说成功」）。
            //
            // 实测（test/verify_errcode.py 第 1 层，VM 已修 / native 未修时
            // 恰好剩下这 5 条）：这 5 个形态 native rc 全是 0
            //   x := 5\nprint(x(1))       变量被调用
            //   x := nil\nprint(x())      nil 被调用
            //   x := 5\nprint(x.nope())   方法缺失（int / array / map 三种接收者）
            // ⇒ 脚本与 CI 会把失败当成功。
            //
            // 为什么必须两端一起改：上面那个 catch 的注释（原本写着
            // 「而『方法找不到』那类运行期错误实测两端都是 0」）说明这个
            // return 0 是**为了和 VM 对齐**才写的。VM 那边现在修成 1，
            // 这里不跟着改，两端就分歧了 —— 而差分测试的价值正在于两端一致。
            //
            // 为什么不按异常类型再细分：能走到这一支的都是 eko 运行期往上抛的
            // （eko_runtime.h 的 eko_call_value、eko_dispatch_method 等），
            // 而 std::bad_alloc 之类同样该以非 0 退出。
            // EkoPanic 在上面那个 catch 里已经先被摘走（基类必须在后）。
            o << "        return 1;\n";
            o << "    }\n";
            }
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
    // 一个被 import 的模块，展开进本 C++ TU 后的形态。
    struct LoadedModule {
        std::string name;                            // eko 里的模块名（math）
        std::string prefix;                          // C++ 名前缀（math__）
        std::string dir;                             // 模块文件所在目录（供其自身 import 解析）
        std::vector<ast::FuncStmt*> funcs;           // 顶层函数
        std::vector<ast::Stmt*> topStmts;            // 顶层非函数语句（var 初始化等副作用）
        std::vector<std::string> varNames;           // 顶层 var 的**源码名**
        std::vector<std::string> varAliases;         // 对应的 C++ 名（math__PI）
        // 发射该模块的函数体 / 初始化语句时要做的改名表
        std::map<std::string, std::string> alias;
    };
    std::string srcDir;                              // 被编译 .eko 所在目录，解析 import 用
    std::string srcFile_;                            // 被编译 .eko 的文件名，用于 #line 行列映射
    std::vector<LoadedModule> modules;               // 依赖序：被依赖者在前
    std::map<std::string, std::string> modulePrefix; // 模块名 → C++ 前缀
    std::map<std::string, std::string> currentAlias; // 源码名 → C++ 名（仅发射模块代码时非空）

    // `struct X { ... }` → X 的字段名（按声明顺序）。
    //
    // 实例化要按**声明顺序**往 map 里塞键，顺序不同则桶内链序不同，
    // print 的输出就与 VM 侧不一致（VM 侧按同一顺序发 OP_STRUCT_NEW）。
    std::map<std::string, std::vector<std::string>> structFields;

    // 登记一条语句里（含任意嵌套深度）出现过的 struct 声明。
    //
    // 必须**递归**，不能只看顶层：`struct` 允许出现在函数体、循环体、
    // if 分支里（VM 侧 parseStructDef 走到哪编到哪，那种位置同样可用）。
    // 只扫顶层时
    //     func makeLocal() { struct Made { v int }  return Made() }
    // 里的 `Made()` 会因为类型表里没有 Made 而漏到 `callee = name` 兜底，
    // 生成 `Made()` 交给 g++，报
    //     error: 'Made' was not declared in this scope
    // —— 一个和真正病因（类型表没登记）毫无关系的错误。
    //
    // 与 stmtHasFunc 的差别：那条链**故意不**进 FuncStmt 体（它要回答的
    // 是「这个体里有没有嵌套定义」）。这里必须进，因为函数体里声明的
    // struct 同样是可用类型。
    void collectStructsIn(const ast::Stmt* s) {
        if (!s) return;
        if (auto* st = dynamic_cast<const ast::StructStmt*>(s)) {
            auto& v = structFields[st->name];
            for (const auto& f : st->fields)
                if (std::find(v.begin(), v.end(), f.name) == v.end())
                    v.push_back(f.name);
            return;
        }
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
            for (auto& x : b->statements) collectStructsIn(x.get());
            return;
        }
        if (auto* f = dynamic_cast<const ast::FuncStmt*>(s)) {
            if (f->body) collectStructsIn(f->body.get());
            return;
        }
        if (auto* c = dynamic_cast<const ast::ClassStmt*>(s)) {
            if (c->body)
                for (auto& x : c->body->statements) collectStructsIn(x.get());
            return;
        }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            collectStructsIn(i->init.get());
            collectStructsIn(i->thenBranch.get());
            collectStructsIn(i->elseBranch.get());
            return;
        }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) {
            collectStructsIn(w->body.get());
            return;
        }
        if (auto* fo = dynamic_cast<const ast::ForStmt*>(s)) {
            collectStructsIn(fo->initializer.get());
            collectStructsIn(fo->body.get());
            return;
        }
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s)) {
            collectStructsIn(r->body.get());
            return;
        }
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
            collectStructsIn(t->tryBlock.get());
            collectStructsIn(t->catchBlock.get());
            return;
        }
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            for (auto& cs : sw->cases) collectStructsIn(cs.body.get());
            return;
        }
    }

    void collectStructs(const std::vector<ast::Stmt*>& stmts) {
        for (auto* s : stmts) collectStructsIn(s);
    }

    // 按声明字段造一个零值实例的表达式（IIFE，直接返回 EkoValue::map）。
    // `P()` / `new(P)` 都汇到这里，保证三种写法与 VM 逐节一致。
    std::string emitStructNew(const std::string& typeName) const {
        auto it = structFields.find(typeName);
        if (it == structFields.end())
            throw std::runtime_error("native backend: new(" + typeName +
                                     "): 未声明的 struct 类型");
        std::ostringstream o;
        o << "([&]() -> EkoValue { EkoMap* __m = new EkoMap(); ";
        for (const auto& f : it->second)
            o << "__m->set(\"" << escape(f) << "\", EkoValue::nil_()); ";
        o << "return EkoValue::map(__m); })()";
        return o.str();
    }

    // 源码里的变量名 → 生成的 C++ 标识符。模块顶层量在生成文件里是
    // math__PI 这种带前缀的名字，模块内部引用必须跟着改，否则 'PI' was not
    // declared in this scope。非模块代码时恒等。
    std::string vname(const std::string& n) const {
        auto it = currentAlias.find(n);
        return it == currentAlias.end() ? n : it->second;
    }

    // 名字当前是否已在某个 C++ 作用域里可见（形参 / 全局 / 任意外层作用域）。
    bool varVisible(const std::string& n) const {
        if (params.count(n) || globals.count(n)) return true;
        for (const auto& s : varScopes)
            if (s.count(n)) return true;
        return false;
    }
    // 在当前（最内层）C++ 作用域登记一次声明。
    void varDeclare(const std::string& n) {
        if (!varScopes.empty()) varScopes.back().insert(n);
    }

    // 按 Interpreter::resolveModulePath 的规则找模块文件（前两条：相对当前文件
    // 目录、其 lib/ 子目录；再退回 CWD 及其 lib/）。
    static std::string resolveModulePath(const std::string& baseDir, const std::string& mod) {
        static const char* subs[] = {"", "/lib/"};
        for (const char* sub : subs) {
            if (!baseDir.empty()) {
                std::string p = baseDir + sub + mod + ".eko";
                std::ifstream f(p);
                if (f) return p;
            }
        }
        for (const char* sub : subs) {
            std::string p = std::string(sub) + mod + ".eko";
            std::ifstream f(p);
            if (f) return p;
        }
        return "";
    }

    // 扫描 prog 里的 import（并递归模块自身的 import），把每个模块的顶层
    // 函数 / 全局量 / 初始化语句收进 modules。失败写 err 返回 false。
    bool loadImports(ast::Program* prog,
                     std::vector<std::unique_ptr<ast::Program>>& asts,
                     std::string& err) {
        for (auto& s : prog->statements) {
            auto* imp = dynamic_cast<ast::ImportStmt*>(s.get());
            if (!imp) continue;
            const std::string& mod = imp->module;
            if (modulePrefix.count(mod)) continue;    // 已加载
            // `import "gc"` 是**内置策略模块，不是源码文件**（core/GcOptions.hpp:197
            // GC_BUILTIN_MODULE）。VM 的 Interpreter::preprocessImports 对它走
            // applyGcImportToOptions() 只切内存策略、不注入任何符号。native 侧
            // 没有 EkoChan/GC 策略要切，但**必须认出来并跳过**，否则会去磁盘找
            // gc.eko（全仓库根本没有这个文件）并报「无法找到模块: gc.eko」，
            // 把一条合法的程序判死（实测 test_class_map.eko）。
            if (isGcBuiltinModule(mod)) continue;
            // 先占位再递归：模块 A import B、B import A 时避免无限递归
            modulePrefix[mod] = mod + "__";

            std::string path = resolveModulePath(srcDir, mod);
            if (path.empty()) {
                err = "无法找到模块: " + mod + ".eko";
                return false;
            }
            std::ifstream f(path, std::ios::binary);
            std::ostringstream ss; ss << f.rdbuf();
            std::string msrc = ss.str();
            if (msrc.empty()) { err = "模块文件为空: " + path; return false; }

            Lexer mlex;
            auto mtoks = mlex.tokenize(msrc);
            if (!mtoks.empty() && mtoks.back().kind == TokenKind::ERROR) {
                err = "模块词法错误 [" + mod + "]: " +
                      Lexer::describeErrorToken(mtoks.back());
                return false;
            }
            bool mErr = false;
            auto mprog = parser::Parser::parse(mtoks, mErr);
            if (mErr) { err = "模块语法错误: " + path; return false; }

            asts.push_back(std::move(mprog));       // 保持 AST 存活
            ast::Program* mp = asts.back().get();

            LoadedModule lm;
            lm.name  = mod;
            lm.prefix = modulePrefix[mod];
            auto lastSep = path.find_last_of("/\\");
            lm.dir = (lastSep != std::string::npos) ? path.substr(0, lastSep) : ".";

            std::string savedDir = srcDir;
            srcDir = lm.dir;
            bool ok = loadImports(mp, asts, err);
            srcDir = savedDir;
            if (!ok) return false;

            for (auto& ms : mp->statements) {
                if (auto* fn = dynamic_cast<ast::FuncStmt*>(ms.get())) {
                    lm.funcs.push_back(fn);
                    lm.alias[fn->name] = lm.prefix + fn->name;
                } else if (auto* vs = dynamic_cast<ast::VarStmt*>(ms.get())) {
                    lm.varNames.push_back(vs->name);
                    lm.varAliases.push_back(lm.prefix + vs->name);
                    lm.alias[vs->name] = lm.prefix + vs->name;
                    lm.topStmts.push_back(ms.get());
                } else if (dynamic_cast<ast::ExportStmt*>(ms.get()) ||
                           dynamic_cast<ast::ImportStmt*>(ms.get())) {
                    // export 是标记、import 已被递归处理，都不产生代码
                } else {
                    lm.topStmts.push_back(ms.get());
                }
            }
            modules.push_back(std::move(lm));
        }
        return true;
    }

    std::set<std::string> numVars;   // 可证明「永远是数值」的变量名
    // 可安全特化为裸数值的顶层全局（从未出现在任何函数 / lambda 体内）。
    // 它们只被顶层脚本使用，函数层不碰，所以声明/使用改成 long long/double
    // 不会与任何函数的 EkoValue 冲突。见 generate() 里的 funcRefs 计算。
    std::set<std::string> specializedGlobals;
    // 仅顶层 analyze() 时置 true：让可特化全局留在数值集合里；函数 analyze()
    // 必须为 false，否则函数内与全局同名的**局部量**会被误当成全局特化。
    bool keepSpecialized_ = false;
    std::set<std::string> intVars;   // 其中可证明「永远是 int」的（可走 long long 特化）
    std::set<std::string> floatVars; // 其中可证明「永远是 float」的（可走 double 特化）
    // 缺陷五（2026-10-03）：`:=` 名字的 C++ 作用域栈。
    //
    // 只用来把「同名再次 `:=`」发射成**赋值**而不是再次声明。动机：
    //   · eko 的块 `{ ... }` 在 native 里不产生 C++ 作用域（BlockStmt 只是
    //     把子语句平铺进当前函数体），而 VM 的槽位表也是整个函数一张平表
    //     —— 同名 `:=` 是写穿同一个槽（已知缺陷，见 nogc_scope_shadow_redeclare）。
    //     若 native 再发一次 `EkoValue x = ...`，g++ 直接报 redeclaration。
    //   · if/else/for/while 的**花括号**是真的 C++ 作用域，所以要 push/pop，
    //     否则 `if(c){v:=1} else {v:=2}` 的 else 会把 v 当已声明而发赋值。
    // 作用域里的名字只增不减（C++ 声明可见到作用域结束）。
    std::vector<std::set<std::string>> varScopes;
    int funcBodyDepth_ = 0;   // >0 表示在函数/lambda 体内（见 FuncDepthGuard）
    std::set<std::string> globals;   // 顶层 var：已声明为文件作用域的 EkoValue，
                                     // 这里只用来避免 main 里重复声明
    // 临时量名字的唯一序号。同一作用域里可以有多条多变量声明（每条都要一个
    // 中间量），名字必须逐条不同 —— 固定叫 __svmulti / __sv0 会在第二条那里
    // 生成 `EkoValue __svmulti = ...` 的重复定义，g++ 报 redeclaration。
    int tmpSeq = 0;
    std::string freshTmp(const char* stem) {
        return std::string("__") + stem + std::to_string(tmpSeq++);
    }
    // 当前函数的形参名。生成的 C++ 签名一律是 `EkoValue f(EkoValue a, ...)`，
    // 形参对 int/float 分析是不透明的，必须和 globals 一样被降级 ——
    // 否则 `func abs(x){ x = -x }` 里那条对 x 的赋值会让 collectDefs 把 x
    // 收进候选并判成 int，生成 `EkoValue x` 却按 `long long` 使用。
    std::set<std::string> params;
    // 当前正在发射的顶层函数体。闭包逃逸检查要扫它：nested func 只能用
    // lambda 的按引用捕获实现，一旦被 return / 传参 / 存进变量就会悬垂。
    const std::vector<std::unique_ptr<ast::Stmt>>* currentFuncBody = nullptr;
    // 数值但 int/float 不定的变量**不在**上面两集合里，一律装箱走 eko_*，
    // 因为静态上判不出该用 long long 还是 double，而选错就是静默的分歧。

    static std::string I(int n) { return std::string((size_t)n * 4, ' '); }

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

    // 把任意 EmitRes 包成"EkoValue 上下文可用"的表达式
    static std::string wrapVal(const EmitRes& r) {
        if (r.kind == EmitRes::NUM)  return std::string("EkoValue::") + (r.isInt ? "integer(" : "number(") + r.code + ")";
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
    // 一个表达式在给定 num 集合下是否一定是"数值类型"
    //
    // 重要：这里判定的标准必须与 emitExprRaw 实际能否产出未装箱的 NUM
    // **完全一致**，否则会出现「变量按 long long 用、却声明成 EkoValue」
    // 这种编译错误。以前这里对 len() 返回 true，但 codegen 里 len 映射到
    // eko_len(...) 返回 EkoValue（VALUE），于是 `hi = len(p) - 1` 里 hi 被
    // 声明成 EkoValue 却在 while 条件里被当 long long 比较，编译失败。
    // 所以这里不再对任何函数调用放行 —— emitExprRaw 对 CallExpr 一律返回
    // VALUE，分析就该一致。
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
        // 返回类型已特化为数值的函数调用，按数值表达式算（emitExprRaw 对
        // 这类调用返回 EmitRes::NUM，两边必须一致）。
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                auto it = retKindMap().find(ve->name);
                if (it != retKindMap().end()) return true;
            }
        }
        return false; // 其它函数调用：emitExprRaw 一律返回 VALUE
    }

    // ─────────────────── 局部 int / float 细粒度推断 ───────────────────
    // 为什么需要：在「int op int -> int，/ 向零截断」的规则下，仅仅知道
    // 「这是个数值」不足以决定能否走原生算术特化 —— 一个 `var a = 7` 若被
    // 当作 double 特化，`a / 2` 就会算成 3.5 而不是 3，与 VM 分歧。
    // 所以要把 numVars 再分成「可证明恒为 int」「可证明恒为 float」
    // 「数值但 int/float 不定」三档，前两档走未装箱的原生运算，第三档
    // 装箱调 eko_* 分派。第三档是正确性所迫，不是偷懒。
    static bool isIntExpr(const ast::Expr* e, const std::set<std::string>& ints,
                          const std::set<std::string>& floats) {
        if (!e) return false;
        if (auto* l = dynamic_cast<const ast::LiteralExpr*>(e)) {
            if (l->type == ast::LiteralExpr::Type::INT) return true;
            if (l->type == ast::LiteralExpr::Type::FLOAT) return false;
            return false;
        }
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return u->op == "-" && isIntExpr(u->operand.get(), ints, floats);
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e)) {
            // % 的结果在 VM 里恒为整数（op_mod_int 先把两侧向零截断再取模），
            // 但这里只在**两侧都可证明为 int** 时才敢断定：证明不了就装箱调
            // eko_mod，它同样返回整数，正确性不受影响，只是少了点特化。
            if (b->op == "%")
                return isIntExpr(b->left.get(), ints, floats) &&
                       isIntExpr(b->right.get(), ints, floats);
            static const std::set<std::string> arith = {"+","-","*","/"};
            if (arith.count(b->op))
                return isIntExpr(b->left.get(), ints, floats) &&
                       isIntExpr(b->right.get(), ints, floats);
            return false;
        }
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e))
            return ints.count(v->name) > 0;
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                auto it = retKindMap().find(ve->name);
                if (it != retKindMap().end()) return it->second == K_INT;
            }
        }
        return false; // 未特化的函数调用在 codegen 里装箱
    }

    static bool isFloatExpr(const ast::Expr* e, const std::set<std::string>& ints,
                            const std::set<std::string>& floats) {
        if (!e) return false;
        if (auto* l = dynamic_cast<const ast::LiteralExpr*>(e)) {
            if (l->type == ast::LiteralExpr::Type::FLOAT) return true;
            return false; // INT 字面量不是 float
        }
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return u->op == "-" && isFloatExpr(u->operand.get(), ints, floats);
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e)) {
            if (b->op == "%") return false; // 结果恒为整数
            static const std::set<std::string> arith = {"+","-","*","/"};
            if (arith.count(b->op))
                return isFloatExpr(b->left.get(), ints, floats) ||
                       isFloatExpr(b->right.get(), ints, floats);
            return false;
        }
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e))
            return floats.count(v->name) > 0;
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                auto it = retKindMap().find(ve->name);
                if (it != retKindMap().end()) return it->second == K_FLOAT;
            }
        }
        return false;
    }

    // 从 num 出发，反复剔除「存在一处赋值不是恒 int」/「不是恒 float」的变量
    static std::set<std::string> solveKind(
            const std::vector<std::pair<std::string, const ast::Expr*>>& defs,
            std::set<std::string> in,
            std::set<std::string> fl,
            bool wantInt) {
        bool changed = true;
        while (changed) {
            changed = false;
            for (auto& d : defs) {
                if (wantInt) {
                    if (in.count(d.first) && !isIntExpr(d.second, in, fl)) {
                        in.erase(d.first); changed = true;
                    }
                } else {
                    if (fl.count(d.first) && !isFloatExpr(d.second, in, fl)) {
                        fl.erase(d.first); changed = true;
                    }
                }
            }
        }
        return wantInt ? in : fl;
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
        } else if (auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
            // 缺陷三（2026-10-03）：`x := expr` 以前**完全不参与**数值类型推断。
            //
            // 深度原因：parser 把 `x := expr` 造的是 ShortVarDeclStmt（parser.hpp:510），
            // 而本函数过去只认 VarStmt / AssignExpr。于是变量名只能靠「后面某处对
            // 它赋值」被 collectDefs 捡到 —— `for k := n; k < 300; k = k+1` 里，
            // 唯一的定义来自增量 `k = k+1`，isIntExpr(k+1) 自洽成立，k 被推成 int；
            // 但**声明处**的初值 `n` 是形参（EkoValue），于是
            //     EkoValue k = n;
            //     for (; ((k) < (300LL)); k = ((k) + (1LL)))
            // 声明装箱、使用按 long long —— g++ 报 no match for 'operator<'
            // (operand types 'EkoValue' and 'long long int')。
            //
            // 修法：把短声明也登记成一个定义（单值多名字走同一表达式，与
            // emitShortVarDecl 的解构规则一致）。初值不是数值时（形参、调用、
            // 容器…）变量自然被 solveNum 剔除，声明与使用回到一致。
            for (size_t i = 0; i < sv->names.size(); ++i) {
                candidates.insert(sv->names[i]);
                const ast::Expr* val = nullptr;
                if (sv->values.size() == 1) val = sv->values[0].get();
                else if (i < sv->values.size()) val = sv->values[i].get();
                defs.push_back({sv->names[i], val});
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

    // 一次性算出三档分类，写进成员变量
    void analyze(const std::vector<std::pair<std::string, const ast::Expr*>>& defs,
                 const std::set<std::string>& candidatesIn) {
        // 关键顺序：全局量与形参必须在**不动点迭代之前**就从候选里剔掉。
        // 它们在生成的 C++ 里是 EkoValue，对 int/float 分析不透明。若先迭代、
        // 后降级，则 isIntExpr 会因为「全局量 i 是 int」把局部变量 x
        // （`x = i - 10000000`）也判成 int；等降级把 i 摘掉时 x 已经定型 ——
        // 声明走 EkoValue 分支、使用却按 long long 发射，生成
        // `EkoValue x = eko_sub(...); if ((x) < (0LL))`，直接编译失败。
        std::set<std::string> candidates = candidatesIn;
        for (const auto& g : globals) if (!(keepSpecialized_ && specializedGlobals.count(g))) candidates.erase(g);
        // 形参：被特化的留在候选里（并在下面按 kind 分到 int/float），
        // 其余形参在生成的 C++ 里是 EkoValue，必须从候选里剔掉。
        for (const auto& p : params) if (!currentParamKinds_.count(p)) candidates.erase(p);

        // 特化形参按 kind 预先从「另一个 kind 的候选集」里剔除，
        // 否则 `long long n` 会被 solveKind 当成候选 float 或反之。
        std::set<std::string> intCand = candidates, floatCand = candidates;
        for (const auto& kv : currentParamKinds_) {
            if (kv.second == K_INT) floatCand.erase(kv.first);
            else if (kv.second == K_FLOAT) intCand.erase(kv.first);
        }

        numVars = solveNum(defs, candidates);
        intVars = solveKind(defs, intCand, {}, true);
        floatVars = solveKind(defs, floatCand, {}, false);
        // 一个变量不能同时是 int 和 float（那种情况必然是推断不严谨），保守起见
        // 从 float 里剔除已在 int 中的。
        for (const auto& n : intVars) floatVars.erase(n);
        for (const auto& g : globals) if (!(keepSpecialized_ && specializedGlobals.count(g))) { intVars.erase(g); floatVars.erase(g); numVars.erase(g); }
        for (const auto& p : params) if (!currentParamKinds_.count(p)) { intVars.erase(p); floatVars.erase(p); numVars.erase(p); }
        // 特化形参是**类型事实**（签名已经这么发了），不受不动点影响，强制保留。
        for (const auto& kv : currentParamKinds_) {
            if (kv.second == K_INT) {
                intVars.insert(kv.first); numVars.insert(kv.first); floatVars.erase(kv.first);
            } else if (kv.second == K_FLOAT) {
                floatVars.insert(kv.first); numVars.insert(kv.first); intVars.erase(kv.first);
            }
        }
    }
    // 兼容旧调用点：没有形参信息时也要能跑
    void analyze(const std::vector<std::pair<std::string, const ast::Expr*>>& defs,
                 const std::set<std::string>& candidates, int) {
        analyze(defs, candidates);
    }
    void analyze(const std::vector<std::unique_ptr<ast::Stmt>>& stmts) {
        std::vector<std::pair<std::string, const ast::Expr*>> defs;
        std::set<std::string> candidates;
        for (const auto& s : stmts) collectDefs(s.get(), defs, candidates);
        analyze(defs, candidates);
    }
    void analyze(const std::vector<ast::Stmt*>& stmts) {
        std::vector<std::pair<std::string, const ast::Expr*>> defs;
        std::set<std::string> candidates;
        for (auto* s : stmts) collectDefs(s, defs, candidates);
        analyze(defs, candidates);
    }
    // 把已声明为 EkoValue 全局量的名字从数值特化集合里剔除。
    // 必须在**每个**函数的 analyze() 里都做：函数体里对顶层变量的赋值
    // （如 initSearch() 里的 `openN = 0`）会被 collectDefs 当成本函数的局部
    // 定义，若不剔除就会生成 `openN = 0LL;` —— 而 openN 在文件作用域是
    // EkoValue，赋 long long 编译不过。
    void demoteGlobals() {
        for (const auto& g : globals) {
            if (specializedGlobals.count(g)) continue;
            intVars.erase(g); floatVars.erase(g); numVars.erase(g);
        }
    }
    // ── 过程间签名特化：形参 / 返回去装箱 ─────────────────────────────
    //
    // 背景：`func fib(n) { ... }` 以前一律发成 `EkoValue fib(EkoValue n)`，
    // 每次比较/加减都走 `eko_lt` / `eko_add` 的 tag 分派（实测比等价的 C
    // 慢 2.4×）。这里在发射前做一次**程序级**的 kind 推断：凡所有调用点都
    // 传数值、且形参从未被赋非数值的函数，形参特化成 `long long` / `double`，
    // 返回类型同理。
    //
    // 判断标准是保守的：任何一处证明不了就退回全装箱（与 VM 逐字节一致）。
    enum { K_NONNUM = 0, K_INT = 1, K_FLOAT = 2 };
    static const char* cppKind(int k) {
        return k == K_INT ? "long long" : (k == K_FLOAT ? "double" : "EkoValue");
    }
    struct FuncSig {
        std::vector<int> params;   // 每个形参的 kind
        int ret = K_NONNUM;
        bool specialized = false;
    };
    std::map<std::string, FuncSig> funcSigs_;          // C++ 名 → 签名
    std::map<std::string, const ast::FuncStmt*> progFunc_;  // C++ 名 → 函数节点
    std::map<const ast::FuncStmt*, std::string> funcCpp_;   // 函数节点 → C++ 名
    // 每个函数体里声明的名字（形参 + var/:= /range 变量）。用来判断
    // `fib(...)` 里的 fib 是不是被同名局部量遮住。
    std::map<const ast::FuncStmt*, std::set<std::string>> localNames_;
    // 已特化返回 kind。isIntExpr / isFloatExpr / isNumExpr 要查它，才能把
    // `fib(n-1) + fib(n-2)` 这种调用当数值表达式。
    static std::map<std::string, int>& retKindMap() {
        static std::map<std::string, int> m;
        return m;
    }
    // 当前正在发射的函数的形参 kind / 返回 kind。analyze() 与 emit 都读它。
    std::map<std::string, int> currentParamKinds_;
    int currentRetKind_ = K_NONNUM;

    // 供 generate() 在每个函数分析前设置形参名。fname 非空时顺带挂上
    // 该函数已推断出的形参 kind（仅顶层函数；模块函数 / 类方法传空）。
    void setParams(const std::vector<std::string>& ps, const std::string& fname = "") {
        params.clear();
        params.insert(ps.begin(), ps.end());
        currentParamKinds_.clear();
        currentRetKind_ = K_NONNUM;
        auto it = funcSigs_.find(fname);
        if (it == funcSigs_.end() || !it->second.specialized) return;
        currentRetKind_ = it->second.ret;
        for (size_t i = 0; i < ps.size() && i < it->second.params.size(); ++i)
            if (it->second.params[i] != K_NONNUM)
                currentParamKinds_[ps[i]] = it->second.params[i];
    }

    // ── 签名推断（过程间）──────────────────────────────────────────
    //
    // 跑在**任何**发射之前（generate() 里、前向声明之前）。覆盖本 TU 里
    // 所有用户函数：顶层函数用源码名做 C++ 名，模块函数用 `模块前缀+名`
    // （math__add），类方法不参与。
    struct SigSite {
        const ast::FuncStmt* callee = nullptr;
        std::vector<const ast::Expr*> args;
        const ast::FuncStmt* caller = nullptr;
    };
    struct SigFn {
        std::vector<const ast::Expr*> returns;
        bool hasBareReturn = false;
        std::vector<std::pair<std::string, const ast::Expr*>> assigns;
        bool usable = true;
    };
    std::map<const ast::FuncStmt*, SigFn> sigFn_;
    std::vector<SigSite> sigSites_;
    // 函数节点 → 它所在单元的源码名→C++ 名 映射（模块体非空；顶层为 nullptr）。
    std::map<const ast::FuncStmt*, const std::map<std::string, std::string>*> funcAlias_;
    // 扫描期当前单元的重命名表（模块体非空）。scanExpr/scanStmt 递归很深，
    // 用成员比给每个递归点加参数干净。
    const std::map<std::string, std::string>* scanAlias_ = nullptr;

    // 把被调表达式解析成「本 TU 里真实的函数节点」。解析不到（内建、函数值、
    // 被局部量遮住、非本 TU 函数）返回 nullptr。
    const ast::FuncStmt* resolveCallee(const ast::Expr* callee, const ast::FuncStmt* ctx,
                                       const std::map<std::string, std::string>* alias) const {
        if (auto* ve = dynamic_cast<const ast::VariableExpr*>(callee)) {
            auto ln = localNames_.find(ctx);
            if (ctx && ln != localNames_.end() && ln->second.count(ve->name)) return nullptr;
            std::string cpp = ve->name;
            if (alias) { auto ai = alias->find(ve->name); if (ai != alias->end()) cpp = ai->second; }
            auto pf = progFunc_.find(cpp);
            return pf != progFunc_.end() ? pf->second : nullptr;
        }
        if (auto* me = dynamic_cast<const ast::MemberExpr*>(callee)) {
            if (auto* rv = dynamic_cast<const ast::VariableExpr*>(me->object.get())) {
                auto mp = modulePrefix.find(rv->name);
                if (mp != modulePrefix.end()) {
                    auto pf = progFunc_.find(mp->second + me->member);
                    if (pf != progFunc_.end()) return pf->second;
                }
            }
            return nullptr;
        }
        return nullptr;
    }
    const std::map<std::string, std::string>* aliasOf(const ast::FuncStmt* ctx) const {
        auto it = funcAlias_.find(ctx);
        return it != funcAlias_.end() ? it->second : nullptr;
    }

    // 函数体（不含嵌套函数体）里声明的全部名字。
    static void collectLocalNamesIn(const ast::Stmt* s, std::set<std::string>& out) {
        if (!s) return;
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s)) { out.insert(v->name); return; }
        if (auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
            out.insert(sv->names.begin(), sv->names.end()); return;
        }
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s)) {
            if (!r->keyVar.empty()) out.insert(r->keyVar);
            if (!r->valueVar.empty()) out.insert(r->valueVar);
            collectLocalNamesIn(r->body.get(), out);
            return;
        }
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
            for (auto& x : b->statements) collectLocalNamesIn(x.get(), out);
            return;
        }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            collectLocalNamesIn(i->init.get(), out);
            collectLocalNamesIn(i->thenBranch.get(), out);
            collectLocalNamesIn(i->elseBranch.get(), out);
            return;
        }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) { collectLocalNamesIn(w->body.get(), out); return; }
        if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
            collectLocalNamesIn(f->initializer.get(), out);
            collectLocalNamesIn(f->body.get(), out);
            return;
        }
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            for (auto& c : sw->cases) collectLocalNamesIn(c.body.get(), out);
            return;
        }
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
            collectLocalNamesIn(t->tryBlock.get(), out);
            collectLocalNamesIn(t->catchBlock.get(), out);
            return;
        }
        // FuncStmt（嵌套）/ ClassStmt：新作用域，不算本帧声明
    }

    // 语句是否**必然**返回。特化返回类型必须保证没有可达的「落空」路径，
    // 否则 VM 返回 nil、native 返回 0，两端分歧。
    static bool definitelyReturns(const ast::Stmt* s) {
        if (!s) return false;
        if (dynamic_cast<const ast::ReturnStmt*>(s)) return true;
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s))
            return !b->statements.empty() && definitelyReturns(b->statements.back().get());
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s))
            return i->thenBranch && i->elseBranch &&
                   definitelyReturns(i->thenBranch.get()) && definitelyReturns(i->elseBranch.get());
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            bool hasDefault = false;
            for (auto& c : sw->cases) {
                if (!c.value) hasDefault = true;
                if (!c.body || !definitelyReturns(c.body.get())) return false;
            }
            return hasDefault && !sw->cases.empty();
        }
        return false;
    }

    // 一个表达式在 ctx 这个函数上下文里的 kind。ctx 为空 = 顶层。
    int kindOf(const ast::Expr* e, const ast::FuncStmt* ctx) const {
        if (!e) return K_NONNUM;
        if (auto* l = dynamic_cast<const ast::LiteralExpr*>(e)) {
            if (l->type == ast::LiteralExpr::Type::INT) return K_INT;
            if (l->type == ast::LiteralExpr::Type::FLOAT) return K_FLOAT;
            return K_NONNUM;
        }
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return u->op == "-" ? kindOf(u->operand.get(), ctx) : K_NONNUM;
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e)) {
            static const std::set<std::string> arith = {"+","-","*","/"};
            if (b->op == "%") {
                int kl = kindOf(b->left.get(), ctx), kr = kindOf(b->right.get(), ctx);
                return (kl == K_INT && kr == K_INT) ? K_INT : K_NONNUM;
            }
            if (arith.count(b->op)) {
                int kl = kindOf(b->left.get(), ctx), kr = kindOf(b->right.get(), ctx);
                if (kl == K_NONNUM || kr == K_NONNUM) return K_NONNUM;
                if (kl == K_FLOAT || kr == K_FLOAT) return K_FLOAT;
                return K_INT;
            }
            return K_NONNUM;
        }
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e)) {
            int a = kindOf(t->thenE.get(), ctx), b = kindOf(t->elseE.get(), ctx);
            return (a == b) ? a : K_NONNUM;
        }
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e)) {
            if (!ctx) return K_NONNUM;   // 顶层全局量：保守
            auto ci = funcCpp_.find(ctx);
            if (ci == funcCpp_.end()) return K_NONNUM;
            // 被标成不可特化（被当值用 / 含闭包 / 被 go|defer 调）的函数，
            // 形参实际仍是 EkoValue，不能拿来当类型依据。
            auto sf = sigFn_.find(ctx);
            if (sf == sigFn_.end() || !sf->second.usable) return K_NONNUM;
            auto it = funcSigs_.find(ci->second);
            if (it == funcSigs_.end()) return K_NONNUM;
            for (size_t i = 0; i < ctx->params.size(); ++i)
                if (ctx->params[i] == v->name) return it->second.params[i];
            return K_NONNUM;   // 局部量：不做推断（保守，只损失机会）
        }
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            const ast::FuncStmt* target = resolveCallee(c->callee.get(), ctx, aliasOf(ctx));
            if (target) {
                auto ci = funcCpp_.find(target);
                if (ci != funcCpp_.end()) {
                    auto it = funcSigs_.find(ci->second);
                    if (it != funcSigs_.end() && it->second.specialized)
                        return it->second.ret;
                }
            }
            return K_NONNUM;
        }
        return K_NONNUM;
    }

    void syncRetKinds() {
        auto& m = retKindMap();
        m.clear();
        for (const auto& kv : funcSigs_)
            if (kv.second.specialized && kv.second.ret != K_NONNUM)
                m[kv.first] = kv.second.ret;
    }

    // 扫描：收集调用点 / return / 形参赋值，并标出「被当值用」等不可特化情形。
    void scanExpr(const ast::Expr* e, const ast::FuncStmt* ctx) {
        if (!e) return;
        if (dynamic_cast<const ast::LiteralExpr*>(e)) return;
        if (dynamic_cast<const ast::TypeExpr*>(e)) return;
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e)) {
            std::string cpp = v->name;
            if (scanAlias_) { auto ai = scanAlias_->find(v->name); if (ai != scanAlias_->end()) cpp = ai->second; }
            auto it = progFunc_.find(cpp);
            if (it != progFunc_.end()) {
                // 函数名出现在非被调位置 = 当值用 → 不能改签名（adapter 会类型不符）
                auto sf = sigFn_.find(it->second);
                if (sf != sigFn_.end()) sf->second.usable = false;
            }
            return;
        }
        if (auto* m = dynamic_cast<const ast::MemberExpr*>(e)) { scanExpr(m->object.get(), ctx); return; }
        if (auto* ix = dynamic_cast<const ast::IndexExpr*>(e)) { scanExpr(ix->object.get(), ctx); scanExpr(ix->index.get(), ctx); return; }
        if (auto* rc = dynamic_cast<const ast::RecvExpr*>(e)) { scanExpr(rc->channel.get(), ctx); return; }
        if (auto* mc = dynamic_cast<const ast::MakeChanExpr*>(e)) { scanExpr(mc->capacity.get(), ctx); return; }
        if (auto* sl = dynamic_cast<const ast::SliceExpr*>(e)) { scanExpr(sl->object.get(), ctx); scanExpr(sl->low.get(), ctx); scanExpr(sl->high.get(), ctx); return; }
        if (auto* id = dynamic_cast<const ast::IncDecrExpr*>(e)) { scanExpr(id->target.get(), ctx); return; }
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e)) { scanExpr(u->operand.get(), ctx); return; }
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e)) { scanExpr(b->left.get(), ctx); scanExpr(b->right.get(), ctx); return; }
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e)) {
            if (ctx) {
                auto sf = sigFn_.find(ctx);
                if (sf != sigFn_.end())
                    if (auto* tv = dynamic_cast<const ast::VariableExpr*>(a->target.get()))
                        sf->second.assigns.push_back({tv->name, a->value.get()});
            }
            scanExpr(a->target.get(), ctx);
            scanExpr(a->value.get(), ctx);
            return;
        }
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e)) { scanExpr(t->cond.get(), ctx); scanExpr(t->thenE.get(), ctx); scanExpr(t->elseE.get(), ctx); return; }
        if (auto* mp = dynamic_cast<const ast::MapExpr*>(e)) { for (auto& kv : mp->entries) { scanExpr(kv.first.get(), ctx); scanExpr(kv.second.get(), ctx); } return; }
        if (auto* ls = dynamic_cast<const ast::ListExpr*>(e)) { for (auto& el : ls->elements) scanExpr(el.get(), ctx); return; }
        if (auto* lam = dynamic_cast<const ast::LambdaExpr*>(e)) {
            // lambda 是 `[&]` 按引用捕获的另一个帧。外层函数一律不特化
            // （形参可能被捕获并按 EkoValue 写回），lambda 体内的调用照常扫，
            // 以便把它们算作「传 EkoValue 的调用点」。
            if (ctx) { auto sf = sigFn_.find(ctx); if (sf != sigFn_.end()) sf->second.usable = false; }
            if (lam->body) scanStmt(lam->body.get(), nullptr);
            return;
        }
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            const ast::FuncStmt* target = resolveCallee(c->callee.get(), ctx, scanAlias_);
            if (target) {
                auto sf = sigFn_.find(target);
                if (sf != sigFn_.end()) {
                    if (c->arguments.size() != target->params.size())
                        sf->second.usable = false;
                    else {
                        SigSite site;
                        site.callee = target;
                        site.caller = ctx;
                        for (auto& a : c->arguments) site.args.push_back(a.get());
                        sigSites_.push_back(std::move(site));
                    }
                }
            } else {
                // 被局部量遮住的同名变量不是对函数的调用，别把它当函数值
                // 标成「不可特化」。
                bool shadowedVar = false;
                if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                    auto ln = localNames_.find(ctx);
                    shadowedVar = ctx && ln != localNames_.end() && ln->second.count(ve->name);
                }
                if (!shadowedVar) scanExpr(c->callee.get(), ctx);
            }
            for (auto& a : c->arguments) scanExpr(a.get(), ctx);
            return;
        }
    }

    void scanStmt(const ast::Stmt* s, const ast::FuncStmt* ctx) {
        if (!s) return;
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) { for (auto& x : b->statements) scanStmt(x.get(), ctx); return; }
        if (auto* es = dynamic_cast<const ast::ExprStmt*>(s)) { scanExpr(es->expression.get(), ctx); return; }
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s)) { scanExpr(v->initializer.get(), ctx); return; }
        if (auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) { for (auto& e : sv->values) scanExpr(e.get(), ctx); return; }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) { scanStmt(i->init.get(), ctx); scanExpr(i->condition.get(), ctx); scanStmt(i->thenBranch.get(), ctx); scanStmt(i->elseBranch.get(), ctx); return; }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) { scanExpr(w->condition.get(), ctx); scanStmt(w->body.get(), ctx); return; }
        if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) { scanStmt(f->initializer.get(), ctx); scanExpr(f->condition.get(), ctx); scanExpr(f->increment.get(), ctx); scanStmt(f->body.get(), ctx); return; }
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s)) { scanExpr(r->collection.get(), ctx); scanStmt(r->body.get(), ctx); return; }
        if (auto* rs = dynamic_cast<const ast::ReturnStmt*>(s)) {
            if (ctx) {
                auto sf = sigFn_.find(ctx);
                if (sf != sigFn_.end()) {
                    if (!rs->value) sf->second.hasBareReturn = true;
                    else sf->second.returns.push_back(rs->value.get());
                }
            }
            scanExpr(rs->value.get(), ctx);
            return;
        }
        if (auto* g = dynamic_cast<const ast::GoStmt*>(s)) {
            // go 的实参在发射器里先落到 `EkoValue __goN` 临时量、再按 EkoValue
            // 直接拼调用（见 emitGoDeferCall），与特化签名不兼容 —— 被 go
            // 调用的函数保持装箱。
            if (auto* c = dynamic_cast<const ast::CallExpr*>(g->call.get()))
                if (auto* target = resolveCallee(c->callee.get(), ctx, scanAlias_))
                    { auto sf = sigFn_.find(target); if (sf != sigFn_.end()) sf->second.usable = false; }
            scanExpr(g->call.get(), ctx); return;
        }
        if (auto* d = dynamic_cast<const ast::DeferStmt*>(s)) {
            if (auto* c = dynamic_cast<const ast::CallExpr*>(d->call.get()))
                if (auto* target = resolveCallee(c->callee.get(), ctx, scanAlias_))
                    { auto sf = sigFn_.find(target); if (sf != sigFn_.end()) sf->second.usable = false; }
            scanExpr(d->call.get(), ctx); return;
        }
        if (auto* sn = dynamic_cast<const ast::SendStmt*>(s)) { scanExpr(sn->channel.get(), ctx); scanExpr(sn->value.get(), ctx); return; }
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) { scanExpr(sw->discriminant.get(), ctx); for (auto& c : sw->cases) { scanExpr(c.value.get(), ctx); scanStmt(c.body.get(), ctx); } return; }
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s)) { scanStmt(t->tryBlock.get(), ctx); scanStmt(t->catchBlock.get(), ctx); return; }
        if (auto* cs = dynamic_cast<const ast::ConsoleStmt*>(s)) { for (auto& a : cs->arguments) scanExpr(a.get(), ctx); return; }
        if (auto* fn = dynamic_cast<const ast::FuncStmt*>(s)) {
            // 嵌套函数：新帧，[&] 捕获外层形参 → 外层一律不特化。
            if (ctx) { auto sf = sigFn_.find(ctx); if (sf != sigFn_.end()) sf->second.usable = false; }
            scanStmt(fn->body.get(), fn);
            return;
        }
        if (auto* cl = dynamic_cast<const ast::ClassStmt*>(s)) {
            for (auto& x : cl->body->statements) scanStmt(x.get(), nullptr);  // 方法：ctx 不是 prog 函数
            return;
        }
        // StructStmt / Break / Continue / Import / Export：无子表达式
    }

    void planFuncSigs(const std::vector<ast::FuncStmt*>& funcs,
                      const std::vector<ast::Stmt*>& topStmts,
                      const std::vector<LoadedModule>& mods) {
        retKindMap().clear();
        funcSigs_.clear();
        progFunc_.clear();
        funcCpp_.clear();
        localNames_.clear();
        sigFn_.clear();
        sigSites_.clear();
        funcAlias_.clear();
        scanAlias_ = nullptr;
        // 前置数学库里的函数名和 C/C++ 标准库重名（abs/floor/ceil/round…）。
        // 特化成 `long long abs(long long)` 会与 <cstdlib> 里的 std::abs 冲突，
        // 所以这些函数保持装箱签名，不做特化。
        static const std::set<std::string> prelude = {
            "abs", "min", "max", "clamp", "sign", "floor", "ceil", "trunc", "round"};
        for (auto* f : funcs) {
            if (f->name == "main") continue;   // 定义时改名 eko_main，签名改动易漏
            if (prelude.count(f->name)) continue;
            progFunc_[f->name] = f;
            funcCpp_[f] = f->name;
            sigFn_[f].usable = true;
        }
        // 模块函数：C++ 名 = 前缀 + 源码名（math__add）。模块体内的裸名
        // 靠模块自己的 alias 表解析，所以键不能再用源码名。
        for (const auto& m : mods) {
            for (auto* f : m.funcs) {
                std::string cpp = m.prefix + f->name;
                progFunc_[cpp] = f;
                funcCpp_[f] = cpp;
                sigFn_[f].usable = true;
                funcAlias_[f] = &m.alias;
            }
        }
        // 所有函数体都要登记局部名、都要扫描调用点 —— 包括 main、前置函数
        // 与模块函数。漏扫 main 的后果实测过：main 里 createShape("circle")
        // 的字符串实参没被看见，形参停在乐观的 int，调用点 `.asInt()` 把
        // 字符串变成 0，switch 全部落到 default（test_factory）。
        for (auto* f : funcs) collectLocalNamesIn(f->body.get(), localNames_[f]);
        for (const auto& m : mods)
            for (auto* f : m.funcs) collectLocalNamesIn(f->body.get(), localNames_[f]);

        for (auto* f : funcs) scanStmt(f->body.get(), f);
        for (auto* s : topStmts) scanStmt(s, nullptr);
        for (const auto& m : mods) {
            scanAlias_ = &m.alias;
            for (auto* f : m.funcs) scanStmt(f->body.get(), f);
            for (auto* s : m.topStmts) scanStmt(s, nullptr);
        }
        scanAlias_ = nullptr;

        for (const auto& kv : funcCpp_) {
            const ast::FuncStmt* f = kv.first;
            FuncSig sig;
            sig.params.assign(f->params.size(), K_INT);
            sig.ret = sigFn_[f].hasBareReturn ? K_NONNUM : K_INT;
            sig.specialized = true;
            funcSigs_[kv.second] = sig;
        }
        bool changed = true;
        int guard = 0;
        std::set<std::string> called;
        for (const auto& s : sigSites_) called.insert(funcCpp_[s.callee]);
        while (changed && guard++ < 200) {
            changed = false;
            syncRetKinds();
            // 没有任何调用点的函数：形参类型无从证明（可能是死代码/入口），
            // 全部降级，避免乐观的 int 经形参传播到别的函数。
            for (auto& kv : funcSigs_) {
                if (!kv.second.specialized || called.count(kv.first)) continue;
                for (int& k : kv.second.params)
                    if (k != K_NONNUM) { k = K_NONNUM; changed = true; }
            }
            for (const auto& site : sigSites_) {
                auto it = funcSigs_.find(funcCpp_[site.callee]);
                if (it == funcSigs_.end() || !it->second.specialized) continue;
                FuncSig& sig = it->second;
                for (size_t i = 0; i < site.args.size() && i < sig.params.size(); ++i) {
                    int k = kindOf(site.args[i], site.caller);
                    if (k == sig.params[i]) continue;
                    // int 席位遇到 float → 提升为 float；其余不一致一律降级装箱。
                    if (sig.params[i] == K_INT && k == K_FLOAT) sig.params[i] = K_FLOAT;
                    else sig.params[i] = K_NONNUM;
                    changed = true;
                }
            }
            for (const auto& kv : sigFn_) {
                const ast::FuncStmt* f = kv.first;
                auto sit = funcSigs_.find(funcCpp_[f]);
                if (sit == funcSigs_.end() || !sit->second.specialized) continue;
                FuncSig& sig = sit->second;
                for (const auto& as : kv.second.assigns) {
                    for (size_t i = 0; i < f->params.size(); ++i) {
                        if (f->params[i] != as.first) continue;
                        if (sig.params[i] != K_NONNUM && kindOf(as.second, f) != sig.params[i]) {
                            sig.params[i] = K_NONNUM;
                            changed = true;
                        }
                    }
                }
                int r = K_INT;
                if (kv.second.hasBareReturn || kv.second.returns.empty() ||
                    !definitelyReturns(f->body.get())) {
                    r = K_NONNUM;
                } else {
                    for (const ast::Expr* e : kv.second.returns) {
                        int k = kindOf(e, f);
                        if (k == K_NONNUM) { r = K_NONNUM; break; }
                        if (k == K_FLOAT && r == K_INT) r = K_FLOAT;
                        else if (k == K_INT && r == K_FLOAT) { r = K_NONNUM; break; }
                    }
                }
                if (r != sig.ret) { sig.ret = r; changed = true; }
            }
        }
        // 函数被当值用（adapter 按 EkoValue 拆参）→ 不能改签名。
        for (const auto& kv : sigFn_)
            if (!kv.second.usable) funcSigs_.erase(funcCpp_[kv.first]);
        // 丢掉完全没特化的签名，发射侧用 count() 判断更简单。
        for (auto it = funcSigs_.begin(); it != funcSigs_.end(); ) {
            bool any = it->second.ret != K_NONNUM;
            for (int k : it->second.params) if (k != K_NONNUM) any = true;
            if (!any) it = funcSigs_.erase(it);
            else ++it;
        }
        syncRetKinds();
    }

    // ---- 嵌套函数（闭包）→ lambda ----

    // 名字 `name` 是否在语句里被当作**值**使用（而不是被调用）。
    // 判据：出现在 return 的表达式里、或作为实参传给别的函数、或被赋给别的变量。
    // 这三种都是"逃出定义它的栈帧"，对 `[&]` 捕获的闭包是悬垂引用。
    // 作为 `name(...)` 的被调方不算 —— 那是就地调用，lambda 还活着。
    static bool usedAsValue(const ast::Expr* e, const std::string& name, bool isCallee) {
        if (!e) return false;
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e))
            return !isCallee && v->name == name;
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            if (usedAsValue(c->callee.get(), name, true)) return true;
            for (auto& a : c->arguments)
                if (usedAsValue(a.get(), name, false)) return true;
            return false;
        }
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e))
            return usedAsValue(b->left.get(), name, false) ||
                   usedAsValue(b->right.get(), name, false);
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return usedAsValue(u->operand.get(), name, false);
        if (auto* i = dynamic_cast<const ast::IndexExpr*>(e))
            return usedAsValue(i->object.get(), name, false) ||
                   usedAsValue(i->index.get(), name, false);
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e))
            return usedAsValue(t->cond.get(), name, false) ||
                   usedAsValue(t->thenE.get(), name, false) ||
                   usedAsValue(t->elseE.get(), name, false);
        // M1：lambda 体里的引用同样是「逃出定义它的栈帧」—— 外层的 `[&]`
        // 捕获会被这个 lambda 的生命周期拖长，所以要看进去。
        // 不加这一条：`func outer() { func g() { return 1 }  f := func() { return g }
        //                       return f }` 里的 g 明明随 f 一起活着，却会被
        // 判成未用而漏发定义，链接期报 undefined reference。
        if (auto* lam = dynamic_cast<const ast::LambdaExpr*>(e))
            return lam->body && stmtEscapes(lam->body.get(), name);
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e))
            return usedAsValue(a->value.get(), name, false);
        if (auto* l = dynamic_cast<const ast::ListExpr*>(e)) {
            for (auto& x : l->elements)
                if (usedAsValue(x.get(), name, false)) return true;
            return false;
        }
        if (auto* m = dynamic_cast<const ast::MapExpr*>(e)) {
            for (auto& kv : m->entries)
                if (usedAsValue(kv.second.get(), name, false)) return true;
            return false;
        }
        return false;
    }

    // 闭包名在**这条语句所在的外层函数体**里是否逃逸。
    //
    // 递归规则：BlockStmt / IfStmt / WhileStmt / ForStmt / SwitchStmt 的分支
    // 在生成的 C++ 里并没有新的栈帧（只是普通花括号作用域），所以要一路看下去。
    // 唯独不递归进嵌套 FuncStmt —— 那才是新的栈帧，被捕获的闭包
    // 在那里和这里同生共死，不算逃逸。
    static bool stmtEscapes(const ast::Stmt* s, const std::string& name) {
        if (!s) return false;
        if (auto* r  = dynamic_cast<const ast::ReturnStmt*>(s))   return usedAsValue(r->value.get(), name, false);
        if (auto* a  = dynamic_cast<const ast::AssignExpr*>(s))  return usedAsValue(a->value.get(), name, false);
        if (auto* c  = dynamic_cast<const ast::ConsoleStmt*>(s)) {
            for (auto& arg : c->arguments)
                if (usedAsValue(arg.get(), name, false)) return true;
            return false;
        }
        if (auto* g  = dynamic_cast<const ast::GoStmt*>(s))      return usedAsValue(g->call.get(), name, false);
        if (auto* d  = dynamic_cast<const ast::DeferStmt*>(s))   return usedAsValue(d->call.get(), name, false);
        if (auto* e  = dynamic_cast<const ast::ExprStmt*>(s))     return usedAsValue(e->expression.get(), name, false);
        if (auto* v  = dynamic_cast<const ast::VarStmt*>(s))      return usedAsValue(v->initializer.get(), name, false);
        if (auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
            for (auto& val : sv->values)
                if (usedAsValue(val.get(), name, false)) return true;
            return false;
        }
        if (auto* b  = dynamic_cast<const ast::BlockStmt*>(s)) {
            for (auto& st : b->statements) if (stmtEscapes(st.get(), name)) return true;
            return false;
        }
        if (auto* i  = dynamic_cast<const ast::IfStmt*>(s))
            return stmtEscapes(i->init.get(), name) ||
                   stmtEscapes(i->thenBranch.get(), name) ||
                   stmtEscapes(i->elseBranch.get(), name);
        if (auto* w  = dynamic_cast<const ast::WhileStmt*>(s))
            return stmtEscapes(w->body.get(), name);
        if (auto* f  = dynamic_cast<const ast::ForStmt*>(s))
            return stmtEscapes(f->initializer.get(), name) ||
                   stmtEscapes(f->body.get(), name);
        if (auto* r  = dynamic_cast<const ast::RangeStmt*>(s))
            return stmtEscapes(r->body.get(), name);
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            // SwitchStmt 的分支在 `cases` 里（每个 CaseClause 自带一个 body），
            // 它自己没有 body 字段 —— cases 的元素是**值**不是 unique_ptr，
            // 所以只能按值遍历再取 &。
            for (auto& cs : sw->cases)
                if (stmtEscapes(cs.body.get(), name)) return true;
            return false;
        }
        if (auto* t  = dynamic_cast<const ast::TryStmt*>(s))
            return stmtEscapes(t->tryBlock.get(), name) ||
                   stmtEscapes(t->catchBlock.get(), name);
        // 嵌套 FuncStmt / ClassStmt：新的栈帧，不算逃逸。
        return false;
    }

    static bool bodyEscapes(const std::vector<std::unique_ptr<ast::Stmt>>& stmts,
                            const std::string& name) {
        for (auto& s : stmts) if (stmtEscapes(s.get(), name)) return true;
        return false;
    }

    // 这个表达式里（**不含**它自己）有没有嵌套的函数字面量。
    //
    // 为什么需要它：emitNestedFunc 的 bodyEscapes 是按**名字**查逃逸的，名字来自
    // FuncStmt。LambdaExpr 没有名字，所以那条路看不见它 —— 实测
    //     adder := func(n) { return func(x) { return x + n } }
    //     add5 := adder(5)
    //     print(add5(1))
    // VM 给 6（正确），native 静悄悄给 1（错）：内层 lambda 用 `[&]` 捕获外层
    // lambda 的形参 `n`（一个栈上的 EkoValue），外层一返回内层就指向已死的栈。
    // 这种 UB 不报编译错，只是答案错，所以必须在发射期挡住。
    static bool exprHasClosure(const ast::Expr* e) {
        if (!e) return false;
        if (dynamic_cast<const ast::LambdaExpr*>(e)) return true;
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            if (exprHasClosure(c->callee.get())) return true;
            for (auto& a : c->arguments)
                if (exprHasClosure(a.get())) return true;
            return false;
        }
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e))
            return exprHasClosure(b->left.get()) || exprHasClosure(b->right.get());
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return exprHasClosure(u->operand.get());
        if (auto* i = dynamic_cast<const ast::IndexExpr*>(e))
            return exprHasClosure(i->object.get()) || exprHasClosure(i->index.get());
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e))
            return exprHasClosure(t->cond.get()) || exprHasClosure(t->thenE.get()) ||
                   exprHasClosure(t->elseE.get());
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e))
            return exprHasClosure(a->target.get()) || exprHasClosure(a->value.get());
        if (auto* l = dynamic_cast<const ast::ListExpr*>(e)) {
            for (auto& x : l->elements) if (exprHasClosure(x.get())) return true;
            return false;
        }
        if (auto* m = dynamic_cast<const ast::MapExpr*>(e)) {
            for (auto& kv : m->entries)
                if (exprHasClosure(kv.first.get()) || exprHasClosure(kv.second.get()))
                    return true;
            return false;
        }
        return false;
    }

    static bool bodyHasClosure(
        const std::vector<std::unique_ptr<ast::Stmt>>& stmts) {
        for (auto& s : stmts) if (stmtHasClosure(s.get())) return true;
        return false;
    }

    static bool stmtHasClosure(const ast::Stmt* s) {
        if (!s) return false;
        if (auto* r = dynamic_cast<const ast::ReturnStmt*>(s))
            return exprHasClosure(r->value.get());
        if (auto* es = dynamic_cast<const ast::ExprStmt*>(s))
            return exprHasClosure(es->expression.get());
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s))
            return exprHasClosure(v->initializer.get());
        if (auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
            for (auto& val : sv->values) if (exprHasClosure(val.get())) return true;
            return false;
        }
        if (auto* c = dynamic_cast<const ast::ConsoleStmt*>(s)) {
            for (auto& a : c->arguments) if (exprHasClosure(a.get())) return true;
            return false;
        }
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s))
            return bodyHasClosure(b->statements);
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            if (exprHasClosure(i->condition.get())) return true;
            if (i->init && stmtHasClosure(i->init.get())) return true;
            if (i->thenBranch && stmtHasClosure(i->thenBranch.get())) return true;
            if (i->elseBranch && stmtHasClosure(i->elseBranch.get())) return true;
            return false;
        }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s))
            return exprHasClosure(w->condition.get()) || stmtHasClosure(w->body.get());
        if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
            if (exprHasClosure(f->condition.get())) return true;
            if (f->initializer && stmtHasClosure(f->initializer.get())) return true;
            if (exprHasClosure(f->increment.get())) return true;
            return stmtHasClosure(f->body.get());
        }
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            if (exprHasClosure(sw->discriminant.get())) return true;
            for (auto& c : sw->cases)
                if (c.value && exprHasClosure(c.value.get())) return true;
            for (auto& c : sw->cases)
                if (c.body && bodyHasClosure(c.body->statements)) return true;
            return false;
        }
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s))
            return stmtHasClosure(r->body.get());
        if (auto* g = dynamic_cast<const ast::GoStmt*>(s))
            return exprHasClosure(g->call.get());
        if (auto* d = dynamic_cast<const ast::DeferStmt*>(s))
            return exprHasClosure(d->call.get());
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
            if (t->tryBlock && stmtHasClosure(t->tryBlock.get())) return true;
            if (t->catchBlock && stmtHasClosure(t->catchBlock.get())) return true;
            return false;
        }
        // 嵌套 FuncStmt / ClassStmt 各自是独立栈帧，帧内的 lambda 不会因为
        // 跨出这个语句而悬垂 —— 它们自己的 emitNestedFunc / emitLambda 各自管自己。
        return false;
    }

    // ════════════════════════════════════════════════════════════════════
    // 「lambda 捕获了本帧的局部量并逃出本帧」的判定。
    //
    // 与上面 bodyHasClosure 的分工：那一对只看**函数体里有没有嵌套 lambda**，
    // 这一对看的是具名函数体（emitFuncDef / emitNestedFunc）里的 lambda 有没有
    // 把帧上的东西带走。两者合起来盖住两种悬垂：
    //   ① lambda 套 lambda：内层捕获外层形参，外层一返回就悬垂。
    //   ② 具名函数返回一个捕获了它形参/局部量的 lambda：函数一返回就悬垂。
    //
    // 实测（z12/z13，VM 与 native 逐行不一致，且 native 那一行是**错的**）：
    //     func mk(n) {
    //       t := n * 2
    //       s := "aaaa...."
    //       return func(x) { return x + n + len(s) + t }
    //     }
    //     add5 := mk(5)
    //     print(add5(1))
    // VM 76 / native 16。加几行无关语句把栈脚手架覆掉之后，同一个文件给出
    // 1 / 6995 / 7999 这种数（见 s5 报告的 z12）—— 读的是别人的栈。
    // ════════════════════════════════════════════════════════════════════

    // 这一帧里声明了哪些名字（形参 + `:=` / var / 赋值目标 / for 变量 /
    // range 键值 / 嵌套 func 名 —— 后者在生成代码里是本帧的 C++ 局部量）。
    static void collectFrameNames(
        const std::vector<std::unique_ptr<ast::Stmt>>& stmts,
        std::set<std::string>& out) {
        for (auto& s : stmts) collectFrameNames(s.get(), out);
    }

    static void collectFrameNames(const ast::Stmt* s, std::set<std::string>& out) {
        if (!s) return;
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s)) { out.insert(v->name); return; }
        if (auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
            for (auto& n : sv->names) out.insert(n);
            return;
        }
        if (auto* fn = dynamic_cast<const ast::FuncStmt*>(s)) { out.insert(fn->name); return; }
        if (auto* cs = dynamic_cast<const ast::ClassStmt*>(s)) { out.insert(cs->name); return; }
        if (auto* ss = dynamic_cast<const ast::StructStmt*>(s)) { out.insert(ss->name); return; }
        if (auto* es = dynamic_cast<const ast::ExprStmt*>(s)) {
            if (auto* a = dynamic_cast<const ast::AssignExpr*>(es->expression.get()))
                if (auto* v = dynamic_cast<const ast::VariableExpr*>(a->target.get()))
                    out.insert(v->name);
            return;
        }
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) { collectFrameNames(b->statements, out); return; }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            if (i->init) collectFrameNames(i->init.get(), out);
            if (i->thenBranch) collectFrameNames(i->thenBranch.get(), out);
            if (i->elseBranch) collectFrameNames(i->elseBranch.get(), out);
            return;
        }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) { collectFrameNames(w->body.get(), out); return; }
        if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
            if (f->initializer) collectFrameNames(f->initializer.get(), out);
            collectFrameNames(f->body.get(), out);
            return;
        }
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s)) {
            if (!r->keyVar.empty())   out.insert(r->keyVar);
            if (!r->valueVar.empty()) out.insert(r->valueVar);
            collectFrameNames(r->body.get(), out);
            return;
        }
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            for (auto& c : sw->cases)
                if (c.body) collectFrameNames(c.body->statements, out);
            return;
        }
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
            if (t->tryBlock) collectFrameNames(t->tryBlock.get(), out);
            if (t->catchBlock) collectFrameNames(t->catchBlock.get(), out);
            return;
        }
        // 方法体是**另一个** emitFuncDef 的帧，这里声明的名字不进本帧集合。
        return;
    }

    // 这个 lambda 的函数体有没有提到本帧的某个名字（提到 = `[&]` 会捕获它）。
    //
    // `frame` 里有本帧所有名字（含形参）。但形参/局部量**同名遮蔽**时
    // `[&]` 捕的是内层的，所以先减掉 lambda 自己的形参与自己声明的名字，
    // 再看剩下的 —— 否则 `func outer(n) { f := func(n) { return n } }`
    // 会被误判成捕获了 outer 的 n（其实内层 n 遮蔽了它，捕的是自己那份）。
    static bool lamCapturesFrame(const ast::LambdaExpr& lam,
                                 const std::set<std::string>& frame,
                                 const std::set<std::string>& holders) {
        if (!lam.body) return false;
        std::set<std::string> shadowed;
        for (const auto& p : lam.params) shadowed.insert(p);
        collectFrameNames(lam.body->statements, shadowed);
        // 已经在 holders 里的名字本身就是「装了一个捕获型 lambda 的量」，
        // lambda 里提到它 = 提到那个 lambda，不是提到本帧的栈槽。
        for (const auto& h : holders) shadowed.insert(h);
        for (const auto& n : frame) {
            if (shadowed.count(n)) continue;
            if (stmtsRef(lam.body->statements, n)) return true;
        }
        return false;
    }

    // 这个表达式里有没有「捕获了本帧局部量的 lambda」，或者「装着这样一个
    // lambda 的变量」。
    //
    // `holders` 是**已经确认装了一个捕获型 lambda 的本帧变量名**。只看
    // `frame`（本帧所有名字）会炸：`func abs(x) { ... return x }` 里
    // `x` 是形参，于是 `return x` 被判成逃逸 —— 实测那样写会让
    // **内建 abs 自己编译失败**，整个语言只剩下一半能用。所以变量这条路
    // 必须先知道「它装的是不是那种 lambda」。
    static bool exprHasEscapingLambda(const ast::Expr* e,
                                      const std::set<std::string>& frame,
                                      const std::set<std::string>& holders) {
        if (!e) return false;
        if (auto* lam = dynamic_cast<const ast::LambdaExpr*>(e))
            return lamCapturesFrame(*lam, frame, holders);
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e))
            return holders.count(v->name) > 0;
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            // **不看被调者**：`return inner(1)` 里 inner 装的就是捕获型
            // lambda，但这一行是**在本帧里把它叫掉**，结果是个值不是闭包，
            // 帧一死没人再碰它 —— 安全（实测 z8：这样写两个后端都给 11）。
            // 把被调者也算进来会把这种正当写法一起拒掉。
            for (auto& a : c->arguments)
                if (exprHasEscapingLambda(a.get(), frame, holders)) return true;
            return false;
        }
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e))
            return exprHasEscapingLambda(b->left.get(), frame, holders) ||
                   exprHasEscapingLambda(b->right.get(), frame, holders);
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return exprHasEscapingLambda(u->operand.get(), frame, holders);
        if (auto* i = dynamic_cast<const ast::IndexExpr*>(e))
            return exprHasEscapingLambda(i->object.get(), frame, holders) ||
                   exprHasEscapingLambda(i->index.get(), frame, holders);
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e))
            return exprHasEscapingLambda(t->cond.get(), frame, holders) ||
                   exprHasEscapingLambda(t->thenE.get(), frame, holders) ||
                   exprHasEscapingLambda(t->elseE.get(), frame, holders);
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e))
            return exprHasEscapingLambda(a->target.get(), frame, holders) ||
                   exprHasEscapingLambda(a->value.get(), frame, holders);
        if (auto* l = dynamic_cast<const ast::ListExpr*>(e)) {
            for (auto& x : l->elements)
                if (exprHasEscapingLambda(x.get(), frame, holders)) return true;
            return false;
        }
        if (auto* m = dynamic_cast<const ast::MapExpr*>(e)) {
            for (auto& kv : m->entries)
                if (exprHasEscapingLambda(kv.first.get(), frame, holders) ||
                    exprHasEscapingLambda(kv.second.get(), frame, holders))
                    return true;
            return false;
        }
        return false;
    }

    // 这个**语句**有没有把捕获了本帧局部量的 lambda 交给帧外。
    //
    // 判定规则（保守取向：宁可多拒，不可静默给出错值）：
    //   · return / 实参 / 容器字面量 / go / defer 里的 lambda ⇒ 逃逸。
    //   · `:=` / `var` 声明 ⇒ **不**算逃逸：那个变量就住在本帧里，
    //     随帧一起死。它被交出去的那一刻（return h / f(h) / [h]）由
    //     上面那几条规则抓住。
    //   · 赋值给**帧内已声明**的名字 ⇒ 不算（`h = func(){...}` 仍是帧内量）。
    //     赋值给帧内没有的名字 ⇒ 算（那是全局/外层的槽）。
    static bool stmtEscapesFrame(const ast::Stmt* s,
                                 const std::set<std::string>& frame,
                                 const std::set<std::string>& holders) {
        if (!s) return false;
        if (auto* r = dynamic_cast<const ast::ReturnStmt*>(s))
            return exprHasEscapingLambda(r->value.get(), frame, holders);
        if (auto* c = dynamic_cast<const ast::ConsoleStmt*>(s)) {
            for (auto& a : c->arguments)
                if (exprHasEscapingLambda(a.get(), frame, holders)) return true;
            return false;
        }
        if (auto* g = dynamic_cast<const ast::GoStmt*>(s))
            return exprHasEscapingLambda(g->call.get(), frame, holders);
        if (auto* d = dynamic_cast<const ast::DeferStmt*>(s))
            return exprHasEscapingLambda(d->call.get(), frame, holders);
        if (auto* es = dynamic_cast<const ast::ExprStmt*>(s)) {
            if (auto* a = dynamic_cast<const ast::AssignExpr*>(es->expression.get())) {
                if (auto* v = dynamic_cast<const ast::VariableExpr*>(a->target.get()))
                    return frame.count(v->name) == 0 &&
                           exprHasEscapingLambda(a->value.get(), frame, holders);
                // 写进容器 / 对象字段：那个容器比帧活得久。
                return exprHasEscapingLambda(a->value.get(), frame, holders);
            }
            // 裸值语句（`func(){}\` 单独一行）被 SemanticAnalyzer 挡掉了。
            return false;
        }
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s))
            return bodyEscapesFrame(b->statements, frame, holders);
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            if (i->init && stmtEscapesFrame(i->init.get(), frame, holders)) return true;
            if (i->thenBranch && stmtEscapesFrame(i->thenBranch.get(), frame, holders)) return true;
            if (i->elseBranch && stmtEscapesFrame(i->elseBranch.get(), frame, holders)) return true;
            return false;
        }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s))
            return stmtEscapesFrame(w->body.get(), frame, holders);
        if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
            if (f->initializer && stmtEscapesFrame(f->initializer.get(), frame, holders)) return true;
            return stmtEscapesFrame(f->body.get(), frame, holders);
        }
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s))
            return stmtEscapesFrame(r->body.get(), frame, holders);
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            for (auto& c : sw->cases)
                if (c.body && bodyEscapesFrame(c.body->statements, frame, holders)) return true;
            return false;
        }
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
            if (t->tryBlock && stmtEscapesFrame(t->tryBlock.get(), frame, holders)) return true;
            if (t->catchBlock && stmtEscapesFrame(t->catchBlock.get(), frame, holders)) return true;
            return false;
        }
        // VarStmt / ShortVarDeclStmt：声明在本帧，随帧一起死 ⇒ 不算。
        // FuncStmt / ClassStmt：各自新帧 ⇒ 由它们自己的发射处判。
        return false;
    }

    static bool bodyEscapesFrame(
        const std::vector<std::unique_ptr<ast::Stmt>>& stmts,
        const std::set<std::string>& frame,
        const std::set<std::string>& holders) {
        for (auto& s : stmts)
            if (stmtEscapesFrame(s.get(), frame, holders)) return true;
        return false;
    }

    // 本帧里哪些变量装了「捕获了本帧局部量的 lambda」。
    static void collectFrameLambdaHolders(
        const std::vector<std::unique_ptr<ast::Stmt>>& stmts,
        const std::set<std::string>& frame,
        std::set<std::string>& holders) {
        for (auto& s : stmts)
            collectFrameLambdaHolders(s.get(), frame, holders);
    }

    static void collectFrameLambdaHolders(const ast::Stmt* s,
                                          const std::set<std::string>& frame,
                                          std::set<std::string>& holders) {
        if (!s) return;
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s)) {
            if (v->initializer &&
                exprHasEscapingLambda(v->initializer.get(), frame, holders))
                holders.insert(v->name);
            return;
        }
        if (auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
            for (size_t i = 0; i < sv->values.size(); ++i) {
                if (!exprHasEscapingLambda(sv->values[i].get(), frame, holders))
                    continue;
                if (i < sv->names.size()) holders.insert(sv->names[i]);
            }
            return;
        }
        if (auto* es = dynamic_cast<const ast::ExprStmt*>(s)) {
            if (auto* a = dynamic_cast<const ast::AssignExpr*>(es->expression.get()))
                if (auto* v = dynamic_cast<const ast::VariableExpr*>(a->target.get()))
                    if (exprHasEscapingLambda(a->value.get(), frame, holders))
                        holders.insert(v->name);
            return;
        }
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
            collectFrameLambdaHolders(b->statements, frame, holders);
            return;
        }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            if (i->init) collectFrameLambdaHolders(i->init.get(), frame, holders);
            if (i->thenBranch) collectFrameLambdaHolders(i->thenBranch.get(), frame, holders);
            if (i->elseBranch) collectFrameLambdaHolders(i->elseBranch.get(), frame, holders);
            return;
        }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) {
            collectFrameLambdaHolders(w->body.get(), frame, holders);
            return;
        }
        if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
            if (f->initializer) collectFrameLambdaHolders(f->initializer.get(), frame, holders);
            collectFrameLambdaHolders(f->body.get(), frame, holders);
            return;
        }
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s)) {
            collectFrameLambdaHolders(r->body.get(), frame, holders);
            return;
        }
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            for (auto& c : sw->cases)
                if (c.body) collectFrameLambdaHolders(c.body->statements, frame, holders);
            return;
        }
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
            if (t->tryBlock) collectFrameLambdaHolders(t->tryBlock.get(), frame, holders);
            if (t->catchBlock) collectFrameLambdaHolders(t->catchBlock.get(), frame, holders);
            return;
        }
        return;
    }

    // 发射具名函数体之前的统一拦截。
    //
    // 两轮：第 1 轮先把「哪些变量装了捕获型 lambda」定下来（holders），
    // 第 2 轮才判逃逸。顺序反了会漏判
    //     h := func() { return n }
    //     return h
    // —— 第一行的赋值不逃逸（h 住在本帧），第二行才是交出去的那一刻。
    void checkFrameLambdaEscape(const ast::FuncStmt& f) {
        if (!f.body) return;
        std::set<std::string> frame;
        for (const auto& p : f.params) frame.insert(p);
        collectFrameNames(f.body->statements, frame);
        std::set<std::string> holders;
        bool escaped = false;
        // 帧很小（局部量个位数），固定点迭代几轮足够；多留几轮也不贵。
        for (int round = 0; round < 8 && !escaped; ++round) {
            collectFrameLambdaHolders(f.body->statements, frame, holders);
            escaped = bodyEscapesFrame(f.body->statements, frame, holders);
        }
        if (!escaped) return;
        throw std::runtime_error(
            "native backend: 函数 '" + f.name +
            "' 的体里有一个捕获了本函数局部量（含形参）的函数字面量，"
            "而它被 return / 传参 / 存进容器交给了函数外面。"
            "native 后端用 lambda 的按引用捕获实现闭包，函数一返回被捕获的"
            "局部量就没了，内层读到的是别人的栈（静默给错值，不报错）；"
            "VM 侧用 upvalue 单元，所以是对的。请把这个函数提到顶层，"
            "或改成用返回值把数据带出来。");
    }

    // 发出一条嵌套 `func` 定义：
    //     auto name = [&](EkoValue p1, ...) -> EkoValue { ...body... };
    //
    // 用 `auto` 而不是 `std::function<EkoValue(EkoValue, ...)>`，三个原因：
    //   1) 之前这里拼的是 std::function<EkoValue>（把返回类型当成了模板参数，
    //      少了参数列表），g++ 报的是 "has initializer but incomplete type"，
    //      并**建议加 #include <functional>** —— 而 <functional> 明明就在第 8
    //      行。照着它的建议去改 include 会越改越错，症状与真因完全无关。
    //   2) `auto` 根本不用拼签名，形参增删时不可能再拼错。
    //   3) 逃逸已经被上面挡掉了（`[&]` 捕获一旦逃出栈帧就是悬垂引用），
    //      所以永远不需要类型擦除，也就不需要 std::function 那个堆间接层
    //      —— 捕获超过 16 字节时它会额外分配一次。
    // 函数体里有没有**提到自己这个名字**（当被调者或当值都用）。
    //
    // 为什么单独写而不复用 usedAsValue：那个函数的语义是「这个名字被当成
    // **值**用了吗」，它对调用位置（isCallee=true）刻意返回 false。而自递归
    // 恰恰是 `return k * fact(k-1)` 这种**调用位置**的引用，复用会漏掉。
    static bool exprRefs(const ast::Expr* e, const std::string& name) {
        if (!e) return false;
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(e))
            return v->name == name;               // 调用位置也算
        if (auto* c = dynamic_cast<const ast::CallExpr*>(e)) {
            if (exprRefs(c->callee.get(), name)) return true;
            for (auto& a : c->arguments)
                if (exprRefs(a.get(), name)) return true;
            return false;
        }
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e))
            return exprRefs(b->left.get(), name) || exprRefs(b->right.get(), name);
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e))
            return exprRefs(u->operand.get(), name);
        if (auto* i = dynamic_cast<const ast::IndexExpr*>(e))
            return exprRefs(i->object.get(), name) || exprRefs(i->index.get(), name);
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e))
            return exprRefs(t->cond.get(), name) || exprRefs(t->thenE.get(), name) ||
                   exprRefs(t->elseE.get(), name);
        // M1：自递归的嵌套函数名可能藏在 lambda 里
        //     `f := func() { return f() }` —— 不看进去会漏判自递归，
        // 发出 `auto f = [&](...)` 后函数体里 `f()` 指的是**还没初始化完的
        // 那个 std::function**，运行期是空指针调用。
        if (auto* lam = dynamic_cast<const ast::LambdaExpr*>(e))
            return lam->body && stmtRefs(lam->body.get(), name);
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e))
            return exprRefs(a->target.get(), name) || exprRefs(a->value.get(), name);
        if (auto* l = dynamic_cast<const ast::ListExpr*>(e)) {
            for (auto& x : l->elements) if (exprRefs(x.get(), name)) return true;
            return false;
        }
        if (auto* m = dynamic_cast<const ast::MapExpr*>(e)) {
            for (auto& kv : m->entries)
                if (exprRefs(kv.first.get(), name) || exprRefs(kv.second.get(), name))
                    return true;
            return false;
        }
        if (auto* mc = dynamic_cast<const ast::MemberExpr*>(e))
            return exprRefs(mc->object.get(), name);
        if (auto* inc = dynamic_cast<const ast::IncDecrExpr*>(e))
            return exprRefs(inc->target.get(), name);
        return false;
    }

    static bool stmtsRef(const std::vector<std::unique_ptr<ast::Stmt>>& v,
                         const std::string& name) {
        for (auto& s : v) if (stmtRefs(s.get(), name)) return true;
        return false;
    }

    static bool stmtRefs(const ast::Stmt* s, const std::string& name) {
        if (!s) return false;
        if (auto* r = dynamic_cast<const ast::ReturnStmt*>(s))
            return exprRefs(r->value.get(), name);
        if (auto* es = dynamic_cast<const ast::ExprStmt*>(s))
            return exprRefs(es->expression.get(), name);
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s))
            return exprRefs(v->initializer.get(), name);
        if (auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
            for (auto& val : sv->values) if (exprRefs(val.get(), name)) return true;
            return false;
        }
        if (auto* c = dynamic_cast<const ast::ConsoleStmt*>(s)) {
            for (auto& a : c->arguments) if (exprRefs(a.get(), name)) return true;
            return false;
        }
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s))
            return stmtsRef(b->statements, name);
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            if (i->init && stmtRefs(i->init.get(), name)) return true;
            if (exprRefs(i->condition.get(), name)) return true;
            if (i->thenBranch && stmtRefs(i->thenBranch.get(), name)) return true;
            if (i->elseBranch && stmtRefs(i->elseBranch.get(), name)) return true;
            return false;
        }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s))
            return exprRefs(w->condition.get(), name) || stmtRefs(w->body.get(), name);
        if (auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
            if (f->initializer && stmtRefs(f->initializer.get(), name)) return true;
            if (exprRefs(f->condition.get(), name)) return true;
            if (exprRefs(f->increment.get(), name)) return true;
            return stmtRefs(f->body.get(), name);
        }
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            if (exprRefs(sw->discriminant.get(), name)) return true;
            for (auto& c : sw->cases) {           // CaseClause: value / body
                if (c.value && exprRefs(c.value.get(), name)) return true;
                if (c.body && stmtsRef(c.body->statements, name)) return true;
            }
            return false;
        }
        if (auto* fn = dynamic_cast<const ast::FuncStmt*>(s)) {
            // 再往里一层也要看：内层闭包调用外层的名字时，外层此刻仍未定型，
            // 同样是「用了没定型的东西」。
            for (auto& p : fn->params) if (p == name) return true;
            return fn->body ? stmtsRef(fn->body->statements, name) : false;
        }
        if (auto* g = dynamic_cast<const ast::GoStmt*>(s))
            return exprRefs(g->call.get(), name);
        if (auto* d = dynamic_cast<const ast::DeferStmt*>(s))
            return exprRefs(d->call.get(), name);
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
            if (t->tryBlock && stmtRefs(t->tryBlock.get(), name)) return true;
            if (t->catchBlock && stmtRefs(t->catchBlock.get(), name)) return true;
            return false;
        }
        return false;
    }

    std::string emitNestedFunc(const ast::FuncStmt& f, int ind) {
        FuncDepthGuard _fdg(funcBodyDepth_);
        // M1：嵌套 func 的体也是一帧，同样可能有 lambda 捕获它的局部量并逃出去。
        checkFrameLambdaEscape(f);
        // currentFuncBody 只在 emitFuncDef 期间有值。理论上嵌套 func 必然在某个
        // 顶层函数/方法体内（主程序里的 func 都被提到文件作用域了），但仍然判空：
        // 解引用 nullptr 得到的不是"检查通过"，是段错误。
        if (currentFuncBody && bodyEscapes(*currentFuncBody, f.name)) {
            throw std::runtime_error(
                "native backend: 闭包 '" + f.name +
                "' 逃出了定义它的函数（被 return / 传给别的函数 / 存进变量）。"
                "native 后端用 lambda 的按引用捕获实现闭包，逃逸出去就是悬垂引用；"
                "请把它提到顶层，或改成用返回值把数据带出来。");
        }
        std::ostringstream o;
        // 自递归必须显式给类型。`auto f = [&](...){ ... f(...) ... }` 在 C++ 里
        // 是**硬错误**，不是能绕的东西：初始化器推导 f 的类型时正在解析 f 的
        // 函数体，g++ 报 "use of 'fact' before deduction of 'auto'"。写成
        // `std::function<EkoValue(EkoValue)> f = [&](...){...}` 就好了 ——
        // f 在初始化器之前就已是完整类型。
        //
        // 只在真自递归时才付 std::function 的钱（它比裸 lambda 多一次间接调用，
        // 捕获超过 16 字节时还多一次分配）。上面的注释说明了为什么默认路径坚持
        // 用 auto，所以这里必须精确判断，不能一律换成 std::function。
        const bool selfRef = stmtsRef(f.body->statements, f.name);
        if (selfRef) {
            o << I(ind) << "std::function<EkoValue(";
            for (size_t i = 0; i < f.params.size(); ++i) {
                if (i) o << ", ";
                o << "EkoValue";
            }
            o << ")> " << f.name << " = [&](";
            for (size_t i = 0; i < f.params.size(); ++i) {
                if (i) o << ", ";
                o << "EkoValue " << f.params[i];
            }
            o << ") -> EkoValue {\n";
        } else {
            o << I(ind) << "auto " << f.name << " = [&](";
            for (size_t i = 0; i < f.params.size(); ++i) {
                if (i) o << ", ";
                o << "EkoValue " << f.params[i];
            }
            o << ") -> EkoValue {\n";
        }

        // 嵌套函数体内**一律装箱**（清空三档数值特化），两个原因：
        //
        //  1) 自由变量。外层被捕获的局部量在本函数里是**只读**的引用，一旦这
        //     里对它赋值，collectDefs 会把它当成本函数的局部定义重新推断，
        //     生成 `long long acc = 5LL;` —— 那是**遮蔽**外层变量，写进去的
        //     值外层永远看不到。`func o(){ var acc=0; func a(){ acc=5 }; a(); }`
        //     就是这样：外层 acc 仍是 0。
        //  2) 类型不一致。外层把 acc 特化成 `long long` 时，本函数里 `acc = acc+x`
        //     会发成 `acc = eko_add(acc, x)`（右边是 EkoValue），而 acc 是 long long
        //     → 编译期 invalid initialization of reference。
        //     装箱后外层若也被降级（见 emitFuncDef 的同名处理），两边都是 EkoValue。
        // 代价只是闭包体内不省装箱；换来的是"不生成错代码"这条底线。
        // 缺陷四（2026-10-03）：闭包体内引用外层**数值特化**变量时不再降级。
        //
        // 原实现把三档数值集合**清空**再发射闭包体，于是外层声明成
        // `long long i` 的变量在 lambda 里被当成裸 EkoValue 引用：
        //     eko_print_to(i)   // i 是 long long
        // g++ 报 invalid initialization of reference 'const EkoValue&' from
        // 'long long int'（实测 nogc_eq_closure.gen.cpp:249/261/269）。
        //
        // 保留外层集合（不 clear）后，emitExprRaw(VariableExpr) 照常给 i 打
        // NUM 标记，值上下文由 wrapVal 装箱成 EkoValue::integer(i)，条件/
        // 原生比较保持未装箱 —— 两边类型一致。闭包体里**新声明**的名字不在
        // 外层集合里，仍按原样装箱（局部 `:=" 不会被本改动波及）。
        //
        // 写穿语义也顺带对上：`[&]` 捕获的是外层同一个 C++ 变量，
        // `n = n+1` 走 emitAssign 的原生路径直接改外层，与 VM 的
        // STORE_UPVALUE 一致（此前靠「一律装箱」也一致，这里保持不变）。
        bool hasReturn = false;
        // lambda 自带一层 C++ 作用域；外层作用域仍在栈上，所以闭包内
        // 对**外层可见名字**的 `:=` 会被判成写穿（VM upvalue 语义）。
        varScopes.push_back({});
        for (const auto& p : f.params) varScopes.back().insert(p);
        for (auto& st : f.body->statements) {
            if (dynamic_cast<const ast::ReturnStmt*>(st.get())) hasReturn = true;
            o << emitStmt(*st, ind + 1);
        }
        varScopes.pop_back();
        if (!hasReturn) o << I(ind + 1) << "return EkoValue::nil_();\n";

        o << I(ind) << "};\n";
        return o.str();
    }

    // ── M1 / G1：顶层函数表（供「函数名当值」判据用）────────────────────
//
// 判据必须**精确**：只有「本 TU 里真的发射出了一个同名顶层函数」才算。
// 漏判的后果分两种，都很坏：
//   · 该判不判 → 发出裸 `add` 当 EkoValue，g++ 报看不懂的转换错误；
//   · 不该判却判了 → 把内建名（`len`）也发成 eko_func_named("len")，
//     而 eko_runtime.h 里根本没有名为 len 的顶层函数，链接期错误。
// 所以表在发射前一次性填好（emitProgram 里那两处收集），判据只有这一个来源。
std::map<std::string, size_t> topFuncArityMap;

void registerTopFunc(const std::string& name, size_t arity) {
    topFuncArityMap[name] = arity;
}
bool isTopLevelFunc(const std::string& name) const {
    return topFuncArityMap.count(name) > 0;
}
// 这个名字在生成代码里是**一个 C++ 可调用对象**，而不是一个 EkoValue。
//
// M1 之后调用点必须区分这两者：`g(1)` 里 g 是函数值，要发 eko_call_value；
// 而 `inner(1)` 里 inner 是 `auto inner = [&](…) -> EkoValue`（C++ 闭包，
// 见 emitNestedFunc），必须发 `inner(1)` —— 把 C++ 闭包塞进 eko_call_value
// 会生成 `invalid initialization of reference of type 'const EkoValue&' from
// expression of type 'captureReader()::<lambda()>'`（实测 test_gcmark）。
//
// 两类判据：
//   1. 本 TU 发射出的同名顶层函数，且没被局部量遮住；
//   2. 当前函数体里的**嵌套 func**（bodyFuncNames）。嵌套 func 在生成代码里
//      是 C++ lambda，名字也会出现在 C++ 作用域里（所以 varVisible 为真），
//      但它不是 EkoValue。
// 判据用**源码名**：判别「是不是函数」与改名（模块前缀 / main→eko_main）无关。
bool isNativeCallableName(const std::string& name) const {
    if (isTopLevelFunc(name) && !varVisible(name)) return true;
    std::set<std::string> nested;
    if (currentFuncBody) bodyFuncNames(*currentFuncBody, nested);
    return nested.count(name) > 0;
}
// 源码里那个会被改名成 eko_main 的函数名（没有就是空串）。
//
// 为什么单独记：改名只发生在 emitFuncDef(nameOverride) 里，而 vname() 只查
// currentAlias（模块前缀）—— 它**不知道** main 这个特例。所以发射
// `var g = main` 时 vname("main") 给出的是 `main`，而那个名字在生成代码里是
// C++ 的 `int main()`，套进 EkoValue 就是 g++ 的
//     invalid conversion from 'int' to 'EkoValue'
// 靠这张表才能在发射期把它换成 eko_main。
std::string userMainName;
size_t topFuncArity(const std::string& name) const {
    auto it = topFuncArityMap.find(name);
    return it == topFuncArityMap.end() ? 0 : it->second;
}

// 拆 vector 成具名形参的实参表达式。
//
// 形状与 eko_method_call 那份**逐字相同**（越界给 nil）：`(a.size() > 0 ? a[0] : EkoValue())`。
// 两处必须是同一个形状 —— 方法走注册表、具名函数走函数值，两条路给出不同的
// 缺参处理会让「少传一个实参」在两个后端表现不同。
static std::string adapterArgs(size_t arity) {
    std::string s;
    for (size_t i = 0; i < arity; ++i) {
        if (i) s += ", ";
        s += "(a.size() > " + std::to_string(i) + " ? a[" +
             std::to_string(i) + "] : EkoValue())";
    }
    return s;
}

// 发射一个函数字面量为 EkoValue。
std::string emitLambda(const ast::LambdaExpr& lam) {
    // **嵌套**函数字面量（外层 lambda 的体里还有 lambda）在 native 后端一律拒掉。
    //
    // 内层 lambda 用 `[&]` 捕获外层的局部量（含外层 lambda 的形参），而外层
    // 一返回那些量就没了：内层函数值还活着，但捕获的引用指向已死的栈。
    // emitNestedFunc 早就用 bodyEscapes 挡了具名 func 的同一件事，lambda 没名字，
    // 那条路看不见它，只能在这里单独判。
    //
    // 实测（z2.eko）：
    //     adder := func(n) { return func(x) { return x + n } }
    //     add5 := adder(5)
    //     print(add5(1))
    // VM 给 6，native 静悄悄给 1 —— 不报任何错。所以必须发射期就报错。
    if (lam.body && bodyHasClosure(lam.body->statements)) {
        throw std::runtime_error(
            "native backend: 第 " + std::to_string(lam.line) +
            " 行的函数字面量的体里嵌套了另一个函数字面量。"
            "native 后端用 lambda 的按引用捕获实现闭包，内层捕获的外层局部量"
            "（含外层形参）在外层返回后就没了，会读到悬垂引用；"
            "请把内层函数提到顶层，或改成用返回值把数据带出来。");
    }
    std::ostringstream o;
    // 实参容器的名字刻意叫 __eko_a 而不是 a：形参会**原名**落地成局部量
    // （`func(a, b) { ... }` 里的 a 就是 a），同名会让形参把容器影子掉 ——
    // g++ 报 `declaration of 'EkoValue a' shadows a parameter`，而且后面
    // 每一条 `__eko_a[i]` 都会变成对 EkoValue 取下标。
    //
    // 名字用 `<lambda@行>` 而不是裸 `lambda`：VM 侧 Compiler 给 lambda 的
    // 函数名是 `<lambda@N>`（Compiler.hpp:526，带行号以便同一文件里的多个
    // 匿名函数互相区分）。两边必须**逐字同形**，否则 `print(f)` 这种
    // 一等函数值的打印输出在两个后端不一致 —— S5（逐行一致）当场不过，
    // 而且打印出来的东西没法当阳性/阴性对照。
    std::string lamName = "<lambda@" + std::to_string(lam.line) + ">";
    o << "eko_func_named(\"" << lamName << "\", " << lam.params.size() << ", "
         "[&](const std::vector<EkoValue>& __eko_a) -> EkoValue {\n";
    // 形参先落地成局部量：`__eko_a[0]` 直接用会让形参名在这个作用域里不存在。
    // 越界给 nil（与 adapterArgs / 方法注册表同一套缺参处理）。
    for (size_t i = 0; i < lam.params.size(); ++i) {
        o << I(2) << "EkoValue " << lam.params[i] << " = (__eko_a.size() > " << i
          << " ? __eko_a[" << i << "] : EkoValue());\n";
    }
    // lambda 自带一层作用域（与 emitNestedFunc 同理），但**不清空**外层的
    // 数值特化集合 —— 那些是外层真变量的类型信息，清掉会让 `n + 1` 里的 n
    // 按 EkoValue 用而外层声明成 long long，g++ 报 invalid initialization。
    auto savedScopes = varScopes;
    varScopes.push_back({});
    for (const auto& p : lam.params) varScopes.back().insert(p);
    FuncDepthGuard _fdg(funcBodyDepth_);
    bool hasReturn = false;
    if (lam.body) {
        for (auto& st : lam.body->statements) {
            if (dynamic_cast<const ast::ReturnStmt*>(st.get())) hasReturn = true;
            o << emitStmt(*st, 2);
        }
    }
    varScopes = savedScopes;
    if (!hasReturn) o << I(2) << "return EkoValue::nil_();\n";
    o << I(1) << "})";
    return o.str();
}

// go / defer 用：「按已经算好的实参列表调用 callee」发射成**一个完整表达式**。
//
// 为什么这两个语句要单独一条路：它们把 `callee(args)` 拆开成
// 「实参先落临时量 → lambda 里再按名调用」，于是它们拿的是
// `emitExprVal(callee)` 的**文本**再自己拼 `(` + 实参 + `)`。
// 而 M1 之后 emitExprVal 对「顶层函数名」返回的是函数**值**
// （`eko_func_named("cleanup", 0, [](…){ return cleanup(); })`），
// 拼出来就是
//     eko_func_named("cleanup", 0, [](…) -> EkoValue { return cleanup(); })()
// C++ 里不存在这种语法，g++ 报 `no match for call to '(EkoValue) ()'`。
// 症状很误导：报错落在 defer/go 的 lambda 上，而真因是 emitExprVal 的形状变了。
//
// 三类被调方，三种形状：
//   1. 顶层具名函数 → 直接 C++ 调用（与 M1 之前**逐字同形**，实测 12 个
//      go/defer 用例的 native COMPILE-FAIL 就是这一类退化出来的）。
//   2. C++ 可调用对象（嵌套 func / 顶层函数）→ 直接 C++ 调用，见
//      isNativeCallableName。**必须**与 1 一起判：只判 1 时 `inner()` 里
//      inner 落到分支 2，被当成 EkoValue，生成 C++ 编译错误。
//   3. 可见变量（局部/形参/顶层量）→ eko_call_value：它装的是函数值，
//      G1 之后这在语言里成立（`g := add; go g(1)`）。
//   4. 其余（内建 / struct 构造 / 模块成员等）→ 沿用原来的
//      `emitExprVal(callee)(args)` 形状，一个字都不改。
std::string emitGoDeferCall(const ast::Expr& callee, const std::string& argList) {
    if (auto* ve = dynamic_cast<const ast::VariableExpr*>(&callee)) {
        const std::string& n = ve->name;
        if (isTopLevelFunc(n) && !varVisible(n)) {
            std::string cppName = vname(n);
            if (!userMainName.empty() && n == userMainName) cppName = "eko_main";
            return cppName + "(" + argList + ")";
        }
        if (isNativeCallableName(n)) {
            std::string cppName = vname(n);
            if (!userMainName.empty() && n == userMainName) cppName = "eko_main";
            return cppName + "(" + argList + ")";
        }
        if (varVisible(n)) {
            return "eko_call_value(" + emitExprVal(callee) +
                   ", std::vector<EkoValue>{" + argList + "})";
        }
    }
    return emitExprVal(callee) + "(" + argList + ")";
}

// 注：这里原来有一组「编译期猜 collection 是不是 map」的辅助函数
    // （collIsMap / mapVars / collectMapVars）。它们已被 range 发射处的
    // 运行期 `__coll.isMap()` 分流取代，所以一并删掉了 —— 留着会让下一个人
    // 以为「编译期就知道类型」，从而在别处再犯一次同样的错。
    //
    // 教训：eko 的 map 是**运行期**才有类型的值，编译期猜不出来。猜不出来时
    // 不要「退化到另一个实现」，那等于给用户一个静默的错误答案。

    // libm 内建：eko 名字 → eko_runtime.h 里的 inline 包装。
    //
    // 这份表必须与 core/Builtins.hpp 的清单逐字一致 —— 那边决定 VM 侧
    // parseBuiltinCall 会不会把 sqrt(...) 解析成 OP_NATIVE1，这边决定
    // native 侧把 sqrt(...) 换成 eko_sqrt(...)。名字表分叉的后果不是编译
    // 报错，而是两个后端对 sqrt(4) 给出不同结果。
    //
    // abs/min/max/clamp/sign/floor/ceil/trunc/round 刻意缺席：它们是
    // core/Prelude.hpp 里注入的 eko 源码函数，返回 int（floor(-1.5) = -2）。
    // 把 floor 也做成内建会让 isBuiltinName 抢先命中、架空 prelude 版本，
    // 于是 floor 的返回类型从 int 静悄悄变成 float。VM 侧同理。
    static const std::map<std::string, const char*>& mathFns() {
        static const std::map<std::string, const char*> m = {
            {"sqrt",  "eko_sqrt"},  {"exp",   "eko_exp"},   {"ln",    "eko_log"},
            {"log2",  "eko_log2"},  {"log10", "eko_log10"},
            {"sin",   "eko_sin"},   {"cos",   "eko_cos"},   {"tan",   "eko_tan"},
            {"asin",  "eko_asin"},  {"acos",  "eko_acos"},  {"atan",  "eko_atan"},
            {"sinh",  "eko_sinh"},  {"cosh",  "eko_cosh"},  {"tanh",  "eko_tanh"},
            {"cbrt",  "eko_cbrt"},
            {"pow",   "eko_pow"},   {"atan2", "eko_atan2"}, {"hypot", "eko_hypot"},
            {"fmod",  "eko_fmod"},
        };
        return m;
    }

    // ── P0-2：除数为字面量 0 的编译期拦截 ─────────────────────────────
    //
    // ── 顶层语句位置检查：字面量不能出现在语句位置（2026-10-05 补）──────
    //
    // VM 侧这条诊断在 `Compiler.hpp` 的 parseStatement() **末尾 else 分支**：
    // 语句位置上出现一个不认识的首 token，就报「这一行不该出现 X（它出现在
    // 语句位置上）」。**它只住在 Compiler 层** —— native 后端不走 Compiler
    // （它在上面 :100 parse 完就进发射，没有语句级 token 分派），于是：
    //
    //   `x := 5` 换行 `42`   VM rc=1 带行列报错   native rc=0 **静默跑过去**
    //
    // 这是**漏检**，不是能力收窄：native 没少做功能，只是少了一条判据。
    // 实测漏检形态共 **6 种**，**全是字面量类** token（int / float / str /
    // true / false / nil）。不漏的：标识符（那条由 SemanticAnalyzer 的
    // `isBareValueStatement` 管着，两端都拒）、函数定义、map/列表字面量、
    // 一元负号（`-1` 是完整表达式，合法）。
    //
    // 为什么**不在这里重写一遍 Compiler 的全部分派**、只拦字面量：
    //   完整分派是「凡是不认识的首 token 都报」，它的权威在 Compiler 的
    //   if-else 链上。native 侧复制那份链 = 两处判据各自演化，那才是
    //   「改判据」的真正温床。这里只补**实测确实漏、且判据无歧义**的那一类：
    //   语句位置上的裸字面量。其余形态留给差分工具继续发现 ——
    //   **发现一条补一条，而不是先猜一整套。**
    //
    // 判据与消息与 Compiler 那份**逐字相同**（同一个规则的第二处实现，
    // 改一处必须同时改另一处）。判据本身是常设门禁
    // `test/verify_native_stmt_position.py`：修之前它 rc=1（30/44 通过），
    // 修之后必须 rc=0。它带阳性对照（这 6 种两侧同拒）与阴性对照
    //（位置正确的字面量不许误伤）。
    static bool isBareLiteralKind(TokenKind k) {
        switch (k) {
            case TokenKind::INT: case TokenKind::FLOAT:
            case TokenKind::STRING: case TokenKind::TRUE:
            case TokenKind::FALSE: case TokenKind::NIL:
                return true;
            default:
                return false;
        }
    }

    // 「前一个 token 能不能结束一条语句」—— 决定本行开头的字面量是
    // **新语句的开头**（非法）还是**上一条的续行**（合法）。
    //
    // ⚠ 为什么用**白名单**而不是「运算符黑名单」：黑名单要列全 ~60 个运算符 /
    //   分隔符，漏一个就是**误拒合法程序**（回归）；白名单只列「值类」token，
    //   漏一个的后果只是**漏检**（良性，差分工具会继续发现）。两个方向的
    //   代价不对称，所以选白名单。
    //
    // 实测踩过的坑（2026-10-05）：最初这一层判据用的是「本 token 在行首」。
    //   那会把**续行**误判成新语句 —— 实测 4 个合法程序被 native 误拒：
    //     x := 1 +⏎     2      /  print(1 +⏎      2)
    //     x := 1 +⏎2 +⏎3      /  x := [1,⏎     2, 3]
    //   四例 VM 侧全 rc=0。**行首 ≠ 语句位置**：eko 不强制分号，「漏了分号」
    //   和「合法的续行」在词法上长得一样，只有前一个 token 能区分。
    static bool canEndStatement(TokenKind k) {
        switch (k) {
            // 值类：表达式到此结束
            case TokenKind::IDENTIFIER:
            case TokenKind::INT: case TokenKind::FLOAT: case TokenKind::STRING:
            case TokenKind::TRUE: case TokenKind::FALSE: case TokenKind::NIL:
            // 后缀自增自减：`x++` 也是一条完整语句
            case TokenKind::PLUS_PLUS: case TokenKind::MINUS_MINUS:
            // 右括号类：调用 / 下标 / 字面量集合到此结束
            case TokenKind::RPAREN: case TokenKind::RBRACKET: case TokenKind::RBRACE:
            // 语句收尾符：后面必然是**新**语句
            case TokenKind::SEMICOLON:
            // 这三个本身就终结一条语句（顶层出现时 VM 已经会先报错）
            case TokenKind::RETURN: case TokenKind::BREAK: case TokenKind::CONTINUE:
                return true;
            default:
                // 其余全是「表达式还没写完」：运算符、逗号、左括号、左方括号、
                // 左花括号、各类关键字。后面跟的字面量是**续行**，合法。
                return false;
        }
    }

    // 「前一个 token 之后可以开始一条**新语句**」= 块首 `{` 或「能结束上一条
    //   语句」，但 **return / break / continue 除外** —— 它们后面跟的是
    //   **表达式**（`return 42` 的 42 是 return 的值，不是语句位置）。
    //
    // 与 startsStmtAfter 的区别：那三个关键字后面跟表达式，不算新语句边界。
    // 没有它们，`return 42` 会被误判成「语句位置上的裸字面量」。
    static bool isStmtBoundary(TokenKind k) {
        if (k == TokenKind::RETURN || k == TokenKind::BREAK ||
            k == TokenKind::CONTINUE) return false;
        return k == TokenKind::LBRACE || canEndStatement(k);
    }

    // 返回 false 表示已写入 err（带行列），调用方应直接 return false。
    static bool checkTopLevelStmtPosition(const std::vector<Token>& toks,
                                          std::string& err) {
        // 只看**顶层**：函数体 / 类体 / 块内的语句由各自的解析路径负责，
        // 这个扫描不能进去 —— 进去就会把 `f := func(a) { return 42 }` 里那个
        // 42 误判成「语句位置上的字面量」。用花括号深度跟踪。
        // ⚠ 已知**未覆盖**：块内（depth>0）的同一形态仍漏检，例如
        //   `if true {⏎  42⏎}` VM rc=1 / native rc=0。判据在顶层已绿，
        //   块内要正确必须复制 Compiler 的语句分派（if/else/for/while/func 各自
        //   的块起点），风险高于收益 —— **挂账，未修**，由差分工具继续发现。
        //
        // 字符串与注释里的花括号**不会**干扰这个深度计数：Lexer 把 `"{"`
        // 整体产出成**一个** STRING token（tok.text 是去引号后的内容），
        // 注释根本不产出 token。实测 `s := "{"⏎42` 两端都 rc=1。
        int depth = 0;
        for (size_t i = 0; i < toks.size(); ++i) {
            const Token& t = toks[i];
            if (t.kind == TokenKind::LBRACE) { ++depth; continue; }
            if (t.kind == TokenKind::RBRACE) { if (depth > 0) --depth; continue; }
            if (depth != 0) continue;
            if (!isBareLiteralKind(t.kind)) continue;
            // 判定「这是新语句的开头」：程序第一个 token，或者前一个 token
            // 结束了一条语句。行首是**必要条件**不是充分条件 —— 续行同样在行首。
            if (i != 0) {
                const Token& prev = toks[i - 1];
                // 与前 token 同行：**默认**是同一表达式内（续行）。但「语句
                // 边界」（分号 / 右花括号 / 右括号 / 右方括号 / 值类 token）
                // 之后即使同行也是**新语句** —— 实测 `x := 5; 42` VM rc=1 `[1:8]`、
                // `if true { x := 1; } 42` VM rc=1 `[2:19]`，旧代码漏检。
                // return/break/continue 除外（后面跟表达式，见 isStmtBoundary）。
                if (prev.line == t.line && !isStmtBoundary(prev.kind)) continue;
                if (!canEndStatement(prev.kind)) continue; // 续行，合法
            }
            // tok.text 对 STRING 是**去引号后**的内容，Compiler 那份也用它 ——
            // 所以两边消息会一致（实测 VM 对 "s" 报的是「不该出现 s」）。
            // `kindToString` 是 Lexer 的**非 static** 成员（Lexer.hpp:871），
            // 这里按 Compiler 同一个写法用一个局部实例调用它，不删这条分支 ——
            // 删掉就等于在第二处实现里改动判据，超出本次修复的范围。
            Lexer kindlex;
            std::string shown = t.text.empty() ? kindlex.kindToString(t.kind)
                                                : t.text;
            err = "错误 [" + std::to_string(t.line) + ":" +
                  std::to_string(t.column) + "]: 这一行不该出现 " + shown +
                  "（它出现在语句位置上）。若它本该属于上一条语句，"
                  "多半是上一句少了收尾符号：检查这一行之前"
                  "每个 '(' 都有配对的 ')'、每个 '{' 都有配对的 '}'、"
                  "每个 '[' 都有配对的 ']'，以及上一句末尾的分号 ';'。";
            return false;
        }
        return true;
    }

    // ── 块内语句位置检查：裸字面量不能出现在块内语句位置（2026-10-06 补）──
    //
    // 顶层那份（checkTopLevelStmtPosition）只扫 depth==0，块内同一形态仍漏检：
    //     `if true {⏎  42⏎}`   VM rc=1 带行列   native rc=0 **静默跑过去**
    //（旧注释把它写成「要正确必须复制 Compiler 的语句分派，风险高于收益」。
    //  那个判断在 **token 层**是对的 —— 见下。）
    //
    // 为什么不在 token 层往 depth>0 扩：顶层那份靠「前一个 token 能不能结束
    //   语句」区分「新语句开头 / 续行」。块首 `{` 不在 canEndStatement 白名单
    //   里，因为 `{` 既可能是**块**的开始，也可能是 **map 字面量**的开始；把
    //   `{` 加进白名单，`x := {⏎ "k": 1 }` 里的 "k" 就会被误判成裸字面量
    //   （**误拒合法程序**，比漏检严重）。要区分两种 `{` 就得复制 Compiler 的
    //   语句分派 —— 那正是顶层注释里说「风险高于收益」的那条路。
    //
    // 走 AST：parser 已经把两种 `{` 分好了 —— BlockStmt 是块，MapExpr 是 map。
    //   所以这里直接走 AST，判据无歧义，也不需要复制任何分派。
    //
    // 范围与顶层那份**刻意一致**：只拦**裸字面量**（int/float/str/true/false/
    //   nil）。实测块内 VM 还会拒 `[1,2]` / `-1` / `(1)` / `1 + 2` 这些
    //   **非字面量 / 括号包裹**的表达式语句，native 仍接受 —— 那是**另一类**，
    //   本轮不碰，另记挂账（顶层那份也不管它们，两处范围一致才便于对照）。
    //
    // 顶层交给 checkTopLevelStmtPosition（它先跑，且覆盖 top-level），这里只
    //   处理 depth>0，避免同一形态两处判据重叠。
    static bool literalDisplayText(const ast::LiteralExpr* lit,
                                   std::string& out) {
        switch (lit->type) {
            case ast::LiteralExpr::Type::INT:
            case ast::LiteralExpr::Type::FLOAT:
            case ast::LiteralExpr::Type::STRING:
            case ast::LiteralExpr::Type::BOOL:
                out = lit->value;
                return true;
            case ast::LiteralExpr::Type::NONE:
                // ⚠ 不能直接用 lit->value：parser 给 NIL 填的是 "none"
                //   （parser.hpp primary()），而 VM（Compiler 的 token 检查）
                //   报的是 "nil"。两处消息必须逐字相同，所以这里按 VM 写。
                out = "nil";
                return true;
        }
        return false;
    }

    // 返回 false 表示已写入 err，调用方应直接 return false。
    static bool reportBareLiteral(const ast::LiteralExpr* lit,
                                  std::string& err) {
        std::string shown;
        if (!literalDisplayText(lit, shown)) return true;
        // 与 checkTopLevelStmtPosition / Compiler.hpp:3398 逐字相同的消息
        err = "错误 [" + std::to_string(lit->line) + ":" +
              std::to_string(lit->column) + "]: 这一行不该出现 " + shown +
              "（它出现在语句位置上）。若它本该属于上一条语句，"
              "多半是上一句少了收尾符号：检查这一行之前"
              "每个 '(' 都有配对的 ')'、每个 '{' 都有配对的 '}'、"
              "每个 '[' 都有配对的 ']'，以及上一句末尾的分号 ';'。";
        return false;
    }

    // 「这个 token 之后可以开始一条新语句」= 块首 `{` 或能结束上一条语句。
    // 比顶层那份多认一个 LBRACE —— 块首的 `{` 既不是续行也不是表达式的一部分。
    static bool startsStmtAfter(TokenKind k) {
        return k == TokenKind::LBRACE || canEndStatement(k);
    }

    // 括号在 parser 里是**透明**的（不建分组节点）：`(1)` 的 AST 与 `1` 完全
    // 一样是 LiteralExpr，但 VM 对 `(1)` 报的是**第一个 token** `(`（列号也在
    // `(` 上）。若不核对，native 会对 `(1)` 报「不该出现 1」—— 同 rc、消息不同，
    // 违反「两侧消息逐字相同」。所以要求字面量**就是该语句的第一个 token**。
    static bool isStmtFirstToken(const std::vector<Token>& toks,
                                 const ast::LiteralExpr* lit) {
        size_t k = toks.size();
        for (size_t i = 0; i < toks.size(); ++i) {
            if (toks[i].line == lit->line && toks[i].column == lit->column &&
                isBareLiteralKind(toks[i].kind)) {
                k = i;
                break;
            }
        }
        if (k == toks.size()) return false;   // 定位不到 -> 不报（宁漏勿错）
        if (k == 0) return true;
        const Token& prev = toks[k - 1];
        if (prev.line == lit->line) {
            // 同一行：默认是同一表达式内。但「语句边界」之后即使同行也是
            // 新语句 —— 实测 `if true { x := 1; 42 }` VM rc=1 `[1:18]`，
            // 旧代码只认块首 `{`，漏了 `;`。
            return isStmtBoundary(prev.kind);
        }
        return startsStmtAfter(prev.kind);    // 跨行：必须是「能开始新语句」
    }

    // ⚠ 本函数**自递归**（列表用内联 for 展开），不调用 checkBareLiteralInStmts：
    //   类体里「先声明、后内联定义」同一个成员会被 g++ 判成重载冲突
    //   （`cannot be overloaded with itself`）。自递归就不需要前置声明。
    static bool checkBareLiteralInStmt(const std::vector<Token>& toks,
                                       const ast::Stmt* s, int depth,
                                       std::string& err) {
        if (!s) return true;
        // 语句位置上的裸字面量：这就是要找的东西。depth==0 交给顶层那份。
        if (const auto* es = dynamic_cast<const ast::ExprStmt*>(s)) {
            if (depth > 0) {
                if (const auto* lit = dynamic_cast<const ast::LiteralExpr*>(
                        es->expression.get())) {
                    if (!isStmtFirstToken(toks, lit)) return true;
                    return reportBareLiteral(lit, err);
                }
                // 表达式里可能藏着 lambda（`f = func(){ 42 }`）—— 语句树
                // 走不到表达式内部，要单独下钻（缺口 B）。
                if (!checkLambdasInExpr(toks, es->expression.get(), depth, err))
                    return false;
            }
            return true;
        }
        // `f := func(){ 42 }` 是 ShortVarDeclStmt，值里藏着 lambda。
        if (const auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
            for (const auto& v : sv->values)
                if (!checkLambdasInExpr(toks, v.get(), depth, err))
                    return false;
            return true;
        }
        if (const auto* vs = dynamic_cast<const ast::VarStmt*>(s))
            return checkLambdasInExpr(toks, vs->initializer.get(), depth, err);
        if (const auto* rs = dynamic_cast<const ast::ReturnStmt*>(s))
            return checkLambdasInExpr(toks, rs->value.get(), depth, err);
        // 各种带块的语句：递归进去
        if (const auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
            for (const auto& c : b->statements)
                if (!checkBareLiteralInStmt(toks, c.get(), depth + 1, err))
                    return false;
            return true;
        }
        if (const auto* f = dynamic_cast<const ast::FuncStmt*>(s)) {
            if (f->body)
                for (const auto& c : f->body->statements)
                    if (!checkBareLiteralInStmt(toks, c.get(), depth + 1, err))
                        return false;
            return true;
        }
        if (const auto* cl = dynamic_cast<const ast::ClassStmt*>(s)) {
            if (cl->body)
                for (const auto& c : cl->body->statements)
                    if (!checkBareLiteralInStmt(toks, c.get(), depth + 1, err))
                        return false;
            return true;
        }
        if (const auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            if (!checkBareLiteralInStmt(toks, i->init.get(), depth, err))
                return false;
            if (!checkBareLiteralInStmt(toks, i->thenBranch.get(), depth, err))
                return false;
            return checkBareLiteralInStmt(toks, i->elseBranch.get(), depth, err);
        }
        if (const auto* w = dynamic_cast<const ast::WhileStmt*>(s))
            return checkBareLiteralInStmt(toks, w->body.get(), depth, err);
        if (const auto* fo = dynamic_cast<const ast::ForStmt*>(s)) {
            if (!checkBareLiteralInStmt(toks, fo->initializer.get(), depth, err))
                return false;
            return checkBareLiteralInStmt(toks, fo->body.get(), depth, err);
        }
        if (const auto* r = dynamic_cast<const ast::RangeStmt*>(s))
            return checkBareLiteralInStmt(toks, r->body.get(), depth, err);
        if (const auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            for (const auto& cc : sw->cases) {
                if (!cc.body) continue;
                for (const auto& c : cc.body->statements)
                    if (!checkBareLiteralInStmt(toks, c.get(), depth + 1, err))
                        return false;
            }
            return true;
        }
        if (const auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
            if (t->tryBlock)
                for (const auto& c : t->tryBlock->statements)
                    if (!checkBareLiteralInStmt(toks, c.get(), depth + 1, err))
                        return false;
            if (t->catchBlock)
                for (const auto& c : t->catchBlock->statements)
                    if (!checkBareLiteralInStmt(toks, c.get(), depth + 1, err))
                        return false;
            return true;
        }
        return true;
    }

    // 入口：整棵顶层语句表。定义在上面那个自递归函数**之后**，故无需前置声明。
    static bool checkBareLiteralInStmts(
            const std::vector<Token>& toks,
            const std::vector<std::unique_ptr<ast::Stmt>>& stmts, int depth,
            std::string& err) {
        for (const auto& sp : stmts) {
            if (!sp) continue;
            if (!checkBareLiteralInStmt(toks, sp.get(), depth, err))
                return false;
        }
        return true;
    }

    // 下钻**表达式**找 lambda：`f := func(){ 42 }` 的 lambda 体在表达式
    //   内部（ShortVarDeclStmt 的 value），语句树走不到 ⇒ 漏检（缺口 B）。
    //   找到 lambda 就检查它的体（BlockStmt），递归回 checkBareLiteralInStmt。
    //
    // 定义在 checkBareLiteralInStmt **之后**，故可直接调用它（无需前置声明）。
    // ⚠ 只找 lambda，不检查表达式里的一般裸字面量 —— 那是另一类（见挂账）。
    static bool checkLambdasInExpr(const std::vector<Token>& toks,
                                    const ast::Expr* e, int depth,
                                    std::string& err) {
        if (!e) return true;
        if (const auto* lam = dynamic_cast<const ast::LambdaExpr*>(e)) {
            if (lam->body)
                for (const auto& c : lam->body->statements)
                    if (!checkBareLiteralInStmt(toks, c.get(), depth + 1, err))
                        return false;
            return true;                 // params 是标识符，不含表达式
        }
        if (const auto* m = dynamic_cast<const ast::MemberExpr*>(e))
            return checkLambdasInExpr(toks, m->object.get(), depth, err);
        if (const auto* ix = dynamic_cast<const ast::IndexExpr*>(e)) {
            return checkLambdasInExpr(toks, ix->object.get(), depth, err) &&
                   checkLambdasInExpr(toks, ix->index.get(), depth, err);
        }
        if (const auto* rc = dynamic_cast<const ast::RecvExpr*>(e))
            return checkLambdasInExpr(toks, rc->channel.get(), depth, err);
        if (const auto* ty = dynamic_cast<const ast::TypeExpr*>(e))
            return checkLambdasInExpr(toks, ty->elem.get(), depth, err);
        if (const auto* mc = dynamic_cast<const ast::MakeChanExpr*>(e)) {
            return checkLambdasInExpr(toks, mc->elemType.get(), depth, err) &&
                   checkLambdasInExpr(toks, mc->capacity.get(), depth, err);
        }
        if (const auto* sl = dynamic_cast<const ast::SliceExpr*>(e)) {
            return checkLambdasInExpr(toks, sl->object.get(), depth, err) &&
                   checkLambdasInExpr(toks, sl->low.get(), depth, err) &&
                   checkLambdasInExpr(toks, sl->high.get(), depth, err);
        }
        if (const auto* id = dynamic_cast<const ast::IncDecrExpr*>(e))
            return checkLambdasInExpr(toks, id->target.get(), depth, err);
        if (const auto* un = dynamic_cast<const ast::UnaryExpr*>(e))
            return checkLambdasInExpr(toks, un->operand.get(), depth, err);
        if (const auto* bi = dynamic_cast<const ast::BinaryExpr*>(e)) {
            return checkLambdasInExpr(toks, bi->left.get(), depth, err) &&
                   checkLambdasInExpr(toks, bi->right.get(), depth, err);
        }
        if (const auto* as = dynamic_cast<const ast::AssignExpr*>(e)) {
            return checkLambdasInExpr(toks, as->target.get(), depth, err) &&
                   checkLambdasInExpr(toks, as->value.get(), depth, err);
        }
        if (const auto* ca = dynamic_cast<const ast::CallExpr*>(e)) {
            if (!checkLambdasInExpr(toks, ca->callee.get(), depth, err))
                return false;
            for (const auto& a : ca->arguments)
                if (!checkLambdasInExpr(toks, a.get(), depth, err))
                    return false;
            return true;
        }
        if (const auto* te = dynamic_cast<const ast::TernaryExpr*>(e)) {
            return checkLambdasInExpr(toks, te->cond.get(), depth, err) &&
                   checkLambdasInExpr(toks, te->thenE.get(), depth, err) &&
                   checkLambdasInExpr(toks, te->elseE.get(), depth, err);
        }
        if (const auto* mp = dynamic_cast<const ast::MapExpr*>(e)) {
            for (const auto& kv : mp->entries) {
                if (!checkLambdasInExpr(toks, kv.first.get(), depth, err))
                    return false;
                if (!checkLambdasInExpr(toks, kv.second.get(), depth, err))
                    return false;
            }
            return true;
        }
        if (const auto* li = dynamic_cast<const ast::ListExpr*>(e)) {
            for (const auto& el : li->elements)
                if (!checkLambdasInExpr(toks, el.get(), depth, err))
                    return false;
            return true;
        }
        return true;   // LiteralExpr / VariableExpr：叶子，无子表达式
    }

    // ── P0-2：除数为字面量 0 的编译期拦截 ─────────────────────────────
    //
    // VM 侧这条检查在 SemanticAnalyzer 里。⚠ **2026-10-05 更正**：本函数原先
    // 写着「native **不走** SemanticAnalyzer（两条前端只共享 Lexer）」——
    // **那句话已陈旧**。NativeBackend 上面 :85 早就改成方案 (a)「复用 VM 的
    // SemanticAnalyzer」，实测「变量未声明 / 除零字面量 / 裸函数名」在 native
    // 上都是 rc=1 且与 VM 同一条消息。⇒ P0-2 这份拦截**现在是可以省掉的
    // 重复**，留着无害；**未删，挂账** —— 删它要另立判据，不能顺手做。
    //
    // 判据与消息必须与 SemanticAnalyzer 里那份**逐字相同**：这是同一个规则的
    // 两处实现（各自前端里唯一的一份），改一处必须同时改另一处。
    //
    // 位置取右操作数自己的 line/column —— 解析器给 LiteralExpr 填好了
    // （parser.hpp primary()），所以报出来的行列与 VM 完全一致。
    // `x /= 0` 由 parser 降级成 op 为 "/" 的 BinaryExpr，一并命中。
    static void checkLiteralZeroDivisor(const ast::Expr* r) {
        if (!r) return;
        // 一元负号：`1 / -0` 同样是除零
        if (const auto* u = dynamic_cast<const ast::UnaryExpr*>(r)) {
            if (u->op == "-") { checkLiteralZeroDivisor(u->operand.get()); return; }
        }
        const auto* lit = dynamic_cast<const ast::LiteralExpr*>(r);
        if (!lit) return;
        bool zero = false;
        if (lit->type == ast::LiteralExpr::Type::INT)
            zero = std::strtoll(lit->value.c_str(), nullptr, 10) == 0;
        else if (lit->type == ast::LiteralExpr::Type::FLOAT)
            zero = std::strtod(lit->value.c_str(), nullptr) == 0.0;
        if (!zero) return;
        // LiteralExpr::clone() 不搬 line/column，被克隆过的节点这里读到 0。
        // 那种情况下宁可退回 [行:0]，也不报 [0:0]。
        const int ln = lit->line;
        const int cl = lit->column;
        throw std::runtime_error(
            "错误 [" + std::to_string(ln) + ":" + std::to_string(cl) + "]: "
            "除数是字面量 0：除零是错误，不能静默返回 0"
            "（C++ 中整数除零是未定义行为）");
    }

    // 字符串字面量的发射。
    //
    // ≤7 字节走 EkoValue 的内联串（SSO），一次分配都没有；更长的字面量
    // 每求值一次就 `new EkoStr` + `std::string::assign`（16 字节已超过
    // libstdc++ 的 15 字节 SSO，等于两次堆分配）。字面量是不可变的，
    // 同一调用点完全没必要重复分配 —— 发成函数级 static 单例，
    // 首次构造后只剩一次 magic-static 的 guard 检查。
    static std::string emitStrLiteral(const std::string& s) {
        if (s.size() <= 7)
            return "EkoValue::string_(\"" + escape(s) + "\")";
        return "([]() -> const EkoValue& { static const EkoValue __eko_lit = "
               "EkoValue::string_(\"" + escape(s) + "\"); return __eko_lit; }())";
    }

    // 若 callee（C++ 名）是已特化的本 TU 函数，按签名发调用并写 out。
    // 返回 false 表示「不是特化函数」，调用方走原来的装箱路径。
    bool emitSpecializedCall(const std::string& callee, const ast::CallExpr& c, EmitRes& out) {
        auto sigIt = funcSigs_.find(callee);
        if (sigIt == funcSigs_.end() || !sigIt->second.specialized) return false;
        const FuncSig& sig = sigIt->second;
        std::string sargs;
        for (size_t i = 0; i < c.arguments.size(); ++i) {
            if (i) sargs += ", ";
            EmitRes a = emitExprRaw(*c.arguments[i]);
            int pk = (i < sig.params.size()) ? sig.params[i] : K_NONNUM;
            if (pk == K_INT) {
                if (a.kind == EmitRes::NUM)
                    sargs += a.isInt ? a.code : ("static_cast<long long>(" + a.code + ")");
                else
                    sargs += "(" + wrapVal(a) + ").asInt()";
            } else if (pk == K_FLOAT) {
                if (a.kind == EmitRes::NUM)
                    sargs += a.isInt ? ("static_cast<double>(" + a.code + ")") : a.code;
                else
                    sargs += "(" + wrapVal(a) + ").asNum()";
            } else {
                sargs += wrapVal(a);
            }
        }
        std::string call = callee + "(" + sargs + ")";
        if (sig.ret == K_INT)        out = { call, EmitRes::NUM, true };
        else if (sig.ret == K_FLOAT) out = { call, EmitRes::NUM, false };
        else                         out = { call, EmitRes::VALUE };
        return true;
    }

    // ── 表达式生成（带类型标记）───────────────────
    EmitRes emitExprRaw(const ast::Expr& e) {
        if (auto* l = dynamic_cast<const ast::LiteralExpr*>(&e)) {
            if (l->type == ast::LiteralExpr::Type::INT)
                // 原生 long long 字面量，**不再**加 ".0" 降成 double：
                // 降了以后 7/2 会算成 3.5，而语言要求 int 整除得 3。
                // 加 LL 后缀是为了大整数不溢出。
                return { l->value + "LL", EmitRes::NUM, true };
            if (l->type == ast::LiteralExpr::Type::FLOAT)
                return { l->value, EmitRes::NUM, false };
            if (l->type == ast::LiteralExpr::Type::BOOL)
                return { std::string("EkoValue::boolean_(") + (l->value == "true" ? "true" : "false") + ")", EmitRes::VALUE };
            if (l->type == ast::LiteralExpr::Type::STRING)
                return { emitStrLiteral(l->value), EmitRes::VALUE };
            return { "EkoValue::nil_()", EmitRes::VALUE }; // NONE
        }
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(&e)) {
            // ── M1 / G1：函数名当**值**（不是调用）────────────────────
            //
            // G1 之前这里一律发成裸 C++ 名：`add` → `add`，而 `add` 在生成
            // 代码里是个 `void`-ish 的函数对象，套进 `var g = add` 就成了
            // 「函数指针赋给 EkoValue」，g++ 直接编译失败。M0 时语义分析器
            // 先把它拦成编译错误，native 从没走到这里；G1 落地后必须给出
            // 真正的函数值。
            //
            // 发射形状：`eko_func_named("add", 2, [](const std::vector<EkoValue>& a){...})`
            // —— 一个把 vector 拆成具名形参的 adapter。**必须逐字同名**：
            // eko_runtime.h 里 eko_func_named / eko_call_value / eko_method_value
            // 是唯一定义处，这里只拼调用。
            //
            // 判据是「这个名字在本 TU 里是个已定义的顶层函数」。
            // builtin / struct 构造器 / 类名**不走这里**：它们的处理在下面
            // 各自分支里，且形状不同（内建是固定名字的 wrapper）。
            // 判据 = 「是个顶层函数」且「当前作用域里没有同名变量遮住它」。
            //
            // 后半个条件不能省：`func f(a){ var f := 1  return f }` 里 f 既是
            // 顶层函数名也是局部量。只判前者会发出函数值 —— 而局部 f 在 C++
            // 里是 `long long f = 1`，函数值分支被跳过、`a[0]` 里的形参 f 也
            // 影子不赢顶层 f，于是整个函数的算术全错，且**编译得过**。
            // varVisible 查的是 params + globals + 所有在途 varScopes，
            // 正好是「C++ 里名字会被局部量吃掉」的全部情形。
            if (isTopLevelFunc(v->name) && !varVisible(v->name)) {
                // 发射的 C++ 名要走 vname（模块前缀）**并**处理 main 改名。
                std::string cppName = vname(v->name);
                if (!userMainName.empty() && v->name == userMainName)
                    cppName = "eko_main";
                return { "eko_func_named(\"" + escape(v->name) + "\", " +
                              std::to_string(topFuncArity(v->name)) +
                              ", [](const std::vector<EkoValue>& a) -> EkoValue { return " +
                              cppName + "(" + adapterArgs(topFuncArity(v->name)) +
                              "); })",
                         EmitRes::VALUE };
            }
            // 只有「可证明恒为 int」或「恒为 float」才走未装箱特化；仅知道它是
            // 数值但 int/float 不定时必须装箱，否则除法的截断行为会与 VM 分歧。
            // 判定用**源码名**（analyze 的键），发射用**改名后**的名字：
            // 模块顶层量在 C++ 里叫 math__PI，模块体内却写作 PI。
            std::string n = vname(v->name);
            if (intVars.count(v->name))  return { n, EmitRes::NUM, true };
            if (floatVars.count(v->name)) return { n, EmitRes::NUM, false };
            return { n, EmitRes::VALUE };
        }
        // ── M1 / G1：函数字面量 `func(a, b) { ... }` ────────────────────
        //
        // 发成一个 `[&]` 捕获的 C++ lambda 装进 EkoFunc。
        //
        // `[&]` 而不是 `[=]`：VM 侧的 upvalue 是**共享单元**（引用语义），
        // `[&]` 捕获的也是外层同一个 C++ 变量，两边同语义。用 `[=]` 会拷一份
        // 快照，于是
        //     n := 0
        //     f := func() { n = n + 1 }
        //     f()  f()  print(n)      // VM 给 2，native 给 0
        // —— 这正是 Object.hpp:496 记的那个「快照 vs 共享」的坑，不能重蹈。
        //
        // 逃逸（lambda 被 return / 存进变量后带出定义它的栈帧）与
        // emitNestedFunc 同一套限制，且同样在上方报错而不是生成 UB 代码。
        if (auto* lam = dynamic_cast<const ast::LambdaExpr*>(&e)) {
            return { emitLambda(*lam), EmitRes::VALUE };
        }
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(&e)) {
            EmitRes op = emitExprRaw(*u->operand);
            if (u->op == "-") {
                if (op.kind == EmitRes::NUM) return { "(-" + op.code + ")", EmitRes::NUM, op.isInt };
                return { "eko_neg(" + wrapVal(op) + ")", EmitRes::VALUE };
            }
            return { "eko_not(" + wrapVal(op) + ")", EmitRes::VALUE };
        }
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(&e)) {
            // 字符串字面量拼接在编译期折叠（"ab" + "cd" → "abcd"）。
            if (b->op == "+") {
                std::string folded;
                if (foldStringConcat(b, folded))
                    return { emitStrLiteral(folded), EmitRes::VALUE };
            }
            EmitRes L = emitExprRaw(*b->left);
            EmitRes R = emitExprRaw(*b->right);
            static const std::set<std::string> arith = {"+","-","*","/","%"};
            if (arith.count(b->op)) {
                bool bothNum = (L.kind == EmitRes::NUM && R.kind == EmitRes::NUM);
                // `/` 和 `%` **一律**回装箱路径，不能折叠成裸 C++ 运算符。
                //
                // eko_div / eko_mod 里有「除零返回 0」的保护（对齐两个 VM 的
                // 除零保护，语言整体不用 IEEE 的 ±Inf/NaN）。裸的 C++ 运算是
                // (1LL) / (0LL) —— 硬件整数除零，进程被 SIGFPE 直接打死
                // （0xC0000094）；浮点那边是 IEEE ±Inf，同样不是语言的 0。
                // 折叠路径等于把算术语义复制了第二份却漏掉了保护，于是
                // `print(1 / 0)` 在 native 上崩溃、在 VM 上打印 0。
                //
                // 这不是「少覆盖了一个测试」能解决的：只要折叠还在，除零保护
                // 就必然漏。+ - * 在两个数值之间没有额外规则，折叠是安全的。
                if (bothNum && b->op != "/" && b->op != "%") {
                    // 两侧同为 int → 原生 long long 运算；否则走 double。
                    return { "((" + L.code + ") " + b->op + " (" + R.code + "))",
                             EmitRes::NUM, L.isInt && R.isInt };
                }
                static const std::map<std::string,std::string> fn = {
                    {"+","eko_add"},{"-","eko_sub"},{"*","eko_mul"},{"/","eko_div"},{"%","eko_mod"}};
                // P0-2：除数是字面量 0 就在**发射前**拦下，别让它退化成运行期
                // panic。放在这里而不是另写一趟 AST 遍历，是因为这个分支本来
                // 就已经是 `/` 与 `%` 的唯一收口点。
                if (b->op == "/" || b->op == "%")
                    checkLiteralZeroDivisor(b->right.get());
                // `%` 走 eko_mod 而不是 std::fmod：语言的 % 是「先各自向零截断成
                // 整数再取余、结果恒为整数」—— 7.5 % 2 == 1 而 fmod(7.5,2)==1.5，
                // -7.5 % 2 == -1 而 fmod 给 -1.5。这个折叠分支以前真的用过 fmod，
                // 两端都给错值，只是 7.5 % 2 的错值不会被 print 当场拆穿。
                return { fn.at(b->op) + "(" + wrapVal(L) + ", " + wrapVal(R) + ")", EmitRes::VALUE };
            }
            static const std::set<std::string> cmp = {"==","!=","<","<=",">",">="};
            if (cmp.count(b->op)) {
                // 两端都是数值 → 直接原生比较，结果是 C++ bool（可在 if/while 中原生使用）
                if (L.kind == EmitRes::NUM && R.kind == EmitRes::NUM)
                    return { "((" + L.code + ") " + b->op + " (" + R.code + "))", EmitRes::BOOL };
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
            // `x.M(args)` 是**方法调用**，不是「读 x.M 再当函数调」。
            //
            // 以前这里落到下面的 emitExprVal(callee) 分支，生成
            //     eko_get(x, "M")(args)
            // —— C++ 里不存在这种语法，g++ 直接编译失败。所以 class 的方法
            // 在 native 侧从来没跑起来过（VM 侧也是坏的，两边一致地坏）。
            //
            // 走 eko_method_call：按接收者的 `__type` 在注册表里查，和 VM 的
            // OP_METHOD_CALL 同一套语义。模块成员（`math.add`）不走这里 ——
            // 上面 modulePrefix 那条分支已经把 `math.add` 静态映射成
            // `math__add` 了，比运行期查表更直接。
            if (auto* mem = dynamic_cast<const ast::MemberExpr*>(c->callee.get())) {
                // 模块成员不走这里：`math.add` 已经在下面的 modulePrefix 分支
                // 里被静态映射成 `math__add`，比运行期查表更直接。所以要先
                // 排除「接收者就是个模块名」的情况。
                const ast::VariableExpr* recvVar =
                    dynamic_cast<const ast::VariableExpr*>(mem->object.get());
                bool isModuleMember = recvVar && modulePrefix.count(recvVar->name) > 0;
                if (!isModuleMember) {
                    std::ostringstream call;
                    call << "eko_method_call(" << emitExprVal(*mem->object)
                         << ", \"" << escape(mem->member) << "\", std::vector<EkoValue>{";
                    for (size_t i = 0; i < c->arguments.size(); ++i) {
                        if (i) call << ", ";
                        call << emitExprVal(*c->arguments[i]);
                    }
                    call << "})";
                    return { call.str(), EmitRes::VALUE };
                }
            }
            std::string callee;
            if (auto* ve = dynamic_cast<const ast::VariableExpr*>(c->callee.get())) {
                std::string name = ve->name;
                // 内建必须显式映射：漏掉一个就会把名字原样吐进 C++，比如
                // int(x) 变成 C 风格转换 int(EkoValue) 直接编译失败。
                if (name == "print")          callee = "eko_println";
                else if (name == "input")     callee = "eko_input";
                else if (name == "len")       callee = "eko_len";
                else if (name == "cap")       callee = "eko_cap";  // 06 报告 L1：读真实容量，不再映射成 eko_len
                else if (name == "has")       callee = "eko_has";
                else if (name == "int")       callee = "eko_int";
                else if (name == "float64")   callee = "eko_float";
                else if (name == "string")    callee = "eko_string";
                else if (name == "append")    callee = "eko_append";
                // delete 必须映射：名字原样吐进 C++ 会撞上 C++ 的 delete
                // 运算符，g++ 报 "type 'struct EkoValue' argument given to
                // 'delete', expected pointer"。与上面 socket 一组同理。
                else if (name == "delete")    callee = "eko_map_delete";
                // socket 一组。recv / send / close **必须**映射：漏掉任何一个
                // 都会把名字原样吐进 C++，而 winsock2.h 里的 recv/send 恰好
                // 声明成了能通过编译的形状，于是错误会推迟到运行期（把 EkoValue
                // 当 const char* 用），表现为随机崩溃而不是编译错误。close 更
                // 隐蔽：g++ 会主动建议 fclose，静默换成文件操作。
                else if (name == "listen")    callee = "eko_listen";
                else if (name == "dial")      callee = "eko_dial";
                else if (name == "accept")    callee = "eko_accept";
                else if (name == "recv")      callee = "eko_recv";
                else if (name == "send")      callee = "eko_send";
                else if (name == "close") {
                    // close(c) 有两个重载，NATIVE 侧必须区分：
                    //   · channel  → eko_chan_close（置 closed + 唤醒等待者）
                    //   · socket   → eko_close（原来的行为）
                    // VM 侧也是按值类型分派的：close 在 channel 上走 OP_CHAN_CLOSE，
                    // 在 socket 上走 OP_SOCK_CLOSE。之前这里一律映射 eko_close
                    // （socket 版），channel 的 close 会被丢进 socket 路径做类型
                    // 误判。用 eko_close_any 在**运行期**按 tag 分派，静态类型
                    // 推不出来时也不会走错。
                    callee = "eko_close_any";
                }
                else if (name == "port")      callee = "eko_port";
                // 协程控制内建。yield 无参、tasks 无参，所以下面 emitExprRaw
                // 走的 `callee + "()"` 分支正好对上。语义对齐 VM 的 OP_YIELD
                // （让出调度）与 Scheduler::activeTasks()。
                else if (name == "yield")     callee = "eko_yield";
                else if (name == "tasks")     callee = "eko_tasks";
                // （历史注记：这里曾经没有 split —— 那条注释说「VM 里不存在
                // 这个内建，映射到未定义的 eko_split 会在链接期炸」。2026-10
                // 本批落地 H5 字符串库后 split 已是真正的内建，映射见下层。）
                else if (name == "main")     callee = "eko_main";
                // struct 构造。**必须留在同一条 else-if 链里**，不能另起一个
                // `if (name == "new") { ... }` 语句 —— 那会把后面的
                //     else if (mathFns()...) / else callee = name;
                // 改成挂在新 if 底下，于是链条前半段已经设好的 callee
                // （int -> eko_int、len -> eko_len、has -> eko_has …）会被
                // 末尾的 `callee = name` **整个覆盖回原名**。
                // 症状极难认：整条内建映射静默失效，生成代码里出现
                // `int(x)` / `len(m)`，g++ 报的却是
                //     invalid cast from type 'EkoValue' to type 'int'
                // 且指向 prelude 里的 floor/ceil/trunc，与本改动毫无关系。
                //
                // `new` 尤其不能落到末尾兜底：它是 C++ 关键字，`new(P)`
                // 会被 g++ 当成真正的 new 表达式。
                else if (name == "new") {
                    if (c->arguments.size() != 1)
                        throw std::runtime_error(
                            "native backend: new() 需要恰好 1 个类型名实参");
                    auto* nve = dynamic_cast<const ast::VariableExpr*>(
                        c->arguments[0].get());
                    if (!nve)
                        throw std::runtime_error(
                            "native backend: new() 的实参必须是 struct 类型名");
                    return { emitStructNew(nve->name), EmitRes::VALUE };
                }
                // panic(v)：P0-1。**必须映射** —— 名字原样吐进 C++ 就是
                // `panic(...)`，而 eko_runtime.h 里没有全局 panic，g++ 报
                // `'panic' was not declared in this scope`（这就是 P0-1 的成因）。
                //
                // 空参 `panic()` 也走这里：eko_panic 的 v 缺省为 nil，
                // 与 VM 侧 Compiler.hpp 的 panic 分支一致（Go 里 `panic()`
                // 等价于 panic(nil)，仍然终止）。两侧文案同为 `panic: nil`。
                else if (name == "panic")   callee = "eko_panic";
                // assert(cond, msg)：条件为假时 panic。
                // 需要特殊处理：eko_assert 需要三个参数（cond, msg, line），
                // 而 callee 映射只会生成两个参数的调用。
                else if (name == "assert") {
                    if (c->arguments.size() < 1)
                        throw std::runtime_error(
                            "native backend: assert() 需要至少 1 个参数");
                    // 获取行号（从第一个参数的 AST 节点）
                    long long line = c->arguments[0]->line;
                    std::string call = "eko_assert(" + emitExprVal(*c->arguments[0]);
                    if (c->arguments.size() >= 2) {
                        call += ", " + emitExprVal(*c->arguments[1]);
                    } else {
                        call += ", EkoValue::string_(\"assertion failed\")";
                    }
                    call += ", " + std::to_string(line) + ")";
                    return { call, EmitRes::VALUE };
                }
                // P()：struct 类型的零参构造
                else if (structFields.count(name) && c->arguments.empty()) {
                    return { emitStructNew(name), EmitRes::VALUE };
                }
                // 标准库内建（正则 / JSON，06 报告 L14 / L15）。VM 侧由
                // op_native1/2/3 在 libm 表未命中时转到 stdlibCall；这里映射到
                // eko_runtime.h 的同名实现，两份语义逐条对齐（见各自段说明）。
                // arity 不在这里查：传错个数会生成 eko_regex_match(a, b, c)
                // 这种 C++ 编译错误，与下面的 mathFns 同口径。
                else if (name == "regex_match")    callee = "eko_regex_match";
                else if (name == "regex_search")   callee = "eko_regex_search";
                else if (name == "regex_find")     callee = "eko_regex_find";
                else if (name == "regex_replace")  callee = "eko_regex_replace";
                else if (name == "json_parse")     callee = "eko_json_parse";
                else if (name == "json_stringify") callee = "eko_json_stringify";
                // H5 字符串库 / H10 深拷贝 / M11 / M10（06 号报告本批）。
                // 实现全在 eko_runtime.h（ekolib 同名函数 + eko_stdlib_native
                // 纯函数层），与 VM 侧 eko_stdlib_vm::stdlibCall 逐条对齐。
                // `join` 的名字被两个语义共用（协程 join(task) / 字符串
                // join(arr, sep)），见 Builtins.hpp 名单处注释：这里只吃
                // **2 参**形态，其余实参个数当场给清晰编译错误 —— 与
                // assert / new 的特判同款（`join(t)` 单参形态在本后端没有
                // 发射通道，改动前也是生成未声明名 `join(...)` 的烂报错）。
                else if (name == "split")         callee = "eko_split";
                else if (name == "replace")       callee = "eko_replace";
                else if (name == "trim")          callee = "eko_trim";
                else if (name == "contains")      callee = "eko_contains";
                else if (name == "indexOf")       callee = "eko_index_of";
                else if (name == "toUpper")       callee = "eko_to_upper";
                else if (name == "toLower")       callee = "eko_to_lower";
                else if (name == "startsWith")    callee = "eko_starts_with";
                else if (name == "endsWith")      callee = "eko_ends_with";
                else if (name == "parseInt")      callee = "eko_parse_int";
                else if (name == "parseFloat")    callee = "eko_parse_float";
                else if (name == "substring")     callee = "eko_substring";
                else if (name == "copy")          callee = "eko_deep_copy";
                else if (name == "rand")          callee = "eko_rand";
                else if (name == "now")           callee = "eko_now";
                else if (name == "sort")          callee = "eko_sort";
                else if (name == "readFile")      callee = "eko_read_file";
                else if (name == "writeFile")     callee = "eko_write_file";
                else if (name == "appendFile")    callee = "eko_append_file";
                else if (name == "exists")        callee = "eko_exists";
                else if (name == "join") {
                    if (c->arguments.size() != 2)
                        throw std::runtime_error(
                            "native backend: 本后端只支持 join(arr, sep) 恰好 2 个实参"
                            "（协程 join(task) 是 VM 专属内建）");
                    callee = "eko_join_arr";
                }
                // libm 内建放最后（用表而不是继续加 else if）：19 个名字
                // 串成 if 链会淹没上面那 8 行真正需要解释的映射。
                // arity 不在这里查 —— 传错个数会生成 eko_sqrt(a, b) 这种
                // C++ 编译错误，信息已经足够清楚。
                else if (mathFns().count(name)) callee = mathFns().at(name);
                // ── M1 / G1：`g(args)` —— g 是一个装在变量里的函数值 ──────
                //
                // 走到这里说明：既不是内建、也不是模块成员、也不是顶层函数名。
                // 那 g 就**一定是个变量**，而它被调用这件事在 eko 里只有一种
                // 意思：它装着一个函数值（G1 之前这种写法根本编不出来，
                // 所以「变量当被调方」在这条链上第一次成立）。
                //
                // 判据用 varVisible 而不是「不是全局」：形参、局部量、顶层量
                // 都要算上。varVisible 查的正是「这个名字在 C++ 里是一个
                // 变量」的全部情形。
                //
                // 为什么不直接落到末尾的 `callee = name`：那样会生成
                //     g(EkoValue::integer(1LL), ...)
                // 而 C++ 里 g 是 `EkoValue`，g++ 报
                //     no match for call to '(EkoValue) (EkoValue)'
                // 这条消息经 main.cpp 的翻译层变成「试图调用一个不可调用的值」，
                // 看着像「eko 不支持可变调用」，而真实原因是**少发了一个
                // eko_call_value** —— 一句会误导人去改语言的提示。
                else if (varVisible(name) && !isNativeCallableName(name)) {
                    std::string vals = "eko_call_value(" + emitExprVal(*ve) +
                                       ", std::vector<EkoValue>{";
                    for (size_t i = 0; i < c->arguments.size(); ++i) {
                        if (i) vals += ", ";
                        vals += emitExprVal(*c->arguments[i]);
                    }
                    vals += "})";
                    return { vals, EmitRes::VALUE };
                }
                // 用户函数。必须走 vname：模块体里的裸名 `add(...)` 要变成
                // `math__add(...)`，与定义/前向声明同一套改名规则。
                else                          callee = vname(name);
            } else if (auto* idx = dynamic_cast<const ast::IndexExpr*>(c->callee.get())) {
                // ── M1 / G1：`v["k"](args)` / `v[i](args)` ────────────────
                //
                // 以前 callee 是裸表达式，拼出来是 `eko_index(v, "add")(3, 4)`
                // —— C++ 里不存在这种语法，g++ 直接编译失败。这是「可变调用
                // 解析器不接受」在 native 侧的**第二层**症状：第一层是语义
                // 分析器先把函数名当值拦掉（已撤），第二层是这里的发射。
                //
                // 判据分两类，必须区分：
                //   · 被调者是**字面量字符串下标** → 走 eko_call_value，
                //     因为 eko_index 在 miss 时已经能返回绑定方法（eko_method_value）。
                //   · 被调者是**函数名**（`math.add(...)` 那条 modulePrefix
                //     分支已在上面处理掉）→ 也走 eko_call_value，此时
                //     eko_index 取到的是 eko_func_named 造的函数值。
                // 两种都能落到 eko_call_value 上，所以统一走它，不再判断形状 ——
                // 判断形状反而会漏掉「下标是变量」的 `v[n](args)`。
                //
                // 为什么必须与 `x.M(args)` 分开：那条路的接收者是 x，
                // 由 eko_method_call 负责；这里接收者是**被调的值自己**，
                // 由 eko_call_value 负责。混起来会多传一个 self。
                (void)idx;
                std::string vals;
                vals += emitExprVal(*c->callee);
                vals += ", std::vector<EkoValue>{";
                for (size_t i = 0; i < c->arguments.size(); ++i) {
                    if (i) vals += ", ";
                    vals += emitExprVal(*c->arguments[i]);
                }
                vals += "}";
                return { "eko_call_value(" + vals + ")", EmitRes::VALUE };
            } else if (auto* memv = dynamic_cast<const ast::MemberExpr*>(c->callee.get())) {
                // 同上：`v.k(args)` 且 v 不是模块名。
                //
                // 走到这里说明 modulePrefix 那条分支没命中（否则上面已经返回了），
                // 所以 v 是普通表达式：eko_get 在 miss 时会返回绑定方法，
                // 命中时返回字段值。两种都由 eko_call_value 收口。
                //
                // **模块成员必须在这里再排除一次**：上面那段 `isModuleMember`
                // 判断只挡住了 `eko_method_call` 那条路，没挡住本分支。
                // `math.add(10, 20)` 于是被发成
                //     eko_call_value(math__add, {10, 20})
                // 而 math__add 是个 **C++ 函数**不是 EkoValue，g++ 报
                // `invalid initialization of reference of type 'const EkoValue&'
                // from expression of type 'EkoValue(EkoValue, EkoValue)'`
                // （实测 test_import / test_native_gaps）。模块成员必须原样
                // 落到末尾的 `callee + "(" + args + ")"`。
                if (auto* recvVar = dynamic_cast<const ast::VariableExpr*>(
                        memv->object.get());
                    recvVar && modulePrefix.count(recvVar->name) > 0) {
                    callee = emitExprVal(*c->callee);
                    {
                        EmitRes spec;
                        if (emitSpecializedCall(callee, *c, spec)) return spec;
                    }
                    std::string margs;
                    for (size_t i = 0; i < c->arguments.size(); ++i) {
                        if (i) margs += ", ";
                        margs += emitExprVal(*c->arguments[i]);
                    }
                    return { callee + "(" + margs + ")", EmitRes::VALUE };
                }
                std::string vals;
                vals += emitExprVal(*c->callee);
                vals += ", std::vector<EkoValue>{";
                for (size_t i = 0; i < c->arguments.size(); ++i) {
                    if (i) vals += ", ";
                    vals += emitExprVal(*c->arguments[i]);
                }
                vals += "}";
                return { "eko_call_value(" + vals + ")", EmitRes::VALUE };
            } else if (auto* lamv = dynamic_cast<const ast::LambdaExpr*>(c->callee.get())) {
                // `func(a,b){...}(1,2)` —— 立即调用函数字面量。
                (void)lamv;
                std::string vals;
                vals += emitLambda(*lamv);
                vals += ", std::vector<EkoValue>{";
                for (size_t i = 0; i < c->arguments.size(); ++i) {
                    if (i) vals += ", ";
                    vals += emitExprVal(*c->arguments[i]);
                }
                vals += "}";
                return { "eko_call_value(" + vals + ")", EmitRes::VALUE };
            } else {
                callee = emitExprVal(*c->callee);
            }
            // ── 形参/返回去装箱：调用点按推断出的签名拆箱 ──
            // callee 是 C++ 名（顶层函数就是源码名；模块函数已在
            // `callee = vname(name)` 里变成 math__add）。
            {
                EmitRes spec;
                if (emitSpecializedCall(callee, *c, spec)) return spec;
            }
            std::string args;
            for (size_t i = 0; i < c->arguments.size(); ++i) {
                if (i) args += ", ";
                args += emitExprVal(*c->arguments[i]);
            }
            return { callee + "(" + args + ")", EmitRes::VALUE };
        }
        if (auto* idx = dynamic_cast<const ast::IndexExpr*>(&e)) {
            return { "eko_index(" + emitExprVal(*idx->object) + ", " + emitExprVal(*idx->index) + ")", EmitRes::VALUE };
        }
        // 造 channel：`make(chan T, n)` 与 `chan(T, n)` 归一成同一个 MakeChanExpr
        // （ast.hpp:220）。元素类型 T **不参与运行期**（channel 不按类型分槽，
        // 与 VM 的 op_chan_make 一致，它也只读 size），只有 capacity 有用。
        // 省略 capacity = 无缓冲，补常量 0。
        if (auto* mc = dynamic_cast<const ast::MakeChanExpr*>(&e)) {
            std::string cap = mc->capacity ? emitExprVal(*mc->capacity)
                                           : "EkoValue::integer(0LL)";
            return { "eko_chan_make((" + cap + ").asInt())", EmitRes::VALUE };
        }
        // 类型名 / `chan T` 当**值**用（`x := chan int`、类型名作实参）。
        // 类型不是运行期值，VM 侧同样给 nil（test_chan_type.eko「行为变化 4」：
        // `x := bool` 得 nil 而非报错）。以前没有这一支，直接落到文件末尾的
        //「不支持的表达式类型」，把一条合法程序判死 —— 这正是 test_channels
        // 报「不支持的表达式类型」的原因（parseNot 对 `chan(T,n)` 的 T 走了
        // primary，产出了 TypeExpr）。
        if (dynamic_cast<const ast::TypeExpr*>(&e)) {
            return { "EkoValue::nil_()", EmitRes::VALUE };
        }
        // 接收表达式 `<-ch`（ast.hpp:143）。可出现在语句位置（`v := <-ch`）
        // 或嵌在表达式里（`print(<-ch)` / `t + (<-ch)`）。
        if (auto* re = dynamic_cast<const ast::RecvExpr*>(&e)) {
            return { "eko_chan_recv(" + emitExprVal(*re->channel) + ")", EmitRes::VALUE };
        }
        if (auto* sl = dynamic_cast<const ast::SliceExpr*>(&e)) {
            // 省略的一端传 `nil`（不是 0）：`a[:2]` 的 low 和 `a[1:]` 的 high
            // 都是「这一端没写」，与「写了 0」是两回事 —— 靠 eko_slice 自己
            // 区分。传 0 的话 `a[:2]` 和 `a[0:2]` 没法表达边界条件，
            // 而且负下标的处理也会跟着错。
            std::string lo = sl->low  ? emitExprVal(*sl->low)  : "EkoValue::nil_()";
            std::string hi = sl->high ? emitExprVal(*sl->high) : "EkoValue::nil_()";
            return { "eko_slice(" + emitExprVal(*sl->object) + ", " + lo +
                         ", " + hi + ")", EmitRes::VALUE };
        }
        if (auto* mem = dynamic_cast<const ast::MemberExpr*>(&e)) {
            // `mod.name`（mod 是被 import 的模块）→ `mod__name`：模块的顶层
            // 函数 / 全局量都被提到了本 TU 的文件作用域并加了模块前缀，
            // 所以这里是一个普通的 C++ 标识符，不需要 eko_get 装箱往返。
            if (auto* mv = dynamic_cast<const ast::VariableExpr*>(mem->object.get())) {
                auto it = modulePrefix.find(mv->name);
                if (it != modulePrefix.end())
                    return { it->second + mem->member, EmitRes::VALUE };
            }
            return { "eko_get(" + emitExprVal(*mem->object) + ", \"" + escape(mem->member) + "\")", EmitRes::VALUE };
        }
        if (auto* d = dynamic_cast<const ast::IncDecrExpr*>(&e)) {
            // 自增/自减取「自增前的值」。目标若已特化成原生 long long/double，
            // 直接用 C++ 的后缀 ++/--（语义一致，且完全无装箱）；否则用
            // lambda 先存旧值再走 eko_add/eko_sub。
            std::string one = "EkoValue::integer(1LL)";
            if (auto* v = dynamic_cast<const ast::VariableExpr*>(d->target.get())) {
                std::string n = vname(v->name);
                if (intVars.count(v->name) || floatVars.count(v->name))
                    // 收尾的 ')' 不能少：少了会拼出 `(i++` 这种残缺表达式，
                    // 调用方在后面接 ';' 就变成 `(i++;` —— g++ 报
                    // "expected ')' before ';' token"，而这个错误指向的是
                    // 临时目录里的 .gen.cpp，用户从没写过那个文件。
                    // VM 侧同一段语法完全正常（i++ / i-- 作语句处处可用），
                    // 所以这是纯 native 发射缺陷，不是语言限制。
                    return { "(" + n + (d->op == "++" ? "++" : "--") + ")", EmitRes::VALUE };
                std::string f = d->op == "++" ? "eko_add" : "eko_sub";
                return { "([&]() -> EkoValue { EkoValue __o = (" + n + "); " +
                         n + " = " + f + "(" + n + ", " + one +
                         "); return __o; })()", EmitRes::VALUE };
            }
            std::string f = d->op == "++" ? "eko_add" : "eko_sub";
            std::string tgt = "eko_incdec_tmp";
            return { "([&]() -> EkoValue { EkoValue " + tgt + " = " +
                     emitExprVal(*d->target) + "; EkoValue __o = " + tgt + "; " + tgt +
                     " = " + f + "(" + tgt + ", " + one + "); return __o; })()",
                     EmitRes::VALUE };
        }
        if (auto* li = dynamic_cast<const ast::ListExpr*>(&e)) {
            // 按槽位模型造数组：length = 元素数，capacity = slotsFor(length)。
            // 不能 `new EkoVec` 再逐个 push_back —— 那会得到 slots.size()==length
            // 的「零余量」数组，越界写立刻换对象，与 VM 的 n*2+4 余量分歧。
            std::ostringstream o;
            o << "([&]() -> EkoValue { EkoVec* __v = new EkoVec(); "
              << "__v->slots.resize(EkoVec::slotsFor(" << li->elements.size() << ")); ";
            for (size_t i = 0; i < li->elements.size(); ++i)
                o << "__v->slots[" << i << "] = " << emitExprVal(*li->elements[i]) << "; ";
            o << "__v->length = " << li->elements.size() << "; ";
            o << "return EkoValue::vec(__v); })()";
            return { o.str(), EmitRes::VALUE };
        }
        if (auto* mp = dynamic_cast<const ast::MapExpr*>(&e)) {
            std::ostringstream o;
            o << "([&]() -> EkoValue { EkoMap* __m = new EkoMap(); ";
            for (auto& kv : mp->entries)
                o << "__m->set(eko_to_string(" << emitExprVal(*kv.first) << "), " << emitExprVal(*kv.second) << "); ";
            o << "return EkoValue::map(__m); })()";
            return { o.str(), EmitRes::VALUE };
        }
        if (auto* te = dynamic_cast<const ast::TernaryExpr*>(&e)) {
            return { "(eko_truthy(" + emitExprVal(*te->cond) + ") ? (" + emitExprVal(*te->thenE)
                     + ") : (" + emitExprVal(*te->elseE) + "))", EmitRes::VALUE };
        }
        throw std::runtime_error("native backend: 不支持的表达式类型");
    }

    // `a := 1` / `a, b := f()`。左侧名字一律声明为 EkoValue 并在这里就地
    // 绑定：短声明引入的名字不会被 collectDefs 收进 intVars/floatVars，
    // 所以类型分析把它们当装箱值，前后一致。
    void emitShortVarDecl(const ast::ShortVarDeclStmt& sv, const std::string& t,
                          std::ostringstream& o) {
        if (sv.values.empty()) return;
        // 顶层短声明的名字已在文件作用域声明为 EkoValue 全局量，这里只能
        // 赋值，否则 main 里会重复定义。
        //
        // 声明类型必须和 emitShortVarDecl 之外的所有使用点一致：变量在
        // intVars/floatVars 里时使用点是按原生 long long / double 发射的，
        // 这里若一律发 EkoValue 就会生成
        //     EkoValue i = EkoValue::integer(0LL);
        //     while (((i) < (5LL))) { ... i = ((i) + (1LL)); }
        // 直接编译失败。VarStmt 分支早就处理了这件事（见 emit() 里
        // numVars.count(v->name) 那段），这里必须做同样的判断。
        //
        // boxedExpr 非空表示右值已经是装箱好的 EkoValue 表达式（多变量
        // 分解出的临时量），此时要从 numVars 里把类型"解"出来而不是复用
        // 发射结果。
        auto bindBoxed = [&](const std::string& name, const std::string& boxedExpr) {
            // 判定用源码名，发射用改名后的名字（模块顶层量：PI → math__PI）
            std::string n = vname(name);
            if (globals.count(name) && funcBodyDepth_ == 0) {
                if (intVars.count(name))        o << t << n << " = (" << boxedExpr << ").asInt();\n";
                else if (floatVars.count(name)) o << t << n << " = (" << boxedExpr << ").asNum();\n";
                else                            o << t << n << " = " << boxedExpr << ";\n";
            } else if (varVisible(name)) {
                // 同名再次 `:=` → 写穿（块级/函数级/闭包捕获均按 VM 平表槽位语义）。
                if (intVars.count(name))        o << t << n << " = (" << boxedExpr << ").asInt();\n";
                else if (floatVars.count(name)) o << t << n << " = (" << boxedExpr << ").asNum();\n";
                else                            o << t << n << " = " << boxedExpr << ";\n";
            } else if (intVars.count(name)) {
                o << t << "long long " << n << " = " << boxedExpr << ".asInt();\n";
                varDeclare(name);
            } else if (floatVars.count(name)) {
                o << t << "double " << n << " = " << boxedExpr << ".asNum();\n";
                varDeclare(name);
            } else {
                o << t << "EkoValue " << n << " = " << boxedExpr << ";\n";
                varDeclare(name);
            }
        };
        if (sv.values.size() == 1 && sv.names.size() == 1) {
            const std::string& name = sv.names[0];
            EmitRes r = emitExprRaw(*sv.values[0]);
            if (globals.count(name) && funcBodyDepth_ == 0) {
                std::string n = vname(name);
                // 同 VarStmt：只有 intVars/floatVars 才允许未装箱发射。
                if (r.kind == EmitRes::NUM && (intVars.count(name) || floatVars.count(name)))
                    o << t << n << " = " << r.code << ";\n";
                else if (intVars.count(name))
                    o << t << n << " = (" << wrapVal(r) << ").asInt();\n";
                else if (floatVars.count(name))
                    o << t << n << " = (" << wrapVal(r) << ").asNum();\n";
                else
                    o << t << n << " = " << wrapVal(r) << ";\n";
            } else if (varVisible(name)) {
                // 同名再次 `:=` → 赋值（不再发声明），避免 g++ redeclaration。
                std::string n = vname(name);
                if (r.kind == EmitRes::NUM && (intVars.count(name) || floatVars.count(name)))
                    o << t << n << " = " << r.code << ";\n";
                else if (intVars.count(name))
                    o << t << n << " = (" << wrapVal(r) << ").asInt();\n";
                else if (floatVars.count(name))
                    o << t << n << " = (" << wrapVal(r) << ").asNum();\n";
                else
                    o << t << n << " = " << wrapVal(r) << ";\n";
            } else if (numVars.count(name) && r.kind == EmitRes::NUM) {
                o << t << (r.isInt ? "long long " : "double ") << vname(name)
                  << " = " << r.code << ";\n";
                varDeclare(name);
            } else if (intVars.count(name)) {
                // 初始化式是 VALUE 但分析判定 int：按 int 声明并拆箱（同 VarStmt）
                o << t << "long long " << vname(name) << " = ("
                  << wrapVal(r) << ").asInt();\n";
                varDeclare(name);
            } else if (floatVars.count(name)) {
                o << t << "double " << vname(name) << " = ("
                  << wrapVal(r) << ").asNum();\n";
                varDeclare(name);
            } else {
                o << t << "EkoValue " << vname(name) << " = " << wrapVal(r) << ";\n";
                varDeclare(name);
            }
            return;
        }
        // `v, ok := <-ch`：不是多返回值解构，而是「带 ok 的阻塞接收」。
        if (sv.names.size() == 2 && sv.values.size() == 1) {
            if (auto* rc = dynamic_cast<const ast::RecvExpr*>(sv.values[0].get())) {
                EmitRes ch = emitExprRaw(*rc->channel);
                const std::string chTmp = freshTmp("recvch");
                o << t << "EkoValue " << chTmp << " = " << wrapVal(ch) << ";\n";
                const std::string& vn = sv.names[0];
                const std::string& on = sv.names[1];
                auto ensure = [&](const std::string& name) {
                    if (globals.count(name) && funcBodyDepth_ == 0) return;
                    if (varVisible(name)) return;
                    o << t << "EkoValue " << vname(name) << ";\n";
                    varDeclare(name);
                };
                ensure(vn);
                ensure(on);
                o << t << vname(on) << " = EkoValue::boolean_("
                  << "eko_chan_recv_ok(" << chTmp << ", " << vname(vn) << "));\n";
                return;
            }
        }
        // 一个值配多个名字 = 多返回值解构：`a, b := f()`
        //
        // VM 侧 Compiler.hpp:2225-2255 的做法是「求值一次成数组，再对每个名字
        // 发一次 OP_GET_ELEM」。所以这里同样只求值一次，然后按下标取。
        //
        // 用 eko_index 而不是直接 items[i]：越界和「压根不是数组」都必须给 nil。
        // 这两条是 VM 的实测行为，不是可以简化掉的边界 ——
        //     func one() { return 9 }
        //     n, o := one()     → nil nil    不是 9 nil
        //     d, e, f := two()  → 1 2 nil    越界给 nil
        // 直接写 __sv0.vecp()->slots[i] 会在这两种输入上崩（vecp() 是 nullptr
        // 或下标越界），所以这里必须过运行时那个函数。
        if (sv.names.size() > 1 && sv.values.size() == 1) {
            EmitRes r = emitExprRaw(*sv.values[0]);
            const std::string tmp = freshTmp("svmulti");
            o << t << "EkoValue " << tmp << " = " << wrapVal(r) << ";\n";
            for (size_t i = 0; i < sv.names.size(); ++i) {
                bindBoxed(sv.names[i],
                          "eko_index(" + tmp + ", EkoValue::integer(" +
                              std::to_string((long long)i) + "LL))");
            }
            return;
        }
        // 名字数与值数不等：先把各值各求一次（保持求值顺序与副作用），
        // 再按位置绑定。
        // 多出来的名字取 nil（对齐 VM 对单返回值赋多变量的处理）。
        std::vector<std::string> tmp;
        for (size_t i = 0; i < sv.values.size(); ++i) {
            std::string name = freshTmp("sv");
            tmp.push_back(name);
            o << t << "EkoValue " << name << " = " << emitExprVal(*sv.values[i]) << ";\n";
        }
        for (size_t i = 0; i < sv.names.size(); ++i) {
            bindBoxed(sv.names[i], i < tmp.size() ? tmp[i] : std::string("EkoValue::nil_()"));
        }
    }

    // 索引赋值 `obj[K] = V` 的发射。返回一段**赋值语句**（不含结尾 ';'）。
    //
    // 普通情况 doc 是名字 / 成员，直接 `doc = eko_set(doc, K, V)`；换对象时
    // doc 被重绑定到新数组，别名按 VM 语义分别可见 / 不可见。
    //
    // 模块全局量的成员链（`mod.g[i] = v`）要特殊处理：`mod.g` 展开成文件作用域
    // 的 `mod__g` C++ 变量，但它不是左值名字（emitExprVal(MemberExpr) 对模块
    // 成员返回的是**值**），所以先取到 doc，写完再回写 `mod__g = doc`。
    std::string assignIndexTarget(const ast::IndexExpr* idx, const std::string& val) {
        std::string idxs = emitExprVal(*idx->index);
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(idx->object.get())) {
            std::string n = vname(v->name);
            return n + " = eko_set(" + n + ", " + idxs + ", " + val + ")";
        }
        if (auto* mem = dynamic_cast<const ast::MemberExpr*>(idx->object.get())) {
            if (auto* mv = dynamic_cast<const ast::VariableExpr*>(mem->object.get())) {
                auto it = modulePrefix.find(mv->name);
                if (it != modulePrefix.end()) {
                    std::string doc = it->second + mem->member;
                    return doc + " = eko_set(" + doc + ", " + idxs + ", " + val + ")";
                }
            }
        }
        // 兜底：目标不是简单名字。eko_set 仍然执行（原地写对 map 有效），
        // 只是换对象的结果无处回写 —— 与 VM「寄存器里的临时对象换掉就丢」
        // 的情形一致。这种情况本身在语言里很罕见（下标表达式的对象几乎总是
        // 变量 / 成员）。
        return "eko_set(" + emitExprVal(*idx->object) + ", " + idxs + ", " + val + ")";
    }

    // 自赋值快速路径：`x = append(x, e)` / `x = x + e`。
    //
    // 运行时用「唯一所有权」（引用计数 == 1）决定能不能原地写：
    //   · 唯一 → 原地追加，O(1) 摊还；调用点马上把结果赋回 x，别名看不到中间态；
    //   · 有别名 → 退回普通复制语义，输出与 VM 完全一致。
    // 只匹配「目标是简单变量，且与第一个操作数同名」这一种形状。其它形状
    // （`m[k] = append(m[k], e)`、`a = append(b, e)`）保持原样，不做猜测。
    std::string emitSelfReuse(const std::string& name, const ast::Expr& rhs) {
        if (auto* call = dynamic_cast<const ast::CallExpr*>(&rhs)) {
            auto* cal = dynamic_cast<const ast::VariableExpr*>(call->callee.get());
            if (cal && cal->name == "append" && call->arguments.size() == 2) {
                auto* first = dynamic_cast<const ast::VariableExpr*>(call->arguments[0].get());
                if (first && first->name == name) {
                    return "eko_append_reuse(" + vname(name) + ", "
                           + emitExprVal(*call->arguments[1]) + ")";
                }
            }
        }
        if (auto* bin = dynamic_cast<const ast::BinaryExpr*>(&rhs)) {
            if (bin->op == "+") {
                auto* left = dynamic_cast<const ast::VariableExpr*>(bin->left.get());
                if (left && left->name == name) {
                    return "eko_add_reuse(" + vname(name) + ", "
                           + emitExprVal(*bin->right) + ")";
                }
            }
        }
        return "";
    }

    // 赋值表达式（返回赋值表达式字符串，调用方负责结尾 ';'）
    std::string emitAssign(const ast::AssignExpr& a) {
        EmitRes rhs = emitExprRaw(*a.value);
        if (auto* v = dynamic_cast<const ast::VariableExpr*>(a.target.get())) {
            std::string n = vname(v->name);
            if (numVars.count(v->name)) {
                if (rhs.kind == EmitRes::NUM) return n + " = " + rhs.code;
                // 缺陷一（2026-10-03）：目标已数值特化，但 rhs 是装箱值。
                //
                // `x += e` / `x -= e` / `x *= e` 由 parser 降级成
                // `x = x <op> e` 后，<op> ∈ {+,-,*} 走 BinaryExpr 的 NUM 折叠
                // 路径，直接得到未装箱表达式，所以一直是对的。`/=`（以及 `%=`）
                // 不同：`/`、`%` 因为除零守卫**一律**走 eko_div / eko_mod，
                // 返回 EmitRes::VALUE。直接 `x = eko_div(...)` 生成
                //     long long x = EkoValue
                // g++ 报 cannot convert 'EkoValue' to 'long long int'。
                //
                // 修法：按目标的特化类型就地拆箱。整数目标用 asInt()（向零
                // 截断 —— 与 eko_div 对 int/int 的语义一致），浮点目标用
                // asNum()。**不**在这里把 `/` 折叠成 C++ 的 `/`：那会绕过
                // eko_div_zero_guard，动态除数 0 从「受控 panic」变成整数
                // SIGFPE / 浮点 ±Inf，与 VM 不一致。
                //
                // 只在 intVars / floatVars 明确时才拆箱：numVars 里还有一类
                // 「数值但 int/float 未定」的名字，它们在 VarStmt 里是拿初始
                // 表达式的 isInt 决定声明类型的，拆箱可能对错类型；那一类保持
                // 原行为（与本次修复前完全一致，不引入新回归）。
                if (intVars.count(v->name))
                    return n + " = (" + wrapVal(rhs) + ").asInt()";
                if (floatVars.count(v->name))
                    return n + " = (" + wrapVal(rhs) + ").asNum()";
                return n + " = " + wrapVal(rhs); // int/float 未定：保持原样
            }
            // 装箱变量：唯一所有权时原地追加（见 emitSelfReuse）。
            // 数值特化变量（numVars）不走这里 —— 它们的赋值是裸 C++ 类型。
            {
                std::string reuse = emitSelfReuse(v->name, *a.value);
                if (!reuse.empty()) return n + " = " + reuse;
            }
            return n + " = " + wrapVal(rhs);
        }
        if (auto* idx = dynamic_cast<const ast::IndexExpr*>(a.target.get())) {
            // 目标可能是数组/dict 的成员：`m["k"] = v` / `arr[i] = v`。
            //
            // eko_set 对数组可能**换对象**（下标超出 capacity，对齐 VM op_set_elem），
            // 所以返回值必须回写整个目标表达式，不能只调一次 eko_set 丢掉结果 ——
            // 那样换出来的新对象没人引用，别名看不见这次写入，越界写被静默丢弃。
            // assignIndexTarget 返回一段赋值语句，调用方加 ';'。
            return assignIndexTarget(idx, wrapVal(rhs));
        }
        if (auto* mem = dynamic_cast<const ast::MemberExpr*>(a.target.get())) {
            // 成员赋值的**三种**目标，必须分开：
            //   · 模块全局量 `mod.g = v`：展开成文件作用域变量 `mod__g`，直接赋值；
            //   · 顶层全局 map 的字段 `g.k = v`：g 是文件作用域的 EkoValue 全局量，
            //     必须回写它（改字段不会改 g 这个变量本身，但保持与下标赋值同形）；
            //   · 普通对象 / 字典：`x.f = v` 改那个 map，原地生效，不需要回写。
            //
            // 以前这里一律发 `eko_set(...)` 而**丢掉返回值**，于是全局 map 的字段
            // 赋值整条不生效：test_escape_summary 的 globalStore 里
            // `globalBag[1] = n` 走的是 IndexExpr 分支（OK），但换成 `g.k = v`
            // 形态就静默丢写。
            if (auto* mv = dynamic_cast<const ast::VariableExpr*>(mem->object.get())) {
                auto it = modulePrefix.find(mv->name);
                if (it != modulePrefix.end())
                    return it->second + mem->member + " = " + wrapVal(rhs);
                std::string gn = vname(mv->name);
                if (globals.count(mv->name))
                    return gn + " = eko_set(" + gn + ", EkoValue::string_(\""
                           + escape(mem->member) + "\"), " + wrapVal(rhs) + ")";
            }
            return "eko_set(" + emitExprVal(*mem->object) + ", EkoValue::string_(\"" + escape(mem->member) + "\"), " + wrapVal(rhs) + ")";
        }
        throw std::runtime_error("native backend: 仅支持对简单变量 / 索引 / 成员的赋值");
    }

    // ─────────────────── 语句生成 ───────────────────
    // H3：给每条语句前插 `#line <eko行> "<eko文件>"`，使 g++ 报错和运行期
    // __LINE__ 直接指向 .eko 源码行，而不是 .gen.cpp 行。空语句（struct /
    // class 声明）不发 #line，避免悬空指令。

    // ── 运行期行号：语句是否可能抛错 ──
    //
    // 只对含**调用**的语句写 `eko_cur_line()`，纯算术/赋值不写，避免给热循环
    // 加全局 store。索引/成员访问在 native 里返回 nil，不会抛错，所以不算。
    static bool exprCanThrow(const ast::Expr* e) {
        if (!e) return false;
        if (dynamic_cast<const ast::CallExpr*>(e)) return true;
        if (auto* u = dynamic_cast<const ast::UnaryExpr*>(e)) return exprCanThrow(u->operand.get());
        if (auto* b = dynamic_cast<const ast::BinaryExpr*>(e))
            return exprCanThrow(b->left.get()) || exprCanThrow(b->right.get());
        if (auto* a = dynamic_cast<const ast::AssignExpr*>(e)) return exprCanThrow(a->value.get());
        if (auto* t = dynamic_cast<const ast::TernaryExpr*>(e))
            return exprCanThrow(t->cond.get()) || exprCanThrow(t->thenE.get()) || exprCanThrow(t->elseE.get());
        if (auto* ix = dynamic_cast<const ast::IndexExpr*>(e))
            return exprCanThrow(ix->object.get()) || exprCanThrow(ix->index.get());
        if (auto* m = dynamic_cast<const ast::MemberExpr*>(e)) return exprCanThrow(m->object.get());
        if (auto* sl = dynamic_cast<const ast::SliceExpr*>(e))
            return exprCanThrow(sl->object.get()) || exprCanThrow(sl->low.get()) || exprCanThrow(sl->high.get());
        if (auto* l = dynamic_cast<const ast::ListExpr*>(e)) {
            for (auto& x : l->elements) if (exprCanThrow(x.get())) return true;
            return false;
        }
        if (auto* mp = dynamic_cast<const ast::MapExpr*>(e)) {
            for (auto& kv : mp->entries)
                if (exprCanThrow(kv.first.get()) || exprCanThrow(kv.second.get())) return true;
            return false;
        }
        if (auto* rc = dynamic_cast<const ast::RecvExpr*>(e)) return exprCanThrow(rc->channel.get());
        if (auto* mc = dynamic_cast<const ast::MakeChanExpr*>(e)) return exprCanThrow(mc->capacity.get());
        if (auto* id = dynamic_cast<const ast::IncDecrExpr*>(e)) return exprCanThrow(id->target.get());
        return false;
    }
    static bool stmtCanThrow(const ast::Stmt* s) {
        if (!s) return false;
        if (auto* es = dynamic_cast<const ast::ExprStmt*>(s)) return exprCanThrow(es->expression.get());
        if (auto* v = dynamic_cast<const ast::VarStmt*>(s)) return exprCanThrow(v->initializer.get());
        if (auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
            for (auto& e : sv->values) if (exprCanThrow(e.get())) return true;
            return false;
        }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s))
            return stmtCanThrow(i->init.get()) || exprCanThrow(i->condition.get());
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) return exprCanThrow(w->condition.get());
        if (auto* f = dynamic_cast<const ast::ForStmt*>(s))
            return stmtCanThrow(f->initializer.get()) || exprCanThrow(f->condition.get()) ||
                   exprCanThrow(f->increment.get());
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s)) return exprCanThrow(r->collection.get());
        if (auto* rs = dynamic_cast<const ast::ReturnStmt*>(s)) return exprCanThrow(rs->value.get());
        if (auto* cs = dynamic_cast<const ast::ConsoleStmt*>(s)) {
            for (auto& a : cs->arguments) if (exprCanThrow(a.get())) return true;
            return false;
        }
        if (auto* sn = dynamic_cast<const ast::SendStmt*>(s))
            return exprCanThrow(sn->channel.get()) || exprCanThrow(sn->value.get());
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) return exprCanThrow(sw->discriminant.get());
        // select 的发送分支会抛「向已关闭的 channel 发送」，所以整条语句按可抛处理
        if (dynamic_cast<const ast::SelectStmt*>(s)) return true;
        if (dynamic_cast<const ast::GoStmt*>(s)) return true;
        if (dynamic_cast<const ast::DeferStmt*>(s)) return true;
        return false;
    }

    std::string emitStmt(const ast::Stmt& s, int ind) {
        std::string body = emitStmtBody(s, ind);
        if (body.empty()) return body;
        std::string pre;
        if (s.line > 0 && stmtCanThrow(&s))
            pre = I(ind) + "eko_cur_line() = " + std::to_string(s.line) +
                  "; eko_cur_col() = " + std::to_string(s.column) + ";\n";
        if (s.line > 0 && !srcFile_.empty()) {
            std::string f = srcFile_;
            for (char& c : f) if (c == '\\') c = '/';
            return "#line " + std::to_string(s.line) + " \"" + f + "\"\n" + pre + body;
        }
        return pre + body;
    }

    std::string emitStmtBody(const ast::Stmt& s, int ind) {
        std::string t = I(ind);
        if (dynamic_cast<const ast::StructStmt*>(&s)) {
            // struct 只是**类型声明**：字段信息已由 collectStructsIn 收进
            // structFields，实例由 `P()` / `new(P)` 处的 emitStructNew 就地
            // 造。这里必须返回空串 —— 发任何东西都会让「声明」变成「副作用」，
            // 而 struct 声明在 VM 侧同样不产生运行期代码（parseStructDef 用
            // OP_JUMP 整块跳过）。两侧行为必须一致。
            return "";
        }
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
            // 顶层 var 已在文件作用域声明成（可能特化的）全局量，这里只能赋值，
            // 不能再声明一遍（重复定义）。
            // 「顶层全局赋值」只在最外层作用域成立；函数体 / 嵌套块里的同名
            // `var` 是**局部声明**（即使它与某个全局同名），必须走下面的局部
            // 分支，否则会写进全局（prelude 的 floor/ceil 就是这种）。
            if (globals.count(v->name) && funcBodyDepth_ == 0) {
                // 只有已定类型（intVars/floatVars，声明为 long long/double）
                // 才拆箱；仅 numVars（类型未定，声明为 EkoValue）仍走装箱。
                if ((intVars.count(v->name) || floatVars.count(v->name)) && v->initializer) {
                    EmitRes r = emitExprRaw(*v->initializer);
                    std::string rhs;
                    if (r.kind == EmitRes::NUM) rhs = r.code;
                    else if (intVars.count(v->name)) rhs = "(" + wrapVal(r) + ").asInt()";
                    else rhs = "(" + wrapVal(r) + ").asNum()";
                    return t + vname(v->name) + " = " + rhs + ";\n";
                }
                return t + vname(v->name) + " = "
                       + (v->initializer ? wrapVal(emitExprRaw(*v->initializer))
                                         : std::string("EkoValue::nil_()")) + ";\n";
            }
            if (numVars.count(v->name)) {
                if (v->initializer) {
                    EmitRes r = emitExprRaw(*v->initializer);
                    // 声明类型必须与表达式特化后的原生类型一致：intVars 要
                    // 声明成 long long。以前这里一律写 double，于是
                    // `for i := 0; ...` 生成 `double i = 0LL;`，随后
                    // EkoValue::integer(i) 编译失败，且 i/2 会算成浮点。
                    if (r.kind == EmitRes::NUM)
                        return t + (r.isInt ? "long long " : "double ") + v->name
                                 + " = " + r.code + ";\n";
                    // 初始化式是 VALUE（`%` / `/` 走 eko_mod/eko_div 等），但
                    // 分析判定该变量是 int/float —— 必须按分析的类型声明并拆箱，
                    // 否则使用点按 NUM 发射会与 EkoValue 声明冲突
                    // （实测 nogc_oom_small_block 的 k：long long < EkoValue）。
                    if (intVars.count(v->name))
                        return t + "long long " + v->name + " = ("
                                 + wrapVal(r) + ").asInt();\n";
                    if (floatVars.count(v->name))
                        return t + "double " + v->name + " = ("
                                 + wrapVal(r) + ").asNum();\n";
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
            // 裸标识符当语句：报错，别生成一个什么都不做的 C++ 语句。
            //
            // 原实现直接发 `emitExprVal(...) + ";"`。对 `noop` 来说那就是
            // 一句合法的 C++ 空语句，**编译得过、什么都不做**：
            //     func noop() { print("noop ran") }
            //     noop          // 读作「把函数 noop 求个值然后扔掉」
            // 写的人以为调用了它，实际一次都没跑，而且没有任何提示。
            // Go 直接报 "noop evaluated but not used"。
            //
            // VM 侧对同一段代码原来更糟：parseStatement 走
            // 「restorePos 之后又 pos--」，一个 token 都没消费，整个块被死循环
            // 兜底丢弃（详见 Compiler::parseStatement 里那段注释）。现在两边
            // 都报错。
            if (auto* id = dynamic_cast<const ast::VariableExpr*>(es->expression.get())) {
                throw std::runtime_error(
                    "'" + id->name + "' 不能单独作为语句"
                    "（它没有产生任何效果；是不是想写成 '" + id->name + "()' 或 '" + id->name + " = ...'？）");
            }
            return t + emitExprVal(*es->expression) + ";\n";
        }
        if (auto* cs = dynamic_cast<const ast::ConsoleStmt*>(&s)) {
            if (cs->command == "print") {
                if (cs->arguments.empty())
                    return t + "eko_println(EkoValue::nil_());\n";
                if (cs->arguments.size() == 1) {
                    // 数值实参走纯 C 快路径：不构造 std::string，避免把
                    // libstdc++ 拉进导入表（启动 +1.4ms）。格式与 eko_print_impl
                    // 的 INT/NUM 分支逐字节相同。
                    EmitRes r = emitExprRaw(*cs->arguments[0]);
                    if (r.kind == EmitRes::NUM)
                        return t + (r.isInt ? "eko_println_int(" : "eko_println_num(") + r.code + ");\n";
                    return t + "eko_println(" + wrapVal(r) + ");\n";
                }
                // 多实参：非末位「值 + 一个空格」但不换行，末位换行。
                // 与 VM 的 OP_PRINT_ARG / OP_PRINT 一一对应，两个后端逐行一致。
                // 写成独立语句而非一个大拼接：拼接要求各实参先转成字符串
                // 再相加，数组等复合值的格式会与 VM 的 printValue 产生差异。
                //
                // 整条语句包在 eko_print_guard 里：`go` 起了真线程后，多协程
                // 同时 print 会把 std::cout 交错成 `worker Aworker Bdone done`。
                // VM 侧靠 printMutex 拿到同样的整行原子性。锁是递归的，所以
                // 末位的 eko_println 重入同一把锁不会自锁。
                //
                // 必须再套一层花括号：guard 是个具名对象，声明在**当前块**里。
                // 同一个块里连着两条多实参 print（`print("d2", d2)` 那种）就会
                // 第二次声明撞名，g++ 报 redeclaration of 'eko_print_guard __pg'。
                // 加了花括号后 guard 的作用域止于本条语句，块内可重复出现。
                std::string expr = "{ eko_print_guard __pg; (void)__pg; ";
                for (size_t i = 0; i + 1 < cs->arguments.size(); ++i) {
                    expr += "eko_print_to(" + emitExprVal(*cs->arguments[i]) + "); ";
                }
                expr += "eko_println(" + emitExprVal(*cs->arguments.back()) + "); }";
                return t + expr + "\n";
            }
            if (cs->command == "input") {
                if (cs->arguments.empty()) return t + "eko_input();\n";
                if (auto* ve = dynamic_cast<const ast::VariableExpr*>(cs->arguments[0].get()))
                    return t + ve->name + " = eko_input();\n";
                return t + "eko_input(" + emitExprVal(*cs->arguments[0]) + ");\n";
            }
            return t + "/* 原生后端暂不支持的控制台命令: " + cs->command + " */\n";
        }
        if (dynamic_cast<const ast::ImportStmt*>(&s)) {
            // import 已在 generate() 的 loadImports 阶段展开成同文件里的
            // 带前缀函数 / 全局量（见模块全局量那段注释），这里不再产生代码。
            return "";
        }
        if (dynamic_cast<const ast::ExportStmt*>(&s)) {
            // export 只是给模块加载阶段用的标记，没有运行期语义。
            // 注意：native 把模块里**所有**顶层量都提到了文件作用域（不只导出
            // 的那些），所以 mod.private 也能编过 —— 比 VM 宽松，不比它严。
            return "";
        }
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(&s)) {
            // 展开成 if/else if 链。本语言 switch 每个 case 独立、不 fallthrough，
            // 与 C++ 不同，所以不能直接生成 C++ switch。
            std::ostringstream o;
            o << t << "{\n";
            varScopes.push_back({});
            o << I(ind + 1) << "EkoValue __d = " << emitExprVal(*sw->discriminant) << ";\n";
            bool first = true;
            for (const auto& c : sw->cases) {
                o << I(ind + 1) << (first ? "if" : "} else if") << " (";
                // 必须过 eko_truthy：eko_eq 返回 EkoValue（比较结果是语言层的
                // 值，不是 C++ bool），直接塞进 if(...) 会报
                // "could not convert 'eko_eq(...)' from 'EkoValue' to 'bool'"。
                // 对 == 这类 bool 结果 eko_truthy 是恒等的，但对 == nil 这类
                // 混合比较它才是 VM 的一致语义。
                o << (c.value ? "eko_truthy(eko_eq(__d, " + emitExprVal(*c.value) + "))"
                              : std::string("true"));
                o << ") {\n";
                o << emitStmt(*c.body, ind + 2);
                first = false;
            }
            if (!first) o << I(ind + 1) << "}\n";
            o << t << "}\n";
            varScopes.pop_back();
            return o.str();
        }
        // select：接收 / 发送分支 + default；无 default 时条件变量等待（非忙等）
        if (auto* sel = dynamic_cast<const ast::SelectStmt*>(&s)) {
            std::ostringstream o;
            o << t << "{\n";
            std::vector<std::string> chVars(sel->cases.size());
            std::vector<std::string> valVars(sel->cases.size());
            for (size_t i = 0; i < sel->cases.size(); ++i) {
                const auto& c = sel->cases[i];
                if (!c.channel) continue;
                // 通道（以及发送值）都只求值一次：Go 的 select 在进入时求值
                chVars[i] = "__sel_ch" + std::to_string(i);
                o << t << "    EkoValue " << chVars[i] << " = "
                  << emitExprVal(*c.channel) << ";\n";
                if (c.isSend()) {
                    valVars[i] = "__sel_val" + std::to_string(i);
                    o << t << "    EkoValue " << valVars[i] << " = "
                      << emitExprVal(*c.sendValue) << ";\n";
                }
            }
            o << t << "    for (;;) {\n";
            o << t << "        uint64_t __sel_epoch = eko_select_epoch();\n";
            bool hasDefault = false;
            size_t defIdx = 0;
            for (size_t i = 0; i < sel->cases.size(); ++i) {
                const auto& c = sel->cases[i];
                if (!c.channel) { hasDefault = true; defIdx = i; continue; }
                if (c.isSend()) {
                    o << t << "        if (eko_chan_try_send(" << chVars[i] << ", "
                      << valVars[i] << ")) {\n";
                } else if (!c.okVar.empty()) {
                    o << t << "        { EkoValue __sel_v; EkoValue __sel_ok;"
                      << " if (eko_chan_try_recv_ok(" << chVars[i]
                      << ", __sel_v, __sel_ok)) {\n";
                } else {
                    o << t << "        { EkoValue __sel_v; if (eko_chan_try_recv("
                      << chVars[i] << ", __sel_v)) {\n";
                }
                if (!c.var.empty())
                    o << t << "            EkoValue " << c.var << " = __sel_v;\n";
                if (!c.okVar.empty())
                    o << t << "            EkoValue " << c.okVar << " = __sel_ok;\n";
                o << emitStmt(*c.body, ind + 3);
                o << t << "            break;\n";
                // 接收多一层 `{ EkoValue __sel_v; ... }` 作用域
                o << t << (c.isSend() ? "        }\n" : "        } }\n");
            }
            if (hasDefault) {
                o << emitStmt(*sel->cases[defIdx].body, ind + 2);
                o << t << "        break;\n";
            } else {
                // epoch 在**尝试分支之前**读：任何 send/close/接收者就位都会
                // 推进 epoch，所以「尝试失败 → 等 epoch 变化」不会丢唤醒。
                // 等待期间把无缓冲 channel 登记成「有接收者在等」，否则对端
                // 的发送方看不到我们 → 真 rendezvous 会死锁。
                for (size_t i = 0; i < sel->cases.size(); ++i)
                    if (sel->cases[i].channel)
                        o << t << "        eko_chan_sel_begin(" << chVars[i] << ");\n";
                o << t << "        eko_select_wait(__sel_epoch);\n";
                for (size_t i = 0; i < sel->cases.size(); ++i)
                    if (sel->cases[i].channel)
                        o << t << "        eko_chan_sel_end(" << chVars[i] << ");\n";
            }
            o << t << "    }\n";
            o << t << "}\n";
            return o.str();
        }

        if (auto* tr = dynamic_cast<const ast::TryStmt*>(&s)) {
            // try/catch → C++ try/catch。
            // EkoPanic（panic）**不**被捕获：先 catch 再原样 throw，保持
            // 「panic 终止」的语义（与 VM 一致）；普通运行期错误由
            // std::exception 分支接住，e 绑定到消息字符串。
            std::ostringstream o;
            o << t << "{\n";
            o << t << "    try {\n";
            varScopes.push_back({});
            o << emitStmt(*tr->tryBlock, ind + 2);
            varScopes.pop_back();
            o << t << "    } catch (const std::bad_alloc&) { throw; }\n";
            // EkoPanic 也是 std::exception：panic 与运行期错误都在这里接住，
            // e 拿到原始消息（panic 是 "panic: ..."，与 VM 一致）。
            o << t << "    catch (const std::exception& __eko_ex) {\n";
            if (!tr->catchVar.empty())
                o << t << "        EkoValue " << tr->catchVar
                  << " = EkoValue::string_(__eko_ex.what());\n";
            varScopes.push_back({});
            if (!tr->catchVar.empty()) varScopes.back().insert(tr->catchVar);
            o << emitStmt(*tr->catchBlock, ind + 2);
            varScopes.pop_back();
            o << t << "    }\n";
            o << t << "}\n";
            return o.str();
        }
        if (auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(&s)) {
            // `a, b := f()`：右边只调用一次，结果按顺序拆给左侧。
            // 不能把右值表达式在每个名字处各求一遍 —— 有副作用且昂贵。
            std::ostringstream o;
            emitShortVarDecl(*sv, t, o);
            return o.str();
        }
        if (auto* rg = dynamic_cast<const ast::RangeStmt*>(&s)) {
            // for k, v := range coll
            //
            // **单变量给「键」，与 Go 对齐**（06 号报告 L2）。parser.hpp 把
            // `for v := range c` 记成 keyVar="" / valueVar=v，本函数**不再**
            // 把那个 v 当值用，而是当作键位（map 的键 / 序列的下标）：
            //     for i := range m     -> i 是 m 的键
            //     for i := range a     -> i 是 a 的下标
            //     for i := range s     -> i 是 s 各码点起点的字节下标
            // 要值必须写两变量 `for i, v := range c`。
            //
            // 改前单变量给的是**值**，与 Go 相反（map 给值、数组给元素）。
            //
            // map 与数组/字符串走两条完全不同的循环，靠**运行期** __coll.isMap() 分流，
            // 不再靠编译期猜。编译期猜原来是 collIsMap()：它只能认出「用 map
            // 字面量初始化的变量」，于是函数参数、从函数返回的 map、
            // `var m = {}` 后逐条插入的局部 map 全都判不出来 —— 而判不出来
            // 时它选择「按下标循环」，对 map 就是逐项产出 (0, nil)、(1, nil)，
            // **静默给出错答案**。实测同一段代码把 map 提到全局就完全正常。
            //
            // 运行期分流没有这个缺口：代价只是多一个 isMap() 判断。
            //
            // map 必须按 VM 的**桶遍历顺序**遍历 —— VM 侧是「桶号升序 + 桶内
            // 链表」，而 map 的元素在 EkoMap 里不是连续数组，eko_index 拿不到第 i 项。
            //
            // 单变量时「键位」落在哪个名字上：keyVar 为空就用 valueVar 的名字。
            const std::string __kn = rg->keyVar.empty() ? rg->valueVar : rg->keyVar;
            const std::string __vn = rg->keyVar.empty() ? std::string() : rg->valueVar;
            std::ostringstream o;
            o << t << "{\n";
            o << I(ind + 1) << "EkoValue __coll = " << emitExprVal(*rg->collection) << ";\n";
            o << I(ind + 1) << "if (__coll.isMap()) {\n";
            // 先把 map 的项**摊平成一个 vector**，再用普通 for 循环跑循环体。
            //
            // 不能直接把循环体塞进 eko_map_foreach 的 lambda：循环体里可能有
            // break / continue，而 C++ 里 lambda 内部的 break/continue 不属于
            // 任何循环，g++ 直接报 "break statement not within loop or switch"，
            // 整个文件编译失败。摊平多一次拷贝，换来 break/continue 能用 ——
            // 循环体是用户写的，要求用户为了编译过而把 break 改写成标志位
            // 是不可接受的。（实测 test_fixed_bugs.eko 就是这么炸的。）
            //
            // 走 eko_map_foreach 公开入口，不要写成 __coll.mapPtr->...：
            // 那行把 EkoValue 的内部布局抄进了生成代码，EkoValue 一改
            // 结构（比如压成 16 字节 tagged value）生成器就跟着编译不过。
            o << I(ind + 2) << "std::vector<std::pair<std::string, EkoValue>> __ents;\n";
            o << I(ind + 2) << "eko_map_foreach(__coll, "
              <<             "[&](const std::string& __k, const EkoValue& __v) "
              <<             "{ __ents.push_back(std::make_pair(__k, __v)); });\n";
            o << I(ind + 2) << "for (size_t __e = 0; __e < __ents.size(); ++__e) {\n";
            if (!__kn.empty())
                o << I(ind + 3) << "EkoValue " << __kn << " = EkoValue::string_(__ents[__e].first);\n";
            if (!__vn.empty())
                o << I(ind + 3) << "EkoValue " << __vn << " = __ents[__e].second;\n";
            varScopes.push_back({});
            if (!__kn.empty()) varScopes.back().insert(__kn);
            if (!__vn.empty()) varScopes.back().insert(__vn);
            o << emitStmt(*rg->body, ind + 3);
            varScopes.pop_back();
            o << I(ind + 2) << "}\n";
            o << I(ind + 1) << "} else {\n";
            // 键位序列。数组/向量是 0..len-1；**字符串是各码点起点的字节
            // 下标**（Go 的 `for i := range s` 就是这个序列）。
            //
            // 改前这里是 `for (__i = 0; __i < eko_len; ++__i)`，即**逐字节**。
            // 对 "中a文" 那就是 0..6 共 7 次，而 Go 只有 0/3/6 三次；与 VM 的
            // 码点语义也对不上（VM 改前同样逐字节、且吐的是半个 UTF-8 序列）。
            // 判定「码点起点」用与 eko_index / StringObject::seqLenAt 相同的规则：
            // 0b10xxxxxx 是续字节，不是一个码点的起点。
            o << I(ind + 2) << "std::vector<long long> __idxs;\n";
            o << I(ind + 2) << "if (__coll.isStr()) {\n";
            o << I(ind + 3) << "std::string_view __s = __coll.asStr();\n";
            o << I(ind + 3) << "size_t __p = 0;\n";
            o << I(ind + 3) << "while (__p < __s.size()) {\n";
            o << I(ind + 4) << "unsigned char __b = (unsigned char)__s[__p];\n";
            o << I(ind + 4) << "size_t __w = 1;\n";
            o << I(ind + 4) << "if (__b >= 0xF0) __w = 4; else if (__b >= 0xE0) __w = 3; else if (__b >= 0xC0) __w = 2;\n";
            o << I(ind + 4) << "if (__b >= 0x80 && __b < 0xC0) { ++__p; continue; }\n";
            o << I(ind + 4) << "if (__p + __w > __s.size()) __w = __s.size() - __p;\n";
            o << I(ind + 4) << "__idxs.push_back((long long)__p);\n";
            o << I(ind + 4) << "__p += __w;\n";
            o << I(ind + 3) << "}\n";
            o << I(ind + 2) << "} else {\n";
            o << I(ind + 3) << "long long __n = eko_len(__coll).asInt();\n";
            o << I(ind + 3) << "for (long long __i = 0; __i < __n; ++__i) __idxs.push_back(__i);\n";
            o << I(ind + 2) << "}\n";
            o << I(ind + 2) << "for (long long __e = 0; __e < (long long)__idxs.size(); ++__e) {\n";
            o << I(ind + 3) << "long long __i = __idxs[__e];\n";
            o << I(ind + 3) << "EkoValue __v = eko_index(__coll, EkoValue::integer(__i));\n";
            // 循环变量在循环体内**声明**：for 体自带作用域，每轮重新绑定，
            // 既避免了 C++ 的重复定义，也让闭包捕获到的是本轮的副本。
            if (!__kn.empty())
                o << I(ind + 3) << "EkoValue " << __kn << " = EkoValue::integer(__i);\n";
            if (!__vn.empty())
                o << I(ind + 3) << "EkoValue " << __vn << " = __v;\n";
            varScopes.push_back({});
            if (!__kn.empty()) varScopes.back().insert(__kn);
            if (!__vn.empty()) varScopes.back().insert(__vn);
            o << emitStmt(*rg->body, ind + 3);
            varScopes.pop_back();
            o << I(ind + 2) << "}\n";
            o << I(ind + 1) << "}\n";
            o << t << "}\n";
            return o.str();
        }
        if (auto* g = dynamic_cast<const ast::GoStmt*>(&s)) {
            // go：把「调用这个函数」包成一个任务丢进 eko_runtime.h 的线程池，
            // 立即返回，主流程继续往下走。main 结尾的 eko_join_all() 负责
            // drain（对应 VM 侧的 waitAllDone）。
            //
            // 之前这里是**同步**执行（`worker("A");`）。那样 test_net 会死锁：
            // `go serve(l)` 会卡在 accept() 永久阻塞，后面的 `go client(p)`
            // 根本没机会跑。所以必须是真并发，不能图省事改成延迟执行。
            //
            // 捕获用 `[=]` 而不是 `[&]`：参数必须在 go 语句所在的线程求值
            // （Go 规范如此），而 `[&]` 捕获的外层局部量会在定义帧返回后
            // 悬垂。`[=]` 拷的是 EkoValue —— 16 字节、trivially copyable、
            // 无析构、堆对象不回收，所以捕获本身不可能 double-free。
            if (auto* call = dynamic_cast<const ast::CallExpr*>(g->call.get())) {
              if (auto* callee = dynamic_cast<const ast::VariableExpr*>(call->callee.get())) {
                std::set<std::string> nested;
                if (currentFuncBody) bodyFuncNames(*currentFuncBody, nested);
                if (nested.count(callee->name)) {
                    // 嵌套 func 在 native 里是 `[&]` lambda，拷进任务后仍然
                    // 指向定义帧的局部量。外层函数一返回就是悬垂引用，
                    // 编译期拦下来，别生成会 UB 的代码。
                    throw std::runtime_error(
                        "native backend: go 不能启动嵌套函数 '" + callee->name +
                        "'（闭包按引用捕获外层局部量，跨线程会悬垂）；"
                        "请把它提到文件作用域");
                }
              }
              // 实参先落到临时量，再让 lambda 去读临时量。
              //
              // 直接发 `eko_go([=]{ f(x); })` 是不够的：C++ 的按值捕获**只
              // 作用于自动变量（局部量）**，文件作用域的全局量在 lambda 里
              // 根本不走捕获，而是按名查找到同一个全局对象。实测
              //     var x = 1
              //     go report("a", x)
              //     x = 2
              //     go report("b", x)
              // 两种写法都打出 a=2 / b=2 —— 协程看到的是「跑起来时」的 x，
              // 而 Go 规定实参在 go 语句处求值完（"a" 必须是 1）。
              //
              // 落到临时量这一步在**发起线程**上执行，lambda 按值捕获的又
              // 是自动变量，两个条件凑齐才是 spawn-time 语义。
              std::string decls, passed;
              for (size_t i = 0; i < call->arguments.size(); ++i) {
                  decls  += "EkoValue __go" + std::to_string(i) + " = "
                         +  emitExprVal(*call->arguments[i]) + "; ";
                  passed += (i ? ", " : "") + std::string("__go") + std::to_string(i);
              }
              // 被调方的形状由 emitGoDeferCall 决定，**不是** emitExprVal(callee)
              // 再拼 `(` —— 见那个函数的注释（M1 之后顶层函数名是函数**值**，
              // 直接拼 `(` 会生成 `eko_func_named(...)()`）。
              std::string invoke = emitGoDeferCall(*call->callee, passed);
              return t + "{ " + decls + "eko_go([=]{ " + invoke + "; }); }\n";
            }
            // 不是调用表达式（parser 目前不会产生这种 go）：直接包一层。
            return t + "eko_go([=]{ " + emitExprVal(*g->call) + "; });\n";
        }
        if (auto* d = dynamic_cast<const ast::DeferStmt*>(&s)) {
            // defer：登记到函数级的 eko_defer_stack，由析构函数在函数出口
            // 按后进先出执行（对齐 Go）。之前这里是就地执行，输出顺序全错。
            //
            // 实参先落到临时量再按值捕获，和上面 go 的处理是同一个理由：
            // Go 规定 defer 的**实参在 defer 语句处求值**，不是等到函数退出时
            // 再看。用 `[&]` 直接捕获引用会变成晚绑定：
            //     var x = 1
            //     defer show(x)      // Go 语义：登记时 x==1
            //     x = 2
            //                          // Go 打出 1；[&] 会打出 2
            // 落到临时量这一步在登记时执行，之后 lambda 按值捕获的只是自动
            // 变量，于是拿到的是登记那一刻的快照 —— 与 Go、也与 VM 的
            // op_defer_push（注册时把实参弹出存进 DeferredCall）一致。
            if (auto* call = dynamic_cast<const ast::CallExpr*>(d->call.get())) {
                std::string decls, passed;
                for (size_t i = 0; i < call->arguments.size(); ++i) {
                    decls  += "EkoValue __df" + std::to_string(i) + " = "
                             +  emitExprVal(*call->arguments[i]) + "; ";
                    passed += (i ? ", " : "") + std::string("__df") + std::to_string(i);
                }
                // 同 go：见 emitGoDeferCall 的注释。
                std::string invoke = emitGoDeferCall(*call->callee, passed);
                return t + "{ " + decls + "__ds.push([=]{ " + invoke
                     + "; }); }\n";
            }
            // 不是调用表达式：只能整体延后到出口时刻求值。
            return t + "__ds.push([&]{ " + emitExprVal(*d->call) + "; });\n";
        }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(&s)) {
            std::ostringstream o;
            // if 的 init 子句、条件、两个分支共享同一个「if 作用域」；
            // 每个分支各自的花括号又是独立作用域，所以再各 push 一层。
            varScopes.push_back({});
            if (i->init) o << emitStmt(*i->init, ind);   // `if x := f(); ...`
            o << t << "if (" << emitCond(*i->condition) << ") {\n";
            varScopes.push_back({});
            o << emitStmt(*i->thenBranch, ind + 1);
            varScopes.pop_back();
            o << t << "}\n";
            if (i->elseBranch) {
                o << t << "else {\n";
                varScopes.push_back({});
                o << emitStmt(*i->elseBranch, ind + 1);
                varScopes.pop_back();
                o << t << "}\n";
            }
            varScopes.pop_back();
            return o.str();
        }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(&s)) {
            std::ostringstream o;
            o << t << "while (" << emitCond(*w->condition) << ") {\n";
            varScopes.push_back({});
            o << emitStmt(*w->body, ind + 1);
            varScopes.pop_back();
            o << t << "}\n";
            return o.str();
        }
        if (auto* f = dynamic_cast<const ast::ForStmt*>(&s)) {
            std::ostringstream o;
            // 整条 for 包在自己的 C++ 块作用域里。
            //
            // 原因：初始化器 `for i := 0; ...` 里的 `i` 会被降级成一个具名的
            // C++ 局部变量（见 analyze()/demoteGlobals()），而 VM 侧它只占一个
            // 寄存器。两个**平级**的 for 都写 `i := 0` 时，若不额外加花括号，
            // 生成的 C++ 就是同一个函数作用域里两个 `long long i` → 编译报
            // redeclaration。eko 里 `for i := ...` 的 `i` 作用域仅限本循环，
            // 所以这里必须自己造出对应的 C++ 作用域。
            o << t << "{\n";
            varScopes.push_back({});
            // 初始化器保持为**前置语句**（它可能是 `var j = 0` 这样的声明，
            // 不是表达式），for 的第一个槽留空。
            if (f->initializer) o << emitStmt(*f->initializer, ind + 1);
            std::string cond = f->condition ? emitCond(*f->condition) : "true";
            // 必须发成真正的 C++ for，不能展开成
            //     while (cond) { body; incr; }
            // 因为那样 C++ 的 continue 会跳回**条件**、跳过 incr，
            // 循环变量不再增长 → 死循环。VM 的三段式 for 里 continue
            // 是先执行 incr 再进条件（test_fixed_bugs.eko 第 4 段测的就是
            // 这个），C++ for 的 continue 跳到增量式，语义正好对上。
            o << t << "for (; " << cond << "; ";
            if (f->increment) {
                if (auto* a = dynamic_cast<const ast::AssignExpr*>(f->increment.get()))
                    o << emitAssign(*a);
                else
                    o << emitExprVal(*f->increment);
            }
            o << ") {\n";
            varScopes.push_back({});
            o << emitStmt(*f->body, ind + 1);
            varScopes.pop_back();
            o << t << "}\n";
            o << t << "}\n";
            varScopes.pop_back();
            return o.str();
        }
        if (auto* r = dynamic_cast<const ast::ReturnStmt*>(&s)) {
            if (r->value) {
                if (currentRetKind_ == K_INT) {
                    EmitRes e = emitExprRaw(*r->value);
                    std::string v = (e.kind == EmitRes::NUM)
                        ? (e.isInt ? e.code : "static_cast<long long>(" + e.code + ")")
                        : "(" + wrapVal(e) + ").asInt()";
                    return t + "return " + v + ";\n";
                }
                if (currentRetKind_ == K_FLOAT) {
                    EmitRes e = emitExprRaw(*r->value);
                    std::string v = (e.kind == EmitRes::NUM)
                        ? (e.isInt ? "static_cast<double>(" + e.code + ")" : e.code)
                        : "(" + wrapVal(e) + ").asNum()";
                    return t + "return " + v + ";\n";
                }
                return t + "return " + emitExprVal(*r->value) + ";\n";
            }
            return t + "return EkoValue::nil_();\n";
        }
        if (dynamic_cast<const ast::BreakStmt*>(&s))    return t + "break;\n";
        if (dynamic_cast<const ast::ContinueStmt*>(&s)) return t + "continue;\n";
        if (auto* fn = dynamic_cast<const ast::FuncStmt*>(&s)) {
            // 嵌套函数（闭包）→ C++ lambda，按引用捕获。
            //
            // 为什么用 `[&]` 而不是像类方法那样"提到全局 + 改名"：类方法不需要
            // 访问外层局部量，嵌套函数需要。test_lang_fixes.eko 里的
            //     func outer() { var v = [5]; func inner() { v[1] = 9 } inner(); return v }
            // 要求 inner 对 v 的写入在 outer 里可见 —— 这正是 VM upvalue 的
            // 引用语义，C++ 的 lambda 按引用捕获是同一种语义。
            //
            // 代价：`[&]` 捕获的闭包不能逃出定义它的栈帧（返回出去
            // 就是悬垂引用）。escape 时下面显式报错，而不是生成会 UB 的代码。
            return emitNestedFunc(*fn, ind);
        }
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
        // channel 发送语句 `ch <- v`（ast.hpp:708）。作为语句，丢弃 eko_chan_send
        // 的返回值。VM 里这条是 OP_CHAN_SEND（无 dst），native 侧对应「发一次、
        // 不要结果」。
        if (auto* sn = dynamic_cast<const ast::SendStmt*>(&s)) {
            return t + "eko_chan_send(" + emitExprVal(*sn->channel) + ", "
                   + emitExprVal(*sn->value) + ");\n";
        }
        throw std::runtime_error("native backend: 不支持的语句类型");
    }

    // 单条语句里（任意深度）是否定义了嵌套 func
    static bool stmtHasFunc(const ast::Stmt* s) {
        if (!s) return false;
        if (dynamic_cast<const ast::FuncStmt*>(s)) return true;
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s))   return bodyHasFunc(b->statements);
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s))
            return stmtHasFunc(i->init.get()) || stmtHasFunc(i->thenBranch.get())
                || stmtHasFunc(i->elseBranch.get());
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s))   return stmtHasFunc(w->body.get());
        if (auto* fo = dynamic_cast<const ast::ForStmt*>(s))
            return stmtHasFunc(fo->initializer.get()) || stmtHasFunc(fo->body.get());
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s)) return stmtHasFunc(r->body.get());
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s))
            return stmtHasFunc(t->tryBlock.get()) || stmtHasFunc(t->catchBlock.get());
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            for (auto& cs : sw->cases) if (stmtHasFunc(cs.body.get())) return true;
        }
        return false;
    }

    // 体内（任意深度，含函数 / 类方法）是否出现某个语句种类。
    // wantGo=true 找 go；false 找 try。
    static bool stmtHasKind(const ast::Stmt* s, bool wantGo) {
        if (!s) return false;
        if (wantGo) { if (dynamic_cast<const ast::GoStmt*>(s)) return true; }
        else        { if (dynamic_cast<const ast::TryStmt*>(s)) return true; }
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
            for (auto& x : b->statements) if (stmtHasKind(x.get(), wantGo)) return true;
            return false;
        }
        if (auto* f = dynamic_cast<const ast::FuncStmt*>(s))
            return f->body && stmtHasKind(f->body.get(), wantGo);
        if (auto* c = dynamic_cast<const ast::ClassStmt*>(s)) {
            if (c->body) for (auto& x : c->body->statements) if (stmtHasKind(x.get(), wantGo)) return true;
            return false;
        }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s))
            return stmtHasKind(i->init.get(), wantGo) || stmtHasKind(i->thenBranch.get(), wantGo) ||
                   stmtHasKind(i->elseBranch.get(), wantGo);
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) return stmtHasKind(w->body.get(), wantGo);
        if (auto* fo = dynamic_cast<const ast::ForStmt*>(s))
            return stmtHasKind(fo->initializer.get(), wantGo) || stmtHasKind(fo->body.get(), wantGo);
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s)) return stmtHasKind(r->body.get(), wantGo);
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            for (auto& cs : sw->cases) if (stmtHasKind(cs.body.get(), wantGo)) return true;
            return false;
        }
        return false;
    }
    static bool stmtHasTry(const ast::Stmt* s) { return stmtHasKind(s, false); }
    static bool stmtHasGo(const ast::Stmt* s)  { return stmtHasKind(s, true); }
    static bool bodyHasGo(const std::vector<std::unique_ptr<ast::Stmt>>& stmts) {
        for (auto& s : stmts) if (stmtHasGo(s.get())) return true;
        return false;
    }
    static bool bodyHasTry(const std::vector<std::unique_ptr<ast::Stmt>>& stmts) {
        for (auto& s : stmts) if (stmtHasTry(s.get())) return true;
        return false;
    }

    // 体内（任意深度）是否定义了嵌套 func
    static bool bodyHasFunc(const std::vector<std::unique_ptr<ast::Stmt>>& stmts) {
        for (auto& s : stmts) if (stmtHasFunc(s.get())) return true;
        return false;
    }

    // 函数体内（任意深度）是否有 defer。
    //
    // 用于决定要不要在函数体第一行声明 eko_defer_stack。没声明的话
    // `defer` 生成的 __ds.push(...) 会编译不过，所以这个预扫和 emitStmt
    // 里的 DeferStmt 分支必须同步演进。
    //
    // 穿透嵌套块（if / for / while）—— defer 是**函数级**的，不是块级：
    // `if x { defer f() }` 的 f 要在函数返回时才跑，不是出 if 块时跑。
    //
    // 但**不下钻进嵌套 func**：那个 func 有自己的函数级 defer 栈。
    // 混在一起会让外层无谓地声明一个永不使用的 __ds，并让内层的 defer
    // 被算到外层头上。
    static bool stmtHasDefer(const ast::Stmt* s) {
        if (!s) return false;
        if (dynamic_cast<const ast::DeferStmt*>(s)) return true;
        // 嵌套 func 是独立的函数作用域，到此为止。
        if (dynamic_cast<const ast::FuncStmt*>(s)) return false;
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s))   return bodyHasDefer(b->statements);
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s))
            return stmtHasDefer(i->init.get()) || stmtHasDefer(i->thenBranch.get())
                || stmtHasDefer(i->elseBranch.get());
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s))   return stmtHasDefer(w->body.get());
        if (auto* fo = dynamic_cast<const ast::ForStmt*>(s))
            return stmtHasDefer(fo->initializer.get()) || stmtHasDefer(fo->body.get());
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s)) return stmtHasDefer(r->body.get());
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s))
            return stmtHasDefer(t->tryBlock.get()) || stmtHasDefer(t->catchBlock.get());
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
            for (auto& cs : sw->cases) if (stmtHasDefer(cs.body.get())) return true;
        }
        return false;
    }

    static bool bodyHasDefer(const std::vector<std::unique_ptr<ast::Stmt>>& stmts) {
        for (auto& s : stmts) if (stmtHasDefer(s.get())) return true;
        return false;
    }

    // 指针版：模块/顶层的语句表是 vector<ast::Stmt*>（不是 unique_ptr），
    // 见 loadImports 收集 lm.topStmts 的那两处 push_back。
    static bool bodyHasDefer(const std::vector<ast::Stmt*>& stmts) {
        for (auto* s : stmts) if (stmtHasDefer(s)) return true;
        return false;
    }

    // 体内（任意深度）定义的所有嵌套 func 名字。只用于 `go` 的悬垂检查。
    static void bodyFuncNames(const std::vector<std::unique_ptr<ast::Stmt>>& stmts,
                              std::set<std::string>& out) {
        for (auto& s : stmts) stmtFuncNames(s.get(), out);
    }

    // 单条语句里的嵌套 func 名字（结构与 stmtHasFunc 同形，但沿 include-only
    // 的语句树下钻，不进表达式）。
    static void stmtFuncNames(const ast::Stmt* s, std::set<std::string>& out) {
        if (!s) return;
        if (auto* f = dynamic_cast<const ast::FuncStmt*>(s)) { out.insert(f->name); return; }
        if (auto* b = dynamic_cast<const ast::BlockStmt*>(s)) { bodyFuncNames(b->statements, out); return; }
        if (auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
            stmtFuncNames(i->init.get(), out);
            stmtFuncNames(i->thenBranch.get(), out);
            stmtFuncNames(i->elseBranch.get(), out);
            return;
        }
        if (auto* w = dynamic_cast<const ast::WhileStmt*>(s)) { stmtFuncNames(w->body.get(), out); return; }
        if (auto* fo = dynamic_cast<const ast::ForStmt*>(s)) {
            stmtFuncNames(fo->initializer.get(), out);
            stmtFuncNames(fo->body.get(), out);
            return;
        }
        if (auto* r = dynamic_cast<const ast::RangeStmt*>(s)) { stmtFuncNames(r->body.get(), out); return; }
        if (auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
            stmtFuncNames(t->tryBlock.get(), out);
            stmtFuncNames(t->catchBlock.get(), out);
            return;
        }
        if (auto* sw = dynamic_cast<const ast::SwitchStmt*>(s))
            for (auto& cs : sw->cases) stmtFuncNames(cs.body.get(), out);
    }

    std::string emitFuncDef(const ast::FuncStmt& f, const std::string* nameOverride = nullptr) {
        FuncDepthGuard _fdg(funcBodyDepth_);
        // M1：本函数体是一帧，里面可能有 lambda 捕获形参/局部量并逃出去。
        checkFrameLambdaEscape(f);
        std::ostringstream o;
        std::string fname = nameOverride ? *nameOverride : f.name;
        // 签名特化只对本 TU 里登记过的函数生效（顶层函数 / 模块函数）；
        // 类方法不在 funcCpp_ 里，保持装箱。
        const FuncSig* sig = nullptr;
        {
            auto ci = funcCpp_.find(&f);
            if (ci != funcCpp_.end() && ci->second == fname) {
                auto it = funcSigs_.find(fname);
                if (it != funcSigs_.end()) sig = &it->second;
            }
        }
        int savedRetKind = currentRetKind_;
        currentRetKind_ = sig ? sig->ret : K_NONNUM;
        o << (sig ? cppKind(sig->ret) : "EkoValue") << " " << fname << "(";
        for (size_t i = 0; i < f.params.size(); ++i) {
            if (i) o << ", ";
            int k = sig ? sig->params[i] : K_NONNUM;
            o << cppKind(k) << " " << f.params[i];
        }
        o << ") {\n";
        // 闭包逃逸检查需要知道「当前函数的完整函数体」，在 emitStmt 之前挂上。
        auto* savedBody = currentFuncBody;
        currentFuncBody = &f.body->statements;
        // 本函数定义了嵌套 func ⇒ 它的局部量也一律装箱。
        // 嵌套 func 是 `[&]` 按引用捕获的，只有 EkoValue 才是"捕获到的那份
        // 状态"；若外层 acc 被特化成 `long long acc`、内层又把它当 EkoValue 用，
        // 两边对同一个名字的类型认知就不一致（内层读它是 long long，写它要
        // EkoValue），生成的 C++ 编译不过。两边一起装箱才自洽。
        auto savedNum = numVars;
        auto savedInt = intVars;
        auto savedFloat = floatVars;
        if (bodyHasFunc(f.body->statements)) {
            numVars.clear(); intVars.clear(); floatVars.clear();
        }
        // 新函数体：C++ 作用域栈清空，只留一个函数级作用域。
        varScopes.clear();
        varScopes.push_back({});
        bool hasReturn = false;
        // defer 栈必须是函数体的**第一条语句**。
        //
        // C++ 局部量按声明逆序析构，所以「第一条声明」= 「最后析构」= defer
        // 体执行时其他局部量仍然活着。`defer print(name)` 这类要读局部量的
        // defer 才能拿到正确的值；放后面会读到已析构的对象。
        if (bodyHasDefer(f.body->statements))
            o << "    eko_defer_stack __ds;\n";
        for (auto& st : f.body->statements) {
            if (dynamic_cast<const ast::ReturnStmt*>(st.get())) hasReturn = true;
            o << emitStmt(*st, 1);
        }
        // 已有 return 时不再补兜底：原来无条件追加 `return EkoValue::nil_();`
        // 会生成不可达代码，虽能编译但掩盖了「函数末尾缺 return」的真实情况。
        //
        // 特化返回的函数不能补 `nil_()`（返回类型是 long long/double）。
        // 这类函数在 planFuncSigs 里已用 definitelyReturns 证明「没有可达的
        // 落空路径」，所以下面的零值是**不可达**的，不会改变语义。
        if (!hasReturn) {
            if (currentRetKind_ == K_INT)        o << "    return 0LL;\n";
            else if (currentRetKind_ == K_FLOAT) o << "    return 0.0;\n";
            else                                 o << "    return EkoValue::nil_();\n";
        }
        currentFuncBody = savedBody;
        numVars = savedNum;
        intVars = savedInt;
        floatVars = savedFloat;
        currentRetKind_ = savedRetKind;
        varScopes.clear();
        o << "}\n\n";
        return o.str();
    }
};

} // namespace backends
