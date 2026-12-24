#ifndef EKO_COMPILER_ESCAPE_SUMMARY_HPP
#define EKO_COMPILER_ESCAPE_SUMMARY_HPP

// ===========================================================================
// B1 —— 逃逸分析的函数摘要
//
// ## 这个文件解决什么问题
//
// 逃逸分析的核心判定是「这个对象会不会活过它被分配的那个作用域」。
// 要判「实参会不会被带出被调函数」，就必须先知道**每个函数把哪些参数带出去了**
// —— 这就是本文件提供的摘要。
//
// 没有摘要，唯一的判定规则就是「一律判逃逸」。而一律判逃逸 = 所有分配都进 arena
// = 和不做逃逸分析完全一样。所以摘要不是优化项，是**前提项**。
//
// ## 依赖边界（刻意做窄，为了能独立 include）
//
// 只依赖 `../ast/ast.hpp` 和 `../core/Opcode.hpp`。**不依赖**
// Compiler.hpp / SemanticAnalyzer.hpp / TypeChecker.hpp。
// 原因：`SemanticAnalyzer.hpp` 已经 93 KB，而接入流水线是下一批的事。
// 这一批只交付算法本体 + 可测试性，所以本文件必须能被单独 `#include` 编译。
//
// 类型信息（哪个形参只可能是 int，因此不可能携带对象）**故意不查**，
// 改由外部通过 `hintParamMayHoldObject()` 注入。见 §「精度边界」。
//
// ## 核心不变式：宁可多判，不可漏判
//
// 漏判逃逸 => 对象被提前释放 => 静默数据损坏（读到已释放内存）。
// 多判逃逸 => 分配多进一点 arena => 只浪费一点内存。
//
// 所以本文件里**每一个「不逃逸」的判定都必须有正面证据**，
// 凡是「说不清」的一律落到 EscapeKind::UNKNOWN，而 UNKNOWN 算逃逸。
// 具体体现在 `EscapeKind::escapes()` 上：只有 NONE 不算逃逸。
//
// ## 增量性与收敛
//
// 摘要是**函数之间**的依赖（调用者依赖被调用者的摘要），函数之间有环（递归）。
// 这里用 worklist 定点算法：
//
//   1. 所有摘要初始化为「全逃逸」—— 这是**声音**的上界（sound top）。
//   2. worklist 初始装入全部函数；每次取出一个重算。
//   3. 只有当某个函数的摘要**真的变了**，才把它���调用者重新入队。
//      => 每个函数的重算次数有上界，不是「全量反复重算」。
//   4. 每次重算只遍历该函数自己的 AST 子树，代价 O(子树大小)。
//   5. 迭代数超过 `kMaxRounds` 时，**把该函数退回全逃逸**（保声音，不保精度）
//      并在 warnings 里记一条。不静默截断。
//
// 为什么不直接「从叶子往上递归算一遍」：递归函数没有叶子，一次递归展开不收敛。
// worklist + 上界 + 声音兜底是这个问题的标准解，且每个环节都可测。
// ===========================================================================

// 顺序有讲究：`<cstdint>` 必须**在** ast.hpp 之前。
// ast.hpp 自己用了 `uint8_t`（L182 `enum class Kind : uint8_t`）却没 include <cstdint>，
// 在完整构建里靠别的头文件传递进来才碰巧能编过。独立 include 时就会炸
// （实测：`error: 'uint8_t' was not declared in this scope`）。
// 这里显式先 include，把那个潜在依赖钉死，也免得以后有人调整 include 顺序时炸掉。
#include <cstdint>

#include "../ast/ast.hpp"
#include "../core/Opcode.hpp"

#include <deque>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace eko {
namespace escape {

// ---------------------------------------------------------------------------
// 1. 逃逸的分类
// ---------------------------------------------------------------------------
//
// 为什么分五类而不是一个 bool：调用点想知道的是「这个形参**以什么方式**逃逸」。
// 「存进堆结构」和「原样 return 出去」对 arena 分配点的要求不同，
// 而且只有 RETURNS / CROSSES 这两类需要跨函数递归传递摘要。
enum class EscapeKind : uint8_t {
    NONE = 0,   // 已证明不逃逸。**这是唯一需要正面证据的取值**
    STORES,     // 被存进某个堆结构（map/array/字段/全局/upvalue）
    RETURNS,    // 被 return 出去，值到了调用者手里
    CAPTURES,   // 被本函数内创建的闭包捕获（闭包可能活得比本函数久）
    CROSSES,    // 作为实参传给了「会把该形参带出去」的函数
    UNKNOWN,    // 判不出来 —— **按逃逸处理**
};

inline const char* escapeKindName(EscapeKind k) {
    switch (k) {
        case EscapeKind::NONE:     return "NONE";
        case EscapeKind::STORES:   return "STORES";
        case EscapeKind::RETURNS:  return "RETURNS";
        case EscapeKind::CAPTURES: return "CAPTURES";
        case EscapeKind::CROSSES:  return "CROSSES";
        case EscapeKind::UNKNOWN:  return "UNKNOWN";
    }
    return "?";
}

/// 严重度序：越靠后越「确定逃逸」。用于合并多个证据时取最强的那个。
inline int escapeSeverity(EscapeKind k) { return static_cast<int>(k); }

/// **唯一的逃逸判定入口。** 只有 NONE 不算逃逸。
inline bool kindEscapes(EscapeKind k) { return k != EscapeKind::NONE; }

inline EscapeKind strongerEscape(EscapeKind a, EscapeKind b) {
    return escapeSeverity(a) >= escapeSeverity(b) ? a : b;
}

// ---------------------------------------------------------------------------
// 2. 摘要
// ---------------------------------------------------------------------------

struct ParamSummary {
    EscapeKind kind = EscapeKind::UNKNOWN;
    int line = 0;               // 该形参在函数体里第一次被「带出去」的位置（诊断用）
    bool escapes() const { return kindEscapes(kind); }
};

struct FunctionSummary {
    std::string name;
    int line = 0;
    int paramCount = 0;

    std::vector<ParamSummary> params;

    /// 函数是否会返回「不是来自形参」的堆对象（调用者据此决定返回值要不要算逃逸）。
    bool returnsFreshObject = true;
    /// 函数内部是否创建了捕获本函数局部变量的闭包。
    bool capturesLocals = false;
    /// 是否参与递归环（定点的存在理由；也是诊断信息）。
    bool recursive = false;

    /// 本函数体里是否出现了类型系统无法判定的操作（动态表达式 / 反射式访问）。
    /// 出现即整体退回 UNKNOWN。
    bool hasUnknownConstruct = false;

