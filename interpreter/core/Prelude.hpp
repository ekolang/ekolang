// Prelude.hpp — 语言自带的数学函数库
//
// 为什么用「源码前置」而不是新操作码：
//   这些函数全部可以用语言自身写出来（实测 VM 与 native 两个后端结果
//   逐行一致），所以没有必要为 abs/min/max 各开一个 opcode —— opcode 会把
//   实现锁进字节码编码里，改语义就得 bump VERSION 作废全部缓存。
//   写成源码则实现是可读的 eko，用户能看懂、能改、能照着写自己的版本。
//
// 为什么全部挤在**同一个物理行**里（用空格分隔，不用 ';'）：
//   - 后端 native 的 parser 不接受用 ';' 分隔顶层 func 定义
//     （实测报 "期望表达式(遇到 ';')"），但接受空格分隔；
//   - 单行意味着注入后用户代码行号只整体 +1，Lexer 里减掉一个常量就能
//     完全复原，诊断信息不会因为内置库变长而错位。
//
// 为什么这些函数之间**互不调用**：
//   若 round 依赖 floor，用户自己定义了一个语义不同的 floor 就会连带改变
//   round 的行为（VM 的 functionIndex 是后定义覆盖前定义）。全部写成叶子
//   函数后，任何一个被用户覆盖都只影响它自己。
//
// 不在这里提供的东西：sqrt / pow / exp / log / sin / cos / tan / hypot /
// cbrt / atan2 ... 这些需要 libm，语言自身无法表达（没有 '**' 运算符，
// 也没有任何内建能触及 libm）。它们是真正的内建函数，走 eko_runtime.h +
// 编译期内建分派，与本文件是两回事。

#ifndef EKO_CORE_PRELUDE_HPP
#define EKO_CORE_PRELUDE_HPP

#include <cctype>
#include <string>
#include <utility>
#include <vector>
#include <algorithm>

