#ifndef LEXER_HPP
#define LEXER_HPP

#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <fstream>
#include <iterator>
#include <cctype>
#include <cstdint>
#include "core/Prelude.hpp"

// ---------------------------------------------------------------------------
// 统一词法器（以 keywords.json 为唯一配置源）
//
// 设计目标（见 docs/tech/01-lexer-config.md）：
//   1.1 单一 TokenKind 枚举，解释器 / 编译器 / 演示共用
//   1.2 关键字、运算符、分隔符均由 keywords.json 驱动（JSON 优先）
//   1.3 字面量语义化：整数 INT 与浮点 FLOAT 区分，支持十六进制 / 科学计数法
//   1.4 错误恢复：非法字符产出 ERROR，附 [行:列] 信息
//   1.5 去冗余：Compiler 直接复用本词法器，不再内联扫描逻辑
// ---------------------------------------------------------------------------

enum class TokenKind : uint8_t {
    END,
    ERROR,

    IDENTIFIER,
    INT,
    FLOAT,
    STRING,

    PLUS,
    MINUS,
    STAR,
    SLASH,
    PERCENT,

    EQ,
    NE,
    LT,
    LE,
    GT,
    GE,

    ASSIGN,
    PLUS_ASSIGN,
    MINUS_ASSIGN,
    STAR_ASSIGN,
    SLASH_ASSIGN,

    AND,
    OR,
    NOT,

    LPAREN,
    RPAREN,
    LBRACE,
    RBRACE,
    LBRACKET,
    RBRACKET,

    SEMICOLON,
    COMMA,
    DOT,
    COLON,
    ARROW,
    FAT_ARROW,       // =>  match 分支的「模式 => 分支体」
    CHAN_RECEIVE,
    QUESTION,

    IF,
    ELSE,
    SWITCH,
    CASE,
    DEFAULT,

    // L7 模式匹配（限定子集：字面量 + `_` 通配）。仅词法层，语义在
    // Compiler.hpp::parseMatch / parser.hpp::parseMatchStatement。
    MATCH,

    WHILE,
    FOR,

    FUNC,
    RETURN,
    VAR,
    CONST,
    TRUE,
    FALSE,
    NIL,
    PRINT,
    INPUT,
    READ,
    WRITE,
    CLEAR,
    PROMPT,

    TRY,
    CATCH,
    LOG,

    BREAK,
    CONTINUE,

    CLASS,
    IMPORT,
    EXPORT,

    // Go 风格关键字
    STRUCT,
    INTERFACE,
    DEFER,
    GO,
    CHAN,
    SELECT,
    RANGE,
    TYPE,
    COLON_ASSIGN,   // :=
    PLUS_PLUS,      // ++
    MINUS_MINUS,    // --
    AMPERSAND,      // &
    STAR_REF,       // * (指针解引用, 区分于乘法由语境决定)
    PIPE,           // |
    PIPE_GT,        // |> 管道操作符（语法糖，解析期改写成调用）
    CARET,          // ^
    TILDE,          // ~
    LSHIFT,         // <<
    RSHIFT,         // >>
    AMP_CARET,      // &^ 位清除
    COMMENT_LINE,   // // 行注释
    COMMENT_BLOCK,  // /* */ 块注释
};

struct Token {
    TokenKind kind;
    std::string text;
    double number;
    // kind==INT 时的精确值。编译器发射整型常量必须用这个字段，
    // 不能用 `static_cast<int64_t>(number)` —— double 只有 53 位尾数。
    int64_t inum = 0;
    int line;
    int column;

    Token() : kind(TokenKind::END), number(0), line(0), column(0) {}
};

// ---- 极简 JSON 解析（仅解析本项目 keywords.json 所用结构）----
namespace {

struct JsonValue {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool boolean = false;
    double number = 0;
    std::string str;
    std::vector<JsonValue> array;
    std::map<std::string, JsonValue> object;
};

struct JsonParser {
    const std::string& s;
    size_t i = 0;
    explicit JsonParser(const std::string& src) : s(src) {}

    void skipWs() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
            i++;
    }
    char cur() { return i < s.size() ? s[i] : '\0'; }

    JsonValue parse() { skipWs(); return parseValue(); }

    JsonValue parseValue() {
        skipWs();
        char c = cur();
        if (c == '{') return parseObject();
        if (c == '[') return parseArray();
        if (c == '"') { JsonValue v; v.type = JsonValue::String; v.str = parseString(); return v; }
        if (c == 't' || c == 'f') return parseBool();
        if (c == 'n') { i += 4; JsonValue v; v.type = JsonValue::Null; return v; }
        return parseNumber();
    }

    std::string parseString() {
        i++; // skip opening quote
        std::string out;
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\') {
                i++;
                char e = s[i++];
                switch (e) {
                    case 'n': out += '\n'; break;
                    case 't': out += '\t'; break;
                    case 'r': out += '\r'; break;
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    default: out += e; break;
                }
            } else {
                out += s[i++];
            }
        }
        if (i < s.size()) i++; // skip closing quote
        return out;
    }

    JsonValue parseNumber() {
        size_t start = i;
        while (i < s.size() && (std::isdigit((unsigned char)s[i]) || s[i] == '.' ||
               s[i] == '-' || s[i] == '+' || s[i] == 'e' || s[i] == 'E'))
            i++;
        JsonValue v;
        v.type = JsonValue::Number;
        v.number = std::stod(s.substr(start, i - start));
        return v;
    }

    JsonValue parseBool() {
        if (s.substr(i, 4) == "true") { i += 4; JsonValue v; v.type = JsonValue::Bool; v.boolean = true; return v; }
        i += 5; JsonValue v; v.type = JsonValue::Bool; v.boolean = false; return v;
    }

    JsonValue parseArray() {
        i++; // skip [
        JsonValue v; v.type = JsonValue::Array;
        skipWs();
        if (cur() == ']') { i++; return v; }
        while (true) {
            v.array.push_back(parseValue());
            skipWs();
            char c = cur();
            if (c == ',') { i++; continue; }
            if (c == ']') { i++; break; }
            break;
        }
        return v;
    }

    JsonValue parseObject() {
        i++; // skip {
        JsonValue v; v.type = JsonValue::Object;
        skipWs();
        if (cur() == '}') { i++; return v; }
        while (true) {
            skipWs();
            std::string key = parseString();
            skipWs();
            if (cur() == ':') i++;
            JsonValue val = parseValue();
            v.object[key] = val;
            skipWs();
            char c = cur();
            if (c == ',') { i++; continue; }
            if (c == '}') { i++; break; }
            break;
        }
        return v;
    }
};

// 词法器运行时配置（由 keywords.json 填充；缺失时回退内建默认值）
struct LexerConfig {
    std::unordered_map<std::string, TokenKind> keywordKinds; // 单词 -> TokenKind
    std::unordered_set<std::string> keywordWords;            // 视为关键字的单词集合
    std::unordered_set<std::string> operators;               // 合法运算符符号集合
    std::unordered_set<std::string> delimiters;              // 合法分隔符符号集合
    std::unordered_map<std::string, std::string> category;   // 单词 -> 类别（AI 友好）
};

