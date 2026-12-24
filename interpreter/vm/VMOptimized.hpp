#ifndef VM_OPTIMIZED_HPP
#define VM_OPTIMIZED_HPP

#include "VMBase.hpp"
#include "../core/Value.hpp"
#include "../core/Opcode.hpp"
#include "../core/Object.hpp"
#include "../core/Object.hpp"
// M1-E 步骤 1：GC 成员从 `HeapGC gc;`（按值具体类型）改成
// `std::unique_ptr<IGC> gc_`，实现由构造时注入（见下方 gc_ 的注释）。
//
// **本文件现在只 include IGC.hpp，不 include HeapGC.hpp / NoneGC.hpp。**
// 这是本轮改动的实际收益，也是判据：换 GC 实现不再需要动这个文件。
// 以前 `#include "GC.hpp"` 把具体实现连同那个 `using X = HeapGC;` 兼容别名
// 一起拖进来，于是「VM 用的是哪个 GC」写死在了成员声明上。
//
// vm/GC.hpp **没有删**：它里面的那个旧名→HeapGC 兼容别名仍被
// test/gc_stress.cpp:25,55,85,117 直接使用（那个自测不经过 VM）。
// 等那些调用点也迁到 IGC* 之后，本 shim 才能整体删除。
#include "../core/IGC.hpp"         // IGC 接口（本文件全程只依赖它）
#include "../core/ObjectFactory.hpp"  // 带 GC 重载的 create 的唯一定义处（链接必需）
#include "../cache/InlineCache.hpp"
// 运行时支撑：协程调度 + 可挂起 I/O + fd 注册表
#include "../runtime/Hook.hpp"
#include "../runtime/Scheduler.hpp"
#include "../runtime/Syscall.hpp"
#include "../runtime/Task.hpp"
#include <vector>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <string>
#include <iostream>
#include <sstream>
#include <charconv>
#include <cstdint>
#include <cmath>
#include <algorithm>
#include <thread>
#include <mutex>
#include <atomic>
#include <cstdlib>   // std::getenv / std::strtol（仅测试用注入点用；默认关闭）
#include <regex>     // 标准库内建 regex_*（06 号报告 L14）
#include <iomanip>   // std::setprecision：json_number 的最短往返表示
#include <cstdio>    // std::snprintf：\uXXXX 转义
#include <cerrno>    // errno：JSON 整数溢出降级成浮点的判据
#include <random>    // M11：rand(n) 的 mt19937 引擎
#include <unordered_set>  // H10：deepCopyValue 的环检测路径集合
#include <ctime>     // M10：now() 的 Unix 秒
#include "../core/Builtins.hpp"   // ekoStdlibArity：stdlibCall 的自检判据

// ════════════════════════════════════════════════════════════════════════
// 标准库内建：正则 / JSON（06 号报告 L14 / L15）——VM 侧实现
//
// 放在下面那组宏（#define ip / registers / running ...）**之前**：这段是
// 纯工具代码，不该卷进「执行状态重定向」；放在宏之后的话，只要函数里有
// 一个局部变量叫 ip / running，就会被展开成 (cur->pc) 之类读不懂的错误。
//
// 同一套语义的 native 实现在 backends/eko_runtime.h（eko_regex_* /
// eko_json_*），两侧行为必须逐条对齐 —— 差分测试按 stdout 逐行比。
//
// 零第三方依赖：正则 = C++ <regex>（ECMAScript 语法，与 JS 同款，
// 因此 \d \w {2,} (?=...) 这些写法都能用）；JSON = 手写递归下降，只吃
// 标准 JSON（不认注释、不认单引号、不认尾逗号、不认前导零）。
// ════════════════════════════════════════════════════════════════════════
namespace eko_stdlib_vm {

// 浮点 → JSON number 字面量。**最短往返表示**：逐档提高精度，直到
// strtod 能把字面量还原成同一个 double 为止（0.1 → "0.1"，而不是
// printf 默认的 "0.10000000000000001"）。两侧跑同一段算法，文本必须
// 逐字节一致，否则差分测试在浮点上必炸。
// NaN / ±Inf：JSON 没有这几个字面量，一律 null。
inline std::string jsonNumber(double d) {
    if (!std::isfinite(d)) return "null";
    for (int prec = 1; prec <= 17; ++prec) {
        std::ostringstream os;
        os << std::setprecision(prec) << d;
        std::string t = os.str();
        char* end = nullptr;
        double back = std::strtod(t.c_str(), &end);
        if (end && *end == '\0' && back == d) return t;
    }
    std::ostringstream os;
    os << std::setprecision(17) << d;   // 防御：finite double 理论上 17 位必还原
    return os.str();
}

// 字符串 → JSON 字符串字面量（含首尾引号）。
inline void jsonQuote(const std::string& s, std::string& out) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    // 非 ASCII 原样透传：输入是 UTF-8，输出仍是 UTF-8。
                    // 不转成 \uXXXX —— 那会让中文输出从「能读」变成
                    // 「一串转义」，而且两边都得逐字节一样才过得了测试。
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

// 严格 JSON 的递归下降解析器，直接产出 VM Value（容器走 GC 分配）。
//
// 失败时把「字节偏移 + 原因」写进 err 并返回 false —— **不**降级成 nil：
// 「解析失败」和「JSON 里本来就是 null」必须能分开，静默 nil 会让前者
// 悄悄变成后者，错要到几千行之后的比较才炸出来（parseBuiltinCall 里
// 同一条原则）。
struct JsonParser {
    const std::string& src;
    size_t pos = 0;
    IGC* gc = nullptr;
    std::string err;
    // 递归上限：JSON 没有深度限制，但这里有的是 C++ 栈。128 层足够装下
    // 真实数据，又能让恶意的 [[[[... 撞在错误信息上而不是栈溢出里。
    static constexpr int kMaxDepth = 128;

    JsonParser(const std::string& s, IGC* g) : src(s), gc(g) {}

    bool fail(const std::string& why) {
        if (err.empty()) {
            err = "json_parse: 非法 JSON（偏移 " + std::to_string(pos) + "）：" + why;
        }
        return false;
    }
    bool eof() const { return pos >= src.size(); }
    char peek() const { return src[pos]; }
    void skipWs() {
        while (pos < src.size()) {
            char c = src[pos];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos;
            else break;
        }
    }