namespace eko_prelude {

inline bool isIdentifierChar(char c) {
    return isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// 源码片段表。键是函数名（用于检测用户是否已自行定义），值是整条定义。
inline const std::vector<std::pair<const char*, const char*>>& funcs() {
    static const std::vector<std::pair<const char*, const char*>> table = {
        // ── 通用 ──
        {"abs",   "func abs(x) { if (x < 0) { x = -x } return x }"},

        {"min",   "func min(a, b) { if (a < b) { return a } return b }"},
        {"max",   "func max(a, b) { if (a > b) { return a } return b }"},
        {"clamp", "func clamp(x, lo, hi) { if (x < lo) { return lo } "
                                         "if (x > hi) { return hi } return x }"},
        {"sign",  "func sign(x) { if (x > 0) { return 1 } "
                                   "if (x < 0) { return -1 } return 0 }"},

        // ── 取整。全部返回 int。
        //    int() 是向零截断，所以负数要额外修正：
        //      floor(-2.7): int → -2，但 -2 > -2.7，必须再减 1 得 -3
        //      ceil(-2.1) : int → -2，但 -2 < -2.1，必须再加 1 得 -2
        {"floor", "func floor(x) { var i = int(x) if (i > x) { i = i - 1 } return i }"},
        {"ceil",  "func ceil(x) { var i = int(x) if (i < x) { i = i + 1 } return i }"},
        {"trunc", "func trunc(x) { return int(x) }"},
        // 四舍五入，.5 远离零（-2.5 → -3）。不写成 floor(x+0.5) 的形式，
        // 那样会依赖 floor，从而和用户可能自定义的 floor 耦合。
        {"round", "func round(x) { if (x >= 0) { return int(x + 0.5) } "
                                   "return -int(0.5 - x) }"},
    };
    return table;
}

// 用户源码里是否已经定义了 func <name>。
//
// 刻意做得很浅：只找 "func" + 空白 + name + 空白 + "(" 的字面出现。
// 注释或字符串里恰好写了这串文本会造成误判（结果是少注入一个内建函数，
// 用户程序里那个定义照样能用），这是安全的方向 —— 宁可少注入，不可重复
// 定义把用户代码顶掉。
inline bool userDefines(const std::string& src, const char* name) {
    static const std::string kFunc = "func";
    const size_t nameLen = std::string(name).size();
    size_t pos = 0;
    while ((pos = src.find(kFunc, pos)) != std::string::npos) {
        size_t i = pos + kFunc.size();
        // "func" 本身必须是独立词：前一个字符不能是标识符字符
        if (pos > 0 && isIdentifierChar(src[pos - 1])) {
            pos = i;
            continue;
        }
        while (i < src.size() && isspace(static_cast<unsigned char>(src[i]))) i++;
        size_t nameStart = i;
        while (i < src.size() && isIdentifierChar(src[i])) i++;
        // 每一条不匹配的分支都必须推进 pos，否则 find() 会反复命中同一处
        // "func" 造成死循环（这个 bug 真的发生过：症状是任何含 func 的文件
        // 都会在 inject() 里挂死，连 --dump-ast 都出不来）。
        if (i - nameStart != nameLen ||
            src.compare(nameStart, nameLen, name) != 0) {
            pos = i;
            continue;
        }
        while (i < src.size() && isspace(static_cast<unsigned char>(src[i]))) i++;
        if (i < src.size() && src[i] == '(') return true;
        pos = i;
    }
    return false;
}

// 用户源码里是否**引用**了 func <name>（以独立标识符出现即可）。
//
// 与 userDefines 的区别：那个回答「用户自己定义了吗」，这个回答「用户用到
// 了吗」。前置函数全部是叶子、互不调用（见文件头），所以「没被引用」就一定
// 是死代码。不注入它的收益是**启动**：native 侧每个前置函数都返回 EkoValue，
// 只要发射一个就会把 libstdc++-6.dll / libgcc_s_seh-1.dll 拉进导入表，
// 实测让 fib(30) 这种 ~7ms 的程序多花 ~1.4ms。
//
// 粗粒度是安全的：注释 / 字符串里恰好出现同名标识符只会多注入一个没人调用
// 的函数（与改动前一样），不会少注入。
inline bool userReferences(const std::string& src, const char* name) {
    const std::string n(name);
    size_t pos = 0;
    while ((pos = src.find(n, pos)) != std::string::npos) {
        const bool leftOk = (pos == 0) || !isIdentifierChar(src[pos - 1]);
        const size_t after = pos + n.size();
        const bool rightOk = (after >= src.size()) || !isIdentifierChar(src[after]);
        if (leftOk && rightOk) return true;
        pos = after;
    }
    return false;
}

// 注入后需要从 token 行号里减掉的量。
//
// 0 表示没有注入任何函数（用户把内建全覆盖了，或源本来就没有 math 调用），
// 此时 Lexer 的行为与改动前完全一致。
inline int& lineOffsetRef() {
    static int offset = 0;
    return offset;
}
inline int lineOffset() { return lineOffsetRef(); }

// 把 prelude 前置到用户源码。
//
// 返回值就是后续所有编译路径（VM / native / dump_ast / dump_ir /
// disassemble）看到的源。放在 main.cpp 读文件之后立刻调用，是为了让两条
// 后端路径拿到**完全相同**的文本 —— Builtins.hpp 存在的理由同理：内建清单
// 一旦有两份，迟早会漂移。
inline std::string inject(const std::string& userSource) {
    std::string out;
    for (const auto& f : funcs()) {
        if (userDefines(userSource, f.first)) continue;
        if (!userReferences(userSource, f.first)) continue;
        if (!out.empty()) out += ' ';
        out += f.second;
    }
    if (out.empty()) {
        lineOffsetRef() = 0;
        return userSource;
    }
    out += '\n';
    // 动态计算 prelude 实际占用的行数，而不是硬编码为 1。
    // 如果 prelude 被格式化成多行（如每个函数定义后加换行），这个值会正确反映。
    lineOffsetRef() = static_cast<int>(std::count(out.begin(), out.end(), '\n'));
    out += userSource;
    return out;
}

}  // namespace eko_prelude

#endif  // EKO_CORE_PRELUDE_HPP