// 单词 -> TokenKind（未登记的关键字返回 IDENTIFIER）
TokenKind kindForWord(const std::string& w) {
    static const std::unordered_map<std::string, TokenKind> m = {
        {"if", TokenKind::IF}, {"else", TokenKind::ELSE},
        {"while", TokenKind::WHILE}, {"for", TokenKind::FOR},
        {"switch", TokenKind::SWITCH}, {"case", TokenKind::CASE}, {"default", TokenKind::DEFAULT},
        // L7 模式匹配关键字。与 switch 一样是**语句**（不是表达式），
        // 详见 Compiler.hpp::parseMatch 的注释。
        {"match", TokenKind::MATCH},
        {"func", TokenKind::FUNC}, {"return", TokenKind::RETURN},
        {"var", TokenKind::VAR}, {"const", TokenKind::CONST},
        {"class", TokenKind::CLASS}, {"import", TokenKind::IMPORT},
        {"export", TokenKind::EXPORT},
        {"true", TokenKind::TRUE}, {"false", TokenKind::FALSE},
        {"none", TokenKind::NIL}, {"nil", TokenKind::NIL},
        {"and", TokenKind::AND}, {"or", TokenKind::OR}, {"not", TokenKind::NOT},
        {"break", TokenKind::BREAK}, {"continue", TokenKind::CONTINUE},
        {"print", TokenKind::PRINT}, {"input", TokenKind::INPUT}, {"read", TokenKind::READ},
        {"write", TokenKind::WRITE}, {"clear", TokenKind::CLEAR}, {"prompt", TokenKind::PROMPT},
        {"try", TokenKind::TRY}, {"catch", TokenKind::CATCH}, {"log", TokenKind::LOG},
        // Go 风格关键字
        {"struct", TokenKind::STRUCT}, {"interface", TokenKind::INTERFACE},
        {"defer", TokenKind::DEFER}, {"go", TokenKind::GO},
        {"chan", TokenKind::CHAN}, {"select", TokenKind::SELECT},
        {"range", TokenKind::RANGE}, {"type", TokenKind::TYPE},
        {"len", TokenKind::IDENTIFIER}, {"cap", TokenKind::IDENTIFIER},
        {"append", TokenKind::IDENTIFIER}, {"make", TokenKind::IDENTIFIER},
        {"panic", TokenKind::IDENTIFIER}, {"recover", TokenKind::IDENTIFIER},
        {"new", TokenKind::IDENTIFIER}, {"delete", TokenKind::IDENTIFIER},
        {"int", TokenKind::IDENTIFIER}, {"float64", TokenKind::IDENTIFIER},
        {"string", TokenKind::IDENTIFIER}, {"bool", TokenKind::IDENTIFIER},
        {"error", TokenKind::IDENTIFIER}, {"any", TokenKind::IDENTIFIER},
        // 运行时网络/协程内置函数。同样映射成 IDENTIFIER，才能在表达式
        // 位置被 parseTerm 识别为「内置函数调用」而不是普通标识符。
        // 刻意避开 read / write / clear / prompt —— 那是既有的文件 I/O 关键字，
        // 网络侧用 recv / send 对应 Go 的 net.Conn.Read / Write。
        {"listen", TokenKind::IDENTIFIER}, {"dial", TokenKind::IDENTIFIER},
        {"accept", TokenKind::IDENTIFIER}, {"recv", TokenKind::IDENTIFIER},
        {"send", TokenKind::IDENTIFIER}, {"close", TokenKind::IDENTIFIER},
        {"port", TokenKind::IDENTIFIER}, {"yield", TokenKind::IDENTIFIER},
        {"tasks", TokenKind::IDENTIFIER},
    };
    auto it = m.find(w);
    return it == m.end() ? TokenKind::IDENTIFIER : it->second;
}

bool isDelimiterKind(TokenKind k) {
    // LPAREN(25) .. COLON(34)：括号、花括号、方括号、分号、逗号、点、冒号
    return k >= TokenKind::LPAREN && k <= TokenKind::COLON;
}

bool loadConfig(LexerConfig& c, const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (content.empty()) return false;

    JsonParser p(content);
    JsonValue root = p.parse();
    if (root.type != JsonValue::Object) return false;

    auto processKeywords = [&](const std::string& key) {
        auto it = root.object.find(key);
        if (it == root.object.end() || it->second.type != JsonValue::Array) return;
        for (const JsonValue& item : it->second.array) {
            if (item.type != JsonValue::Object) continue;
            auto wit = item.object.find("word");
            if (wit == item.object.end() || wit->second.type != JsonValue::String) continue;
            const std::string& w = wit->second.str;
            TokenKind k = kindForWord(w);
            if (k != TokenKind::IDENTIFIER) {
                c.keywordKinds[w] = k;
                c.keywordWords.insert(w);
            }
            auto cit = item.object.find("category");
            if (cit != item.object.end() && cit->second.type == JsonValue::String)
                c.category[w] = cit->second.str;
        }
    };

    auto processSymbols = [&](const std::string& key, std::unordered_set<std::string>& target) {
        auto it = root.object.find(key);
        if (it == root.object.end() || it->second.type != JsonValue::Array) return;
        for (const JsonValue& item : it->second.array) {
            if (item.type != JsonValue::Object) continue;
            auto sit = item.object.find("word");
            if (sit != item.object.end() && sit->second.type == JsonValue::String)
                target.insert(sit->second.str);
        }
    };

    processKeywords("keywords");
    processKeywords("console");
    processKeywords("debug");
    processSymbols("operators", c.operators);
    processSymbols("delimiters", c.delimiters);
    return true;
}

void applyBuiltin(LexerConfig& c) {
    const char* words[] = {
        "if","else","while","for","switch","case","default","func","return","var","const",
        "class","import","export","true","false","none","nil","and","or","not","break","continue",
        "print","input","read","write","clear","prompt","try","catch","log","match",
        // Go 风格关键字
        "struct","interface","defer","go","chan","select","range","type"
    };
    for (const char* w : words) {
        TokenKind k = kindForWord(w);
        if (k != TokenKind::IDENTIFIER) { c.keywordKinds[w] = k; c.keywordWords.insert(w); }
    }
    const char* ops[] = {"=","==","+","-","*","/","%",">","<",">=","<=","!=","&&","||","!","->","?","|>","=>"};
    for (const char* o : ops) c.operators.insert(o);
    const char* dels[] = {"(",")","{","}","[","]",";",",",".",":"};
    for (const char* d : dels) c.delimiters.insert(d);
}

} // namespace

