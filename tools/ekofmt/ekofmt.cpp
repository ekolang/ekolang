// tools/ekofmt/ekofmt.cpp
// ekofmt —— Eko 源码格式化器（10.5 骨架实现）
//
// 目标：读取 .eko 源码，按统一风格重新输出：
//   - 基于 { } 的缩进（每级 4 空格）
//   - 语句结束的 ; 独占一行（或保持行结构）
//   - 二元/赋值运算符两侧空格
//   - 关键字、标识符、字面量之间合理空格
//
// 当前为可用骨架：复用 Lexer 做词法切分，再做轻量排版。
// 不保证 100% 语义保持，但 token 序列与原始一致（仅空白调整）。
//
// 用法：
//   ekofmt input.eko            # 输出到 stdout
//   ekofmt input.eko -i        # 原地重写 input.eko
//   ekofmt input.eko -o out.eko # 输出到指定文件
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include "compiler/Lexer.hpp"

static std::string readAll(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::cerr << "ekofmt: 无法打开文件: " << path << "\n"; return {}; }
    std::ostringstream ss; ss << f.rdbuf(); return ss.str();
}

static bool writeAll(const std::string& path, const std::string& content) {
    std::ofstream f(path, std::ios::binary);
    if (!f) { std::cerr << "ekofmt: 无法写入文件: " << path << "\n"; return false; }
    f << content; return true;
}

// 该 token 是否需要前导空格
static bool needsLeadingSpace(TokenKind k) {
    switch (k) {
        case TokenKind::IDENTIFIER:
        case TokenKind::INT:
        case TokenKind::FLOAT:
        case TokenKind::STRING:
        case TokenKind::IF:
        case TokenKind::ELSE:
        case TokenKind::WHILE:
        case TokenKind::FOR:
        case TokenKind::FUNC:
        case TokenKind::RETURN:
        case TokenKind::VAR:
        case TokenKind::CONST:
        case TokenKind::TRUE:
        case TokenKind::FALSE:
        case TokenKind::NIL:
        case TokenKind::CLASS:
            return true;
        default:
            return false;
    }
}

int main(int argc, char** argv) {
    std::string inPath, outPath;
    bool inPlace = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-i") inPlace = true;
        else if (a == "-o" && i + 1 < argc) outPath = argv[++i];
        else if (a.rfind("-", 0) == 0) { /* 忽略其它未知选项 */ }
        else inPath = a;
    }
    if (inPath.empty()) {
        std::cerr << "用法: ekofmt <input.eko> [-i | -o <out.eko>]\n";
        return 1;
    }

    std::string src = readAll(inPath);
    if (src.empty()) return 1;

    Lexer lexer;
    std::vector<Token> tokens = lexer.tokenize(src);

    std::ostringstream out;
    int indent = 0;
    const int IND = 4;
    bool atLineStart = true;
    bool pendingSpace = false;

    auto emitIndent = [&]() {
        for (int i = 0; i < indent * IND; ++i) out << ' ';
    };

    for (size_t i = 0; i < tokens.size(); ++i) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::ERROR) {
            std::cerr << "ekofmt: 词法错误（'" << t.text << "'）于 " << t.line << ":" << t.column << "\n";
            return 1;
        }
        // 换行/缩进控制
        if (t.kind == TokenKind::LBRACE) {
            if (pendingSpace) { out << ' '; pendingSpace = false; }
            if (!atLineStart) out << '\n';
            emitIndent(); out << '{';
            out << '\n';
            indent++;
            atLineStart = true;
            continue;
        }
        if (t.kind == TokenKind::RBRACE) {
            indent = (indent > 0) ? indent - 1 : 0;
            out << '\n';
            emitIndent(); out << '}';
            atLineStart = false;
            pendingSpace = true;
            continue;
        }
        if (t.kind == TokenKind::SEMICOLON) {
            out << ';';
            out << '\n';
            atLineStart = true;
            pendingSpace = false;
            continue;
        }

        if (atLineStart) { emitIndent(); atLineStart = false; }
        else if (pendingSpace || needsLeadingSpace(t.kind)) { out << ' '; }
        pendingSpace = false;

        // 运算符两侧空格
        bool isOp = (t.kind == TokenKind::ASSIGN || t.kind == TokenKind::PLUS ||
                     t.kind == TokenKind::MINUS || t.kind == TokenKind::STAR ||
                     t.kind == TokenKind::SLASH || t.kind == TokenKind::PERCENT ||
                     t.kind == TokenKind::EQ || t.kind == TokenKind::NE ||
                     t.kind == TokenKind::LT || t.kind == TokenKind::LE ||
                     t.kind == TokenKind::GT || t.kind == TokenKind::GE ||
                     t.kind == TokenKind::AND || t.kind == TokenKind::OR);

        if (t.kind == TokenKind::STRING) out << '"' << t.text << '"';
        else out << t.text;

        if (isOp) pendingSpace = true;
    }
    out << '\n';

    if (inPlace) return writeAll(inPath, out.str()) ? 0 : 1;
    if (!outPath.empty()) return writeAll(outPath, out.str()) ? 0 : 1;
    std::cout << out.str();
    return 0;
}
