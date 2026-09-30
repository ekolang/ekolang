#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#ifdef _WIN32
#  include <process.h>
#  define eko_getpid _getpid
#else
#  include <unistd.h>
#  define eko_getpid getpid
#endif
#include "Interpreter.hpp"
#include "compiler/Lexer.hpp"
#include "parser/parser.hpp"
#include "backends/NativeBackend.hpp"
#include "core/Prelude.hpp"

// ── 共享前端（lexer -> parser）：vm 与原生后端共用的统一入口 ──
// 原生路线不再寄生在 Interpreter / VM 类上，而是由顶层 Driver 直接驱动，
// 与原生路线和 vm 路线并级（二者唯一共享的是同一套前端）。
namespace Driver {
    // 原生 AOT：将 eko 源码转译为等价 C++ 源码并写入 cppPath。
    // 返回 false 表示失败，errMsg 含原因。不触碰任何 VM 寄存器逻辑。
    // srcDir 是源文件所在目录，native 后端靠它解析 `import "m"`。
    bool emitNativeCpp(const std::string& source, const std::string& cppPath,
                       std::string& errMsg, const std::string& srcDir) {
        errMsg.clear();
        return backends::NativeBackend::generate(source, cppPath, errMsg, srcDir);
    }
}

std::string readFile(const std::string& filename) {
    std::ifstream file(filename, std::ios::binary);
    if (!file) return "";
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

bool writeFile(const std::string& filename, const std::string& content) {
    std::ofstream file(filename, std::ios::binary);
    if (!file) return false;
    file << content;
    return true;
}

void printHelp(const char* prog) {
    std::cout << "ekoc - Eko 语言编译器/解释器\n";
    std::cout << "用法: " << prog << " <源文件> [选项]\n";
    std::cout << "选项:\n";
    std::cout << "  --dump-ast         编译后输出 AST 结构（不执行）\n";
    std::cout << "  --dump-ir          输出 AST → IR 中间表示（不执行）\n";
    std::cout << "  --verify-ir        dump-ir 时附加 IR 校验 pass\n";
    std::cout << "  --disassemble,-x   反汇编：输出字节码，不执行\n";
    std::cout << "  --gc-stats         程序结束后打印 GC 统计\n";
    std::cout << "  --optimized,-o     使用优化版虚拟机\n";
    std::cout << "  --skip-semantic,-s 跳过语义分析\n";
    std::cout << "  --no-cache,-nc     禁用字节码缓存，强制重新编译\n";
    std::cout << "  --debug,-d         调试模式（详细日志）\n";
    std::cout << "  --trace            输出每条虚拟机指令的轨迹（stderr）\n";
    std::cout << "  --repl             进入交互式 REPL\n";
    std::cout << "  --target <vm|native>  编译目标：vm(默认,字节码解释) 或 native(原生 AOT→C++)\n";
    std::cout << "  --emit-cpp         仅生成 C++ 源码（不编译/运行），与 --target=native 配合\n";
    std::cout << "  --keep-cpp         原生编译后保留中间 .gen.cpp 文件\n";
    std::cout << "  --read-eko <file>  从 .bc 字节码文件读取并执行\n";
    std::cout << "  --version          打印版本\n";
    std::cout << "  --help,-h          显示本帮助\n";
}

int main(int argc, char* argv[]) {
    Interpreter::Config config;

    std::string sourceFile;
    std::string readEko;
    // 默认目标：环境变量 EKO_DEFAULT_TARGET 可覆盖为 vm/native；命令行 --target 优先级更高。
    std::string target = "vm";
    if (const char* defTarget = std::getenv("EKO_DEFAULT_TARGET")) {
        std::string t = defTarget;
        if (t == "vm" || t == "native") target = t;
    }
    bool emit_cpp = false;
    bool keep_cpp = false;
    bool doRepl = false;
    bool showHelp = false;
    bool showVersion = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") { showHelp = true; continue; }
        if (arg == "--version") { showVersion = true; continue; }
        if (arg == "--dump-ast") { config.dump_ast = true; continue; }
        if (arg == "--dump-ir") { config.dump_ir = true; continue; }
        if (arg == "--verify-ir") { config.dump_ir = true; config.verify_ir = true; continue; }
        if (arg == "--disassemble" || arg == "-x") { config.disassemble = true; continue; }
        if (arg == "--gc-stats") { config.print_gc_stats = true; continue; }
        if (arg == "--optimized" || arg == "-o") { config.use_optimized_vm = true; continue; }
        if (arg == "--skip-semantic" || arg == "-s") { config.enable_semantic_analysis = false; continue; }
        if (arg == "--debug" || arg == "-d") { config.debug_mode = true; config.trace = true; continue; }
        if (arg == "--trace") { config.trace = true; continue; }
        if (arg == "--repl") { doRepl = true; continue; }
        if (arg.rfind("--target=", 0) == 0) { target = arg.substr(9); continue; }
        if (arg == "--target") {
            if (i + 1 < argc) target = argv[++i];
            else { std::cerr << "--target 需要一个值 (vm|native)\n"; return 1; }
            continue;
        }
        if (arg == "--emit-cpp") { emit_cpp = true; continue; }
        if (arg == "--keep-cpp") { keep_cpp = true; continue; }
        if (arg == "--no-cache" || arg == "-nc") { config.enable_bytecode_cache = false; continue; }
        if (arg == "--max-heap") {
            if (i + 1 < argc) {
                try { config.max_heap = std::stoull(argv[++i]); }
                catch (...) { std::cerr << "--max-heap 需要非负整数（字节）\n"; return 1; }
            } else { std::cerr << "--max-heap 需要一个字节数参数\n"; return 1; }
            continue;
        }
        if (arg == "--read-eko") {
            if (i + 1 < argc) readEko = argv[++i];
            else { std::cerr << "--read-eko 需要一个文件名参数\n"; return 1; }
            continue;
        }
        if (arg.rfind("--", 0) == 0) {
            std::cerr << "未知选项: " << arg << "\n";
            return 1;
        }
        if (sourceFile.empty()) sourceFile = arg;
        else std::cerr << "忽略多余参数: " << arg << "\n";
    }

    if (showVersion) {
        std::cout << "ekoc " << EKO_VERSION_MAJOR << "." << EKO_VERSION_MINOR << "." << EKO_VERSION_PATCH << "\n";
        return 0;
    }
    if (showHelp || (!doRepl && sourceFile.empty() && readEko.empty())) {
        printHelp(argv[0]);
        return showHelp ? 0 : 1;
    }

    if (doRepl) {
        Interpreter interp(config);
        interp.repl();
        return 0;
    }

    if (!readEko.empty()) {
        std::string bc = readFile(readEko);
        if (bc.empty()) { std::cerr << "无法打开字节码文件: " << readEko << "\n"; return 1; }
        Interpreter interp(config);
        Interpreter::Result result = interp.runBytecode(bc);
        if (!result.success) {
            std::cerr << "执行错误: " << result.error_message << "\n";
            return 1;
        }
        if (config.print_gc_stats) interp.printGCStats();
        return 0;
    }

    std::string source = readFile(sourceFile);
    if (source.empty()) {
        std::cerr << "无法打开文件: " << sourceFile << std::endl;
        return 1;
    }

    // 内置数学库（abs/min/max/clamp/sign/floor/ceil/round/trunc）以源码形式
    // 前置。放在这里而不是各后端内部，是为了保证 VM 与 native 两条路径拿到
    // **完全相同**的源文本 —— 内建清单一旦有两份实现就会漂移
    // （Builtins.hpp 的文件头记录了同样的教训）。
    //
    // 同时它对字节码缓存是自愈的：缓存文件名与校验都是 hashSource(source)，
    // 注入后源码变了 → 哈希变了 → 旧缓存永不命中、新缓存包含内建函数。字节码
    // 格式本身没动（没有新操作码、没有新字段），所以不需要 bump VERSION。
    source = eko_prelude::inject(source);

    Interpreter interp(config);

    // 设置当前文件目录（用于 import 路径解析）
    if (!sourceFile.empty()) {
        auto lastSep = sourceFile.find_last_of("/\\");
        std::string dir = (lastSep != std::string::npos) ? sourceFile.substr(0, lastSep) : ".";
        interp.setCurrentFileDir(dir);
    }

    if (config.dump_ast) {
        interp.dumpAST(source);
        return 0;
    }
    if (config.dump_ir) {
        interp.dumpIR(source);
        return 0;
    }
    if (config.disassemble) {
        interp.disassemble(source);
        return 0;
    }

    // ── 路线 A：原生后端（AOT → C++）──
    if (target == "native") {
        // 派生输出路径：去掉源文件扩展名
        std::string base = sourceFile;
        auto dot = base.find_last_of('.');
        if (dot != std::string::npos &&
            (base.substr(dot) == ".eko" || base.substr(dot) == ".lgg"))
            base = base.substr(0, dot);
        std::string cppPath = base + ".gen.cpp";
        std::string exePath = base + ".native.exe";
        // import "m" 的相对路径基准 = 源文件所在目录（无目录分隔符时用 "."）
        std::string srcDir = ".";
        {
            auto sep = sourceFile.find_last_of("/\\");
            if (sep != std::string::npos) srcDir = sourceFile.substr(0, sep);
        }
        std::string errMsg;
        if (!Driver::emitNativeCpp(source, cppPath, errMsg, srcDir)) {
            std::cerr << "原生编译错误: " << errMsg << "\n";
            return 1;
        }
        if (emit_cpp) {
            std::cout << "已生成 C++ 源码: " << cppPath << "\n";
            return 0;
        }
        // 调用 g++ 编译为原生可执行文件（复用机器上的 mingw 工具链）。
        // 将 g++ 的 stdout+stderr 重定向到临时文件，编译失败时透传真实报错（含 .gen.cpp 行号），
        // 并保留 .gen.cpp 供用户定位（不删除中间文件）。
        // 重定向目标的名字必须带 pid。
        //
        // 原来固定叫 `<base>.native.err.txt`，于是只要上一次运行**没走到
        // 下面的 std::remove**（进程被超时杀掉、Ctrl-C、机器断电），这个
        // 文件就会留在盘上；而只要还有进程持有它（上一轮残留的 cmd.exe /
        // g++ 都可能），下一次 cmd 就打不开这个重定向目标，**g++ 根本没被
        // 启动**，ekoc 却因为 `rc != 0` 报「C++ 编译失败 (rc=1)」并透传
        // 一个空错误 —— 症状与真实的编译错误一模一样。
        //
        // 这在差分回归里是致命的：test/native_diff.py 要为每个用例调一次
        // g++，一旦撞上一次就测出 `rc=1`，而单独跑同一个用例完全正常。
        // 实测一次全量跑 37/84 全红，逐个单跑全部通过 —— 全部是假失败。
        //
        // 带 pid 之后，新进程永远不会指向别人持有的文件。
        std::string errFile = base + ".native.err." + std::to_string(eko_getpid()) + ".txt";
        // -lws2_32：生成的程序可能用到 socket（eko_runtime.h 里的 listen /
        // dial / accept / recv / send / close）。eko_runtime.h 里的
        // `#pragma comment(lib, "ws2_32.lib")` 只对 MSVC 有效，MinGW 直接
        // 忽略，于是链接期报 undefined reference to `__imp_socket'。
        // 代价是无条件多链一个库（不改输出，不影响不含 socket 的程序），
        // 比在 C++ 里做条件链接判断简单可靠。
        std::string cmd = "g++ -std=c++17 -O2 -Iinterpreter/backends -o \""
                        + exePath + "\" \"" + cppPath
                        + "\" -lws2_32 > \"" + errFile + "\" 2>&1";
        int rc = std::system(cmd.c_str());
        if (rc != 0) {
            std::string errOut = readFile(errFile);
            std::cerr << "C++ 编译失败 (rc=" << rc << ")，中间文件已保留: " << cppPath << "\n";
            if (!errOut.empty()) {
                std::cerr << "---- g++ 输出 (" << cppPath << ") ----\n"
                          << errOut << "--------------------------\n";
            }
            std::remove(errFile.c_str());
            return 1;
        }
        std::remove(errFile.c_str());
        // 运行产物（build-native / -Run 默认即运行；--emit-cpp 已在上方提前返回）
        // 注意：Windows 下 std::system 经 cmd.exe 解析路径，正斜杠会导致 "xxx 不是内部或外部命令"，
        // 因此运行路径需统一为正则反斜杠（仅影响运行步骤，编译步骤的 -o 仍可接受正斜杠）。
        std::string runPath = exePath;
#ifdef _WIN32
        for (char& ch : runPath) if (ch == '/') ch = '\\';
#endif
        int r2 = std::system(("\"" + runPath + "\"").c_str());
        if (!keep_cpp) std::remove(cppPath.c_str());
        return r2;
    }

    Interpreter::Result result = interp.run(source);
    if (!result.success) {
        std::cerr << "错误 [" << result.error_line << ":" << result.error_column << "]: "
                  << result.error_message << std::endl;
        return 1;
    }

    if (config.print_gc_stats) interp.printGCStats();
    return 0;
}