// ── 管道操作符 `|>`：token 级改写（纯语法糖）──────────────────────────
//
//     x |> f         =>  f(x)
//     x |> f(a)      =>  f(x, a)
//     x |> obj.m(a)  =>  obj.m(x, a)
//     a |> f |> g    =>  g(f(a))          （左结合）
//
// 为什么放在**词法之后、两个前端之前**（tokenize() 的出口）而不是让 parser /
// Compiler 各自实现：
//   · VM（Compiler.hpp）与 native（parser.hpp + NativeBackend）是两套完全独立
//     的前端。方法调用 / 内建 / 闭包这些 callee 形态两边结构不同，各自改一遍
//     必然漂移，而本仓最贵的缺陷就是「VM 与 native 对同一段源码行为不一致」。
//   · 改写只依赖 token，产物就是**普通调用**的 token 流：两个后端拿到同一份
//     输入，谁都不需要知道 `|>` 存在。
//   · **不新增 opcode**：下游走的是已有的 OP_CALL / OP_METHOD_CALL。
//
// 优先级：`|>` 左结合、优先级低于全部算术/比较/逻辑运算（`a + b |> f` 解析成
// f(a+b)，`a || b |> f` 解析成 f(a||b)），与 parser::getBinaryOp 记的 {3,4} 一致。
//
// 「不含 `|>` 的程序 token 流逐字不变」——rewrite() 有快速路径，这是本改动的
// 兼容性承诺：唯一改变行为的输入就是以前会报错的那些。
namespace eko_pipe {

inline bool isCloser(TokenKind k) {
    return k == TokenKind::RPAREN || k == TokenKind::RBRACKET ||
           k == TokenKind::RBRACE;
}
inline bool isOpener(TokenKind k) {
    return k == TokenKind::LPAREN || k == TokenKind::LBRACKET ||
           k == TokenKind::LBRACE;
}

// 「可以是一个表达式的一部分」的 token。用于向左定位左操作数的起点。
inline bool isExprTok(TokenKind k) {
    switch (k) {
        case TokenKind::IDENTIFIER:
        case TokenKind::INT: case TokenKind::FLOAT: case TokenKind::STRING:
        case TokenKind::TRUE: case TokenKind::FALSE: case TokenKind::NIL:
        case TokenKind::PLUS_PLUS: case TokenKind::MINUS_MINUS:
        case TokenKind::PLUS: case TokenKind::MINUS:
        case TokenKind::STAR: case TokenKind::SLASH: case TokenKind::PERCENT:
        case TokenKind::LT: case TokenKind::LE: case TokenKind::GT: case TokenKind::GE:
        case TokenKind::EQ: case TokenKind::NE:
        case TokenKind::AND: case TokenKind::OR: case TokenKind::NOT:
        case TokenKind::QUESTION: case TokenKind::DOT:
            return true;
        default:
            return false;
    }
}

inline Token synth(TokenKind k, const char* text, const Token& ref) {
    Token t;
    t.kind = k;
    t.text = text;
    t.line = ref.line;
    t.column = ref.column;
    return t;
}

// 从 end-1 向左扫，返回「结束于 t[end-1] 的那个表达式」的起始下标。
//
// 边界判据（顶层 depth==0）：
//   · 未配对的开括号 '(' '[' '{'  —— 表达式从它**后面**开始（`f(x |> g)` 的
//     左操作数是 x，不是 f(x)）。
//   · ':'  —— 三元与 map 的顶层边界。`a ? b : c |> d` 的左操作数必须是 c。
//   · 其余非表达式 token（; , = += 各类赋值、关键字）—— 语句/赋值边界。
// 括号内部（depth>0）除配对外一律视为表达式的一部分，所以 `f(a |> g) |> h`
// 不会把 `f(` 吃进左操作数。
inline size_t exprStart(const std::vector<Token>& t, size_t end) {
    int depth = 0;
    size_t i = end;
    while (i > 0) {
        --i;
        TokenKind k = t[i].kind;
        if (isCloser(k)) { ++depth; continue; }
        if (isOpener(k)) {
            if (depth == 0) return i + 1;
            --depth;
            continue;
        }
        if (depth == 0 && k != TokenKind::COLON && !isExprTok(k)) return i + 1;
    }
    return 0;
}

// 改写 t[start, end) 内的所有 `|>`，返回新的 token 序列。
//
// 左操作数在 out 里已经被改写完（从左到右处理），直接复用；右操作数（callee）
// 形如 IDENT [ . IDENT ] [ ( args ) ]，其中 args 里的嵌套 `|>` 靠递归处理 ——
// 外层处理完会跳过 callee 整个区间，主循环不会再看见那些内层管道。
inline std::vector<Token> rewriteRange(const std::vector<Token>& t,
                                       size_t start, size_t end) {
    std::vector<Token> out;
    out.reserve(end - start + 4);
    size_t i = start;
    while (i < end) {
        if (t[i].kind != TokenKind::PIPE_GT) { out.push_back(t[i]); ++i; continue; }

        Token pipe = t[i];
        // 左操作数 = out 的一个后缀。
        size_t ls = exprStart(out, out.size());
        if (ls == out.size()) {                 // `|> ` 前无表达式：非法
            out.push_back(pipe); ++i; continue; // 原样保留，交给前端报错
        }
        std::vector<Token> left(out.begin() + ls, out.end());
        out.resize(ls);

        // 右操作数（callee）：IDENT [ . IDENT ] [ ( args ) ]
        size_t c = i + 1;
        if (c >= end || t[c].kind != TokenKind::IDENTIFIER) {
            out.insert(out.end(), left.begin(), left.end());  // 非函数名：非法
            out.push_back(pipe); ++i; continue;                // 原样保留
        }
        Token nameTok = t[c];
        bool isMethod = false;
        Token memberTok;
        size_t j = c + 1;
        if (j + 1 < end && t[j].kind == TokenKind::DOT &&
            t[j + 1].kind == TokenKind::IDENTIFIER) {
            isMethod = true; memberTok = t[j + 1]; j += 2;
        }
        bool hadArgs = false;
        size_t argsBegin = 0, argsEnd = 0, after = j;
        if (j < end && t[j].kind == TokenKind::LPAREN) {
            int d = 0; size_t k = j;
            for (; k < end; ++k) {
                if (isOpener(t[k].kind)) ++d;
                else if (isCloser(t[k].kind) && --d == 0) break;
            }
            if (k >= end) {                    // 没有配对的 ')'
                out.insert(out.end(), left.begin(), left.end());
                out.push_back(pipe); ++i; continue;
            }
            hadArgs = true;
            argsBegin = j + 1; argsEnd = k; after = k + 1;
        }

        // 组装 f( left [, args] ) / obj.m( left [, args] )
        out.push_back(nameTok);
        if (isMethod) {
            out.push_back(synth(TokenKind::DOT, ".", nameTok));
            out.push_back(memberTok);
        }
        out.push_back(synth(TokenKind::LPAREN, "(", nameTok));
        for (const auto& x : left) out.push_back(x);
        if (hadArgs && argsBegin < argsEnd) {
            out.push_back(synth(TokenKind::COMMA, ",", nameTok));
            for (const auto& x : rewriteRange(t, argsBegin, argsEnd)) out.push_back(x);
        }
        out.push_back(synth(TokenKind::RPAREN, ")", nameTok));

        i = after;
    }
    return out;
}

inline std::vector<Token> rewrite(const std::vector<Token>& toks) {
    bool any = false;
    for (const auto& t : toks)
        if (t.kind == TokenKind::PIPE_GT) { any = true; break; }
    if (!any) return toks;                     // 快速路径：无管道则逐字不变
    return rewriteRange(toks, 0, toks.size());
}

} // namespace eko_pipe

