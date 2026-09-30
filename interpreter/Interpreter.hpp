#ifndef INTERPRETER_HPP
#define INTERPRETER_HPP

// 版本号（与 CMake project 版本保持一致）
#ifndef EKO_VERSION_MAJOR
#define EKO_VERSION_MAJOR 0
#endif
#ifndef EKO_VERSION_MINOR
#define EKO_VERSION_MINOR 1
#endif
#ifndef EKO_VERSION_PATCH
#define EKO_VERSION_PATCH 0
#endif

#include "compiler/Lexer.hpp"
#include "compiler/SemanticAnalyzer.hpp"
#include "compiler/Compiler.hpp"
#include "vm/VMBase.hpp"
#include "vm/VM.hpp"
#include "vm/VMOptimized.hpp"
#include "vm/GC.hpp"
#include "bytecode/BytecodeFile.hpp"
#include "cache/InlineCache.hpp"
#include "core/Value.hpp"
#include "core/Opcode.hpp"
#include "core/Prelude.hpp"
#include "core/Object.hpp"
#include "core/Dictionary.hpp"
#include "console/console.hpp"
#include "parser/parser.hpp"          // 路线 A：AST 来源（ast::Program）
#include "backends/NativeBackend.hpp" // 路线 A：AST → C++ 转译
#include "ir/ir.hpp"                  // T5：语义层 IR 数据结构
#include "ir/ir_builder.hpp"          // T5：AST → IR lowering
#include "ir/ir_verifier.hpp"         // T5：IR 校验 pass
#include <memory>
#include <string>
#include <functional>
#include <iostream>
#include <fstream>
#include <sstream>
#include <unordered_set>

class Interpreter {
public:
    struct Config {
        bool enable_semantic_analysis = true;
        bool enable_bytecode_cache = true;
        bool debug_mode = false;
        bool use_optimized_vm = true;
        bool disassemble = false;
        bool trace = false;
        bool dump_ast = false;
        bool dump_ir = false;   // T5：输出 AST → IR 的中间表示（不执行）
        bool verify_ir = false; // T5：dump-ir 时附加 IR 校验 pass
        bool print_gc_stats = false;
        size_t gc_threshold = 1024 * 1024;
        size_t max_heap = 0;   // 8.5 内存上限（字节），0 = 不限制
    };

    struct Result {
        bool success;
        std::string error_message;
        int error_line;
        int error_column;

        Result() : success(true), error_line(0), error_column(0) {}
    };

private:
    Config config;
    Lexer lexer;
    SemanticAnalyzer semantic_analyzer;
    Compiler compiler;
    VMBase* vm;
    bool vm_owned;

    Result last_result;

    // 12.1 模块系统
    std::string currentFileDir_;                                        // 当前执行文件所在目录
    std::unordered_map<std::string, std::unordered_map<std::string, Value>> moduleExports_; // 已加载模块的导出（临时：导出名为 → 模块内相对 fnIdx）
    std::unordered_set<std::string> loadingModules_;                    // 正在加载的模块（循环检测）
    // 待注入的模块函数表：loadModule 时暂存，run() 中 setFunctions 之后再注入主 VM
    struct PendingModuleFns {
        std::vector<VMBase::FunctionEntry> functions;                   // 模块的函数条目
        std::unordered_map<std::string, int> exportFnIndices;          // 导出名 → 模块函数表内的本地索引
        std::vector<uint8_t> moduleBytecode;                           // 模块的字节码（需追加到主 VM）
        std::vector<Value> moduleConstants;                            // 模块的常量池（需追加到主 VM）
        // 模块的方法分派表。下标是**模块本地**的，合并时要加函数表偏移
        // （见 run() 里合并 pending.functions 那段）。
        std::unordered_map<std::string, uint8_t> methods;
    };
    std::vector<std::pair<std::string, PendingModuleFns>> pendingModules_;

    std::string readFileStr(const std::string& filename) {
        std::ifstream file(filename, std::ios::binary);
        if (!file) return "";
        std::ostringstream ss;
        ss << file.rdbuf();
        return ss.str();
    }