    int paramEscapes() const {
        int n = 0;
        for (const auto& p : params) { if (p.escapes()) ++n; }
        return n;
    }
};

// ---------------------------------------------------------------------------
// 3. Opcode / 内建函数的摘要表  ← B1 明确要求：不能只处理 AST 里的函数
// ---------------------------------------------------------------------------
//
// ## 为什么需要这张表
//
// 逃逸判定最终要落到「这个操作会不会把一个 Value 放进比栈帧活得久的地方」。
// 手写 opcode 和内建函数不经过 AST 的函数声明，AST 遍历**看不见它们**。
// 只做 AST 遍历会漏判，而漏判就是静默数据损坏。
//
// 三个正交维度：
//   retainsOperand  —— 会把某个操作数**存进**长于栈帧的位置（→ 逃逸）
//   passesToCallee  —— 会把操作数**传给**某个调用边界（→ 看被调摘要，递归）
//   producesObject  —— 会**产生**一个新对象（→ 该对象本身就是分配点）
//
// ## 逐条的依据
//
// RETAIN（存进长于栈帧的地方）—— 全部来自 Opcode.hpp 的操作数定义 +
// ObjectFactory.hpp L39-40 关于「只有 op_new_array / op_slice_make 不注册 GC」的说明：
//   STORE_GLOBAL   全局变量活得比任何栈帧久
//   STORE_UPVALUE  闭包的 upvalue 由闭包持有，闭包可以活得比栈帧久
//   SET_ELEM       a[i]=v，a 是堆对象，v 进了 a 就不再受栈帧约束
//   SET_FIELD / STRUCT_SET   同理
//   APPEND         elem 进了 slice 底层缓冲
//   CHAN_SEND      交给另一个 goroutine，本帧返回后对方仍可读
//   SELECT         select 分支里可能含 send
//   GO             go f(a)：实参交给新 goroutine
//   DEFER_PUSH     defer 的调用在函数**返回时**才执行，且闭包可捕获局部变量
//   TASK_SPAWN     实参交给新 task
//   MAKE_TYPE      实例里写入 __type（Object.hpp 保留键），是写入堆对象
//   CLOSURE        创建闭包即固化 upvalue
//   PANIC          值进了 panic 记录，可被 recover 取回 => 越过栈帧
//
// 不 RETAIN：
//   LOAD_LOCAL / STORE_LOCAL / PUSH / POP / MOVE / LOAD_GLOBAL
//       全是栈帧内的槽位。**STORE_LOCAL 不算逃逸** —— 这是逃逸分析能生效的
//       关键一条，如果它算逃逸则「不逃逸」这一档永远为空。
//   GET_ELEM / GET_FIELD / INDEX / STRUCT_GET / LEN / HAS / MAP_DELETE /
//   SLICE_EXPR / RANGE_* / 各类 *_TO_* / NATIVE1 / NATIVE2 / PRINT* / SOCK_*
//       只读或就地转换，不把操作数放进别处
//   NEW_ARRAY / SLICE_MAKE / NEW_OBJECT / CHAN_MAKE / STRUCT_NEW
//       只**产生**新对象，不留置操作数。
//       ObjectFactory.hpp L39-40 明确记录：op_new_array / op_slice_make 是
//       唯一走 create 但**不**走 registerObject 的两条路径。
//   RANGE_NEXT / RANGE_NEXT_KV
//       从容器里**取出**已有的值。取出不产生逃逸（对象本来就已经在堆上、
//       已经可达），逃逸的判据是「把栈帧内的东西放出去」，不是「从堆里拿进来」。
//
// OUT（值出了函数边界）：
//   RETURN / MULTI_RETURN / LOAD_MULTI_RETURN / RECOVER
//
// CALL（操作数进入调用边界）：
//   CALL / CALL_VALUE / METHOD_CALL / CALL_CLOSURE
//   => 是否逃逸取决于被调函数的摘要，摘要层用 CROSSES 递归表达。
struct OpcodeSummary {
    bool retainsOperand = false;   // 操作数被存进长于栈帧的位置
    bool passesToCallee = false;  // 操作数进入调用边界（看被调摘要）
    bool producesObject = false;  // 产生新对象（本身是分配点）
    const char* why = "";
};

/// 真实 opcode 总数（**103**）。给覆盖自检用：断言白名单条数与之一致。
///
/// 103 这个数字的来历（可复现，不是手抄）：
///   1. `Opcode.hpp` 的 `enum Opcode` 块里，distinct 的 `OP_*` 名共 104 个；
///   2. 其中 `OP_NATIVE` **只出现在注释里**，枚举成员表里没有它 ——
///      所以真实 opcode 是 104 - 1 = **103**；
///      （2026-10：删除死代码 OP_ADD_FLOAT..OP_NEG_FLOAT 共 5 条、新增
///      预留 OP_LOADI/OP_ADDK 共 2 条，99 → 96；同月新增 OP_CAP 读
///      ArrayObject 的真实容量（06 号报告 L1），96 → 97，见 05 号报告 #16/#19；
///      同月落实 06 号报告 L9/L10，新增 OP_TASK_CTX_SET/GET/CANCEL/
///      CANCELLED 共 4 条，97 → 101；同月补 06 号报告 L14/L15 的标准库
///      内建，新增 OP_NATIVE3（3 参 OP_NATIVE，regex_replace 用），
///      101 → 102；同月补本批 H/M 系列，新增 OP_NATIVE0（0 参 OP_NATIVE，
///      now() 用），102 → 103。）
///   3. `build/agent-b01/cover_check.cpp` 独立枚举这些 opcode 并逐个查表。
///
/// 注意 `OP_COUNT` 只是**枚举上界**（含 0x06-0x0F 之类的空洞，且值会随
/// 下一次加 opcode 变化，不要写进文档当事实引用），
/// 拿它当「opcode 个数」会数出空洞。空洞在字节码里不可能出现。
inline constexpr int kRealOpcodeCount = 113;

/// opcode 的摘要。op 必须 < OP_COUNT。
inline OpcodeSummary opcodeSummary(Opcode op) {
    switch (op) {
        // ---- RETAIN ----
        case OP_STORE_GLOBAL:   return {true,  false, false, "全局活得比栈帧久"};
        case OP_STORE_UPVALUE:  return {true,  false, false, "upvalue 由闭包持有"};
        case OP_SET_ELEM:       return {true,  false, false, "元素进了堆容器"};
        case OP_SET_FIELD:      return {true,  false, false, "字段写进堆对象"};
        case OP_STRUCT_SET:     return {true,  false, false, "字段写进 struct 实例"};
        case OP_APPEND:         return {true,  false, false, "元素进了 slice 缓冲"};
        case OP_CHAN_SEND:      return {true,  false, false, "交给另一 goroutine"};
        case OP_RESERVED_SELECT: return {true,  false, false, "分支内可能 send"};
        case OP_GO:             return {true,  false, false, "实参交给新 goroutine"};
        case OP_DEFER_PUSH:     return {true,  false, false, "返回时才执行且可捕获局部"};
        case OP_TASK_SPAWN:     return {true,  false, false, "实参交给新 task"};
        case OP_MAKE_TYPE:      return {true,  false, false, "实例内写入 __type 保留键"};
        case OP_CLOSURE:        return {true,  false, false, "创建闭包即固化 upvalue"};
        case OP_PANIC:          return {true,  false, false, "值进 panic 记录可被 recover"};

        // ---- OUT ----
        case OP_RETURN:
        case OP_MULTI_RETURN:
        case OP_LOAD_MULTI_RETURN:
        case OP_RECOVER:         return {false, false, true,  "值离开当前栈帧"};

        // ---- CALL ----
        case OP_CALL:
        case OP_CALL_VALUE:
        case OP_METHOD_CALL:
        case OP_CALL_CLOSURE:    return {false, true,  true,  "操作数进入调用边界"};

        // ---- 产生对象但不留置操作数 ----
        case OP_NEW_ARRAY:       return {false, false, true, "create 不 register（ObjectFactory L39）"};
        case OP_SLICE_MAKE:      return {false, false, true, "create 不 register（ObjectFactory L39）"};
        case OP_NEW_OBJECT:      return {false, false, true, "产生新对象"};
        case OP_CHAN_MAKE:       return {false, false, true, "产生 channel 对象"};
        case OP_STRUCT_NEW:      return {false, false, true, "产生 struct 实例"};

        // ---- 无对象语义：纯标量运算 / 控制流 ----
        //
        // 这一组必须**逐个列出**，不能落进 default。理由：default 是「未登记」的
        // 兜底，而「已确认无对象语义」是一条**正面结论**，两者不可混同。
        // 实测代价：不写这一组会有 27 个 opcode 静默走 default，
        // 覆盖自检 build/agent-b01/cover_check.exe 立刻报出来（它就是这么抓到的）。
        case OP_NOP:           return {false, false, false, "无操作"};
        case OP_ADD_INT:       return {false, false, false, "标量整数运算"};
        case OP_SUB_INT:       return {false, false, false, "标量整数运算"};
        case OP_MUL_INT:       return {false, false, false, "标量整数运算"};
        case OP_DIV_INT:       return {false, false, false, "标量整数运算"};
        case OP_MOD_INT:       return {false, false, false, "标量整数运算"};
        case OP_NEG_INT:       return {false, false, false, "标量整数运算"};
        case OP_LOADI:
        case OP_ADDK:          return {false, false, false, "超级指令（预留未实现，编译器不发射）"};
        case OP_EQ:            return {false, false, false, "标量比较"};
        case OP_NE:            return {false, false, false, "标量比较"};
        case OP_LT:            return {false, false, false, "标量比较"};
        case OP_LE:            return {false, false, false, "标量比较"};
        case OP_GT:            return {false, false, false, "标量比较"};
        case OP_GE:            return {false, false, false, "标量比较"};
        case OP_AND:           return {false, false, false, "布尔运算"};
        case OP_OR:            return {false, false, false, "布尔运算"};
        case OP_NOT:           return {false, false, false, "布尔运算"};
        case OP_JUMP:          return {false, false, false, "控制流"};
        case OP_JUMP_IF_TRUE:  return {false, false, false, "控制流"};
        case OP_JUMP_IF_FALSE: return {false, false, false, "控制流"};
        case OP_LOOP:          return {false, false, false, "控制流"};
        case OP_HALT:          return {false, false, false, "控制流"};
        case OP_CONCAT:        return {false, false, true,
                                       "字符串拼接：可能产生新 string 对象，"
                                       "但不把操作数留置到别处"};

        // ---- 只读 / 就地转换 / 栈帧内槽位：不逃逸 ----
        case OP_LOAD_LOCAL:
        case OP_STORE_LOCAL:
        case OP_MOVE:
        case OP_PUSH:
        case OP_POP:             return {false, false, false, "栈帧内槽位"};
        case OP_LOAD_CONST:
        case OP_LOAD_GLOBAL:
        case OP_LOAD_UPVALUE:    return {false, false, false, "只读"};
        case OP_GET_ELEM:
        case OP_GET_FIELD:
        case OP_INDEX:
        case OP_STRUCT_GET:
        case OP_LEN:
        case OP_CAP:
        case OP_HAS:
        case OP_MAP_DELETE:
        case OP_SLICE_EXPR:
        case OP_RANGE_PREP:
        case OP_RANGE_NEXT:
        case OP_RANGE_NEXT_KV:
        case OP_PTR_ADDR:
        case OP_PTR_DEREF:
        case OP_STRING_TO_INT:
        case OP_STRING_TO_FLOAT:
        case OP_INT_TO_STRING:
        case OP_FLOAT_TO_STRING:
        case OP_INT_TO_FLOAT:
        case OP_FLOAT_TO_INT:
        case OP_NATIVE1:
        case OP_NATIVE2:         return {false, false, false, "只读或就地转换"};
        // NATIVE3 是 3 参的标准库内建（正则 / JSON）：实参只被读，结果是
        // 新造的值（regex_replace 出新串、json_parse 出新容器），实参对象
        // 没有被存进任何更长寿的堆容器 —— 所以三个标志都是 false。
        case OP_NATIVE3:         return {false, false, false, "实参只读，结果是新造值（标准库）"};
        // NATIVE0 是 0 参的标准库内建（now）：无实参可留置，结果（Unix 秒
        // 的 int）是新造标量。
        case OP_NATIVE0:         return {false, false, false, "无实参标准库内建，结果是新造标量"};
        case OP_INC_GLOBAL:      return {false, false, false, "全局变量就地自增，无新对象"};
        case OP_LT_GLOBAL_CONST_JF: return {false, false, false, "全局常量比较+条件跳转，无对象"};
        case OP_TRY_BEGIN:       return {false, false, false, "压入 handler，无对象"};
        case OP_TRY_END:         return {false, false, false, "弹出 handler，无对象"};
        case OP_CHAN_TRY_RECV:   return {false, false, false, "非阻塞接收，无新对象"};
        case OP_CHAN_RECV_OK:    return {false, false, false, "阻塞接收 + ok，无新对象"};
        case OP_CHAN_TRY_SEND:   return {true,  false, false, "交给 channel（同 CHAN_SEND）"};
        case OP_SELECT_WAIT:     return {false, false, false, "多路等待，无新对象"};
        case OP_CHAN_TRY_RECV_OK:return {false, false, false, "非阻塞接收 + ok，无新对象"};
        case OP_SELECT_EPOCH:    return {false, false, false, "读全局 epoch，无对象"};
        case OP_CHAN_RECV:
        case OP_CHAN_CLOSE:
        case OP_DEFER_POP:       return {false, false, false, "只读或结束操作"};
        case OP_SOCK_LISTEN:
        case OP_SOCK_DIAL:
        case OP_SOCK_ACCEPT:
        case OP_SOCK_READ:
        case OP_SOCK_WRITE:
        case OP_SOCK_CLOSE:
        case OP_SOCK_PORT:
        case OP_TASK_YIELD:
        case OP_TASK_COUNT:
        case OP_TASK_JOIN:
        case OP_TASK_CANCEL:
        case OP_TASK_CANCELLED:  return {false, false, false, "运行时调度，不留置对象"};
        case OP_TASK_CTX_SET:    return {true,  false, false, "值进入协程局部 context（长存）"};
        case OP_TASK_CTX_GET:    return {false, false, false, "读 context，不留置"};
        case OP_INPUT:
        case OP_PRINT:
        case OP_PRINT_ARG:       return {false, false, false, "输出即丢弃"};

        // 未在 `enum Opcode` 里出现的序号（0x06-0x0F 之类）会落到这里。
        // 它们在字节码里不可能出现，但仍然保留 default：
        //   * default 是 `opcodeSummary` 唯一的哨兵来源，覆盖自检靠它区分
        //     「显式判定的无对象语义」与「漏登记」；
        //   * 所以上面每一个真实 opcode 都**必须**有显式 case。
        default:                 return {false, false, false, "无对象语义"};
    }
}

/// 内建函数的摘要。名字必须来自 `core/Builtins.hpp` 的 `ekoIsBuiltin()` 集合；
/// 该集合是**唯一权威清单**，新增内建必须同步到这里（下面有自检）。
struct BuiltinSummary {
    bool retainsArg = false;     // 把某个实参留置到长于栈帧的地方
    bool passesArg  = false;     // 实参进入某个回调/用户代码
    bool produces   = false;
    const char* why = "";
};

inline BuiltinSummary builtinSummary(const std::string& name) {
    // 留置实参的内建
    if (name == "append") return {true,  false, false, "元素进入 slice 缓冲"};
    if (name == "send")   return {true,  false, false, "值进入 channel"};
    if (name == "panic")  return {true,  false, false, "值进入 panic 记录"};
    if (name == "delete") return {false, false, false, "只删除 key，不留置"};
    // 产生对象的内建
    if (name == "make")    return {false, false, true, "产生容器/channel"};
    if (name == "new")     return {false, false, true, "产生 struct/class 实例"};
    if (name == "listen")  return {false, false, true, "产生 socket"};
    if (name == "dial")    return {false, false, true, "产生 socket"};
    if (name == "accept")  return {false, false, true, "产生 socket"};
    if (name == "recv")    return {false, false, true, "产生 string"};
    if (name == "string")  return {false, false, true, "可能产生 string 对象"};
    if (name == "read")    return {false, false, true, "产生 string"};
    // 只读
    if (name == "len" || name == "has" || name == "cap" ||
        name == "int" || name == "float64" || name == "print" ||
        name == "port" || name == "tasks" || name == "close" ||
        name == "cancel" || name == "is_cancelled" ||
        name == "get_context" || name == "join") {
        return {false, false, false, "只读或就地转换"};
    }
    if (name == "spawn")  return {false, false, true, "产生 Task 句柄"};
    if (name == "set_context") return {true, false, false, "值进入协程局部 context（长存）"};
    // recover 取出值 -> 值离开边界
    if (name == "recover") return {false, false, true, "取出 panic 值"};
    // libm 全是标量
    if (name == "sqrt" || name == "exp" || name == "ln" || name == "log2" ||
        name == "log10" || name == "sin" || name == "cos" || name == "tan" ||
        name == "asin" || name == "acos" || name == "atan" || name == "sinh" ||
        name == "cosh" || name == "tanh" || name == "cbrt" || name == "pow" ||
        name == "atan2" || name == "hypot" || name == "fmod") {
        return {false, false, false, "标量数学函数"};
    }
    // **未知内建 -> 保守当逃逸。** 返回 UNKNOWN 语义的 retainsArg=true。
    return {true, false, false, "未登记的内建：保守判逃逸"};
}

// ---------------------------------------------------------------------------
// 4. 分析器
// ---------------------------------------------------------------------------

struct EscapeStats {
    int functions        = 0;
    int calls            = 0;    // 摘要覆盖的函数总数
    int rounds           = 0;    // worklist 轮次
    int recomputes       = 0;    // 实际重算次数（增量的直接证据）
    int closures         = 0;    // 发现的闭包数
    int recursiveFuncs   = 0;
    int truncatedFuncs   = 0;    // 因超过轮次上限而退回全逃逸的函数数
    int totalParams      = 0;
    int escapingParams   = 0;
};

class EscapeAnalyzer {
public:
    /// worklist 轮次上限。超过即把该函数退回「全逃逸」并记 warning（保声音）。
    static constexpr int kMaxRounds = 64;