class Lexer {
public:
    enum class State : uint8_t {
        START,
        IDENTIFIER,
        NUMBER,
        NUMBER_DOT,
        FLOAT,
        HEX,
        STRING,
        STRING_ESCAPE,
        RAW_STRING,     // `...` 原始字符串（无需转义）
        OPERATOR,
        COMMENT_LINE,
        COMMENT_BLOCK,
        DONE,
        ERROR,
    };

private:
    const char* source;
    size_t length;
    size_t pos;
    int line;
    int column;

    std::vector<Token> tokens;
    std::string current_text;
    double current_number;
    // INT 字面量的精确值。必须单独存一份 int64：只存 double 的话
    // 9007199254740993（2^53+1）在词法阶段就被舍入成 ...992，
    // 编译器再也拿不回原值。native 后端直接发 9007199254740993LL，
    // 两后端会在这类字面量上不一致。
    int64_t current_ival;
    int token_line;
    int token_column;
    // 当前字符串的开引号字符（'"' 或 '\''）。STRING 状态只认它自己那一种。
    char quote_char = '"';
    bool isHex;
    // ASI（自动分号插入）支持：跟踪是否在空白中遇到了换行符。
    // 参考 Go 的 nlsemi 机制：当换行符前一个 token 是表达式结尾时，
    // 自动插入分号。
    bool sawNewline_;
    // 括号深度计数（词法级）：'('/'{'/[' 递增，')'/'}'/']' 递减。
    // tokenize() 结束时若 depth > 0，说明有未闭合的括号，由 Compiler::compile()
    // 在编译期报错，避免「程序看起来跑完了、实际一行都没执行」（07 报告 H4）。
    int bracketDepth_ = 0;
    bool hasUnclosedBracket_ = false;
    std::string unclosedBracketMsg_;
    bool keepComments_ = false;
    // 单 token 前瞻缓冲区。scanToken 每次推进 pos 并扫描单个 token，
    // 没有机制「偷看」下一个 token 再决定是否回溯；当解析器需要基于
    // 后续 token 决定当前语义时，只能依靠缓冲区预取一次扫描结果。
    // hasLookahead 为 true 时 lookahead 保存着下一个待消费 token。
    // cursor 是消费位置（指向下一个将被 nextToken() 返回的 token）。
    // 不使用 std::optional，以避免依赖 <optional> 头文件。
    Token lookahead;
    bool hasLookahead;
    size_t cursor;

    char peek() const {
        return pos < length ? source[pos] : '\0';
    }

    char peekNext() const {
        return pos + 1 < length ? source[pos + 1] : '\0';
    }

    char advance() {
        char c = peek();
        pos++;
        if (c == '\n') {
            line++;
            column = 1;
        } else {
            column++;
        }
        return c;
    }

