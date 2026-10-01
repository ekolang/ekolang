#ifndef GC_OPTIONS_HPP
#define GC_OPTIONS_HPP

// ============================================================================
// GcOptions —— 内存策略的运行期选项（规格书 §6.2「内存策略变成运行期选项」）
// ============================================================================
//
// 对应命令行：
//     --gc=<strategy>        mark-sweep（默认）| none
//     --gc-arena-size=N      arena 初始块大小（字节），默认 16MB
//
// ── 为什么单独一个这么小的文件 ─────────────────────────────────────────────
//
// **它必须不含任何项目头**，因为命令行入口 main.cpp 会同时 include
// Interpreter.hpp → vm/GC.hpp，而当时的 vm/GC.hpp **仍然重复定义着**
// OutOfMemoryError（另一条线 20:52:16 才把同名类型拆到 core/OutOfMemoryError.hpp，
// 但 GC.hpp 里那份拷贝属于 §5.4 的收口范围，21:09 前尚未删除）。
//
// 于是任何把 core/OutOfMemoryError.hpp 引进 main.cpp 的做法都会得到
//     error: redefinition of 'struct OutOfMemoryError'
// 这不是理论风险，是必然踩的硬错误。所以：
//
//     GcOptions.hpp   （本文件，零项目依赖）   ← main.cpp / Interpreter.hpp 都只 include 它
//            │
//            ├── ArenaAllocator.hpp → IAllocator.hpp → OutOfMemoryError.hpp
//            └── NoneGC.hpp        → 上面这一整条 + IGC.hpp + Object.hpp
//
// 这个分层不是洁癖：它让「策略名字与数值校验」和「GC 实现」在编译期就分开，
// 接线那一线（要 include IGC / ObjectFactory 的那条）改到哪一层都不会把
// main.cpp 拖进重复定义里。
//
// 21:09 对方把 GC.hpp 改成 65 行迁移说明 stub（现在只剩一串 include）之后，
// 那份重复定义随之消失，约束解除。但依赖它的分层本身是好的 —— 它让
// 「改 GC 实现」与「改命令行参数校验」在编译期互不影响 —— 所以保留。
// ============================================================================

#include <cstddef>
#include <string>

using std::size_t;

// arena 默认块大小。**单一来源**：ArenaAllocator::DEFAULT_BLOCK_SIZE 与
// --gc-arena-size 的默认值都取这里，避免「帮助文本写 16MB、代码里是 8MB」
// 这种只有跑 `--help` 才发现的不一致。
static const size_t DEFAULT_ARENA_BLOCK_SIZE = 16 * 1024 * 1024;   // 16MB

// arena 块大小下限。**同样单一来源**：命令行校验与 ArenaAllocator 内部的
// 夹取都读这一个值 —— 命令行给用户一句能照着改的话，ArenaAllocator 给内部
// 调用者一个兜底，两边不可能说出不同的数。
static const size_t MIN_ARENA_BLOCK_SIZE = 64 * 1024;              // 64KB

enum class GcStrategy {
    MarkSweep,   // 默认。VM 内建 GarbageCollector，行为与本轮之前逐字节相同
    None,        // arena + 不回收
};

struct GcOptions {
    GcStrategy strategy = GcStrategy::MarkSweep;
    size_t arenaBlockSize = DEFAULT_ARENA_BLOCK_SIZE;
};

inline const char* gcStrategyName(GcStrategy s) {
    switch (s) {
        case GcStrategy::MarkSweep: return "mark-sweep";
        case GcStrategy::None:      return "none";
    }
    return "mark-sweep";
}

// 全部可用策略名，拼进错误消息用。用户不该为了改对一个参数去翻文档。
inline std::string gcStrategyChoices() { return "mark-sweep（默认）| none"; }

// ── 策略名解析 ──────────────────────────────────────────────────────────────
//
// **只认上面两个名字**：不做前缀匹配、不做大小写折叠、不做「认不出来就当默认」。
//
// 为什么要这么严：这条参数直接决定进程的内存行为。`--gc=none` 打错成
// `--gc=non` 而被静默当成 mark-sweep，用户会得到一个「以为自己开了 arena
// 却还在回收」的进程，然后花几小时去怀疑分配器。宁可拒绝启动。
//
// 它没有别的失败模式（不需要数值、不需要读文件），所以错误消息只需要说清
// 「你给的是什么」和「能填什么」两件事。
inline bool parseGcStrategy(const std::string& s, GcStrategy& out, std::string& err) {
    if (s == "mark-sweep") { out = GcStrategy::MarkSweep; return true; }
    if (s == "none")      { out = GcStrategy::None;      return true; }
    err = "未知的 GC 策略 '" + s + "'。可用值: " + gcStrategyChoices();
    return false;
}