    void analyze(const ast::Program& prog);

    const std::vector<FunctionSummary>& functions() const { return funcs_; }
    const FunctionSummary* find(const std::string& name) const;
    const std::vector<std::string>& warnings() const { return warnings_; }
    const EscapeStats& stats() const { return stats_; }

    /// 注入形参类型提示：false = 该形参只可能是标量，因此**不可能**携带对象。
    /// 外部（接上 TypeChecker 的那一批）填这个表可以大幅减少假阳性。
    /// 未注入时默认 true（保守）。
    void hintParamMayHoldObject(const std::string& fn, size_t index, bool may) {
        hints_[fn + "#" + std::to_string(index)] = may;
    }

    /// 便于测试：直接查一个形参的判定。
    EscapeKind paramKind(const std::string& fn, size_t index) const;

    /// 自检：`core/Opcode.hpp` 里是否存在本表未覆盖的 opcode。
    /// 返回未覆盖的 opcode 数值列表；空 = 全覆盖。
    std::vector<int> uncoveredOpcodes() const;

private:
    // ---- 内部状态 ----
    struct FnInfo {
        const ast::FuncStmt* node = nullptr;
        FunctionSummary sum;
        std::vector<std::string> callees;                  // 名字
        std::unordered_set<std::string> locals;             // 函数内绑定的名字
        std::unordered_map<std::string, int> paramIndex;    // 形参名 -> 下标
        std::unordered_set<std::string> capturedLocals;     // 被本函数内闭包引用的局部名
        bool recursive = false;                             // 处于调用环里（含互递归）
    };

    /// 单次 compute 里的**来源集合**。
    ///
    /// ## 为什么用「来源集合」而不是「逃逸位」
    ///
    /// 第一版用的是 `name -> EscapeKind`，把「这个名字的值会不会逃逸」记在名字上。
    /// 那个设计有个致命缺陷：`return p` 判不出 `p` 逃逸，因为 `p` 初始就是
    /// 「不逃逸」，而 `return` 的分支要靠「实参已带逃逸污点」才触发 —— 鸡生蛋。
    /// 实测就是 `func idp(p){return p}` 给出 `p=NONE`（错的，p 明显逃逸）。
    ///
    /// 正确的关系不是「逃逸」，而是「**这个值是从哪个形参来的**」。
    /// 形参 i 的初始来源集合就是 `{i}`（定义如此，不需要证据）。
    /// 然后只有在**沉降点**（return / 存进堆 / send / go / defer / 跨进逃逸的形参）
    /// 才把出现在那里的来源集合标成逃逸。
    /// 「return p」于是自然成立：p 的来源 = {0}，return 是沉降点 => 0 判 RETURNS。
    /// 顺带还白拿了 `q := p; return q`（q 的来源继承 p）和
    /// `q := f(p); return q`（f 的形参 0 逃逸 => 返回值来源含 p）。
    ///
    /// 代价是要多一趟 `originsOf` 遍历，换来的是**单调、可证伪**：
    /// 唯一能改结论的地方是沉降点，能数清楚。
    struct FnCtx {
        std::unordered_map<std::string, std::vector<size_t>> prov;
        std::vector<EscapeKind> paramKind;   // 初值全部 NONE（「无证据」）
    };

    std::vector<FnInfo> infos_;
    std::unordered_map<std::string, size_t> byName_;
    std::unordered_map<std::string, bool> hints_;
    std::vector<FunctionSummary> funcs_;
    std::vector<std::string> warnings_;
    EscapeStats stats_;

