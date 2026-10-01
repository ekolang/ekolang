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
    CHAN_RECEIVE,
    QUESTION,

    IF,
    ELSE,
    SWITCH,
    CASE,
    DEFAULT,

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
    CARET,          // ^
    TILDE,          // ~
    LSHIFT,         // <<
    RSHIFT,         // >>
    AMP_CARET,      // &^ 位清除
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
        "print","input","read","write","clear","prompt","try","catch","log",
        // Go 风格关键字
        "struct","interface","defer","go","chan","select","range","type"
    };
    for (const char* w : words) {
        TokenKind k = kindForWord(w);
        if (k != TokenKind::IDENTIFIER) { c.keywordKinds[w] = k; c.keywordWords.insert(w); }
    }
    const char* ops[] = {"=","==","+","-","*","/","%",">","<",">=","<=","!=","&&","||","!","->","?"};
    for (const char* o : ops) c.operators.insert(o);
    const char* dels[] = {"(",")","{","}","[","]",";",",",".",":"};
    for (const char* d : dels) c.delimiters.insert(d);
}

} // namespace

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

    bool isAlpha(char c) const {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    }

    bool isDigit(char c) const {
        return c >= '0' && c <= '9';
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
        while (isWhitespace(peek())) advance();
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
        // stoll 失败（溢出等）时退回浮点解析，此时类型已经标成 INT，
        // 靠 current_ival 的 double 近似值兜底。
        try {
            current_ival = std::stoll(current_text);
            return static_cast<double>(current_ival);
        }
        catch (...) {
            try {
                double d = std::stod(current_text);
                current_ival = static_cast<int64_t>(d);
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
                else { kind = TokenKind::PIPE; sym = "|"; }
                break;
            case '(':
                kind = TokenKind::LPAREN; sym = "(";
                break;
            case ')':
                kind = TokenKind::RPAREN; sym = ")";
                break;
            case '{':
                kind = TokenKind::LBRACE; sym = "{";
                break;
            case '}':
                kind = TokenKind::RBRACE; sym = "}";
                break;
            case '[':
                kind = TokenKind::LBRACKET; sym = "[";
                break;
            case ']':
                kind = TokenKind::RBRACKET; sym = "]";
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
            kind == TokenKind::PIPE || kind == TokenKind::CARET ||
            kind == TokenKind::TILDE || kind == TokenKind::LSHIFT ||
            kind == TokenKind::RSHIFT || kind == TokenKind::AMP_CARET ||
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
                    } else if (c == '/' && peekNext() == '/') {
                        state = State::COMMENT_LINE;
                        advance(); advance();
                    } else if (c == '/' && peekNext() == '*') {
                        state = State::COMMENT_BLOCK;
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
                        case '\\': current_text += '\\'; break;
                        case '"': current_text += '"'; break;
                        case '\'': current_text += '\''; break;
                        default: current_text += c; break;
                    }
                    advance();
                    state = State::STRING;
                    break;

                case State::COMMENT_LINE:
                    if (c == '\n' || c == '\0') {
                        state = State::DONE;
                    } else {
                        advance();
                    }
                    break;

                case State::COMMENT_BLOCK:
                    if (c == '*' && peekNext() == '/') {
                        advance(); advance();
                        state = State::DONE;
                    } else if (c == '\0') {
                        current_text = "/*";
                        addToken(TokenKind::ERROR);
                        state = State::ERROR;
                    } else {
                        advance();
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
              current_number(0), current_ival(0), token_line(0), token_column(0), isHex(false) {}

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

        return tokens;
    }

    const std::vector<Token>& getTokens() const { return tokens; }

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