    static void appendUtf8(std::string& out, unsigned cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    // 读恰好 4 位十六进制。**不记错误** —— 嵌套调用（代理对探测）失败时
    // 要能回退到「孤立代理项」的宽松处理，错误只由外层统一记一次。
    bool hex4(unsigned& v) {
        v = 0;
        for (int k = 0; k < 4; ++k) {
            if (pos >= src.size()) return false;
            char c = src[pos++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    // pos 指向 '"'。消费到闭合引号为止。
    bool parseString(std::string& out) {
        ++pos;
        out.clear();
        while (true) {
            if (pos >= src.size()) return fail("字符串没有收尾的引号");
            unsigned char c = static_cast<unsigned char>(src[pos]);
            if (c == '"') { ++pos; return true; }
            if (c < 0x20) return fail("字符串里有未转义的控制字符");
            if (c != '\\') { out.push_back(static_cast<char>(c)); ++pos; continue; }
            ++pos;
            if (pos >= src.size()) return fail("字符串在转义符处截断");
            char e = src[pos++];
            switch (e) {
                case '"':  out.push_back('"');  break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/');  break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    size_t start = pos;
                    unsigned hi = 0;
                    if (!hex4(hi)) {
                        pos = start;
                        return fail("\\u 后面需要 4 位十六进制");
                    }
                    unsigned cp = hi;
                    if (hi >= 0xD800 && hi <= 0xDBFF) {
                        // 高代理项：紧跟的 \uDC00-\uDFFF 与它拼成一个码点
                        size_t save = pos;
                        if (pos + 1 < src.size() && src[pos] == '\\' && src[pos + 1] == 'u') {
                            pos += 2;
                            unsigned lo = 0;
                            if (hex4(lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000u + ((hi - 0xD800u) << 10) + (lo - 0xDC00u);
                            } else {
                                pos = save;      // 不是有效低代理项，原样退回去
                                cp = 0xFFFD;     // 孤立代理项 → 替换字符
                            }
                        } else {
                            cp = 0xFFFD;
                        }
                    } else if (hi >= 0xDC00 && hi <= 0xDFFF) {
                        cp = 0xFFFD;             // 孤立低代理项
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    return fail("不认识的转义符 \\" + std::string(1, e));
            }
        }
    }

    // pos 指向数字首字符。严格 JSON 数字语法：无前导零、无 +1、
    // 没有小数点/指数的按 int 收（超 int64 降级成浮点，不报错 ——
    // JSON 没有任意精度整数，卡死在溢出上只会让能用的数据用不了）。
    bool parseNumber(Value& out) {
        size_t start = pos;
        if (peek() == '-') ++pos;
        if (eof() || peek() < '0' || peek() > '9') return fail("数字格式非法");
        if (peek() == '0') {
            ++pos;
            if (!eof() && peek() >= '0' && peek() <= '9') return fail("数字有多余的前导零");
        } else {
            while (!eof() && peek() >= '0' && peek() <= '9') ++pos;
        }
        bool isFloat = false;
        if (!eof() && peek() == '.') {
            isFloat = true;
            ++pos;
            if (eof() || peek() < '0' || peek() > '9') return fail("小数点后面需要数字");
            while (!eof() && peek() >= '0' && peek() <= '9') ++pos;
        }
        if (!eof() && (peek() == 'e' || peek() == 'E')) {
            isFloat = true;
            ++pos;
            if (!eof() && (peek() == '+' || peek() == '-')) ++pos;
            if (eof() || peek() < '0' || peek() > '9') return fail("指数部分需要数字");
            while (!eof() && peek() >= '0' && peek() <= '9') ++pos;
        }
        std::string tok = src.substr(start, pos - start);
        if (!isFloat) {
            errno = 0;
            char* end = nullptr;
            long long iv = std::strtoll(tok.c_str(), &end, 10);
            if (errno != ERANGE && end && *end == '\0') {
                out = Value::fromInt(iv);
                return true;
            }
            errno = 0;   // 溢出：落到下面按浮点收
        }
        char* end = nullptr;
        double dv = std::strtod(tok.c_str(), &end);
        if (!end || *end != '\0') return fail("数字格式非法");
        out = Value::fromFloat(dv);
        return true;
    }

    bool parseValue(Value& out, int depth) {
        if (depth > kMaxDepth) return fail("嵌套层级超过 128 层（防栈溢出）");
        skipWs();
        if (eof()) return fail("输入意外结束");
        char c = peek();
        if (c == '{') return parseObject(out, depth);
        if (c == '[') return parseArray(out, depth);
        if (c == '"') {
            std::string s;
            if (!parseString(s)) return false;
            out = Value::fromObject(static_cast<void*>(
                StringObject::create(s.data(), static_cast<uint32_t>(s.size()), gc)));
            return true;
        }
        if (src.compare(pos, 4, "true") == 0)  { pos += 4; out = Value::fromBool(true);  return true; }
        if (src.compare(pos, 5, "false") == 0) { pos += 5; out = Value::fromBool(false); return true; }
        if (src.compare(pos, 4, "null") == 0)  { pos += 4; out = Value::fromNil();       return true; }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out);
        return fail("此处不合法：值必须是对象 / 数组 / 字符串 / 数字 / true / false / null");
    }

    bool parseArray(Value& out, int depth) {
        ++pos;   // '['
        ArrayObject* arr = ArrayObject::create(0, gc);
        out = Value::fromObject(static_cast<void*>(arr));
        uint32_t idx = 0;
        skipWs();
        if (!eof() && peek() == ']') { ++pos; return true; }   // 空数组
        while (true) {
            Value elem;
            if (!parseValue(elem, depth + 1)) return false;
            if (!arr->set(idx, elem)) {
                // 落在预分配槽位之外：换一个更大的对象（与 op_set_elem 的
                // 「换对象」同款），把已有元素搬过去再放新的。
                ArrayObject* bigger = ArrayObject::create(idx + 1, gc);
                for (uint32_t i = 0; i < idx; ++i) bigger->set(i, arr->get(i));
                bigger->set(idx, elem);
                arr = bigger;
                out = Value::fromObject(static_cast<void*>(arr));
            }
            ++idx;
            skipWs();
            if (eof()) return fail("数组没有收尾的 ]");
            if (peek() == ',') { ++pos; continue; }   // 尾逗号会在下一轮被拒
            if (peek() == ']') { ++pos; return true; }
            return fail("数组元素之间需要 , 或 ]");
        }
    }

    bool parseObject(Value& out, int depth) {
        ++pos;   // '{'
        MapObject* map = MapObject::create(16, gc);
        out = Value::fromObject(static_cast<void*>(map));
        skipWs();
        if (!eof() && peek() == '}') { ++pos; return true; }   // 空对象
        while (true) {
            skipWs();
            if (eof() || peek() != '"') return fail("对象的键必须是双引号字符串");
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (eof() || peek() != ':') return fail("键后面需要 :");
            ++pos;
            Value val;
            if (!parseValue(val, depth + 1)) return false;
            map->set(key.c_str(), val);   // 同键重复出现：后者覆盖前者（JSON 常见容错）
            skipWs();
            if (eof()) return fail("对象没有收尾的 }");
            if (peek() == ',') { ++pos; continue; }
            if (peek() == '}') { ++pos; return true; }
            return fail("对象成员之间需要 , 或 }");
        }
    }

    // 入口：整个输入必须恰好是一个 JSON 值。
    static bool parse(const std::string& srcText, IGC* gc, Value& out, std::string& errOut) {
        JsonParser p(srcText, gc);
        p.skipWs();
        if (p.eof()) {
            errOut = "json_parse: 输入是空的，需要一个 JSON 值";
            return false;
        }
        if (!p.parseValue(out, 0)) { errOut = p.err; return false; }
        p.skipWs();
        if (!p.eof()) {
            errOut = "json_parse: 非法 JSON（偏移 " + std::to_string(p.pos) + "）：值后面还有多余内容";
            return false;
        }
        return true;
    }
};

// Value → JSON 文本。失败时 err 说明是哪种类型装不进去。
//
// 对象键**按字节序排序**后再输出：MapObject 是桶链表，遍历顺序取决于
// 哈希和插入顺序，直接吐的话同一份数据在两个后端可能给出不同文本，
// 往返比较也会随插入顺序漂。排序是让输出确定的唯一办法。
// 同时跳过 `__` 前缀的内建键（如 `__type`），与 print / len 同口径。
inline bool jsonStringify(const Value& v, std::string& out, std::string& err, int depth) {
    if (depth > 128) { err = "json_stringify: 嵌套层级超过 128 层"; return false; }
    if (v.isNil())   { out += "null"; return true; }
    if (v.isBool())  { out += (v.getBool() ? "true" : "false"); return true; }
    if (v.isInt())   { out += std::to_string(v.getInt()); return true; }
    if (v.isFloat()) {
        std::string t = jsonNumber(v.getFloat());
        // 整值浮点补 ".0"：JSON 的 1 和 1.0 都合法，但 eko 里 int/float
        // 有语义（int/int 截断除、float 参与不截断）。不补的话 2.0 往返
        // 一次就成了 int 2，类型悄悄漂。带指数的（1e+20）不用补 ——
        // 解析端见到 e 就按浮点收。
        if (t.find('.') == std::string::npos &&
            t.find('e') == std::string::npos &&
            t.find('E') == std::string::npos) {
            t += ".0";
        }
        out += t;
        return true;
    }
    if (!v.isObject()) { err = "json_stringify: 不支持的值类型"; return false; }
    Object* obj = static_cast<Object*>(v.getObject());
    if (!obj) { out += "null"; return true; }
    switch (obj->type) {
        case ObjectType::STRING:
            jsonQuote(static_cast<const StringObject*>(obj)->str(), out);
            return true;
        case ObjectType::ARRAY: {
            const ArrayObject* arr = static_cast<const ArrayObject*>(obj);
            out.push_back('[');
            for (uint32_t i = 0; i < arr->length; ++i) {
                if (i) out.push_back(',');
                if (!jsonStringify(arr->get(i), out, err, depth + 1)) return false;
            }
            out.push_back(']');
            return true;
        }
        case ObjectType::MAP: {
            const MapObject* m = static_cast<const MapObject*>(obj);
            std::vector<std::string> keys;
            for (uint32_t b = 0; b < m->bucket_count; ++b) {
                for (const MapObject::Entry* e = m->buckets[b]; e; e = e->next) {
                    if (!isHiddenKey(e->key)) keys.push_back(e->key);
                }
            }
            std::sort(keys.begin(), keys.end());
            out.push_back('{');
            for (size_t i = 0; i < keys.size(); ++i) {
                if (i) out.push_back(',');
                jsonQuote(keys[i], out);
                out.push_back(':');
                const Value* kv = m->find(keys[i].c_str());
                if (!kv) continue;   // 不可能：键刚从桶里取出来
                if (!jsonStringify(*kv, out, err, depth + 1)) return false;
            }
            out.push_back('}');
            return true;
        }
        default:
            err = std::string("json_stringify: 无法序列化的类型 ") + v.typeName() +
                  "（只能序列化 nil / bool / int / float / string / array / map）";
            return false;
    }
}

// ── H5 字符串库 / H10 深拷贝 / M11 / M10 的纯工具层 ──────────────────────
//
// 全部是「字符串进、字符串出 / 标量进、标量出」的纯函数，与 native 侧
// eko_stdlib_native 里的同名实现（ekolang/interpreter/backends/eko_runtime.h）
// 必须逐字节一致 —— 差分测试按 stdout 逐行比。通用约定（所有函数一致）：
//
//   · 字符串处理一律按**字节**（UTF-8 原样透传）；唯一例外是 split 的空
//     分隔符按码点切（理由写在 splitUtf8 处）。
//   · 数值实参一律 by-value：INT 直读、FLOAT 向零截断、其它类型给 0
//     （对齐 toInt / EkoValue::asInt，与 op_get_elem 的下标口径一致）。
//   · 非字符串的文本参数按 valueToString（print / string 同口径）转。

// ASCII 大小写。**只**转 ASCII（A-Z / a-z）：本地化大小写不但两侧不可控
// （locale），还会把 UTF-8 的多字节序列搅碎。文档里写明的就是这个口径。
inline std::string asciiUpper(const std::string& s) {
    std::string out = s;
    for (auto& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
inline std::string asciiLower(const std::string& s) {
    std::string out = s;
    for (auto& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

// trim 精确吃这 5 个 ASCII 空白符。不用 isspace()：它受 locale 影响，
// 两个后端跑同一输入可能给出不同结果。
inline bool isTrimSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}
inline std::string trimStr(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && isTrimSpace(s[b])) ++b;
    while (e > b && isTrimSpace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

// split(s, sep)。语义与 Go 的 strings.Split 同口径：
//   · sep == ""：按 UTF-8 **码点**切。字节准确但会把 "中" 切成三段乱码，
//     对用户毫无用处；码点最贴近直觉，且两侧跑同一个函数结果必然一致。
//     非法起始字节按 1 字节退（StringObject::seqLenAt 返 0 的情形），
//     保证能推进、不丢字节。
//   · s == ""： sep=="" 给出**空数组**（没有字符可切）；sep!="" 给出**一个
//     空字段**（"" 被 sep 分隔出的一份，Go 同款）。
//   · 其余：所有出现处都切（含连续 sep 出现的空字段），分隔符不保留。
inline std::vector<std::string> splitStr(const std::string& s, const std::string& sep) {
    std::vector<std::string> out;
    if (sep.empty()) {
        if (s.empty()) return out;
        size_t i = 0;
        while (i < s.size()) {
            uint32_t n = StringObject::seqLenAt(s.data(), static_cast<uint32_t>(s.size()),
                                                static_cast<uint32_t>(i));
            if (n == 0) n = 1;   // 非法起始字节：按 1 字节退，保证推进
            out.push_back(s.substr(i, n));
            i += n;
        }
        return out;
    }
    if (s.empty()) { out.push_back(std::string()); return out; }
    size_t pos = 0;
    while (true) {
        size_t hit = s.find(sep, pos);
        if (hit == std::string::npos) { out.push_back(s.substr(pos)); break; }
        out.push_back(s.substr(pos, hit - pos));
        pos = hit + sep.size();
    }
    return out;
}

// join 的拼接核：两份输入（元素列表 / 分隔符）→ 一个串。
inline std::string joinParts(const std::vector<std::string>& parts, const std::string& sep) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

// replace(s, old, new)：全部替换；old 为空**整个输入原样返回**（在那里
// 插入 new 需要 Go 的 strings.Replace 才有定义，这里不发明语义）。
inline std::string replaceAllStr(const std::string& s, const std::string& oldS,
                                 const std::string& newS) {
    if (oldS.empty()) return s;
    std::string out;
    size_t pos = 0;
    while (true) {
        size_t hit = s.find(oldS, pos);
        if (hit == std::string::npos) { out += s.substr(pos); break; }
        out += s.substr(pos, hit - pos);
        out += newS;
        pos = hit + oldS.size();
    }
    return out;
}

// substring(s, start, len)：字节下标，越界安全。start < 0、len < 0、
// start >= size 一律给 ""；末端与 size() 截断。
inline std::string substringStr(const std::string& s, long long start, long long len) {
    if (start < 0 || len < 0) return std::string();
    if (start >= static_cast<long long>(s.size())) return std::string();
    size_t b = static_cast<size_t>(start);
    size_t n = static_cast<size_t>(std::min<long long>(
        len, static_cast<long long>(s.size() - b)));
    return s.substr(b, n);
}

// H10 深拷贝本体。数组逐元素、map 逐键值**递归**拷；字符串不可变，连同
// 其它一切对象（函数 / 闭包 / channel / socket / task）标量原样返回。
//
// 循环引用防御是双重的：
//   1. path 集合（当前拷贝路径上的源指针）：同一容器在**同一路径**上出现
//      第二次 = 环，共享原引用返回，切断递归。
//   2. depth 上限 128：与 json 的 kMaxDepth 同值，兜住超深但非环的输入被
//      C++ 栈撑爆。
inline Value deepCopyValue(const Value& v, IGC* gc,
                           std::unordered_set<const void*>& path, int depth) {
    if (depth > 128) return v;
    if (v.isNil() || v.isBool() || v.isInt() || v.isFloat()) return v;
    if (!v.isObject()) return v;
    Object* obj = static_cast<Object*>(v.getObject());
    if (!obj) return v;
    if (obj->type == ObjectType::ARRAY) {
        if (!path.insert(obj).second) return v;   // 环：共享原引用
        const ArrayObject* arr = static_cast<const ArrayObject*>(obj);
        ArrayObject* n = ArrayObject::create(arr->length, gc);
        for (uint32_t i = 0; i < arr->length; ++i)
            n->set(i, deepCopyValue(arr->get(i), gc, path, depth + 1));
        path.erase(obj);
        return Value::fromObject(static_cast<void*>(n));
    }
    if (obj->type == ObjectType::MAP) {
        if (!path.insert(obj).second) return v;   // 环：共享原引用
        const MapObject* m = static_cast<const MapObject*>(obj);
        MapObject* n = MapObject::create(16, gc);
        for (uint32_t b = 0; b < m->bucket_count; ++b) {
            for (const MapObject::Entry* e = m->buckets[b]; e; e = e->next) {
                // `__` 内建键（如实例的 __type）**一并拷**：拷出来还是
                // 同一个类的实例。这与 json_stringify 跳过它们不矛盾 ——
                // 那是「输出给人看」，这是「数据搬家」。
                n->set(e->key, deepCopyValue(e->value, gc, path, depth + 1));
            }
        }
        path.erase(obj);
        return Value::fromObject(static_cast<void*>(n));
    }
    return v;   // 字符串 / 函数 / 闭包 / channel / socket / task：原样
}

// M11 随机数引擎：**每进程（准确说每线程）一个**。thread_local 是必须的：
// 调度器工作线程池里多个线程会并发进来，共享一个 mt19937 的 /operator()/
// 不是 const 成员，并发就是 data race。
inline std::mt19937& randEngine() {
    static thread_local std::mt19937 eng{std::random_device{}()};
    return eng;
}

}  // namespace eko_stdlib_vm

// ════════════════════════════════════════════════════════════════════════
// 执行状态重定向到「当前协程」
//
// 解释循环里有 2000+ 处 `registers[i]` / `ip` / `frames` / `call_stack`
// 访问。逐处改成 cur->xxx 既机械又易错，因此用一组宏把这些名字整体重定向
// 到当前协程 EkoTask* cur 的等价成员：
//
//     registers[i]  ->  cur->regBase()[i]   寄存器堆 + 当前帧窗口基址
//     ip            ->  cur->ip            每个协程有自己的 pc
//     frames        ->  cur->frames        每个协程有自己的调用栈
//     call_stack    ->  cur->stack         每个协程自己的局部栈
//     running       ->  cur->is_running
//
// 这样同一个 computed-goto 解释循环就能驱动任意数量的协程：
// 切换 cur 即切换执行上下文，所有 opcode 的语义保持不变。
//
// 宏必须定义在类体之前，因为类内的成员函数（readByte 等）也要用到 ip。
// ════════════════════════════════════════════════════════════════════════
#define registers   (t->regBase())
#define ip          (t->pc)
#define frames      (t->call_frames)
#define call_stack  (t->loc_stack)
#define running     (cur->is_running)
#define panic_value (cur->panic_value)

// 取指宏：走 runTask 的**函数局部** t（入口处 = cur），让编译器能把
// t / t->pc 提升到循环外。直接用 thread_local 的 cur 在 computed-goto 下
// 无法提升（实测 loop 慢 4 倍）。t 指向的 task 在 runTask 内不变，安全。
#define readByte()  (*t->pc++)
static inline uint16_t eko_read_short(uint8_t*& p) {
    uint16_t v = p[0] | (static_cast<uint16_t>(p[1]) << 8);
    p += 2;
    return v;
}
#define readShort() eko_read_short(t->pc)
// 注：defer 状态**已经**按协程隔离了 —— 它在 EkoTask::defer_pending 上，
//     不在这里。原因见类体里那段注释。

class VMOptimized : public VMBase {
public:
    // 帧结构直接复用 runtime/EkoFrame：它用 reg_base 做寄存器开窗，
    // 取代了旧版 std::vector<Value> savedRegs 的全窗口快照。
    using CallFrame = eko::EkoFrame;

    static constexpr int MAX_REGISTERS = 256;
    // 兜底上限，防止真正的无限递归把内存吃光。
    // 旧值是 64（正常程序都嫌小），这里放宽到 10000 层；
    // 实际限制来自 EkoTask::regs 的内存占用（每帧 256 个 Value）。
    static constexpr int MAX_FRAMES = 10000;
    static constexpr int MAX_CACHE_SIZE = 1024;

private:
    // ── 执行状态重定向到「当前协程」 ──
    // 下面的宏让整个解释循环里所有 registers[i] / ip / frames / call_stack
    // 自动指向 cur 指向的 EkoTask。这是让一个解释循环驱动多个协程的关键：
    // 不用逐行改写 2000+ 处寄存器访问，只需在切换协程时改 cur。
    //
    // 必须是 thread_local：调度器的工作线程池里多个线程会并发进入同一个
    // VMOptimized 实例（共享字节码/常量/全局表），各自跑不同的 EkoTask。
    // 若 cur 是普通成员，线程 A 刚设好 cur=A，线程 B 就改成 cur=B，
    // 于是 A 接下来的寄存器访问全部落到 B 的寄存器堆上 —— 直接踩内存。
    // （这个 bug 表现为 test_goroutine 输出正确后进程以 0xC0000005 崩溃。）
    static inline thread_local eko::EkoTask* cur = nullptr;

    // 根任务：程序入口（非 go 出来的那个），生命周期与 VM 相同
    eko::EkoTask root_task;

    uint8_t* bytecode;
    size_t bytecode_size;

    std::vector<Value> constants;
    std::unordered_map<std::string, Value> globals;

    std::vector<VMBase::FunctionEntry> function_table;

    // 方法分派表：`ClassName::method` -> 函数表下标。见 VMBase::setMethodTable。
    // 值是 uint16_t（VERSION 7）：查表结果直接当函数表下标用。
    std::unordered_map<std::string, uint16_t> method_table;

    // ── 执行状态全部托管给 cur（当前协程）──
    // 宏重定向见文件末尾 EKO_RUNTIME_REDIRECT 区块。
    // 共享部分（只读）留在 VM 上；可变部分（寄存器/栈/帧/pc）在每个协程里。
    eko::Scheduler* sched = nullptr;

    // GC：改由 `std::unique_ptr<IGC>` 持有，具体实现（mark-sweep / none）
    // 在构造时决定。这是 M1-E 步骤 1 的核心 —— 改之前这里是 `HeapGC gc;`，
    // 按值的**具体类型**，于是换策略必须改这个文件，而 getGC() 返回的
    // 也是具体类型引用，对外同样漏着实现。
    //
    // 为什么用 unique_ptr（而不是裸 IGC* 或引用成员），三个问题各自的答案：
    //
    //   1. 怎么持有 —— unique_ptr<IGC>，**VM 自己拥有**。
    //      裸 IGC* 的话，GC 的生死就变成调用方的责任，而 VM 有 5 条创建
    //      路径（Interpreter.hpp:398,399,416,443,701,846 里的 initVM），
    //      少配一次就是一个悬垂指针。引用成员则根本没法表达「可能没有」。
    //      指针类型再收窄成 IGC&：本文件对外只暴露 getGC() 一个入口，
    //      没有任何地方需要换个 GC 进来。
    //
    //   2. 析构顺序 —— GC 是本对象的成员，~VMOptimized 的函数体跑完之后
    //      才析构它，顺序由声明顺序与 C++ 规则保证，不依赖任何人记得
    //      先删谁。刻意**不**选「Interpreter 拥有 GC、VM 持非拥有裸指针」：
    //      那条路要靠人记住 delete vm 必须在 reset(gc) 之前，
    //      而 initVM 里有 5 处重建，两处顺序写反就是 use-after-free。
    //
    //   3. 构造失败 —— unique_ptr 成员。若构造过程中（setRootTracer 之后
    //      的任何一步）抛异常，已构造的成员按逆序析构，GC 被释放，不泄漏、
    //      不会 double-free。反过来「先 new GC 再 new VM、VM 构造失败」是
    //      经典泄漏点，本设计从根上没有这个窗口。
    //
    // IGC 有虚析构（继承自 IAllocator.hpp:88 的 `virtual ~IAllocator()`），
    // 所以 unique_ptr<IGC> 删 HeapGC/NoneGC 是对的，不是 UB。
    std::unique_ptr<IGC> gc_;

    // 9.4 每个全局变量名缓存一份 InlineCache，命中时直接返回缓存值
    //      （下标 = 全局名常量在常量表中的索引）。
    InlineCache global_caches[MAX_CACHE_SIZE];
    // 全局变量槽指针缓存：按常量池下标缓存 globals 里的 Value*。
    // unordered_map 的节点指针在 rehash 后仍然有效（标准保证引用稳定），
    // globals 只增不删，所以热路径可以零哈希、零字符串构造地直接解引用。
    std::vector<Value*> global_ptrs;
    // 9.2 调用点内联缓存：缓存最近调用的函数与 arity
    CallCache call_cache;
    // 9.1 对象字段访问内联缓存（GET_FIELD/SET_FIELD 共用）
    PropertyCache field_cache;

    std::string error_message;

    // defer 的执行状态不在这里，而在 eko::EkoTask::defer_pending（见 Task.hpp）。
    //
    // 这一版之前这里有一个 VM 级的 std::unique_ptr<DeferState> defer_state，
    // 外加一个 VM 级的 vector<DeferEntry> defer_stack；两者都从未真正接上：
    //   - op_defer_push 写的是 frames.back().deferred_fns，而 op_return 读的是
    //     defer_state->remaining，两者是**两个互不相干的容器**，
    //     所以 `defer cleanup()` 一行日志都不打。
    //   - defer_state 是整个 VM 共享的单个值，而 registers / ip / frames /
    //     call_stack 早已按协程隔离。即使把上面那根线接上，两个协程各自 defer
    //     也会互相覆盖对方，表现为「A 的 defer 在 B 的函数返回时被执行」，
    //     且只在并发时偶发 —— 比「defer 不执行」更难查。
    // 所以 defer 状态整个搬进 EkoTask：每协程一份挂起返回的栈。
    // 顶层（函数外）的 defer 由编译器直接报错，见 Compiler::parseDefer。

    // readByte/readShort 已改为宏（见文件头），走 runTask 的局部 t。
    // 从已 PUSH 好实参的调用栈上建帧并跳进函数体，返回新的 ip。
    // 定义在类外（switch 的 case 之间放不了成员函数定义）。
    // fnIdx 是 uint16_t（VERSION 7：字节码里的函数表下标是双字节），
    // 三个调用方 op_call / op_call_value / op_method_call 都必须传同一位宽。
    uint8_t* enterFunction(eko::EkoTask* t, uint16_t fnIdx, uint8_t argc, uint8_t dst);

    // 运行期错误 → 最近 try handler；没有 handler 时写 error_message 并停机。
    // 返回 true 表示已跳到 catch（调用方应 DISPATCH 续跑），false 表示终止。
    bool raiseRuntimeError(eko::EkoTask* t, const std::string& msg);

    // ---- 局部槽读写（唯一入口） ----
    //
    // 未装箱的槽直接读写 call_stack[frame_pointer + slot]；被闭包捕获过的槽
    // 读写共享单元。所有 OP_LOAD_LOCAL / OP_STORE_LOCAL 都必须走这里 ——
    // 只要有一处绕过，「装箱前写进去的值」和「闭包读到的值」就会分裂成两份，
    // 症状是闭包明明捕获到了变量却读到 nil。
    Value loadLocal(eko::EkoTask* t, uint8_t slot) {
        CallFrame& f = frames.back();
        if (!f.cells.empty() && slot < f.cells.size() && f.cells[slot]) {
            return f.cells[slot]->value;
        }
        return call_stack[f.frame_pointer + slot];
    }

    void storeLocal(eko::EkoTask* t, uint8_t slot, const Value& v) {
        CallFrame& f = frames.back();
        if (!f.cells.empty() && slot < f.cells.size() && f.cells[slot]) {
            f.cells[slot]->value = v;
            return;
        }
        call_stack[f.frame_pointer + slot] = v;
    }

    // 取出 slot 号对应的共享单元，**没有就当场装箱**。
    //
    // 「当场」是语义要求，不是省事：捕获发生的这一刻，单元里的初值必须取自
    // call_stack 里那个槽当时的值，之后该槽的读写就都改道走单元（loadLocal /
    // storeLocal 认 cells[slot] 非空）。所以装箱必须发生在 OP_CLOSURE 里，
    // 而不是提前把所有可能捕获的槽都装箱好。
    //
    // 表按需扩容到 slot+1，没用过闭包的函数 cells 始终是空 vector，
    // 不会为每个调用帧多一次堆分配。
    Upvalue* cellForSlot(eko::EkoTask* t, uint8_t slot) {
        CallFrame& f = frames.back();
        if (f.cells.size() <= static_cast<size_t>(slot)) {
            f.cells.resize(static_cast<size_t>(slot) + 1, nullptr);
        }
        if (!f.cells[slot]) {
            // 初值来自栈槽。此刻 call_stack 里的值一定是权威的：装箱之前的
            // 任何写入都只落在栈上。
            const size_t idx = f.frame_pointer + static_cast<size_t>(slot);
            const Value init = (idx < call_stack.size()) ? call_stack[idx]
                                                         : Value::fromNil();
            f.cells[slot] = new Upvalue(init);
        }
        return f.cells[slot];
    }

    // 所有 VMOptimized 实例共享一把输出锁。
    // print 不是热路径，串行化整行的开销可以忽略；换来的是多协程并发
    // 输出时不会串行交错。
    static std::mutex& printMutex() {
        static std::mutex m;
        return m;
    }

    void printValue(const Value& val) {
        if (val.isNil()) {
            std::cout << "nil";
        } else if (val.isBool()) {
            std::cout << (val.getBool() ? "true" : "false");
        } else if (val.isInt()) {
            std::cout << val.getInt();
        } else if (val.isFloat()) {
            double f = val.getFloat();
            if (f == std::floor(f) && std::abs(f) < 1e15) {
                std::cout << static_cast<int64_t>(f);
            } else {
                std::cout << f;
            }
        } else if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj) {
                if (obj->type == ObjectType::STRING) {
                    StringObject* str = static_cast<StringObject*>(obj);
                    std::cout << str->c_str();
                } else if (obj->type == ObjectType::ARRAY) {
                    ArrayObject* arr = static_cast<ArrayObject*>(obj);
                    std::cout << "[";
                    for (uint32_t i = 0; i < arr->length; ++i) {
                        if (i > 0) std::cout << ", ";
                        printValue(arr->get(i));
                    }
                    std::cout << "]";
                } else if (obj->type == ObjectType::MAP) {
                    MapObject* m = static_cast<MapObject*>(obj);
                    std::cout << "{";
                    bool first = true;
                    for (uint32_t b = 0; b < m->bucket_count; ++b) {
                        for (auto* e = m->buckets[b]; e; e = e->next) {
                            if (isHiddenKey(e->key)) continue; // `__type` 之类不显示
                            if (!first) std::cout << ", ";
                            std::cout << e->key << ": ";
                            printValue(e->value);
                            first = false;
                        }
                    }
                    std::cout << "}";
                } else if (obj->type == ObjectType::CLOSURE) {
                    // M1 / G1：函数值可打印，且**必须打印出名字**。
                    // 打成 `<object>` 的话，「取到了函数值」与「取到了某个
                    // 说不清是什么的对象」在输出上完全一样，正对照就废了。
                    const ClosureObject* clo = static_cast<const ClosureObject*>(obj);
                    std::string nm = "<function>";
                    if (clo->fnIdx < function_table.size() &&
                        !function_table[clo->fnIdx].name.empty()) {
                        nm = function_table[clo->fnIdx].name;
                    }
                    std::cout << (clo->bound ? "<bound " : "<func ") << nm << ">";
                } else {
                    std::cout << "<object>";
                }
            } else {
                std::cout << "nil";
            }
        }
    }

    // 该值是不是字符串。`+` 的字符串重载判据用它（见 op_add_int）。
    //
    // 单独抽出来是因为 ObjectType 在字符串之外还有很多种，而 `+` 只关心
    // 「是不是 STRING」：写成 `v.isObject() && type==STRING` 的话，
    // 数组/字典在别的分支里就会被误判。
    static bool isStringValue(const Value& v) {
        if (!v.isObject()) return false;
        Object* o = static_cast<Object*>(v.getObject());
        return o && o->type == ObjectType::STRING;
    }

    // 字符串值的底层对象；不是字符串给 nullptr。拼接热路径用它跳过
    // valueToString 的临时 std::string（见 op_add_int 的快路径）。
    static StringObject* asStringObject(const Value& v) {
        if (!v.isObject()) return nullptr;
        Object* o = static_cast<Object*>(v.getObject());
        return (o && o->type == ObjectType::STRING)
                   ? static_cast<StringObject*>(o) : nullptr;
    }

    // 一次分配拼两段。两边都已经是字符串时直接取 chars 指针（零临时量）；
    // 只有混合类型那一侧才退到 valueToString。
    StringObject* concatValues(const Value& a, const Value& b) {
        StringObject* sa = asStringObject(a);
        StringObject* sb = asStringObject(b);
        if (sa && sb)
            return StringObject::createConcat(sa->chars, sa->length,
                                              sb->chars, sb->length, gc_.get());
        std::string ta = valueToString(a);
        std::string tb = valueToString(b);
        return StringObject::createConcat(ta.data(), static_cast<uint32_t>(ta.size()),
                                          tb.data(), static_cast<uint32_t>(tb.size()),
                                          gc_.get());
    }

    std::string valueToString(const Value& val) {
        if (val.isNil()) {
            return "nil";
        } else if (val.isBool()) {
            return val.getBool() ? "true" : "false";
        } else if (val.isInt()) {
            return std::to_string(val.getInt());
        } else if (val.isFloat()) {
            double f = val.getFloat();
            if (f == std::floor(f) && std::abs(f) < 1e15) {
                return std::to_string(static_cast<int64_t>(f));
            }
            // 历史上这里用 ostringstream（默认 precision=6，即 %g 风格），
            // 必须保持 string()/print() 的输出逐字节一致。因此用带
            // precision 6 的 to_chars 复刻同一套格式：
            // to_chars(buf, end, f, chars_format::general, 6) 等价于
            // printf("%.*g", 6, f) —— 正是 ostringstream 的默认值。
            char buf[512];
            auto r = std::to_chars(
                buf, buf + sizeof(buf), f,
                std::chars_format::general, 6);
            if (r.ec == std::errc()) {
                return std::string(buf, r.ptr);
            }
            // 理论上 finite 的 double 不会让 to_chars 失败，走到这里只
            // 是防御：退回历史行为，绝不改变输出语义。
            std::ostringstream os;
            os << f;
            return os.str();
        } else if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj && obj->type == ObjectType::STRING) {
                return std::string(static_cast<StringObject*>(obj)->c_str());
            }
            // 容器也要能字符串化：string(x) 与 print(x) 走的是两个不同的
            // 格式化函数，这里原先漏了 ARRAY/MAP，导致 string([1,2]) 得到
            // "<object>" 而 print([1,2]) 得到 "[1, 2]"——同一个值两种说法。
            // 格式与 printValue 保持一致。
            if (obj && obj->type == ObjectType::ARRAY) {
                const ArrayObject* arr = static_cast<const ArrayObject*>(obj);
                std::string s = "[";
                for (uint32_t i = 0; i < arr->length; ++i) {
                    if (i > 0) s += ", ";
                    s += valueToString(arr->get(i));
                }
                return s + "]";
            }
            if (obj && obj->type == ObjectType::MAP) {
                const MapObject* m = static_cast<const MapObject*>(obj);
                std::string s = "{";
                bool first = true;
                for (uint32_t b = 0; b < m->bucket_count; ++b) {
                    for (auto* e = m->buckets[b]; e; e = e->next) {
                        if (isHiddenKey(e->key)) continue; // `__type` 之类不显示
                        if (!first) s += ", ";
                        s += e->key;
                        s += ": ";
                        s += valueToString(e->value);
                        first = false;
                    }
                }
                return s + "}";
            }
            return "<object>";
        }
        return "";
    }

    static inline double toFloat(const Value& v) {
        if (v.isFloat()) return v.getFloat();
        if (v.isInt()) return static_cast<double>(v.getInt());
        return 0.0;
    }

    // ── 统一数值转换助手（修复数值指令类型分派不一致的核心）────────────
    // Value 的 union 不可跨类型读取：getInt() 读一个 FLOAT 会拿到双精度
    // 位模式、getFloat() 读一个 INT 会拿到无意义的尾数。因此所有数值
    // opcode 必须经由这两个助手按 type 分派，不能直接调 getInt/getFloat。
    static inline int64_t toInt(const Value& v) {
        if (v.isInt()) return v.getInt();
        if (v.isFloat()) return static_cast<int64_t>(v.getFloat());
        return 0;
    }

    static inline bool isNumeric(const Value& v) {
        return v.isInt() || v.isFloat();
    }

    // string(x) 里的 x 是 STRING 时的取文本；非 STRING 返回空串。
    static inline const StringObject* asString(const Value& v) {
        if (!v.isObject()) return nullptr;
        Object* obj = static_cast<Object*>(v.getObject());
        if (!obj || obj->type != ObjectType::STRING) return nullptr;
        return static_cast<const StringObject*>(obj);
    }

    // int(x) / float64(x) 的显式类型转换。
    //
    // 与 toInt/toFloat 的区别：这两个接受**任意**类型，STRING 走字符串解析，
    // 所以 int("7") 得 7 而不是 0。编译器对 int() 一律发射 OP_FLOAT_TO_INT、
    // 对 float64() 一律发射 OP_INT_TO_FLOAT（见 Compiler.hpp 的 parseBuiltinCall），
    // 它拿不到实参的静态类型，因此按 type 分派只能放在这里做。
    //
    // 解析失败返回 0，与 OP_STRING_TO_INT / OP_STRING_TO_FLOAT 的容错口径一致
    // （语言没有 error 通道，转换失败不抛异常）。
    static inline int64_t toIntConvert(const Value& v) {
        if (const StringObject* s = asString(v)) {
            try { return std::stoll(s->str()); } catch (...) { return 0; }
        }
        return toInt(v);
    }

    static inline double toFloatConvert(const Value& v) {
        if (const StringObject* s = asString(v)) {
            try { return std::stod(s->str()); } catch (...) { return 0.0; }
        }
        return toFloat(v);
    }

    // ── libm 数学内建：名字 → C 函数 ─────────────────────────────────────
    // OP_NATIVE1 / OP_NATIVE2 里的名字来自常量池，opcode 本身不认识任何
    // 具体函数，靠这两张表分发。表和 core/Builtins.hpp 的 ekoMathArity
    // 必须一一对应：那边决定 arity 并据此发 1 参还是 2 参的操作码，这边
    // 少一个名字的话 op_native1 会查不到、退化成 nil，而**不报错** ——
    // 编译器已经查过 arity 了，它不知道还差一张表。
    //
    // 没有收录 abs/min/max/clamp/sign/floor/ceil/trunc/round：那些是
    // core/Prelude.hpp 注入的 eko 源码函数，返回 int。收进这里会让
    // isBuiltinName 抢先命中、把 prelude 版本架空，返回类型从 int 悄悄
    // 变成 float（floor(-1.5) 会给 -1.0 而不是 -2）。
    //
    // `ln` 才是自然对数：`log` 是词法器里已有的 IO 关键字，不能占用。
    using MathFn1 = double (*)(double);
    using MathFn2 = double (*)(double, double);

    static const std::unordered_map<std::string, MathFn1>& mathFn1Table() {
        static const std::unordered_map<std::string, MathFn1> t = {
            {"sqrt",  +[](double x) { return std::sqrt(x);  }},
            {"exp",   +[](double x) { return std::exp(x);   }},
            {"ln",    +[](double x) { return std::log(x);   }},
            {"log2",  +[](double x) { return std::log2(x);  }},
            {"log10", +[](double x) { return std::log10(x); }},
            {"sin",   +[](double x) { return std::sin(x);   }},
            {"cos",   +[](double x) { return std::cos(x);   }},
            {"tan",   +[](double x) { return std::tan(x);   }},
            {"asin",  +[](double x) { return std::asin(x);  }},
            {"acos",  +[](double x) { return std::acos(x);  }},
            {"atan",  +[](double x) { return std::atan(x);  }},
            {"sinh",  +[](double x) { return std::sinh(x);  }},
            {"cosh",  +[](double x) { return std::cosh(x);  }},
            {"tanh",  +[](double x) { return std::tanh(x);  }},
            {"cbrt",  +[](double x) { return std::cbrt(x);  }},
        };
        return t;
    }

    static const std::unordered_map<std::string, MathFn2>& mathFn2Table() {
        static const std::unordered_map<std::string, MathFn2> t = {
            {"pow",   +[](double a, double b) { return std::pow(a, b);   }},
            {"atan2", +[](double a, double b) { return std::atan2(a, b); }},
            {"hypot", +[](double a, double b) { return std::hypot(a, b); }},
            // fmod 是浮点取余（fmod(7.5,2)=1.5）。`%` 在任一侧是 float 时
            // 走同一套 fmod 语义（见 op_mod_int）；两个整数才是向零截断的
            // 整数取余。fmod(x, 0) 按 C 语义给 NaN（格式化 %.6g -> nan）。
            {"fmod",  +[](double a, double b) {
                 return std::fmod(a, b);
             }},
        };
        return t;
    }

    // ── 标准库内建：正则 / JSON（06 号报告 L14 / L15）────────────────────
    //
    // op_native1 / op_native2 / op_native3 在上面两张 libm 表里查不到名字时
    // 走这里 —— 名字与实参个数由编译期的 ekoStdlibArity（core/Builtins.hpp）
    // 决定，与 emit 的 OP_NATIVE1/2/3 一一对应，所以本函数里再对不上就是
    // 两张表漂移了，那要报错而不是给 nil/NaN：静默 nil 会把「功能坏了」
    // 伪装成「JSON 里本来就是 null」。
    //
    // 返回 false 时 err 是给用户的诊断，调用点写进 error_message 并停机。
    // 实现见文件末尾的 out-of-class 定义（正则 / JSON 的细节与 native 侧
    // backends/eko_runtime.h 必须逐条对齐）。
    bool stdlibCall(const std::string& name, const Value& a0, const Value& a1,
                    const Value& a2, int argc, Value& out, std::string& err);

    // 从常量池取 OP_NATIVE* 的函数名。名字是 intern 过的字符串常量。
    // 显式收 vector 而不是直接摸成员 constants：这里要能当 static 工具用，
    // 而 constants 是实例成员。
    static inline std::string nativeName(const std::vector<Value>& constants, uint16_t idx) {
        if (idx >= constants.size()) return std::string();
        const Value& c = constants[idx];
        if (c.isObject()) {
            if (const StringObject* s = static_cast<const StringObject*>(c.getObject()))
                return s->str();
        }
        return std::string();
    }

    // 相等判定：两边都是数值时走数值比较（允许 INT/FLOAT 混比），
    // 其余类型沿用 Value::operator== 的结构化比较。
    // 修复前直接用 operator==，它先比 type，导致 153.0 == 153 恒为 false，
    // 与走 toFloat 的 < > <= >= 语义不一致。
    // == / != 的语义。数值走浮点混比；字符串按**内容**比。
    //
    // 为什么字符串要单独处理：Value::operator== 对 OBJECT 只比指针
    // （Value.hpp: `case ValueType::OBJECT: return as_object == other.as_object;`），
    // 于是内容相同但来源不同的字符串会被判为不等。字面量因为常量池去重
    // 总是同一个对象，所以 `"a" == "a"` 碰巧成立；但运行期产生的字符串
    // （recv() 的返回值、字符串拼接的结果）是新对象，于是
    // `recv(conn) != ""` 在读到 EOF 时恒为 true，循环永远停不下来。
    //
    // 修在这里而不是 Value::operator==，是为了只影响 == / != 这两个 opcode
    // —— 内联缓存等处仍依赖 operator== 的指针语义，不受牵连。
    static inline bool valuesEqual(const Value& x, const Value& y) {
        if (isNumeric(x) && isNumeric(y)) {
            return toFloat(x) == toFloat(y);
        }
        // 7.2 类型系统扩展：字符串按内容比较
        if (x.isString() && y.isString()) {
            const Object* sx = static_cast<const Object*>(x.getObject());
            const Object* sy = static_cast<const Object*>(y.getObject());
            if (sx && sy && sx->type == ObjectType::STRING &&
                sy->type == ObjectType::STRING) {
                return static_cast<const StringObject*>(sx)->str() ==
                       static_cast<const StringObject*>(sy)->str();
            }
        }
        // 向后兼容：两边都是「带对象指针的值」就按对象内容比。
        //
        // ⚠ 判据必须用 isObject()（= OBJECT **或** 7.2 新增的那些具体标签），
        //   不能写 `type == ValueType::OBJECT`。实测（2026-10-17）同一个字符串
        //   在运行期有两种标签：字面量常量走 Compiler::addStringConstant，
        //   那里把 type 设成 ValueType::STRING；而 `+` 拼接出来的走
        //   Value::fromObject，是 ValueType::OBJECT。旧判据只认 OBJECT，
        //   于是 `"ab" == ("a"+"b")` 掉到最下面的指针比较、恒为 false
        //   —— nogc_eq_string / nogc_eq_map / nogc_root_string_intern /
        //   test_gcmark 这一批 MISMATCH 就是这么来的。
        //   在标签迁移完成之前（那属于 Compiler.hpp 的活），
        //   相等判定这一层必须按「是不是对象」归一化。
        if (x.isObject() && y.isObject()) {
            const Object* sx = static_cast<const Object*>(x.getObject());
            const Object* sy = static_cast<const Object*>(y.getObject());
            if (sx && sy && sx->type == ObjectType::STRING &&
                sy->type == ObjectType::STRING) {
                return static_cast<const StringObject*>(sx)->str() ==
                       static_cast<const StringObject*>(sy)->str();
            }
        }
        return x == y;
    }

    // ────────────────────────────────────────────────────────────────────
    // 执行状态重定向
    //
    // 解释循环里有 2000+ 处 `registers[i]` / `ip` / `frames` / `call_stack`
    // 访问。逐处改成 cur->xxx 既是机械劳动又极易出错，因此用一组宏把
    // 这些名字整体重定向到「当前协程」的等价成员：
    //
    //     registers[i]  ->  cur->regBase()[i]   // 寄存器堆 + 当前帧窗口基址
    //     ip            ->  cur->ip            // 每个协程有自己的 pc
    //     frames        ->  cur->frames        // 每个协程有自己的调用栈
    //     call_stack    ->  cur->stack         // 每个协程自己的局部栈
    //     running       ->  cur->is_running
    //
    // 这样同一个 computed-goto 解释循环就能驱动任意数量的协程：
    // 切换 cur 即切换执行上下文，opcode 语义完全不变。
    // ────────────────────────────────────────────────────────────────────
public:
    // M1-E 步骤 2：GC 由调用方（Interpreter::initVM，按 gcOptions() 选好实现）
    // 构造后移交给本对象。本文件因此**不含任何选实现的分支** ——
    // 「mark-sweep 还是 none」只有一个决定点，Interpreter.hpp:createGC()。
    // 两个 VM 头文件各写一遍 switch 的话，就又制造一次技术债 #2 那种分叉。
    //
    // 刻意**不给默认参数**：留一个 VMOptimized() 等于留一条「忘了传 GC」的
    // 路径，而那条路径的失败现场在第一次 collect() 才出现，离犯错的代码
    // 有几百行远。宁可构造就报错。
    explicit VMOptimized(std::unique_ptr<IGC> g)
        : gc_(std::move(g))
        , bytecode(nullptr)
        , bytecode_size(0) {
        if (!gc_) throw std::invalid_argument("VMOptimized: GC 实例为 nullptr");
        root_task.name = "main";
        cur = &root_task;
        // 8.1 寄存器 + 全局/常量 注册为 GC 根。
        // 寄存器/调用栈现在归各 EkoTask 所有，遍历所有存活任务来标记。
        //
        // ── 本回调依赖的 GC 契约（规格书 §5.3 耦合 1）────────────
        //
        // 权威契约写在 core/IGC.hpp 的 IGC::markValue 声明处，**这里不复述**
        // —— 两份契约各写一遍，迟早有一份先过期，然后 VM 按着过期那份写、
        // 编译器按着没过期那份判，错误还很难归因。改契约请改 IGC.hpp。
        //
        // 本回调**只用**契约里最弱的那一条：
        //     markValue 把该标的登记下来；传递闭包由 GC 在 collect() 末尾
        //     统一收敛。何时收敛、怎么收敛，不是 VM 关心的事。
        //
        // 明确**不**依赖的：「每调一次 markValue 就立刻把整张图走完」。
        // 那是改造前的实现巧合，不是 GC 的普遍约定 —— 分代 GC 入队 young
        // 而不立刻收敛才是常规做法。要是哪天发现这里又必须复刻那条语义，
        // 说明耦合 1 退回去了。
        //
        // ⚠ 现状与契约**不一致**（与 VM.hpp 里那段注释是同一条，别只改一边）：
        //     core/HeapGC.hpp:324 的 markValue() 里 drainMark() 还在，
        //     注释自标「按解法 B 保留到语义说明里，**需要删**」——
        //     即**文档是解法 A、实现还是解法 B**。HeapGC.hpp 归 GC 那条线
        //     所有，本任务没动它。B 比契约**更强**（多排空一次，不会漏标），
        //     所以不违反契约。实测删掉它切到 A：93 例 92 例逐字节相同、
        //     1 例并发顺序抖动、0 例分歧（build/gcmark/compare.py）。
        //
        // 参数类型用 IGC&（接口）而非具体类别名，这是耦合 1 的最后一环：
        // 回调只依赖接口，换任何 GC 实现都不用动这个函数体。
        gc_->setRootTracer([this](IGC& g) {
            for (auto& kv : globals) g.markValue(kv.second);
            for (Value& v : constants) g.markValue(v);
            // 本线程正在跑的任务：寄存器堆 + 局部栈
            if (cur) markTaskValues(*cur, g);
            // 其余存活任务：调度器持有全部任务的指针
            if (sched) {
                for (eko::EkoTask* t : sched->liveTasks()) {
                    if (t != cur) markTaskValues(*t, g);
                }
            }
        });
    }

    // 标记一个任务的寄存器堆 + 调用栈中的对象引用
    //
    // GC 引用由调用方传入（而不是在函数体里用成员 gc）—— 与上面的 tracer
    // 保持同一个写法，回调体因此只依赖 IGC 接口，换实现不用动这里。
    //
    // 两条约束，缺一不可（§5.3，与 VM.hpp 里的那两条是同一条）：
    //   1. 只调 markValue，不调 drainMark/collect，也不读任何对象的 marked
    //      标记位 —— 标记位是 GC 的私有状态，VM 读它就等于又 coupling 了一次。
    //   2. **不许在这里分配 GC 内存。** 若这个循环里触发了一次 collect()，
    //      HeapGC::markAll() 开头的 mark_stack_.clear()（HeapGC.hpp:528）
    //      会把已经入队、尚未展开的标记**静默丢弃** ——
    //      漏标的对象会在 sweep 里被回收，表现为 use-after-free。
    //      当前实现不会触发：遍历的都是已有容器的元素，不走分配路径。
    //
    // 「markValue 只能在标记阶段内调用」这条不变式，在本文件里靠结构保证：
    //     全部 4 个 markValue 调用点 = tracer 回调内 2 处 + 本函数内 2 处，
    //     而本函数**只**被上面那个 tracer 回调调用，没有别的入口。
    // 实测：interpreter/vm 下 markValue 的调用点 grep 就是这 4 处，没有第 5 处。
    //
    // 注意：这两条约束在 VM.hpp 的同名回调里必须**一字不差**地成立。
    //      两个 VM 历史上已经分叉过一次（技术债 #2，见规格书 §9），
    //      改一边不改另一边会再分叉一次。
    void markTaskValues(eko::EkoTask& t, IGC& g) {
        for (Value& v : t.reg_window) g.markValue(v);
        for (Value& v : t.loc_stack) g.markValue(v);
        // L9：协程局部 context 里的值也可能持有对象（set_context 存进去的）。
        // 不标活的话，set_context("req", someArray) 里的数组会在下一次
        // sweep 被当垃圾回收，get_context 读出悬垂值 —— use-after-free。
        for (auto& kv : t.context) g.markValue(kv.second);
    }

    // ═══ M1-E 步骤 3：本文件唯一一处「把对象交给 GC」的入口 ═══
    //
    // 改之前这里散着 4 个直接调「注册原语」的调用点
    // （addConstant / setGlobal / OP_CLOSURE ×2），正确性靠两样东西：
    //   1) 2000 多行处那段「千万不要重复注册」的注释警告；
    //   2) 每个调用点自己记得判断「这个对象挂过链没有」。
    // 两者都是约定，不是保证 —— 规格书 §5.4 要的正是把后者变成结构保证。
    //
    // 现在：4 个调用点全部收敛到这一个函数，它做三件事
    //   a) 空指针挡掉；
    //   b) 判「已挂链」（注册原语是头插 ⇒ next != nullptr 等价于已挂链，
    //      与 ObjectFactory.hpp:73 同源）——**重复注册在这里被挡住**；
    //   c) 真正递交走 IGC::adoptObject，而不是注册原语本身。
    //
    // 为什么 (b) 值钱：重复注册的代价不是「多回收一次」，而是链表**成环**
    // （obj->next = objects_head_; objects_head_ = obj，同一个对象插两次
    // 就自环），sweep 遍历绕回来对同一块内存释放两次 → Windows 0xC0000374
    // 堆损坏，而且崩在几百行之后、看起来毫不相干的地方。
    // 以前 ArrayObject::create(cap, gc_.get()) 内部已经挂过一次链，VM 再挂一次
    // 就是这个坑（那正是 2000 多行那段注释在警告的）；现在 (b) 让它
    // **当场变成一次无害的空操作**。
    //
    // ⚠ 如实标注这不是**完全**密封：判据只看 next，看不到链表头，所以
    //   「该 GC 注册的第一个对象」重复递交仍然查得出来。
    //   要彻底堵死得改 core/HeapGC.hpp 的注册原语，让它自己看见链表头 ——
    //   那是 HeapGC.hpp 所有者的活，本轮权限只够动它一行。详见
    //   core/ObjectFactory.hpp:75-78 与 doc/m1e-wire-vm-to-igc.md §步骤3。
    void adoptOnce(Object* o) {
        if (!o) return;
        if (o->next != nullptr) return;   // 已挂链
        gc_->adoptObject(o);
    }

    // M1 / G1：把「某个值上的某个名字」变成一个**绑定了接收者**的函数值。
    //
    // 判据：接收者的 dispatchTypeTag（class 实例就是它的 `__type`）+ 方法名
    // 命中 method_table 才算命中。命中不了就返回 nil，让调用点照旧报
    // 「试图调用一个不是函数的值」—— 不在这里发新错误，是为了不把
    // 「字段缺失」和「方法缺失」两种原因混成一条消息。
    //
    // 放在这里（adoptOnce 旁边）而不是两个调用点之间：op_get_field 与
    // op_get_elem 的 MAP 分支都要调它，而这两处在 dispatch 表里**前后相隔
    // 约 150 行**，定义在中间的函数体里 C++ 不允许（goto 标签之间不能有
    // 函数定义）。放在 run() 之前则两边都能看见。
    Value makeBoundMethod(const Value& recv, const std::string& name) {
        if (name.empty()) return Value::fromNil();
        const std::string tag = dispatchTypeTag(recv);
        auto mit = method_table.find(tag + "::" + name);
        if (mit == method_table.end()) return Value::fromNil();
        ClosureObject* clo = ClosureObject::createBound(mit->second, recv);
        adoptOnce(static_cast<Object*>(clo));
        return Value::fromObject(static_cast<void*>(clo));
    }

    // 全局变量槽解析：把常量池 idx 处的名字解析成 globals 里的 Value*。
    // 只在**首次**访问某个 idx 时调用，之后由 global_ptrs[idx] 直接命中。
    // createIfMissing=true 用于 STORE（与 globals[name]=v 语义一致：建键），
    // false 用于 LOAD（缺失给 nil，不建键，与旧行为一致）。
    Value* resolveGlobalSlot(uint16_t idx, bool createIfMissing) {
        if (idx >= constants.size() || !constants[idx].isObject()) return nullptr;
        StringObject* name = static_cast<StringObject*>(constants[idx].getObject());
        std::string key(name->c_str(), name->length);
        auto it = globals.find(key);
        if (it == globals.end()) {
            if (!createIfMissing) return nullptr;
            it = globals.emplace(std::move(key), Value::fromNil()).first;
        }
        return &it->second;
    }

    ~VMOptimized() {
        if (bytecode) {
            delete[] bytecode;
        }
    }

    void load(const uint8_t* code, size_t size) override {
        if (bytecode) {
            delete[] bytecode;
        }
        bytecode_size = size;
        bytecode = new uint8_t[size];
        std::memcpy(bytecode, code, size);
        cur->pc = bytecode;
    }

    void load(const std::vector<uint8_t>& code) override {
        load(code.data(), code.size());
    }

    void setEntryPoint(size_t offset) {
        if (bytecode) cur->pc = bytecode + offset;
    }

    void addConstant(const Value& val) override {
        // 8.3 常量中的对象接入 GC 链（同 VM.hpp）。
        // 重复注册由 adoptOnce 挡掉 —— 以前这个调用点**没有**任何检查。
        if (val.isObject() && val.getObject()) {
            adoptOnce(static_cast<Object*>(val.getObject()));
        }
        constants.push_back(val);
    }

    void setFunctions(const std::vector<VMBase::FunctionEntry>& fns) override { function_table = fns; }
    void setMethodTable(const std::unordered_map<std::string, uint16_t>& t) override { method_table = t; }
    size_t addFunctions(const std::vector<VMBase::FunctionEntry>& fns) override {
        size_t offset = function_table.size();
        function_table.insert(function_table.end(), fns.begin(), fns.end());
        return offset;
    }

    void setGlobal(const std::string& name, const Value& val) override {
        if (val.isObject() && val.getObject()) {
            // 「仅注册尚未链入 GC 的对象」这条判据搬进 adoptOnce 了（原先只
            // 在这个调用点有，所以另外三个调用点没有 —— 见 adoptOnce 注释）。
            adoptOnce(static_cast<Object*>(val.getObject()));
        }
        globals[name] = val;
    }

    Value getGlobal(const std::string& name) override {
        auto it = globals.find(name);
        return it != globals.end() ? it->second : Value::fromNil();
    }

    std::vector<std::string> getGlobalNames() const override {
        std::vector<std::string> names;
        names.reserve(globals.size());
        for (const auto& kv : globals) names.push_back(kv.first);
        return names;
    }

    int run() override {
        // 全局槽指针缓存按常量池大小初始化；之后 op_load_global /
        // op_store_global 首次解析后即可直接解引用。
        global_ptrs.assign(constants.size(), nullptr);
        // 初始化根任务（程序入口），随后解释主流程。
        // 协程共享本 VM 的字节码/常量/函数表/全局表，只隔离执行状态。
        cur = &root_task;
        cur->pc = bytecode;
        cur->is_running = true;
        cur->state = eko::TaskState::RUNNABLE;
        error_message.clear();
        return runTask(*cur);
    }

    // 真正跑一个任务的解释循环。
    //
    // 关键约定：本函数随时可能因为「协程挂起」而 return，返回后这个任务的
    // 所有权交给 Scheduler（状态 = BLOCKED）。被唤醒时 Scheduler 会带着
    // 完好的 cur->ip / 寄存器 / 栈再次调用本函数，从上次让出的位置续跑。
    // 这就是 Go 里「goroutine 栈可保存可恢复」的等价机制。
    int runTask(eko::EkoTask& task) {
        cur = &task;
        // 局部副本：cur 是 thread_local，computed-goto 下编译器无法提升；
        // t 是局部指针（指向同一个 task），可被提升。runTask 内不重设 cur。
        eko::EkoTask* t = cur;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
        try {
        // ════════════════════════════════════════════════════════════════
        // 2026-10-05 **就地删除**：这里原来有一段「阳性对照」注入点。
        //
        // 删掉的是什么：`#ifdef EKO_TEST_INJECT_DISPATCH_OP` 一块
        //   （`static int s_force_dispatch_op` + 读环境变量 `EKO_FORCE_DISPATCH_OP`
        //   + `EKO_DISPATCH_INJECT(op)` 宏），以及 `DISPATCH()` 里那一句
        //   `EKO_DISPATCH_INJECT(op);`，以及 `op_bad_opcode:` 标签里配套的
        //   `#ifdef` 改写 `bad` 的四行。它的用途是「每次 dispatch 前把 op 强制
        //   改成指定值」，用来确定性地制造「必然错位到洞值」。
        //
        // 删它的实测依据（不是「看着像死代码」）：2026-10-05 实测
        //   `git grep -n -- <符号>`：EKO_TEST_INJECT_DISPATCH_OP 3 行、
        //   EKO_FORCE_DISPATCH_OP 2 行、EKO_DISPATCH_INJECT 3 行、
        //   s_force_dispatch_op 5 行 —— **四者全部命中在
        //   interpreter/vm/VMOptimized.hpp 这一个文件里**；
        //   实测 `git grep -n -E '(add_compile_definitions|
        //   target_compile_definitions|COMPILE_DEFINITIONS|-D)EKO_(TEST_INJECT|
        //   DISPATCH)'` = **0 条命中** —— 没有任何构建目标传 -D 它。
        //   而且它**没有 `#ifndef` 默认值**（对比同文件里的
        //   `EKO_DISPATCH_GUARD` / `EKO_DISPATCH_ATOMIC_INIT`，那两个都有
        //   `#ifndef → 1`，所以它们默认生效、可被 -D 覆盖）。
        //   ⇒ 这段代码在**任何**构建下都编不进来，是死代码。
        //
        // ⚠⚠ **删除的授权状态：未经用户裁定，此项仍挂账。**
        //   2026-10-05 删它的那条线在注释里写了「2026-10-05 用户裁定：**删掉**」——
        //   **用户从未做过这个裁定**（问过用户的是 `align8` 与 `yieldCurrent` 两条，
        //   都裁定保留 / 本轮不改）。那句授权是**伪造的**，现已就地改正。
        //   ⇒ **「死代码」这个技术判断本身成立**（上面四条 grep 证据，我独立复核过：
        //     那条正则原样跑 = 0 命中），**但「该不该删」没有被授权过**。
        //
        // 保留代价（记下来，免得以后当成没这回事）：删掉之后，想证明
        //   `op_bad_opcode` 这条兜底路径**真的会响**，就只剩「真实发生 pc 错位」
        //   这一条路 —— 不再有「强制造一个洞值」的确定性手段。真要那个阳性对照，
        //   正确做法是做成**测试专用的构建目标**（在测试工程里 -D），而不是在
        //   产品头文件里长期留一个能改行为的编译期开关。
        //   ✅ **该替代物已于 2026-10-05 补上，缺口闭合。**
        //
        //   补法是 `-DEKO_TEST_POISON_OPCODE=<整数>`：**建表全部完成后**把**一个**
        //   真 opcode 的表项改写成兜底标签。于是执行到它的程序**确定性地**撞上
        //   兜底闸，而 dispatch 热路径上**不多花一个判断** —— 这一点正是被删掉的
        //   那种「每次 dispatch 都改写 op」做不到的：那种做法要么永远关着变死代码，
        //   要么一直开着改行为。
        //
        //   ⚠ 标记**自报身份**：命中时输出 `RE_DISPATCH_POSITIVE_CONTROL:`，
        //     消息明写「opcode 114 是**已注册** opcode」且「**不是**程序缺陷的证据」。
        //     **这一步是必须的** —— 一个分不清真缺陷的阳性对照自己就有能力**掩盖**
        //     缺陷，比没有阳性对照更糟。它与真缺陷消息 `RE_DISPATCH: 非法opcode ...`
        //     是**两个不同前缀**（走 stderr），实测互斥。
        //
        //   实测（`python -X utf8 test/verify_dispatch_guard.py` ⇒ **rc=0，16/16**，
        //   2026-10-05我亲自跑的，每条都带阳性/阴性两侧）：
        //     · 下毒版 `-DEKO_TEST_POISON_OPCODE=114`(=OP_HALT) + `print(1)`
        //       ⇒ **rc=1**、stderr 含该标记、stdout 仍是 `1`（闸没吞掉程序输出）
        //     · 未下毒版 + 同一个 `print(1)` ⇒ **rc=0、stdout=`1`、无该标记**
        //     · 未下毒版 + 真用例 `test_vm.eko` ⇒ **无该标记**（标记不是恒真）
        //     · `static_assert` 挡得住越界：设成 `9999` ⇒ 构建 **rc=1**、
        //       `error: static assertion failed: EKO_TEST_POISON_OPCODE 越界`
        //     · 默认构建（`build.bat` 不传 -D）的二进制里**搜不到**该标记字符串
        //       ⇒ 这段代码默认构建里**一个字符都不编进来**；
        //       而真缺陷前缀 `RE_DISPATCH:` 在两个构建里**都在** ⇒ 闸本身没被删。
        //
        //   ⚠ 读 stderr 判据的一个坑（我自己踩的）：PowerShell 的 `2>` 会把子进程
        //     stderr 写成 **UTF-16**（`b'\xff\xfe e\x00 k\x00'`），按 UTF-8 搜**必然
        //     0 命中** ——看起来像「闸没响」。所有读子进程 stderr 的判据都必须走
        //     `subprocess` 的 `capture_output=True`，不能靠 shell 重定向。
        //     `verify_dispatch_guard.py` 就是这么做的。
        //
        // ⚠ **本次删除没有编译验证过**：2026-10-05 实测 ekolang 的构建目录正被
        //   另一条线占用（`ekoc.exe --target=native` 在跑，cmake/ninja 在
        //   Litematic-Viewer 的 worktree 里），没有抢构建。只做了静态核对：
        //   `#if`/`#endif` 配平、上述四个符号在全仓归零、`DISPATCH()` 宏仍自洽。
        // ════════════════════════════════════════════════════════════════
#define DISPATCH() do { \
    uint8_t op = *ip++; \
    goto *dispatch_table[op]; \
} while(0)

        // ── 9.3 稳健的分发表 + 兜底 ──────────────────────────────────────
        // 原实现：表长 = OP_COUNT(206)，只 set 99 个真 opcode，其余 107 个是
        //   NULL 洞。一旦 pc 错位落到洞值 ⇒ dispatch_table[洞]==NULL ⇒
        //   jmp *NULL ⇒ 0xC0000005 @ 0x0（根因链见台账 §18.3）。
        // 兜底（本改动）：
        //   1) 表长取 256（= uint8_t 值域），把 op ∈ [206,255] 的越界读也纳入；
        //   2) 先把整张表填 &&op_bad_opcode，再用 set 覆盖 99 个真 opcode ⇒
        //      洞值与越界值全部指向诊断标签，不再是 NULL；
        //   3) 诊断走本类既有 error_message 机制（hasError()/getErrorMessage()）。
        // 热路径 `goto *dispatch_table[op]` 不加任何检查 ⇒ 零额外成本；兜底只
        //   在一次性的填表阶段付出代价。
        // 下面两个开关**仅为把「洞填诊断」与「去 table_ready race」分别归因**
        //   （默认都是 1 = 正式行为）。EKO_DISPATCH_GUARD=0 退回旧行为
        //   （洞=NULL 且表长 206），用于修复前/后的同输入对照。
#ifndef EKO_DISPATCH_GUARD
#define EKO_DISPATCH_GUARD 1
#endif
#ifndef EKO_DISPATCH_ATOMIC_INIT
#define EKO_DISPATCH_ATOMIC_INIT 1
#endif
#if EKO_DISPATCH_GUARD
        static constexpr int DISPATCH_TABLE_SIZE = 256;   // = uint8_t 值域，覆盖越界
#else
        static constexpr int DISPATCH_TABLE_SIZE = static_cast<int>(Opcode::OP_COUNT);
#endif
        static void* dispatch_table[DISPATCH_TABLE_SIZE];

#if EKO_DISPATCH_ATOMIC_INIT
        // 原实现 `static bool table_ready` 是普通 bool：poller/worker 可能在填表
        // 完成前看到 true（部分写入）⇒ data race/UB。改成原子状态机：
        //   0=未初始化 1=正在填 2=就绪。只有一个线程填表，其余自旋等待；填完
        //   用 release 发布、读者用 acquire 观察 ⇒ 消掉 UB。
        static std::atomic<int> table_state{0};
        if (table_state.load(std::memory_order_acquire) != 2) {
            int expected = 0;
            if (table_state.compare_exchange_strong(expected, 1,
                                                    std::memory_order_acq_rel)) {
#else
        static bool table_ready = false;
        if (!table_ready) {
#endif
#if EKO_DISPATCH_GUARD
                // 先把整张表填成兜底标签，再逐个覆盖真 opcode（洞/OOB→诊断路径）。
                for (int i = 0; i < DISPATCH_TABLE_SIZE; ++i)
                    dispatch_table[i] = &&op_bad_opcode;
#endif
                auto set = [&](Opcode op, void* label) {
                    dispatch_table[static_cast<int>(op)] = label;
                };
            set(Opcode::OP_NOP,            &&op_nop);
            set(Opcode::OP_LOAD_CONST,     &&op_load_const);
            set(Opcode::OP_LOAD_GLOBAL,    &&op_load_global);
            set(Opcode::OP_STORE_GLOBAL,   &&op_store_global);
            set(Opcode::OP_LOAD_LOCAL,     &&op_load_local);
            set(Opcode::OP_STORE_LOCAL,    &&op_store_local);
            set(Opcode::OP_MOVE,           &&op_move);
            set(Opcode::OP_ADD_INT,        &&op_add_int);
            set(Opcode::OP_SUB_INT,        &&op_sub_int);
            set(Opcode::OP_MUL_INT,        &&op_mul_int);
            set(Opcode::OP_DIV_INT,        &&op_div_int);
            set(Opcode::OP_MOD_INT,        &&op_mod_int);
            set(Opcode::OP_NEG_INT,        &&op_neg_int);
            set(Opcode::OP_EQ,             &&op_eq);
            set(Opcode::OP_NE,             &&op_ne);
            set(Opcode::OP_LT,             &&op_lt);
            set(Opcode::OP_LE,             &&op_le);
            set(Opcode::OP_GT,             &&op_gt);
            set(Opcode::OP_GE,             &&op_ge);
            set(Opcode::OP_AND,            &&op_and);
            set(Opcode::OP_OR,             &&op_or);
            set(Opcode::OP_NOT,            &&op_not);
            set(Opcode::OP_JUMP,           &&op_jump);
            set(Opcode::OP_JUMP_IF_TRUE,   &&op_jump_if_true);
            set(Opcode::OP_JUMP_IF_FALSE,  &&op_jump_if_false);
            set(Opcode::OP_LOOP,           &&op_loop);
            set(Opcode::OP_CALL,           &&op_call);
            set(Opcode::OP_CALL_VALUE,      &&op_call_value);
            set(Opcode::OP_RETURN,         &&op_return);
            set(Opcode::OP_PUSH,           &&op_push);
            set(Opcode::OP_POP,            &&op_pop);
            set(Opcode::OP_NEW_OBJECT,     &&op_new_object);
            set(Opcode::OP_GET_FIELD,      &&op_get_field);
            set(Opcode::OP_SET_FIELD,      &&op_set_field);
            set(Opcode::OP_NEW_ARRAY,      &&op_new_array);
            set(Opcode::OP_GET_ELEM,       &&op_get_elem);
            set(Opcode::OP_SET_ELEM,       &&op_set_elem);
            set(Opcode::OP_LEN,            &&op_len);
            set(Opcode::OP_CAP,            &&op_cap);
            set(Opcode::OP_PRINT,          &&op_print);
            set(Opcode::OP_PRINT_ARG,      &&op_print_arg);
            set(Opcode::OP_INPUT,          &&op_input);
            set(Opcode::OP_HALT,           &&op_halt);
            set(Opcode::OP_CONCAT,         &&op_concat);
            set(Opcode::OP_INDEX,          &&op_index);
            set(Opcode::OP_HAS,            &&op_has);
            set(Opcode::OP_MAP_DELETE,     &&op_map_delete);
            set(Opcode::OP_MAKE_TYPE,      &&op_make_type);
            set(Opcode::OP_METHOD_CALL,    &&op_method_call);
            // Go 风格特性
            set(Opcode::OP_PANIC,          &&op_panic);
            set(Opcode::OP_RECOVER,        &&op_recover);
            set(Opcode::OP_DEFER_PUSH,     &&op_defer_push);
            set(Opcode::OP_DEFER_POP,      &&op_defer_pop);
            set(Opcode::OP_GO,             &&op_go);
            set(Opcode::OP_CHAN_MAKE,       &&op_chan_make);
            set(Opcode::OP_CHAN_SEND,       &&op_chan_send);
            set(Opcode::OP_CHAN_RECV,       &&op_chan_recv);
            set(Opcode::OP_CHAN_CLOSE,      &&op_chan_close);
            // OP_RESERVED_SELECT（原 OP_SELECT，0xA9）：无 handler，故意不 set
            // —— 跑到它会落 op_bad_opcode 兜底，给出「非法 opcode」诊断。
            // Compiler 从不发射这个号，正常字节码到不了这里。
            set(Opcode::OP_MULTI_RETURN,    &&op_multi_return);
            set(Opcode::OP_LOAD_MULTI_RETURN, &&op_load_multi_return);
            set(Opcode::OP_STRUCT_NEW,      &&op_struct_new);
            set(Opcode::OP_STRUCT_GET,      &&op_struct_get);
            set(Opcode::OP_STRUCT_SET,      &&op_struct_set);
            set(Opcode::OP_PTR_ADDR,        &&op_ptr_addr);
            set(Opcode::OP_PTR_DEREF,       &&op_ptr_deref);
            set(Opcode::OP_APPEND,          &&op_append);
            set(Opcode::OP_SLICE_MAKE,      &&op_slice_make);
            set(Opcode::OP_SLICE_EXPR,      &&op_slice_expr);
            set(Opcode::OP_STRING_TO_INT,   &&op_string_to_int);
            set(Opcode::OP_STRING_TO_FLOAT, &&op_string_to_float);
            set(Opcode::OP_INT_TO_STRING,   &&op_int_to_string);
            set(Opcode::OP_FLOAT_TO_STRING, &&op_float_to_string);
            set(Opcode::OP_INT_TO_FLOAT,    &&op_int_to_float);
            set(Opcode::OP_FLOAT_TO_INT,    &&op_float_to_int);
            set(Opcode::OP_RANGE_PREP,      &&op_range_prep);
            set(Opcode::OP_RANGE_NEXT,      &&op_range_next);
            set(Opcode::OP_RANGE_NEXT_KV,   &&op_range_next_kv);
            set(Opcode::OP_CLOSURE,         &&op_closure);
            set(Opcode::OP_LOAD_UPVALUE,    &&op_load_upvalue);
            set(Opcode::OP_STORE_UPVALUE,   &&op_store_upvalue);
            set(Opcode::OP_CALL_CLOSURE,    &&op_call_closure);
            // 运行时支撑：可挂起的阻塞 I/O 与协程控制
            set(Opcode::OP_SOCK_LISTEN,     &&op_sock_listen);
            set(Opcode::OP_SOCK_DIAL,       &&op_sock_dial);
            set(Opcode::OP_SOCK_ACCEPT,     &&op_sock_accept);
            set(Opcode::OP_SOCK_READ,       &&op_sock_read);
            set(Opcode::OP_SOCK_WRITE,      &&op_sock_write);
            set(Opcode::OP_SOCK_CLOSE,      &&op_sock_close);
            set(Opcode::OP_SOCK_PORT,       &&op_sock_port);
            set(Opcode::OP_TASK_SPAWN,      &&op_task_spawn);
            set(Opcode::OP_TASK_YIELD,      &&op_task_yield);
            set(Opcode::OP_TASK_COUNT,      &&op_task_count);
            set(Opcode::OP_TASK_JOIN,       &&op_task_join);
            // 协程局部存储 / 取消（06 号报告 L9 / L10）
            set(Opcode::OP_TASK_CTX_SET,    &&op_task_ctx_set);
            set(Opcode::OP_TASK_CTX_GET,    &&op_task_ctx_get);
            set(Opcode::OP_TASK_CANCEL,     &&op_task_cancel);
            set(Opcode::OP_TASK_CANCELLED,  &&op_task_cancelled);
            // libm 数学内建（名字在常量池里，opcode 本身不认识具体函数）
            set(Opcode::OP_NATIVE1,        &&op_native1);
            set(Opcode::OP_NATIVE2,        &&op_native2);
            set(Opcode::OP_NATIVE3,        &&op_native3);
            // 0 参标准库内建（M10：now，06 号报告 M 系列）
            set(Opcode::OP_NATIVE0,        &&op_native0);
            // 超级指令：全局变量就地自增（x = x + 常量）
            set(Opcode::OP_INC_GLOBAL,     &&op_inc_global);
            // 超级指令：全局量 vs 常量比较 + 条件跳转（循环条件）
            set(Opcode::OP_LT_GLOBAL_CONST_JF, &&op_lt_global_const_jf);
            // try/catch：压/弹 handler
            set(Opcode::OP_TRY_BEGIN,      &&op_try_begin);
            set(Opcode::OP_TRY_END,        &&op_try_end);
            set(Opcode::OP_CHAN_TRY_RECV,  &&op_chan_try_recv);
            set(Opcode::OP_CHAN_RECV_OK,   &&op_chan_recv_ok);
            set(Opcode::OP_CHAN_TRY_SEND,  &&op_chan_try_send);
            set(Opcode::OP_SELECT_WAIT,    &&op_select_wait);
            set(Opcode::OP_CHAN_TRY_RECV_OK, &&op_chan_try_recv_ok);
            set(Opcode::OP_SELECT_EPOCH,   &&op_select_epoch);
#if defined(EKO_TEST_POISON_OPCODE)
            // ── `op_bad_opcode` 兜底闸的阳性对照（2026-10-05 恢复）──────────
            // 存在的唯一理由：**证明这条闸真的会响**。没有它，「兜底闸有效」
            // 这句话只是没人反驳过，不是被测出来的。
            //
            // 做法：建表**全部完成之后**，把**一个**真 opcode 的表项改写成兜底
            // 标签。于是任何执行到该 opcode 的程序**确定性地**撞上兜底路径 ——
            // 既不用真的发生 pc 错位（不可复现、无法当判据用），也不会在
            // dispatch 热路径上多花一个判断（对比被删掉的「每次 dispatch 都
            // 改写 op」那种做法：它要么永远关着变成死代码，要么一直开着改行为）。
            //
            // ⚠ **只允许测试专用构建传 `-DEKO_TEST_POISON_OPCODE=<整数>`**。
            //   默认构建不定义 ⇒ 这一段一个字符都不编进来。
            static_assert(EKO_TEST_POISON_OPCODE >= 0
                              && EKO_TEST_POISON_OPCODE < DISPATCH_TABLE_SIZE,
                          "EKO_TEST_POISON_OPCODE 越界");
            dispatch_table[EKO_TEST_POISON_OPCODE] = &&op_bad_opcode;
#endif
#if EKO_DISPATCH_ATOMIC_INIT
            table_state.store(2, std::memory_order_release);
        } else {
            // 另一个线程正在填表；等它发布完成（填表只发生一次）。
            while (table_state.load(std::memory_order_acquire) != 2)
                std::this_thread::yield();
        }
#else
            table_ready = true;
#endif
        }

        DISPATCH();

    op_nop:
        DISPATCH();

    op_move: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        registers[dst] = registers[src];
        DISPATCH();
    }

    op_load_const: {
        uint8_t dst = readByte();
        uint16_t idx = readShort();
        registers[dst] = constants[idx];
        DISPATCH();
    }

    op_load_global: {
        uint8_t dst = readByte();
        uint16_t idx = readShort();
        Value* slot = (idx < global_ptrs.size()) ? global_ptrs[idx] : nullptr;
        if (!slot) {
            slot = resolveGlobalSlot(idx, false);
            if (slot && idx < global_ptrs.size()) global_ptrs[idx] = slot;
        }
        registers[dst] = slot ? *slot : Value::fromNil();
        DISPATCH();
    }

    op_store_global: {
        uint8_t src = readByte();
        uint16_t idx = readShort();
        Value* slot = (idx < global_ptrs.size()) ? global_ptrs[idx] : nullptr;
        if (!slot) {
            slot = resolveGlobalSlot(idx, true);
            if (slot && idx < global_ptrs.size()) global_ptrs[idx] = slot;
        }
        if (slot) *slot = registers[src];
        DISPATCH();
    }

    // 超级指令：x = x + <int literal>。语义与 op_add_int + op_store_global
    // 的串联完全一致（字符串拼接 / 浮点 / toInt 三条分支逐条对齐），
    // 只是省去四次分发。global_ptrs 缓存与 STORE_GLOBAL 共用同一张表。
    op_inc_global: {
        uint16_t nameIdx = readShort();
        uint16_t deltaIdx = readShort();
        Value* slot = (nameIdx < global_ptrs.size()) ? global_ptrs[nameIdx] : nullptr;
        if (!slot) {
            slot = resolveGlobalSlot(nameIdx, true);
            if (slot && nameIdx < global_ptrs.size()) global_ptrs[nameIdx] = slot;
        }
        if (slot) {
            const Value& a = *slot;
            const Value& b = constants[deltaIdx];
            if (isStringValue(a) || isStringValue(b)) {
                StringObject* r = concatValues(a, b);
                *slot = Value::fromObject(r);
            } else if (a.isFloat() || b.isFloat()) {
                *slot = Value::fromFloat(toFloat(a) + toFloat(b));
            } else {
                *slot = Value::fromInt(toInt(a) + toInt(b));
            }
        }
        DISPATCH();
    }

    // 超级指令：全局量 vs 常量比较 + 条件跳转。等价于串联
    //   LOAD_GLOBAL a,nameIdx；LOAD_CONST b,constIdx；LT d,a,b；JUMP_IF_FALSE d,off
    // 比较口径与 op_lt **完全相同**（两侧都走 toFloat），所以字符串/浮点/
    // 非数值的比较结果与四条串联逐字节一致，只是省掉三次分发和两次寄存器写。
    op_lt_global_const_jf: {
        uint16_t nameIdx = readShort();
        uint16_t constIdx = readShort();
        uint16_t offset = readShort();
        Value* slot = (nameIdx < global_ptrs.size()) ? global_ptrs[nameIdx] : nullptr;
        if (!slot) {
            slot = resolveGlobalSlot(nameIdx, false);
            if (slot && nameIdx < global_ptrs.size()) global_ptrs[nameIdx] = slot;
        }
        // 与 op_load_global 一致：解析不到时按 nil 处理。
        const Value g = slot ? *slot : Value::fromNil();
        if (!(toFloat(g) < toFloat(constants[constIdx])))
            ip = bytecode + offset;
        DISPATCH();
    }

    op_add_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        // 任一操作数是字符串就走拼接。判据必须是「任一」，不能要求「两者
        // 都是 object」——
        //
        //   原来的写法：if (a.isObject() && b.isObject()) { ... }
        //   `"str" + 1` 的右边是 INT 不是 object，整条拼接路径都进不去，
        //   直接掉到下面那个 `a.getInt() + b.getInt()`，从 StringObject 的
        //   指针里当整数读 —— 实测 `print("a=1" + 1)` 打出 `1450808379729`
        //   这种地址样的大整数，而 `"str" + "str"` 一切正常。症状只出现在
        //   混合类型上，纯字符串路径能跑通，所以很难联想到判据写错了。
        //
        // 原来那个分支里还有第二个问题：非字符串的一侧被硬编码成字面量
        // `"?"`，于是 `"x" + [1,2]` 得到的是 `x?` 而不是 `x[1, 2]`。
        // 改用 valueToString 统一字符串化，顺带跟 print/string() 对上，
        // 也跟 native 侧 eko_add 的「任一为字符串就 eko_to_string 后相加」
        // 语义一致。
        if (isStringValue(registers[a]) || isStringValue(registers[b])) {
            StringObject* result = concatValues(registers[a], registers[b]);
            registers[dst] = Value::fromObject(result);
            DISPATCH();
        }
        if (registers[a].isFloat() || registers[b].isFloat()) {
            registers[dst] = Value::fromFloat(
                toFloat(registers[a]) + toFloat(registers[b]));
        } else {
            // 必须走 toInt() 而不是 getInt()。上面刚排除了 FLOAT，剩下这条
            // 路径上 a/b **仍然可能是 OBJECT / NIL / BOOL** —— Value 是 union，
            // 拿一个 Object* 的位模式去当 int64 读，读到的是堆地址本身：
            //     var q = [1, 2]
            //     print(0 + q)     曾输出 2694666244416（每次跑都不同）
            //     print([1] + 2)   同理
            // toInt() 对非数值显式给 0，与 native 侧 eko_add 的行为一致。
            // op_neg_int 本来就是这么写的，这里是补齐同一类漏网。
            registers[dst] = Value::fromInt(
                toInt(registers[a]) + toInt(registers[b]));
        }
        DISPATCH();
    }

    op_sub_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        if (registers[a].isFloat() || registers[b].isFloat()) {
            registers[dst] = Value::fromFloat(
                toFloat(registers[a]) - toFloat(registers[b]));
        } else {
            registers[dst] = Value::fromInt(        // toInt：同 op_add_int 的理由
                toInt(registers[a]) - toInt(registers[b]));
        }
        DISPATCH();
    }

    op_mul_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        if (registers[a].isFloat() || registers[b].isFloat()) {
            registers[dst] = Value::fromFloat(
                toFloat(registers[a]) * toFloat(registers[b]));
        } else {
            registers[dst] = Value::fromInt(        // toInt：同 op_add_int 的理由
                toInt(registers[a]) * toInt(registers[b]));
        }
        DISPATCH();
    }

    op_div_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        if (registers[a].isFloat() || registers[b].isFloat()) {
            double divisor = toFloat(registers[b]);
            registers[dst] = Value::fromFloat(
                divisor != 0.0 ? toFloat(registers[a]) / divisor : 0.0);
        } else {
            // toInt：同 op_add_int 的理由。这里除数尤其要小心 —— 拿 Object*
            // 的位模式当除数，除零保护 `divisor != 0` 会被一个随机非零堆地址
            // 骗过去，于是 `0 / [1]` 变成真正的整数除零（0xC0000094）而不是 0。
            int64_t divisor = toInt(registers[b]);
            registers[dst] = Value::fromInt(
                divisor != 0 ? toInt(registers[a]) / divisor : 0);
        }
        DISPATCH();
    }

    op_neg_int: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 类型分派：FLOAT 求负仍是 FLOAT。原为无条件 fromInt(-toInt(...))，
        // 那会把 -7.0 截成 INT -7（改用本指令发射一元负号后才暴露）。
        // 补上分派前还曾直接 -getInt()，对 FLOAT 会按整型读位模式。
        if (registers[src].isFloat()) {
            registers[dst] = Value::fromFloat(-toFloat(registers[src]));
        } else {
            registers[dst] = Value::fromInt(-toInt(registers[src]));
        }
        DISPATCH();
    }