    // 判断字符是否为字母（支持 ASCII 和 UTF-8 多字节序列）。
    // UTF-8 中，多字节序列的每个字节都 >= 0x80，因此将高位字节视为字母。
    bool isAlpha(char c) const {
        auto uc = static_cast<unsigned char>(c);
        return (uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z') || c == '_' || uc >= 0x80;
    }

    // 判断字符是否为数字（支持 ASCII 数字）。
    // 注意：此函数仅用于标识符和数字扫描的字符级判断，
    // 不处理 Unicode 数字（如全角数字），因为 Lexer 以字节为单位处理源字符串。
    bool isDigit(char c) const {
        auto uc = static_cast<unsigned char>(c);
        return uc >= '0' && uc <= '9';
    }

    bool isHexDigit(char c) const {
        return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }

    bool isAlphaNumeric(char c) const {
        return isAlpha(c) || isDigit(c);
    }

    bool isWhitespace(char c) const {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    }

    void skipWhitespace() {
        sawNewline_ = false;
        while (isWhitespace(peek())) {
            if (peek() == '\n') sawNewline_ = true;
            advance();
        }
    }

    // ASI（自动分号插入）支持：判断前一个 token 是否会触发分号插入。
    // 参考 Go 的 nlsemi 机制：当换行符前一个 token 是以下类型时，
    // 自动插入分号：
    //   - 标识符、字面量（INT/FLOAT/STRING/TRUE/FALSE/NIL）
    //   - 语句关键字（RETURN/BREAK/CONTINUE）
    //   - 后缀运算符（++/--）
    //   - 右括号/右方括号（) / ]）
    //
    // 注意：RBRACE（}）不触发 ASI，因为块结束后通常不需要分号，
    // 且插入分号可能导致 if/else 等控制流解析问题。
    bool canInsertSemicolon() const {
        if (tokens.empty()) return false;
        // 换行后紧接着右闭合符（] / } / )），那是字面量/块/括号的结束，
        // 不是语句结束，不应插分号——否则多行数组/映射字面量会被截断，
        // 表现为「这一行不该出现 ] / } / ）」。
        char n = peek();
        if (n == ']' || n == '}' || n == ')') return false;
        const Token& prev = tokens.back();
        switch (prev.kind) {
            case TokenKind::IDENTIFIER:
            case TokenKind::INT:
            case TokenKind::FLOAT:
            case TokenKind::STRING:
            case TokenKind::TRUE:
            case TokenKind::FALSE:
            case TokenKind::NIL:
            case TokenKind::RETURN:
            case TokenKind::BREAK:
            case TokenKind::CONTINUE:
            case TokenKind::PLUS_PLUS:
            case TokenKind::MINUS_MINUS:
            case TokenKind::RPAREN:
            case TokenKind::RBRACKET:
                return true;
            default:
                return false;
        }
    }

    // ASI 辅助函数：判断当前 token 是否会继续表达式。
    // 如果当前 token 是二元运算符、逗号、点号等，则换行符不应触发 ASI。
    bool isExpressionContinuation() const {
        if (tokens.empty()) return false;
        // 注意：这里检查的是「下一个要 scan 的字符」，而不是 token。
        // 但由于 scanToken() 在 skipWhitespace() 之后调用，我们可以检查
        // 当前字符是否可能是表达式 continuation 的开始。
        char c = peek();
        switch (c) {
            case '+': case '-': case '*': case '/': case '%':
            case '=': case '!': case '<': case '>':
            case '&': case '|': case '?': case ':': case '.':
            case ',': case '(': case '[':
                return true;
            default:
                return false;
        }
    }

    void addToken(TokenKind kind) {
        Token tok;
        tok.kind = kind;
        tok.text = current_text;
        tok.number = current_number;
        tok.inum = current_ival;
        tok.line = token_line;
        tok.column = token_column;
        tokens.push_back(tok);
    }

    // 根据累积文本计算数值并设置 TokenKind（INT / FLOAT）
    // INT 走 current_ival（精确 int64），FLOAT 走返回值（double）。
    double numberValue(TokenKind& outKind) {
        if (isHex) {
            outKind = TokenKind::INT;
            try {
                current_ival = static_cast<int64_t>(std::stoull(current_text, nullptr, 16));
                return static_cast<double>(current_ival);
            }
            catch (...) { current_ival = 0; return 0; }
        }
        bool hasDot = current_text.find('.') != std::string::npos;
        bool hasExp = current_text.find_first_of("eE") != std::string::npos;
        if (hasDot || hasExp) {
            outKind = TokenKind::FLOAT;
            current_ival = 0;
            try { return std::stod(current_text); } catch (...) { return 0; }
        }
        outKind = TokenKind::INT;
        try {
            current_ival = std::stoll(current_text);
            return static_cast<double>(current_ival);
        }
        catch (...) {
            // 整数溢出，回退到浮点解析
            outKind = TokenKind::FLOAT;
            try {
                double d = std::stod(current_text);
                // 不截断 current_ival，保留完整精度
                return d;
            }
            catch (...) { current_ival = 0; return 0; }
        }
    }

    void scanOperator() {
        char c = advance();
        current_text = c;
        TokenKind kind = TokenKind::ERROR;
        std::string sym(1, c);

        switch (c) {
            case '+':
                if (peek() == '=') { advance(); current_text += '='; kind = TokenKind::PLUS_ASSIGN; sym = "+="; }
                else if (peek() == '+') { advance(); current_text += '+'; kind = TokenKind::PLUS_PLUS; sym = "++"; }
                else { kind = TokenKind::PLUS; sym = "+"; }
                break;
            case '-':
                if (peek() == '=') { advance(); current_text += '='; kind = TokenKind::MINUS_ASSIGN; sym = "-="; }
                else if (peek() == '>') { advance(); current_text += '>'; kind = TokenKind::ARROW; sym = "->"; }
                else if (peek() == '-') { advance(); current_text += '-'; kind = TokenKind::MINUS_MINUS; sym = "--"; }
                else { kind = TokenKind::MINUS; sym = "-"; }
                break;
            case '*':
                if (peek() == '=') { advance(); current_text += '='; kind = TokenKind::STAR_ASSIGN; sym = "*="; }
                else { kind = TokenKind::STAR; sym = "*"; }
                break;
            case '/':
                if (peek() == '=') { advance(); current_text += '='; kind = TokenKind::SLASH_ASSIGN; sym = "/="; }
                else { kind = TokenKind::SLASH; sym = "/"; }
                break;
            case '%':
                kind = TokenKind::PERCENT; sym = "%";
                break;
            case '=':
                if (peek() == '=') { advance(); current_text += '='; kind = TokenKind::EQ; sym = "=="; }
                // L7：`=>`（胖箭头）。注意与 `-` 后面的 `->`（ARROW，lambda）无关，
                // 两者首字符不同，不会互相遮蔽。`=` 后接 `>` 此前是 ERROR token。
                else if (peek() == '>') { advance(); current_text += '>'; kind = TokenKind::FAT_ARROW; sym = "=>"; }
                else { kind = TokenKind::ASSIGN; sym = "="; }
                break;
            case '!':
                if (peek() == '=') { advance(); current_text += '='; kind = TokenKind::NE; sym = "!="; }
                else { kind = TokenKind::NOT; sym = "!"; }
                break;
            case '<':
                if (peek() == '=') { advance(); current_text += '='; kind = TokenKind::LE; sym = "<="; }
                else if (peek() == '-') { advance(); current_text += '-'; kind = TokenKind::CHAN_RECEIVE; sym = "<-"; }
                else { kind = TokenKind::LT; sym = "<"; }
                break;
            case '>':
                if (peek() == '=') { advance(); current_text += '='; kind = TokenKind::GE; sym = ">="; }
                else { kind = TokenKind::GT; sym = ">"; }
                break;
            case '&':
                if (peek() == '&') { advance(); current_text += '&'; kind = TokenKind::AND; sym = "&&"; }
                else { kind = TokenKind::AMPERSAND; sym = "&"; }
                break;
            case '|':
                if (peek() == '|') { advance(); current_text += '|'; kind = TokenKind::OR; sym = "||"; }
                else if (peek() == '>') { advance(); current_text += '>'; kind = TokenKind::PIPE_GT; sym = "|>"; }
                else { kind = TokenKind::PIPE; sym = "|"; }
                break;
            case '(':
                kind = TokenKind::LPAREN; sym = "(";
                ++bracketDepth_;
                break;
            case ')':
                kind = TokenKind::RPAREN; sym = ")";
                --bracketDepth_;
                break;
            case '{':
                kind = TokenKind::LBRACE; sym = "{";
                ++bracketDepth_;
                break;
            case '}':
                kind = TokenKind::RBRACE; sym = "}";
                --bracketDepth_;
                break;
            case '[':
                kind = TokenKind::LBRACKET; sym = "[";
                ++bracketDepth_;
                break;
            case ']':
                kind = TokenKind::RBRACKET; sym = "]";
                --bracketDepth_;
                break;
            case ';':
                kind = TokenKind::SEMICOLON; sym = ";";
                break;
            case ',':
                kind = TokenKind::COMMA; sym = ",";
                break;
            case '.':
                kind = TokenKind::DOT; sym = ".";
                break;
            case ':':
                if (pos < length && source[pos] == '=') {
                    pos++; kind = TokenKind::COLON_ASSIGN; sym = ":=";
                } else {
                    kind = TokenKind::COLON; sym = ":";
                }
                break;
            case '?':
                kind = TokenKind::QUESTION; sym = "?";
                break;
            default:
                kind = TokenKind::ERROR;
                break;
        }

        // Go 风格符号：在 JSON 检查前允许这些符号
        if (kind == TokenKind::COLON_ASSIGN || kind == TokenKind::PLUS_PLUS ||
            kind == TokenKind::MINUS_MINUS || kind == TokenKind::AMPERSAND ||
            kind == TokenKind::PIPE || kind == TokenKind::PIPE_GT || kind == TokenKind::CARET ||
            kind == TokenKind::TILDE || kind == TokenKind::LSHIFT ||
            kind == TokenKind::RSHIFT || kind == TokenKind::AMP_CARET ||
            kind == TokenKind::FAT_ARROW ||
            kind == TokenKind::CHAN_RECEIVE) {
            addToken(kind);
            return;
        }

        // JSON 优先：符号必须在 keywords.json 定义的集合中
        const LexerConfig& cfg = config();
        bool allowed = isDelimiterKind(kind)
                           ? cfg.delimiters.count(sym) > 0
                           : cfg.operators.count(sym) > 0;
        if (!allowed) kind = TokenKind::ERROR;

        addToken(kind);
    }

    void scanToken() {
        skipWhitespace();
        
        // ASI（自动分号插入）：如果遇到了换行符，且前一个 token 是表达式结尾，
        // 自动插入虚拟分号。参考 Go 的 nlsemi 机制。
        // 注意：只在非文件末尾时插入，避免在 END token 前插入无意义的分号。
        // 另外，如果当前字符是表达式 continuation（如 +、-、*、/ 等），
        // 则不插入分号，允许跨行表达式。
        if (sawNewline_ && canInsertSemicolon() && !isExpressionContinuation() && pos < length) {
            Token semi;
            semi.kind = TokenKind::SEMICOLON;
            semi.text = ";";
            semi.line = line;
            semi.column = column;
            tokens.push_back(semi);
            return;
        }
        
        if (pos >= length) {
            addToken(TokenKind::END);
            return;
        }

        token_line = line;
        token_column = column;
        current_text.clear();
        current_number = 0;
        current_ival = 0;
        isHex = false;

        State state = State::START;
        char c = peek();

        while (state != State::DONE && state != State::ERROR) {
            switch (state) {
                case State::START:
                    if (isAlpha(c)) {
                        state = State::IDENTIFIER;
                        current_text += advance();
                    } else if (isDigit(c)) {
                        state = State::NUMBER;
                        current_text += advance();
                    } else if (c == '"' || c == '\'') {
                        state = State::STRING;
                        // 记住开引号是哪一个：字符串只能被**同种**引号关闭。
                        // 否则 "it's fine" 会在第一个 ' 处提前结束，剩下的 it s fine
                        // 被当成两个标识符，报出来的是莫名其妙的
                        // 「Variable 'it' not declared」，错误信息指不到真正的行。
                        quote_char = c;
                        advance();
                    } else if (c == '`') {
                        // 原始字符串 `...`：无需转义，直到遇到下一个 `
                        state = State::RAW_STRING;
                        advance();
                    } else if (c == '/' && peekNext() == '/') {
                        state = State::COMMENT_LINE;
                        if (keepComments_) current_text = "//";
                        advance(); advance();
                    } else if (c == '/' && peekNext() == '*') {
                        state = State::COMMENT_BLOCK;
                        if (keepComments_) current_text = "/*";
                        advance(); advance();
                    } else {
                        state = State::OPERATOR;
                    }
                    break;

                case State::IDENTIFIER:
                    if (isAlphaNumeric(c)) {
                        current_text += advance();
                    } else {
                        const LexerConfig& cfg = config();
                        TokenKind k = TokenKind::IDENTIFIER;
                        if (cfg.keywordWords.count(current_text))
                            k = cfg.keywordKinds.at(current_text);
                        addToken(k);
                        state = State::DONE;
                    }
                    break;

                case State::NUMBER:
                    if (isDigit(c)) {
                        current_text += advance();
                    } else if (c == '.') {
                        state = State::NUMBER_DOT;
                        current_text += advance();
                    } else if (c == 'e' || c == 'E') {
                        state = State::FLOAT;
                        current_text += advance();
                    } else if (current_text == "0" && (c == 'x' || c == 'X')) {
                        state = State::HEX;
                        isHex = true;
                        current_text += advance();
                    } else {
                        TokenKind k;
                        current_number = numberValue(k);
                        addToken(k);
                        state = State::DONE;
                    }
                    break;

                case State::NUMBER_DOT:
                    if (isDigit(c)) {
                        current_text += advance();
                    } else if (c == 'e' || c == 'E') {
                        state = State::FLOAT;
                        current_text += advance();
                    } else {
                        TokenKind k;
                        current_number = numberValue(k);
                        addToken(k);
                        state = State::DONE;
                    }
                    break;

                case State::FLOAT:
                    if (isDigit(c)) {
                        current_text += advance();
                    } else if (c == 'e' || c == 'E') {
                        current_text += advance();
                    } else if ((c == '+' || c == '-') && !current_text.empty() &&
                               (current_text.back() == 'e' || current_text.back() == 'E')) {
                        current_text += advance();
                    } else {
                        TokenKind k;
                        current_number = numberValue(k);
                        addToken(k);
                        state = State::DONE;
                    }
                    break;

                case State::HEX:
                    if (isHexDigit(c)) {
                        current_text += advance();
                    } else {
                        TokenKind k;
                        current_number = numberValue(k);
                        addToken(k);
                        state = State::DONE;
                    }
                    break;

                case State::STRING:
                    if (c == '\0') {
                        addToken(TokenKind::ERROR);
                        state = State::ERROR;
                    } else if (c == '\\') {
                        state = State::STRING_ESCAPE;
                        advance();
                    } else if (c == quote_char) {
                        addToken(TokenKind::STRING);
                        advance();
                        state = State::DONE;
                    } else {
                        current_text += advance();
                    }
                    break;

                case State::STRING_ESCAPE:
                    switch (c) {
                        case 'n': current_text += '\n'; break;
                        case 't': current_text += '\t'; break;
                        case 'r': current_text += '\r'; break;
                        case 'a': current_text += '\a'; break;  // 响铃
                        case 'b': current_text += '\b'; break;  // 退格
                        case 'f': current_text += '\f'; break;  // 换页
                        case 'v': current_text += '\v'; break;  // 垂直制表符
                        case '0': current_text += '\0'; break;  // 空字符
                        case '\\': current_text += '\\'; break;
                        case '"': current_text += '"'; break;
                        case '\'': current_text += '\''; break;
                        case 'x': {
                            // 处理 \xHH 十六进制转义
                            char h1 = peekNext();
                            if (!isHexDigit(h1)) {
                                current_text = "Invalid hex escape sequence";
                                addToken(TokenKind::ERROR);
                                state = State::ERROR;
                                break;
                            }
                            advance();  // 跳过第一个十六进制数字
                            char h2 = peek();
                            if (!isHexDigit(h2)) {
                                current_text = "Invalid hex escape sequence";
                                addToken(TokenKind::ERROR);
                                state = State::ERROR;
                                break;
                            }
                            advance();  // 跳过第二个十六进制数字
                            // 转换两个十六进制数字为字符
                            auto hexVal = [](char hc) -> int {
                                if (hc >= '0' && hc <= '9') return hc - '0';
                                if (hc >= 'a' && hc <= 'f') return hc - 'a' + 10;
                                return hc - 'A' + 10;
                            };
                            current_text += static_cast<char>(hexVal(h1) * 16 + hexVal(h2));
                            break;
                        }
                        default:
                            // 未知转义序列，报错
                            current_text = "Unknown escape sequence: \\";
                            current_text += c;
                            addToken(TokenKind::ERROR);
                            state = State::ERROR;
                            break;
                    }
                    // 只有成功处理时才继续
                    if (state != State::ERROR) {
                        advance();
                        state = State::STRING;
                    }
                    break;

                case State::COMMENT_LINE:
                    if (c == '\n' || c == '\0') {
                        if (keepComments_) addToken(TokenKind::COMMENT_LINE);
                        state = State::DONE;
                    } else {
                        if (keepComments_) current_text += advance();
                        else advance();
                    }
                    break;

                case State::RAW_STRING:
                    // 原始字符串 `...`：不处理转义，直到遇到下一个 `
                    if (c == '\0') {
                        addToken(TokenKind::ERROR);
                        state = State::ERROR;
                    } else if (c == '`') {
                        addToken(TokenKind::STRING);
                        advance();
                        state = State::DONE;
                    } else {
                        current_text += advance();
                    }
                    break;

                case State::COMMENT_BLOCK:
                    if (c == '*' && peekNext() == '/') {
                        advance(); advance();
                        if (keepComments_) {
                            current_text += "*/";
                            addToken(TokenKind::COMMENT_BLOCK);
                        }
                        state = State::DONE;
                    } else if (c == '\0') {
                        current_text = "/*";
                        addToken(TokenKind::ERROR);
                        state = State::ERROR;
                    } else {
                        if (keepComments_) current_text += advance();
                        else advance();
                    }
                    break;

                case State::OPERATOR:
                    scanOperator();
                    state = State::DONE;
                    break;

                default:
                    state = State::DONE;
                    break;
            }

            c = peek();
        }
    }

    static LexerConfig& config() {
        static LexerConfig cfg;
        static bool once = false;
        if (!once) {
            once = true;
            const char* candidates[] = {
                "keywords.json",
                "../keywords.json",
                "../../keywords.json",
                "./config/keywords.json",
                "config/keywords.json",
            };
            bool ok = false;
            for (const char* p : candidates) {
                if (loadConfig(cfg, p)) { ok = true; break; }
            }
            applyBuiltin(cfg);
        }
        return cfg;
    }

public:
    Lexer() : source(nullptr), length(0), pos(0), line(1), column(1),
              current_number(0), current_ival(0), token_line(0), token_column(0), 
              isHex(false), sawNewline_(false), hasLookahead(false),
              keepComments_(false), cursor(0) {}

    // 设置是否保留注释为 token（默认 false，即跳过注释）
    void setKeepComments(bool keep) { keepComments_ = keep; }

    // 供演示程序直接调用（与 tokenize 等价）
    static std::vector<Token> analyze(const std::string& src) {
        Lexer l;
        return l.tokenize(src);
    }

    std::vector<Token> tokenize(const std::string& src) {
        source = src.c_str();
        length = src.length();
        pos = 0;
        // 行号从 1 起算是硬编码的假设：用户写的第一行是第 1 行。但 eko_core
        // 的 prelude（内置数学库 abs/min/max/...）是**前置**到源码里的，占掉
        // 开头若干行，不减掉的话所有诊断信息里的行号都会整体偏移，用户按提示
        // 去改文件会改错行。prelude 被压成单个物理行，所以偏移量恒为 0 或 1。
        line = 1 - eko_prelude::lineOffset();
        column = 1;
        tokens.clear();

        while (true) {
            scanToken();
            // 注释/空白等不产生 token，tokens 可能仍为空；跳过直到产生 END/ERROR 或真实 token，
            // 否则 tokens.back() 在空 vector 上触发未定义行为（文件以注释/空白开头时崩溃）。
            if (tokens.empty()) continue;
            TokenKind back = tokens.back().kind;
            if (back == TokenKind::END || back == TokenKind::ERROR) {
                break;
            }
        }

        // 管道 `|>` 改写放在这里（词法之后、**所有**前端之前）：VM 与 native
        // 两个后端、以及模块加载 / dump-ast / dump-ir / disassemble 各条路径都
        // 拿到同一份「只有普通调用」的 token 流，谁都不用知道 `|>` 存在。
        // 无 `|>` 时 rewrite() 原样返回，不改变任何现有程序的 token 流。
        // H4：tokenize 结束时若括号深度不为 0，说明有未闭合的 '('/'{'/['，
        // 编译期报错，避免「程序看起来跑完了、实际一行都没执行」。
        if (bracketDepth_ > 0) {
            hasUnclosedBracket_ = true;
            unclosedBracketMsg_ = "有 " + std::to_string(bracketDepth_) +
                                  " 个 '('/'{'/[' 未闭合（缺少匹配的 ')'/'}'/']'）";
        }

        return eko_pipe::rewrite(tokens);
    }

    const std::vector<Token>& getTokens() const { return tokens; }

    // 括号未闭合探测（供 Compiler::compile() 调用）：
    bool hasUnclosedBracket() const { return hasUnclosedBracket_; }
    const std::string& unclosedBracketMessage() const { return unclosedBracketMsg_; }

    // ---- 单 token 前瞻机制 ------------------------------------------------
    // 背景：Lexer 的既有用法是 tokenize() 一次性把全部 token 扫进 tokens，
    // 由外部（Compiler/Parser 各自的 pos）顺序消费。它自己没有消费位置，
    // 也无法「偷看」下一个 token 而不推进 —— tryShortVarDecl 这类需要
    // 回溯的语法因此只能靠保存/恢复外部下标来模拟前瞻，既低效又易错。
    //
    // 这里补上 Lexer 侧的单 token 前瞻能力：
    //   * cursor        —— 消费位置（指向下一个将被 nextToken() 返回的 token）
    //   * lookahead     —— 前瞻缓冲区（暂存 peek 过但尚未消费的 token）
    //   * hasLookahead  —— 缓冲区是否有效
    //
    // 设计要点：
    //   - 只缓存一个 token（足够「看一眼下一个」的场景），不缓存整条流。
    //   - peek 不推进 cursor；next 优先消费缓冲区，否则推进 cursor。
    //   - 不改动 tokenize() / scanToken() 的既有行为，纯增量新增。

    // 返回下一个将被 nextToken() 返回的 token，但不推进 cursor。
    // 若缓冲区为空，则从 tokens[cursor] 预取一个存入缓冲区；
    // 已到流尾时返回一个默认构造的（kind==END）token。
    const Token& peekNextToken() {
        if (hasLookahead) return lookahead;
        if (cursor >= tokens.size()) {
            lookahead = Token();          // 默认 kind == END
        } else {
            lookahead = tokens[cursor];
        }
        hasLookahead = true;
        return lookahead;
    }

    // 消费并返回下一个 token。若之前 peek 过（缓冲区有效），返回并清空
    // 缓冲区，cursor 不推进 —— 保证「先 peek 再 next」拿到的是同一个 token。
    // 未 peek 时按 cursor 顺序返回 tokens[cursor++]。
    Token nextToken() {
        if (hasLookahead) {
            hasLookahead = false;
            return lookahead;
        }
        if (cursor < tokens.size()) return tokens[cursor++];
        return Token();                   // 默认 kind == END
    }

    std::string kindToString(TokenKind kind) const {
        switch (kind) {
            case TokenKind::END: return "END";
            case TokenKind::ERROR: return "ERROR";
            case TokenKind::IDENTIFIER: return "IDENTIFIER";
            case TokenKind::INT: return "INT";
            case TokenKind::FLOAT: return "FLOAT";
            case TokenKind::STRING: return "STRING";
            case TokenKind::PLUS: return "+";
            case TokenKind::MINUS: return "-";
            case TokenKind::STAR: return "*";
            case TokenKind::SLASH: return "/";
            case TokenKind::PERCENT: return "%";
            case TokenKind::EQ: return "==";
            case TokenKind::NE: return "!=";
            case TokenKind::LT: return "<";
            case TokenKind::LE: return "<=";
            case TokenKind::GT: return ">";
            case TokenKind::GE: return ">=";
            case TokenKind::ASSIGN: return "=";
            case TokenKind::PLUS_ASSIGN: return "+=";
            case TokenKind::MINUS_ASSIGN: return "-=";
            case TokenKind::STAR_ASSIGN: return "*=";
            case TokenKind::SLASH_ASSIGN: return "/=";
            case TokenKind::AND: return "&&";
            case TokenKind::OR: return "||";
            case TokenKind::NOT: return "!";
            case TokenKind::LPAREN: return "(";
            case TokenKind::RPAREN: return ")";
            case TokenKind::LBRACE: return "{";
            case TokenKind::RBRACE: return "}";
            case TokenKind::LBRACKET: return "[";
            case TokenKind::RBRACKET: return "]";
            case TokenKind::SEMICOLON: return ";";
            case TokenKind::COMMA: return ",";
            case TokenKind::DOT: return ".";
            case TokenKind::COLON: return ":";
            case TokenKind::QUESTION: return "?";
            case TokenKind::ARROW: return "->";
            case TokenKind::CHAN_RECEIVE: return "<-";
            case TokenKind::IF: return "if";
            case TokenKind::ELSE: return "else";
            case TokenKind::SWITCH: return "switch";
            case TokenKind::CASE: return "case";
            case TokenKind::DEFAULT: return "default";
            case TokenKind::WHILE: return "while";
            case TokenKind::FOR: return "for";
            case TokenKind::FUNC: return "func";
            case TokenKind::RETURN: return "return";
            case TokenKind::VAR: return "var";
            case TokenKind::CONST: return "const";
            case TokenKind::TRUE: return "true";
            case TokenKind::FALSE: return "false";
            case TokenKind::NIL: return "nil";
            case TokenKind::PRINT: return "print";
            case TokenKind::INPUT: return "input";
            case TokenKind::READ: return "read";
            case TokenKind::WRITE: return "write";
            case TokenKind::CLEAR: return "clear";
            case TokenKind::PROMPT: return "prompt";
            case TokenKind::TRY: return "try";
            case TokenKind::CATCH: return "catch";
            case TokenKind::LOG: return "log";
            case TokenKind::BREAK: return "break";
            case TokenKind::CONTINUE: return "continue";
            case TokenKind::CLASS: return "class";
            case TokenKind::IMPORT: return "import";
            case TokenKind::EXPORT: return "export";
            // ↓ 下面这批此前**漏了**，全部落到 default，于是错误信息里
            //   打出 "UNKNOWN" —— 用户看到的是词法器的内部枚举名，
            //   而且完全无从判断自己写了什么。实测触发例：
            //       if := 3   ->  错误 [2:8]: 期望表达式（遇到 'UNKNOWN'）
            //   （`:=` 是 COLON_ASSIGN，未覆盖）
            //   补全的标准：凡 nextToken() 会产出的 kind，这里都必须有 case。
            //   新增 kind 时请一并补。
            case TokenKind::STRUCT: return "struct";
            case TokenKind::INTERFACE: return "interface";
            case TokenKind::DEFER: return "defer";
            case TokenKind::GO: return "go";
            case TokenKind::CHAN: return "chan";
            case TokenKind::SELECT: return "select";
            case TokenKind::RANGE: return "range";
            case TokenKind::TYPE: return "type";
            case TokenKind::COLON_ASSIGN: return ":=";
            case TokenKind::PLUS_PLUS: return "++";
            case TokenKind::MINUS_MINUS: return "--";
            case TokenKind::AMPERSAND: return "&";
            case TokenKind::PIPE: return "|";
            case TokenKind::PIPE_GT: return "|>";
            case TokenKind::COMMENT_LINE: return "//";
            case TokenKind::COMMENT_BLOCK: return "/*";
            // STAR_REF / CARET / TILDE / LSHIFT / RSHIFT / AMP_CARET 在枚举里
            // 声明了，但 nextToken() 从不产出（词法器只处理到 '?'），错误信息里
            // 不可能出现它们，所以不在这里硬编造拼写。
            //
            // default **不能**再返回 "UNKNOWN"：那是个看起来像 token 的假名字，
            // 用户会以为是自己写的东西。改成明说「未覆盖」并带上 kind 数值 ——
            // 它一旦出现在输出里，就说明有人加了新 kind 却忘了补这里，
            // 数值让那处缺口可以直接定位。
            default:
                return "<未覆盖的 token kind " + std::to_string((int)kind) + ">";
        }
    }

    // 把 ERROR token 翻译成一句人能看懂的诊断。
    //
    // 为什么放在这里、而不是各前端各写一份
    // ------------------------------------
    // 词法器有三处会产出 ERROR token，而它们的 text 含义**完全不同**：
    //   1. 字符串扫到文件尾还没闭合（nextToken 的 State::STRING）
    //      → text 是从引号到 EOF 的**全部内容**，可能横跨几十行。
    //   2. 块注释 /* 扫到文件尾没闭合（State::COMMENT_BLOCK）
    //      → text 被置成 "/*"。
    //   3. 真正的单个非法字符（词法表里没有的符号）
    //      → text 就是那一个字符。
    //
    // 早期各前端都写成 `reportError("Lexical error: 非法字符 '" + text + "'")`，
    // 于是第 1 种情况下会把**整个文件剩余部分**当成非法字符打出来。实测
    // `print("abc)` 会输出 3 行源码，用户完全看不出该补一个引号。
    //
    // 判据只用「text 里有没有换行」：能吞掉多行的只可能是前两种，
    // 真正的单个字符不可能带换行。这是纯展示层判断，不改变词法器语义。
    //
    // 单一实现、多个调用点：全仓有 4 处会检查 ERROR token
    //（Interpreter.hpp 的模块加载 / 主源码 / dumpAST，NativeBackend.hpp 的
    // 模块加载），外加 1 处**曾经完全没检查**（NativeBackend::generate 的主
    // 源码入口，见该处注释）。它们必须给出同一句话，否则两个后端对同一段
    // 源码会各说各话 —— 那比文案难看严重得多。
    static std::string describeErrorToken(const Token& t) {
        const std::string& s = t.text;
        if (s.size() >= 2 && s[0] == '/' && s[1] == '*') {
            return "块注释没有闭合：从 /* 到文件末尾都没遇到配对的 */。"
                   "请补上 */";
        }
        bool multiline = s.find('\n') != std::string::npos ||
                         s.find('\r') != std::string::npos;
        if (multiline) {
            int lines = 1;
            for (char c : s) if (c == '\n') ++lines;
            // 只回显开头一小段。整段灌进来只会淹没真正的出错行。
            std::string head = s.substr(0, 40);
            for (char& c : head)
                if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            return "字符串没有闭合：引号之后一直到文件末尾都没找到配对的引号，"
                   "词法器把后面 " + std::to_string(lines) +
                   " 行都当成了字符串内容。请给这个字符串补上收尾的引号"
                   "（开头内容：\"" + head + "...\"）";
        }
        return "无法识别的字符 '" + s +
               "'。检查是否误用了全角标点（例如 ，；）、中文引号，"
               "或拷贝代码时混进了不可见字符";
    }
};

#endif
