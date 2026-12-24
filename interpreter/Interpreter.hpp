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
// M1-E 步骤 2：initVM() 需要按 gcOptions() 造具体实现，所以这里同时要
// 接口（IGC）与**两个实现**（HeapGC / NoneGC）。
// vm/GC.hpp 仍然 include：它带着 core/ObjectFactory.hpp（带 GC 重载的
// create 的唯一定义处，链接必需）。但它**不再**是本文件拿实现的方式。
#include "core/IGC.hpp"
#include "core/HeapGC.hpp"
#include "core/NoneGC.hpp"
#include "core/GcOptions.hpp"
#include "core/ObjectFactory.hpp"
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
    // 调度器是否已由本对象启动。runWithScheduler 的两个半段各自幂等，
    // 所以同一路径重入（initVM 重建 VM 后旧标志会失效）也不会二次启动。
    bool scheduler_started_ = false;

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
        // 位宽 uint16_t（VERSION 7）：与编译器给的 methodIndex_ 一致。
        std::unordered_map<std::string, uint16_t> methods;
    };
    std::vector<std::pair<std::string, PendingModuleFns>> pendingModules_;

    // B0.3：`import "gc"` 已出现，且它**改变了** gcOptions().strategy。
    //
    // 为什么需要这个标志：VM（连同它的 GC 实现）在 Interpreter 构造时就定下了
    // —— `createGC()` 只在 `initVM()` 里跑，而构造函数早于 `run(source)`。
    // 所以在 preprocessImports 里改 gcOptions() **不会**换掉已构造的 VM 的 GC。
    // 必须由 run() 看到本标志后重建一次 VM。
    //
    // 重建是安全的：此时一个字节码都还没编译、常量池是空的，丢弃旧 VM 不丢任何状态。
    bool gcImportChangedStrategy_ = false;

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
            std::cerr << "模块词法错误 [" << moduleName << "]: "
                      << Lexer::describeErrorToken(tokens.back()) << std::endl;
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
        // M1-E：VM 现在必须显式接一个 GC（没有默认构造，见 VM.hpp 的说明）。
        // 模块 VM 同样按 gcOptions() 选实现 —— 刻意不硬编码成 mark-sweep：
        // 那样 --gc=none 就会在模块路径上变成静默回退，与「不静默回退」的
        // 原则冲突（--gc=none 必须全局一致）。
        VM modVM(createGC());
        for (const auto& c : modCompiler.getConstants()) modVM.addConstant(c);
        modVM.load(modCompiler.getBytecode());
        std::vector<VMBase::FunctionEntry> fns;
        for (const auto& f : modCompiler.getFunctions()) {
            VMBase::FunctionEntry e;
            e.entry = f.entry;
            e.arity = f.arity;
            e.nlocals = f.nlocals;
            e.name = f.name;      // M1：名字只用于诊断打印（printValue）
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
                    newC.type = ValueType::STRING;
                    // 模块导出的字符串常量：暂用非 GC 版本创建。
                    // 这些常量会在 run() 中通过 vm->addConstant() 加载到主 VM，
                    // VMOptimized::addConstant 会自动调用 adoptOnce 注册到 GC。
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
            e.name = f.name;      // M1：同上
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

    // 预处理源码中的 import 语句：编译模块并注入全局命名空间。
    //
    // 注意（2026-09-30 更正）：本函数**不**从源码中移除 import 行 —— import 语句
    // 原样留在源码里，由编译器消费（Compiler.hpp 的 IMPORT 分支）、由语义分析器
    // 把模块名注册为全局变量（SemanticAnalyzer.hpp 的 IMPORT 分支）。
    // 本函数负责的是「在编译之前把模块真正加载并执行」。
    void preprocessImports(std::string& source, const std::string& /*baseDir*/) {
        Lexer scanLexer;
        auto tokens = scanLexer.tokenize(source);

        // 收集所有 import 语句的模块名和行范围
        struct ImportInfo {
            std::string moduleName;
            size_t startToken;  // import 关键字的 token 索引
            size_t endToken;    // import 语句结束的 token 索引（含 ;）
            int line;           // import 关键字所在行（报错用）
            int column;         // import 关键字所在列（报错用）
        };
        std::vector<ImportInfo> imports;
        bool sawGcImport = false;
        int gcLine = 0, gcColumn = 0;   // `import "gc"` 所在位置（报保留名冲突用）

        for (size_t i = 0; i < tokens.size(); ++i) {
            if (tokens[i].kind != TokenKind::IMPORT) continue;

            const int line = tokens[i].line, column = tokens[i].column;
            const size_t start = i;
            size_t j = i + 1;

            // B0.3：**严格**校验 import 的形状。
            //
            // 旧实现从 import 一直扫到下一个 ';'，期间取最后一个 STRING 当模块名。
            // 那会静默吃掉毫不相干的字符串：实测
            //     import gc
            //     print("after")
            // 把 "after" 当成模块名，报「无法找到模块: after.eko」。
            // 而 import 后面没有 ';' 时，Compiler 的跳过分支会一路吃到 token 流末尾，
            // 实测 `import gc\nprint(42)` 变成 rc=0 且**没有任何输出**。
            //
            // 两条都是「用户写了一行声明、什么都没发生」，比报错坏得多。
            // 所以这里只接受唯一的合法形状：import "名字" ;
            if (j >= tokens.size() || tokens[j].kind != TokenKind::STRING) {
                const std::string got = (j < tokens.size())
                    ? ("'" + tokens[j].text + "'")
                    : std::string("文件结尾");
                last_result.success = false;
                last_result.error_line = line;
                last_result.error_column = column;
                last_result.error_message =
                    "import 后面必须是带引号的模块名，实际遇到 " + got +
                    "。写法：import \"" + std::string(GC_BUILTIN_MODULE) + "\";";
                return;
            }
            const std::string modName = tokens[j].text;
            ++j;
            if (j >= tokens.size() || tokens[j].kind != TokenKind::SEMICOLON) {
                last_result.success = false;
                last_result.error_line = line;
                last_result.error_column = column;
                last_result.error_message =
                    "import \"" + modName + "\" 后面缺少分号 ';'。"
                    "没有分号时编译器会把后面整段程序当成 import 的一部分跳过，"
                    "程序会静默不执行";
                return;
            }
            ++j;  // 吃掉 ';'

            if (isGcBuiltinModule(modName)) {
                sawGcImport = true;
                gcLine = line;
                gcColumn = column;
            } else {
                imports.push_back({modName, start, j - 1, line, column});
            }
            i = j - 1;   // 跳过已消费的部分
        }

        // B0.3：`import "gc"` —— 内置包，不是磁盘上的模块。
        //
        // 顺序很要紧：必须在 loadModule 之前处理。否则 `import "gc"` 会去
        // 找 gc.eko 并报「无法找到模块」（这是 B0.3 之前的实测行为）。
        if (sawGcImport) {
            // 保留名冲突：用户自建的 gc.eko 会被内置包遮蔽。直接报错，
            // 不做「优先用户模块」——那会让 import "gc" 的含义取决于磁盘状态。
            const std::string collide = resolveModulePath(GC_BUILTIN_MODULE);
            if (!collide.empty()) {
                last_result.success = false;
                last_result.error_line = gcLine;
                last_result.error_column = gcColumn;
                last_result.error_message =
                    std::string("\"") + GC_BUILTIN_MODULE +
                    "\" 是内置保留模块名，但磁盘上存在同名模块文件：" + collide +
                    "。请把它改名（如 gcutil.eko）——保留名不做静默遮蔽";
                return;
            }
            if (applyGcImportToOptions()) {
                gcImportChangedStrategy_ = true;
            }
        }

        if (imports.empty()) return;

        // 加载每个模块
        for (auto& imp : imports) {
            if (!loadModule(imp.moduleName)) {
                last_result.success = false;
                last_result.error_line = imp.line;
                last_result.error_column = imp.column;
                last_result.error_message = "无法加载模块 \"" + imp.moduleName +
                                            "\"（找的是 " + imp.moduleName +
                                            ".eko）。内置包只有 \"gc\" 一个，写法：import \"gc\";";
                return;
            }
        }

        // import 语句保留原样：编译器会消费它，语义分析器会将模块名注册为全局变量
    }

    // 8.2 将 VM 运行期错误（含受控 OOM）转入 last_result
    void captureVMError() {
        bool bad = false;
        if (auto* v = dynamic_cast<VM*>(vm)) {
            if (v->hasError()) {
                last_result.success = false;
                last_result.error_message = v->getErrorMessage();
                bad = true;
            }
        } else if (auto* vo = dynamic_cast<VMOptimized*>(vm)) {
            if (vo->hasError()) {
                last_result.success = false;
                last_result.error_message = vo->getErrorMessage();
                bad = true;
            }
        }
        if (bad) {
            if (const LineRun* r = vm->runForPc(vm->errorPc())) {
                last_result.error_line = static_cast<int>(r->line);
                last_result.error_column = static_cast<int>(r->column);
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

    // M1-E 步骤 2：按 gcOptions().strategy 造一个 GC，移交给 VM。
    //
    // **这个 switch 是全代码库唯一决定「跑哪个 GC」的地方。** 两个 VM 头文件
    // 都刻意不含任何选实现的分支（它们的构造函数只接 std::unique_ptr<IGC>），
    // 否则就又制造一次技术债 #2 那种「两个文件各写一遍、日后分叉」。
    //
    // 关于 --gc=bogus：main.cpp 里 parseGcStrategy() 已经拦下并报错退出，
    // **这里不做任何二次校验、也不加兜底默认值**。理由：如果这里再补一个
    // 「不认识就走 mark-sweep」的兜底，--gc=none 就退化成了静默回退 ——
    // 那正是上一条线明确拒绝的做法。这里保持穷尽 switch + 不可达分支抛错：
    // 万一将来 GcStrategy 加了第三个枚举值而忘了接，编译期就会在这里报
    // -Wswitch 警告（下面的 #else 不存在，所以新增枚举值会落到 else）。
    static std::unique_ptr<IGC> createGC() {
        const GcOptions& o = gcOptions();
        switch (o.strategy) {
            case GcStrategy::MarkSweep:
                return std::unique_ptr<IGC>(new HeapGC());
            case GcStrategy::None:
                return std::unique_ptr<IGC>(new NoneGC(o.arenaBlockSize));
        }
        // 走到这里说明 GcStrategy 被加过成员而本 switch 没跟上。
        throw std::runtime_error("initVM: 未处理的 GcStrategy（main.cpp 应当先拦住）");
    }

    void initVM() {
        // VM 被换掉 ⇒ 先把旧 VM 上的调度器停掉，否则它仍持有已 delete 的
        // VM 指针（enableScheduler 捕获了 `VMOptimized* self = this`）。
        // 顺序：先停调度器，再 delete。2026-10-03 随调度器修复一并补上。
        waitSchedulerAndStop();
        if (vm_owned && vm) {
            delete vm;
        }
        // GC 先造好再移交给 VM；VM 构造失败时这个 unique_ptr 局部量随栈帧
        // 析构，不会泄漏（见 doc/m1e-wire-vm-to-igc.md §步骤1 第 3 问）。
        std::unique_ptr<IGC> g = createGC();
        if (config.use_optimized_vm) {
            vm = new VMOptimized(std::move(g));
        } else {
            vm = new VM(std::move(g));
        }
        vm_owned = true;
        vm->setTrace(config.trace);

        // 8.5 透传内存上限
        // 两种实现都吃 setMaxHeap：HeapGC 限制自己，NoneGC 转发给 arena
        // （NoneGC.hpp:206）。所以 --gc=none --max-heap N 仍然有上限，
        // A4（gc_oom.eko 是否 OOM）就靠这条路径。
        if (config.max_heap > 0) {
            if (auto* v = dynamic_cast<VM*>(vm)) v->setMaxHeap(config.max_heap);
            else if (auto* vo = dynamic_cast<VMOptimized*>(vm)) vo->setMaxHeap(config.max_heap);
        }
        // 8.4 GC 阈值透传
        // NoneGC::setThreshold 是空实现（NoneGC.hpp:204）——不回收的 GC
        // 没有「什么时候该回收」这个问题，所以这里不必分策略。
        if (auto* v = dynamic_cast<VM*>(vm)) v->getGC().setThreshold(config.gc_threshold);
        else if (auto* vo = dynamic_cast<VMOptimized*>(vm)) vo->getGC().setThreshold(config.gc_threshold);
    }

    // 启停协程调度器，并把 waitAllDone 收在这里。
    //
    // ⚠ 这个函数是 2026-10-03 实测发现的一个**默认配置级**缺陷的修复
    //   （5 协程 + 拼接用例，`go worker(...)`，E3 格子N=3000 jobs=16）：
    //
    //     字节码缓存命中路径  2983/3000 = 99.433%  stdout 全空，rc 恒为 0
    //     字节码缓存未命中     17/3000 =  0.567%  输出正常
    //
    //   根因：走缓存时提前 return，**跳过了 enableScheduler()**，
    //   于是 op_go 往一个没启动的调度器投任务，协程体从未执行，
    //   而 rc 仍然是 0（不是「失败」，是「什么都没发生」）。
    //   门禁长期带 --no-cache（run_all_expected.py:98），所以这条路径
    //   在回归套件里从未被跑到 —— 实测 2026-10-03。
    //
    // 为什么收成函数而不是就地补三行：修法若只补那三行，下一个走 vm->run()
    // 的新路径还会再漏一次。两处共用一个函数，是让这个缺陷**无法复发**的
    // 唯一办法 —— 「同一个动作只写一遍」比「记得补上」可靠。
    void runWithScheduler() {
        ensureSchedulerStarted();
        vm->run();
        waitSchedulerAndStop();
    }

    void ensureSchedulerStarted() {
        if (scheduler_started_) return;
        if (auto* vo = dynamic_cast<VMOptimized*>(vm)) {
            vo->enableScheduler();
        }
        scheduler_started_ = true;
    }

    void waitSchedulerAndStop() {
        if (!scheduler_started_) return;
        if (auto* vo = dynamic_cast<VMOptimized*>(vm)) {
            if (vo->scheduler()) {
                // 主流程跑完后等待所有 go 出来的协程结束。
                // 旧的 detach 实现靠进程退出兜底，输出常常只出现一半。
                if (!vo->scheduler()->waitAllDone(5000)) {
                    std::cerr << "warning: 协程未在 5s 内全部结束，强制退出" << std::endl;
                }
            }
            vo->disableScheduler();
        }
        scheduler_started_ = false;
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

        // B0.3：`import "gc"` 可能在 preprocessImports 里把策略从 none 改回
        // mark-sweep，但**已经构造好的 VM 不会因此换掉它的 GC** —— VM 及其 GC
        // 在 Interpreter 构造函数里就定下了（本行之前）。
        //
        // 这里重建一次 VM。此时还没有编译任何字节码、常量池是空的，
        // 丢弃旧 VM 不丢任何状态（实测：加/删 import "gc" 一行，74 个用例输出逐字节相同）。
        if (gcImportChangedStrategy_) {
            gcImportChangedStrategy_ = false;
            initVM();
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
                vm->setLineRuns(cached.line_runs);
                vm->load(cached.bytecode);
                {
                    std::vector<VMBase::FunctionEntry> fns;
                    for (const auto& f : cached.functions) {
                        VMBase::FunctionEntry e;
                        e.entry = f.entry;
                        e.arity = f.arity;
                        e.nlocals = f.nlocals;
                        e.name = f.name;   // M1：缓存里本来就存了名字
                        fns.push_back(e);
                    }
                    vm->setFunctions(fns);
                    // 方法分派表：缓存里没单独存，从函数名反推（见
                    // BytecodeFile::deriveMethodTable 的理由）
                    vm->setMethodTable(BytecodeFile::deriveMethodTable(cached.functions));
                }
                runWithScheduler();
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
            last_result.error_line = tokens.back().line;
            last_result.error_column = tokens.back().column;

            // 分类逻辑在 Lexer::describeErrorToken（唯一实现，见那里的注释：
            // 「字符串未闭合」与「单个非法字符」的 ERROR token 文本完全不同，
            // 曾经在这里被当成同一个东西报成「非法字符 '<整个文件>'」，
            // 实测 print("abc) 会吐出 3 行源码）。
            last_result.error_message = Lexer::describeErrorToken(tokens.back());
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
            e.name = f.name;      // M1：名字只用于诊断打印（printValue）
            mergedFunctions.push_back(e);
        }
        // 方法分派表。主程序的下标和 mergedFunctions 同序，直接用编译器的表；
        // 模块的表在下面合并时要加偏移（模块函数是追加在主程序之后的）。
        std::unordered_map<std::string, uint16_t> mergedMethods =
            compiler.getMethodIndex();

        // 追加每个模块的常量和字节码，修正常量索引和函数偏移
        for (auto& [modName, pending] : pendingModules_) {
            size_t constOffset = mergedConstants.size();
            // 追加模块常量
            for (const auto& c : pending.moduleConstants) {
                mergedConstants.push_back(c);
            }
            // 追加模块字节码前，先修正其中的常量索引引用
            //
            // ⚠ 这个 walker 只认下面这十几条 opcode，其余一律 `default: i++` ——
            //   也就是说它会**逐字节**走过操作数，可能把某个操作数字节当成
            //   opcode。实测（2026-10-17，打印本循环命中的位置验证）：模块里
            //   真有一条 OP_CLOSURE（i=4505），但同时在 i=1831 命中了一个假阳性
            //   （读出的 uvCount=115 根本不是真实槽数）。这是既有限制，不是
            //   VERSION 7 引入的；下面的 OP_CLOSURE 分支同样会被假阳性命中。
            //
            //   为什么至今没炸：模块字节码是**追加**在主程序字节码之后的，而
            //   主程序跑到 OP_HALT 就停，永远走不到那段。所以这里的重写只影响
            //   一段永不执行的字节 —— 除非有人日后让模块字节码可执行，那时
            //   这个 walker 必须换成一张完整的操作数长度表（同 Compiler::
            //   disassemble 里那张 opsz）。
            size_t codeOffset = mergedBytecode.size();
            for (size_t i = 0; i < pending.moduleBytecode.size(); ) {
                uint8_t op = pending.moduleBytecode[i];
                switch (op) {
                    case OP_LOAD_CONST:   // op reg constIdx(2)
                    case OP_LOAD_GLOBAL:  // op reg nameIdx(2)
                    case OP_STORE_GLOBAL: // op reg nameIdx(2)
                        // nameIdx at i+2, i+3 (2 bytes little-endian)
                        if (i + 3 < pending.moduleBytecode.size()) {
                            uint16_t cidx = static_cast<uint16_t>(pending.moduleBytecode[i + 2]) |
                                            (static_cast<uint16_t>(pending.moduleBytecode[i + 3]) << 8);
                            cidx += static_cast<uint16_t>(constOffset);
                            pending.moduleBytecode[i + 2] = static_cast<uint8_t>(cidx & 0xFF);
                            pending.moduleBytecode[i + 3] = static_cast<uint8_t>((cidx >> 8) & 0xFF);
                        }
                        i += 4;
                        break;
                    case OP_GET_FIELD:    // op dst obj nameIdx(2)
                    case OP_STRUCT_GET:   // op dst obj nameIdx(2)
                        // nameIdx at i+3, i+4
                        if (i + 4 < pending.moduleBytecode.size()) {
                            uint16_t cidx = static_cast<uint16_t>(pending.moduleBytecode[i + 3]) |
                                            (static_cast<uint16_t>(pending.moduleBytecode[i + 4]) << 8);
                            cidx += static_cast<uint16_t>(constOffset);
                            pending.moduleBytecode[i + 3] = static_cast<uint8_t>(cidx & 0xFF);
                            pending.moduleBytecode[i + 4] = static_cast<uint8_t>((cidx >> 8) & 0xFF);
                        }
                        i += 5;
                        break;
                    case OP_SET_FIELD:    // op obj nameIdx(2) val
                    case OP_STRUCT_SET:   // op obj nameIdx(2) val
                        // nameIdx at i+2, i+3
                        if (i + 3 < pending.moduleBytecode.size()) {
                            uint16_t cidx = static_cast<uint16_t>(pending.moduleBytecode[i + 2]) |
                                            (static_cast<uint16_t>(pending.moduleBytecode[i + 3]) << 8);
                            cidx += static_cast<uint16_t>(constOffset);
                            pending.moduleBytecode[i + 2] = static_cast<uint8_t>(cidx & 0xFF);
                            pending.moduleBytecode[i + 3] = static_cast<uint8_t>((cidx >> 8) & 0xFF);
                        }
                        i += 5;
                        break;
                    case OP_MAKE_TYPE:    // op dst typeNameIdx(2)
                        // nameIdx at i+2, i+3
                        if (i + 3 < pending.moduleBytecode.size()) {
                            uint16_t cidx = static_cast<uint16_t>(pending.moduleBytecode[i + 2]) |
                                            (static_cast<uint16_t>(pending.moduleBytecode[i + 3]) << 8);
                            cidx += static_cast<uint16_t>(constOffset);
                            pending.moduleBytecode[i + 2] = static_cast<uint8_t>(cidx & 0xFF);
                            pending.moduleBytecode[i + 3] = static_cast<uint8_t>((cidx >> 8) & 0xFF);
                        }
                        i += 4;
                        break;
                    case OP_METHOD_CALL:  // op dst recvReg nameIdx(2) argc
                        // nameIdx at i+3, i+4
                        if (i + 4 < pending.moduleBytecode.size()) {
                            uint16_t cidx = static_cast<uint16_t>(pending.moduleBytecode[i + 3]) |
                                            (static_cast<uint16_t>(pending.moduleBytecode[i + 4]) << 8);
                            cidx += static_cast<uint16_t>(constOffset);
                            pending.moduleBytecode[i + 3] = static_cast<uint8_t>(cidx & 0xFF);
                            pending.moduleBytecode[i + 4] = static_cast<uint8_t>((cidx >> 8) & 0xFF);
                        }
                        i += 5;
                        break;
                    case OP_NATIVE1:      // op dst arg0 nameIdx(2)
                        // nameIdx at i+3, i+4
                        if (i + 4 < pending.moduleBytecode.size()) {
                            uint16_t cidx = static_cast<uint16_t>(pending.moduleBytecode[i + 3]) |
                                            (static_cast<uint16_t>(pending.moduleBytecode[i + 4]) << 8);
                            cidx += static_cast<uint16_t>(constOffset);
                            pending.moduleBytecode[i + 3] = static_cast<uint8_t>(cidx & 0xFF);
                            pending.moduleBytecode[i + 4] = static_cast<uint8_t>((cidx >> 8) & 0xFF);
                        }
                        i += 5;
                        break;
                    case OP_NATIVE2: {    // op dst arg0 arg1 nameIdx(2)
                        // nameIdx at i+4, i+5
                        if (i + 5 < pending.moduleBytecode.size()) {
                            uint16_t cidx = static_cast<uint16_t>(pending.moduleBytecode[i + 4]) |
                                            (static_cast<uint16_t>(pending.moduleBytecode[i + 5]) << 8);
                            cidx += static_cast<uint16_t>(constOffset);
                            pending.moduleBytecode[i + 4] = static_cast<uint8_t>(cidx & 0xFF);
                            pending.moduleBytecode[i + 5] = static_cast<uint8_t>((cidx >> 8) & 0xFF);
                        }
                        i += 6;
                        break;
                    }
                    case OP_NATIVE3: {    // op dst arg0 arg1 arg2 nameIdx(2)
                        // nameIdx at i+5, i+6（标准库内建：正则 / JSON）
                        // 漏掉这个 case 的话，模块里 regex_replace(...) 的
                        // nameIdx 不会被加上常量池基址 —— 运行期按裸下标
                        // 取到别的常量，名字对不上，静默落进「未知内建」。
                        if (i + 6 < pending.moduleBytecode.size()) {
                            uint16_t cidx = static_cast<uint16_t>(pending.moduleBytecode[i + 5]) |
                                            (static_cast<uint16_t>(pending.moduleBytecode[i + 6]) << 8);
                            cidx += static_cast<uint16_t>(constOffset);
                            pending.moduleBytecode[i + 5] = static_cast<uint8_t>(cidx & 0xFF);
                            pending.moduleBytecode[i + 6] = static_cast<uint8_t>((cidx >> 8) & 0xFF);
                        }
                        i += 7;
                        break;
                    }
                    case OP_NATIVE0: {   // op dst nameIdx(2)
                        // nameIdx at i+2, i+3（0 参标准库内建：now）。
                        // 漏掉的话模块里 now() 的 nameIdx 不会加上常量池
                        // 基址，运行期按裸下标取到别的常量 —— 症状与上面的
                        // OP_NATIVE3 段注释完全一致（静默落进「未知内建”）。
                        if (i + 3 < pending.moduleBytecode.size()) {
                            uint16_t cidx = static_cast<uint16_t>(pending.moduleBytecode[i + 2]) |
                                            (static_cast<uint16_t>(pending.moduleBytecode[i + 3]) << 8);
                            cidx += static_cast<uint16_t>(constOffset);
                            pending.moduleBytecode[i + 2] = static_cast<uint8_t>(cidx & 0xFF);
                            pending.moduleBytecode[i + 3] = static_cast<uint8_t>((cidx >> 8) & 0xFF);
                        }
                        i += 4;
                        break;
                    }
                    case OP_STRUCT_NEW: { // op dst fieldCount [nameIdx(2)*fieldCount]
                        if (i + 2 < pending.moduleBytecode.size()) {
                            uint8_t fieldCount = pending.moduleBytecode[i + 2];
                            for (uint8_t k = 0; k < fieldCount; ++k) {
                                size_t fi = i + 3 + 2 * k;
                                if (fi + 1 < pending.moduleBytecode.size()) {
                                    uint16_t cidx = static_cast<uint16_t>(pending.moduleBytecode[fi]) |
                                                    (static_cast<uint16_t>(pending.moduleBytecode[fi + 1]) << 8);
                                    cidx += static_cast<uint16_t>(constOffset);
                                    pending.moduleBytecode[fi] = static_cast<uint8_t>(cidx & 0xFF);
                                    pending.moduleBytecode[fi + 1] = static_cast<uint8_t>((cidx >> 8) & 0xFF);
                                }
                            }
                            i += 3 + 2 * fieldCount;
                        } else {
                            i++;
                        }
                        break;
                    }
                    case OP_CLOSURE: {    // op cloReg fnIdx(2) uvCount [uvRegs...]
                        // VERSION 7：函数下标是**双字节小端**（原来 1 字节，
                        // 在 i+2）。这里必须读两字节、加上函数表基址、再写回
                        // 两字节 —— 只改低字节的话，第 256 个之后的模块函数
                        // 会拿到一个「基址 mod 256」的下标，闭包跳进别的函数体。
                        // 连带：uvCount 从 i+3 挪到 i+4，uv 列表从 i+4 起。
                        //
                        // uvCount 的读也必须在**同一个守卫里**：守卫外的无条件
                        // 读会在指令被截断时越界（原来那个 i+3 < size 的守卫
                        // 与随后的读之间差一位，一直是越界；拓宽后差得更多）。
                        if (i + 4 >= pending.moduleBytecode.size()) {
                            i = pending.moduleBytecode.size();
                            break;
                        }
                        uint16_t fnIdx =
                            static_cast<uint16_t>(pending.moduleBytecode[i + 2]) |
                            (static_cast<uint16_t>(pending.moduleBytecode[i + 3]) << 8);
                        fnIdx = static_cast<uint16_t>(fnIdx +
                            static_cast<uint16_t>(mergedFunctions.size()));
                        pending.moduleBytecode[i + 2] = static_cast<uint8_t>(fnIdx & 0xFF);
                        pending.moduleBytecode[i + 3] = static_cast<uint8_t>((fnIdx >> 8) & 0xFF);
                        uint8_t uvCount = pending.moduleBytecode[i + 4];
                        i += 5 + uvCount;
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
            // moduleFnBase 是 uint16_t（VERSION 7）：它要同时喂给下面
            // mergedMethods 的重基和（同一轮里）OP_CLOSURE 的 fnIdx 重基，
            // 两者都必须与字节码里函数下标的宽度一致。原来这里是 uint8_t ——
            // 主程序 + 前面的模块超过 256 个函数后，基址本身就被截断了。
            uint16_t moduleFnBase = static_cast<uint16_t>(mergedFunctions.size());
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
                mergedMethods[mkey] = static_cast<uint16_t>(midx + moduleFnBase);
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
        {
            // 只记录主程序的行号；模块字节码是追加在后面的，补一条 0 作为
            // 边界，避免模块里的错误被算到主程序最后一行上。
            auto runs = compiler.getLineRuns();
            if (mergedBytecode.size() > compiler.getBytecode().size())
                runs.push_back({static_cast<uint32_t>(compiler.getBytecode().size()), 0});
            vm->setLineRuns(std::move(runs));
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

        // 启动协程调度器、跑、等所有协程收尾、停调度器。
        // 这四步收进 runWithScheduler()，因为**字节码缓存命中那条路径曾经漏掉它**
        // （详见该函数的注释）。两条路径共用一个函数，才可能不再漂移。
        runWithScheduler();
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
        vm->setLineRuns(bc.line_runs);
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
            std::cerr << "AST 导出失败：" << Lexer::describeErrorToken(tokens.back())
                      << "\n";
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
        // M1-E：这里以前只 dynamic_cast<VM*>，而默认跑的是 VMOptimized，
        // 所以 --gc-stats 一直打印「不可用（VM 未暴露 GC）」——**它其实
        // 一直暴露着**，只是这里没去问那个对象。改用 getGC()（两个 VM 都试），
        // 拿 IGC*，统计字段走 IGC::stats()（接口名，不是 getStats()）。
        IGC* g = getGC();
        if (!g) {
            std::cout << "=== GC Stats: 不可用（VM 未暴露 GC） ===" << std::endl;
            return;
        }
        const auto& s = g->stats();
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
        vm->setLineRuns(bc.line_runs);
        vm->load(bc.bytecode);
        std::vector<VMBase::FunctionEntry> fns;
        for (const auto& f : bc.functions) {
            VMBase::FunctionEntry e;
            e.entry = f.entry; e.arity = f.arity; e.nlocals = f.nlocals;
            e.name = f.name;   // M1：与上面两条路径一致
            fns.push_back(e);
        }
        vm->setFunctions(fns);
        vm->setMethodTable(BytecodeFile::deriveMethodTable(bc.functions));
        // 与上面两条路径走同一个入口：`--read-eko` 也能执行含 go 的字节码，
        // 同样需要调度器。第三条裸 vm->run() 曾留在 2026-10-03 的修复之外。
        runWithScheduler();
        captureVMError();
        return last_result;
    }

    // 返回 IGC*（M1-E 步骤 1：两个 VM 的 getGC() 都已收窄成 IGC&）。
    IGC* getGC() {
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