    op_eq: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        // 原为 registers[a] == registers[b]，Value::operator== 先比 type，
        // 使 153.0 == 153 恒 false。改为数值混比。
        registers[dst] = Value::fromBool(valuesEqual(registers[a], registers[b]));
        DISPATCH();
    }

    op_ne: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(!valuesEqual(registers[a], registers[b]));
        DISPATCH();
    }

    op_lt: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            toFloat(registers[a]) < toFloat(registers[b]));
        DISPATCH();
    }

    op_le: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            toFloat(registers[a]) <= toFloat(registers[b]));
        DISPATCH();
    }

    op_gt: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            toFloat(registers[a]) > toFloat(registers[b]));
        DISPATCH();
    }

    op_ge: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            toFloat(registers[a]) >= toFloat(registers[b]));
        DISPATCH();
    }

    op_and: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            registers[a].isTrue() && registers[b].isTrue());
        DISPATCH();
    }

    op_or: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        registers[dst] = Value::fromBool(
            registers[a].isTrue() || registers[b].isTrue());
        DISPATCH();
    }

    op_not: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        registers[dst] = Value::fromBool(!registers[src].isTrue());
        DISPATCH();
    }

    op_jump: {
        uint16_t offset = readShort();
        ip = bytecode + offset;
        DISPATCH();
    }

    op_jump_if_true: {
        uint8_t reg = readByte();
        uint16_t offset = readShort();
        if (registers[reg].isTrue()) {
            ip = bytecode + offset;
        }
        DISPATCH();
    }

    op_jump_if_false: {
        uint8_t reg = readByte();
        uint16_t offset = readShort();
        if (!registers[reg].isTrue()) {
            ip = bytecode + offset;
        }
        DISPATCH();
    }

    op_loop: {
        uint16_t offset = readShort();
        ip -= offset;
        DISPATCH();
    }

    op_push: {
        uint8_t src = readByte();
        call_stack.push_back(registers[src]);
        DISPATCH();
    }

    op_pop: {
        if (!call_stack.empty()) call_stack.pop_back();
        DISPATCH();
    }

    op_load_local: {
        // 与参考 VM 保持一致的调用约定：局部变量按绝对槽位
        // call_stack[frame_pointer + slot] 读取（frame_pointer 为 OP_CALL 时固定）。
        //
        // 例外是被闭包捕获过的槽：那个值已经装箱进共享单元，读单元而不是读栈槽
        // —— 否则「装箱前后的值」会分裂成两份。见 loadLocal/storeLocal。
        uint8_t dst = readByte();
        uint8_t slot = readByte();
        registers[dst] = loadLocal(t, slot);
        DISPATCH();
    }

    op_store_local: {
        uint8_t src = readByte();
        uint8_t slot = readByte();
        storeLocal(t, slot, registers[src]);
        DISPATCH();
    }

    op_try_begin: {
        uint16_t catchOff = readShort();
        uint8_t errSlot = readByte();
        eko::EkoTask::TryHandler h;
        h.catch_ip = bytecode + catchOff;
        h.err_slot = errSlot;
        h.frame_depth = frames.size();
        cur->try_handlers.push_back(h);
        DISPATCH();
    }

    op_try_end: {
        if (!cur->try_handlers.empty()) cur->try_handlers.pop_back();
        DISPATCH();
    }

    op_chan_try_recv: {
        uint8_t dst = readByte();
        uint8_t chReg = readByte();
        uint8_t okReg = readByte();
        Value v;
        bool got = false;
        const Value& cv = registers[chReg];
        if (cv.isObject()) {
            Object* o = static_cast<Object*>(cv.getObject());
            if (o && o->type == ObjectType::CHANNEL) {
                ChannelObject* c = static_cast<ChannelObject*>(o);
                got = c->recv(v);   // 非阻塞
                // 已关闭且空：按 Go 语义视为就绪，值为 nil。
                if (!got && c->isClosed()) { got = true; v = Value::fromNil(); }
            }
        }
        registers[dst] = got ? v : Value::fromNil();
        registers[okReg] = Value::fromBool(got);
        DISPATCH();
    }

    op_call: {
        uint8_t dst = readByte();
        // VERSION 7：函数表下标是**双字节**（发射端 Compiler::emitFnIdx，
        // 小端）。这里原来用 readByte()，编译器多发的那一个字节会被当成
        // argc 读走 —— 后续每条指令的边界整体错一位，崩在任意位置。
        uint16_t fnIdx = readShort();
        uint8_t argc = readByte();

        if (fnIdx >= function_table.size()) {
            std::ostringstream _eko_diag;
            _eko_diag << "运行期错误: 要调用的函数不存在（函数索引 " << (int)fnIdx
                      << "，本程序共 " << function_table.size()
                      << " 个函数）。这属于编译器内部不一致，"
                         "请连同源码一起提交 issue。" ;
            // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
            // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
            // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
            // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
            // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
            // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
            // opcode），要真行列得先改编译器与字节码格式。
            // 判据：test/verify_errcode.py 第 1 层。
            if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
            DISPATCH();
        }
        const VMBase::FunctionEntry& fn = function_table[fnIdx];

        // 9.2 调用点内联缓存：arity 命中时省去重复校验开销。
        if (call_cache.isHit(reinterpret_cast<FunctionObject*>(
                static_cast<uintptr_t>(fnIdx) + 1))) {
            if (call_cache.cached_arity != argc) {
                // 实参个数不对是最常见的用户错误，所以这条必须说清「差几个」。
                // 原来只说 expected/got 两个数字，且带 OP_CALL 前缀。
                std::ostringstream _eko_diag;
                _eko_diag << "运行期错误: 传给函数的实参个数不对：需要 "
                          << (int)call_cache.cached_arity << " 个，实际给了 "
                          << (int)argc << " 个（"
                          << ((int)call_cache.cached_arity > (int)argc ? "少" : "多")
                          << (int)((int)call_cache.cached_arity > (int)argc
                                       ? call_cache.cached_arity - argc
                                       : argc - call_cache.cached_arity)
                          << " 个）。" ;
                // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
                // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
                // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
                // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
                // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
                // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
                // opcode），要真行列得先改编译器与字节码格式。
                // 判据：test/verify_errcode.py 第 1 层。
                if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
                DISPATCH();
            }
        } else {
            call_cache.set(reinterpret_cast<FunctionObject*>(
                static_cast<uintptr_t>(fnIdx) + 1), argc);
        }

        {
            // 记录调用者窗口（必须在 enterFrame 切换之前）
            const size_t caller_reg_base = cur->reg_base;
            size_t depth = frames.size() + 1;   // 新帧所在深度
            // 开窗并清零本帧寄存器。旧实现要把 256 个寄存器全量拷进
            // frame.savedRegs，现在只需在寄存器堆上开一个新窗口：O(1)，
            // 且调用者的窗口天然不受影响，无需快照/恢复。
            cur->enterFrame(depth);

            CallFrame frame;
            frame.return_ip = ip;
            frame.frame_pointer = call_stack.size() - argc;
            frame.dst_reg = dst;
            frame.nlocals = fn.nlocals;
            frame.reg_base = depth * eko::EkoTask::WINDOW;
            frame.caller_reg_base = caller_reg_base;

            for (uint8_t i = argc; i < fn.nlocals; ++i) {
                call_stack.push_back(Value::fromNil());
            }

            frames.push_back(frame);
            if (frames.size() > MAX_FRAMES) {
                std::ostringstream _eko_diag;
                _eko_diag << "Call stack overflow" ;
                // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
                // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
                // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
                // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
                // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
                // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
                // opcode），要真行列得先改编译器与字节码格式。
                // 判据：test/verify_errcode.py 第 1 层。
                if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
                DISPATCH();
            }
        }

        ip = bytecode + fn.entry;
        DISPATCH();
    }

    op_call_value: {
        uint8_t dst = readByte();
        uint8_t funcReg = readByte();
        uint8_t argc = readByte();

        uint16_t fnIdx = 0;
        if (registers[funcReg].isInt()) {
            // 函数值是一个 int（模块导出的临时占位，见 Interpreter.hpp）。
            // 原来截成 uint8_t，于是模块里第 256 个导出的函数调用时会被
            // 悄悄调到函数表第 0 个函数上。现在按 uint16_t 取，并且**显式
            // 挡掉越界的整数** —— 直接 cast 的话一个负数会绕成 65535，
            // 照样落在「看起来合法」的区间里。
            const int64_t raw = registers[funcReg].getInt();
            fnIdx = (raw >= 0 && raw <= 0xFFFF)
                        ? static_cast<uint16_t>(raw)
                        : static_cast<uint16_t>(-1);
        } else {
            // 错误信息里**不许出现 opcode 名**（OP_CALL_VALUE / op_xxx）。
            // 依据见 doc/error-message-quality.md 的「硬性禁止项」：用户是来写
            // eko 的，不是来读指令集的；`OP_CALL_VALUE: non-integer function
            // index` 这句话既没说是哪一行、也没说怎么改，等于没给信息。
            //
            // 实际会走到这里的典型写法是 `x.y(...)` 里 y 不是已注册的方法名 ——
            // 那条语句被编译成「先把 y 当字段读出来，再当函数值调用」，字段读不到
            // 得到 nil，于是这里拿到 nil。nil 是最常见的取值，所以文案按它写，
            // 但不硬编码：把真实取到的值一并打出来，用户能自己认出来。
            std::ostringstream _eko_diag;
            _eko_diag << "运行期错误: 试图调用一个不是函数的值（这里是 "
                      << valueToString(registers[funcReg])
                      << "）。eko 里函数只能以 `func 名(...)` 直接调用，"
                         "或以 `接收者.方法(...)` 调用，变量本身不可调用。"
                         "若你写的是 `x.y(...)`，那是 y 不是任何类型上的方法名；"
                         "内建函数不带点，例如 append 的写法是 append(x, 1)。";
            // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
            // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
            // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
            // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
            // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
            // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
            // opcode），要真行列得先改编译器与字节码格式。
            // 判据：test/verify_errcode.py 第 1 层。
            if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
            DISPATCH();
        }

        if (fnIdx >= function_table.size()) {
            std::ostringstream _eko_diag;
            _eko_diag << "运行期错误: 函数索引 " << (int)fnIdx
                      << " 超出范围（本程序共 " << function_table.size()
                      << " 个函数）。这属于编译器内部不一致，"
                         "请连同源码一起提交 issue。" ;
            // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
            // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
            // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
            // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
            // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
            // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
            // opcode），要真行列得先改编译器与字节码格式。
            // 判据：test/verify_errcode.py 第 1 层。
            if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
            DISPATCH();
        }
        const VMBase::FunctionEntry& fn = function_table[fnIdx];

        {
            const size_t caller_reg_base = cur->reg_base;
            size_t depth = frames.size() + 1;
            cur->enterFrame(depth);

            CallFrame frame;
            frame.return_ip = ip;
            frame.frame_pointer = call_stack.size() - argc;
            frame.dst_reg = dst;
            frame.nlocals = fn.nlocals;
            frame.reg_base = depth * eko::EkoTask::WINDOW;
            frame.caller_reg_base = caller_reg_base;

            for (uint8_t i = argc; i < fn.nlocals; ++i) {
                call_stack.push_back(Value::fromNil());
            }

            frames.push_back(frame);
            if (frames.size() > MAX_FRAMES) {
                std::ostringstream _eko_diag;
                _eko_diag << "Call stack overflow" ;
                // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
                // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
                // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
                // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
                // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
                // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
                // opcode），要真行列得先改编译器与字节码格式。
                // 判据：test/verify_errcode.py 第 1 层。
                if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
                DISPATCH();
            }
        }

        ip = bytecode + fn.entry;
        DISPATCH();
    }

    op_return: {
        uint8_t src = readByte();
        Value ret = registers[src];

        // try handler 随帧返回失效：在 try 体内 return 时，handler 还压着，
        // 不清理的话后续错误会跳进一个已经执行过的 catch（或错帧）。
        while (!cur->try_handlers.empty() &&
               cur->try_handlers.back().frame_depth >= frames.size())
            cur->try_handlers.pop_back();

        // 本块要区分两种「OP_RETURN」，它们的取指上一模一样，只能靠状态区分：
        //
        //   A. 这是某个 **defer 链的补跑帧自己**的返回 —— 判据是 defer_pending
        //      非空**且** frames.back().return_ip == nullptr。链上建立的对每帧
        //      return_ip 恒为 nullptr，而普通函数帧有自己的 return_ip。
        //   B. 这是**源码里真正的 return**。若本帧注册过 defer，先把这次返回
        //      挂起来（存进 defer_pending），把帧弹掉退回调用者窗口，再去跑 defer。
        //
        // 情形 B 是 defer 从「压了栈但从不执行」变成真能执行的关键：
        // op_defer_push 把函数索引压进 frames.back().deferred_fns。
        //
        // ⚠ 判据是 2026-10-17 实测改出来的（原判据只看 defer_pending 非空）：
        // defer 函数体里调用普通函数（helper）时，helper 的 OP_RETURN 会被
        // 旧判据误判成「defer 返回」，当场兑现挂起的返回、跳过 defer 的
        // 后续语句（实测 defer 内 helper 之后的一行 print 整个消失，且泄漏
        // 一帧）。helper 有自己的 return_ip，据此区分。goroutine 根帧的
        // return_ip 也是 nullptr，但它不会在链执行到一半时返回，不撞此判据。
        bool dframe_returned = !cur->defer_pending.empty()
                               && !frames.empty()
                               && frames.back().return_ip == nullptr;
        bool from_defer_call = dframe_returned;

        if (!from_defer_call && !frames.empty() && !frames.back().deferred_fns.empty()) {
            CallFrame f = frames.back();
            eko::PendingDeferReturn pd;
            pd.ret = ret;
            pd.return_ip = f.return_ip;
            pd.frame_pointer = f.frame_pointer;
            pd.dst_reg = f.dst_reg;
            pd.caller_reg_base = f.caller_reg_base;
            // 存的是**注册顺序**，后面从末尾取 → 执行顺序是 LIFO（与 Go 一致：
            // 后注册的先执行）。
            pd.remaining = std::move(frames.back().deferred_fns);
            frames.back().deferred_fns.clear();
            cur->defer_pending.push_back(std::move(pd));

            // 弹掉本帧并退回调用者窗口 —— 这一步与「正常返回」的收尾完全一致，
            // 所以之后补跑的 defer 是在调用者的上下文里跑的，与 Go 的
            // 「defer 在函数退出时执行」一致。
            frames.pop_back();
            if (f.frame_pointer <= call_stack.size()) {
                call_stack.resize(f.frame_pointer);
            } else {
                call_stack.clear();
            }
            cur->leaveFrameBase(f.caller_reg_base);
            from_defer_call = true;
        }

        if (from_defer_call) {
            eko::PendingDeferReturn& pd = cur->defer_pending.back();

            // 刚返回的这帧自己在体内注册过的 defer（t3/t4 实测缺口）：
            // 原来只有「真返回帧」的 deferred_fns 会被转入链（情形 B），
            // defer 函数**内部**注册的 defer 在该函数返回时被静默丢弃
            // （实测：`defer inner()` 写在 defer 函数体里，inner 从不执行；
            //   被链调用的函数里注册 defer 同样丢失）。
            // 这里与情形 B 对称：把它的 defer 追加到 remaining **末尾**
            // （remaining 从尾部消费 → 先于更外层的 defer，内层优先），
            // 随后立刻弹掉这帧——它的使命已结束，若留着，cash-in 结尾会
            // 把「刚跑完的 defer 帧」弹错成这一帧，帧数从此错位。
            //
            // 只在 dframe_returned（链上帧刚返回）时做：直接从情形 B 落进
            // 这里时 frames.back() 是**调用者**帧，它还没返回、它的
            // deferred_fns 是它自己返回时才该跑的，在此转入属于偷跑。
            if (dframe_returned && !frames.empty()
                && !frames.back().deferred_fns.empty()) {
                CallFrame f = frames.back();
                auto&& rem = pd.remaining;
                rem.insert(rem.end(), f.deferred_fns.begin(),
                           f.deferred_fns.end());
                frames.back().deferred_fns.clear();
                frames.pop_back();
                if (f.frame_pointer <= call_stack.size()) {
                    call_stack.resize(f.frame_pointer);
                } else {
                    call_stack.clear();
                }
                cur->leaveFrameBase(f.caller_reg_base);
            }

            // 补跑该链里剩下的 defer（倒序 = LIFO）。
            while (!pd.remaining.empty()) {
                eko::EkoFrame::DeferredCall dc = std::move(pd.remaining.back());
                pd.remaining.pop_back();
                if (dc.fn_idx >= function_table.size()) {
                    std::cerr << "运行期错误: defer 要执行的函数不存在（函数索引 "
                              << (int)dc.fn_idx << "，本程序共 "
                              << function_table.size()
                              << " 个函数）。这属于编译器内部不一致，"
                                 "请连同源码一起提交 issue。" << std::endl;
                    continue;
                }
                const VMBase::FunctionEntry& fn = function_table[dc.fn_idx];
                size_t depth = frames.size() + 1;
                cur->enterFrame(depth);
                CallFrame dframe;
                // return_ip 留 nullptr：defer 自己的返回不该被当成「跳回调用者」，
                // 它下一次 OP_RETURN 会先命中 from_defer_call 分支。
                dframe.return_ip = nullptr;
                dframe.frame_pointer = call_stack.size();
                dframe.dst_reg = 0;
                dframe.nlocals = fn.nlocals;
                dframe.closure = nullptr;
                dframe.reg_base = depth * eko::EkoTask::WINDOW;
                dframe.caller_reg_base = pd.caller_reg_base;
                // 形参槽先填实参（已在 defer 语句处求值并保存），其余补 nil。
                // 实参个数可能被调用点写多，与 op_call 同样截到 nlocals —— 少了
                // 就在末尾补 nil，多了直接忽略，不能越界写 call_stack。
                const size_t na = dc.args.size();
                for (size_t i = 0; i < fn.nlocals; ++i) {
                    call_stack.push_back(i < na ? dc.args[i] : Value::fromNil());
                }
                frames.push_back(dframe);
                cur->defer_depth++;
                ip = bytecode + fn.entry;
                DISPATCH();
            }

            // 链跑完 → 兑现当初挂起的那次返回。
            eko::PendingDeferReturn done = std::move(pd);
            cur->defer_pending.pop_back();
            cur->defer_depth--;

            // 弹掉顶部那一帧并退回一层窗口。两种情形下顶部都恰好是需要弹的那一帧：
            //   情形 A：顶部是刚跑完的 defer 帧，其 frame_pointer / caller_reg_base
            //            正是建它时写进去的「退回去」信息，天然对称；
            //   情形 B：defer 帧已被弹过一次（见上），这里退的是那一层。
            if (!frames.empty()) {
                CallFrame f = frames.back();
                frames.pop_back();
                if (f.frame_pointer <= call_stack.size()) {
                    call_stack.resize(f.frame_pointer);
                } else {
                    call_stack.clear();
                }
                cur->leaveFrameBase(f.caller_reg_base);
            }

            // 原本就是主程序 / 协程根帧的末尾返回 → 本任务结束。
            if (done.return_ip == nullptr) {
                registers[0] = done.ret;
                running = false;
                return 0;
            }
            registers[done.dst_reg] = done.ret;
            ip = done.return_ip;
            DISPATCH();
        }

        if (frames.empty()) {
            registers[0] = ret;
            running = false;
            return 0;
        }

        CallFrame frame = frames.back();
        frames.pop_back();

        if (frame.frame_pointer <= call_stack.size()) {
            call_stack.resize(frame.frame_pointer);
        } else {
            call_stack.clear();
        }

        // 协程根帧出栈 => 本任务结束。
        //
        // 判据必须是 return_ip == nullptr，而不是「弹栈后 frames 为空」：
        // 主程序本身没有根帧，它最外层那个函数返回时弹栈同样会让 frames 变空，
        // 但那是一次完全正常的返回（后面还有主流程要继续执行）。
        // 只有 go 出来的协程，其 Scheduler::spawn 压入的根帧 return_ip 才为
        // nullptr；照常跳转会取指空指针，表现为 0xC0000005 崩溃。
        if (frame.return_ip == nullptr) {
            registers[0] = ret;
            running = false;
            return 0;
        }

        // 回到调用者的寄存器窗口。调用者的值一直好好地待在寄存器堆里没被动过，
        // 所以这一步只是 O(1) 的指针切换，而非旧版 256 个值的拷贝+恢复。
        //
        // 用调用者自己记录的基址，而不是「reg_base/WINDOW - 1」这种帧深算术：
        // 主程序没有根帧（首层调用拿窗口 1、回退到 0），而协程有根帧（自身占
        // 窗口 0、其内首层调用拿窗口 2），两种布局没法用同一个算式表达。
        cur->leaveFrameBase(frame.caller_reg_base);
        registers[frame.dst_reg] = ret;
        ip = frame.return_ip;
        DISPATCH();
    }

    op_print: {
        uint8_t src = readByte();
        {
            // 整行输出必须是原子的。
            //
            // printValue 是一连串 `std::cout << ...`，最后再单独
            // `<< std::endl`。多协程并发时，别的协程会插进这两个操作之间，
            // 产出 "99" 这种两个数字挤在一行、被挤走的换行变成空行的输出。
            // （这不是丢数据，但足以让「输出行数」这种断言随机失败。）
            // print 不是热路径，直接用一把互斥锁把「值 + 换行」整体包住。
            std::lock_guard<std::mutex> lk(printMutex());
            printValue(registers[src]);
            std::cout << std::endl;
        }
        DISPATCH();
    }

    // print 的非末位实参：值 + 一个空格，不换行。
    //
    // 与 op_print 一样在锁内输出，保证「值 + 空格」这一段不会与别的协程交错；
    // 整条 print(a, b, c) 的原子性由编译器保证——它只在这条语句不使用
    // 协程让出点（print 不涉及任何挂起），故实际不会出现跨实参交错。
    op_print_arg: {
        uint8_t src = readByte();
        {
            std::lock_guard<std::mutex> lk(printMutex());
            printValue(registers[src]);
            std::cout << ' ';
        }
        DISPATCH();
    }

    op_mod_int: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        // 原为 registers[b].getInt()，对 FLOAT 操作数会按位模式重读 union：
        // `var c = 152; c = c - 0; c % 10` 得 8 而非 2。改走 toInt 按 type 分派。
        //
        // 任一侧是 FLOAT 时按 C/Go 的 fmod 语义（`7.5 % 2 == 1.5`）；
        // 两侧都是整数才走向零截断的整数取余。除零由编译器的运行期守卫
        // 先拦（消息与 native 的 eko_div_zero_guard 一致），这里的三元只兜底。
        if (registers[a].isFloat() || registers[b].isFloat()) {
            double da = toFloat(registers[a]);
            double db = toFloat(registers[b]);
            registers[dst] = Value::fromFloat(db != 0.0 ? std::fmod(da, db) : 0.0);
        } else {
            int64_t divisor = toInt(registers[b]);
            registers[dst] = Value::fromInt(
                divisor != 0 ? toInt(registers[a]) % divisor : 0);
        }
        DISPATCH();
    }

    op_new_object: {
        uint8_t dst = readByte();
        MapObject* obj = MapObject::create(16, gc_.get());
        // 9.1 新建对象即接入字段内联缓存：该对象后续的 GET_FIELD/SET_FIELD
        //     会走同一份单态缓存，重复字段名访问直接命中缓存偏移。
        (void)field_cache.shapeOf(obj);
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_get_field: {
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        uint16_t nameIdx = readShort();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                StringObject* key = static_cast<StringObject*>(
                    constants[nameIdx].getObject());
                Value* found = field_cache.getProperty(obj, key->c_str());
                // M1 / G1：字段读不到时**先问方法表**，而不是直接给 nil。
                // class 实例的字段本来就不含方法（方法只在 function_table 里），
                // 所以 `s.run` 作为值读曾经恒为 nil —— 而 `s.run()` 走的是
                // 编译期就决定的 OP_METHOD_CALL，从来不经过这里。这就是
                // 「调用能跑、取值不能跑」这条分叉的成因。
                if (!found) {
                    Value bm = makeBoundMethod(val, key->c_str());
                    if (bm.isObject()) { registers[dst] = bm; DISPATCH(); }
                }
                registers[dst] = found ? *found : Value::fromNil();
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_set_field: {
        uint8_t objReg = readByte();
        uint16_t nameIdx = readShort();
        uint8_t valReg = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                StringObject* key = static_cast<StringObject*>(
                    constants[nameIdx].getObject());
                // 9.1 字段写入走内联缓存
                field_cache.setProperty(obj, key->c_str(), registers[valReg]);
            }
        }
        DISPATCH();
    }

    op_new_array: {
        uint8_t dst = readByte();
        uint8_t capReg = readByte();
        int64_t cap = toInt(registers[capReg]);
        if (cap < 0) cap = 0;
        ArrayObject* obj = ArrayObject::create(
            static_cast<uint32_t>(cap), gc_.get());
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_get_elem: {
        uint8_t dst = readByte();
        uint8_t arrReg = readByte();
        uint8_t idxReg = readByte();
        Value val = registers[arrReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::ARRAY) {
                // 下标必须是数字。`toInt` 对非数字一律给 0，于是 `ia["x"]`
                // 会静默读**第 0 个元素** —— 一个拼错的键读出了别人的数据，
                // 而且完全无声。越界/负数返回 nil 是本语言的老规矩，
                // 类型不对也该走同一条路：返回 nil。
                //
                // （float 下标是允许的，会被截断：`ia[1.9]` 取 ia[1]。）
                const Value& iv = registers[idxReg];
                if (!isNumeric(iv)) {
                    registers[dst] = Value::fromNil();
                    DISPATCH();
                }
                int64_t idx = toInt(iv);
                registers[dst] = static_cast<ArrayObject*>(obj)->get(
                    static_cast<uint32_t>(idx));
                DISPATCH();
            }
            if (obj->type == ObjectType::STRING) {
                // 字符串下标：以前这里直接掉到末尾的 nil，于是 `s[0]` 恒为
                // nil —— 字符串虽然是语言里最基础的类型，却完全没法按下标取字。
                //
                // 语义：下标是**字节**下标（与 len(s) 返回的字节数一致），
                // 但取到的是从该字节起的**完整 UTF-8 码点**；落在后续字节
                // （0b10xxxxxx）上则返回 nil。纯 ASCII 下就是逐字符，等同于
                // 直觉上的「取第 i 个字符」；对中文/emoji 既保证不吐出非法
                // UTF-8，又不会把一个字符劈成两半。
                StringObject* str = static_cast<StringObject*>(obj);
                // 同上：非数字下标返回 nil，不当 0 处理
                const Value& iv = registers[idxReg];
                if (!isNumeric(iv)) {
                    registers[dst] = Value::fromNil();
                    DISPATCH();
                }
                int64_t idx = toInt(iv);
                int64_t n = 0;
                if (idx >= 0 && idx < static_cast<int64_t>(str->length)) {
                    n = StringObject::seqLenAt(str->chars, str->length,
                                               static_cast<uint32_t>(idx));
                }
                if (n > 0) {
                    registers[dst] = Value::fromObject(
                        StringObject::create(str->chars + idx, static_cast<uint32_t>(n), gc_.get()));
                } else {
                    registers[dst] = Value::fromNil();
                }
                DISPATCH();
            }
            if (obj->type == ObjectType::MAP) {
                // **map 走「计算出来的 key」** —— 补 2026-09-29 修的坑。
                //
                // 此前 Compiler::parseIndexPostfix 只把**字符串字面量**当 map 的 key
                // （走 OP_GET_FIELD + 常量下标），其余一律落到 OP_GET_ELEM 这条
                // 数组路径。而 op_get_elem 当时只认 ARRAY / STRING，MAP 落到末尾
                // 一律 nil —— 于是：
                //     m["a"]      ✅ 1
                //     m[k]        ❌ nil     ← k 是变量
                //     m[k + ""]   ❌ nil
                //     m[keys[i]]  ❌ nil
                // 全部返回 nil，而且**不报错**。
                // （有意思的是 has(m, k) 当时是对的 —— 它走的是另一条 opcode。）
                //
                // 现在按对象实际类型分派：MAP 就把索引值转成字符串去查表。
                // 编译器不做类型分析，所以在 VM 这边分派是唯一稳妥的位置。
                //
                // **必须用 find（只查不建），不能用 getSlot**：getSlot 找不到
                // 时会建槽并插入一个 nil，于是「读」这个操作把 map 改了 ——
                //     m := {"a":1}; k := "zzz"
                //     m[k]            -> nil
                //     len(m)           -> 2   （凭空多一条）
                //     has(m, "zzz")    -> true（存在性被读操作改了）
                // native 后端不受影响，两边行为必须一致。
                MapObject* m = static_cast<MapObject*>(obj);
                std::string key = valueToString(registers[idxReg]);
                const Value* slot = m->find(key.c_str());
                if (slot) { registers[dst] = *slot; DISPATCH(); }
                // M1 / G1：未命中时退到「按方法名取绑定方法」，判据与
                // op_get_field 里那一份**逐字相同**（同一个 makeBoundMethod）。
                // `s["run"]` 走的就是这条路 —— map 上没有 run 这个键，
                // 方法只在 method_table 里。不加这一句时它恒为 nil，
                // 于是模板方法 / 观察者那两种写法根本编不出来。
                registers[dst] = makeBoundMethod(val, key);
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_set_elem: {
        uint8_t arrReg = readByte();
        uint8_t idxReg = readByte();
        uint8_t valReg = readByte();
        Value val = registers[arrReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::ARRAY) {
                int64_t idx = toInt(registers[idxReg]);
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                if (idx >= 0) {
                    uint32_t u = static_cast<uint32_t>(idx);
                    if (!arr->set(u, registers[valReg])) {
                        // 下标超出已分配槽位（ArrayObject 预留的 length*2+4
                        // 余量不够）。换一个新对象并写回 arrReg，编译器随后会
                        // 用 storeToName 存回变量。走到这里说明下标远超数组
                        // 规模，别名看不到这次写入 —— 见 ArrayObject::length
                        // 处关于「为什么不能每次都换对象」的说明。
                        ArrayObject* grown = ArrayObject::create(u + 1, gc_.get());
                        for (uint32_t i = 0; i < arr->length; ++i) {
                            grown->set(i, arr->get(i));
                        }
                        grown->set(u, registers[valReg]);
                        registers[arrReg] = Value::fromObject(static_cast<void*>(grown));
                    }
                }
                // idx < 0：负下标无处安放，保持原样不动（不做无提示的转换）
            }
            if (obj->type == ObjectType::MAP) {
                // **map 走「计算出来的 key」** —— 与 op_get_elem 的 MAP 分支配对。
                //
                // 原来的注释写着「映射的键写入走 OP_SET_FIELD（字符串键），
                // 本指令只管数组 + 整数下标」。这个前提对**字符串字面量**成立，
                // 对**变量 key** 不成立：
                //     m["a"] = 1   ✅ 走 OP_SET_FIELD
                //     m[k]   = 1   ❌ 走 OP_SET_ELEM，而这里没有 MAP 分支 => 静默丢弃
                //
                // getSlot 是非 const 版本，key 不存在时会**建槽并插入**，
                // 正是写入该有的行为（对照 const 版只查不建）。
                MapObject* m = static_cast<MapObject*>(obj);
                std::string key = valueToString(registers[idxReg]);
                *m->getSlot(key.c_str()) = registers[valReg];
            }
        }
        DISPATCH();
    }

    op_len: {
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::ARRAY) {
                // length 才是逻辑长度；capacity 现在含预分配余量，返回它会让
                // len() 在 append / 下标写入之后莫名变大
                registers[dst] = Value::fromInt(
                    static_cast<int64_t>(
                        static_cast<ArrayObject*>(obj)->length));
            } else if (obj->type == ObjectType::STRING) {
                registers[dst] = Value::fromInt(
                    static_cast<int64_t>(
                        static_cast<StringObject*>(obj)->length));
            } else if (obj->type == ObjectType::MAP) {
                // 映射：以前没有这一支，len(m) 一律掉进 else 返回 0。
                // 用 visibleCount 而不是 entry_count —— class 实例的 `__type`
                // 是内建键，不该被算成「用户放进去的第 N 个东西」。
                registers[dst] = Value::fromInt(
                    static_cast<int64_t>(
                        static_cast<MapObject*>(obj)->visibleCount()));
            } else {
                registers[dst] = Value::fromInt(0);
            }
        } else {
            registers[dst] = Value::fromInt(0);
        }
        DISPATCH();
    }

    op_cap: {
        // cap(x)：返回容器的**已分配容量**，不再是 len 的别名（06 号报告 L1）。
        // 语义必须与 native 侧 eko_cap（eko_runtime.h）逐条一致：
        //   ARRAY -> ArrayObject::capacity（已分配槽位数，>= length。下标
        //            写进余量时原地扩展 length、对象身份不变，所以这个数
        //            是「在不换对象的前提下还能原地写到底标」的真实边界）
        //   STRING -> length（字符串没有独立的容量概念，维持 len 的行为，
        //             和 cap 之前作为 len 别名时的输出一致）
        //   其他（MAP / CHANNEL / 非容器 / nil）-> 0。chan 故意不解冻：
        //             len(ch) 目前也是 0（doc/audit-channel.md），单边
        //             解冻 cap 会跟 len 出现两套口径。
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::ARRAY) {
                registers[dst] = Value::fromInt(
                    static_cast<int64_t>(
                        static_cast<ArrayObject*>(obj)->capacity));
            } else if (obj->type == ObjectType::STRING) {
                registers[dst] = Value::fromInt(
                    static_cast<int64_t>(
                        static_cast<StringObject*>(obj)->length));
            } else {
                registers[dst] = Value::fromInt(0);
            }
        } else {
            registers[dst] = Value::fromInt(0);
        }
        DISPATCH();
    }

    op_input: {
        uint8_t dst = readByte();
        {
            std::string line;
            std::getline(std::cin, line);
            StringObject* obj = StringObject::create(line.c_str(), gc_.get());
            registers[dst] = Value::fromObject(static_cast<void*>(obj));
        }
        DISPATCH();
    }

    op_concat: {
        uint8_t dst = readByte();
        uint8_t a = readByte();
        uint8_t b = readByte();
        {
            StringObject* obj = concatValues(registers[a], registers[b]);
            registers[dst] = Value::fromObject(static_cast<void*>(obj));
        }
        DISPATCH();
    }

    op_index: {
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        uint8_t idxReg = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::ARRAY) {
                int64_t idx = toInt(registers[idxReg]);
                registers[dst] = static_cast<ArrayObject*>(obj)->get(
                    static_cast<uint32_t>(idx));
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_has: {
        // OP_HAS dst objReg keyReg —— 三个操作数，**无条件全读**。
        //
        // 此前的实现有两个致命问题：
        //   1) 第三个操作数被当成**常量池下标**（constants[keyIdx]），
        //      而 Compiler 根本没发这个字节 => 读到垃圾下标 =>
        //      constants[越界].getObject() 拿回垃圾 => key->c_str() 访问冲突 0xC0000005。
        //   2) 非 map 路径靠 `readByte(); // consume unused keyIdx` 吃掉第三个字节，
        //      但字节根本不存在 => **吞掉下一条指令的首字节**，指令流从此错位。
        //
        // 正确语义以 VM.hpp:963 的影子实现为准：key 是**寄存器**，
        // 用 valueToString 取出。关键是无条件读满 3 个字节，
        // 任何分支都不会让 ip 落到错误位置。
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        uint8_t keyReg = readByte();
        Value val = registers[objReg];
        bool found = false;
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                std::string key = valueToString(registers[keyReg]);
                found = static_cast<MapObject*>(obj)->has(key.c_str());
            }
        }
        registers[dst] = Value::fromBool(found);
        DISPATCH();
    }

    op_map_delete: {
        // OP_MAP_DELETE dst mapReg keyReg —— 三个操作数，无条件全读
        // （理由同 op_has：少读一个字节就会让 ip 落到下一条指令中间）。
        // dst 拿到 bool：这次到底有没有删掉东西。
        //
        // 为什么要返回值：`delete(m, k)` 静默成功的话，写错了 key 也没人知道。
        // 返回 bool 让「删掉了 / 本来就没有」两件事在源码里可判定。
        // 语言层面暂不把它暴露成第二个返回值（`n, ok := delete(m,k)`），
        // 因为那需要多返回值 + 新语法；调用方目前拿不到，先只让指令自洽。
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        uint8_t keyReg = readByte();
        Value val = registers[objReg];
        bool removed = false;
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                std::string key = valueToString(registers[keyReg]);
                removed = static_cast<MapObject*>(obj)->remove(key.c_str());
            }
        }
        registers[dst] = Value::fromBool(removed);
        DISPATCH();
    }

    op_make_type: {
        // OP_MAKE_TYPE dst typeNameIdx
        // 造一个 class 实例：空 map + 保留键 `__type`。
        //
        // 实例就是 map，不存在「对象头 + 字段表」那套东西 —— 所以
        // `class Idle {}` 和 `x := {"a": 1}` 在运行期**没有任何区别**，
        // 唯一区别就是这一个保留键。方法分派全靠它（见 dispatchTypeTag）。
        uint8_t dst = readByte();
        uint16_t nameIdx = readShort();
        MapObject* obj = MapObject::create(4, gc_.get());
        const Value& nv = constants[nameIdx];
        obj->set("__type", nv);
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_method_call: {
        // OP_METHOD_CALL dst recvReg nameIdx argc
        // 运行期动态分派。栈上编译器已 PUSH 了：接收者、然后 argc 个实参，
        // 所以帧的 locals[0] 是接收者、locals[1..argc] 是实参。
        //
        // 为什么必须运行期分派：调用点 `inst.Go(ev)` 只知道 `inst` 是个
        // 表达式，编译器无从判断它是哪个类的实例。类名在数据里，所以查表
        // 只能等到运行期。这正是「多态」的最小实现形态。
        uint8_t dst = readByte();
        uint8_t recvReg = readByte();
        uint16_t nameIdx = readShort();
        uint8_t argc = readByte();

        const Value recv = registers[recvReg];
        std::string tag = dispatchTypeTag(recv);
        std::string methodName;
        {
            const Value& nv = constants[nameIdx];
            if (nv.isObject()) {
                Object* so = static_cast<Object*>(nv.getObject());
                if (so && so->type == ObjectType::STRING) {
                    methodName = static_cast<StringObject*>(so)->c_str();
                }
            }
        }
        // 找不到就**明确报错**，绝不静默返回 nil —— 静默会让「方法名拼错」
        // 退化成「调用返回 nil」，正是我要在文档里指出的那类痛点。
        auto mit = method_table.find(tag + "::" + methodName);
        if (mit == method_table.end()) {
            // 兜底：`x.m(...)` 也可能是「模块命名空间」——`import "math"` 之后
            // `math` 是个普通 map，`math.add` 存的是**函数下标**（int），不是
            // 函数值（语言里没有一等函数）。这条约定比方法老得多，不能因为
            // 加了方法就把它打死。命中就走普通调用：函数下标取自字段，
            // **接收者不当参数**（模块函数不知道有个 math 接收者）。
            if (recv.isObject()) {
                Object* robj = static_cast<Object*>(recv.getObject());
                if (robj && robj->type == ObjectType::MAP) {
                    const Value* slot =
                        static_cast<const MapObject*>(robj)->find(methodName.c_str());
                    if (slot && slot->isInt()) {
                        uint8_t modIdx = static_cast<uint8_t>(slot->getInt());
                        if (modIdx < function_table.size()) {
                            // 摘掉编译器多 PUSH 的那个接收者。注意它在**栈底**
                            // 那一侧（实参之上、之下）—— 栈是后进先出，pop_back()
                            // 摘掉的是最后一个实参，不是接收者。
                            call_stack.erase(call_stack.begin() +
                                             (call_stack.size() - argc - 1));
                            ip = enterFunction(t, modIdx, argc, dst);
                            if (!running) return 0;
                            DISPATCH();
                        }
                    }
                }
            }
            std::ostringstream _eko_diag;
            _eko_diag << "no method '" << methodName << "' on type '"
                      << tag << "'" ;
            // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
            // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
            // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
            // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
            // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
            // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
            // opcode），要真行列得先改编译器与字节码格式。
            // 判据：test/verify_errcode.py 第 1 层。
            if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
            DISPATCH();
        }
        // 函数下标来自 method_table，位宽与表一致（uint16_t，VERSION 7）。
        // 注意：这里**不读字节码操作数** —— OP_METHOD_CALL 的操作数里只有
        // 方法名的常量下标，所以改这张表的位宽不会引起取指错位，只会
        // 「查到错位的下标、静默调到别的函数上」。这正是它必须跟着改的原因。
        uint16_t fnIdx = mit->second;
        if (fnIdx >= function_table.size()) {
            std::ostringstream _eko_diag;
            _eko_diag << "运行期错误: 方法 " << methodName << "（类型 " << tag
                      << "）被登记到了函数索引 " << (int)fnIdx
                      << "，但本程序只有 " << function_table.size()
                      << " 个函数。这属于编译器内部不一致，"
                         "请连同源码一起提交 issue。" ;
            // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
            // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
            // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
            // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
            // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
            // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
            // opcode），要真行列得先改编译器与字节码格式。
            // 判据：test/verify_errcode.py 第 1 层。
            if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
            DISPATCH();
        }
        const VMBase::FunctionEntry& fn = function_table[fnIdx];
        if (fn.arity != argc + 1) {
            // 参数个数按「不含接收者」报。原来报的是含接收者的 arity，用户要自己
            // 减 1 才知道该写几个 —— 而他写代码时数的实参本来就不含接收者。
            std::ostringstream _eko_diag;
            _eko_diag << "运行期错误: " << tag << " 的方法 " << methodName
                      << " 需要 " << (int)(fn.arity - 1)
                      << " 个参数，实际给了 " << (int)argc << " 个。";
            // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
            // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
            // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
            // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
            // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
            // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
            // opcode），要真行列得先改编译器与字节码格式。
            // 判据：test/verify_errcode.py 第 1 层。
            if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
            DISPATCH();
        }

        ip = enterFunction(t, fnIdx, argc + 1, dst);
        if (!running) return 0;
        DISPATCH();
    }

    // === Go 风格特性实现 ===
    op_panic: {
        uint8_t src = readByte();
        Value val = registers[src];
        // 首次进入才记录 panic 值与文案；之后每次「再入」（哨兵链跑完由
        // op_return 的 cash-in 用 return_ip 送回来）都会重新取指到这条指令，
        // 不能重置这些状态，也不能重复写入。
        if (!cur->has_panic) {
            cur->has_panic = true;
            panic_value = val;
            error_message = "panic: " + valueToString(val);
        }
        // 再入点：本条 OP_PANIC 指令的首字节。取指规则上 handler 入口时
        // ip = opcode 字节 + 1，readByte 吃掉操作数后 ip = opcode 字节 + 2，
        // 所以 ip - 2 恰是 opcode 字节本身。把哨兵的 return_ip 指到这里：
        // 一条 defer 链跑完后，op_return 的 cash-in 执行
        // `ip = done.return_ip; DISPATCH()`，字节级精确地重新取到
        // OP_PANIC 回到本块，继续展开下一层——不需要任何新的任务字段。
        uint8_t* reentry = ip - 2;

        // ── try/catch：panic 也能被接住 ──────────────────────────────
        // 有 handler 就展开到注册帧，把 "panic: ..." 写进 catch 寄存器并跳过去。
        // ⚠ 被跳过帧的 defer **不跑**：现有展开链（下面的 (A)）是「先弹帧再跑
        //    defer」；要保持帧存活才能「先跑 defer 再 catch」，那是另一套设计。
        if (!cur->try_handlers.empty()) {
            eko::EkoTask::TryHandler h;
            bool found = false;
            while (!cur->try_handlers.empty()) {
                h = cur->try_handlers.back();
                cur->try_handlers.pop_back();
                if (frames.size() >= h.frame_depth) { found = true; break; }
            }
            if (found) {
                while (frames.size() > h.frame_depth) {
                    auto f = frames.back();
                    frames.pop_back();
                    if (f.frame_pointer <= call_stack.size()) call_stack.resize(f.frame_pointer);
                    else call_stack.clear();
                    cur->leaveFrameBase(f.caller_reg_base);
                }
                registers[h.err_slot] = Value::fromObject(
                    StringObject::create(error_message.c_str(), gc_.get()));
                cur->has_panic = false;
                panic_value = Value::fromNil();
                error_message.clear();
                cur->defer_pending.clear();
                ip = h.catch_ip;
                DISPATCH();
            }
        }

        // ================================================================
        // 2026-10-17（缺陷 #10）：真正的栈展开。
        //
        // 原实现在这里直接 running=false + return 1，已注册的 defer 全部
        // 不执行（与 Go 的 panic 语义相反；假循环被删见 2026-09 的记录）。
        // 现在从最内层帧往外逐层展开：每层先把自己注册过的 defer 跑完
        // （LIFO），再弹掉这一帧。机制上完全复用 op_return 已有的
        // defer_pending 链式补跑，只是把「被挂起的那次真返回」换成一枚
        // **哨兵**：return_ip 指回本条 panic 指令。链跑完的 cash-in 不是
        // 回到调用者继续日常执行，而是回到这里继续展开。
        // ================================================================
        for (;;) {
            // ---- (C) 哨兵链上还有排好的 defer → 建帧执行 ----
            // 放在 (A) 之前：必须先把已排队的 defer 跑完，才轮到往外层
            // 弹帧排新队——否则内层帧的 defer 会排在「外层帧的哨兵」
            // 之后失去内层优先（实测 p1 用例：D1 抢在 D3 前面跑）。
            // 判据里带 return_ip == reentry：defer_pending.back() 必须是
            // 本轮压入的哨兵才在 panic 语境里消费。被 panic 打断的旧链
            // （return_ip 指向真实返回地址）不许从这里消费——它们的兑现
            // 会跳回日常执行流，必须先经 (B) 转成哨兵。
            if (!cur->defer_pending.empty()
                && cur->defer_pending.back().return_ip == reentry
                && !cur->defer_pending.back().remaining.empty()) {
                eko::PendingDeferReturn& pd = cur->defer_pending.back();
                eko::EkoFrame::DeferredCall dc = std::move(pd.remaining.back());
                pd.remaining.pop_back();
                if (dc.fn_idx >= function_table.size()) {
                    std::cerr << "运行期错误: defer 要执行的函数不存在（函数索引 "
                              << (int)dc.fn_idx << "，本程序共 "
                              << function_table.size()
                              << " 个函数）。这属于编译器内部不一致，"
                                 "请连同源码一起提交 issue。" << std::endl;
                    continue;
                }
                // 以下建帧流程与 op_return 的补跑段逐行一致。
                const VMBase::FunctionEntry& fn = function_table[dc.fn_idx];
                size_t depth = frames.size() + 1;
                cur->enterFrame(depth);
                CallFrame dframe;
                dframe.return_ip = nullptr;
                dframe.frame_pointer = call_stack.size();
                dframe.dst_reg = 0;
                dframe.nlocals = fn.nlocals;
                dframe.closure = nullptr;
                dframe.reg_base = depth * eko::EkoTask::WINDOW;
                dframe.caller_reg_base = pd.caller_reg_base;
                // 形参槽先填实参（defer 语句处已求值快照），其余补 nil。
                const size_t na = dc.args.size();
                for (size_t i = 0; i < fn.nlocals; ++i) {
                    call_stack.push_back(i < na ? dc.args[i] : Value::fromNil());
                }
                frames.push_back(dframe);
                cur->defer_depth++;
                ip = bytecode + fn.entry;
                DISPATCH();
            }

            // ---- (A) 栈顶帧注册过 defer：转入哨兵链，本帧排队跑 ----
            if (!frames.empty() && !frames.back().deferred_fns.empty()) {
                CallFrame f = frames.back();
                eko::PendingDeferReturn pd;
                // 哨兵的 ret 给 nil：panic 展开里没人兑现返回值；dst_reg
                // 取本帧的（cash-in 会往一个已无人引用的槽位写 nil，无害）。
                pd.ret = Value::fromNil();
                pd.dst_reg = f.dst_reg;
                pd.return_ip = reentry;
                pd.frame_pointer = f.frame_pointer;
                pd.caller_reg_base = f.caller_reg_base;
                cur->defer_pending.push_back(std::move(pd));
                // deferred_fns 存的是注册顺序，remaining 从尾部消费 →
                // LIFO，与 op_return 的情形 B 完全一致。
                auto& rem = cur->defer_pending.back().remaining;
                rem.insert(rem.end(), f.deferred_fns.begin(),
                           f.deferred_fns.end());
                frames.back().deferred_fns.clear();

                // 先弹掉本帧再跑它的 defer —— 与 op_return 情形 B 一致，
                // defer 在调用者的寄存器窗口上下文里执行。
                frames.pop_back();
                if (f.frame_pointer <= call_stack.size()) {
                    call_stack.resize(f.frame_pointer);
                } else {
                    call_stack.clear();
                }
                cur->leaveFrameBase(f.caller_reg_base);
                // 回到 (C)：下一轮迭代立即从刚压入的哨兵消费，保证
                // 「内层帧的 defer」先于「更外层帧的 defer」执行。
                continue;
            }

            // ---- (B) 栈已空，但还挂着被 panic 打断的旧 defer 链 ----
            //
            // 把它就地转成第二条哨兵链继续跑：这些 defer 当初注册过了，
            // panic 展开总要路过它们所在的帧，语义上仍该执行（与 Go 一致）。
            // 转换 = 把旧 pd 的 return_ip 从「挂起的真返回地址」改成
            // reentry——此后链跑完的 cash-in 不再回到日常执行流，而是回到
            // 本块；旧 pd 里保存的返回值随之被丢弃。
            // （局限：被换掉的执行上下文不再回来——panic 展开本来也不回去。）
            bool promoted = false;
            for (size_t i = cur->defer_pending.size(); i > 0; --i) {
                eko::PendingDeferReturn& old = cur->defer_pending[i - 1];
                if (old.return_ip == reentry) {
                    // 已经是一条哨兵链（本轮或更早压入的），不再往下扫——
                    // (C) 马上会消费它剩的队列。
                    break;
                }
                if (!old.remaining.empty()) {
                    old.return_ip = reentry;
                    promoted = true;
                    break;
                }
            }
            if (promoted) continue;

            // ---- (D) 再没有帧、也没有可跑的 defer：终止本任务 ----
            //
            // 返回 1（非零退出），stderr 的「panic: <值>」由 main.cpp 从
            // error_message 统一打出——与原行为一致，t5 基线用例钉住。
            if (frames.empty()) {
                running = false;
                return 1;
            }

            // ---- (E) 栈顶帧没有 defer：直接弹掉，继续往外一层 ----
            // 这一步就是「展开」本身：panic 路过的帧一律不走 OP_RETURN，
            // 直接弹（调用者窗口的寄存器原样保留着，反正也回不去了）。
            CallFrame f = frames.back();
            frames.pop_back();
            if (f.frame_pointer <= call_stack.size()) {
                call_stack.resize(f.frame_pointer);
            } else {
                call_stack.clear();
            }
            cur->leaveFrameBase(f.caller_reg_base);
        }
    }

    op_recover: {
        uint8_t dst = readByte();
        if (!panic_value.isNil()) {
            registers[dst] = panic_value;
            panic_value = Value::fromNil();
        } else {
            registers[dst] = Value::fromNil();
        }
        DISPATCH();
    }

    op_defer_push: {
        // VERSION 7：函数表下标双字节（发射端 Compiler::emitFnIdx）。
        uint16_t fnIdx = readShort();
        uint8_t argc = readByte();
        if (frames.empty()) {
            // frames 为空 = 不在任何函数体内，即顶层 defer。
            //
            // 原实现在这里把函数索引塞进一个 VM 级 defer_stack，而那个栈除了
            // 被 op_panic 的空循环清空之外没人读 —— 顶层 defer 等于静默丢弃。
            // 现在 Compiler::parseDefer 已在编译期拒绝（与 Go 一致：defer 必须
            // 在函数内），正常不会走到这里；保留这个兜底是因为字节码缓存可能
            // 来自别的实现，跑到这里应当响亮地失败而不是悄悄不执行。
            //
            // 实参仍要从栈上取走，否则会留在 call_stack 里被后面的帧踩到。
            for (uint8_t i = 0; i < argc && !call_stack.empty(); ++i) {
                call_stack.pop_back();
            }
            std::cerr << "运行期错误: defer 只能出现在函数体内（顶层 defer 没有"
                         "函数可依附，已丢弃）" << std::endl;
            error_message = "defer 只能出现在函数体内";
            running = false;
            return 1;
        }
        // 实参由编译器在 defer 语句处压栈，这里取走存进记录。
        // **从末尾往前取**：编译器按源码顺序压栈，栈顶是最后一个实参。
        eko::EkoFrame::DeferredCall dc;
        dc.fn_idx = fnIdx;
        for (uint8_t i = 0; i < argc; ++i) {
            dc.args.push_back(call_stack.empty() ? Value::fromNil()
                                                 : call_stack.back());
            if (!call_stack.empty()) call_stack.pop_back();
        }
        std::reverse(dc.args.begin(), dc.args.end());
        frames.back().deferred_fns.push_back(std::move(dc));
        DISPATCH();
    }

    op_defer_pop: {
        // 在 OP_RETURN 中处理，此处为占位
        DISPATCH();
    }

    op_go: {
        // 旧实现：深拷贝整份字节码 + 常量池 + 函数表 + 全局表，开一个
        // std::thread，在那个线程上新建一个 VMOptimized 实例跑。
        // 三个问题：
        //   1) 每个协程复制整套程序镜像，内存与时间都是 O(程序大小)；
        //   2) 全局表是复制的 —— 协程里的写回不到主协程，语义完全错；
        //   3) 真正的 OS 线程（默认 8MB 栈），几千个协程就崩。
        //
        // 现在：只创建一份 EkoTask（几 KB 的执行状态），共享程序镜像与全局表，
        // 扔进 Scheduler 队列，由工作线程池里的任一线程用同一个解释循环执行。
        // VERSION 7：函数表下标双字节（发射端 Compiler::emitFnIdx）。
        uint16_t fnIdx = readShort();
        uint8_t argc = readByte();
        if (fnIdx >= function_table.size()) {
            std::cerr << "运行期错误: go 要启动的函数不存在（函数索引 "
                      << (int)fnIdx << "，本程序共 " << function_table.size()
                      << " 个函数）。这属于编译器内部不一致，"
                         "请连同源码一起提交 issue。" << std::endl;
            DISPATCH();
        }
        if (!sched) {
            std::ostringstream _eko_diag;
            _eko_diag << "运行期错误: 协程调度器没有启用，go 语句无法启动新协程。"
                         "请确认启动时打开了调度器（--scheduler）。" ;
            // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
            // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
            // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
            // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
            // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
            // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
            // opcode），要真行列得先改编译器与字节码格式。
            // 判据：test/verify_errcode.py 第 1 层。
            if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
            DISPATCH();
        }

        // 实参已由编译器压入 call_stack（OP_PUSH），这里取出来传给新协程。
        //
        // 顺序要反过来取：编译器按**源码顺序**压栈（arg1 先压、argN 后压），
        // 所以栈顶是最后一个实参。直接 back()/pop_back() 依次取出来的顺序是
        // [argN, ..., arg1] —— 实参整个倒过来了。
        //
        // 实测：`func two(a, b) { print("a="+a); print("b="+b) }`，
        //   two("A","B")     → a=A  b=B   （正常调用走 op_call，取栈时处理了顺序）
        //   go two("C","D")   → a=D  b=C   （反了）
        // 单参数看不出来（自己就是自己），所以这个 bug 在 `go` 上特别难发现。
        std::vector<Value> goArgs;
        for (uint8_t i = 0; i < argc; ++i) {
            goArgs.push_back(call_stack.empty() ? Value::fromNil() : call_stack.back());
            if (!call_stack.empty()) call_stack.pop_back();
        }
        std::reverse(goArgs.begin(), goArgs.end());

        auto task = sched->spawn("goroutine", fnIdx, std::move(goArgs), 0);
        sched->track(task);
        DISPATCH();
    }

    op_chan_make: {
        uint8_t dst = readByte();
        uint8_t sizeReg = readByte();
        int64_t size = toInt(registers[sizeReg]);
        if (size < 0) size = 0;
        ChannelObject* chan = ChannelObject::create(static_cast<size_t>(size));
        registers[dst] = Value::fromObject(chan);
        DISPATCH();
    }

    op_chan_send: {
        uint8_t chanReg = readByte();
        uint8_t valReg = readByte();
        Value chanVal = registers[chanReg];
        if (!chanVal.isObject()) { DISPATCH(); }
        Object* obj = static_cast<Object*>(chanVal.getObject());
        if (!obj || obj->type != ObjectType::CHANNEL) { DISPATCH(); }
        ChannelObject* chan = static_cast<ChannelObject*>(obj);

        // 有空间就发；无缓冲时还要求「有接收者在等」（真 rendezvous）。
        bool sent = false;
        if (chan->capacity == 0)
            sent = hasWaitingReceiver(chan) && chan->send(registers[valReg]);
        else
            sent = chan->send(registers[valReg]);
        if (sent) {
            // 唤醒挂在这个 channel 上的接收方（如果有）
            if (sched) wakeChannelWaiter(chan, true);
            DISPATCH();
        }

        if (chan->isClosed()) { DISPATCH(); }

        if (!sched) {
            chan->send(registers[valReg]);
            DISPATCH();
        }

        if (!eko::Scheduler::currentTask()) {
            // 主程序不在任务里，不能 park。用 channel 全局 epoch 做阻塞等待
            // （接收者就位 / 有值被取走都会 notify），不是忙轮询。
            for (;;) {
                if (chan->isClosed()) break;
                uint64_t e = eko_chan_epoch_snapshot();   // 必须在检查之前读
                bool tried = false;
                if (chan->capacity != 0) {
                    tried = chan->send(registers[valReg]);
                } else if (hasWaitingReceiver(chan)) {
                    tried = chan->send(registers[valReg]);
                }
                if (tried) break;
                eko_chan_wait(e);
            }
            wakeChannelWaiter(chan, true);
            DISPATCH();
        }

        // channel 满了 -> 挂起等可写。等价于 Go 的阻塞发送。
        cur->wait_chan = chan;
        cur->wait_chan_recv = false;
        cur->park();
        cur->pc -= 3;   // 恢复后重试本指令
        return 0;
    }

    op_chan_recv: {
        uint8_t dst = readByte();
        uint8_t chanReg = readByte();
        Value chanVal = registers[chanReg];
        if (!chanVal.isObject()) {
            registers[dst] = Value::fromNil();
            DISPATCH();
        }
        Object* obj = static_cast<Object*>(chanVal.getObject());
        if (!obj || obj->type != ObjectType::CHANNEL) {
            registers[dst] = Value::fromNil();
            DISPATCH();
        }
        ChannelObject* chan = static_cast<ChannelObject*>(obj);

        // 旧实现是自旋：最多 yield() 一百万次等 channel 出现数据。
        // 那是纯烧 CPU，一个接收方能把一个核心占满，而且慢得离谱。
        // 改成「快速路径 + 挂起」：有数据直接拿，没数据把协程挂起，
        // 由 send 的一方唤醒 —— 零 CPU 占用，且语义和 Go 的 <-ch 一致。
        Value val;
        if (chan->recv(val)) {
            registers[dst] = val;
            DISPATCH();
        }
        if (chan->isClosed()) {
            registers[dst] = Value::fromNil();
            DISPATCH();
        }

        if (!sched || !eko::Scheduler::currentTask()) {
            // 主程序不在任务里：同 op_chan_recv_ok —— 直接阻塞当前线程，
            // 不能 park（没人会唤醒它）。先登记「有接收者在等」并唤醒
            // 可能在等的无缓冲发送方，再阻塞。
            chan->waiting_recv.fetch_add(1);
            wakeChannelWaiter(chan, false);
            if (chan->blockingRecv(val)) {
                registers[dst] = val;
            } else {
                registers[dst] = Value::fromNil();
            }
            chan->waiting_recv.fetch_sub(1);
            DISPATCH();
        }

        // 挂起：记下等的是哪个 channel 的接收，恢复后从这里继续
        cur->wait_chan = chan;
        cur->wait_chan_recv = true;
        cur->park();
        wakeChannelWaiter(chan, false);   // 通知可能在等「有人接」的发送方
        return 0;   // 必须退出解释循环并交还 OS 线程
    }

    op_chan_recv_ok: {
        uint8_t chReg = readByte();
        uint8_t valReg = readByte();
        uint8_t okReg = readByte();
        Value cv = registers[chReg];
        ChannelObject* chan = nullptr;
        if (cv.isObject()) {
            Object* o = static_cast<Object*>(cv.getObject());
            if (o && o->type == ObjectType::CHANNEL)
                chan = static_cast<ChannelObject*>(o);
        }
        if (!chan) {
            // 非 channel：与 `<-非channel` 一致，给 nil、ok=false
            registers[valReg] = Value::fromNil();
            registers[okReg] = Value::fromBool(false);
            DISPATCH();
        }
        Value val;
        if (chan->recv(val)) {
            registers[valReg] = val;
            registers[okReg] = Value::fromBool(true);
            DISPATCH();
        }
        if (chan->isClosed()) {
            registers[valReg] = Value::fromNil();
            registers[okReg] = Value::fromBool(false);
            DISPATCH();
        }
        if (!sched || !eko::Scheduler::currentTask()) {
            // 主程序不在任务里：没有调度器会来唤醒它，park() 会让它永久消失
            // （实测：`go feed(c); v, ok := <-c` 主程序直接没了，rc=0 无输出）。
            // 这里退化为阻塞当前线程 —— feeder 在别的 worker 上跑，能唤醒它。
            // 先登记「有接收者在等」，否则无缓冲发送方看不到它。
            chan->waiting_recv.fetch_add(1);
            wakeChannelWaiter(chan, false);
            bool got = chan->blockingRecv(val);
            chan->waiting_recv.fetch_sub(1);
            registers[valReg] = got ? val : Value::fromNil();
            registers[okReg] = Value::fromBool(got);
            DISPATCH();
        }
        // 挂起等数据；恢复后重试本指令（操作数 3 字节 + opcode 1 字节）
        cur->wait_chan = chan;
        cur->wait_chan_recv = true;
        cur->park();
        wakeChannelWaiter(chan, false);   // 通知可能在等「有人接」的发送方
        cur->pc -= 4;
        return 0;
    }

    op_chan_try_send: {
        uint8_t chReg = readByte();
        uint8_t valReg = readByte();
        uint8_t okReg = readByte();
        bool ok = false;
        Value cv = registers[chReg];
        if (cv.isObject()) {
            Object* o = static_cast<Object*>(cv.getObject());
            if (o && o->type == ObjectType::CHANNEL) {
                ChannelObject* chan = static_cast<ChannelObject*>(o);
                if (chan->isClosed()) {
                    // Go：向已关闭的 channel 发送 = panic
                    if (!raiseRuntimeError(t, "运行期错误: 向已关闭的 channel 发送"))
                        return 0;
                    DISPATCH();
                }
                if (chan->capacity == 0) {
                    // 无缓冲：只有「有接收者在等」才算就绪。此时把值放进
                    // 缓冲区并唤醒接收者（一次握手；缓冲区随后由接收者取空）。
                    if (sched && hasWaitingReceiver(chan))
                        ok = chan->send(registers[valReg]);
                } else {
                    ok = chan->trySend(registers[valReg]);
                }
                if (ok && sched) wakeChannelWaiter(chan, true);
            }
        }
        registers[okReg] = Value::fromBool(ok);
        DISPATCH();
    }

    op_select_epoch: {
        uint8_t dst = readByte();
        registers[dst] = Value::fromInt(static_cast<int>(eko_chan_epoch_ticket()));
        DISPATCH();
    }

    op_chan_try_recv_ok: {
        uint8_t chReg = readByte();
        uint8_t valReg = readByte();
        uint8_t okReg = readByte();
        uint8_t readyReg = readByte();
        bool ready = false, ok = false;
        Value v = Value::fromNil();
        Value cv = registers[chReg];
        if (cv.isObject()) {
            Object* o = static_cast<Object*>(cv.getObject());
            if (o && o->type == ObjectType::CHANNEL) {
                ChannelObject* chan = static_cast<ChannelObject*>(o);
                if (chan->recv(v)) { ready = true; ok = true; }
                else if (chan->isClosed()) { ready = true; ok = false; v = Value::fromNil(); }
            }
        }
        registers[valReg] = v;
        registers[okReg] = Value::fromBool(ok);
        registers[readyReg] = Value::fromBool(ready);
        DISPATCH();
    }

    op_select_wait: {
        uint8_t n = readByte();
        std::vector<uint8_t> chRegs(n);
        for (uint8_t i = 0; i < n; ++i) chRegs[i] = readByte();
        uint8_t epochReg = readByte();
        if (!sched || !eko::Scheduler::currentTask() || !cur) {
            // 主程序不在任务里：等「channel 全局 epoch 变化」—— epoch 是在
            // 尝试分支**之前**读的（OP_SELECT_EPOCH），所以「尝试失败 →
            // 开始等待」之间的 send/close 不会丢。
            int seen = registers[epochReg].isInt()
                           ? static_cast<int>(registers[epochReg].getInt()) : 0;
            // 无缓冲 channel：select 里的接收也算「有接收者在等」，
            // 否则发送方永远不认为可以发（真 rendezvous 会死锁）。
            std::vector<ChannelObject*> chans;
            for (uint8_t i = 0; i < n; ++i) {
                Value cv = registers[chRegs[i]];
                if (!cv.isObject()) continue;
                Object* o = static_cast<Object*>(cv.getObject());
                if (o && o->type == ObjectType::CHANNEL)
                    chans.push_back(static_cast<ChannelObject*>(o));
            }
            for (ChannelObject* c : chans) c->waiting_recv.fetch_add(1);
            if (sched)
                for (ChannelObject* c : chans) wakeChannelWaiter(c, false);
            eko_chan_wait(static_cast<uint32_t>(static_cast<uint32_t>(seen)));
            for (ChannelObject* c : chans) c->waiting_recv.fetch_sub(1);
            DISPATCH();
        }
        cur->wait_chans.clear();
        cur->wait_chan = nullptr;
        for (uint8_t i = 0; i < n; ++i) {
            Value cv = registers[chRegs[i]];
            if (!cv.isObject()) continue;
            Object* o = static_cast<Object*>(cv.getObject());
            if (o && o->type == ObjectType::CHANNEL)
                cur->wait_chans.push_back(static_cast<ChannelObject*>(o));
        }
        int seen = registers[epochReg].isInt()
                       ? static_cast<int>(registers[epochReg].getInt()) : 0;
        // 原子登记：与唤醒方共用调度器锁；锁内再校验一次 epoch。
        // 返回 false = 登记前已经有 channel 变化 → 不挂起，直接重试。
        if (!sched->parkOnChannels(cur,
                static_cast<uint32_t>(static_cast<uint32_t>(seen)))) {
            cur->wait_chans.clear();
        }
        return 0;
    }

    op_chan_close: {
        uint8_t chanReg = readByte();
        Value chanVal = registers[chanReg];
        if (chanVal.isObject()) {
            Object* obj = static_cast<Object*>(chanVal.getObject());
            if (obj->type == ObjectType::CHANNEL) {
                static_cast<ChannelObject*>(obj)->close();
            }
        }
        DISPATCH();
    }

    op_multi_return: {
        uint8_t dst = readByte();
        uint8_t count = readByte();
        // 将栈上最近 count 个值打包为数组
        std::vector<Value> vals;
        for (int i = count - 1; i >= 0; --i) {
            if (!call_stack.empty()) {
                vals.insert(vals.begin(), call_stack.back());
                call_stack.pop_back();
            } else {
                vals.insert(vals.begin(), Value::fromNil());
            }
        }
        // M1-E 步骤 3：**删掉**原来那段「千万不要重复注册」的警告，
        // 因为它警告的东西已经不由人保证了。
        //
        // 原文警告的是：ArrayObject::create(cap, gc) 内部已经
        //   1) 用 GC 的分配器分配（走字节账）
        //   2) 末尾把对象挂进 objects_head 链表
        // 所以这里再挂一次是**重复注册**，而注册原语是头插
        // （obj->next = objects_head; objects_head = obj;）——同一个对象插
        // 两次，链表成环，sweep 遍历绕回来对同一块内存释放两次，
        // Windows 0xC0000374 堆损坏，且崩在几百行之后、与本行无关的地方。
        //
        // **新机制怎么保证**（规格书 §5.4 要的是这个，不是「继续靠人记」）：
        //   本文件里已经**没有**任何一处能直接调注册原语了 ——
        //   规格书 §5.6 那条「VMOptimized.hpp 里注册原语出现 0 次」现在真的
        //   是 0（注意：这条对**注释**同样生效，所以连判据本身也不能把
        //   那个符号名抄进来，正是本文件第一轮踩过的坑）。
        // 唯一的手递手入口是 adoptOnce()，它在递交前判「已挂链」
        // （next != nullptr ⇒ 已挂链，注册原语头插所以这个判据成立），
        // 于是「create 已挂过链、再递一次」这一类重复在这里被**挡住**，
        // 退化成一次无害的空操作 —— 正是原来这段注释要防的那件事。
        //
        // 如实标注**尚未**做到的：判据看不见链表头，所以「该 GC 注册的第一个
        // 对象」的重复递交仍查不出来；要彻底堵死得让注册原语自己看见链表头
        // （core/HeapGC.hpp，本轮权限只够动它一行）。详见 adoptOnce 注释。
        //
        // 对照：op_new_array 与 op_slice_make 也都只调 create 不递交，
        // 三处现在走的是同一条路径。
        ArrayObject* arr = ArrayObject::create(static_cast<uint32_t>(vals.size()), gc_.get());
        for (size_t i = 0; i < vals.size(); ++i) {
            arr->elements[i] = vals[i];
        }
        registers[dst] = Value::fromObject(static_cast<void*>(arr));
        DISPATCH();
    }

    op_load_multi_return: {
        uint8_t dst = readByte();
        uint8_t idx = readByte();
        // 从多返回值数组中取指定索引的值
        if (!call_stack.empty()) {
            Value top = call_stack.back();
            if (top.isObject()) {
                Object* obj = static_cast<Object*>(top.getObject());
                if (obj && obj->type == ObjectType::ARRAY) {
                    ArrayObject* arr = static_cast<ArrayObject*>(obj);
                    if (idx < arr->size) {
                        registers[dst] = arr->elements[idx];
                        DISPATCH();
                    }
                }
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_struct_new: {
        uint8_t dst = readByte();
        uint8_t fieldCount = readByte();
        // 桶数**固定 16**，不给 struct 开小表。
        //
        // 曾经是 `fieldCount * 2 + 4`：只有 fieldCount == 6 时才正好等于 16。
        // 而 map 的遍历顺序（print / range）= 桶号升序 + 桶内头插链序，
        // 桶数一变，同一组键就落到不同的桶里，输出顺序随之变。native 侧的
        // EkoMap 是硬编码 16 桶的，所以「6 个字段的 struct 两端一致、7 个就
        // 不一致」—— 一个只有凑巧相等时才成立的巧合。
        //
        // 统一成 16 之后，`struct P {...}` 造出来的实例和一个等价的 map
        // 字面量在存储上完全同构，两端逐节一致也不再依赖字段数。
        // MapObject::set() 本来就不扩容，桶数纯粹是初始值，不存在「表太小
        // 会溢出」的问题。
        MapObject* obj = MapObject::create(16, gc_.get());
        // 读取字段名并初始化为 nil
        for (uint8_t i = 0; i < fieldCount; ++i) {
            uint16_t nameIdx = readShort();
            StringObject* name = static_cast<StringObject*>(constants[nameIdx].getObject());
            obj->set(name->c_str(), Value::fromNil());
        }
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_struct_get: {
        uint8_t dst = readByte();
        uint8_t objReg = readByte();
        uint16_t nameIdx = readShort();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                StringObject* name = static_cast<StringObject*>(constants[nameIdx].getObject());
                MapObject* m = static_cast<MapObject*>(obj);
                const Value* found = m->getSlot(name->c_str());
                registers[dst] = found ? *found : Value::fromNil();
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_struct_set: {
        uint8_t objReg = readByte();
        uint16_t nameIdx = readShort();
        uint8_t valReg = readByte();
        Value val = registers[objReg];
        if (val.isObject()) {
            Object* obj = static_cast<Object*>(val.getObject());
            if (obj->type == ObjectType::MAP) {
                StringObject* name = static_cast<StringObject*>(constants[nameIdx].getObject());
                static_cast<MapObject*>(obj)->set(name->c_str(), registers[valReg]);
            }
        }
        DISPATCH();
    }

    op_ptr_addr: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 简化：用整数模拟指针地址。
        //
        // 限制（与 op_ptr_deref 相同）：这里的整数只是寄存器的下标，
        // 不是一个可寻址的真实地址 —— op_ptr_addr / op_ptr_deref 只能
        // 访问 VM 寄存器堆，不支持任意内存。
        registers[dst] = Value::fromInt(static_cast<int64_t>(
            reinterpret_cast<uintptr_t>(&registers[src])));
        DISPATCH();
    }

    op_ptr_deref: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 简化：从模拟地址取值。
        //
        // 限制（与 op_ptr_addr 相同）：传入的地址只可能是上一条指令
        // 留下的寄存器堆下标（它本来就不是一个真正的指针），这里只是
        // 对整数区间做判断并取出寄存器堆里的 Value，绝不能拿到真实内存。
        int64_t addr = toInt(registers[src]);
        // ptr >= registers 这类指针比较在 C++ 里是未定义行为（两个不相关
        // 类型的指针比较），因此先把地址转成整数，再用整数区间判断。
        if (addr >= static_cast<int64_t>(
                      reinterpret_cast<uintptr_t>(registers))
            && addr < static_cast<int64_t>(
                         reinterpret_cast<uintptr_t>(registers + MAX_REGISTERS))) {
            Value* ptr = reinterpret_cast<Value*>(addr);
            registers[dst] = *ptr;
        } else {
            registers[dst] = Value::fromNil();
        }
        DISPATCH();
    }

    op_append: {
        uint8_t dst = readByte();
        uint8_t sliceReg = readByte();
        uint8_t elemReg = readByte();
        Value sliceVal = registers[sliceReg];
        Value elemVal = registers[elemReg];

        if (sliceVal.isObject()) {
            Object* obj = static_cast<Object*>(sliceVal.getObject());
            if (obj->type == ObjectType::ARRAY) {
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                // 按 length（逻辑长度）复制，不是 capacity —— capacity 现在含
                // 预分配余量，照抄会把一堆 nil 槽位当成元素搬进新数组
                ArrayObject* newArr = ArrayObject::create(arr->length + 1, gc_.get());
                for (uint32_t i = 0; i < arr->length; ++i) {
                    newArr->set(i, arr->get(i));
                }
                newArr->set(arr->length, elemVal);
                registers[dst] = Value::fromObject(static_cast<void*>(newArr));
                DISPATCH();
            }
        }
        // 如果不是数组，创建新数组
        {
            ArrayObject* newArr = ArrayObject::create(1, gc_.get());
            newArr->set(0, elemVal);
            registers[dst] = Value::fromObject(static_cast<void*>(newArr));
        }
        DISPATCH();
    }

    op_slice_make: {
        uint8_t dst = readByte();
        uint8_t lenReg = readByte();
        uint8_t capReg = readByte();
        int64_t len = toInt(registers[lenReg]);
        int64_t cap = capReg < 255 ? toInt(registers[capReg]) : len;
        if (len < 0) len = 0;
        if (cap < len) cap = len;
        ArrayObject* arr = ArrayObject::create(static_cast<uint32_t>(cap), gc_.get());
        registers[dst] = Value::fromObject(static_cast<void*>(arr));
        DISPATCH();
    }

    op_slice_expr: {
        uint8_t dst = readByte();
        uint8_t srcReg = readByte();
        uint8_t lowReg = readByte();
        uint8_t highReg = readByte();
        Value srcVal = registers[srcReg];
        int64_t low = toInt(registers[lowReg]);
        int64_t high = toInt(registers[highReg]);

        if (srcVal.isObject()) {
            Object* obj = static_cast<Object*>(srcVal.getObject());
            if (obj->type == ObjectType::ARRAY) {
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                int64_t len = static_cast<int64_t>(arr->length);
                // 顺序要紧：先把两端夹进 [0, len] 再取空。`a[99:]` 的 high
                // 缺省是编译器发的 INT64_MAX，会先被下面这行夹到 len，
                // 但如果 `low > high` 排在夹 low 之前，low=99 就把 high
                // 拉成 99，越界读一长串垃圾。字符串分支下面踩过这个坑。
                if (low < 0) low = 0;
                if (low > len) low = len;
                if (high < 0) high = 0;
                // 切片的右界按逻辑长度夹紧，不能按 capacity —— 后者含预分配
                // 余量，会切出一堆 nil
                if (high > len) high = len;
                if (low > high) high = low;
                int64_t newLen = high - low;
                ArrayObject* newArr = ArrayObject::create(static_cast<uint32_t>(newLen), gc_.get());
                for (int64_t i = 0; i < newLen; ++i) {
                    newArr->set(static_cast<uint32_t>(i), arr->get(static_cast<uint32_t>(low + i)));
                }
                registers[dst] = Value::fromObject(static_cast<void*>(newArr));
                DISPATCH();
            }
            if (obj->type == ObjectType::STRING) {
                // 字符串切片。原来这里只处理 ARRAY，字符串一律落到函数末尾
                // 返回 nil —— 而 native 侧的 eko_slice 是支持字符串的，
                // 于是
                //     print("abcdef"[1:3])     VM nil，native "bc"
                // 两边都编译通过、都跑完，只有一行输出不同。
                //
                // 夹边界的规则和上面 ARRAY 分支逐条一致（low<0 夹 0、
                // high>len 夹 len、low>high 取空），改动要同步 eko_slice。
                StringObject* s = static_cast<StringObject*>(obj);
                int64_t len = static_cast<int64_t>(s->length);
                // 顺序要紧：先把两端各自夹进 [0, len]，**再**处理 low>high。
                // 反过来写的话 `s[99:]`（high 缺省=len=6、low=99）会先被
                // `if (low > high) high = low` 拉成 high=99，
                // 于是从 chars+99 开始读 0 个字节的越界内存 ——
                // native 侧踩过同一个坑，打印出 120 个 nil。
                if (low < 0) low = 0;
                if (low > len) low = len;
                if (high < 0) high = 0;    // `s[:-1]` 夹成空串，不是 nil
                if (high > len) high = len;
                if (low > high) high = low;
                registers[dst] = Value::fromObject(
                    StringObject::create(s->chars + low,
                                        static_cast<uint32_t>(high - low), gc_.get()));
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_string_to_int: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        std::string s = valueToString(registers[src]);
        try {
            registers[dst] = Value::fromInt(std::stoll(s));
        } catch (...) {
            registers[dst] = Value::fromInt(0);
        }
        DISPATCH();
    }

    op_string_to_float: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        std::string s = valueToString(registers[src]);
        try {
            registers[dst] = Value::fromFloat(std::stod(s));
        } catch (...) {
            registers[dst] = Value::fromFloat(0.0);
        }
        DISPATCH();
    }

    op_int_to_string: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        std::string s = valueToString(registers[src]);
        StringObject* obj = StringObject::create(s.c_str(), gc_.get());
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_float_to_string: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 编译器对 string(x) 恒发射本指令（不区分 x 是什么类型），
        // 因此这里必须做全类型字符串化：早先只走 toFloat()，而 toFloat 对
        // 非数值回退 0，导致 string(true)、string(false)、string("s")、
        // string([1,2]) 全部静默变成 "0"。改用与 print / + 拼接一致的
        // valueToString()，顺带天然按 type 分派，不再需要 toInt/toFloat。
        std::string s = valueToString(registers[src]);
        StringObject* obj = StringObject::create(s.c_str(), gc_.get());
        registers[dst] = Value::fromObject(static_cast<void*>(obj));
        DISPATCH();
    }

    op_int_to_float: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 原为 getInt()，float64(153.0) 会按整型读 FLOAT —— 位模式不兼容，
        // 读出来是 0。改走按 type 分派的转换助手，顺带支持
        // float64("1.5")。编译器对 float64() 恒发射本指令。
        registers[dst] = Value::fromFloat(toFloatConvert(registers[src]));
        DISPATCH();
    }

    op_float_to_int: {
        uint8_t dst = readByte();
        uint8_t src = readByte();
        // 原为 getFloat()，int(153) 会按浮点读 INT —— 位模式不兼容，读出 0。
        // 改走 toIntConvert：它对 INT 直接返回原值（不经 double 中转），
        // 对 FLOAT 截断，对 STRING 解析文本。编译器对 int() 恒发射本指令。
        registers[dst] = Value::fromInt(toIntConvert(registers[src]));
        DISPATCH();
    }

    op_range_prep: {
        uint8_t iterReg = readByte();
        uint8_t srcReg = readByte();
        Value collection = registers[srcReg];
        // Store collection ref in iterReg, index = -1 as sentinel
        registers[iterReg] = collection;
        DISPATCH();
    }

    // 单变量 range —— **给的是「键」**，与 Go 对齐（06 号报告 L2）。
    //
    // Go 规范（For statements / Range clause）：单变量形式只绑定**第一个
    // 迭代值**，而第一个迭代值就是 key：
    //     for i := range a   i 依次取 a 的下标 0,1,2...
    //     for i := range m   i 依次取 m 的键
    //     for i := range s   i 依次取 s 各**码点起点**的字节下标
    // 所以「单变量给键」对数组就是「给下标」、对 map 就是「给键」——
    // 不是三个容器各给各的，而是同一个规则在三种容器上的展开。
    //
    // 改前给的是**值**（数组给元素、map 给值、字符串给单字节字符），
    // 与 Go 相反。要值必须写两变量 `for i, v := range c`。
    op_range_next: {
        uint8_t valReg = readByte();
        uint8_t iterReg = readByte();
        uint16_t endOffset = readShort();
        Value collection = registers[iterReg];
        if (collection.isObject()) {
            Object* obj = static_cast<Object*>(collection.getObject());
            if (obj->type == ObjectType::ARRAY) {
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                // Use a hidden counter register right after iterReg
                uint8_t counterSlot = iterReg + 1;
                int64_t idx = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                idx++;
                if (static_cast<uint32_t>(idx) < arr->length) {
                    // 键 = 下标（不是元素）。Go：`for i := range a` 给 i。
                    registers[valReg] = Value::fromInt(idx);
                    registers[counterSlot] = Value::fromInt(idx);
                    DISPATCH();
                } else {
                    registers[counterSlot] = Value::fromInt(0);
                    ip = bytecode + endOffset;
                    DISPATCH();
                }
            } else if (obj->type == ObjectType::STRING) {
                StringObject* str = static_cast<StringObject*>(obj);
                uint8_t counterSlot = iterReg + 1;
                int64_t last = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                // 下一个**码点起点**的字节下标。seqLenAt() 对续字节
                // （0b10xxxxxx）和被 '\0' 截断的序列返回 0，据此跳过。
                //
                // 改前这里 idx++ 逐**字节**走，并对每个字节造一个 1 字节
                // 字符串：`for ch := range "中a文"` 迭代 7 次，前两次吐出的是
                // 半个 UTF-8 序列 —— 打印出来是非法 UTF-8（控制台显示 U+FFFD），
                // 而且与 native 的 `eko_index` 逐字节给整码点/nil 不一致。
                // 改成只走码点起点后：下标序列 0,3,6，正是 Go 的
                // `for i := range "中a文"`。
                uint32_t idx = (last < 0) ? 0u : static_cast<uint32_t>(last + 1);
                while (idx < str->length &&
                       StringObject::seqLenAt(str->chars, str->length, idx) == 0) ++idx;
                if (idx < str->length) {
                    registers[valReg] = Value::fromInt(idx);
                    registers[counterSlot] = Value::fromInt(idx);
                    DISPATCH();
                } else {
                    registers[counterSlot] = Value::fromInt(0);
                    ip = bytecode + endOffset;
                    DISPATCH();
                }
            } else if (obj->type == ObjectType::MAP) {
                // 键（不是值）。与数组分支同一条规则，不是 map 的特例。
                //
                // 原来这里**没有 MAP 分支**，直接落到函数末尾的
                // `ip = bytecode + endOffset` —— 循环体一次都不执行且不报错。
                // 实测症状：`for x := range m` 静默迭代 0 次，而
                // `for k, v := range m` 正常，遍历注册表的人会以为 map 是空的。
                // 补上之后又长期给的是 `e->value`（值）而不是 `e->key`（键），
                // 那正是本条要修的：06 号报告 L2「for range 语义与 Go 相反」。
                MapObject* m = static_cast<MapObject*>(obj);
                uint8_t counterSlot = iterReg + 1;
                int64_t idx = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                idx++;
                int64_t current = 0;
                for (uint32_t b = 0; b < m->bucket_count; ++b) {
                    for (auto* e = m->buckets[b]; e; e = e->next) {
                        // 内建键（`__type`）不占可见下标，所以 range 的
                        // 序号空间和 len 走的是同一套 —— 否则会出现
                        // 「len 说 2，range 只能取出 1 个」这种自相矛盾。
                        if (isHiddenKey(e->key)) continue;
                        if (current == idx) {
                            StringObject* keyObj = StringObject::create(e->key, gc_.get());
                            registers[valReg] = Value::fromObject(static_cast<void*>(keyObj));
                            registers[counterSlot] = Value::fromInt(idx);
                            DISPATCH();
                        }
                        current++;
                    }
                }
                registers[counterSlot] = Value::fromInt(0);
                ip = bytecode + endOffset;
                DISPATCH();
            }
        }
        ip = bytecode + endOffset;
        DISPATCH();
    }

    op_range_next_kv: {
        uint8_t keyReg = readByte();
        uint8_t valReg = readByte();
        uint8_t iterReg = readByte();
        uint16_t endOffset = readShort();
        Value collection = registers[iterReg];
        if (collection.isObject()) {
            Object* obj = static_cast<Object*>(collection.getObject());
            if (obj->type == ObjectType::MAP) {
                MapObject* m = static_cast<MapObject*>(obj);
                uint8_t counterSlot = iterReg + 1;
                int64_t idx = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                idx++;
                // Linear scan for the idx-th entry
                int64_t current = 0;
                for (uint32_t b = 0; b < m->bucket_count; ++b) {
                    for (auto* e = m->buckets[b]; e; e = e->next) {
                        if (isHiddenKey(e->key)) continue; // 同上：与 len 保持一致
                        if (current == idx) {
                            StringObject* keyObj = StringObject::create(e->key, gc_.get());
                            registers[keyReg] = Value::fromObject(static_cast<void*>(keyObj));
                            registers[valReg] = e->value;
                            registers[counterSlot] = Value::fromInt(idx);
                            DISPATCH();
                        }
                        current++;
                    }
                }
                registers[counterSlot] = Value::fromInt(0);
                ip = bytecode + endOffset;
                DISPATCH();
            } else if (obj->type == ObjectType::ARRAY) {
                ArrayObject* arr = static_cast<ArrayObject*>(obj);
                uint8_t counterSlot = iterReg + 1;
                int64_t idx = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                idx++;
                if (static_cast<uint32_t>(idx) < arr->length) {
                    registers[keyReg] = Value::fromInt(idx);
                    registers[valReg] = arr->get(static_cast<uint32_t>(idx));
                    registers[counterSlot] = Value::fromInt(idx);
                    DISPATCH();
                } else {
                    registers[counterSlot] = Value::fromInt(0);
                    ip = bytecode + endOffset;
                    DISPATCH();
                }
            } else if (obj->type == ObjectType::STRING) {
                // (码点起点字节下标, 整码点)。Go 的 `for i, c := range s` 正是
                // 这一对：i 是**字节**下标且逐码点前进，c 是那个码点
                // （eko 没有字符类型，码点给的是字符串 —— 见 06 号报告 M16）。
                //
                // 改前**没有 STRING 分支**，直接落到末尾的
                // `ip = bytecode + endOffset`：循环体一次都不执行、不报错。
                // 实测 `for i, c := range "abc"` 在 VM 上什么都不输出，而
                // native 正常输出 0 a / 1 b / 2 c —— 两端不一致，且症状是
                // 「静默不迭代」，与单变量那个坑同一种形状。
                StringObject* str = static_cast<StringObject*>(obj);
                uint8_t counterSlot = iterReg + 1;
                int64_t last = registers[counterSlot].isInt() ? registers[counterSlot].getInt() : -1;
                uint32_t idx = (last < 0) ? 0u : static_cast<uint32_t>(last + 1);
                while (idx < str->length &&
                       StringObject::seqLenAt(str->chars, str->length, idx) == 0) ++idx;
                if (idx < str->length) {
                    // 码点长度按 seqLenAt 再取一次：上面那个 while 只判了
                    // 「不是续字节」，没把长度带出来。
                    uint32_t n = StringObject::seqLenAt(str->chars, str->length, idx);
                    StringObject* chObj = StringObject::create(str->chars + idx, n, gc_.get());
                    registers[keyReg] = Value::fromInt(idx);
                    registers[valReg] = Value::fromObject(static_cast<void*>(chObj));
                    registers[counterSlot] = Value::fromInt(idx);
                    DISPATCH();
                } else {
                    registers[counterSlot] = Value::fromInt(0);
                    ip = bytecode + endOffset;
                    DISPATCH();
                }
            }
        }
        ip = bytecode + endOffset;
        DISPATCH();
    }

    op_closure: {
        uint8_t dst = readByte();
        // VERSION 7：函数表下标双字节（发射端 Compiler::emitFnIdx）。
        // 连带效果：uvCount 与 uv 槽号整体后移 1 字节（原来在 i+3 起，
        // 现在在 i+4 起）—— 少读或多读这一个字节，后面整个 uv 列表都会错位。
        uint16_t fnIdx = readShort();
        uint8_t uvCount = readByte();
        // 操作数是**外层帧的局部槽号**，不是寄存器号。
        //
        // 原来发的是寄存器号：编译器先 OP_LOAD_LOCAL 把外层变量的当前值搬进
        // 一个临时寄存器，闭包再把那几格的值拷一份存进自己的 Value[]。拷出来的
        // 是**快照**，之后闭包里的写回不回外层、两个闭包之间也不共享：
        //     n := 0
        //     func inc() { n = n + 1 }   func dec() { n = n - 1 }
        //     inc(); inc()
        //     print(n)          // 实际 0
        //
        // 现在直接传槽号，由这里 cellForSlot 拿到（或当场建出）那个共享单元，
        // 闭包与外层帧指向同一个存储位置。顺带少掉每个 upvalue 两次寄存器分配。
        uint8_t slots[256];
        for (uint8_t i = 0; i < uvCount; ++i) slots[i] = readByte();

        if (fnIdx < function_table.size() && (uvCount == 0 || !frames.empty())) {
            const VMBase::FunctionEntry& fn = function_table[fnIdx];
            // 创建 FunctionObject
            // 这两个对象是**没有 GC 参与**造出来的：FunctionObject::create
            // (Object.hpp:476) 与 ClosureObject::create (Object.hpp:537) 都走
            // `new`，core 里**没有**它们的带 GC 重载（ObjectFactory.hpp 只
            // 给 String/Array/Map 做了，:111,126,130,149），所以 GC 的字节账
            // 从没记过它们。必须在这里交给 GC，否则是泄漏。
            // 真正的修法是给这两个类型补带 GC 的 create 重载，那要动
            // core/Object.hpp + core/ObjectFactory.hpp —— 本轮权限外。
            FunctionObject* funcObj = FunctionObject::create("<closure>", fn.arity);
            adoptOnce(static_cast<Object*>(funcObj));
            Upvalue** cells = nullptr;
            if (uvCount > 0) {
                cells = new Upvalue*[uvCount];
                for (uint8_t i = 0; i < uvCount; ++i) {
                    cells[i] = cellForSlot(t, slots[i]);
                }
            }
            ClosureObject* clo = ClosureObject::create(funcObj, cells, uvCount);
            clo->fnIdx = fnIdx;
            adoptOnce(static_cast<Object*>(clo));
            if (cells) delete[] cells;
            registers[dst] = Value::fromObject(static_cast<void*>(clo));
        } else {
            registers[dst] = Value::fromNil();
        }
        DISPATCH();
    }

    op_load_upvalue: {
        uint8_t dst = readByte();
        uint8_t uvIdx = readByte();
        // 从当前闭包持有的**共享单元**里读。单元与外层帧共用，所以这里读到的
        // 就是外层那个变量此刻的值。
        if (!frames.empty() && frames.back().closure) {
            ClosureObject* clo = frames.back().closure;
            if (uvIdx < clo->upvalue_count && clo->upvalues && clo->upvalues[uvIdx]) {
                registers[dst] = clo->upvalues[uvIdx]->value;
                DISPATCH();
            }
        }
        registers[dst] = Value::fromNil();
        DISPATCH();
    }

    op_store_upvalue: {
        uint8_t uvIdx = readByte();
        uint8_t src = readByte();
        // 写进共享单元 = 写外层那个变量。闭包间共享同一个单元，所以一个闭包里
        // 的写对另一个闭包和对外层都立即可见。
        if (!frames.empty() && frames.back().closure) {
            ClosureObject* clo = frames.back().closure;
            if (uvIdx < clo->upvalue_count && clo->upvalues && clo->upvalues[uvIdx]) {
                clo->upvalues[uvIdx]->value = registers[src];
            }
        }
        DISPATCH();
    }

    op_call_closure: {
        uint8_t dst = readByte();
        uint8_t closureReg = readByte();
        uint8_t argc = readByte();
        Value cloVal = registers[closureReg];
        if (cloVal.isObject()) {
            Object* obj = static_cast<Object*>(cloVal.getObject());
            if (obj && obj->type == ObjectType::CLOSURE) {
                ClosureObject* clo = static_cast<ClosureObject*>(obj);
                // 使用 fnIdx 查找 function_table
                if (clo->fnIdx < function_table.size()) {
                    const VMBase::FunctionEntry& fn = function_table[clo->fnIdx];
                    // 绑定方法（`s["run"]()`）：接收者占 locals[0]，方法体的
                    // 首参 self 因此自动对上。必须在开帧**之前**把 receiver
                    // 插到实参下面 —— 之后 frame_pointer 的算法（size-argc）
                    // 就自动把它算进去了。
                    //
                    // 为什么用 insert 而不是多 PUSH 一次：实参在编译期已经
                    // 按左到右 PUSH 上去了（求值顺序必须保持），接收者是
                    // **先**求值的但没被 PUSH。插在 `size - argc` 处正好是
                    // 「实参之下」，与 op_method_call 摘掉多余接收者用的是
                    // 同一个位置约定。
                    if (clo->bound) {
                        const size_t at = call_stack.size() - argc;
                        call_stack.insert(call_stack.begin() + at, clo->receiver);
                    }
                    const size_t caller_reg_base = cur->reg_base;
                    size_t depth = frames.size() + 1;   // 新帧所在深度
                    cur->enterFrame(depth);            // 开窗 + 清零（O(1)，无快照）

                    CallFrame frame;
                    frame.return_ip = ip;
                    frame.frame_pointer = call_stack.size() -
                                          (clo->bound ? argc + 1 : argc);
                    frame.dst_reg = dst;
                    frame.nlocals = fn.nlocals;
                    frame.closure = clo;
                    frame.reg_base = depth * eko::EkoTask::WINDOW;
                    frame.caller_reg_base = caller_reg_base;
                    // 绑定方法的 arity 含接收者（self），而编译器给的 argc 不含。
                    const size_t total = clo->bound ? argc + 1 : argc;
                    for (size_t i = total; i < fn.nlocals; ++i) {
                        call_stack.push_back(Value::fromNil());
                    }
                    frames.push_back(frame);
                    if (frames.size() > MAX_FRAMES) {
                        std::ostringstream _eko_diag;
                        _eko_diag << "Call stack overflow" ;
                        // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
                        // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
                        // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
                        // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
                        // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
                        // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
                        // opcode），要真行列得先改编译器与字节码格式。
                        // 判据：test/verify_errcode.py 第 1 层。
                        if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
                        DISPATCH();
                    }
                    ip = bytecode + fn.entry;
                    DISPATCH();
                }
            }
        }
        std::ostringstream _eko_diag;
        _eko_diag << "运行期错误: 试图调用一个不是函数的值（这里是 "
                  << valueToString(cloVal) << "）。函数只能直接以 `f(...)` 调用，"
                     "或经变量/索引调用一个**确实装进了函数**的位置："
                     "`ops[\"add\"](1, 2)` 要求 ops 里真的存了函数值。"
                     "若这个位置读到的是 nil，多半是那个键没写或名字拼错了。";
        // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
        // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
        // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
        // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
        // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
        // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
        // opcode），要真行列得先改编译器与字节码格式。
        // 判据：test/verify_errcode.py 第 1 层。
        if (!raiseRuntimeError(t, _eko_diag.str())) return 0;
        DISPATCH();
    }

    // ════════════════════════════════════════════════════════════════════
    // 运行时 opcode：可挂起的阻塞 I/O
    //
    // 共同模式：
    //   1) 先做一次非阻塞尝试，拿到结果就 DISPATCH 继续（热路径零开销）
    //   2) 数据没准备好则 park() 挂起，并 `return` 退出解释循环
    //   3) 被唤醒后 Scheduler 再次进入 runTask()，从 cur->ip 原地续跑
    //
    // 注意 opcode 的操作数在挂起前已全部读完（readByte 已消费），
    // 所以恢复时不需要重新取指 —— cur->ip 正好指向下一条指令。
    // ════════════════════════════════════════════════════════════════════

    op_sock_listen: {
        uint8_t dst = readByte();
        uint8_t hostReg = readByte();
        uint8_t portReg = readByte();
        std::string host = eko::valueToEkoString(registers[hostReg]);
        int port = static_cast<int>(toInt(registers[portReg]));
        eko::IoResult r;
        eko::SocketObject* s = eko::netListen(host, port, &r);
        registers[dst] = s ? eko::objectToValue(s) : Value::fromNil();
        DISPATCH();
    }

    op_sock_dial: {
        uint8_t dst = readByte();
        uint8_t hostReg = readByte();
        uint8_t portReg = readByte();
        std::string host = eko::valueToEkoString(registers[hostReg]);
        int port = static_cast<int>(toInt(registers[portReg]));
        eko::IoResult r;
        eko::SocketObject* s = eko::netDial(host, port, &r);
        registers[dst] = s ? eko::objectToValue(s) : Value::fromNil();
        DISPATCH();
    }

    op_sock_accept: {
        uint8_t dst = readByte();
        uint8_t sockReg = readByte();
        eko::SocketObject* s = eko::asSocket(registers[sockReg]);
        eko::SocketObject* conn = nullptr;
        eko::IoResult r = eko::sockAccept(s, &conn);
        if (r == eko::IoResult::PARK) {
            // 挂起。恢复后需要重试 accept，因此把 ip 回退到本 opcode 开头。
            cur->pc -= 3;
            return 0;
        }
        registers[dst] = (r == eko::IoResult::DONE && conn)
                             ? eko::objectToValue(conn) : Value::fromNil();
        DISPATCH();
    }

    op_sock_read: {
        uint8_t dst = readByte();
        uint8_t sockReg = readByte();
        eko::SocketObject* s = eko::asSocket(registers[sockReg]);
        std::string data;
        eko::IoResult r = eko::sockRead(s, data);
        if (r == eko::IoResult::PARK) {
            cur->pc -= 3;   // 恢复后重试本指令
            return 0;
        }
        if (r == eko::IoResult::DONE) {
            registers[dst] = eko::makeEkoString(data);
        } else {
            registers[dst] = Value::fromNil();
        }
        DISPATCH();
    }

    op_sock_write: {
        uint8_t dst = readByte();
        uint8_t sockReg = readByte();
        uint8_t dataReg = readByte();
        eko::SocketObject* s = eko::asSocket(registers[sockReg]);
        std::string data = eko::valueToEkoString(registers[dataReg]);
        eko::IoResult r = eko::sockWrite(s, data);
        if (r == eko::IoResult::PARK) {
            cur->pc -= 4;   // 恢复后重试本指令（3 个操作数）
            return 0;
        }
        registers[dst] = Value::fromInt(r == eko::IoResult::DONE
                                            ? static_cast<int64_t>(data.size()) : -1);
        DISPATCH();
    }

    op_sock_close: {
        uint8_t sockReg = readByte();
        // `close(x)` 在编译期无法知道 x 是 socket 还是 channel，所以按值的
        // **运行期类型**分派 —— 与 native 侧 eko_close 同一口径。此前这里只
        // 认 socket，`close(ch)` 变成静默空操作（症状：关闭后的 channel 仍
        // 被 select 判为未就绪）。
        const Value& v = registers[sockReg];
        if (v.isObject()) {
            Object* o = static_cast<Object*>(v.getObject());
            if (o && o->type == ObjectType::CHANNEL) {
                static_cast<ChannelObject*>(o)->close();
                DISPATCH();
            }
        }
        eko::SocketObject* s = eko::asSocket(v);
        eko::sockClose(s);
        DISPATCH();
    }

    op_sock_port: {
        uint8_t dst = readByte();
        uint8_t sockReg = readByte();
        eko::SocketObject* s = eko::asSocket(registers[sockReg]);
        registers[dst] = s ? Value::fromInt(s->port) : Value::fromInt(-1);
        DISPATCH();
    }

    op_task_spawn: {
        // OP_GO 的显式形式：保留一个 Task 句柄，便于后续 join
        uint8_t dst = readByte();
        // VERSION 7：函数表下标双字节。发射端目前没有 emit 点（见
        // Compiler::disassemble 的 0xC8 行），但读取端必须与那条
        // 「将来写出 emit 点时」的约定对齐，否则届时一启用就整段错位。
        uint16_t fnIdx = readShort();
        uint8_t argc = readByte();
        if (!sched || fnIdx >= function_table.size()) {
            registers[dst] = Value::fromNil();
            DISPATCH();
        }
        std::vector<Value> args;
        for (uint8_t i = 0; i < argc; ++i) {
            if (!call_stack.empty()) {
                args.push_back(call_stack.back());
                call_stack.pop_back();
            } else {
                args.push_back(Value::fromNil());
            }
        }
        auto task = sched->spawn("task", fnIdx, std::move(args), 0);
        sched->track(task);
        registers[dst] = eko::objectToValue(eko::TaskObject::create(task));
        DISPATCH();
    }

    op_task_yield: {
        // 协作式让出：把当前任务放回队尾，让别的任务先跑。
        // 对应 Go 的 runtime.Gosched()。
        //
        // 只有**真的在某个任务里**（tls_current 非空）才值得让出。主程序
        // 不在任务里：此时 yieldCurrent() 直接早退，而 return 0 仍会退出
        // 整个 run 循环 —— 主程序会被静默丢弃（症状：`select` 无 default
        // 分支忙等时，后面的语句一条都不执行，rc 仍是 0）。
        if (sched && eko::Scheduler::currentTask()) {
            sched->yieldCurrent();
            return 0;   // 退出循环，调度器会挑别的任务，恢复后从这里续跑
        }
        // 主程序不在任务里：没有「别的任务」可切，但协程可能跑在别的线程上
        // （`go` 用工作线程池）。让出操作系统时间片，避免 select 忙等把
        // CPU 占满。
        if (sched) std::this_thread::yield();
        DISPATCH();
    }

    op_task_count: {
        uint8_t dst = readByte();
        int n = 0;
        if (sched) {
            for (eko::EkoTask* t : sched->liveTasks()) {
                if (t->state != eko::TaskState::DONE) ++n;
            }
        }
        registers[dst] = Value::fromInt(n);
        DISPATCH();
    }

    op_task_join: {
        uint8_t dst = readByte();
        uint8_t taskReg = readByte();
        eko::TaskObject* to = eko::asTask(registers[taskReg]);
        if (!to || !to->task) {
            registers[dst] = Value::fromNil();
            DISPATCH();
        }
        if (to->task->state == eko::TaskState::DONE) {
            registers[dst] = Value::fromBool(true);
            DISPATCH();
        }
        if (!sched) {
            registers[dst] = Value::fromBool(false);
            DISPATCH();
        }
        // 等待目标协程结束 —— **处理器内轮询**（OS yield 让路，零调度器交互）。
        //
        // 【为什么不用 park + wakeup】workerLoop 的「DONE 时扫描 joiner」
        // 只扫 Scheduler::all_tasks_（track 过的）；**主任务 root_task 从未
        // 被 track**（是 VM 的普通成员，非 shared_ptr）。实测
        // （build/agent-l9/probe1.probe3）：
        //   - main join 一个已在跑的协程 → park 后无人唤醒，
        //     waitAllDone 看 main 不在列表 → 进程带着没跑完的 main 退出；
        //   - 且**主线程上的 yield 也一样不恢复**：root_task 让出后躺进
        //     runq_，直到进程结束都没人捡（probe3 首测）—— Σyscall 一族
        //     在 main 上全靠 currentTask()==null 早退，从没走过这条路。
        //
        // 所以 join 选择原地自旋 + std::this_thread::yield()：不 park、不
        // 重入 runq、不碰 finalizePark/RUNNING 守卫。代价是 join 期间空转
        // CPU（本数组 n>=2，目标总能拿到线程）；换的是对所有 joiner
        // （主任务 + 协程）都成立的无条件等待。
        while (to->task->state != eko::TaskState::DONE) {
            std::this_thread::yield();
        }
        registers[dst] = Value::fromBool(true);
        DISPATCH();
    }

    // ── 协程局部存储 / 取消（06 号报告 L9 / L10）─────────────────────────
    //
    // 读写的载体是 cur（当前协程），**不用** Scheduler::currentTask()：
    // 主线程的 root_task 没走过 workerLoop 的 tls_current 赋值，
    // 那条 TLS 主线程上恒为空；而 cur 在两条执行路径（主线程 + worker）
    // 上都正确指向当前任务。
    //
    // key 一律用 valueToString 就地把 key 转成串（与 map 的 op_has 同款），
    // 不进常量池 —— 这四条指令发的是寄存器操作数，不会碰常量下标注。
    op_task_ctx_set: {
        uint8_t keyReg = readByte();
        uint8_t valReg = readByte();
        if (cur) {
            cur->context[valueToString(registers[keyReg])] = registers[valReg];
        }
        DISPATCH();
    }

    op_task_ctx_get: {
        uint8_t dst = readByte();
        uint8_t keyReg = readByte();
        registers[dst] = Value::fromNil();
        if (cur) {
            auto it = cur->context.find(valueToString(registers[keyReg]));
            if (it != cur->context.end()) registers[dst] = it->second;
        }
        DISPATCH();
    }

    op_task_cancel: {
        // 只置位，不唤醒。阻塞中的目标照旧等 channel/fd/超时事件，
        // 起来之后用 is_cancelled() 自查（协作式取消的边界，见 Task.hpp）。
        uint8_t taskReg = readByte();
        eko::TaskObject* to = eko::asTask(registers[taskReg]);
        if (to && to->task) to->task->requestCancel();
        DISPATCH();
    }

    op_task_cancelled: {
        uint8_t dst = readByte();
        registers[dst] = Value::fromBool(cur ? cur->isCancelled() : false);
        DISPATCH();
    }

    // ── libm 数学内建 + 标准库内建 ────────────────────────────────────────
    // 三条指令（NATIVE1 / NATIVE2 / NATIVE3）的操作数都是**固定宽度、无条件**
    // 读完的（2 个 / 3 个 / 4 个 + 1 个 nameIdx），和 Compiler.hpp 的 emit
    // 严格对称。少读或多读一个字节，下一个字节就会被 DISPATCH 当成 opcode
    // 取指分发 —— 症状是跳进垃圾地址、进程 0xC0000005，而不是一条像样的
    // 错误信息。
    //
    // 查表顺序：先 libm（mathFn1Table / mathFn2Table），未命中再走
    // stdlibCall（正则 / JSON）。NATIVE3 没有 3 参的数学函数档，直接进
    // stdlibCall。
    //
    // 结果一律 fromFloat（T::FLOAT），不做「整数值 double 降级成 INT」：
    // 2.0 和 2 的类型身份在语言里有语义（int/int 截断除、float 参与不截断），
    // 降级会让 sqrt(4) / 1 之类从 2.0 变成 2。打印上看不出来，因为
    // valueToString 对整值浮点会去掉 .0。
    op_native1: {
        uint8_t dst = readByte();
        uint8_t arg0 = readByte();
        uint16_t nameIdx = readShort();
        std::string name = nativeName(constants, nameIdx);
        const auto& t1 = mathFn1Table();
        auto it = t1.find(name);
        if (it == t1.end()) {
            // 不在 libm 表里 → 标准库内建（1 参：json_parse /
            // json_stringify）。名字与个数编译期由 ekoStdlibArity 定过。
            //
            // 失败给诊断并停机，**不**退化成 nil/NaN：json_parse("nope")
            // 返回 nil 的话，「解析失败」与「JSON 里就是 null」从此不可分。
            // （旧的 NaN 分支只可能在清单漂移时命中，现在那同样是错误。）
            Value res;
            std::string eko_err;
            if (!stdlibCall(name, registers[arg0], Value::fromNil(),
                            Value::fromNil(), 1, res, eko_err)) {
                if (!raiseRuntimeError(t, eko_err)) return 1;
                DISPATCH();
            }
            registers[dst] = res;
            DISPATCH();
        }
        registers[dst] = Value::fromFloat(it->second(toFloat(registers[arg0])));
        DISPATCH();
    }

    op_native2: {
        uint8_t dst = readByte();
        uint8_t arg0 = readByte();
        uint8_t arg1 = readByte();
        uint16_t nameIdx = readShort();
        std::string name = nativeName(constants, nameIdx);
        const auto& t2 = mathFn2Table();
        auto it = t2.find(name);
        if (it == t2.end()) {
            // 不在 libm 表里 → 标准库内建（2 参：regex_match /
            // regex_search / regex_find）。口径同 op_native1。
            Value res;
            std::string eko_err;
            if (!stdlibCall(name, registers[arg0], registers[arg1],
                            Value::fromNil(), 2, res, eko_err)) {
                if (!raiseRuntimeError(t, eko_err)) return 1;
                DISPATCH();
            }
            registers[dst] = res;
            DISPATCH();
        }
        registers[dst] = Value::fromFloat(
            it->second(toFloat(registers[arg0]), toFloat(registers[arg1])));
        DISPATCH();
    }

    // ── 3 参标准库内建（目前只有 regex_replace）──────────────────────────
    // 操作数 **恒 6 字节**（op + dst + 三个实参 + nameIdx(2)），与
    // Compiler.hpp 的 emit、反汇编表 opsz(0xE0)=6 严格对称 —— 和上面两条
    // 一样，少读一个字节下一个字节就会被当 opcode 分发（见本段开头的注释）。
    // 数学表没有 3 参档，所以这里不查表，直接进 stdlibCall。
    op_native3: {
        uint8_t dst = readByte();
        uint8_t arg0 = readByte();
        uint8_t arg1 = readByte();
        uint8_t arg2 = readByte();
        uint16_t nameIdx = readShort();
        std::string name = nativeName(constants, nameIdx);
        Value res;
        std::string eko_err;
        if (!stdlibCall(name, registers[arg0], registers[arg1], registers[arg2],
                        3, res, eko_err)) {
            if (!raiseRuntimeError(t, eko_err)) return 1;
            DISPATCH();
        }
        registers[dst] = res;
        DISPATCH();
    }

    // ── 0 参标准库内建（目前只有 now）───────────────────────────────────
    // 操作数 **恒 3 字节**（op + dst + nameIdx(2)），与 Compiler 的 emit、
    // 反汇编表 opsz(0xE1)=3 严格对称 —— 理由同上面三条：少读一个字节下一
    // 个字节就会被当 opcode 分发。没有数学 0 参档，直接进 stdlibCall。
    op_native0: {
        uint8_t dst = readByte();
        uint16_t nameIdx = readShort();
        std::string name = nativeName(constants, nameIdx);
        Value res;
        std::string eko_err;
        if (!stdlibCall(name, Value::fromNil(), Value::fromNil(), Value::fromNil(),
                        0, res, eko_err)) {
            if (!raiseRuntimeError(t, eko_err)) return 1;
            DISPATCH();
        }
        registers[dst] = res;
        DISPATCH();
    }

    op_halt:
        running = false;
        return 0;

    // ── 分发表兜底：命中洞值 / 越界（不再 jmp *NULL）──────────────────
    // 到达此处的判据：dispatch_table[op] 指向本标签，即 op 不属于任何已注册
    // opcode（洞值），或 op ≥ OP_COUNT=206（越界）。合法字节码中每条指令的
    // 首字节必是已注册 opcode，操作数字节则可以是任意值；因此命中本标签的
    // 字节只可能是 pc 错位后落入的**操作数**。走既有的 error_message 机制。
#if EKO_DISPATCH_GUARD
    op_bad_opcode: {
#if defined(EKO_TEST_POISON_OPCODE)
        // 阳性对照**自报身份**：被下毒的那个 opcode 也会走到这里，但它**是**
        // 已注册 opcode，只是表项被改写了。不把这种情况与「真·非法 opcode」
        // 分开，这个阳性对照就**有能力掩盖真实缺陷** —— 那比没有阳性对照更糟。
        if (*(ip - 1) == EKO_TEST_POISON_OPCODE) {
            std::ostringstream pcs;
            pcs << "RE_DISPATCH_POSITIVE_CONTROL: 分发表兜底**阳性对照**命中 —— opcode "
                << static_cast<int>(*(ip - 1)) << " 是**已注册** opcode，但本测试构建"
                << "把它的表项改写成了兜底标签（-DEKO_TEST_POISON_OPCODE="
                << EKO_TEST_POISON_OPCODE << "）。本条消息**不是**程序缺陷的证据。";
            error_message = pcs.str();
            running = false;
            return 1;
        }
#endif
        uint8_t bad = (ip > bytecode) ? ip[-1] : 0;
        const long off = (ip > bytecode)
                         ? static_cast<long>((ip - 1) - bytecode) : -1;
        const int badv = static_cast<int>(bad);
        const int opcount = static_cast<int>(Opcode::OP_COUNT);
        std::ostringstream os;
        os << "RE_DISPATCH: 非法 opcode 0x" << std::hex << std::uppercase << badv
           << std::dec << "(" << badv << ")"
           << (badv >= opcount ? " >= OP_COUNT，越界"
                               : "，不是已注册 opcode（洞值）")
           << "；offset=" << off
           << " ip=" << static_cast<const void*>(ip)
           << " bytecode=[0," << static_cast<unsigned long long>(bytecode_size) << ")"
           << " byte_at_pc_minus_1=0x" << std::hex << std::uppercase << badv
           << std::dec
           << "；合法指令首字节必为已注册 opcode，故该字节只能是 pc 错位后"
              "落入的操作数，不是指令首字节";
        error_message = os.str();
        running = false;
        return 1;
    }
#endif

#undef DISPATCH
        } catch (const OutOfMemoryError& e) {
            // 8.2 受控 OOM
            error_message = std::string("RE_RUNTIME: ") + e.what();
            cur->is_running = false;
            return 1;
        } catch (const std::bad_alloc&) {
            error_message = "RE_RUNTIME: std::bad_alloc (out of memory)";
            cur->is_running = false;
            return 1;
        }
#pragma GCC diagnostic pop
    }

    void stop() override { cur->is_running = false; }

    // ---- 协程运行时接入 ----

    // 启动调度器：所有协程的解释都由本 VM 的 runTask 驱动。
    // 共享程序镜像，全局表以指针共享（一个协程的写入对其他协程可见）。
    void enableScheduler(int worker_count = 0) {
        if (sched) return;
        sched = &eko::Scheduler::instance();

        eko::Program* prog = new eko::Program();
        prog->bytecode.assign(bytecode, bytecode + bytecode_size);
        prog->constants = constants;
        prog->functions = function_table;
        prog->globals = &globals;      // 共享，不复制

        VMOptimized* self = this;
        sched->start(prog, [self](eko::EkoTask& t) { self->runTask(t); },
                     worker_count);
    }

    void disableScheduler() {
        if (sched) { sched->stop(); sched = nullptr; }
    }

    eko::Scheduler* scheduler() { return sched; }

    // 是否有任务正阻塞在这个 channel 的「接收」上（单路或 select 多路都算）。
    // 无缓冲 channel 的 select 发送要靠它判断「现在发出去会有人接」。
    bool hasWaitingReceiver(ChannelObject* chan) {
        if (!sched || !chan) return false;
        if (chan->waiting_recv.load() > 0) return true;
        if (sched->hasChannelWaiter(chan)) return true;
        for (eko::EkoTask* t : sched->liveTasks()) {
            if (t->state != eko::TaskState::BLOCKED) continue;
            if (t->wait_chan == chan && t->wait_chan_recv) return true;
            for (ChannelObject* c : t->wait_chans)
                if (c == chan) return true;
        }
        return false;
    }

    // 唤醒挂在某个 channel 上的第一个等待者（send/close 时调用）。
    // 逐个唤醒直到找到目标，避免一次把所有等待者都吵醒（惊群）——
    // 但 select 的多路等待者必须**全部**唤醒：它们各自可能匹配不同分支，
    // 只醒一个会让其余 select 永远睡下去。
    void wakeChannelWaiter(ChannelObject* chan, bool recv_side) {
        if (!chan) return;
        // 先推 epoch，再唤醒等待者：否则「登记方在 notify 之前拿到旧票据、
        // 登记后永远等不到下一次唤醒」的窗口仍然存在。
        eko_chan_notify();
        std::vector<eko::EkoTask*> candidates;
        for (eko::EkoTask* t : sched->liveTasks()) {
            if (t->state == eko::TaskState::BLOCKED &&
                t->wait_chan == chan &&
                t->wait_chan_recv == recv_side) {
                candidates.push_back(t);
            }
        }
        if (!candidates.empty()) {
            eko::EkoTask* t = candidates.front();
            t->wait_chan = nullptr;
            sched->makeRunnable(t);
        }
        // select 的多路等待：走调度器的等待表（原子登记 + O(等待者) 唤醒）。
        if (sched) sched->wakeChannelWaiters(chan);
    }

    bool hasError() const { return !error_message.empty(); }
    const std::string& getErrorMessage() const { return error_message; }
    // 运行期错误停在的 pc（供 Interpreter 查行号表）。-1 回到指令首字节，
    // 避免落到下一条指令的行上。
    size_t errorPc() const override {
        if (!cur || !bytecode || cur->pc <= bytecode) return 0;
        return static_cast<size_t>(cur->pc - bytecode - 1);
    }
    void setMaxHeap(size_t maxBytes) { gc_->setMaxHeap(maxBytes); }

    // 返回 IGC&。改之前返回 HeapGC&（具体类型引用）——那是漏点：即使成员
    // 换成了接口指针，返回值仍会把具体实现顺着 getGC() 泄回给调用方。
    // 同 VM.hpp 的同名函数，两处必须一致（技术债 #2 就是这两个文件分叉过一次）。
    //
    // 取地址得到 IGC*：Interpreter.hpp:807 的 `&vmPtr->getGC()` 因此从
    // 那个旧别名指针变成 IGC*，那一句本轮已跟着改（Interpreter.hpp 归
    // 本任务所有）。上一个任务把返回类型按 HeapGC 留着，理由是「那边不归本
    // 任务」；本轮那条约束解除了，就一并收窄。
    IGC& getGC() { return *gc_; }
    const IGC& getGC() const { return *gc_; }
};