    // 解析模块路径：相对当前文件 → lib/ 子目录
    std::string resolveModulePath(const std::string& moduleName) {
        // 1. 相对当前文件目录
        if (!currentFileDir_.empty()) {
            std::string p = currentFileDir_ + "/" + moduleName + ".eko";
            std::ifstream f(p);
            if (f) return p;
        }
        // 2. 相对当前文件的 lib/ 子目录
        if (!currentFileDir_.empty()) {
            std::string p = currentFileDir_ + "/lib/" + moduleName + ".eko";
            std::ifstream f(p);
            if (f) return p;
        }
        // 3. 当前工作目录
        {
            std::string p = moduleName + ".eko";
            std::ifstream f(p);
            if (f) return p;
        }
        // 4. 当前工作目录的 lib/
        {
            std::string p = "lib/" + moduleName + ".eko";
            std::ifstream f(p);
            if (f) return p;
        }
        return "";
    }

    // 编译并执行模块，收集其导出的全局变量
    bool loadModule(const std::string& moduleName) {
        if (moduleExports_.count(moduleName)) return true; // 已加载
        if (loadingModules_.count(moduleName)) {
            std::cerr << "模块循环引用: " << moduleName << std::endl;
            return false;
        }
        loadingModules_.insert(moduleName);

        std::string path = resolveModulePath(moduleName);
        if (path.empty()) {
            std::cerr << "无法找到模块: " << moduleName << ".eko" << std::endl;
            loadingModules_.erase(moduleName);
            return false;
        }

        std::string source = readFileStr(path);
        if (source.empty()) {
            std::cerr << "模块文件为空: " << path << std::endl;
            loadingModules_.erase(moduleName);
            return false;
        }

        // 保存/恢复当前文件目录（支持嵌套 import）
        std::string prevDir = currentFileDir_;
        // 从 path 提取目录
        auto lastSep = path.find_last_of("/\\");
        currentFileDir_ = (lastSep != std::string::npos) ? path.substr(0, lastSep) : ".";

        // 词法分析
        Lexer modLexer;
        std::vector<Token> tokens = modLexer.tokenize(source);
        if (!tokens.empty() && tokens.back().kind == TokenKind::ERROR) {
            std::cerr << "模块词法错误 [" << moduleName << "]: " << tokens.back().text << std::endl;
            currentFileDir_ = prevDir;
            loadingModules_.erase(moduleName);
            return false;
        }

        // 递归预处理模块中的 import
        preprocessImports(source, currentFileDir_);

        // 编译
        Compiler modCompiler;
        if (!modCompiler.compile(source)) {
            if (!modCompiler.getErrors().empty()) {
                const auto& err = modCompiler.getErrors().front();
                std::cerr << "模块编译错误 [" << moduleName << "]:" << err.line << ":" << err.column
                          << ": " << err.message << std::endl;
            } else {
                std::cerr << "模块编译失败: " << moduleName << std::endl;
            }
            currentFileDir_ = prevDir;
            loadingModules_.erase(moduleName);
            return false;
        }

        // 执行：用临时 VM 运行模块代码
        VM modVM;
        for (const auto& c : modCompiler.getConstants()) modVM.addConstant(c);
        modVM.load(modCompiler.getBytecode());
        std::vector<VMBase::FunctionEntry> fns;
        for (const auto& f : modCompiler.getFunctions()) {
            VMBase::FunctionEntry e;
            e.entry = f.entry;
            e.arity = f.arity;
            e.nlocals = f.nlocals;
            fns.push_back(e);
        }
        modVM.setFunctions(fns);
        modVM.setMethodTable(modCompiler.getMethodIndex());

        // 收集导出：扫描 export 语句标记的变量，或收集所有顶层全局变量
        std::unordered_map<std::string, Value> exports;

        // 将模块的字节码、常量、函数表暂存（深拷贝常量池以避免 modVM GC 释放共享对象）
        PendingModuleFns pending;
        pending.moduleBytecode = modCompiler.getBytecode();
        pending.methods = modCompiler.getMethodIndex();
        // 深拷贝常量池：StringObject 等堆对象需要独立副本，避免 modVM GC 析构时释放
        for (const auto& c : modCompiler.getConstants()) {
            if (c.isObject() && c.getObject()) {
                Object* obj = static_cast<Object*>(c.getObject());
                if (obj->type == ObjectType::STRING) {
                    auto* so = static_cast<StringObject*>(obj);
                    Value newC;
                    newC.type = ValueType::OBJECT;
                    newC.as_object = StringObject::create(so->c_str());
                    pending.moduleConstants.push_back(newC);
                } else {
                    pending.moduleConstants.push_back(c);
                }
            } else {
                pending.moduleConstants.push_back(c);
            }
        }
        for (const auto& f : modCompiler.getFunctions()) {
            VMBase::FunctionEntry e;
            e.entry = f.entry;
            e.arity = f.arity;
            e.nlocals = f.nlocals;
            pending.functions.push_back(e);
        }

        // 运行模块
        modVM.run();

        // 从模块源码中提取 export 标记的名称
        Lexer scanLexer;
        auto scanTokens = scanLexer.tokenize(source);
        bool inExport = false;
        for (const auto& t : scanTokens) {
            if (t.kind == TokenKind::EXPORT) {
                inExport = true;
                continue;
            }
            if (inExport && t.kind == TokenKind::IDENTIFIER) {
                // 检查是否是函数（通过编译器的函数表查找）
                int fnIdx = modCompiler.lookupFunctionPublic(t.text);
                if (fnIdx >= 0) {
                    // 函数：暂存本地索引，run() 注入后再计算主 VM 索引
                    pending.exportFnIndices[t.text] = fnIdx;
                    exports[t.text] = Value::fromInt(fnIdx); // 临时占位
                } else {
                    // 非函数：从模块 VM 获取值
                    Value val = modVM.getGlobal(t.text);
                    if (!val.isNil()) {
                        exports[t.text] = val;
                    }
                }
                inExport = false;
            } else if (inExport && t.kind != TokenKind::SEMICOLON) {
                inExport = false;
            }
        }
        // 如果没有 export 标记，收集所有非内建全局变量
        if (exports.empty()) {
            auto globals = modVM.getGlobalNames();
            for (const auto& name : globals) {
                int fnIdx = modCompiler.lookupFunctionPublic(name);
                if (fnIdx >= 0) {
                    pending.exportFnIndices[name] = fnIdx;
                    exports[name] = Value::fromInt(fnIdx); // 临时占位
                } else {
                    Value val = modVM.getGlobal(name);
                    if (!val.isNil()) {
                        exports[name] = val;
                    }
                }
            }
        }

        moduleExports_[moduleName] = exports;
        pendingModules_.push_back({moduleName, std::move(pending)});
        currentFileDir_ = prevDir;
        loadingModules_.erase(moduleName);

        if (config.debug_mode) {
            std::cout << "=== Loaded module: " << moduleName << " (" << exports.size() << " exports) ===" << std::endl;
        }
        return true;
    }

