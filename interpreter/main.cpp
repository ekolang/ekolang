#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <filesystem>
#include <cstdlib>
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
#include "core/GcOptions.hpp"
// 曾在这里权宜 #include "core/ObjectFactory.hpp"：那些 create(..., IGC*) 是 inline
// 定义，而当时整棵树里没有任何一个翻译单元 include 它 —— 于是所有调用点编译得过、
// 链接不过。21:56 对方把正确的 include 补进了 vm/GC.hpp（真正的使用方，见
// vm/GC.hpp 末尾的 #include "../core/ObjectFactory.hpp"），本行已删除。

// ── 共享前端（lexer -> parser）：vm 与原生后端共用的统一入口 ──
// 原生路线不再寄生在 Interpreter / VM 类上，而是由顶层 Driver 直接驱动，
// 与原生路线和 vm 路线并级（二者唯一共享的是同一套前端）。
namespace Driver {
    // 原生 AOT：将 eko 源码转译为等价 C++ 源码并写入 cppPath。
    // 返回 false 表示失败，errMsg 含原因。不触碰任何 VM 寄存器逻辑。
    // srcDir 是源文件所在目录，native 后端靠它解析 `import "m"`。
    bool emitNativeCpp(const std::string& source, const std::string& cppPath,
                       std::string& errMsg, const std::string& srcDir,
                       const std::string& srcFileName) {
        errMsg.clear();
        return backends::NativeBackend::generate(source, cppPath, errMsg, srcDir, srcFileName);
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

// ── 原生后端产物目录：按 pid 隔离到系统临时目录 ─────────────────────────
//
// 三个产物（.gen.cpp / .native.exe / .native.err.txt）原来全都落在源文件
// 旁边，也就是 test/ 里。err 文件后来加了 pid 后缀，但另外两个没有，于是
// **并发跑同一个用例仍然会撞**：
//   · 两个 native_diff 同时跑，都往 test/foo.gen.cpp 写 —— g++ 可能读到
//     写了一半的文件
//   · 两个都链 test/foo.native.exe —— ld: cannot open output file ...
//     Permission denied
// 这两种症状和真实编译错误一模一样，而 test/native_diff.py 为了收拾这个
// 局面，被迫写了 70 多行 taskkill + 指数退避重试的清理逻辑。
//
// 挪进 <temp>/eko-native-<pid>/ 之后：
//   · 路径唯一，并发互不干扰，也不再需要抢锁
//   · 源树保持干净，绝大部分 purge 逻辑可以直接删掉
//   · 万一删不掉也无害：残留在 temp 里，因为路径带 pid，永远不会让下一轮
//     失败，也不会污染仓库
//
// 建不出来（temp 不可写、磁盘满）时返回空串，调用方退回旧的「落在源树
// 旁边」行为 —— 不能把产物隔离变成一个新的失败点。
//
// 失败路径上这个目录**不删**：g++ 报错里的 .gen.cpp 行号是唯一的定位依据。
std::string nativeArtifactDir() {
    std::error_code ec;
    auto base = std::filesystem::temp_directory_path(ec);
    if (ec) return "";
    auto d = base / ("eko-native-" + std::to_string(eko_getpid()));
    std::filesystem::create_directories(d, ec);
    if (ec || !std::filesystem::is_directory(d, ec)) return "";
    return d.string();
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
    std::cout << "  --gc <策略>        内存回收策略: mark-sweep（默认）| none（arena，不回收）\n";
    std::cout << "  --gc-arena-size N  arena 初始块大小（字节，默认 16MB）。\n";
    std::cout << "                    仅对 --gc=none 生效；小于 64KB 会被拒绝\n";
    std::cout << "  --max-heap <N>     堆上限（字节）。回收后仍不够就受控报 OOM\n";
    std::cout << "  --optimized,-o     使用优化版虚拟机\n";
    std::cout << "  --skip-semantic,-s 跳过语义分析\n";
    std::cout << "  --no-cache,-nc     禁用字节码缓存，强制重新编译\n";
    std::cout << "  --debug,-d         调试模式（详细日志）\n";
    std::cout << "  --trace            输出每条虚拟机指令的轨迹（stderr）\n";
    std::cout << "  --repl             进入交互式 REPL\n";
    std::cout << "  --target <vm|native>  编译目标：vm(默认,字节码解释) 或 native(原生 AOT→C++)\n";
    std::cout << "  --emit-cpp         仅生成 C++ 源码（不编译/运行），与 --target=native 配合\n";
    std::cout << "  --keep-cpp         原生编译后保留中间 .gen.cpp 文件\n";
    std::cout << "  --artifacts <dir>  原生后端产物（.gen.cpp/.native.exe）输出目录。\n";
    std::cout << "                    默认 <系统临时目录>/eko-native-<pid>/，用完即弃；\n";
    std::cout << "                    指定则目录归你，ekoc 不删任何东西\n";
    std::cout << "  --read-eko <file>  从 .bc 字节码文件读取并执行\n";
    std::cout << "  --version          打印版本\n";
    std::cout << "  --help,-h          显示本帮助\n";
}

// 把 g++ 的报错翻译成 eko 层能看懂的提示。**只做展示层，不改任何语义。**
//
// 为什么需要：native 后端**不跑** SemanticAnalyzer —— 两个前端只共用 Lexer。
// 于是「变量未声明」这类错误在 native 上不会在 eko 层被拦下，而是让代码生成出
// 引用未声明变量的 C++，再由 g++ 报错。直接把 g++ 输出透给用户，等于让用户去读
// 代码生成的内部产物：
//
//     error: 'a' was not declared in this scope
//        90 |     eko_method_call(a, "append", std::vector<EkoValue>{...});
//
// eko_method_call / EkoValue::integer / std::vector<EkoValue> 全是 eko 内部实现的
// 名字，用户看到它们无从判断自己该改哪一行 eko 代码 —— 这与「不要在错误信息里
// 出现内部符号」是同一条要求，只是内部符号来自代码生成而不是虚拟机指令集。
//
// 三条约束（都是有意为之，不是省事）：
//   1. 只翻译能**无歧义**匹配的形态；匹配不上就一个字都不说。宁可少说，
//      也不能给出错误的诊断 —— 那比不给更糟。
//   2. 原始 g++ 输出**必须原样保留**在下方：那是开发者定位 .gen.cpp 的唯一依据。
//   3. 这替代不了「在 native 前端补语义检查」。那样才能带上 eko 的**行列号**；
//      这里的翻译拿不到 eko 位置（g++ 只知道 .gen.cpp 的行号，而 .gen.cpp 的行号
//      与 eko 源码没有可推导的映射），所以翻译出的提示不带行列 —— 这也是它只能
//      当过渡措施的原因。真正的修法见 doc/error-message-quality.md 的遗留项。
static void reportNativeGxxAsEkoErrors(const std::string& gxxOut) {
    std::vector<std::string> said;   // g++ 常对同一处报多次，去重后再输出
    auto once = [&](const std::string& m) {
        for (const auto& s : said)
            if (s == m) return;
        said.push_back(m);
        std::cerr << "  -> eko 层诊断: " << m << "\n";
    };

    std::istringstream in(gxxOut);
    std::string line;
    while (std::getline(in, line)) {
        // 形态 1: error: 'X' was not declared in this scope[; did you mean 'Y'?]
        // 实测这是 7 种 g++ 报错形态里最常见的 6 种（见 doc/error-message-quality.md）。
        const std::string key = " was not declared in this scope";
        size_t p = line.find(key);
        if (p != std::string::npos && p > 0) {
            size_t close = line.rfind('\'', p);
            size_t open = (close == std::string::npos) ? std::string::npos
                                                       : line.rfind('\'', close - 1);
            if (open != std::string::npos && close - open - 1 < 128) {
                std::string name = line.substr(open + 1, close - open - 1);
                std::string msg = "变量 '" + name + "' 未声明。";
                size_t d = line.find("did you mean '", p);
                if (d != std::string::npos) {
                    size_t d1 = d + 14;   // 跳过 "did you mean '"
                    size_t d2 = line.find('\'', d1);
                    if (d2 != std::string::npos)
                        msg += "是不是想写 '" + line.substr(d1, d2 - d1) + "'？";
                } else {
                    msg += "若它是函数，确认已用 func 声明；若本意是赋值，"
                           "少写了 := 或 =。";
                }
                once(msg);
                continue;
            }
        }
        // 形态 2: no match for call to '(EkoValue) (EkoValue)'
        if (line.find("no match for call to '(EkoValue)") != std::string::npos) {
            once("试图调用一个不可调用的值。eko 里函数只能以 `func 名(...)` 直接调用，"
                 "或以 `接收者.方法(...)` 调用；把变量当函数调用（f := 5; f(1)）不成立。");
            continue;
        }
        // 形态 3: cannot convert 'EkoValue' to 'int' in return
        if (line.find("cannot convert") != std::string::npos &&
            line.find("in return") != std::string::npos) {
            once("return 的值类型与函数声明的返回类型不符。确认每条分支都 return 了"
                 "同类型的值；另外顶层（不在任何 func 内）不应出现 return。");
            continue;
        }
    }
}

// 原生后端的 include 目录：优先按**可执行文件所在位置**解析。
//
// 以前这里写死 `-Iinterpreter/backends`（相对 cwd），于是只有从仓库根目录
// 运行 `ekoc` 时 native 才能编译；`cd examples && ekoc foo.eko --target=native`
// 会直接报 `#include "eko_runtime.h"` 找不到。用户装完不会永远待在仓库根目录，
// 所以必须按 exe 位置找 runtime，并保留 cwd 兜底。
static std::string nativeBackendIncludeDir(const char* argv0) {
    namespace fs = std::filesystem;
    fs::path exeDir;
#ifdef _WIN32
    if (_pgmptr && *_pgmptr) exeDir = fs::path(_pgmptr).parent_path();
#endif
    if (exeDir.empty() && argv0 && *argv0) {
        std::error_code ec;
        exeDir = fs::absolute(fs::path(argv0), ec).parent_path();
    }
    std::vector<fs::path> candidates;
    if (!exeDir.empty()) {
        candidates.push_back(exeDir / "backends");                    // <root>/interpreter/ekoc.exe
        candidates.push_back(exeDir / "interpreter" / "backends");    // <root>/ekoc.exe
        candidates.push_back(exeDir.parent_path() / "interpreter" / "backends");
        candidates.push_back(exeDir / "runtime");                     // 将来安装布局
    }
    std::error_code ec;
    candidates.push_back(fs::current_path(ec) / "interpreter" / "backends");
    for (const auto& c : candidates) {
        std::error_code e;
        if (fs::exists(c / "eko_runtime.h", e)) return c.string();
    }
    return "interpreter/backends";   // 兜底：保持旧的相对路径行为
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
    // 原生产物的输出目录。空 = 自动（<系统临时目录>/eko-native-<pid>/）。
    std::string artifactDir;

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
        if (arg.rfind("--artifacts=", 0) == 0) { artifactDir = arg.substr(12); continue; }
        if (arg == "--artifacts") {
            if (i + 1 < argc) artifactDir = argv[++i];
            else { std::cerr << "--artifacts 需要一个目录路径\n"; return 1; }
            continue;
        }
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
        // ── 内存策略（规格书 §6.2：内存策略变成运行期选项）────────────────
        //
        // 两种写法都收（`--gc=x` 与 `--gc x`），与既有的 --target / --artifacts
        // 保持一致 —— 这一段里凡是「等号可省」的选项都给了两种形式。
        //
        // 解析与校验**全部委托给 core/GcOptions.hpp**，不在这里手写。理由：
        // 那两个解析器同时被本文件、将来的 Interpreter 接线、以及 gc_selftest
        // 用到，三处各写一遍必然漂移，而漂移的方向通常是「命令行比测试宽松」，
        // 也就是只有人手敲才会踩到。
        if (arg.rfind("--gc=", 0) == 0) {
            std::string err;
            if (!parseGcStrategy(arg.substr(5), gcOptions().strategy, err)) {
                std::cerr << "错误: --gc=" << err << "\n";
                return 1;
            }
            continue;
        }
        if (arg == "--gc") {
            if (i + 1 >= argc) {
                std::cerr << "错误: --gc 需要一个策略名。可用值: "
                          << gcStrategyChoices() << "\n";
                return 1;
            }
            std::string err;
            if (!parseGcStrategy(argv[++i], gcOptions().strategy, err)) {
                std::cerr << "错误: --gc " << err << "\n";
                return 1;
            }
            continue;
        }
        if (arg.rfind("--gc-arena-size=", 0) == 0 || arg == "--gc-arena-size") {
            std::string raw;
            if (arg.rfind("--gc-arena-size=", 0) == 0) {
                raw = arg.substr(16);
            } else {
                if (i + 1 >= argc) {
                    std::cerr << "错误: --gc-arena-size 需要一个字节数，例如 "
                              << DEFAULT_ARENA_BLOCK_SIZE << "（16MB）\n";
                    return 1;
                }
                raw = argv[++i];
            }
            size_t v = 0;
            std::string err;
            if (!parseByteSize(raw, v, err)) {
                std::cerr << "错误: --gc-arena-size " << err << "\n";
                return 1;
            }
            // 下限在这里拦一次。理由和 --gc 的严格校验同源：值小到没有意义的
            // 时候越早拒绝越好 —— 给用户一句能照着改的话，而不是一个被静默
            // 抬高的数字（ArenaAllocator 内部也夹一次，MIN_BLOCK_SIZE 同源）。
            if (v < MIN_ARENA_BLOCK_SIZE) {
                std::cerr << "错误: --gc-arena-size " << v << " 太小。arena 的「一块」"
                          << "至少要有 " << MIN_ARENA_BLOCK_SIZE
                          << " 字节（64KB），否则几乎每个对象都要单独占一块，"
                             "退化成逐对象 malloc\n";
                return 1;
            }
            gcOptions().arenaBlockSize = v;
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

    // ── 策略可执行性检查：明确拒绝，绝不静默回退 ─────────────────────────
    //
    // 放在 --version / --help 之后：这两个是无副作用的查询，即便带着一个
    // 策略也应该照常工作（`ekoc --gc=none --help` 要能打出帮助）。
    //
    // ── M1-E：这里原来有一段「--gc=none 拒绝执行」的护栏，本轮删除 ──
    //
    // 护栏本身没有错，它拒绝的**理由**在当时完全成立：两个 VM 头文件里的 GC
    // 是「按值的具体类型成员」，getGC() 返回的也是具体类型引用，所以换策略
    // 必须先改 VM —— 那是 M1-E 步骤 1 的活。那条护栏当时正确地拒绝了
    // 静默回退（用户开 arena 却跑着 mark-sweep，然后据此得出错误结论），
    // 这一点值得保留为经验。
    //
    // 现在步骤 1、2 都做完了，两个 VM 的 GC 成员是 `std::unique_ptr<IGC>`、
    // getGC() 返回 IGC&，策略由 Interpreter::initVM 按 gcOptions() 选，
    // 所以护栏的前提已不成立，继续拦着就变成了「功能做完了却不给用」。
    //
    // **删掉护栏 ≠ 改成静默回退。** 两者的区别是可验证的：
    //   · 静默回退：--gc=none 照跑，跑的是 mark-sweep（策略没生效）；
    //   · 现在：--gc=none 照跑，跑的**就是** NoneGC —— 判据是 --gc=none 下
    //     --gc-stats 报出来的 objects_alive 与 mark-sweep 下不同（NoneGC
    //     从不 sweep，统计口径本来就不同），以及 --gc=none --max-heap 1M
    //     跑 gc_oom.eko 会真的 OOM 而 mark-sweep 下同样参数不一定同样结果。
    //   两者都实测过，见 doc/m1e-wire-vm-to-igc.md §判据。
    //
    // 策略名的合法性仍然由本文件上游的 parseGcStrategy() 负责，**没有放松**：
    // --gc=bogus 仍在那里报错退出（判据第 6 条实测）。
    // 刻意不在这里加第二道 strategy 检查 —— 那样两处校验容易漂移，
    // 而且会让「合法但未接线」和「非法」两种错误长得一样。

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
        // import "m" 的相对路径基准 = 源文件所在目录（无目录分隔符时用 "."）
        // 注意这个基准取自**源文件**，与产物落在哪儿无关 —— 产物搬到 temp
        // 之后 import 解析依然正确，靠的就是这里没有跟着改。
        std::string srcDir = ".";
        {
            auto sep = sourceFile.find_last_of("/\\");
            if (sep != std::string::npos) srcDir = sourceFile.substr(0, sep);
        }
        // 产物目录，三级优先：
        //   1. --artifacts <dir> —— 调用方明确指定，目录归它所有，用完**不删**
        //   2. <系统临时目录>/eko-native-<pid>/ —— 默认，自动挑、用完即弃
        //   3. 源文件旁边 —— 前两者都拿不到时的兜底（隔离不该变成新的失败点）
        std::string adir = artifactDir;
        bool autoDir = false;                  // 目录是不是「自动挑的、用完即弃」
        if (!adir.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(adir, ec);
            if (ec || !std::filesystem::is_directory(adir, ec)) {
                std::cerr << "警告: 产物目录不可用 (" << adir << ")，退回源文件旁边\n";
                adir.clear();
            }
        } else {
            adir = nativeArtifactDir();
            autoDir = !adir.empty();
        }
        const bool inTemp = !adir.empty();
        std::string stem = base;              // 只取文件名部分，用作产物名
        {
            auto sep = stem.find_last_of("/\\");
            if (sep != std::string::npos) stem = stem.substr(sep + 1);
        }
        std::string cppPath, exePath, errFile;
        if (inTemp) {
            auto dir = std::filesystem::path(adir);
            cppPath = (dir / (stem + ".gen.cpp")).string();
            exePath = (dir / (stem + ".native.exe")).string();
            // 自动目录的名字已经带了 pid，文件名不必再带；显式 --artifacts
            // 的目录由调用方自己保证唯一性，也不需要 pid。
            errFile = (dir / (stem + ".native.err.txt")).string();
        } else {
            cppPath = base + ".gen.cpp";
            exePath = base + ".native.exe";
            // 退回源树时必须保留 pid 后缀：那正是为了避免重定向目标撞锁
            // 才加的（见下方注释），少了它并发运行会重新退化。
            errFile = base + ".native.err." + std::to_string(eko_getpid()) + ".txt";
        }
        std::string errMsg;
        if (!Driver::emitNativeCpp(source, cppPath, errMsg, srcDir, sourceFile)) {
            std::cerr << "原生编译错误: " << errMsg << "\n";
            return 1;
        }
        if (emit_cpp) {
            std::cout << "已生成 C++ 源码: " << cppPath << "\n";
            if (autoDir)
                std::cout << "  （在系统临时目录下，用完请自行删除；"
                             "此目录不会自动清理）\n";
            return 0;
        }
        // 调用 g++ 编译为原生可执行文件（复用机器上的 mingw 工具链）。
        // 将 g++ 的 stdout+stderr 重定向到临时文件，编译失败时透传真实报错（含 .gen.cpp 行号），
        // 并保留 .gen.cpp 供用户定位（不删除中间文件）。
        //
        // 重定向目标的名字必须唯一。历史原因：原来固定叫
        // `<base>.native.err.txt`，于是只要上一次运行**没走到**下面的
        // std::remove（进程被超时杀掉、Ctrl-C、机器断电），这个文件就会留在
        // 盘上；而只要还有进程持有它（上一轮残留的 cmd.exe / g++ 都可能），
        // 下一次 cmd 就打不开这个重定向目标，**g++ 根本没被启动**，ekoc 却
        // 因为 `rc != 0` 报「C++ 编译失败 (rc=1)」并透传一个空错误 ——
        // 症状与真实的编译错误一模一样。这在差分回归里是致命的：native_diff
        // 要为每个用例调一次 g++，撞上一次就测出 `rc=1`，而单独跑完全正常。
        // 实测一次全量跑 37/84 全红，逐个单跑全部通过 —— 全部是假失败。
        //
        // 上面加 pid 后缀是当时的补丁，现在产物目录本身已经带 pid（eko-native-<pid>/），
        // 重定向目标自然唯一；只有退回源树时那条老路径才还需要文件名带 pid。
        //
        // -lws2_32：生成的程序可能用到 socket（eko_runtime.h 里的 listen /
        // dial / accept / recv / send / close）。eko_runtime.h 里的
        // `#pragma comment(lib, "ws2_32.lib")` 只对 MSVC 有效，MinGW 直接
        // 忽略，于是链接期报 undefined reference to `__imp_socket'。
        // 代价是无条件多链一个库（不改输出，不影响不含 socket 的程序），
        // 比在 C++ 里做条件链接判断简单可靠。
        // 纯 native 路线的前置：编译后端参数做成「高性能默认 + 可覆盖」。
        // 默认 -O3 -march=native（性能优先；产物绑定本机 CPU —— native 路线
        // 通常就是本机编译后立刻运行，所以这是合理默认）。
        // 需要可移植产物 / 复现构建时，设 EKO_NATIVE_CXXFLAGS 覆盖，例如：
        //     EKO_NATIVE_CXXFLAGS="-O2"              （可移植）
        //     EKO_NATIVE_CXXFLAGS="-O3 -flto"        （自定义）
        const char* envFlags = std::getenv("EKO_NATIVE_CXXFLAGS");
        std::string cxxflags = envFlags ? std::string(envFlags)
                                        : std::string("-O3 -march=native");
        std::string cmd = "g++ -std=c++17 " + cxxflags
                        + " -DNDEBUG -I\"" + nativeBackendIncludeDir(
                              argc > 0 ? argv[0] : nullptr) + "\" -o \""
                        + exePath + "\" \"" + cppPath
                        + "\" -lws2_32 > \"" + errFile + "\" 2>&1";
        int rc = std::system(cmd.c_str());
        if (rc != 0) {
            std::string errOut = readFile(errFile);
            std::cerr << "C++ 编译失败 (rc=" << rc << ")，中间文件已保留: " << cppPath << "\n";
            if (autoDir)
                std::cerr << "  （在系统临时目录下，进程退出后不会自动清理，"
                             "定位完请自行删除整个 eko-native-* 目录）\n";
            reportNativeGxxAsEkoErrors(errOut);
            if (!errOut.empty()) {
                std::cerr << "---- 以下是 g++ 的原始输出，供开发者定位 "
                             << cppPath << " 里的问题；上面的 eko 层提示才是给你看的 ----\n"
                          << errOut << "--------------------------\n";
            }
            std::remove(errFile.c_str());
            // 刻意**不删** cppPath / adir：报错里的 .gen.cpp 行号是唯一的
            // 定位依据，删掉就等于没法看了。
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

        // 三种归属，三种清理语义。混在一起写就会出现「帮助文本说目录归调用方、
        // 代码却顺手删掉了 .gen.cpp」这种自相矛盾（第一版就犯了这个）。
        if (autoDir) {
            // ① 自动挑的临时目录：归 ekoc 管，用完即弃。
            //    exe 有时删不掉 —— 部分被测程序会留下没退干净的子进程占着它，
            //    Windows 不让删。这**无害**：残留在 temp 里，路径带 pid，不会
            //    让下一轮失败。所以只尝试、不报错。
            if (keep_cpp) {
                // keep_cpp 时不能删目录，否则 .gen.cpp 一起没了
                std::cerr << "已保留 C++ 源码: " << cppPath
                          << "\n  （在系统临时目录下，不会自动清理）\n";
            } else {
                std::remove(cppPath.c_str());
                std::remove(exePath.c_str());
                std::error_code ec;
                std::filesystem::remove(adir, ec);
            }
        } else if (inTemp) {
            // ② 显式 --artifacts：目录归调用方，**一个字都不删**。
            //    「产物放这儿」是位置约定，「要不要留」是另一回事 —— 后者由
            //    --keep-cpp 决定，但删的动作一律不代劳，否则调用方（bench.ps1
            //    靠「exe 已存在就跳过编译」做缓存）会被打乱。
            std::cerr << "产物目录: " << adir << "\n";
            if (keep_cpp) std::cerr << "已保留 C++ 源码: " << cppPath << "\n";
        } else {
            // ③ 兜底：产物落在源文件旁边。既然没隔离，就尽量自己收干净。
            if (!keep_cpp) {
                std::remove(cppPath.c_str());
                std::remove(exePath.c_str());
            } else {
                std::cerr << "已保留 C++ 源码: " << cppPath << "\n";
            }
        }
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