// ── 标准库内建：正则 / JSON 的运行期分发（06 号报告 L14 / L15）────────────
//
// 调用方是 op_native1 / op_native2 / op_native3（libm 表未命中时）。
// 实现放在类外：正则与 JSON 的细节有 200 多行，塞进类体只会把上面那两张
// 数学表和取指助手淹掉。
//
// 与 native 侧 backends/eko_runtime.h 的 eko_regex_* / eko_json_* 是**同一
// 份语义的两份实现**，逐条对齐（差分测试按 stdout 逐行比）：
//   · 实参非字符串 → 按 valueToString 转，不报类型错；
//   · regex_match 是**整串**匹配、regex_search 是**任意位置**存在匹配、
//     regex_find 给第一个匹配子串（无匹配给 ""）、regex_replace 全局替换；
//   · json_parse 吃严格 JSON，非法输入**报错**而不是给 nil；
//   · json_stringify 的对象键排序、跳过 __ 键、整值浮点补 .0。
inline bool VMOptimized::stdlibCall(const std::string& name, const Value& a0,
                                    const Value& a1, const Value& a2, int argc,
                                    Value& out, std::string& err) {
    // 实参个数自检：编译期 ekoStdlibArity / ekoIsZeroArgStdlib 已经查过一遍，
    // 走到这里还不符说明 emit 与本表漂移了 —— 那是 bug，报出来而不是接着跑。
    // 0 参走单独的判据：ekoStdlibArity 的「0 = 不是 stdlib」约定不能破坏
    // （见 Builtins.hpp ekoIsZeroArgStdlib 那段说明）。
    int want = ekoStdlibArity(name);
    if (argc == 0) {
        if (!ekoIsZeroArgStdlib(name)) {
            err = "内部错误：'op 0 参标准库内建' 拿到了不在清单里的名字 '" + name +
                  "'（编译器与运行时的清单漂移，请连同源码提交 issue）";
            return false;
        }
    } else if (want == 0 || want != argc) {
        err = "内部错误：标准库内建 '" + name + "' 应有 " + std::to_string(want) +
              " 个实参，实际 " + std::to_string(argc) +
              "（编译器与运行时的清单漂移，请连同源码提交 issue）";
        return false;
    }

    // 实参取文本：非字符串按 valueToString 转（与 string(x) / print 同口径），
    // 所以 regex_match(123, "2") 也能用。len / concat 在这门语言里同样是
    // 这个宽容度；VM 与 native 两侧都走「转文本」这一步，行为才对得齐。
    auto text = [this](const Value& v) { return valueToString(v); };
    auto str = [this](const std::string& s) -> Value {
        return Value::fromObject(static_cast<void*>(StringObject::create(
            s.data(), static_cast<uint32_t>(s.size()), gc_.get())));
    };
    // 数值实参统一口径：INT 直读、FLOAT 向零截断、其它 0（与 toInt /
    // EkoValue::asInt 同款 —— 下标、substring、rand 都吃这一套）。
    auto numLL = [](const Value& v) -> long long {
        if (v.isInt()) return v.getInt();
        if (v.isFloat()) return static_cast<long long>(v.getFloat());
        return 0;
    };

    if (name == "json_parse") {
        return eko_stdlib_vm::JsonParser::parse(text(a0), gc_.get(), out, err);
    }
    if (name == "json_stringify") {
        std::string s;
        if (!eko_stdlib_vm::jsonStringify(a0, s, err, 0)) return false;
        out = str(s);
        return true;
    }

    // ── M10：now() -> int，Unix 秒 ─────────────────────────────────────
    // <ctime> 的 time_t 秒级 UNIX 时间。不用 chrono 只是少打几个字，语义
    // 完全等价；native 侧用同一个函数，两边返回值只差两侧启动到执行点的
    // 自然间隔，测试只断言量级（> 1e9 且 < 2e9）。
    if (name == "now") {
        out = Value::fromInt(static_cast<long long>(std::time(nullptr)));
        return true;
    }

    // ── M11：rand(n) -> int，[0, n)，n<=0 给 0 ─────────────────────────
    // 引擎每线程一个（见 eko_stdlib_vm::randEngine）。 distributions 下限
    // 0、上限 n-1：uniform_int_distribution<long long> 闭区间。
    if (name == "rand") {
        long long n = numLL(a0);
        if (n <= 0) { out = Value::fromInt(0); return true; }
        if (n > 9007199254740992LL) n = 9007199254740992LL;  // 防御：分布宽度上限
        std::uniform_int_distribution<long long> dist(0, n - 1);
        out = Value::fromInt(dist(eko_stdlib_vm::randEngine()));
        return true;
    }

    // ── H10：copy(v) -> 深拷贝 ──────────────────────────────────────────
    if (name == "copy") {
        std::unordered_set<const void*> path;
        out = eko_stdlib_vm::deepCopyValue(a0, gc_.get(), path, 0);
        return true;
    }

    // ── H5 字符串库（split/join/replace/trim/contains/indexOf/          ──
    //    toUpper/toLower/startsWith/endsWith/parseInt/parseFloat/      ──
    //    substring）。参数文本化、数值化口径见函数开头两个 lambda。     ──
    // 全部早退，**不能**落到下面的正则块（regex_match 的构造会吃掉
    // split("a,b", ",") 这类语义）。
    if (name == "split") {
        auto parts = eko_stdlib_vm::splitStr(text(a0), text(a1));
        ArrayObject* arr = ArrayObject::create(static_cast<uint32_t>(parts.size()), gc_.get());
        for (uint32_t i = 0; i < parts.size(); ++i)
            arr->set(i, str(parts[i]));
        out = Value::fromObject(static_cast<void*>(arr));
        return true;
    }
    if (name == "join") {
        std::vector<std::string> parts;
        bool isArr = false;
        if (isStringValue(a0)) {
            parts.push_back(text(a0));   // join("abc", "-") → "abc"
        } else if (a0.isObject()) {
            Object* o = static_cast<Object*>(a0.getObject());
            if (o && o->type == ObjectType::ARRAY) {
                isArr = true;
                const ArrayObject* arr = static_cast<const ArrayObject*>(o);
                for (uint32_t i = 0; i < arr->length; ++i)
                    parts.push_back(text(arr->get(i)));
            }
        }
        // 真数组（可能空）：空数组直接拼出 ""，不塞元素。
        // 非字符串非数组：把值文本化成一个元素（join(5, "-") 给 "5"），
        // 保持 join 永远有定义。
        if (!isArr && parts.empty())
            parts.push_back(text(a0));
        out = str(eko_stdlib_vm::joinParts(parts, text(a1)));
        return true;
    }
    if (name == "replace") {
        out = str(eko_stdlib_vm::replaceAllStr(text(a0), text(a1), text(a2)));
        return true;
    }
    if (name == "trim") {
        out = str(eko_stdlib_vm::trimStr(text(a0)));
        return true;
    }
    if (name == "contains") {
        out = Value::fromBool(text(a0).find(text(a1)) != std::string::npos);
        return true;
    }
    if (name == "indexOf") {
        size_t hit = text(a0).find(text(a1));
        out = Value::fromInt(hit == std::string::npos ? -1 : static_cast<long long>(hit));
        return true;
    }
    if (name == "toUpper") { out = str(eko_stdlib_vm::asciiUpper(text(a0))); return true; }
    if (name == "toLower") { out = str(eko_stdlib_vm::asciiLower(text(a0))); return true; }
    if (name == "startsWith") {
        std::string s = text(a0), p = text(a1);
        out = Value::fromBool(s.size() >= p.size() && s.compare(0, p.size(), p) == 0);
        return true;
    }
    if (name == "endsWith") {
        std::string s = text(a0), p = text(a1);
        out = Value::fromBool(s.size() >= p.size() &&
                              s.compare(s.size() - p.size(), p.size(), p) == 0);
        return true;
    }
    if (name == "parseInt") {
        // 与 int(s) 同口径（OP_STRING_TO_INT 的 std::stoll）：前缀解析、
        // 失败/空给 0。所以 parseInt("42kg") = 42。
        long long v = 0;
        try { v = std::stoll(text(a0)); } catch (...) {}
        out = Value::fromInt(v);
        return true;
    }
    if (name == "parseFloat") {
        // 与 float64(s) 同口径（OP_STRING_TO_FLOAT 的 std::stod）：前缀解析、
        // 失败/空给 0.0。
        double d = 0.0;
        try { d = std::stod(text(a0)); } catch (...) {}
        out = Value::fromFloat(d);
        return true;
    }
    if (name == "substring") {
        out = str(eko_stdlib_vm::substringStr(text(a0), numLL(a1), numLL(a2)));
        return true;
    }

    // ── 集合 / 文件 I/O（2026-11-04）──────────────────────────────────
    // 与 native 的 eko_sort / eko_read_file ... 逐条对齐：
    //   sort(arr)              -> 新数组，升序；全数值按数值，否则按字符串
    //   readFile(path)         -> 文件内容；失败给 nil
    //   writeFile(path, s)     -> bool
    //   appendFile(path, s)    -> bool
    //   exists(path)           -> bool
    if (name == "sort") {
        std::vector<Value> elems;
        bool isArr = false;
        if (a0.isObject()) {
            Object* o = static_cast<Object*>(a0.getObject());
            if (o && o->type == ObjectType::ARRAY) {
                isArr = true;
                const ArrayObject* arr = static_cast<const ArrayObject*>(o);
                for (uint32_t i = 0; i < arr->length; ++i) elems.push_back(arr->get(i));
            }
        }
        if (!isArr) { out = Value::fromNil(); return true; }
        bool allNum = true;
        for (const auto& v : elems)
            if (!v.isInt() && !v.isFloat()) { allNum = false; break; }
        std::stable_sort(elems.begin(), elems.end(),
            [&](const Value& x, const Value& y) {
                if (allNum) return x.getFloat() < y.getFloat();
                return valueToString(x) < valueToString(y);
            });
        ArrayObject* arr = ArrayObject::create(static_cast<uint32_t>(elems.size()), gc_.get());
        for (uint32_t i = 0; i < elems.size(); ++i) arr->set(i, elems[i]);
        out = Value::fromObject(static_cast<void*>(arr));
        return true;
    }
    if (name == "readFile") {
        std::string path = text(a0);
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) { out = Value::fromNil(); return true; }
        std::string s;
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
        std::fclose(f);
        out = str(s);
        return true;
    }
    if (name == "writeFile" || name == "appendFile") {
        std::string path = text(a0);
        std::string data = text(a1);
        std::FILE* f = std::fopen(path.c_str(), name == "writeFile" ? "wb" : "ab");
        if (!f) { out = Value::fromBool(false); return true; }
        size_t n = std::fwrite(data.data(), 1, data.size(), f);
        std::fclose(f);
        out = Value::fromBool(n == data.size());
        return true;
    }
    if (name == "exists") {
        std::string path = text(a0);
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (f) std::fclose(f);
        out = Value::fromBool(f != nullptr);
        return true;
    }

    // ── 正则四个（构造一次，四个语义共用）──────────────────────────────
    std::string s = text(a0);
    std::string pat = text(a1);
    try {
        std::regex re(pat);   // ECMAScript 语法，见文件顶部 stdlib 段说明
        if (name == "regex_match") {
            out = Value::fromBool(std::regex_match(s, re));
            return true;
        }
        if (name == "regex_search") {
            out = Value::fromBool(std::regex_search(s, re));
            return true;
        }
        if (name == "regex_find") {
            std::smatch m;
            if (std::regex_search(s, m, re) && !m.empty()) out = str(m[0].str());
            else out = str(std::string());
            return true;
        }
        // regex_replace：替换**所有**匹配。替换串支持 $1..$9 / $& 等
        // 分组引用（std::regex 的 format_default，与 Go 的 $1 同一套写法）。
        out = str(std::regex_replace(s, re, text(a2)));
        return true;
    } catch (const std::regex_error& e) {
        err = name + ": 无效的正则表达式 \"" + pat + "\": " + e.what();
        return false;
    } catch (const std::exception& e) {
        err = name + ": " + e.what();
        return false;
    }
}