    // 预处理源码中的 import 语句：编译模块并注入全局命名空间
    // 通过词法分析扫描 import，然后从源码中移除 import 行
    void preprocessImports(std::string& source, const std::string& /*baseDir*/) {
        Lexer scanLexer;
        auto tokens = scanLexer.tokenize(source);

        // 收集所有 import 语句的模块名和行范围
        struct ImportInfo {
            std::string moduleName;
            size_t startToken;  // import 关键字的 token 索引
            size_t endToken;    // import 语句结束的 token 索引（含 ;）
        };
        std::vector<ImportInfo> imports;

        for (size_t i = 0; i < tokens.size(); ++i) {
            if (tokens[i].kind == TokenKind::IMPORT) {
                size_t start = i;
                // 找到字符串字面量（模块名）
                std::string modName;
                size_t j = i + 1;
                while (j < tokens.size() && tokens[j].kind != TokenKind::SEMICOLON) {
                    if (tokens[j].kind == TokenKind::STRING) {
                        modName = tokens[j].text;
                    }
                    j++;
                }
                if (!modName.empty()) {
                    imports.push_back({modName, start, j < tokens.size() ? j : j - 1});
                }
            }
        }

        if (imports.empty()) return;

        // 加载每个模块
        for (auto& imp : imports) {
            if (!loadModule(imp.moduleName)) {
                last_result.success = false;
                last_result.error_message = "Failed to load module: " + imp.moduleName;
                return;
            }
        }

        // import 语句保留原样：编译器会跳过，语义分析器会将模块名注册为全局变量
    }

    // 8.2 将 VM 运行期错误（含受控 OOM）转入 last_result
    void captureVMError() {
        VMBase* base = vm;
        (void)base;
        if (auto* v = dynamic_cast<VM*>(vm)) {
            if (v->hasError()) {
                last_result.success = false;
                last_result.error_message = v->getErrorMessage();
            }
        } else if (auto* vo = dynamic_cast<VMOptimized*>(vm)) {
            if (vo->hasError()) {
                last_result.success = false;
                last_result.error_message = vo->getErrorMessage();
            }
        }
    }