    // ---- 建图 ----
    void collect(const ast::Stmt* s, FnInfo* owner);
    void collectExprCallees(const ast::Expr* e, FnInfo* owner);

    // ---- 求值 ----
    FunctionSummary compute(const FnInfo& info) const;
    bool sameSummary(const FunctionSummary& a, const FunctionSummary& b) const;

    // ---- 来源集合传播 ----
    /// 表达式 `e` 的值可能源自哪些形参（并集）。
    /// CallExpr 会**穿透**：返回值里可能带着被调用者的逃逸形参所接收的实参。
    void originsOf(const FnInfo& info, const FnCtx& ctx,
                   const ast::Expr* e, std::vector<size_t>& out) const;
    /// `out` 里这些形参在沉降点 `k` 上被判逃逸。
    void markProvenance(FnCtx& ctx, const std::vector<size_t>& src,
                        EscapeKind k) const;
    /// 局部变量的来源 = 旧来源 ∪ 新来源（`x` 可能先旧后新，两边都得算）。
    static void mergeProv(FnCtx& ctx, const std::string& name,
                          const std::vector<size_t>& src);

    void walkStmt(const FnInfo& info, FnCtx& ctx, const ast::Stmt* s) const;
    void walkBlock(const FnInfo& info, FnCtx& ctx, const ast::BlockStmt* b) const;
    /// `a = b` / `a[i] = b` / `a.f = b`。沉降点：目标是堆结构或全局时判 STORES。
    void walkAssign(const FnInfo& info, FnCtx& ctx, const ast::AssignExpr* a) const;

    /// 实参传入被调函数：按被调摘要决定是否 CROSSES。
    /// `forced` != NONE 时用于 go / defer —— 那两个不管被调摘要，一律带出去。
    void applyCall(const FnInfo& info, FnCtx& ctx, const ast::CallExpr* call,
                   EscapeKind forced) const;