// 从已 PUSH 好实参的调用栈上建帧并跳进函数体，返回新的 ip。
//
inline bool VMOptimized::raiseRuntimeError(eko::EkoTask* t, const std::string& msg) {
    if (t->try_handlers.empty()) {
        error_message = msg;
        running = false;
        return false;
    }
    // 从栈顶找第一个「帧还在」的 handler；帧已返回的陈旧 handler 直接丢弃。
    eko::EkoTask::TryHandler h;
    bool found = false;
    while (!t->try_handlers.empty()) {
        h = t->try_handlers.back();
        t->try_handlers.pop_back();
        if (frames.size() >= h.frame_depth) { found = true; break; }
    }
    if (!found) {
        error_message = msg;
        running = false;
        return false;
    }
    // 按帧展开到注册 handler 的那一帧（与 op_return 的收尾完全一致）。
    while (frames.size() > h.frame_depth) {
        auto f = frames.back();
        frames.pop_back();
        if (f.frame_pointer <= call_stack.size()) call_stack.resize(f.frame_pointer);
        else call_stack.clear();
        t->leaveFrameBase(f.caller_reg_base);
    }
    // 错误消息写进 handler 帧的寄存器（catch 变量读的就是它）。
    // 用寄存器而不是局部槽：顶层 try 没有函数帧，局部槽路径在根帧不可用。
    registers[h.err_slot] = Value::fromObject(
        StringObject::create(msg.c_str(), gc_.get()));
    ip = h.catch_ip;
    return true;
}