    void printTokens(const std::vector<Token>& tokens) {
        std::cout << "=== Tokens ===" << std::endl;
        for (const auto& tok : tokens) {
            std::cout << "[" << tok.line << ":" << tok.column << "] "
                      << lexer.kindToString(tok.kind);
            if (!tok.text.empty()) std::cout << " " << tok.text;
            std::cout << std::endl;
        }
    }

    void printSemanticErrors() {
        for (const auto& err : semantic_analyzer.getErrors()) {
            std::cerr << "Semantic Error [" << err.line << ":" << err.column << "]: "
                      << err.message << std::endl;
        }
    }

    void initVM() {
        if (vm_owned && vm) {
            delete vm;
        }
        if (config.use_optimized_vm) {
            vm = new VMOptimized();
        } else {
            vm = new VM();
        }
        vm_owned = true;
        vm->setTrace(config.trace);

        // 8.5 透传内存上限
        if (config.max_heap > 0) {
            if (auto* v = dynamic_cast<VM*>(vm)) v->setMaxHeap(config.max_heap);
            else if (auto* vo = dynamic_cast<VMOptimized*>(vm)) vo->setMaxHeap(config.max_heap);
        }
        // 8.4 GC 阈值透传
        if (auto* v = dynamic_cast<VM*>(vm)) v->getGC().setThreshold(config.gc_threshold);
        else if (auto* vo = dynamic_cast<VMOptimized*>(vm)) vo->getGC().setThreshold(config.gc_threshold);
    }

public:
    Interpreter() : vm(nullptr), vm_owned(false) { initVM(); }
    explicit Interpreter(const Config& cfg) : config(cfg), vm(nullptr), vm_owned(false) { initVM(); }
    ~Interpreter() { if (vm_owned && vm) delete vm; }

    void setCurrentFileDir(const std::string& dir) { currentFileDir_ = dir; }

    void reset() {
        if (vm_owned && vm) {
            delete vm;
            vm = nullptr;
            vm_owned = false;
        }
    }

    void setConfig(const Config& cfg) {
        config = cfg;
        if (vm_owned) {
            delete vm;
            initVM();
        }
    }
    const Config& getConfig() const { return config; }
    const Result& getLastResult() const { return last_result; }