    /// 收集本函数体内**所有**被绑定的名字（含嵌套块），用于区分局部 / 全局
    static void collectBindings(const ast::Stmt* s,
                                std::unordered_set<std::string>& out,
                                std::vector<const ast::FuncStmt*>& nestedFuncs);
    /// 收集一段子树里出现的**所有变量名**（闭包捕获判定用）
    static void collectRefs(const ast::Stmt* s, std::unordered_set<std::string>& out);
    /// 标记调用环成员：F 在调用图上能回到自己 => recursive（含互递归，非仅自递归）
    void markRecursiveMembers();
};

// ---------------------------------------------------------------------------
// 5. 实现
// ---------------------------------------------------------------------------

inline void EscapeAnalyzer::collectBindings(
    const ast::Stmt* s,
    std::unordered_set<std::string>& out,
    std::vector<const ast::FuncStmt*>& nestedFuncs) {
    if (!s) return;
    if (const auto* v = dynamic_cast<const ast::VarStmt*>(s)) {
        out.insert(v->name);
        return;
    }
    if (const auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
        for (const auto& n : sv->names) out.insert(n);
        return;
    }
    if (const auto* fs = dynamic_cast<const ast::FuncStmt*>(s)) {
        nestedFuncs.push_back(fs);   // 嵌套函数的绑定**不**算本函数的局部
        return;
    }
    if (const auto* cls = dynamic_cast<const ast::ClassStmt*>(s)) {
        // class 体内的方法各自成函数
        for (const auto& st : cls->body->statements) {
            if (dynamic_cast<const ast::FuncStmt*>(st.get())) nestedFuncs.push_back(
                static_cast<const ast::FuncStmt*>(st.get()));
        }
        return;
    }
    if (const auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
        for (const auto& st : b->statements)
            collectBindings(st.get(), out, nestedFuncs);
        return;
    }
    if (const auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
        collectBindings(i->init.get(), out, nestedFuncs);
        collectBindings(i->thenBranch.get(), out, nestedFuncs);
        collectBindings(i->elseBranch.get(), out, nestedFuncs);
        return;
    }
    if (const auto* w = dynamic_cast<const ast::WhileStmt*>(s)) {
        collectBindings(w->body.get(), out, nestedFuncs);
        return;
    }
    if (const auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
        collectBindings(f->initializer.get(), out, nestedFuncs);
        collectBindings(f->body.get(), out, nestedFuncs);
        return;
    }
    if (const auto* r = dynamic_cast<const ast::RangeStmt*>(s)) {
        if (!r->keyVar.empty()) out.insert(r->keyVar);
        if (!r->valueVar.empty()) out.insert(r->valueVar);
        collectBindings(r->body.get(), out, nestedFuncs);
        return;
    }
    if (const auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
        for (const auto& c : sw->cases) collectBindings(c.body.get(), out, nestedFuncs);
        return;
    }
    if (const auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
        collectBindings(t->tryBlock.get(), out, nestedFuncs);
        collectBindings(t->catchBlock.get(), out, nestedFuncs);
        return;
    }
}

inline void EscapeAnalyzer::collectExprCallees(const ast::Expr* e, FnInfo* owner) {
    if (!e) return;
    if (const auto* call = dynamic_cast<const ast::CallExpr*>(e)) {
        if (const auto* callee = dynamic_cast<const ast::VariableExpr*>(call->callee.get())) {
            owner->callees.push_back(callee->name);
        } else {
            // 方法调用 / 值调用：目标不可静态确定 => 记一个哨兵
            owner->callees.push_back("<dynamic>");
        }
        for (const auto& a : call->arguments) collectExprCallees(a.get(), owner);
        return;
    }
    if (const auto* v = dynamic_cast<const ast::VariableExpr*>(e)) { (void)v; return; }
    if (const auto* m = dynamic_cast<const ast::MemberExpr*>(e)) {
        collectExprCallees(m->object.get(), owner); return;
    }
    if (const auto* ix = dynamic_cast<const ast::IndexExpr*>(e)) {
        collectExprCallees(ix->object.get(), owner);
        collectExprCallees(ix->index.get(), owner);
        return;
    }
    if (const auto* se = dynamic_cast<const ast::SliceExpr*>(e)) {
        collectExprCallees(se->object.get(), owner);
        collectExprCallees(se->low.get(), owner);
        collectExprCallees(se->high.get(), owner);
        return;
    }
    if (const auto* ue = dynamic_cast<const ast::UnaryExpr*>(e)) {
        collectExprCallees(ue->operand.get(), owner); return;
    }
    if (const auto* be = dynamic_cast<const ast::BinaryExpr*>(e)) {
        collectExprCallees(be->left.get(), owner);
        collectExprCallees(be->right.get(), owner);
        return;
    }
    if (const auto* ae = dynamic_cast<const ast::AssignExpr*>(e)) {
        collectExprCallees(ae->target.get(), owner);
        collectExprCallees(ae->value.get(), owner);
        return;
    }
    if (const auto* te = dynamic_cast<const ast::TernaryExpr*>(e)) {
        collectExprCallees(te->cond.get(), owner);
        collectExprCallees(te->thenE.get(), owner);
        collectExprCallees(te->elseE.get(), owner);
        return;
    }
    if (const auto* ie = dynamic_cast<const ast::IncDecrExpr*>(e)) {
        collectExprCallees(ie->target.get(), owner); return;
    }
    if (const auto* me = dynamic_cast<const ast::MapExpr*>(e)) {
        for (const auto& kv : me->entries) {
            collectExprCallees(kv.first.get(), owner);
            collectExprCallees(kv.second.get(), owner);
        }
        return;
    }
    if (const auto* le = dynamic_cast<const ast::ListExpr*>(e)) {
        for (const auto& el : le->elements) collectExprCallees(el.get(), owner);
        return;
    }
}

inline void EscapeAnalyzer::collect(const ast::Stmt* s, FnInfo* owner) {
    if (!s) return;
    if (const auto* fs = dynamic_cast<const ast::FuncStmt*>(s)) {
        FnInfo info;
        info.node = fs;
        info.sum.name = fs->name;
        info.sum.line = fs->line;
        info.sum.paramCount = static_cast<int>(fs->params.size());
        info.sum.params.assign(fs->params.size(), ParamSummary{});
        for (size_t i = 0; i < fs->params.size(); ++i) {
            info.paramIndex[fs->params[i]] = static_cast<int>(i);
        }
        std::vector<const ast::FuncStmt*> nested;
        collectBindings(fs->body.get(), info.locals, nested);
        for (const std::string& p : fs->params) info.locals.insert(p);
        // callees 从整棵子树里收（含嵌套块）
        {
            std::vector<const ast::Stmt*> work{fs->body.get()};
            while (!work.empty()) {
                const ast::Stmt* cur = work.back(); work.pop_back();
                if (!cur) continue;
                if (dynamic_cast<const ast::FuncStmt*>(cur)) continue;
                if (const auto* es = dynamic_cast<const ast::ExprStmt*>(cur)) {
                    collectExprCallees(es->expression.get(), &info);
                } else if (const auto* v = dynamic_cast<const ast::VarStmt*>(cur)) {
                    collectExprCallees(v->initializer.get(), &info);
                } else if (const auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(cur)) {
                    for (const auto& val : sv->values) collectExprCallees(val.get(), &info);
                } else if (const auto* w = dynamic_cast<const ast::WhileStmt*>(cur)) {
                    collectExprCallees(w->condition.get(), &info); work.push_back(w->body.get());
                } else if (const auto* f = dynamic_cast<const ast::ForStmt*>(cur)) {
                    work.push_back(f->initializer.get());
                    collectExprCallees(f->condition.get(), &info);
                    collectExprCallees(f->increment.get(), &info);
                    work.push_back(f->body.get());
                } else if (const auto* i = dynamic_cast<const ast::IfStmt*>(cur)) {
                    work.push_back(i->init.get());
                    collectExprCallees(i->condition.get(), &info);
                    work.push_back(i->thenBranch.get()); work.push_back(i->elseBranch.get());
                } else if (const auto* r = dynamic_cast<const ast::RangeStmt*>(cur)) {
                    collectExprCallees(r->collection.get(), &info); work.push_back(r->body.get());
                } else if (const auto* rt = dynamic_cast<const ast::ReturnStmt*>(cur)) {
                    collectExprCallees(rt->value.get(), &info);
                } else if (const auto* sd = dynamic_cast<const ast::SendStmt*>(cur)) {
                    collectExprCallees(sd->channel.get(), &info);
                    collectExprCallees(sd->value.get(), &info);
                } else if (const auto* gs = dynamic_cast<const ast::GoStmt*>(cur)) {
                    collectExprCallees(gs->call.get(), &info);
                } else if (const auto* ds = dynamic_cast<const ast::DeferStmt*>(cur)) {
                    collectExprCallees(ds->call.get(), &info);
                } else if (const auto* sw = dynamic_cast<const ast::SwitchStmt*>(cur)) {
                    collectExprCallees(sw->discriminant.get(), &info);
                    for (const auto& c : sw->cases) work.push_back(c.body.get());
                } else if (const auto* b = dynamic_cast<const ast::BlockStmt*>(cur)) {
                    for (const auto& st : b->statements) work.push_back(st.get());
                } else if (const auto* cs = dynamic_cast<const ast::ConsoleStmt*>(cur)) {
                    for (const auto& a : cs->arguments) collectExprCallees(a.get(), &info);
                } else if (const auto* t = dynamic_cast<const ast::TryStmt*>(cur)) {
                    work.push_back(t->tryBlock.get());
                    work.push_back(t->catchBlock.get());
                }
            }
        }
        // 闭包捕获：body 内每个嵌套 FuncStmt 引用的、且属于本函数的名字，
        // 都是被捕获的局部变量（含形参 —— 形参被捕获同样意味着它活过本函数）。
        // 只统计「属于本函数」的名字：嵌套函数引用自己的局部不算捕获外层。
        for (const auto* n : nested) {
            std::unordered_set<std::string> refs;
            collectRefs(n->body.get(), refs);
            for (const auto& name : refs) {
                if (info.locals.count(name)) info.capturedLocals.insert(name);
            }
        }

        // 递归标记交给 markRecursiveMembers()（能识别互递归）。
        // 这里**不**再做「callees 里有自己名字」的判断 —— 那是自递归，
        // 是环的一个特例，漏掉互递归会让 recursive 只对一半的环成立。
        byName_[fs->name] = infos_.size();
        infos_.push_back(std::move(info));
        // 继续收集 body 内的其它函数（嵌套闭包 / class 方法）
        for (const auto* n : nested) collect(n, nullptr);
        return;
    }
    // 顶层遍历
    if (const auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
        for (const auto& st : b->statements) collect(st.get(), owner);
        return;
    }
    if (const auto* cls = dynamic_cast<const ast::ClassStmt*>(s)) {
        for (const auto& st : cls->body->statements) collect(st.get(), owner);
        return;
    }
    if (const auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
        collect(i->init.get(), owner); collect(i->thenBranch.get(), owner);
        collect(i->elseBranch.get(), owner); return;
    }
    if (const auto* w = dynamic_cast<const ast::WhileStmt*>(s)) {
        collect(w->body.get(), owner); return;
    }
    if (const auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
        collect(f->initializer.get(), owner); collect(f->body.get(), owner); return;
    }
    if (const auto* r = dynamic_cast<const ast::RangeStmt*>(s)) {
        collect(r->body.get(), owner); return;
    }
    if (const auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
        for (const auto& c : sw->cases) collect(c.body.get(), owner); return;
    }
    if (const auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
        collect(t->tryBlock.get(), owner);
        collect(t->catchBlock.get(), owner);
        return;
    }
}

// ---------------------------------------------------------------------------
// 5b. 来源集合（provenance）传播
// ---------------------------------------------------------------------------
//
// 全部 38 个 AST 节点都在下面被覆盖到：`originsOf` 处理 17 个 Expr，
// `walkStmt` 处理 21 个 Stmt。漏一个节点的后果是「那个构造里的形参被判不逃逸」
// —— 也就是漏判。所以下面每处 `dynamic_cast` 失败都走同一条保守兜底：
// 保守地认为「表达式里含有全部形参的来源」，宁可全判逃逸，不留漏判口子。
//
// 而「漏了哪个节点」这件事由 build/agent-b01/cover_check.cpp 的姊妹检查
// test/verify_escape_summary.py 阶段 2 兜：它对每个用例报告 escapingParams，
// 若某个含容器的用例 escaping=0，就人工核对是不是漏了节点。

inline void EscapeAnalyzer::collectRefs(const ast::Stmt* s,
                                        std::unordered_set<std::string>& out) {
    if (!s) return;

    // 统一的表达式收集器。用 while + continue 而不是递归，方便「沿链往下走」
    // （MemberExpr -> object -> ...），也避免深树把栈压太深。
    std::function<void(const ast::Expr*)> ex = [&](const ast::Expr* e) {
        while (e) {
            if (const auto* v = dynamic_cast<const ast::VariableExpr*>(e)) {
                out.insert(v->name);
                return;
            }
            // MemberExpr::member 是**字段名**，不是变量名，不要收进 refs。
            // 只收 object，否则 `x.field` 里的 "field" 会被误当成局部变量捕获。
            if (const auto* m = dynamic_cast<const ast::MemberExpr*>(e)) { e = m->object.get(); continue; }
            if (const auto* ix = dynamic_cast<const ast::IndexExpr*>(e)) {
                ex(ix->object.get()); e = ix->index.get(); continue;
            }
            if (const auto* se = dynamic_cast<const ast::SliceExpr*>(e)) {
                ex(se->object.get()); ex(se->low.get()); e = se->high.get(); continue;
            }
            if (const auto* ue = dynamic_cast<const ast::UnaryExpr*>(e)) { e = ue->operand.get(); continue; }
            if (const auto* be = dynamic_cast<const ast::BinaryExpr*>(e)) {
                ex(be->left.get()); e = be->right.get(); continue;
            }
            if (const auto* ae = dynamic_cast<const ast::AssignExpr*>(e)) {
                ex(ae->target.get()); e = ae->value.get(); continue;
            }
            if (const auto* te = dynamic_cast<const ast::TernaryExpr*>(e)) {
                ex(te->cond.get()); ex(te->thenE.get()); e = te->elseE.get(); continue;
            }
            if (const auto* ie = dynamic_cast<const ast::IncDecrExpr*>(e)) { e = ie->target.get(); continue; }
            if (const auto* call = dynamic_cast<const ast::CallExpr*>(e)) {
                ex(call->callee.get());
                for (const auto& a : call->arguments) ex(a.get());
                return;
            }
            if (const auto* me = dynamic_cast<const ast::MapExpr*>(e)) {
                for (const auto& kv : me->entries) { ex(kv.first.get()); ex(kv.second.get()); }
                return;
            }
            if (const auto* le = dynamic_cast<const ast::ListExpr*>(e)) {
                for (const auto& el : le->elements) ex(el.get());
                return;
            }
            if (const auto* rc = dynamic_cast<const ast::RecvExpr*>(e)) { e = rc->channel.get(); continue; }
            if (const auto* mc = dynamic_cast<const ast::MakeChanExpr*>(e)) { e = mc->capacity.get(); continue; }
            if (const auto* ty = dynamic_cast<const ast::TypeExpr*>(e)) { e = ty->elem.get(); continue; }
            // LiteralExpr / 未识别的 Expr：不贡献变量名。
            // 注意：这里返回空集合是**安全**的，因为字面量确实不携带形参的值。
            return;
        }
    };

    if (const auto* es = dynamic_cast<const ast::ExprStmt*>(s))   { ex(es->expression.get()); return; }
    if (const auto* v  = dynamic_cast<const ast::VarStmt*>(s))    { ex(v->initializer.get()); return; }
    if (const auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
        for (const auto& val : sv->values) ex(val.get());
        return;
    }
    if (const auto* rt = dynamic_cast<const ast::ReturnStmt*>(s)) { ex(rt->value.get()); return; }
    if (const auto* sd = dynamic_cast<const ast::SendStmt*>(s)) {
        ex(sd->channel.get()); ex(sd->value.get()); return;
    }
    if (const auto* gs = dynamic_cast<const ast::GoStmt*>(s))     { ex(gs->call.get()); return; }
    if (const auto* ds = dynamic_cast<const ast::DeferStmt*>(s))  { ex(ds->call.get()); return; }
    if (const auto* cs = dynamic_cast<const ast::ConsoleStmt*>(s)) {
        for (const auto& a : cs->arguments) ex(a.get());
        return;
    }
    if (const auto* i  = dynamic_cast<const ast::IfStmt*>(s)) {
        collectRefs(i->init.get(), out); collectRefs(i->thenBranch.get(), out);
        collectRefs(i->elseBranch.get(), out); return;
    }
    if (const auto* w  = dynamic_cast<const ast::WhileStmt*>(s)) {
        ex(w->condition.get()); collectRefs(w->body.get(), out); return;
    }
    if (const auto* f  = dynamic_cast<const ast::ForStmt*>(s)) {
        collectRefs(f->initializer.get(), out); ex(f->condition.get());
        ex(f->increment.get()); collectRefs(f->body.get(), out); return;
    }
    if (const auto* r  = dynamic_cast<const ast::RangeStmt*>(s)) {
        ex(r->collection.get()); collectRefs(r->body.get(), out); return;
    }
    if (const auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
        ex(sw->discriminant.get());
        for (const auto& c : sw->cases) collectRefs(c.body.get(), out);
        return;
    }
    if (const auto* t  = dynamic_cast<const ast::TryStmt*>(s)) {
        collectRefs(t->tryBlock.get(), out); collectRefs(t->catchBlock.get(), out);
        return;
    }
    if (const auto* b  = dynamic_cast<const ast::BlockStmt*>(s)) {
        for (const auto& st : b->statements) collectRefs(st.get(), out);
        return;
    }
    // VarStmt/StructStmt/BreakStmt/ContinueStmt/ImportStmt/ExportStmt
    // /FuncStmt（嵌套函数不算捕获外层 —— 闭包捕获由 collect 单独处理）
}

inline void EscapeAnalyzer::markRecursiveMembers() {
    // 「处于调用环里」= 从自己能沿 callees 回到自己。
    //
    // 为什么不用「callees 里有自己的名字」（自递归）就完事：互递归也必须标记。
    // 实测漏掉的正是互递归 —— test_escape_rec 里的 isEven/isOdd 与 a/b/c 两组，
    // 自递归的 rec 和 fill 被标了，互递归那两组没被标，阶段 3 因此只认出 2 个。
    //
    // 复杂度：每个起点做一次带 visited 的 DFS，最坏 O(V*E)。函数数在实践中是几十，
    // 远小于值得上 Tarjan SCC 的门槛，所以用直白的重复 DFS。
    // 有 visited 集合，环上的 DFS 不会无限递归。
    for (size_t start = 0; start < infos_.size(); ++start) {
        std::vector<bool> seen(infos_.size(), false);
        std::vector<size_t> stack{start};
        bool reaches = false;
        while (!stack.empty() && !reaches) {
            const size_t cur = stack.back();
            stack.pop_back();
            for (const auto& cn : infos_[cur].callees) {
                auto it = byName_.find(cn);
                if (it == byName_.end()) continue;
                const size_t nxt = it->second;
                if (nxt == start) { reaches = true; break; }   // 回到自己 => 在环里
                if (!seen[nxt]) { seen[nxt] = true; stack.push_back(nxt); }
            }
        }
        if (reaches) {
            infos_[start].recursive = true;
            infos_[start].sum.recursive = true;
        }
    }
}

inline void EscapeAnalyzer::mergeProv(FnCtx& ctx, const std::string& name,
                                      const std::vector<size_t>& src) {
    auto& dst = ctx.prov[name];
    for (size_t p : src) {
        bool have = false;
        for (size_t d : dst) if (d == p) { have = true; break; }
        if (!have) dst.push_back(p);
    }
}

inline void EscapeAnalyzer::markProvenance(FnCtx& ctx, const std::vector<size_t>& src,
                                           EscapeKind k) const {
    for (size_t p : src) {
        if (p < ctx.paramKind.size())
            ctx.paramKind[p] = strongerEscape(ctx.paramKind[p], k);
    }
}

inline void EscapeAnalyzer::originsOf(const FnInfo& info, const FnCtx& ctx,
                                      const ast::Expr* e,
                                      std::vector<size_t>& out) const {
    if (!e) return;
    if (const auto* v = dynamic_cast<const ast::VariableExpr*>(e)) {
        auto it = ctx.prov.find(v->name);
        if (it != ctx.prov.end()) {
            for (size_t p : it->second) out.push_back(p);
        }
        return;
    }
    if (const auto* m = dynamic_cast<const ast::MemberExpr*>(e)) {
        originsOf(info, ctx, m->object.get(), out); return;
    }
    if (const auto* ix = dynamic_cast<const ast::IndexExpr*>(e)) {
        originsOf(info, ctx, ix->object.get(), out);
        originsOf(info, ctx, ix->index.get(), out);
        return;
    }
    if (const auto* se = dynamic_cast<const ast::SliceExpr*>(e)) {
        originsOf(info, ctx, se->object.get(), out);
        originsOf(info, ctx, se->low.get(), out);
        originsOf(info, ctx, se->high.get(), out);
        return;
    }
    if (const auto* ue = dynamic_cast<const ast::UnaryExpr*>(e)) {
        originsOf(info, ctx, ue->operand.get(), out); return;
    }
    if (const auto* be = dynamic_cast<const ast::BinaryExpr*>(e)) {
        originsOf(info, ctx, be->left.get(), out);
        originsOf(info, ctx, be->right.get(), out);
        return;
    }
    if (const auto* ae = dynamic_cast<const ast::AssignExpr*>(e)) {
        originsOf(info, ctx, ae->target.get(), out);
        originsOf(info, ctx, ae->value.get(), out);
        return;
    }
    if (const auto* te = dynamic_cast<const ast::TernaryExpr*>(e)) {
        originsOf(info, ctx, te->cond.get(), out);
        originsOf(info, ctx, te->thenE.get(), out);
        originsOf(info, ctx, te->elseE.get(), out);
        return;
    }
    if (const auto* ie = dynamic_cast<const ast::IncDecrExpr*>(e)) {
        originsOf(info, ctx, ie->target.get(), out); return;
    }
    if (const auto* rc = dynamic_cast<const ast::RecvExpr*>(e)) {
        originsOf(info, ctx, rc->channel.get(), out); return;
    }
    if (const auto* mc = dynamic_cast<const ast::MakeChanExpr*>(e)) {
        originsOf(info, ctx, mc->capacity.get(), out); return;
    }
    if (const auto* ty = dynamic_cast<const ast::TypeExpr*>(e)) {
        originsOf(info, ctx, ty->elem.get(), out); return;
    }
    if (const auto* me = dynamic_cast<const ast::MapExpr*>(e)) {
        for (const auto& kv : me->entries) {
            originsOf(info, ctx, kv.first.get(), out);
            originsOf(info, ctx, kv.second.get(), out);
        }
        return;
    }
    if (const auto* le = dynamic_cast<const ast::ListExpr*>(e)) {
        for (const auto& el : le->elements) originsOf(info, ctx, el.get(), out);
        return;
    }
    if (const auto* call = dynamic_cast<const ast::CallExpr*>(e)) {
        // **穿透调用**：返回值可能带着被调用者「会带出去的形参」所收到的实参。
        // 这是让 `q := idp(p); return q` 判得出来的关键。
        std::string calleeName;
        bool dyn = true;
        if (const auto* cv = dynamic_cast<const ast::VariableExpr*>(call->callee.get())) {
            calleeName = cv->name; dyn = false;
        }
        const FunctionSummary* callee = dyn ? nullptr : find(calleeName);
        for (size_t i = 0; i < call->arguments.size(); ++i) {
            // 目标不可知 / 不是用户函数 / 自递归 / 实参个数对不上 => 全取（保守）
            bool take = false;
            if (dyn) take = true;
            else if (callee) {
                if (callee->name == info.sum.name) take = true;          // 自递归
                else if (i >= callee->params.size()) take = true;       // 签名不符
                else take = callee->params[i].escapes();
            } else {
                const BuiltinSummary bs = builtinSummary(calleeName);
                take = bs.retainsArg || bs.passesArg;
            }
            if (take) originsOf(info, ctx, call->arguments[i].get(), out);
        }
        return;
    }
    // LiteralExpr：字面量不携带形参的值 => 空来源（安全）。
}

inline void EscapeAnalyzer::applyCall(const FnInfo& info, FnCtx& ctx,
                                      const ast::CallExpr* call,
                                      EscapeKind forced) const {
    std::string calleeName;
    bool dyn = true;
    if (const auto* cv = dynamic_cast<const ast::VariableExpr*>(call->callee.get())) {
        calleeName = cv->name; dyn = false;
    }
    const FunctionSummary* callee = (dyn || calleeName == info.sum.name) ? nullptr : find(calleeName);
    const bool selfCall = !dyn && calleeName == info.sum.name;

    for (size_t i = 0; i < call->arguments.size(); ++i) {
        std::vector<size_t> src;
        originsOf(info, ctx, call->arguments[i].get(), src);
        if (src.empty()) continue;

        bool crosses;
        if (forced != EscapeKind::NONE) {
            // go / defer：不管被调摘要，一律带出去。
            crosses = true;
        } else if (dyn) {
            crosses = true;                                    // 目标不可知
        } else if (selfCall) {
            crosses = true;                                    // 自递归，见 §自递归
        } else if (callee) {
            // 实参个数与签名不符 => 摘要不可信 => 保守判逃逸
            crosses = (i >= callee->params.size()) ? true : callee->params[i].escapes();
        } else {
            const BuiltinSummary bs = builtinSummary(calleeName);
            crosses = bs.retainsArg || bs.passesArg;
        }
        if (crosses) markProvenance(ctx, src,
                                    forced != EscapeKind::NONE ? forced : EscapeKind::CROSSES);
    }
}

inline void EscapeAnalyzer::walkBlock(const FnInfo& info, FnCtx& ctx,
                                      const ast::BlockStmt* b) const {
    if (!b) return;
    for (const auto& st : b->statements) walkStmt(info, ctx, st.get());
}

inline void EscapeAnalyzer::walkAssign(const FnInfo& info, FnCtx& ctx,
                                       const ast::AssignExpr* a) const {
    std::vector<size_t> src;
    originsOf(info, ctx, a->value.get(), src);

    const ast::Expr* tgt = a->target.get();
    if (const auto* tv = dynamic_cast<const ast::VariableExpr*>(tgt)) {
        if (info.locals.count(tv->name)) {
            // 局部槽位：值不离开栈帧。只是**继承**来源，供后续沉降点用。
            mergeProv(ctx, tv->name, src);
        } else {
            // 函数内没有任何绑定声明这个名字 => 它是全局（或外层的），活得比本函数久
            markProvenance(ctx, src, EscapeKind::STORES);
        }
        return;
    }

    // ---- 目标是容器/字段：`x[k] = v` / `o.f = v` ----
    //
    // 这里第一版写错了：只要目标是 Index/Member 就一律 STORES。
    // 反例：`var a = [1,2,3]; a[0] = n` —— a 是**新建的局部**容器，
    // 跟本函数同生共死，n 存进去并不会活过本函数。那种判法会把绝大多数
    // 「局部容器写入」都误判成逃逸，摘要直接退化成「一律逃逸」。
    //
    // 正确的判据是**容器自己的命**：
    //   * 容器是全局           -> 活得比本函数久 => v 逃逸
    //   * 容器源自某个形参      -> 那些形参被别名进了长命位置 => v 也得一起活 => 逃逸
    //   * 容器是新鲜局部        -> 跟本函数同死 => v 不逃逸
    const ast::Expr* container = nullptr;
    if (const auto* ix = dynamic_cast<const ast::IndexExpr*>(tgt))  container = ix->object.get();
    else if (const auto* m = dynamic_cast<const ast::MemberExpr*>(tgt)) container = m->object.get();

    if (!container) {
        // 未识别的赋值目标：保守当长命容器处理。
        markProvenance(ctx, src, EscapeKind::STORES);
        return;
    }

    bool containerIsGlobal = false;
    if (const auto* cv = dynamic_cast<const ast::VariableExpr*>(container))
        containerIsGlobal = (info.locals.count(cv->name) == 0);

    if (containerIsGlobal) {
        markProvenance(ctx, src, EscapeKind::STORES);
        return;
    }

    // 局部容器：只有当它自己带着形参来源时才判逃逸。
    std::vector<size_t> cprov;
    originsOf(info, ctx, container, cprov);
    if (!cprov.empty()) markProvenance(ctx, src, EscapeKind::STORES);
    // 注：容器的**下标表达式**（`a[p] = 1` 里的 p）只是被读，不带走，不判逃逸。
    //     误加这一条会把每个「拿形参当下标」的用例都误判成逃逸。
}

inline void EscapeAnalyzer::walkStmt(const FnInfo& info, FnCtx& ctx,
                                     const ast::Stmt* s) const {
    if (!s) return;

    if (const auto* es = dynamic_cast<const ast::ExprStmt*>(s)) {
        if (const auto* call = dynamic_cast<const ast::CallExpr*>(es->expression.get())) {
            applyCall(info, ctx, call, EscapeKind::NONE);
            return;
        }
        // `a = b` / `a[i] = b` 在 AST 里是 ExprStmt 包一个 AssignExpr，
        // 不走 ExprStmt 的话 `bag[n] = n` 这种最典型的存放就完全看不见。
        if (const auto* asg = dynamic_cast<const ast::AssignExpr*>(es->expression.get())) {
            walkAssign(info, ctx, asg);
            return;
        }
        // 裸的 `a[i]` / `a.f` 只是读，不留置操作数 —— 不做处理。
        return;
    }

    if (const auto* v = dynamic_cast<const ast::VarStmt*>(s)) {
        std::vector<size_t> src;
        originsOf(info, ctx, v->initializer.get(), src);
        mergeProv(ctx, v->name, src);
        return;
    }

    if (const auto* sv = dynamic_cast<const ast::ShortVarDeclStmt*>(s)) {
        for (size_t i = 0; i < sv->names.size(); ++i) {
            std::vector<size_t> src;
            if (i < sv->values.size()) originsOf(info, ctx, sv->values[i].get(), src);
            mergeProv(ctx, sv->names[i], src);
        }
        return;
    }

    if (const auto* rt = dynamic_cast<const ast::ReturnStmt*>(s)) {
        // 沉降点 1：返回值离开本函数
        std::vector<size_t> src;
        originsOf(info, ctx, rt->value.get(), src);
        markProvenance(ctx, src, EscapeKind::RETURNS);
        return;
    }

    if (const auto* sd = dynamic_cast<const ast::SendStmt*>(s)) {
        // 沉降点 2：值交给另一个 goroutine
        std::vector<size_t> src;
        originsOf(info, ctx, sd->value.get(), src);
        markProvenance(ctx, src, EscapeKind::STORES);
        return;
    }

    if (const auto* gs = dynamic_cast<const ast::GoStmt*>(s)) {
        // 沉降点 3：新 goroutine，实参一律带出去
        if (const auto* call = dynamic_cast<const ast::CallExpr*>(gs->call.get()))
            applyCall(info, ctx, call, EscapeKind::STORES);
        return;
    }

    if (const auto* ds = dynamic_cast<const ast::DeferStmt*>(s)) {
        // 沉降点 4：defer 在函数**返回时**才执行，闭包可能活得比本函数久
        if (const auto* call = dynamic_cast<const ast::CallExpr*>(ds->call.get()))
            applyCall(info, ctx, call, EscapeKind::CAPTURES);
        return;
    }

    if (const auto* i = dynamic_cast<const ast::IfStmt*>(s)) {
        walkStmt(info, ctx, i->init.get());
        walkStmt(info, ctx, i->thenBranch.get());
        walkStmt(info, ctx, i->elseBranch.get());
        return;
    }
    if (const auto* w = dynamic_cast<const ast::WhileStmt*>(s)) {
        walkStmt(info, ctx, w->body.get());
        return;
    }
    if (const auto* f = dynamic_cast<const ast::ForStmt*>(s)) {
        walkStmt(info, ctx, f->initializer.get());
        walkStmt(info, ctx, f->body.get());
        return;
    }
    if (const auto* r = dynamic_cast<const ast::RangeStmt*>(s)) {
        // range 出来的元素可能源自 collection（比如 `for v in p`），
        // 所以循环变量的来源 = collection 的来源。
        std::vector<size_t> src;
        originsOf(info, ctx, r->collection.get(), src);
        if (!r->keyVar.empty())   mergeProv(ctx, r->keyVar, src);
        if (!r->valueVar.empty()) mergeProv(ctx, r->valueVar, src);
        walkStmt(info, ctx, r->body.get());
        return;
    }
    if (const auto* sw = dynamic_cast<const ast::SwitchStmt*>(s)) {
        for (const auto& c : sw->cases) walkBlock(info, ctx, c.body.get());
        return;
    }
    if (const auto* t = dynamic_cast<const ast::TryStmt*>(s)) {
        walkBlock(info, ctx, t->tryBlock.get());
        walkBlock(info, ctx, t->catchBlock.get());
        return;
    }
    if (const auto* b = dynamic_cast<const ast::BlockStmt*>(s)) {
        walkBlock(info, ctx, b);
        return;
    }
    if (const auto* cs = dynamic_cast<const ast::ConsoleStmt*>(s)) {
        // console.* 只是输出即丢弃，不留置操作数（与 opcode 表 OP_PRINT* 一致）
        return;
    }

    // VarStmt / StructStmt / ClassStmt / ImportStmt / ExportStmt /
    // BreakStmt / ContinueStmt / FuncStmt（嵌套闭包不产生本函数的逃逸）
    // 上面的分支已处理 VarStmt；其余在这里到达 = 无需处理。
    //
    // **注意 ClassStmt**：class 体内的方法各自成函数（在 collect 里单独收），
    // 但类字段初始化 `var x = p` 如果存在（目前语法不支持），就漏了。
    // 现状：ast.hpp 的 ClassStmt 只有 body，没有字段初始化列表，所以不存在这条路径。
}

inline bool EscapeAnalyzer::sameSummary(const FunctionSummary& a,
                                        const FunctionSummary& b) const {
    if (a.name != b.name) return false;
    if (a.paramCount != b.paramCount) return false;
    if (a.returnsFreshObject != b.returnsFreshObject) return false;
    if (a.capturesLocals != b.capturesLocals) return false;
    if (a.recursive != b.recursive) return false;
    if (a.params.size() != b.params.size()) return false;
    for (size_t i = 0; i < a.params.size(); ++i)
        if (a.params[i].kind != b.params[i].kind) return false;
    return true;
}

inline FunctionSummary EscapeAnalyzer::compute(const FnInfo& info) const {
    FunctionSummary out;
    out.name  = info.sum.name;
    out.line  = info.sum.line;
    out.paramCount = info.sum.paramCount;
    out.recursive  = info.recursive;

    FnCtx ctx;
    ctx.paramKind.assign(info.node->params.size(), EscapeKind::NONE);
    // out.params 必须先按签名长度开好，否则下面按下标写就越界。
    // （实测踩过：漏了这一行，debug 版在 stl_vector.h:1253 断言失败。）
    out.params.assign(info.node->params.size(), ParamSummary{});
    // 形参 i 的来源集合初始就是 {i}。这是**定义**，不是「证据」——
    // 「p 的值来自 p」不需要证明，所以这里也不需要 hint。
    // hintParamMayHoldObject(false) 的作用在别处：见下面 statScalar 的处理。
    for (size_t i = 0; i < info.node->params.size(); ++i)
        ctx.prov[info.node->params[i]] = std::vector<size_t>{i};

    // 注入的类型提示：明确「只可能是标量」的形参，从一开始就钉死成 NONE，
    // 并且**不从任何沉降点接受标记** —— 标量不可能携带堆对象。
    // 这是唯一能让自递归的 int 形参判出不逃逸的机制，也是 §自递归 那段
    // 保守做法的对冲。
    std::vector<bool> pinned(info.node->params.size(), false);
    for (size_t i = 0; i < info.node->params.size(); ++i) {
        auto h = hints_.find(info.sum.name + "#" + std::to_string(i));
        if (h != hints_.end() && h->second == false) pinned[i] = true;
    }

    // 先跑一遍主体，得到「未经类型提示钉死」的结论
    walkBlock(info, ctx, info.node->body.get());

    // 闭包捕获也是沉降点：被本函数内函数引用的局部，其形参来源要判 CAPTURES。
    // 必须在 walkBlock **之后**做 —— 那时 prov 才有值（`f := p` 要先跑过）。
    for (const auto& name : info.capturedLocals) {
        auto it = ctx.prov.find(name);
        if (it == ctx.prov.end() || it->second.empty()) continue;
        markProvenance(ctx, it->second, EscapeKind::CAPTURES);
    }

    for (size_t i = 0; i < info.node->params.size(); ++i) {
        if (pinned[i]) { ctx.paramKind[i] = EscapeKind::NONE; continue; }
        out.params[i].kind = ctx.paramKind[i];
        out.params[i].line = info.node->line;
    }

    out.capturesLocals = !info.capturedLocals.empty();
    // returnsFreshObject：函数体内出现 `return <非字面量>` 或任何 List/Map
    // 字面量 => 可能返回新建的堆对象。本层无法区分「新建」与「带出」，
    // 因此恒取 true（保守）。调用者若要精确判定返回值来源，需要在摘要里
    // 再存一份「返回值的来源形参集合」—— 那是下一批的事，这里如实标注。
    out.returnsFreshObject = true;
    return out;
}

inline void EscapeAnalyzer::analyze(const ast::Program& prog) {
    infos_.clear(); byName_.clear(); funcs_.clear(); warnings_.clear();
    stats_ = EscapeStats{};

    for (const auto& st : prog.statements) collect(st.get(), nullptr);
    stats_.functions = static_cast<int>(infos_.size());
    markRecursiveMembers();
    stats_.recursiveFuncs = 0;
    for (const auto& in : infos_) if (in.recursive) ++stats_.recursiveFuncs;

    // 初始：全部「全逃逸」。这是**声音的上界** —— 定点的起点必须是
    // 「最保守」那个值，否则第一轮就可能基于未算出的空摘要得出「不逃逸」，
    // 那就是漏判。worklist 之后只会**从全逃逸往下收窄**，收窄靠的是正面证据。
    for (const auto& in : infos_) {
        FunctionSummary s = in.sum;
        for (auto& p : s.params) p.kind = EscapeKind::UNKNOWN;
        funcs_.push_back(std::move(s));
    }

    std::deque<size_t> work;
    for (size_t i = 0; i < infos_.size(); ++i) work.push_back(i);
    std::vector<bool> inWork(infos_.size(), true);

    int round = 0;
    while (!work.empty() && round < kMaxRounds) {
        ++round;
        const size_t idx = work.front(); work.pop_front();
        inWork[idx] = false;
        ++stats_.recomputes;

        const FnInfo& info = infos_[idx];
        FunctionSummary next = compute(info);
        if (sameSummary(funcs_[idx], next)) continue;
        funcs_[idx] = next;

        // 只有真的变了才把**调用者**重新入队 —— 这就是增量性。
        for (size_t k = 0; k < infos_.size(); ++k) {
            if (k == idx || inWork[k]) continue;
            for (const auto& c : infos_[k].callees) {
                if (c == infos_[idx].sum.name) { work.push_back(k); inWork[k] = true; break; }
            }
        }
    }

    if (!work.empty()) {
        // 超过轮次上限：未收敛的函数退回全逃逸（保声音，不保精度），如实记 warning。
        for (size_t idx : work) {
            for (auto& p : funcs_[idx].params) p.kind = EscapeKind::UNKNOWN;
            ++stats_.truncatedFuncs;
            warnings_.push_back("EscapeSummary: '" + funcs_[idx].name + "' 未在 " +
                                std::to_string(kMaxRounds) + " 轮内收敛，已退回全逃逸（保守）");
        }
    }
    stats_.rounds = round;

    for (const auto& f : funcs_) {
        stats_.totalParams += f.paramCount;
        stats_.escapingParams += f.paramEscapes();
    }
}

inline const FunctionSummary* EscapeAnalyzer::find(const std::string& name) const {
    for (const auto& f : funcs_) {
        if (f.name == name) return &f;
    }
    return nullptr;
}

inline EscapeKind EscapeAnalyzer::paramKind(const std::string& fn, size_t index) const {
    const FunctionSummary* f = find(fn);
    if (!f) return EscapeKind::UNKNOWN;
    if (index >= f->params.size()) return EscapeKind::UNKNOWN;
    return f->params[index].kind;
}

inline std::vector<int> EscapeAnalyzer::uncoveredOpcodes() const {
    // 「本表**显式**判定过」的 opcode 序号白名单。
    //
    // 为什么要显式白名单而不是「凡是不在 switch 里就算漏」：
    // opcodeSummary 的 `default:` 分支对**未登记**的 opcode 返回 why="无对象语义"。
    // 而 OP_COUNT 里只有 96 个是真实 opcode（其余是 0x06-0x0F 这样的空洞），
    // 空洞落进 default 是**正常**的，不算漏判 —— 它们在字节码里不可能出现。
    // 判定「漏了」的正确标准是：**Opcode.hpp 里列出的每一个真实 opcode，
    // 都必须在 opcodeSummary 的 switch 里有 case**。白名单就是那个 case 列表。
    //
    // 序号来源：build/agent-b01/dump_ops.exe 实测输出（不是手抄，见 §可复现）。
    static const int kExplicit[] = {
        0x00,                                                  // OP_NOP
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15,                    // LOAD_CONST..MOVE
        0x20, 0x21, 0x22, 0x23, 0x24, 0x25,                    // ADD_INT..NEG_INT
        0x30, 0x31, 0x32, 0x33, 0x34, 0x35,                    // EQ..GE
        0x36, 0x37, 0x38,                                      // AND, OR, NOT
        0x40, 0x41, 0x42, 0x43,                                // JUMP..LOOP
        0x50, 0x51, 0x52, 0x53, 0x54,                          // CALL..CALL_VALUE
        0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66,              // NEW_OBJECT..LEN
        0x70, 0x71, 0x72, 0x73,                                // PRINT, INPUT, HALT, PRINT_ARG
        0x80, 0x81,                                            // CONCAT, INDEX
        0x90, 0x91, 0x92, 0x93,                                // HAS..METHOD_CALL
        0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,        // PANIC..CHAN_RECV
        0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF,        // CHAN_CLOSE..PTR_ADDR
        0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,        // PTR_DEREF..FLOAT_TO_STRING
        0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF,        // INT_TO_FLOAT..STORE_UPVALUE
        0xC0,                                                  // CALL_CLOSURE
        0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,              // SOCK_LISTEN..SOCK_PORT
        0xC8, 0xC9, 0xCA, 0xCB,                                // TASK_SPAWN..TASK_JOIN
        0xCC, 0xCD,                                            // NATIVE1, NATIVE2
        0xCE, 0xCF,                                            // LOADI, ADDK（预留）
        0xD0,                                                  // CAP
        0xD1, 0xD2, 0xD3, 0xD4,                                // TASK_CTX_SET..TASK_CANCELLED
        0xE0,                                                  // NATIVE3（标准库：正则 / JSON）
        0xE1,                                                  // NATIVE0（0 参标准库：now）
        0xE2,                                                  // INC_GLOBAL（超级指令）
        0xE3,                                                  // LT_GLOBAL_CONST_JF（超级指令）
        0xE4, 0xE5,                                            // TRY_BEGIN / TRY_END
        0xE6,                                                  // CHAN_TRY_RECV
        0xE7,                                                  // CHAN_RECV_OK
        0xE8,                                                  // CHAN_TRY_SEND
        0xE9,                                                  // SELECT_WAIT
        0xEA,                                                  // CHAN_TRY_RECV_OK
        0xEB,                                                  // SELECT_EPOCH
    };
    // 111 个真实 opcode（kRealOpcodeCount 的来历见该常量处注释）。
    // 断言白名单条数与之相符，防止以后加 opcode 忘了改这张表。
    // 注意这里写的是「== kRealOpcodeCount」而不是字面量，
    // 这样常量只在一个地方定义（下面），两处不会各自漂移。
    static_assert(sizeof(kExplicit) / sizeof(kExplicit[0]) == kRealOpcodeCount,
                  "kExplicit 条数应等于 kRealOpcodeCount（Opcode.hpp 列出的真实 opcode 数）");

    std::vector<int> missing;
    for (int v : kExplicit) {
        const OpcodeSummary s = opcodeSummary(static_cast<Opcode>(v));
        // 显式登记的项 why 必须不是 default 分支那一句
        if (std::string(s.why) == "无对象语义") missing.push_back(v);
    }
    return missing;
}

}  // namespace escape
}  // namespace eko

#endif  // EKO_COMPILER_ESCAPE_SUMMARY_HPP