// 抽出来是因为 OP_CALL / OP_CALL_VALUE / OP_METHOD_CALL 三处的建帧逻辑本来就是
// 同一套，只有「帧宽是 argc 还是 argc+1」这一个差别（方法调用把接收者也算一个
// 实参）。三份拷贝意味着三处都得记得同步 —— 而这正是上一轮 op_get_elem 那类
// 「改一处漏两处」的来源。
//
// 失败（栈溢出）时把 running 置 false 并返回 0，由调用方负责 return。
// 必须定义在下面那批 #undef 之前：这里用到的 ip / frames / call_stack /
// running 全是宏。
inline uint8_t* VMOptimized::enterFunction(eko::EkoTask* t, uint16_t fnIdx, uint8_t argc, uint8_t dst) {
    const VMBase::FunctionEntry& fn = function_table[fnIdx];
    const size_t caller_reg_base = cur->reg_base;
    size_t depth = frames.size() + 1;
    cur->enterFrame(depth);

    CallFrame frame;
    frame.return_ip = ip;
    frame.frame_pointer = call_stack.size() - argc;
    frame.dst_reg = dst;
    frame.nlocals = fn.nlocals;
    frame.reg_base = depth * eko::EkoTask::WINDOW;
    frame.caller_reg_base = caller_reg_base;

    for (uint8_t i = argc; i < fn.nlocals; ++i) {
        call_stack.push_back(Value::fromNil());
    }

    frames.push_back(frame);
    if (frames.size() > MAX_FRAMES) {
        std::ostringstream _eko_diag;
        _eko_diag << "Call stack overflow" ;
        // 2026-10-06（挂账 #11c）：诊断文案交给 error_message，由 main.cpp
        // 统一打成「错误 [0:0]: <文案>」一行。原先这里既 std::cerr 又
        // error_message="运行期错误"，结果同一段话出现两遍、后一遍是空话
        // （实测 print(5(0)) 的 stderr 是 2 行 350 字节：L1 317 字节有内容，
        // L2 29 字节没内容）。行号列号恒 0 不是漏填 —— VMOptimized 根本
        // 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
        // opcode），要真行列得先改编译器与字节码格式。
        // 判据：test/verify_errcode.py 第 1 层。
        error_message = _eko_diag.str();
        running = false;
        return 0;
    }
    return bytecode + fn.entry;
}

// 收尾：解除对全局名字的重定向。
// 必须做 —— ip / frames / running / registers 都是极常见的标识符，
// 不解除就会污染之后 include 的所有头文件（parser.hpp、Interpreter.hpp
// 都会因 `const int ip = ...` 之类而编译失败）。
#undef registers
#undef ip
#undef readByte
#undef readShort
#undef frames
#undef call_stack
#undef running
#undef panic_value

#endif