    Result run(const std::string& source) {
        last_result = Result();

        // 12.1 预处理 import 语句：加载模块并从源码中移除 import 行
        std::string processedSource = source;
        preprocessImports(processedSource, currentFileDir_);

        if (!last_result.success) {
            return last_result;
        }

        // 字节码缓存（5.5）：先进行源码哈希校验，命中则直接加载缓存
        // 含 import 的源文件跳过缓存（模块需要运行时合并字节码）
        if (config.enable_bytecode_cache && source.find("import") == std::string::npos) {
            std::string cachePath = BytecodeFile::defaultCachePath(source);
            BytecodeFile cached;
            if (cached.read(cachePath) && cached.validate(source)) {
                if (config.debug_mode) {
                    std::cout << "=== Bytecode cache hit (format v"
                              << (int)BytecodeFile::formatVersion() << ") ===" << std::endl;
                }
                initVM();
                for (const auto& constant : cached.constants) {
                    vm->addConstant(constant);
                }
                vm->load(cached.bytecode);
                {
                    std::vector<VMBase::FunctionEntry> fns;
                    for (const auto& f : cached.functions) {
                        VMBase::FunctionEntry e;
                        e.entry = f.entry;
                        e.arity = f.arity;
                        e.nlocals = f.nlocals;
                        fns.push_back(e);
                    }
                    vm->setFunctions(fns);
                    // 方法分派表：缓存里没单独存，从函数名反推（见
                    // BytecodeFile::deriveMethodTable 的理由）
                    vm->setMethodTable(BytecodeFile::deriveMethodTable(cached.functions));
                }
                vm->run();
                captureVMError();
                return last_result;
            }
        }

        if (config.debug_mode) {
            std::cout << "=== Lexical Analysis ===" << std::endl;
        }

        std::vector<Token> tokens = lexer.tokenize(processedSource);

        if (!tokens.empty() && tokens.back().kind == TokenKind::ERROR) {
            last_result.success = false;
            last_result.error_message = "Lexical error: 非法字符 '" + tokens.back().text + "'";
            last_result.error_line = tokens.back().line;
            last_result.error_column = tokens.back().column;
            return last_result;
        }

        if (config.debug_mode) {
            printTokens(tokens);
        }

        if (config.enable_semantic_analysis) {
            if (config.debug_mode) {
                std::cout << "\n=== Semantic Analysis ===" << std::endl;
            }

            if (!semantic_analyzer.analyze(tokens)) {
                last_result.success = false;
                last_result.error_message = "Semantic errors found";
                if (!semantic_analyzer.getErrors().empty()) {
                    const auto& err = semantic_analyzer.getErrors()[0];
                    last_result.error_line = err.line;
                    last_result.error_column = err.column;
                    last_result.error_message = err.message;
                }
                if (config.debug_mode) {
                    printSemanticErrors();
                }
                return last_result;
            }
        }

        if (config.debug_mode) {
            std::cout << "\n=== Compilation ===" << std::endl;
        }

        if (!compiler.compile(processedSource)) {
            last_result.success = false;
            if (!compiler.getErrors().empty()) {
                const auto& err = compiler.getErrors().front();
                last_result.error_line = err.line;
                last_result.error_column = err.column;
                last_result.error_message = err.message;
            } else {
                last_result.error_message = "Compilation failed";
            }
            return last_result;
        }

        if (config.debug_mode) {
            std::cout << "Bytecode size: " << compiler.getBytecode().size() << std::endl;
            std::cout << "Constants: " << compiler.getConstants().size() << std::endl;
        }

        // 12.1 合并模块字节码和常量到主 VM
        // 先收集主程序的字节码和常量
        std::vector<uint8_t> mergedBytecode(compiler.getBytecode().begin(), compiler.getBytecode().end());
        std::vector<Value> mergedConstants(compiler.getConstants().begin(), compiler.getConstants().end());
        std::vector<VMBase::FunctionEntry> mergedFunctions;
        for (const auto& f : compiler.getFunctions()) {
            VMBase::FunctionEntry e;
            e.entry = f.entry;
            e.arity = f.arity;
            e.nlocals = f.nlocals;
            mergedFunctions.push_back(e);
        }
        // 方法分派表。主程序的下标和 mergedFunctions 同序，直接用编译器的表；
        // 模块的表在下面合并时要加偏移（模块函数是追加在主程序之后的）。
        std::unordered_map<std::string, uint8_t> mergedMethods =
            compiler.getMethodIndex();

        // 追加每个模块的常量和字节码，修正常量索引和函数偏移
        for (auto& [modName, pending] : pendingModules_) {
            size_t constOffset = mergedConstants.size();
            // 追加模块常量
            for (const auto& c : pending.moduleConstants) {
                mergedConstants.push_back(c);
            }
            // 追加模块字节码前，先修正其中的常量索引引用
            size_t codeOffset = mergedBytecode.size();
            for (size_t i = 0; i < pending.moduleBytecode.size(); ) {
                uint8_t op = pending.moduleBytecode[i];
                switch (op) {
                    case OP_LOAD_CONST:   // op reg constIdx
                    case OP_LOAD_GLOBAL:  // op reg nameIdx
                    case OP_STORE_GLOBAL: // op reg nameIdx
                        if (i + 2 < pending.moduleBytecode.size()) {
                            pending.moduleBytecode[i + 2] += static_cast<uint8_t>(constOffset);
                        }
                        i += 3;
                        break;
                    case OP_GET_FIELD:    // op dst obj nameIdx
                    case OP_SET_FIELD:    // op obj nameIdx val
                        if (i + 3 < pending.moduleBytecode.size()) {
                            pending.moduleBytecode[i + 3] += static_cast<uint8_t>(constOffset);
                        }
                        i += 4;
                        break;
                    case OP_CLOSURE: {    // op cloReg fnIdx uvCount [uvRegs...]
                        if (i + 3 < pending.moduleBytecode.size()) {
                            pending.moduleBytecode[i + 2] += static_cast<uint8_t>(mergedFunctions.size());
                        }
                        uint8_t uvCount = pending.moduleBytecode[i + 3];
                        i += 4 + uvCount;
                        break;
                    }
                    default:
                        i++;
                        break;
                }
            }
            // 追加模块字节码
            mergedBytecode.insert(mergedBytecode.end(), pending.moduleBytecode.begin(), pending.moduleBytecode.end());
            // 追加模块函数条目（修正 entry 偏移）
            uint8_t moduleFnBase = static_cast<uint8_t>(mergedFunctions.size());
            for (auto& fn : pending.functions) {
                VMBase::FunctionEntry e;
                e.entry = static_cast<uint16_t>(fn.entry + codeOffset);
                e.arity = fn.arity;
                e.nlocals = fn.nlocals;
                mergedFunctions.push_back(e);
            }
            // 模块方法的下标要加上 base 才指向合并后函数表里的位置。
            // 不加就是「跨模块调方法静默调到别人的函数上」—— 那种 bug 极难查。
            for (const auto& [mkey, midx] : pending.methods) {
                mergedMethods[mkey] = static_cast<uint8_t>(midx + moduleFnBase);
            }
            // 更新 moduleExports_ 中函数类型导出的索引
            for (auto& [expName, localIdx] : pending.exportFnIndices) {
                moduleExports_[modName][expName] = Value::fromInt(static_cast<int>(mergedFunctions.size() - pending.functions.size() + localIdx));
            }
        }
        pendingModules_.clear();

        // 将合并后的字节码、常量、函数表一次性加载到 VM
        for (const auto& c : mergedConstants) {
            vm->addConstant(c);
        }
        vm->load(mergedBytecode);
        vm->setFunctions(mergedFunctions);
        vm->setMethodTable(mergedMethods);

        if (config.debug_mode) {
            std::cout << "\n=== Execution ===" << std::endl;
        }

        // 12.1 注入模块命名空间到 VM 全局变量
        for (auto& kv : moduleExports_) {
            auto* modMap = MapObject::create(8);
            for (auto& ev : kv.second) {
                modMap->set(ev.first.c_str(), ev.second);
            }
            vm->setGlobal(kv.first, Value::fromObject(modMap));
        }

        // 启动协程调度器。必须发生在 vm->run() 之前 —— op_go 会往
        // 调度器队列里投任务，若调度器没起来就只能报错退出。
        // 全局表以指针共享（Program::globals = &vm 的 globals），
        // 所以协程里的赋值对主协程可见，语义与 Go 一致。
        VMOptimized* opt = dynamic_cast<VMOptimized*>(vm);
        if (opt) {
            opt->enableScheduler();
        }

        vm->run();

        // 主流程跑完后等待所有 go 出来的协程结束。
        // 旧的 detach 实现靠进程退出兜底，输出常常只出现一半。
        if (opt && opt->scheduler()) {
            if (!opt->scheduler()->waitAllDone(5000)) {
                std::cerr << "warning: 协程未在 5s 内全部结束，强制退出" << std::endl;
            }
            opt->disableScheduler();
        }
        captureVMError();

        // 字节码缓存（5.5）：执行成功后写入缓存（含源码哈希）
        // 含 import 的源文件不写缓存（模块需要运行时合并字节码）
        if (config.enable_bytecode_cache && processedSource.find("import") == std::string::npos) {
            BytecodeFile out;
            out.bytecode = compiler.getBytecode();
            out.constants = compiler.getConstants();
            for (const auto& f : compiler.getFunctions()) {
                BytecodeFile::FunctionInfo fi;
                fi.entry = f.entry;
                fi.arity = f.arity;
                fi.nlocals = f.nlocals;
                fi.name = f.name;
                out.functions.push_back(fi);
            }
            out.write(BytecodeFile::defaultCachePath(processedSource), processedSource);
        }

        return last_result;
    }

