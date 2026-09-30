// Builtins.hpp — 内置函数名表的唯一来源
//
// 为什么单独抽一个文件：编译器（Compiler::parseTerm 决定要不要走
// parseBuiltinCall）和语义分析器（SemanticAnalyzer 决定要不要报
// "Variable 'x' not declared"）都需要知道「这个名字是不是内置函数」。
// 之前这两处各自硬编码了一份清单，内容不一致时新加的内置函数就会被
// 误判成未声明变量（症状：`listen(...)` 报 unexpected token '('，
// `close(conn)` 报 Variable 'close' not declared）。
// 集中到一处后，两边不可能再漂移。

#ifndef EKO_CORE_BUILTINS_HPP
#define EKO_CORE_BUILTINS_HPP

#include <string>
#include <unordered_set>

// 返回 true 表示 name 是语言内置函数（不是用户定义的函数/变量）。
inline bool ekoIsBuiltin(const std::string& name) {
    static const std::unordered_set<std::string> names = {
        // 基础
        "len", "has", "append", "make", "panic", "recover",
        "new", "delete", "cap", "int", "float64", "string", "print",
        // 运行时支撑（interpreter/runtime/）：可挂起的阻塞 I/O
        // 命名刻意避开 read / write / clear / prompt —— 那几个是词法器里
        // 已有的文件 I/O 关键字，不能占用。网络侧用 recv / send。
        "listen", "dial", "accept", "recv", "send", "close",
        // 协程控制
        "port", "yield", "tasks",
        // libm 数学函数。VM 侧一律走 OP_NATIVE1 / OP_NATIVE2（名字进常量池），
        // native 侧走 NativeBackend::mathFns() 的名字表。两张表必须一致。
        "sqrt", "exp", "ln", "log2", "log10",
        "sin", "cos", "tan", "asin", "acos", "atan",
        "sinh", "cosh", "tanh", "cbrt",
        "pow", "atan2", "hypot", "fmod",
    };
    return names.count(name) != 0;
}

// ── 类型名 ────────────────────────────────────────────────────────
//
// **类型名和内置函数是两件事，这里是类型名的唯一清单。**
//
// 为什么必须分开：2026-09-30 之前语言里**没有类型名表**，`int` / `float64` /
// `string` 能出现在类型位置上，纯粹是因为它们**同时**登记在上面的转换函数表里
// —— `SemanticAnalyzer` 遇到 IDENTIFIER 时会先问 `ekoIsBuiltin()`，是内置就跳过
// 「未声明」检查。于是「哪些名字算类型」被「哪些名字能当函数调」意外地决定了：
//
//     make(chan int, 1)      ✅  int 在转换表里
//     make(chan float64, 1)  ✅  同上
//     make(chan string, 1)   ✅  同上
//     make(chan bool, 1)     ❌  Variable 'bool' not declared
//     make(chan float, 1)    ❌  Variable 'float' not declared
//     make(chan int64, 1)    ❌  Variable 'int64' not declared
//     make(chan any, 1)      ❌  Variable 'any' not declared
//
// 报错指向 `bool` 这个**类型名**，说它「未声明」—— 一个完全误导的位置，
// 而用户无从得知真相只是「bool 不在转换函数表里」。
// 同一张表还导致 `bool(1)` 不能用，而 `int(1.9)` 能用：类型系统的可用性
// 取决于一张毫不相关的清单。
//
// 划清边界后，`ekoIsTypeName` 是类型的唯一判据，与转换函数表互不干涉。
// 代价是要显式维护两份清单（一份函数、一份类型），换来的是两边可以各自演进：
// 加一个 `uint32` 转换函数不会顺带发明 `uint32` 类型，反之亦然。
//
// **范围**：只登记内建类型名。`chan` 是关键字（TokenKind::CHAN），不走本表；
// 用户声明的 `class X` / `type X` 也不在本表（那需要符号表，不是一张字面量表）。
inline bool ekoIsTypeName(const std::string& name) {
    static const std::unordered_set<std::string> names = {
        // 整数。宽度后缀一律登记：**语义上它们都只是整数**，
        // 本语言没有位宽相关的算术或溢出检查（见 SemanticAnalyzer 的 TypeKind），
        // 所以 int8 == int64。把没登记的那个判成「不是类型」只会让
        // `make(chan int32, 1)` 重新掉回「Variable 'int32' not declared」。
        "int", "int8", "int16", "int32", "int64",
        "uint", "uint8", "uint16", "uint32", "uint64",
        "byte", "rune",
        // 浮点。`float` 与 `float64` 同义（float 本来就是 float64 的别名）。
        "float", "float32", "float64",
        // 其余内建
        "bool", "string", "any", "error", "void",
    };
    return names.count(name) != 0;
}

// 数学内建的参数个数：1 / 2 / 0（0 = 不是数学内建）。
//
// 单列一个函数而不是在 Compiler 里硬编码 if 链，是为了把「这个名字要几个
// 参数」这个**语义**和「怎么发射字节码」分开。VMOptimized 的取指是
// `goto *dispatch_table[op]`，操作数个数必须按固定宽度无条件读，所以编译期
// 就要知道该发 OP_NATIVE1 还是 OP_NATIVE2；发错了不是编译错误，是解释循环
// 跳进垃圾地址（Compiler.hpp:888 那条注释记的就是这个）。
//
// 关于 `log`：自然对数**故意不叫 log**。`log` 是词法器里已有的关键字
// （Lexer.hpp:281），承诺的语义是 IO 语句 `log "msg"`（见语言技术文档.md
// 的 IO 一节）。Compiler.hpp 里没有 case TokenKind::LOG，说明那条语句在
// VM 侧从未实现；但抢过来当数学函数会让「log」这个词在两个方向上含义不同，
// 而解析 log(...) 走的是 token 类别而不是标识符，改词法表会波及 IO 分支。
// 所以用 `ln`，并在 docs/ 里同步。不要为了让名字好看就动这里。
inline int ekoMathArity(const std::string& name) {
    static const std::unordered_set<std::string> one = {
        "sqrt", "exp", "ln", "log2", "log10",
        "sin", "cos", "tan", "asin", "acos", "atan",
        "sinh", "cosh", "tanh", "cbrt",
    };
    static const std::unordered_set<std::string> two = {
        "pow", "atan2", "hypot", "fmod",
    };
    if (one.count(name)) return 1;
    if (two.count(name)) return 2;
    return 0;
}

#endif  // EKO_CORE_BUILTINS_HPP
