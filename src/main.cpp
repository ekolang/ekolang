#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include "Interpreter.hpp"
#include "compiler/Lexer.hpp"
#include "parser/parser.hpp"

std::string readFile(const std::string& filename) {
    std::ifstream file(filename, std::ios::binary);
    if (!file) return "";
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cout << "用法: " << argv[0] << " <源文件> [选项]" << std::endl;
        std::cout << "选项:" << std::endl;
        std::cout << "  -d             调试模式" << std::endl;
        std::cout << "  -s             跳过语义分析" << std::endl;
        std::cout << "  -o             使用优化虚拟机" << std::endl;
        std::cout << "  -x             反汇编（输出字节码，不执行）" << std::endl;
        std::cout << "  --dump-ast     仅解析并打印 AST（JSON），不执行" << std::endl;
        std::cout << "  --gc-stats     程序结束后打印 GC 统计" << std::endl;
        std::cout << "  --max-heap <N> 设置堆上限（字节），超限触发受控 OOM" << std::endl;
        return 1;
    }

    std::string source = readFile(argv[1]);
    if (source.empty()) {
        std::cerr << "无法打开文件: " << argv[1] << std::endl;
        return 1;
    }

    bool dumpAst = false;
    bool disassemble = false;
    Interpreter::Config config;
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-d") config.debug_mode = true;
        else if (arg == "-s") config.enable_semantic_analysis = false;
        else if (arg == "-o") config.use_optimized_vm = true;
        else if (arg == "-x" || arg == "--disassemble") disassemble = true;
        else if (arg == "--dump-ast") dumpAst = true;
        else if (arg == "--gc-stats") config.print_gc_stats = true;
        else if (arg == "--max-heap") {
            if (i + 1 < argc) {
                try { config.max_heap = std::stoull(argv[++i]); }
                catch (...) { std::cerr << "--max-heap 需要非负整数（字节）\n"; return 1; }
            } else { std::cerr << "--max-heap 需要一个字节数参数\n"; return 1; }
        }
        else if (arg.rfind("--", 0) == 0) {
            std::cerr << "未知选项: " << arg << std::endl;
            return 1;
        }
    }

    // 2.5 AST 序列化：仅解析并输出 AST
    if (dumpAst) {
        Lexer lexer;
        std::vector<Token> tokens = lexer.tokenize(source);
        if (!tokens.empty() && tokens.back().kind == TokenKind::ERROR) {
            std::cerr << "[" << tokens.back().line << ":" << tokens.back().column
                      << "] 词法错误: 非法字符 '" << tokens.back().text << "'\n";
            return 1;
        }
        bool hadError = false;
        auto program = parser::Parser::parse(tokens, hadError);
        std::cout << "=== AST (JSON) ===" << std::endl;
        program->toJson(std::cout, 0);
        std::cout << std::endl;
        return hadError ? 1 : 0;
    }

    Interpreter interp(config);

    // 6.5 字节码反汇编：编译后输出助记符，不执行
    if (disassemble) {
        interp.disassemble(source);
        return 0;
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