    Result runFile(const std::string& filename) {
        std::ifstream file(filename, std::ios::binary);
        if (!file) {
            last_result.success = false;
            last_result.error_message = "Cannot open file: " + filename;
            return last_result;
        }

        // 设置当前文件目录（用于相对路径 import 解析）
        auto lastSep = filename.find_last_of("/\\");
        currentFileDir_ = (lastSep != std::string::npos) ? filename.substr(0, lastSep) : ".";

        std::ostringstream ss;
        ss << file.rdbuf();
        return run(ss.str());
    }

    bool saveBytecode(const std::string& filename) {
        BytecodeFile bc;
        bc.bytecode = compiler.getBytecode();
        bc.constants = compiler.getConstants();
        return bc.write(filename);
    }

    bool loadBytecode(const std::string& filename) {
        BytecodeFile bc;
        if (!bc.read(filename)) {
            return false;
        }

        initVM();
        for (const auto& constant : bc.constants) {
            vm->addConstant(constant);
        }
        vm->load(bc.bytecode);
        return true;
    }

    VMBase& getVM() { return *vm; }
    const VMBase& getVM() const { return *vm; }

    // 10.3 可观测性：AST 转储（由词法 token 重建轻量 AST 并打印）
    void dumpAST(const std::string& source) {
        Lexer lex;
        std::vector<Token> tokens = lex.tokenize(source);
        if (!tokens.empty() && tokens.back().kind == TokenKind::ERROR) {
            std::cerr << "AST 导出失败：词法错误（'" << tokens.back().text << "'）\n";
            return;
        }
        std::cout << "=== AST Dump ===" << std::endl;
        std::function<void(size_t&, int)> printExpr = [&](size_t& p, int depth) mutable {
            auto indent = [&](int d) { for (int k = 0; k < d; ++k) std::cout << "  "; };
            while (p < tokens.size()) {
                const Token& t = tokens[p];
                if (t.kind == TokenKind::SEMICOLON) { ++p; break; }
                if (t.kind == TokenKind::RBRACE || t.kind == TokenKind::RPAREN) { ++p; break; }
                indent(depth);
                switch (t.kind) {
                    case TokenKind::IDENTIFIER: std::cout << "Ident(" << t.text << ")\n"; break;
                    case TokenKind::INT: std::cout << "Int(" << t.text << ")\n"; break;
                    case TokenKind::FLOAT: std::cout << "Float(" << t.text << ")\n"; break;
                    case TokenKind::STRING: std::cout << "String(\"" << t.text << "\")\n"; break;
                    case TokenKind::IF: case TokenKind::WHILE: case TokenKind::FOR: case TokenKind::FUNC:
                        std::cout << "Keyword(" << t.text << ")\n";
                        if (t.text == "if" || t.text == "while" || t.text == "for" || t.text == "func") {
                            size_t q = p + 1;
                            while (q < tokens.size() && tokens[q].kind != TokenKind::LBRACE) ++q;
                            if (q < tokens.size()) {
                                size_t body = q + 1;
                                size_t bguard = 0;
                                const size_t bmax = tokens.size() + 4;
                                while (body < tokens.size() && tokens[body].kind != TokenKind::RBRACE && bguard++ < bmax) {
                                    size_t bbefore = body;
                                    printExpr(body, depth + 1);
                                    if (body <= bbefore) ++body;
                                }
                                p = (body < tokens.size()) ? body + 1 : q + 1;
                                return;
                            }
                        }
                        break;
                    default:
                        std::cout << lex.kindToString(t.kind) << "\n";
                        break;
                }
                ++p;
            }
        };
        size_t i = 0;
        int stmtIdx = 0;
        size_t safety = 0;
        const size_t safetyMax = tokens.size() * 4 + 16;
        while (i < tokens.size() && safety++ < safetyMax) {
            if (tokens[i].kind == TokenKind::SEMICOLON) { ++i; continue; }
            std::cout << "Stmt#" << (stmtIdx++) << ":\n";
            size_t before = i;
            printExpr(i, 1);
            if (i <= before) ++i;
        }
    }