// ── 字节数解析（严格）────────────────────────────────────────────────────────
//
// **不用 std::stoull** —— 实测它的松散行为（g++ / MinGW-w64，本轮实测）：
//
//     stoull("12abc") = 12                   ← 静默截断
//     stoull("-1")    = 18446744073709551615  ← 负数变成天文数字
//     stoull(" 42")   = 42                   ← 静默吃空白
//     stoull("+7")    = 7
//     stoull("0x10")  = 0                    ← 十六进制字面量变成「不限制」
//     stoull("")      = 抛 std::invalid_argument
//     stoull("99999999999999999999999") = 抛 std::out_of_range
//
// 最后一条最危险：`--gc-arena-size=0x1000000` 会静默变成「0 = 不限制」，
// 而用户以为自己设了 16MB，然后疑惑「为什么 arena 这么省内存」。
//
// 顺带一提：现有 `--max-heap`（main.cpp 的 std::stoull 分支）有同一份松散，
// `--max-heap 12abc` = 12、`--max-heap 0x10` = 0（= 不限制）。本轮未改它
// （不在本任务范围，且改了可能影响别的线正在做的 OOM 复现命令），
// 但这是个真缺陷，见报告 §8。
inline bool parseByteSize(const std::string& s, size_t& out, std::string& err) {
    if (s.empty()) {
        err = "需要一个字节数，例如 " + std::to_string(DEFAULT_ARENA_BLOCK_SIZE) + "（16MB）";
        return false;
    }
    size_t v = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c < '0' || c > '9') {   // 拒绝 + - 空白 . 逗号 和任何非数字字符
            err = "'" + s + "' 不是合法的字节数（只接受十进制数字；不接受正负号、"
                  "空白、0x 前缀、千分位）";
            return false;
        }
        const size_t d = static_cast<size_t>(c - '0');
        if (v > (SIZE_MAX - d) / 10) {   // 溢出检查：不靠抛异常
            err = "'" + s + "' 过大，超出 size_t 范围";
            return false;
        }
        v = v * 10 + d;
    }
    out = v;
    return true;
}

// ── 运行期选项的落点 ────────────────────────────────────────────────────────
//
// 为什么不放进 Interpreter::Config：Config 在 interpreter/Interpreter.hpp，
// 本轮所有权表里没有它，且它是 M1-D 的接线位置。所以这里用一个显式的全局
// + 访问器 —— **M1-D 的接线成本 = 1 个 include + 1 行读值**（报告 §5 给了
// 那两行的具体写法），而本轮不用碰不属于我的文件。
//
// 全局可变状态是**刻意的妥协**，不是偷懒：这个选项在 main() 里解析一次、
// 在 Interpreter 构造之前读一次，生命周期与现有 Config 完全重合，也没有
// 并发写者。换成 Config 字段更好 —— 但那是 M1-D 的文件，交接完成后本函数
// 可以退化成一行转发。
inline GcOptions& gcOptions() {
    static GcOptions opts;
    return opts;
}

// ============================================================================
// B0.3：`import "gc"` —— 程序级内存策略声明
// ============================================================================
//
// ## 语义（doc/CHANGE-DEFAULT-NOGC-AND-AOT.md §3.1）
//
//     没有 import "gc"  →  默认路径（B2 落地后为逃逸分析 + 栈/arena）
//     有   import "gc"  →  GC 模式（等价 be191d0 行为）
//
// `import "gc"` 是**运行期策略开关，不是源码注入**。它改的是「VM 选哪个
// 内存后端」，所以不能照抄 Prelude 的「包 = 注入源码」做法（§2.4/§3.1）。
//
// ## 为什么是字符串形式而不是 `import gc` 关键字
//
// 实测（build/agent-b03）：不带引号的 `import gc` 是**两条既有缺陷**的组合，
// 而关键字化 `gc` 会把一个极常见的标识符变成保留字：
//
//   1. `preprocessImports` 从 `import` 往后扫到**下一个 `;`**，
//      期间取**最后一个 STRING** 当模块名 —— 于是 `import gc` 会把后面
//      毫不相干的 `print("after")` 里的 `"after"` 当成模块名，
//      实测报 `无法找到模块: after.eko`。
//   2. `import` 后面**没有 `;`** 时，Compiler 的跳过分支
//      （Compiler.hpp 的 IMPORT 分支）会一路吃到 token 流末尾，
//      实测 `import gc\nprint(42)` 变成 **rc=0 且没有任何输出** ——
//      整段程序被静默吞掉。
//
// 关键字化并不修掉这两条（它们在 import 语句的**扫描**与**跳过**里），
// 却额外让 `gc := 1` / `func gc()` / `m.gc` / map 键 `"gc"` 全部变成语法错误。
// 字符串形式零 Lexer 改动、与其它 import 完全一致，所以选它。
//
// ## 优先级：程序 import **高于** `--gc` 命令行
//
//     程序 import "gc"   >   --gc=none / --gc=mark-sweep
//
// 理由：§3.2 已经否决了「import 只是声明意图」，import gc = 整个程序切 GC 模式。
// 如果命令行能悄悄把一个显式声明了 GC 的程序跑成无 GC，那用户写下的
// `import "gc"` 就是一句** ineffective 的声明** —— 这正是本轮明令禁止的
// 「静默忽略」。宁可命令行被程序覆盖，也不能让声明不作数。
//
// 反过来（`--gc=none` 且程序**没有** import）不受影响：仍然走 none，
// 这是运维/测试需要的显式覆盖能力。
//
// 代价要说清：`--gc=none` 无法再用来把一个 import gc 的程序跑成 arena。
// 若将来需要「强制覆盖程序声明」，应另加一个显式开关并同样报错/记录，
// 而不是悄悄反转优先级。

// 内置包名。**保留名**：用户自建的 `gc.eko` 会被它遮蔽，所以
// loadModule 之前必须显式检查并报错（见 Interpreter::preprocessImports）。
inline const char* const GC_BUILTIN_MODULE = "gc";

inline bool isGcBuiltinModule(const std::string& s) {
    return s == GC_BUILTIN_MODULE;
}

// 应用 `import "gc"`。返回**策略是否发生了变化** —— 调用方需要据此重建 VM
// （VM 的 GC 在 Interpreter 构造时就定下了，晚改 gcOptions() 不会换掉它）。
inline bool applyGcImportToOptions() {
    if (gcOptions().strategy == GcStrategy::MarkSweep) return false;
    gcOptions().strategy = GcStrategy::MarkSweep;
    return true;
}

#endif  // GC_OPTIONS_HPP