    // T5：IR 文本 dump（AST → IR lowering，不执行）
    void dumpIR(const std::string& source) {
        Lexer lex;
        std::vector<Token> tokens = lex.tokenize(source);

        bool hasErr = false;
        auto prog = parser::Parser::parse(tokens, hasErr);
        if (hasErr) {
            std::cerr << "parse error: cannot build IR (AST has errors)\n";
            return;
        }

        // AST → IR
        IRModule module;
        IRBuilder builder(module);
        builder.build(*prog);

        // 校验 pass（可选）
        if (config.verify_ir) {
            IRVerifier verifier;
            bool ok = verifier.verify(module);
            std::cout << "; IR verify: " << (ok ? "OK" : "FAILED") << "\n";
            if (!ok) {
                for (const auto& m : module.errors) {
                    std::cout << ";   " << m << "\n";
                }
            }
        }

        std::cout << module.dump();
    }

    // 10.3 可观测性：打印 GC 统计
    void printGCStats() {
        VM* vmPtr = dynamic_cast<VM*>(vm);
        GarbageCollector* g = vmPtr ? &vmPtr->getGC() : nullptr;
        if (!g) {
            std::cout << "=== GC Stats: 不可用（VM 未暴露 GC） ===" << std::endl;
            return;
        }
        const auto& s = g->getStats();
        std::cout << "=== GC Stats ===" << std::endl;
        std::cout << "  bytes_allocated: " << s.bytes_allocated << std::endl;
        std::cout << "  bytes_freed: " << s.bytes_freed << std::endl;
        std::cout << "  objects_alive: " << s.objects_alive << std::endl;
        std::cout << "  collections: " << s.gc_count << std::endl;
    }

    // 10.4 交互式 REPL（逐行读取并执行，输入 exit/quit 退出）
    void repl() {
        std::cout << "eko REPL (v" << EKO_VERSION_MAJOR << "." << EKO_VERSION_MINOR << "."
                  << EKO_VERSION_PATCH << ") — 输入 exit 退出\n";
        std::string line;
        while (true) {
            std::cout << "eko> ";
            std::cout.flush();
            if (!std::getline(std::cin, line)) break;
            if (line == "exit" || line == "quit") break;
            if (line.empty()) continue;
            Config cfg = config;
            cfg.enable_bytecode_cache = false;
            Interpreter sub(cfg);
            // 同样注入内置数学库。REPL 每行都用**全新的** Interpreter 求值
            // （这里的 sub 不是复用的），所以必须逐行注入，否则 abs/min/max
            // 在 REPL 里会报 "Variable 'abs' not declared" —— 而它们跑脚本时
            // 是能用的。同一个语言两套可用性不可接受。
            Result r = sub.run(eko_prelude::inject(line));
            if (!r.success) std::cerr << "错误: " << r.error_message << "\n";
        }
    }

    // 从内存中的字节码字符串执行（用于 --read-eko）
    Result runBytecode(const std::string& bcData) {
        last_result = Result();
        initVM();
        BytecodeFile bc;
        if (!bc.readFromMemory(bcData) || !bc.validate("")) {
            last_result.success = false;
            last_result.error_message = "Invalid .bc bytecode";
            return last_result;
        }
        for (const auto& c : bc.constants) vm->addConstant(c);
        vm->load(bc.bytecode);
        std::vector<VMBase::FunctionEntry> fns;
        for (const auto& f : bc.functions) {
            VMBase::FunctionEntry e; e.entry = f.entry; e.arity = f.arity; e.nlocals = f.nlocals;
            fns.push_back(e);
        }
        vm->setFunctions(fns);
        vm->setMethodTable(BytecodeFile::deriveMethodTable(bc.functions));
        vm->run();
        captureVMError();
        return last_result;
    }

    GarbageCollector* getGC() {
        if (auto* v = dynamic_cast<VM*>(vm)) return &v->getGC();
        if (auto* vo = dynamic_cast<VMOptimized*>(vm)) return &vo->getGC();
        return nullptr;
    }

    // 反汇编：编译源码后，按操作码布局逐条打印助记符与操作数（6.5 / 10.3）
    void disassemble(const std::string& source) {
        Compiler comp;
        if (!comp.compile(source)) {
            std::cerr << "反汇编失败：编译错误" << std::endl;
            return;
        }
        const auto& consts = comp.getConstants();
        std::cout << "=== Constants (" << consts.size() << ") ===" << std::endl;
        for (size_t i = 0; i < consts.size(); ++i) {
            std::cout << "  [" << i << "] ";
            const Value& v = consts[i];
            if (v.isInt()) std::cout << "int " << v.getInt();
            else if (v.isFloat()) std::cout << "float " << v.getFloat();
            else if (v.isBool()) std::cout << "bool " << (v.getBool() ? "true" : "false");
            else if (v.isNil()) std::cout << "nil";
            else if (v.isObject()) {
                Object* o = static_cast<Object*>(v.getObject());
                if (o && o->type == ObjectType::STRING)
                    std::cout << "string \"" << static_cast<StringObject*>(o)->c_str() << "\"";
                else std::cout << "<object>";
            }
            std::cout << std::endl;
        }
        comp.disassemble();
    }
};

#endif
