#ifndef COMPILER_HPP
#define COMPILER_HPP

#include "../core/Builtins.hpp"
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <cstdint>
#include <iostream>

#include "Lexer.hpp"
#include "../core/Opcode.hpp"
#include "../core/Value.hpp"
#include "../core/Object.hpp"

// 编译器：复用统一词法器（interpreter/compiler/Lexer.hpp）产出的 token 流，
// 不再内联任何扫描逻辑（见 docs/tech/01-lexer-config.md 1.5）。
// 注意：操作数顺序严格匹配 VM（含 VMOptimized）的读取约定。
class Compiler {
private:
    std::vector<uint8_t> bytecode;
    std::vector<Value> constants;
    uint8_t nextReg;

    // ---- 函数表（5.2）----
    struct FunctionInfo {
        std::string name;
        // 函数首条指令在 bytecode 中的偏移。必须是 uint16_t：曾经是 uint8_t，
        // 于是字节码一过 255 就静默回绕（250+13=263 → 7），函数跳进别的函数体
        // 执行。见 VMBase::FunctionEntry::entry 的详细说明。
        uint16_t entry;
        uint8_t arity;      // 形参个数
        uint8_t nlocals;    // 局部变量槽数量（含形参）
        uint8_t upvalueCount; // upvalue 数量
    };
    std::vector<FunctionInfo> functions;
    std::unordered_map<std::string, uint8_t> functionIndex; // name -> functions 下标

    // 方法分派表：`ClassName::method` -> functions 下标。
    //
    // 为什么键里用 `::` 而不是函数名里那个 `.`：`Class.method` 同时也是
    // 函数的注册名，而 `Class.method` 和 `ClassX.method` 这类名字在
    // `A::B` 与 `A.B` 混用时可能撞车（`class A` + `class A::B`）。
    // 分派表是给人看的、注册名是给编译器用的，两套命名空间分开更省心。
    //
    // 这张表是**运行期动态分派**的全部依据：接收者的类型是数据里带的
    // （map 的 `__type` 键），编译器在调用点**不知道**它是哪个类，
    // 所以没法静态解析成函数下标，只能把表交给运行期。
    std::unordered_map<std::string, uint8_t> methodIndex_;

    // `struct X { ... }` 声明过的类型名 -> 字段名列表（按声明顺序）。
    //
    // 存在的理由是 `new(X)`：它得知道 X 有哪些字段才能发出正确的
    // OP_STRUCT_NEW 操作数。此前 `new` 分支把字段数**硬编码成 0**，于是
    //     struct Point { x int y int }
    //     p := new(Point)
    //     print(p)          // {} —— 两个字段凭空消失，且无任何报错
    // 类型名被求值进寄存器后**整个丢掉**。
    //
    // 由 prescanGlobals 预登记（而不是等 parseStructDef 编到才记），
    // 否则 `p := new(Point)` 写在 `struct Point` **之前**时查不到字段，
    // 同样静默退化成 0 字段 —— 和上面那个 bug 一模一样，只是更难发现。
    std::unordered_map<std::string, std::vector<std::string>> structTypes_;

    // 判定一个标识符是否是**类型关键字**，用于在 `struct { a b }` 里区分
    // 「字段名 + 类型」和「类型 + 字段名」两种写法。见 scanStructFields。
    //
    // 只含**内建**类型名 —— 自定义类型不在这里，见 isTypeName。
    static bool isTypeKeyword(const std::string& s) {
        return s == "int" || s == "str" || s == "string" || s == "float" ||
               s == "float64" || s == "bool" || s == "byte" || s == "num" ||
               s == "number" || s == "any" || s == "void" || s == "map" ||
               s == "list" || s == "slice" || s == "chan";
    }
    // 注意：上面的内建白名单必须与 parser.hpp 的 isTypeWord 逐字一致。
    // 两处各写一份，迟早会漂；一旦漂了，同一份源码在 VM 与 native 两侧会解析出
    // **不同的字段表**，症状是「某个字段在一边存在、另一边不存在」—— 极难定位。
    // 改动其中一处时务必同步另一处。

    // 本文件里所有 `struct X` / `class X` / `interface X` 声明过的类型名。
    // 由 collectDeclaredTypeNames() 在 prescanGlobals 之前填好。
    std::unordered_set<std::string> declaredTypeNames_;

    // 一个 token 是不是「类型声明的关键字」。与 parser.hpp 的同名函数**逐字同规则**。
    //
    // interface 这一项按**文本**判，不写 TokenKind::INTERFACE：Windows 侧的
    // `INTERFACE` 宏（经 VM/socket 头文件传递引入）会把它替换成
    // `IPrintDialogServices`。本文件恰好在那个宏出现**之前**被解析
    // （Interpreter.hpp 先 include Compiler.hpp 再 include parser.hpp），
    // 所以这里写 TokenKind::INTERFACE 目前能编过 —— 但那是顺序的巧合，
    // 一旦 include 顺序调整就会炸，且错误信息完全指不到真因。
    // 两处统一走文本判定，顺序就无关了。
    static bool isTypeDeclKeyword(const Token& t) {
        if (t.kind == TokenKind::STRUCT || t.kind == TokenKind::CLASS) return true;
        return t.text == "interface";
    }

    // 收集全部声明过的类型名。**必须在 prescanGlobals 之前**跑完：
    // prescanGlobals 里就会调 scanStructFields 填 structTypes_，那时若类型名
    // 集合还是空的，`struct Outer { Inner a }` 的字段名就会被读成 `Inner`。
    void collectDeclaredTypeNames() {
        declaredTypeNames_.clear();
        const size_t n = tokens.size();
        for (size_t k = 0; k + 1 < n; ++k) {
            if (isTypeDeclKeyword(tokens[k]) &&
                tokens[k + 1].kind == TokenKind::IDENTIFIER) {
                declaredTypeNames_.insert(tokens[k + 1].text);
            }
        }
    }

    // 字段「类型位置」上的名字：内建类型关键字 **或** 本文件声明过的类型。
    //
    // 为什么不能只看白名单：
    //     struct Inner { k int }
    //     struct Outer { Inner a }    // 类型在前，类型是自定义 struct
    // `Inner` 不在内建白名单里，消歧就判它不是类型 —— 字段名槽读进 `Inner`、
    // 类型槽读进真正的字段名 `a`，输出 {Inner: nil}，字段名整个丢掉。
    // 这和已修的「幽灵字段」是同一类读槽错误（两个槽读反），只是触发条件不同：
    // 幽灵字段是「不消歧」，这里是「消歧表不完整」。
    bool isTypeName(const std::string& s) const {
        return isTypeKeyword(s) || declaredTypeNames_.count(s) > 0;
    }

    // 当前正在编译的函数的局部变量/形参作用域（5.3）
    struct Scope {
        std::unordered_map<std::string, uint8_t> locals; // 名字 -> 局部槽
        uint8_t localCount;   // 已分配的局部槽数量
        uint8_t maxLocals;    // 该函数需要的局部槽上限
        bool inFunction;      // 是否处于函数体内
        int functionIndex;    // 该 scope 所属函数在 functions 中的索引 (-1=模块级)
    };
    Scope scope;
    std::vector<Scope> scopeChain; // 作用域链：用于闭包 upvalue 查找
    struct UpvalueInfo {
        uint8_t scopeDepth;   // 来自第几层外层作用域 (0=当前)
        uint8_t slot;         // 在那个作用域中的局部槽位
        bool isLocal;         // true=来自局部变量, false=来自另一层 upvalue
    };
    std::vector<std::vector<UpvalueInfo>> functionUpvalues; // 每个函数的 upvalue 描述

    Lexer lexer;
    std::vector<Token> tokens;
    size_t pos;

    // 顶层（函数之外）声明过的变量名。
    //
    // 全局变量在 VM 里是以字符串为键存放的，而函数体内的 storeToName 没法判断
    // 「这个名字到底是不是全局」—— 它只会 declareLocal 造一个同名局部把全局
    // 遮蔽掉。于是 `var cnt = 0; func f() { cnt = 1 }` 里的赋值对全局毫无影响
    // （函数内自洽，函数外看不到），这让「函数修改全局状态」这种最基本的能力
    // 整个不可用。
    //
    // 由 prescanGlobals() 在编译任何语句**之前**预先扫出，不能边编译边登记：
    // `func f() { cnt = 1 }` 完全可能写在 `var cnt = 0` 之前。
    std::unordered_set<std::string> globalNames_;

    // ---- 错误报告 ----
    struct CompileError {
        size_t line;
        size_t column;
        std::string message;
    };
    std::vector<CompileError> errors_;
    bool hasError_ = false;

    // ---- 循环 break/continue 支持 ----
    struct LoopInfo {
        size_t loopStart;      // 循环回边目标（while / range-for 的条件或迭代头）
        size_t exitJumpPatch;  // 需要 patch 的 JUMP_IF_FALSE 偏移（用于 break）
        std::vector<size_t> breakPatches;    // break 跳转的 patch 位置列表
        // continue 跳转的 patch 位置列表。continue 的目标在编译循环体时
        // **还定不下来**：
        //   - while / range-for：目标是 loopStart（绝对偏移）
        //   - 三段式 for：update 表达式被从循环体前面摘除、append 到循环体
        //     **后面**（见 parseFor 的 updateStart / updateCode），所以目标是
        //     「循环体结束处」，而那要等循环体编完才知道。
        // 早先这里直接按 loopStart 算 offset，而且用的是只能后退的 OP_LOOP：
        // 三段式 for 里的 continue 于是跳到条件、跳过 update，条件永不改变，
        // 循环挂死；即使目标算对了，前向跳转用 OP_LOOP 也会算出负 offset。
        // 现在统一发一条 OP_JUMP（绝对偏移，前向/后向都行）占位，循环收尾时
        // 再统一 patch。
        std::vector<size_t> continuePatches;
    };
    std::vector<LoopInfo> loopStack_;

    inline void reportError(const std::string& msg) {
        size_t line = 1, col = 1;
        if (pos > 0 && pos <= tokens.size()) {
            const Token& t = tokens[pos - 1];
            if (t.line > 0) line = t.line;
            if (t.column > 0) col = t.column;
        }
        errors_.push_back({line, col, msg});
        hasError_ = true;
    }

    // B0.3：在**指定** token 上报错。
    //
    // 为什么需要它：reportError 固定取 tokens[pos-1]，那是「刚消费掉的那个」。
    // 而 import 语句要报在 import 关键字自己身上 —— 用户改的是那一行，
    // 报到前一个 token 上等于让他去别处找问题（与 SemanticAnalyzer 里
    // 除零错误「报在除数的位置而不是运算符上」是同一条规矩）。
    inline void reportErrorAt(const std::string& msg, const Token& at) {
        size_t line = at.line > 0 ? at.line : 1;
        size_t col  = at.column > 0 ? at.column : 1;
        errors_.push_back({line, col, msg});
        hasError_ = true;
    }

    inline bool hasErrors() const { return hasError_; }

    inline uint8_t allocReg() {
        if (nextReg >= 255) {
            // 上限 255 的原因：寄存器在字节码里用单字节编号寻址。
            // 寄存器**不做回收**（nextReg 单调递增，整个编译单元只清零一次），
            // 所以这是「按语句数累积」的，长函数很容易撞上，与嵌套深度无关。
            reportError("寄存器用尽（本编译单元已分配 255 个，上限就是 255）。"
                        "寄存器编号在字节码里只占一个字节，且编译器不回收它们，"
                        "所以限制的是**整个文件的语句总数**而不是表达式有多复杂。"
                        "可用的办法：把大函数拆成几个较小的；"
                        "或把只在少数几行用到的变量收敛掉（内联表达式同样占名额）");
            return 255;
        }
        return nextReg++;
    }

    inline size_t addConstantChecked(const Value& v) {
        size_t idx = addConstant(v);
        if (idx >= 256) {
            // addConstant 自己已经报过「常量池已满」；这里只在它**没**报错
            // （例如调用方传进来一个越界下标）时兜底，所以文案要能独立成立。
            reportError("常量下标越界：" + std::to_string(idx) +
                        " 不在 0-255 范围内。这属于编译器内部不一致，"
                        "请连同源码一起提交 issue");
            return 255;
        }
        return idx;
    }

    inline Token nextToken() {
        if (pos < tokens.size()) return tokens[pos++];
        Token t;
        t.kind = TokenKind::END;
        return t;
    }

    inline Token peek() const {
        if (pos < tokens.size()) return tokens[pos];
        Token t;
        t.kind = TokenKind::END;
        return t;
    }

    inline size_t savePos() { return pos; }
    inline void restorePos(size_t p) { pos = p; }

    inline void emit(uint8_t b) { bytecode.push_back(b); }

    // 把一个 int64 常量装进一个新寄存器。切片那侧需要用它来发「缺省端」的
    // 哨兵值（`a[:]` 的 high = INT64_MAX、`a[:n]` 的 low = 0），那两端没有
    // 对应的 token 可以走正常的字面量路径。
    inline uint8_t emitIntConst(int64_t v) {
        uint8_t reg = allocReg();
        emit(OP_LOAD_CONST);
        emit(reg);
        emit(addConstant(Value::fromInt(v)));
        return reg;
    }

    // ---- P0-2：除零守卫（运行期，给动态除数兜底）----
    //
    // 字面量 0 除数由 SemanticAnalyzer 在编译期拦下；这里处理「除数编译期
    // 不可知」的情况：除数求值后为 0 就 panic，而不是静默返回 0。
    //
    // 用 OP_PANIC 而不是新增操作码：op_panic 已经是完整的运行期报错指令
    // （取一个寄存器 → "panic: " + 值 → 置 error_message → 停机），
    // 不动 VM 就能拿到和用户手写 panic 完全一致的报错格式。
    //
    // **scratch 必须传「紧邻其后那条 DIV/MOD 的 dst 寄存器」—— 复用，不许
    // 新 allocReg()**。这是本守卫的硬性调用约定，5 个调用点全部遵守：
    //
    //   - parseTerm 的 SLASH / PERCENT：传 result
    //   - parseCompoundAssign / 索引复合赋值 / 成员复合赋值：传 dst
    //
    // 理由有两条，第二条是后来才意识到的：
    //
    //   1. nextReg 是单调递增、整个编译单元只清零一次（只在 compile() 里），
    //      没有寄存器回收。每个除法多占 1 个寄存器都会让 255 上限更早撞上。
    //      而这个 scratch 在紧随其后的 DIV/MOD 之前本来就是死的 —— 那条指令
    //      的第一个操作数就是它的 dst，会整个覆盖掉。复用等于零开销。
    //   2. allocReg() 溢出时返回 **255** 并记一条 register overflow，但**不中止
    //      编译**（reportError 只往 errors_ 里塞，Compiler.hpp L196-197）。
    //      VM 侧 MAX_REGISTERS = 256，所以 255 本身是合法下标、不会越界写，
    //      驱动会因为 hasError_ 拒绝执行 —— 但这依赖「出错后字节码根本不跑」。
    //      复用 dst 就让守卫完全不参与分配，这条依赖链从根上不存在了。
    //
    // 将来若要加第 6 个调用点，先确认目标 DIV/MOD 的 dst 在守卫期间确实是死的。
    //
    // **三个复合赋值调用点的条件 `== OP_DIV_INT` 是穷尽的，不是漏了 MOD。**
    // isCompoundAssign（下方）只认 `+= -= *= /=`，compoundToOp 里也没有
    // PERCENT_ASSIGN 分支 —— eko 根本没有 `%=` 这个运算符，`x %= d` 在两端
    // 都是语法错误。实测记录在 test/verify_divzero.py 的对应注释里。
    // 所以除法类复合赋值只有 `/=` 一个，三处都已守卫。往条件里加
    // `|| op == OP_MOD_INT` 只会写进永远不执行的死代码。
    // （二元 `%` 是有的、也有守卫 —— 见 parseTerm 的 PERCENT 分支。
    //   「有 `%` 没有 `%=`」是语言本身的不对称，要补 `%=` 得先动 Lexer。）
    inline void emitDivZeroGuard(uint8_t scratch, uint8_t divisor) {
        // scratch = 0
        emit(OP_LOAD_CONST);
        emit(scratch);
        emit(addConstant(Value::fromInt(0)));
        // scratch = (divisor == 0)
        //
        // 走 OP_EQ（valuesEqual）而不是 toInt 比较：valuesEqual 对**双数值**
        // 按 toFloat 比，所以 int 0 / 0.0 / -0.0 三种都能被抓到。
        // 非数值除数（字符串 / nil / bool / 数组）走的是末尾 `x == y` 分支，
        // 结果为 false —— 那种情况不是除零而是类型错误，除法本身仍会静默
        // 返回 0（op_div_int 的 toInt 对非数值给 0）。守卫必须与除法**同进同退**：
        // 在这里额外报错会让 VM 报 panic 而 native 报 0，制造新的两端不一致。
        emit(OP_EQ);
        emit(scratch);   // dst
        emit(divisor);   // a
        emit(scratch);   // b
        // if (!scratch) goto done
        emit(OP_JUMP_IF_FALSE);
        emit(scratch);
        emit(0);
        emit(0);
        size_t doneJump = bytecode.size() - 2;
        // panic("除数为 0")
        emit(OP_LOAD_CONST);
        emit(scratch);
        emit(addStringConstant("除数为 0"));
        emit(OP_PANIC);
        emit(scratch);
        patchJump(doneJump);
    }

    inline void emitJump(uint8_t opcode) {
        emit(opcode);
        emit(0);
        emit(0);
    }

    // jumpPos 指向 2 字节偏移量的首字节。注意：VM 的 readShort 按小端读取，
    // 因此此处也按小端写入（低字节在前）。
    inline void patchJump(size_t jumpPos) {
        size_t jump = bytecode.size();
        bytecode[jumpPos] = jump & 0xFF;
        bytecode[jumpPos + 1] = (jump >> 8) & 0xFF;
    }

    // 把若干条 continue 的占位 OP_JUMP 全部指向绝对位置 target。
    // target 可以落在这些跳转之前（while / range-for）也可以之后（三段式 for
    // 的 update 段），因为 OP_JUMP 用的是绝对偏移而非相对位移。
    inline void patchContinues(const std::vector<size_t>& patches, size_t target) {
        for (size_t cp : patches) {
            bytecode[cp] = target & 0xFF;
            bytecode[cp + 1] = (target >> 8) & 0xFF;
        }
    }

    inline uint8_t addConstant(const Value& v) {
        for (size_t i = 0; i < constants.size(); i++) {
            if (constants[i] == v) return static_cast<uint8_t>(i);
        }
        if (constants.size() >= 256) {
            // 上限 256 的原因：常量在字节码里用**单字节**下标寻址
            // （addConstant 返回 uint8_t），所以池子最大就是 256。
            // 目前没有命令行开关能调大它 —— 调大要改字节码格式（操作数字宽），
            // 不是改个数字就行。
            //
            // 措辞要点：字面量（数字、字符串等）**共用这一个池**，不是「常量池」
            // 和「字符串常量池」两个。曾经这里写的是 "too many string
            // constants"，会让人以为字符串有独立配额。
            reportError("常量池已满（本编译单元的字面量超过 256 个）。"
                        "所有字面量——数字、字符串等——共用这一张表，"
                        "上限 256 是因为常量在字节码里用单字节下标寻址；"
                        "目前没有开关可以调大。"
                        "可用的办法：把重复出现的字面量提成变量再引用"
                        "（值相同的常量本来就会去重，只占一个名额）");
            return 0;
        }
        constants.push_back(v);
        return static_cast<uint8_t>(constants.size() - 1);
    }

    // 字符串常量去重 / 驻留（5.4）
    // 注意：与 addConstant 共用同一个 constants 池，所以上限同样是 256，
    // 且字符串会**挤掉**数字常量的名额。措辞与 addConstant 保持一致，
    // 免得让人以为字符串另有配额。
    inline uint8_t addStringConstant(const std::string& s) {
        for (size_t i = 0; i < constants.size(); i++) {
            if (constants[i].type == ValueType::OBJECT && constants[i].as_object) {
                auto* so = static_cast<StringObject*>(constants[i].as_object);
                if (so->type == ObjectType::STRING && so->str() == s)
                    return static_cast<uint8_t>(i);
            }
        }
        Value v;
        v.type = ValueType::OBJECT;
        v.as_object = StringObject::create(s.c_str());
        if (constants.size() >= 256) {
            reportError("常量池已满（本编译单元的字面量超过 256 个）。"
                        "所有字面量——数字、字符串等——共用这一张表，"
                        "上限 256 是因为常量在字节码里用单字节下标寻址；"
                        "目前没有开关可以调大。"
                        "可用的办法：把重复出现的字面量提成变量再引用"
                        "（值相同的常量本来就会去重，只占一个名额）");
            return 0;
        }
        constants.push_back(v);
        return static_cast<uint8_t>(constants.size() - 1);
    }

    // ---- 局部变量（5.3）----
    inline uint8_t declareLocal(const std::string& name) {
        uint8_t slot = scope.localCount++;
        if (scope.localCount > scope.maxLocals) scope.maxLocals = scope.localCount;
        scope.locals[name] = slot;
        return slot;
    }

    inline int lookupLocal(const std::string& name) const {
        auto it = scope.locals.find(name);
        if (it != scope.locals.end()) return it->second;
        return -1;
    }

    // 在作用域链中查找变量，返回 {scopeDepth, slot} 或 {-1,-1}
    struct LookupResult { int scopeDepth; uint8_t slot; bool found; };
    inline LookupResult lookupInChain(const std::string& name) const {
        // 搜索当前 scope
        {
            auto it = scope.locals.find(name);
            if (it != scope.locals.end()) return {0, it->second, true};
        }
        // 搜索 scopeChain (从最近的外层往远)
        for (int i = static_cast<int>(scopeChain.size()) - 1; i >= 0; --i) {
            auto it = scopeChain[i].locals.find(name);
            if (it != scopeChain[i].locals.end()) {
                return {static_cast<int>(scopeChain.size()) - i, it->second, true};
            }
        }
        return {-1, 0, false};
    }

    // 记录一个 upvalue 捕获，返回在当前函数 upvalue 列表中的索引
    inline uint8_t addUpvalue(uint8_t scopeDepth, uint8_t slot, bool isLocal) {
        int curFn = static_cast<int>(functions.size()) - 1;
        if (curFn < 0) return 0;
        auto& uvs = functionUpvalues[curFn];
        // 去重：同一变量只捕获一次
        for (uint8_t i = 0; i < uvs.size(); ++i) {
            if (uvs[i].scopeDepth == scopeDepth && uvs[i].slot == slot && uvs[i].isLocal == isLocal)
                return i;
        }
        uvs.push_back({scopeDepth, slot, isLocal});
        return static_cast<uint8_t>(uvs.size() - 1);
    }

    // ---- 函数定义（5.2）----
    inline void parseFunctionDef() {
        Token nameTok = nextToken(); // IDENTIFIER
        if (nameTok.kind != TokenKind::IDENTIFIER) return;

        if (nextToken().kind != TokenKind::LPAREN) return;

        // 收集形参名
        std::vector<std::string> params;
        Token t = nextToken();
        if (t.kind != TokenKind::RPAREN) {
            restorePos(savePos() - 1); // 退回，重新读取该 token
            while (true) {
                Token p = nextToken();
                if (p.kind == TokenKind::IDENTIFIER) params.push_back(p.text);
                Token sep = nextToken();
                if (sep.kind == TokenKind::RPAREN) break;
                if (sep.kind != TokenKind::COMMA) break;
            }
        }

        if (nextToken().kind != TokenKind::LBRACE) return;

        // 在函数体前放一条跳过指令：模块级顺序执行不会落入函数体，
        // 而 OP_CALL 会跳到 entry（跳过指令之后）开始执行函数体。
        emit(OP_JUMP);
        emit(0);
        emit(0);
        size_t jumpPos = bytecode.size() - 2;
        uint16_t entry = static_cast<uint16_t>(bytecode.size()); // 函数体真实起点

        // 提前注册函数，使递归调用（函数体内引用自身）在编译函数体时可见。
        //
        // prescanGlobals 可能已经给这个函数**预留**过槽位（为了让前面定义的
        // 函数能调它，互相递归要靠这个）。那就复用那个下标，不能再 push ——
        // 再 push 会让下标错位，前面那些调用打到别的函数上，而且不报错，
        // 只是结果变得莫名其妙。
        auto reserved = functionIndex.find(nameTok.text);
        const bool hasReserved = reserved != functionIndex.end() &&
                                 reserved->second < functions.size() &&
                                 functions[reserved->second].entry == 0 &&
                                 functions[reserved->second].name == nameTok.text;
        uint8_t idx;
        FunctionInfo info;
        info.name = nameTok.text;
        info.entry = entry;
        info.arity = static_cast<uint8_t>(params.size());
        if (hasReserved) {
            idx = reserved->second;
            functions[idx].entry  = entry;   // 回填真实偏移
            functions[idx].arity  = info.arity;  // 以实际解析出的形参为准
            functions[idx].name   = nameTok.text;
            info = functions[idx];
        } else {
            idx = static_cast<uint8_t>(functions.size());
            functions.push_back(info);
            functionIndex[nameTok.text] = idx;
            functionUpvalues.push_back({}); // 为新函数初始化 upvalue 列表
        }

        // 进入新作用域，形参占前 arity 个槽
        Scope saved = scope;
        scopeChain.push_back(saved); // 将当前作用域推入链
        scope = Scope{};
        scope.inFunction = true;
        scope.functionIndex = static_cast<int>(idx);
        for (const auto& p : params) declareLocal(p);

        parseBlock(); // 解析函数体 { ... }，parseBlock 会消费匹配的 "}"

        // 函数体结尾隐含 return nil
        emit(OP_LOAD_CONST);
        emit(0);
        emit(addConstant(Value::fromNil()));
        emit(OP_RETURN);
        emit(0); // RETURN 的 src 寄存器

        // 回填 upvalue 信息到函数元数据
        info.nlocals = scope.maxLocals;
        info.upvalueCount = static_cast<uint8_t>(functionUpvalues[idx].size());
        scopeChain.pop_back(); // 恢复外层作用域
        scope = saved;

        patchJump(jumpPos); // 模块级执行跳过整个函数体

        functions[idx] = info; // 回填（nlocals 已在上方设置）

        // 如果在函数体内定义，创建闭包并存为局部变量
        if (scope.inFunction) {
            // 操作数是**外层帧的局部槽号**（不是寄存器号）。VM 侧 op_closure
            // 拿槽号去取共享单元，装箱初值取自 call_stack 里那个槽当时的值。
            //
            // 原来这里先 OP_LOAD_LOCAL 把外层变量的当前值搬进临时寄存器，闭包再
            // 拷一份存起来 —— 拷的是**快照**，闭包里的写回不到外层，同一个变量的
            // 两个闭包之间也不共享：
            //     n := 0
            //     func inc() { n = n + 1 }   func dec() { n = n - 1 }
            //     inc(); inc()
            //     print(n)          // 实测 0，应为 2
            auto& uvs = functionUpvalues[idx];
            uint8_t cloReg = allocReg();
            emit(OP_CLOSURE);
            emit(cloReg);
            emit(idx);
            emit(static_cast<uint8_t>(uvs.size()));
            for (size_t i = 0; i < uvs.size(); ++i) {
                emit(uvs[i].slot);   // 外层帧的局部槽号
            }
            declareLocal(nameTok.text);
            emit(OP_STORE_LOCAL); emit(cloReg); emit(scope.locals[nameTok.text]);
        }
    }

    inline int lookupFunction(const std::string& name) const {
        auto it = functionIndex.find(name);
        if (it != functionIndex.end()) return it->second;
        return -1;
    }

    // 7.7 类方法：class Name { func method(self, ...) { ... } }。
    // 方法以 "ClassName.method" 注册为函数，首参 self 当作普通形参。
    inline void parseMethod(const std::string& className) {
        Token nameTok = nextToken(); // 方法名（IDENTIFIER）
        if (nameTok.kind != TokenKind::IDENTIFIER) return;
        if (nextToken().kind != TokenKind::LPAREN) return;

        std::vector<std::string> params;
        Token t = nextToken();
        if (t.kind != TokenKind::RPAREN) {
            restorePos(savePos() - 1);
            while (true) {
                Token p = nextToken();
                if (p.kind == TokenKind::IDENTIFIER) params.push_back(p.text);
                Token sep = nextToken();
                if (sep.kind == TokenKind::RPAREN) break;
                if (sep.kind != TokenKind::COMMA) break;
            }
        }
        if (nextToken().kind != TokenKind::LBRACE) return;

        emit(OP_JUMP);
        emit(0);
        emit(0);
        size_t jumpPos = bytecode.size() - 2;
        uint16_t entry = static_cast<uint16_t>(bytecode.size());

        std::string fullName = className + "." + nameTok.text;
        uint8_t idx = static_cast<uint8_t>(functions.size());
        FunctionInfo info;
        info.name = fullName;
        info.entry = entry;
        info.arity = static_cast<uint8_t>(params.size());
        functions.push_back(info);
        functionIndex[fullName] = idx;
        functionUpvalues.push_back({});
        // 记进方法表：`Class.method -> 函数下标`。
        // 运行期 OP_METHOD_CALL 拿接收者的 `__type` 当类名拼出同样的键来查。
        // （函数下标是字节码里的整数，不是名字 —— 所以这张表必须由编译器
        //  在**编译期**建好，不能等运行期再按名字找函数。）
        methodIndex_[className + "::" + nameTok.text] = idx;

        Scope saved = scope;
        scopeChain.push_back(saved);
        scope = Scope{};
        scope.inFunction = true;
        for (const auto& p : params) declareLocal(p);

        parseBlock(); // 方法体 { ... }，parseBlock 消费匹配的 '}'

        emit(OP_LOAD_CONST);
        emit(0);
        emit(addConstant(Value::fromNil()));
        emit(OP_RETURN);
        emit(0);

        info.nlocals = scope.maxLocals;
        info.upvalueCount = static_cast<uint8_t>(functionUpvalues[idx].size());
        scopeChain.pop_back();
        scope = saved;
        patchJump(jumpPos);
        functions[idx] = info;
    }

    // 7.7 类定义（class 已由调用方消费）
    //
    // 这里做两件事，缺一不可：
    //
    //  1. **登记构造器**。`class Idle { ... }` 之后 `Idle()` 能造出一个实例。
    //     之前 class 只是个空壳 —— 声明完什么都不产生，连符号都没有，
    //     于是 `Idle()` 报 Variable 'Idle' not declared。构造器本体是编译器
    //     现生成的一小段字节码：MAKE_TYPE + RETURN。
    //
    //  2. **收集方法**。parseMethod 把每个方法注册成 `Idle.Go` 这样的名字，
    //     同时把 `Idle.Go -> 函数下标` 记进 methodIndex_，供运行期分派。
    //     方法本体是普通函数，接收者占 locals[0]。
    inline void parseClassDef() {
        Token nameTok = nextToken(); // 类名（IDENTIFIER）
        if (nameTok.kind != TokenKind::IDENTIFIER) return;
        if (nextToken().kind != TokenKind::LBRACE) return; // 类体 '{'

        // 登记构造器，让 `Idle()` 能用。prescanGlobals 整块跳过 class 声明、
        // 也不登记类名，但构造器进的是 functionIndex 而不是 globalNames_ ——
        // 表达式里的标识符归 parseFactor 管，不走预扫描，所以不需要额外登记。
        registerTypeConstructor(nameTok.text);

        while (pos < tokens.size()) {
            Token t = nextToken();
            if (t.kind == TokenKind::RBRACE) break;
            if (t.kind == TokenKind::END) return;
            if (t.kind == TokenKind::FUNC) {
                parseMethod(nameTok.text);
            } else {
                pos--; // 其它成员语句交给 parseStatement
                parseStatement();
            }
        }
    }

    // 为类 C 生成一个零参构造器函数 C，使 `x := C()` 造出带 `__type: "C"` 的实例。
    //
    // 生成的是真实字节码（MAKE_TYPE + RETURN）而不是内建特判，所以
    // 构造器能像任何函数一样出现在 prescan / 前向引用 / 函数表里。
    // arity = 0：语言没有带参数的构造器（`new C{...}` 是空壳）。
    void registerTypeConstructor(const std::string& typeName) {
        // 预扫描可能已经给这个名字留了占位槽（为了前向引用，见 prescanGlobals）。
        // 那时要**回填同一个槽**，不能新 push 一个 —— 新 push 会让下标错位，
        // 已经按旧下标发射的调用就打到别的函数上去了。
        //
        // 判据与 parseFunctionDef 一致：占位槽的 entry 恒为 0，且名字相符。
        auto reserved = functionIndex.find(typeName);
        bool hasReserved = reserved != functionIndex.end() &&
                           reserved->second < functions.size() &&
                           functions[reserved->second].entry == 0 &&
                           functions[reserved->second].name == typeName;
        if (reserved != functionIndex.end() && !hasReserved) return; // 已有真身

        emit(OP_JUMP); emit(0); emit(0);
        size_t jumpPos = bytecode.size() - 2;
        uint16_t entry = static_cast<uint16_t>(bytecode.size());

        uint8_t idx = hasReserved ? reserved->second
                                  : static_cast<uint8_t>(functions.size());
        FunctionInfo info;
        info.name = typeName;
        info.entry = entry;
        info.arity = 0;

        // 构造函数体：MAKE_TYPE 造实例，RETURN 交回去
        uint8_t r = allocReg();
        emit(OP_MAKE_TYPE);
        emit(r);
        emit(addStringConstant(typeName));
        emit(OP_RETURN);
        emit(r);

        info.nlocals = 1;
        info.upvalueCount = 0;
        if (hasReserved) {
            functions[idx] = info;   // 占位槽就地转正，名字和下标都不动
        } else {
            functions.push_back(info);
            functionIndex[typeName] = idx;
            functionUpvalues.push_back({});
        }
        patchJump(jumpPos);
    }

    // ---- 表达式解析 ----

    uint8_t parseFactor() {
        Token tok = nextToken();

        if (tok.kind == TokenKind::MINUS) {
            uint8_t v = parseFactor();
            uint8_t dst = allocReg();
            emit(OP_NEG_INT);
            emit(dst);
            emit(v);
            return parseIndexPostfix(dst);
        }
        if (tok.kind == TokenKind::PLUS) {
            uint8_t v = parseFactor();
            return parseIndexPostfix(v);
        }

        if (tok.kind == TokenKind::INT) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            // 用 tok.inum 而不是 static_cast<int64_t>(tok.number)：后者经 double
            // 中转，超过 2^53 的整数字面量会被舍入（native 后端无此问题）。
            emit(addConstant(Value::fromInt(tok.inum)));
            return parseIndexPostfix(reg);
        }
        if (tok.kind == TokenKind::FLOAT) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addConstant(Value::fromFloat(tok.number)));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::STRING) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addStringConstant(tok.text));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::TRUE) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addConstant(Value::fromBool(true)));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::FALSE) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addConstant(Value::fromBool(false)));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::NIL) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addConstant(Value::fromNil()));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::IDENTIFIER) {
            // 函数调用？
            size_t sp = savePos();
            Token peek = nextToken();
            if (peek.kind == TokenKind::LPAREN) {
                if (isBuiltinName(tok.text)) {
                    return parseIndexPostfix(parseBuiltinCall(tok.text));
                }
                int fn = lookupFunction(tok.text);
                if (fn >= 0) {
                    // 检查是否是闭包（有 upvalue）
                    bool hasUV = (fn >= 0 && fn < static_cast<int>(functionUpvalues.size()) && !functionUpvalues[fn].empty());
                    if (hasUV) {
                        // 闭包调用：先加载函数变量，然后调用
                        restorePos(sp);
                        // 加载变量
                        int local = lookupLocal(tok.text);
                        uint8_t reg;
                        if (local >= 0) {
                            reg = allocReg();
                            emit(OP_LOAD_LOCAL); emit(reg); emit(static_cast<uint8_t>(local));
                        } else {
                            reg = allocReg();
                            emit(OP_LOAD_GLOBAL); emit(reg); emit(addStringConstant(tok.text));
                        }
                        nextToken(); // consume '('
                        return parseIndexPostfix(parseClosureCall(reg));
                    }
                    return parseIndexPostfix(parseCall(tok.text, static_cast<uint8_t>(fn)));
                }
                // 不是已知函数：可能是闭包变量调用
                // 先加载变量，然后检查是否跟 '('
                restorePos(sp);
            } else {
                restorePos(sp);
            }

            // 局部变量？
            int local = lookupLocal(tok.text);
            if (local >= 0) {
                uint8_t reg = allocReg();
                emit(OP_LOAD_LOCAL);
                emit(reg);
                emit(static_cast<uint8_t>(local));
                // 检查是否是函数调用：变量后面跟 '('
                size_t sp2 = savePos();
                Token peek2 = nextToken();
                if (peek2.kind == TokenKind::LPAREN) {
                    // 闭包调用
                    return parseIndexPostfix(parseClosureCall(reg));
                }
                restorePos(sp2);
                return parseIndexPostfix(reg);
            }

            // upvalue (外层作用域变量)?
            if (!scopeChain.empty()) {
                auto uv = lookupInChain(tok.text);
                if (uv.found) {
                    uint8_t uvIdx = addUpvalue(static_cast<uint8_t>(uv.scopeDepth), uv.slot, true);
                    uint8_t reg = allocReg();
                    emit(OP_LOAD_UPVALUE);
                    emit(reg);
                    emit(uvIdx);
                    // 检查是否是函数调用
                    size_t sp2 = savePos();
                    Token peek2 = nextToken();
                    if (peek2.kind == TokenKind::LPAREN) {
                        return parseIndexPostfix(parseClosureCall(reg));
                    }
                    restorePos(sp2);
                    return parseIndexPostfix(reg);
                }
            }

            // 否则当作全局
            uint8_t reg = allocReg();
            emit(OP_LOAD_GLOBAL);
            emit(reg);
            emit(addStringConstant(tok.text));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::LPAREN) {
            uint8_t reg = parseExpression();
            if (nextToken().kind != TokenKind::RPAREN) {
                // 缺少右括号：容错，继续
            }
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::LBRACKET) {
            // 列表字面量 [e1, e2, ...]（'[' 已由 tok 消费）
            return parseListLiteral();
        }
        if (tok.kind == TokenKind::LBRACE) {
            // 字典字面量 {"k": v, ...}（'{' 已由 tok 消费）
            return parseMapLiteral();
        }

        // 走到这里 = 这个 token 根本不能起一个表达式（`;` `)` `}` `,` `=`
        // 二元运算符、END 之类）。
        //
        // 原实现直接 `return 0`，**不消费、不报错**。于是
        //     var x = ;
        // 会被当成 `var x = <寄存器 0 的残留值>`，实测打出 `x=nil` 并继续正常
        // 运行 —— 少写一个右值，程序却安静地跑起来了，谁也看不出少了东西。
        // native 侧走的是另一个前端（parser/ast），它对同一段代码会老实报
        // 「期望表达式」，于是同一个文件两个后端一个通过一个报错。
        //
        // 报出来也让 parseStatement 那些「靠 pos 回退来回退」的分支有了终止
        // 条件：它们最怕的就是解析器既不前进也不报错。
        reportError("期望表达式（遇到 '" + lexer.kindToString(tok.kind) + "'）");
        return 0;
    }

    // 索引/成员后缀：base[i] / base["k"] / base.field（数组下标 / 字典键 / 点成员）
    uint8_t parseIndexPostfix(uint8_t base) {
        while (peek().kind == TokenKind::LBRACKET || peek().kind == TokenKind::DOT) {
            if (peek().kind == TokenKind::DOT) {
                // 字典成员访问 / 方法调用：base.field 或 base.method(args)
                nextToken(); // 消费 '.'
                if (peek().kind != TokenKind::IDENTIFIER) break;
                std::string field = nextToken().text;

                if (peek().kind == TokenKind::LPAREN) {
                    // **方法调用**。注意这里必须在读字段**之前**判断：
                    // 之前是先 OP_GET_FIELD 读出 `base.field` 再 OP_CALL_VALUE
                    // 把它当函数值调用 —— 而语言里没有一等函数值，所以那条路
                    // 必然走到 `OP_CALL_VALUE: non-integer function index`。
                    // 既然 map 里本来也存不了函数，`.field(...)` 只可能是方法，
                    // 判定放在这里没有歧义可言。
                    nextToken(); // 消费 '('
                    uint8_t argc = 0;
                    // 接收者占 locals[0]，所以**先**把它 PUSH 上去，
                    // 顺序不能和后面的实参调换。
                    emit(OP_PUSH); emit(base);
                    while (peek().kind != TokenKind::RPAREN && peek().kind != TokenKind::END) {
                        uint8_t argReg = parseExpression();
                        emit(OP_PUSH); emit(argReg);
                        argc++;
                        if (peek().kind == TokenKind::COMMA) nextToken();
                    }
                    nextToken(); // 消费 ')'
                    uint8_t callDst = allocReg();
                    emit(OP_METHOD_CALL);
                    emit(callDst);
                    emit(base);                        // 接收者寄存器（取类型标签用）
                    emit(addStringConstant(field));      // 方法名
                    emit(argc);                         // 显式实参个数（不含接收者）
                    base = callDst;
                    continue;
                }

                uint8_t keyIdx = addStringConstant(field);
                uint8_t dst = allocReg();
                emit(OP_GET_FIELD);
                emit(dst);
                emit(base);
                emit(static_cast<uint8_t>(keyIdx));
                base = dst;
                continue;
            }
            nextToken(); // 消费 '['
            // 这里**曾经**有一个「下一个 token 是字符串字面量 ⇒ 当作 map 的
            // 完整 key」的快捷分支（走 OP_GET_FIELD + 常量下标）。它是个
            // 陷阱：判定只看**第一个** token，于是任何一个**以字符串字面量
            // 开头**的表达式都会被误判成「key 就是这个字面量」：
            //
            //     m["a"]          ✅ 侥幸正确
            //     m["a" + "b"]    ❌ 把 "+" 当成「容错」吃掉，剩下 "b"] 落在
            //                        语句层，报 unexpected token ']'
            //     m["k" + suffix] ❌ 同上
            //
            // 报错点在 `]`、真正的原因在 `+`，隔了好几个字符，很难对上；
            // 而且它只影响 VM，native（走 parser/ast）是对的。
            //
            // 修法：**删掉这个快捷分支**，一律按表达式解析下标，由 VM 的
            // op_get_elem 按对象实际类型分派（MAP 分支见 VMOptimized）。
            // 代价是 `m["a"]` 从常量下标查表变成「先算出字符串再查表」，
            // 慢一点但语义统一 —— 而正确性优先。
                // `a[low:high]` 切片。OP_SLICE_EXPR 一直存在于 Opcode.hpp 和
                // VMOptimized 的 dispatch 表里，但**从来没有被发射过** ——
                // 也没有 AST 节点、没有 parser 产出，所以那条实现是死代码。
                //
                // 判定顺序很关键：`a[low:high]` 里 low **可以省略**，所以不能
                // 无条件先 parseExpression()（`a[:2]` 会直接在 ':' 上炸）。
                // 但也不能一上来就只认「第一个 token 是 ':'」—— 那样
                // `a[1:3]` 的 low 就被当普通索引解析掉，':' 留在流里，
                // parseStatement 末尾报
                //     unexpected token ']' at statement level
                // 正确做法：能省就省地读 low，然后看下一个是不是 ':'。
                uint8_t lowReg = 0;
                bool haveLow = false;
                if (peek().kind != TokenKind::COLON) {
                    lowReg = parseExpression();
                    haveLow = true;
                }
                if (peek().kind == TokenKind::COLON) {
                    nextToken(); // 消费 ':'
                    uint8_t highReg;
                    if (peek().kind == TokenKind::RBRACKET) {
                        // `a[1:]` / `a[:]` —— high 缺省。给一个「长度足够大」的
                        // 哨兵，VM 侧会再夹到实际长度（op_slice_expr 里的
                        // `if (high > arr->length) high = arr->length`）。
                        // 不能传 0：那样 `a[:]` 会变成空切片。
                        // INT64_MAX 同时表达「没上限」且不溢出。
                        highReg = emitIntConst(INT64_MAX);
                    } else {
                        highReg = parseExpression();
                    }
                    if (nextToken().kind != TokenKind::RBRACKET) { /* 容错 */ }
                    if (!haveLow) lowReg = emitIntConst(0);   // `a[:n]` 的 low
                    uint8_t dst = allocReg();
                    emit(OP_SLICE_EXPR);
                    emit(dst);
                    emit(base);
                    emit(lowReg);
                    emit(highReg);
                    base = dst;
                    continue;
                }
                if (!haveLow) {
                    // `a[]` —— 既没有 low 也没有 ':'，不是合法表达式。
                    // 报个错比让它带着一个没初始化的寄存器往下走要好。
                    reportError("empty index expression");
                    nextToken(); // 消费 ']' 以便恢复
                    continue;
                }
            if (nextToken().kind != TokenKind::RBRACKET) { /* 容错 */ }
            uint8_t dst = allocReg();
            // 统一走 OP_GET_ELEM：map / slice / string 由 VM 按对象实际类型分派。
            emit(OP_GET_ELEM);
            emit(dst);
            emit(base);
            emit(lowReg);
            base = dst;
        }
        return base;
    }

    // 列表字面量（前置 '[' 已消费）
    uint8_t parseListLiteral() {
        std::vector<uint8_t> elems;
        if (peek().kind != TokenKind::RBRACKET) {
            for (;;) {
                elems.push_back(parseExpression());
                if (peek().kind == TokenKind::COMMA) {
                    nextToken();
                    // 允许尾逗号：[1, 2, 3,] 与 [1, 2, 3] 等价。
                    //
                    // 这里必须停下。否则会对 ']' 再跑一次 parseExpression()，
                    // 那次调用会把 ']' 吃掉，接着下面的收尾 nextToken() 又吞掉
                    // 下一条语句的首 token，解析就此错位——症状是「数组后面那条
                    // 语句报 unexpected token '('」，错误行号指向完全无关的地方；
                    // 当元素本身是数组（嵌套）时错位会打转成挂死、无任何输出。
                    if (peek().kind == TokenKind::RBRACKET) break;
                    continue;
                }
                break;
            }
        }
        if (nextToken().kind != TokenKind::RBRACKET) { /* 容错 */ }

        uint8_t arr = allocReg();
        uint8_t cap = allocReg();
        emit(OP_LOAD_CONST);
        emit(cap);
        emit(addConstant(Value::fromInt(static_cast<int64_t>(elems.size()))));
        emit(OP_NEW_ARRAY);
        emit(arr);
        emit(cap);

        for (size_t i = 0; i < elems.size(); ++i) {
            uint8_t idx = allocReg();
            emit(OP_LOAD_CONST);
            emit(idx);
            emit(addConstant(Value::fromInt(static_cast<int64_t>(i))));
            emit(OP_SET_ELEM);
            emit(arr);
            emit(idx);
            emit(elems[i]);
        }
        return arr;
    }

    // 字典字面量（前置 '{' 已消费）
    uint8_t parseMapLiteral() {
        uint8_t map = allocReg();
        emit(OP_NEW_OBJECT);
        emit(map);
        if (peek().kind != TokenKind::RBRACE) {
            for (;;) {
                if (peek().kind != TokenKind::STRING) {
                    // 容错：跳过非字符串键
                    nextToken();
                    if (peek().kind == TokenKind::COLON) nextToken();
                    if (peek().kind == TokenKind::COMMA) {
                        nextToken();
                        if (peek().kind == TokenKind::RBRACE) break;  // 尾逗号
                        continue;
                    }
                    break;
                }
                std::string key = nextToken().text;
                if (nextToken().kind != TokenKind::COLON) { /* 容错 */ }
                uint8_t val = parseExpression();
                uint8_t keyIdx = addStringConstant(key);
                emit(OP_SET_FIELD);
                emit(map);
                emit(static_cast<uint8_t>(keyIdx));
                emit(val);
                if (peek().kind == TokenKind::COMMA) {
                    nextToken();
                    if (peek().kind == TokenKind::RBRACE) break;  // 允许尾逗号
                    continue;
                }
                break;
            }
        }
        if (nextToken().kind != TokenKind::RBRACE) { /* 容错 */ }
        return map;
    }

    // 内置函数名表。编译器（是否走 parseBuiltinCall）与语义分析器
    // （是否报 "not declared"）共用 Builtins.hpp 里的唯一一份清单。
    static bool isBuiltinName(const std::string& n) { return ekoIsBuiltin(n); }

    inline uint8_t parseBuiltinCall(const std::string& name) {
        // 特殊处理 make(chan T, size)
        if (name == "make") {
            Token first = peek();
            if (first.kind == TokenKind::CHAN) {
                // make(chan T, size) - 跳过 chan T，只解析 size
                nextToken(); // consume chan
                Token typeTok = nextToken(); // consume T (e.g. int, string)
                Token comma = nextToken(); // consume ,
                uint8_t sizeReg = parseExpression(); // parse size
                // 跳过 RPAREN
                nextToken();
                uint8_t dst = allocReg();
                emit(OP_CHAN_MAKE);
                emit(dst);
                emit(sizeReg);
                return dst;
            }
        }

        // 已读取 '('，解析实参列表
        std::vector<uint8_t> argRegs;
        // 第一个实参若是裸标识符，把名字记下来。实参已经被 parseExpression
        // 编译成寄存器了，取不回源码形态；`new(Point)` 要靠它去查字段表。
        // 只在实参是标识符时才有值，`new(t)` / `new(p[0])` 留空（并报错）。
        //
        // 锚点说明：这段实参循环在 parseBuiltinCall / parseCall /
        // parseClosureCall 里各有一份**逐字相同**的副本，所以补丁必须连到
        // 下面 `uint8_t dst = allocReg(); if (name == "len" ...)` 才唯一。
        std::string firstArgName;
        Token t = nextToken();
        if (t.kind != TokenKind::RPAREN) {
            restorePos(savePos() - 1);
            while (true) {
                if (argRegs.empty()) {
                    Token p = peek();
                    if (p.kind == TokenKind::IDENTIFIER) firstArgName = p.text;
                }
                uint8_t argReg = parseExpression();
                argRegs.push_back(argReg);
                Token sep = nextToken();
                if (sep.kind == TokenKind::RPAREN) break;
                if (sep.kind != TokenKind::COMMA) break;
            }
        }

        uint8_t dst = allocReg();
        if (name == "len" && argRegs.size() >= 1) {
            emit(OP_LEN);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "has" && argRegs.size() >= 2) {
            // OP_HAS dst objReg keyReg —— 三个操作数，key 是**寄存器**。
            //
            // 此前这里只发了两个操作数，第三个（key）根本没发：
            //   - VMOptimized 的 op_has 把缺失的字节当成下一条指令读 => 指令流错位
            //   - 对 map 它把该字节当**常量池下标**用 constants[keyIdx].getObject()
            //     => 拿到垃圾再 key->c_str() => 0xC0000005 访问冲突
            //
            // 正确语义见 VM.hpp:963 的影子实现：key 是寄存器，
            // 用 valueToString(registers[keyReg]) 取字符串。
            // 本表 operandCount(0x90) 早就写的是 3，编译器是唯一对不上的一处。
            emit(OP_HAS);
            emit(dst);
            emit(argRegs[0]);
            emit(argRegs[1]);
        } else if (name == "append" && argRegs.size() >= 2) {
            emit(OP_APPEND);
            emit(dst);
            emit(argRegs[0]);
            emit(argRegs[1]);
        } else if (name == "make" && argRegs.size() >= 1) {
            // make([]T, len, cap) 或 make(chan T, size)
            // 检查第一个参数是否是 "chan" 关键字（chan 类型的参数 0 是字符串 "chan"）
            bool isChan = false;
            if (pos >= 2 && tokens[pos - 2].kind == TokenKind::CHAN) {
                isChan = true;
            }
            if (isChan) {
                // make(chan T, size) -> CHAN_MAKE dst size
                uint8_t sizeReg = (argRegs.size() >= 3) ? argRegs[2] : allocReg();
                if (argRegs.size() < 3) {
                    // 如果只有 chan T 两个参数，size 默认 0
                    emit(OP_LOAD_CONST); emit(sizeReg);
                    emit(addConstant(Value::fromInt(0)));
                }
                emit(OP_CHAN_MAKE);
                emit(dst);
                emit(sizeReg);
            } else if (argRegs.size() >= 2) {
                emit(OP_SLICE_MAKE);
                emit(dst);
                emit(argRegs[1]); // len
                emit(argRegs.size() >= 3 ? argRegs[2] : argRegs[1]); // cap
            } else {
                emit(OP_CHAN_MAKE);
                emit(dst);
                emit(argRegs[0]); // size
            }
        } else if (name == "panic") {
            // **空参也必须 panic**。Go 里 `panic()` 等价于 `panic(nil)`，仍然终止。
            //
            // 此前这里是 `name == "panic" && argRegs.size() >= 1`，于是 `panic()`
            // 一路落到本 if-else 链末尾的「未知内置函数，生成 nil」。作为语句
            // 那条 nil 什么都不做 —— 不报错、不终止、继续往下跑，静默得连
            // 「出错了」这个信号都不给。
            //
            // 这与本文件下方 ekoMathArity 那段注释写明的原则**直接冲突**：
            // 那里明确要求「实参个数不符必须报出来，不能静默降级成 nil，
            // 因为错误要到几千行之后的某次比较才炸出来」。panic 静默比那更糟。
            //
            // 修法是补一个 nil 常量再 OP_PANIC，native 侧对应
            // eko_panic(v = EkoValue::nil_())，两侧文案同为 `panic: nil`。
            uint8_t v;
            if (argRegs.empty()) {
                v = allocReg();
                emit(OP_LOAD_CONST);
                emit(v);
                emit(addConstant(Value::fromNil()));
            } else {
                v = argRegs[0];
            }
            emit(OP_PANIC);
            emit(v);
            return 0; // panic 不返回
        } else if (name == "recover") {
            // recover() 是**结构性死代码**，2026-09-29 起改为明确报错。
            //
            // 原因：op_recover（VMOptimized.hpp）读的 panic_value **全仓库从未被赋值** ——
            // 只有 op_recover 自己读它和清零。即便 op_panic 记了值也没用，因为
            // op_panic 的注释自己承认：panic 时 defer 栈**不执行**，直接
            // `running = false; return 1` 程序就终止了。而 recover 只在 defer 里才拿得到值。
            //
            // 所以在补上「panic 时执行 defer 栈 + 栈展开」之前，
            // recover() 永远只能返回 nil —— 静默给用户一个假象。
            // 这里改成编译期明确报错，用户至少能拿到信号。
            reportError("recover() 尚不可用：panic 目前直接终止程序，"
                        "不支持 defer 栈展开，因此取不到 panic 值");
            emit(OP_LOAD_CONST);
            emit(dst);
            emit(addConstant(Value::fromNil()));
        } else if (name == "new") {
            // new(Type) - 按**声明的字段**造一个零值实例。
            //
            // 此前字段数是硬编码的 0，于是
            //     struct Point { x int y int }
            //     p := new(Point); print(p)     // {} —— 字段全丢，无报错
            // 类型实参被求值进寄存器后整个丢掉。现在改成从 structTypes_ 查
            // 真实字段表，emit 的操作数和 op_struct_new 的读法一一对应。
            //
            // 查不到类型名时报错而不是静默发 0 字段：`new(Foo)` 里 Foo 没
            // 声明过是用户能修的笔误，静默给一个空对象会让人以为
            // 「struct 就是要先赋值才有字段」，从而怀疑整个语言而不是自己
            // 的拼写。实参不是裸标识符（`new(t)` / `new(p[0])`）时同样报，
            // 仍不静默。
            const std::string& typeName = firstArgName;
            auto it = structTypes_.find(typeName);
            if (it == structTypes_.end()) {
                reportError("new(" + (typeName.empty()
                                   ? std::string("<非字面量类型>") : typeName)
                            + ")：未声明的 struct 类型");
                emit(OP_STRUCT_NEW);
                emit(dst);
                emit(0);
            } else {
                const std::vector<std::string>& fields = it->second;
                emit(OP_STRUCT_NEW);
                emit(dst);
                emit(static_cast<uint8_t>(fields.size()));
                for (const auto& f : fields) emit(addStringConstant(f));
            }
        } else if (name == "delete" && argRegs.size() >= 2) {
            // delete(map, key) -> bool：真摘掉这个 key，返回是否删掉了。
            //
            // 之前这里是**一个空分支**（分支体只有两行注释），于是
            //     delete(m, "a")
            // 编译成什么都不发 —— 不报错、不删、也没有返回值。
            // 编译器在调用位置已经把 dst 分配出去了，dst 里留着上一个
            // 表达式的残值，所以 `x := delete(m,"a")` 还会拿到一个
            // **来路不明的值**。静默空操作比报错危险得多：key 名写错、
            // 变量名写错，全部无声通过。
            //
            // 用独立的 OP_MAP_DELETE 而不是「SET_FIELD 写 nil」：后者
            // 只是把值改成 nil，entry 仍挂在桶链上，len(m) 与 has(m,k)
            // 都不变 —— 是假删除。
            emit(OP_MAP_DELETE);
            emit(dst);
            emit(argRegs[0]);
            emit(argRegs[1]);
        } else if (name == "cap" && argRegs.size() >= 1) {
            // cap(slice) - 返回容量
            emit(OP_LEN); // 简化：用 len 代替 cap
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "int" && argRegs.size() >= 1) {
            // int(x) 类型转换：float->int
            emit(OP_FLOAT_TO_INT);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "float64" && argRegs.size() >= 1) {
            // float64(x) 类型转换：int->float
            emit(OP_INT_TO_FLOAT);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "string" && argRegs.size() >= 1) {
            // string(x) 类型转换：float->string
            emit(OP_FLOAT_TO_STRING);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "listen" && argRegs.size() >= 2) {
            // listen(host, port) -> Socket（监听套接字）
            emit(OP_SOCK_LISTEN);
            emit(dst);
            emit(argRegs[0]);   // host
            emit(argRegs[1]);   // port
        } else if (name == "dial" && argRegs.size() >= 2) {
            // dial(host, port) -> Socket（已连接的客户端套接字）
            emit(OP_SOCK_DIAL);
            emit(dst);
            emit(argRegs[0]);
            emit(argRegs[1]);
        } else if (name == "accept" && argRegs.size() >= 1) {
            // accept(listener) -> Socket。**可挂起**：没有连接时交还 OS 线程，
            // 由 NetPoller 在 fd 就绪时唤醒该协程。
            emit(OP_SOCK_ACCEPT);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "recv" && argRegs.size() >= 1) {
            // recv(conn) -> String（对端关闭时返回空串）。**可挂起**
            emit(OP_SOCK_READ);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "send" && argRegs.size() >= 2) {
            // send(conn, data) -> int（写入字节数）。缓冲区满时**可挂起**
            emit(OP_SOCK_WRITE);
            emit(dst);
            emit(argRegs[0]);
            emit(argRegs[1]);
        } else if (name == "close" && argRegs.size() >= 1) {
            // close(sock) 无返回值，所以只发 1 个操作数。
            //
            // 这里曾经多发了一个 dst 占位 0，而 op_sock_close 只读 1 个操作数：
            // 多出来的那个字节会被下一轮 DISPATCH 当成 opcode 取指分发，
            // 症状是解释循环跳进垃圾地址、进程 0xC0000005 崩溃。
            // 手写 opcode 时务必保证「发射的操作数个数 == 处理函数 readByte 次数」。
            emit(OP_SOCK_CLOSE);
            emit(argRegs[0]);
        } else if (name == "port" && argRegs.size() >= 1) {
            // port(sock) -> int（实际绑定的端口，port=0 时由系统分配）
            emit(OP_SOCK_PORT);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "yield") {
            // yield() 协作式让出 CPU（对应 Go 的 runtime.Gosched）
            emit(OP_TASK_YIELD);
        } else if (name == "tasks" && argRegs.empty()) {
            // tasks() -> int 当前活跃协程数（调试用）
            emit(OP_TASK_COUNT);
            emit(dst);
        } else if (int want = ekoMathArity(name)) {
            // libm 数学内建。发 OP_NATIVE1 / OP_NATIVE2，函数名作为字符串常量
            // 进常量池，由 VM 侧的 op_native1/op_native2 查表分发。
            //
            // 这里**必须**校验实参个数，不能像上面 `cap` 那样静默降级成别的
            // 内建：mathArity 从 Builtins.hpp 拿，和 ekoIsBuiltin 同源，所以
            // 一旦名字在这张表里而 arity 不符，那是真 bug 或者用户写错了，
            // 两条都得报出来。静默发一个 nil 会让 sqrt(x, y) 变成「返回 nil」，
            // 错误要到几千行之后的某次比较才炸出来。
            if (static_cast<int>(argRegs.size()) != want) {
                reportError("'" + name + "' expects " + std::to_string(want) +
                            " argument(s), got " + std::to_string(argRegs.size()));
                emit(OP_LOAD_CONST);
                emit(dst);
                emit(addConstant(Value::fromNil()));
                return dst;
            }
            // 操作数个数是**固定**的：OP_NATIVE1 恒 2 个（arg0 + nameIdx），
            // OP_NATIVE2 恒 3 个。VMOptimized 侧无条件 readByte 同样多次，
            // 少发一个就会让下一个字节被当 opcode 分发 —— 见上面 close 的注释。
            uint8_t nameIdx = addStringConstant(name);
            if (want == 1) {
                emit(OP_NATIVE1);
                emit(dst);
                emit(argRegs[0]);
            } else {
                emit(OP_NATIVE2);
                emit(dst);
                emit(argRegs[0]);
                emit(argRegs[1]);
            }
            emit(nameIdx);
        } else {
            // 未知内置函数，生成 nil
            emit(OP_LOAD_CONST);
            emit(dst);
            emit(addConstant(Value::fromNil()));
        }
        return dst;
    }

    // 形参/实参个数一致性检查。报错而不是静默补齐或截断 ——
    // 理由见 parseCall 里那段注释。
    inline void checkArity(const std::string& name, uint8_t fnIdx, size_t argc) {
        if (fnIdx >= functions.size()) return;
        size_t want = functions[fnIdx].arity;
        if (argc == want) return;
        reportError("函数 '" + name + "' 需要 " + std::to_string(want) +
                    " 个参数，但传入了 " + std::to_string(argc) + " 个");
    }

    inline uint8_t parseCall(const std::string& calleeName, uint8_t calleeFn) {
        // 已读取 '('，解析实参列表
        std::vector<uint8_t> argRegs;
        Token t = nextToken();
        if (t.kind != TokenKind::RPAREN) {
            restorePos(savePos() - 1);
            while (true) {
                uint8_t argReg = parseExpression();
                argRegs.push_back(argReg);
                Token sep = nextToken();
                if (sep.kind == TokenKind::RPAREN) break;
                if (sep.kind != TokenKind::COMMA) break;
            }
        }

        // 实参个数必须和形参一致，在**编译期**报，不要拖到运行时。
        //
        // 原来这里什么都不查，于是：
        //     func one(a) { return a }
        //     print(one(1, 2, 3))     实测打印 1 —— 多出来的实参被静默丢弃
        // 多丢的那个既不报错也不参与运算，看起来像「函数真的收到了三个参数」，
        // 写错了参数个数却完全无声，这类 bug 往往要到线上数据不对才发现。
        //
        // 少传更糟：VM 侧 op_call 的 call_cache 路径在 arity 不符时报
        // "arity mismatch (expected 3, got 0)" 然后**返回 0**，也就是
        // 把「程序出错」当成「程序正常结束」，进程退出码还是 0。
        // native 那边则是 g++ 报 too many/few arguments，编译期就失败。
        // 两边一个静默吞、一个编译失败，是差分测试里最难解释的一类分歧。
        //
        // calleeFn 可能是 prescanGlobals 预留的空槽（entry==0，函数体还没编），
        // 那种槽位的 arity 也是 prescan 按形参个数数出来的，可信，照查。
        checkArity(calleeName, calleeFn, argRegs.size());

        // 按从左到右顺序压栈（被调者按 LIFO 弹出，得到正确顺序）
        for (size_t i = 0; i < argRegs.size(); i++) {
            emit(OP_PUSH);
            emit(argRegs[i]);
        }

        uint8_t dst = allocReg();
        emit(OP_CALL);
        emit(dst);
        emit(calleeFn);
        emit(static_cast<uint8_t>(argRegs.size()));
        return dst;
    }

    // 调用闭包变量：closureReg 已包含闭包对象
    inline uint8_t parseClosureCall(uint8_t closureReg) {
        std::vector<uint8_t> argRegs;
        Token t = nextToken();
        if (t.kind != TokenKind::RPAREN) {
            restorePos(savePos() - 1);
            while (true) {
                uint8_t argReg = parseExpression();
                argRegs.push_back(argReg);
                Token sep = nextToken();
                if (sep.kind == TokenKind::RPAREN) break;
                if (sep.kind != TokenKind::COMMA) break;
            }
        }

        for (size_t i = 0; i < argRegs.size(); i++) {
            emit(OP_PUSH);
            emit(argRegs[i]);
        }

        uint8_t dst = allocReg();
        emit(OP_CALL_CLOSURE);
        emit(dst);
        emit(closureReg);
        emit(static_cast<uint8_t>(argRegs.size()));
        return dst;
    }

    inline uint8_t parseTerm() {
        uint8_t left = parseFactor();
        while (true) {
            size_t sp = savePos();
            Token tok = nextToken();

            if (tok.kind == TokenKind::STAR || tok.kind == TokenKind::SLASH) {
                uint8_t right = parseFactor();
                uint8_t result = allocReg();
                // `/` 要守卫，`*` 不要。守卫复用 result（它紧接着就是
                // DIV_INT 的 dst，此刻还是死的），所以不额外占寄存器。
                if (tok.kind == TokenKind::SLASH) emitDivZeroGuard(result, right);
                emit(tok.kind == TokenKind::STAR ? OP_MUL_INT : OP_DIV_INT);
                emit(result);
                emit(left);
                emit(right);
                left = result;
            } else if (tok.kind == TokenKind::PERCENT) {
                uint8_t right = parseFactor();
                uint8_t result = allocReg();
                emitDivZeroGuard(result, right);
                emit(OP_MOD_INT);
                emit(result);
                emit(left);
                emit(right);
                left = result;
            } else {
                restorePos(sp);
                return left;
            }
        }
    }

    inline uint8_t parseComparison() {
        uint8_t left = parseAdditive();
        size_t sp = savePos();
        Token tok = nextToken();

        Opcode op = OP_NOP;
        switch (tok.kind) {
            case TokenKind::LT: op = OP_LT; break;
            case TokenKind::LE: op = OP_LE; break;
            case TokenKind::GT: op = OP_GT; break;
            case TokenKind::GE: op = OP_GE; break;
            case TokenKind::EQ: op = OP_EQ; break;
            case TokenKind::NE: op = OP_NE; break;
            default: break;
        }

        if (op != OP_NOP) {
            uint8_t right = parseAdditive();
            uint8_t result = allocReg();
            emit(op);
            emit(result);
            emit(left);
            emit(right);
            return result;
        } else {
            restorePos(sp);
            return left;
        }
    }

    inline uint8_t parseAdditive() {
        uint8_t left = parseTerm();
        while (true) {
            size_t sp = savePos();
            Token tok = nextToken();
            if (tok.kind == TokenKind::PLUS || tok.kind == TokenKind::MINUS) {
                uint8_t right = parseTerm();
                uint8_t result = allocReg();
                emit(tok.kind == TokenKind::PLUS ? OP_ADD_INT : OP_SUB_INT);
                emit(result);
                emit(left);
                emit(right);
                left = result;
            } else {
                restorePos(sp);
                return left;
            }
        }
    }

    // 三元运算符：cond ? then : else（最低优先级）
    inline uint8_t parseTernary() {
        uint8_t cond = parseOr();
        if (peek().kind != TokenKind::QUESTION) return cond;
        nextToken(); // 消费 '?'
        uint8_t dst = allocReg();
        emit(OP_JUMP_IF_FALSE);
        emit(cond);
        emit(0);
        emit(0);
        size_t elseJump = bytecode.size() - 2;
        uint8_t thenReg = parseExpression();
        emit(OP_MOVE);
        emit(dst);
        emit(thenReg);
        emitJump(OP_JUMP);
        size_t endJump = bytecode.size() - 2;
        patchJump(elseJump);
        if (nextToken().kind != TokenKind::COLON) { /* 容错 */ }
        uint8_t elseReg = parseExpression();
        emit(OP_MOVE);
        emit(dst);
        emit(elseReg);
        patchJump(endJump);
        return dst;
    }

    inline uint8_t parseExpression() {
        return parseTernary();
    }

    inline uint8_t parseOr() {
        uint8_t left = parseAnd();
        // 必须是循环而不是「只看一次」：曾经只处理一个 || 就 restorePos 返回，
        // 于是 `a || b || c` 解析完 `a || b` 便把 `|| c` 留在 token 流里，
        // 报 "unexpected token '||' at statement level"。|| / && 都是左结合。
        for (;;) {
            size_t sp = savePos();
            Token tok = nextToken();
            if (tok.kind != TokenKind::OR) {
                restorePos(sp);
                break;
            }
            uint8_t right = parseAnd();
            uint8_t result = allocReg();
            emit(OP_OR);
            emit(result);
            emit(left);
            emit(right);
            left = result;
        }
        return left;
    }

    inline uint8_t parseAnd() {
        uint8_t left = parseNot();
        // 同 parseOr：左结合的循环，理由见上。
        for (;;) {
            size_t sp = savePos();
            Token tok = nextToken();
            if (tok.kind != TokenKind::AND) {
                restorePos(sp);
                break;
            }
            uint8_t right = parseNot();
            uint8_t result = allocReg();
            emit(OP_AND);
            emit(result);
            emit(left);
            emit(right);
            left = result;
        }
        return left;
    }

    inline uint8_t parseNot() {
        Token tok = nextToken();
        if (tok.kind == TokenKind::NOT) {
            uint8_t v = parseNot();
            uint8_t result = allocReg();
            emit(OP_NOT);
            emit(result);
            emit(v);
            return result;
        }
        if (tok.kind == TokenKind::CHAN_RECEIVE) {
            uint8_t chanReg = parseNot();
            uint8_t result = allocReg();
            emit(OP_CHAN_RECV);
            emit(result);
            emit(chanReg);
            return result;
        }
        pos--;
        return parseComparison();
    }

    // ---- 语句解析 ----

    inline void parsePrint() {
        // 兼容三种写法：
        //   print expr;      无括号
        //   print(expr);     单个实参
        //   print(a, b, c);  多实参，同行输出、实参间一个空格
        //
        // 多实参靠「末位走 OP_PRINT（带换行）、其余走 OP_PRINT_ARG
        // （带空格不换行）」实现，所以 print(1, 2, 3) 输出 "1 2 3\n"。
        // 尾逗号 print(a, b,) 也接受。
        Token t = nextToken();
        bool hadParen = (t.kind == TokenKind::LPAREN);
        if (!hadParen) {
            pos--; // 回退，表达式从当前 token 开始（无括号形式）
        }

        for (;;) {
            uint8_t reg = parseExpression();
            bool isLast = true;
            if (peek().kind == TokenKind::COMMA) {
                nextToken();
                // 尾逗号：吃掉逗号后若紧跟 ')'，则本实参仍是末位
                // （print(1, 2, 3,) 的 3 仍要正常输出）。
                isLast = (peek().kind == TokenKind::RPAREN);
            }
            if (isLast) {
                emit(OP_PRINT);   // 末位：换行收尾
                emit(reg);
                break;
            }
            emit(OP_PRINT_ARG);   // 非末位：空格分隔，继续
            emit(reg);
        }

        // 消费收尾括号
        if (hadParen) {
            if (nextToken().kind != TokenKind::RPAREN) { /* 容错 */ }
        }
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    // Go 风格短变量声明：x := expr
    inline void parseShortVarDecl(const std::string& name) {
        uint8_t valReg = parseExpression();
        storeToName(name, valReg);
    }

    // Go 风格 switch 语句
    // switch 的 case/default 体：吃**连续**语句，直到下一个 case/default/`}`。
    //
    // 原来这里调的是 parseBlockOrStatement()，它无花括号时只吃**一条**语句。
    // 多出来的语句会落回 parseSwitch 的 else 分支 `pos--` —— 那个分支既不消费
    // token 也不报错，于是外层 while 永远转下去，**编译器挂死**（不是运行期死循环，
    // 是 ekoc 进程自己不出声）。
    //
    // 最小复现：`default:` 下面写两条语句就必挂：
    //     default:
    //       print("未知")     ← 这条被 parseBlockOrStatement 吃掉
    //       return false      ← 这条落进 else 分支 → 挂死
    // 加一对花括号（`default: { ... }`）就能过，所以现象很像「语法不支持」，
    // 实际是编译器死循环。test_state_machine.eko 的 dispatch() 就是这个形状，
    // 整个文件编译不出来（VM 侧表现为跑 30s 无任何输出）。
    inline void parseSwitchBody() {
        Token t = nextToken();
        if (t.kind == TokenKind::LBRACE) {
            parseBlock();
            return;
        }
        pos--;
        // 进度守卫：parseStatement() 若因为不认识的 token 而一个 token 都没吃，
        // 这里必须退出，否则换成另一种形态的同一个死循环。
        while (pos < tokens.size()) {
            TokenKind k = peek().kind;
            if (k == TokenKind::CASE || k == TokenKind::DEFAULT ||
                k == TokenKind::RBRACE || k == TokenKind::END) {
                break;
            }
            size_t before = pos;
            parseStatement();
            if (pos == before) {
                reportError("case/default 分支里无法解析的 token");
                break;
            }
        }
    }

    inline void parseSwitch() {
        if (nextToken().kind != TokenKind::LPAREN) return;
        uint8_t cond = parseExpression();
        if (nextToken().kind != TokenKind::RPAREN) return;
        if (nextToken().kind != TokenKind::LBRACE) return;

        std::vector<size_t> exitJumps;
        std::vector<size_t> falseJumps;  // case 匹配失败时跳到下一个 case

        while (pos < tokens.size()) {
            Token tok = nextToken();
            if (tok.kind == TokenKind::RBRACE) break;
            if (tok.kind == TokenKind::END) break;

            if (tok.kind == TokenKind::CASE) {
                // patch 前一个 case 的 false jump 到此处
                for (size_t fj : falseJumps) {
                    patchJump(fj);
                }
                falseJumps.clear();

                uint8_t caseVal = parseExpression();
                if (nextToken().kind != TokenKind::COLON) pos--;

                uint8_t cmp = allocReg();
                emit(OP_EQ); emit(cmp); emit(cond); emit(caseVal);
                emit(OP_JUMP_IF_FALSE);
                emit(cmp);
                emit(0); emit(0);
                falseJumps.push_back(bytecode.size() - 2);

                parseSwitchBody();
                emitJump(OP_JUMP);
                exitJumps.push_back(bytecode.size() - 2);
            } else if (tok.kind == TokenKind::DEFAULT) {
                // patch 前一个 case 的 false jump 到 default
                for (size_t fj : falseJumps) {
                    patchJump(fj);
                }
                falseJumps.clear();

                if (nextToken().kind != TokenKind::COLON) pos--;
                parseSwitchBody();
            } else {
                // 不是 case/default/}/END，却也没被任何分支消费 —— 必须报错退出，
                // 光 pos-- 会让这个 while 空转（死循环）。见 parseSwitchBody 的注释。
                reportError("switch 里出现非法的 token");
                break;
            }
        }

        // patch 所有剩余的 case false jump 到末尾（无 default 时跳到 exit）
        for (size_t fj : falseJumps) {
            patchJump(fj);
        }

        // patch 所有 exit jump 到末尾
        for (auto j : exitJumps) {
            patchJump(j);
        }
    }

    // Go 风格 defer 语句
    inline void parseDefer() {
        // defer 只能出现在函数体内。Go 同样禁止顶层 defer（一个「函数体」
        // 在 Go 里是包级的 init/正文，不属于任何函数，defer 无处可挂）。
        //
        // 原实现在这里不报错：编译器照发 OP_DEFER_PUSH，VM 侧发现 frames 为空
        // 就把函数索引塞进一个没人读的 VM 级 defer_stack，于是顶层 defer
        // **静默不执行** —— 写的人以为它会在程序结束前跑一次。
        // 与其静默丢弃，不如在编译期说清楚。
        if (!scope.inFunction) {
            reportError("'defer' 只能出现在函数体内");
        }
        // defer 后跟函数调用
        Token tok = nextToken();
        if (tok.kind == TokenKind::IDENTIFIER) {
            Token peekTk = nextToken();
            if (peekTk.kind == TokenKind::LPAREN) {
                int fn = lookupFunction(tok.text);
                if (fn >= 0) {
                    // 解析参数列表并逐个 PUSH。
                    //
                    // 实参**在 defer 语句处求值**（Go 语义），所以这里 PUSH
                    // 出来的值会被 OP_DEFER_POP 收进 defer 记录，而不是丢掉。
                    // 原实现 PUSH 完就再没人碰那些槽：defer 调用按 argc=0 建帧，
                    // 于是 `defer close(fd)` 里的 fd 恒为 nil。压上去的值会一直
                    // 留在 call_stack 上直到函数返回被 resize 掉 —— 不会破坏帧，
                    // 但参数丢失是实打实的。
                    uint8_t argc = 0;
                    Token p = peek();
                    while (p.kind != TokenKind::RPAREN && p.kind != TokenKind::END) {
                        uint8_t argReg = parseExpression();
                        emit(OP_PUSH); emit(argReg);
                        argc++;
                        p = peek();
                        if (p.kind == TokenKind::COMMA) { nextToken(); p = peek(); }
                    }
                    if (p.kind == TokenKind::RPAREN) nextToken(); // consume ')'
                    emit(OP_DEFER_PUSH);
                    emit(static_cast<uint8_t>(fn));
                    emit(argc);
                } else {
                    // 未识别的函数，跳过参数列表
                    int depth = 1;
                    while (pos < tokens.size() && depth > 0) {
                        Token t = nextToken();
                        if (t.kind == TokenKind::LPAREN) depth++;
                        else if (t.kind == TokenKind::RPAREN) depth--;
                        else if (t.kind == TokenKind::END) break;
                    }
                }
            }
        }
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    // 扫描 struct 体里的字段名，bodyStart 指向 '{' **之后**，endPos 回填
    // 指向 '}' 之后的位置。纯词法扫描，不发任何字节码。
    //
    // 为什么必须按「名字 + 类型」成对读，而不能把体里所有 IDENTIFIER 都当
    // 字段：原来就是那么做的，于是类型名也被收进了字段表 ——
    //
    //     struct Point { x int y int }
    //     p := Point(); print(p)
    //     // 修前：{x: nil, y: nil, int: nil}   len == 3
    //     // 修后：{x: nil, y: nil}             len == 2
    //
    // `int` 成了 Point 的一个字段，多出来的第三个键会在 print / len /
    // range 全部可见。字段数因此偏大，OP_STRUCT_NEW 也会多读一个常量下标。
    //
    // 两种写法都认（仓库里两种都真实存在）：
    //     struct P { x int }        名在前：test_struct_decl.eko
    //     struct P { int x, int y } 类型在前：interpreter/test/struct_test
    // 靠 isTypeKeyword 消歧：第一个 token 是类型关键字就取第二个当字段名，
    // 否则取第一个。prescan 与实际发射统一走这里，保证两张字段表逐字一致
    // —— 分成两份实现早晚会漂。
    std::vector<std::string> scanStructFields(size_t bodyStart, size_t& endPos) const {
        std::vector<std::string> fields;
        const size_t n = tokens.size();
        size_t p = bodyStart;
        while (p < n) {
            const Token& t = tokens[p];
            if (t.kind == TokenKind::RBRACE) { p++; break; }
            if (t.kind == TokenKind::END)  { endPos = p; return fields; }
            if (t.kind == TokenKind::IDENTIFIER) {
                bool hasNext = (p + 1 < n) && tokens[p + 1].kind == TokenKind::IDENTIFIER;
                if (hasNext) {
                    const std::string& first  = t.text;
                    const std::string& second = tokens[p + 1].text;
                    fields.push_back(isTypeName(first) ? second : first);
                    p += 2;                   // 名字 + 类型一起吃掉
                } else {
                    fields.push_back(t.text); // 只有名字，没写类型
                    p += 1;
                }
                continue;
            }
            p++;   // 逗号 / 分号 / 换行等分隔符，跳过
        }
        endPos = p;
        return fields;
    }

    // Go 风格 struct 定义
    inline void parseStructDef() {
        Token nameTok = nextToken();
        if (nameTok.kind != TokenKind::IDENTIFIER) return;
        if (nextToken().kind != TokenKind::LBRACE) return;

        // 收集字段名（按「名字 + 类型」成对读，见 scanStructFields）
        size_t bodyStart = pos;
        size_t endPos = bodyStart;
        std::vector<std::string> fields = scanStructFields(bodyStart, endPos);
        pos = endPos;   // 无论扫到哪里，都把游标推到 '}' 之后

        // 登记类型 -> 字段表，供 `new(Point)` 在任何位置（前置或后置）都能
        // 查到。覆盖而不是只在缺失时插入：同名 struct 重复声明以**最后
        // 一次**为准，与 functionIndex 的同名覆盖行为一致。
        structTypes_[nameTok.text] = fields;

        // 注册为函数（构造器）
        std::string fullName = "struct_" + nameTok.text;
        uint8_t idx = static_cast<uint8_t>(functions.size());
        FunctionInfo info;
        info.name = fullName;
        info.arity = 0;
        functions.push_back(info);
        functionIndex[nameTok.text] = idx;

        // 关键：先把整个 struct 体**跳过去**，再发射它。
        //
        // 此前这里是无条件内联发射，而体里带着一句 OP_RETURN ——
        // 于是这句 OP_RETURN 把**外层函数**提前返回了：
        //
        //     print(1)
        //     struct P { x int }
        //     print(2)      <- 静默消失，无报错无警告
        //
        // 顶层时它结束 main，函数里时它结束那个函数。是「静默的死代码」，
        // 没有任何信号，比崩溃更难查。实测见 13 步文档 §4.3。
        //
        // 现在：entry 仍然指向 OP_STRUCT_NEW（万一将来有人真的调它也还对），
        // 但正常执行流会从 struct 体上跳过去，语句不再被截断。
        emitJump(OP_JUMP);
        size_t jumpOverStruct = bytecode.size() - 2;

        info.entry = static_cast<uint16_t>(bytecode.size());

        // 生成 struct_new 指令
        emit(OP_STRUCT_NEW);
        emit(0); // dst (返回值)
        emit(static_cast<uint8_t>(fields.size()));
        for (const auto& f : fields) {
            emit(addStringConstant(f));
        }
        emit(OP_RETURN);
        emit(0);

        info.nlocals = 0;
        functions[idx] = info;

        // 跳过整个 struct 体，落到下一条语句
        patchJump(jumpOverStruct);
    }

    // Go 风格 type 定义（简化为类型别名）
    inline void parseTypeDef() {
        Token nameTok = nextToken();
        if (nameTok.kind != TokenKind::IDENTIFIER) return;
        // 跳过类型定义（暂不实现完整类型系统）
        while (pos < tokens.size()) {
            Token t = nextToken();
            if (t.kind == TokenKind::SEMICOLON || t.kind == TokenKind::RBRACE) break;
            if (t.kind == TokenKind::END) break;
        }
    }

    // Go 风格 interface 定义（简化）
    inline void parseInterfaceDef() {
        Token nameTok = nextToken();
        if (nameTok.kind != TokenKind::IDENTIFIER) return;
        if (nextToken().kind != TokenKind::LBRACE) return;

        // 跳过方法签名
        while (pos < tokens.size()) {
            Token t = nextToken();
            if (t.kind == TokenKind::RBRACE) break;
            if (t.kind == TokenKind::END) break;
        }
    }

    // Go 风格 for range 循环
    inline void parseForRange() {
        if (nextToken().kind != TokenKind::LPAREN) return;

        // 解析变量列表：key, value := range collection
        std::vector<std::string> vars;
        Token t = nextToken();
        while (t.kind != TokenKind::RPAREN && t.kind != TokenKind::END) {
            if (t.kind == TokenKind::IDENTIFIER) {
                vars.push_back(t.text);
            }
            t = nextToken();
        }

        // 期望 := 或 =
        Token assign = nextToken();
        if (assign.kind != TokenKind::COLON_ASSIGN && assign.kind != TokenKind::ASSIGN) return;

        // range 后的集合
        uint8_t collectionReg = parseExpression();
        if (nextToken().kind != TokenKind::RPAREN) return;

        // 简化实现：遍历数组
        size_t loopStart = bytecode.size();
        // 生成索引
        uint8_t idxReg = allocReg();
        emit(OP_LOAD_CONST); emit(idxReg); emit(addConstant(Value::fromInt(0)));

        // 检查是否还有元素
        uint8_t lenReg = allocReg();
        emit(OP_LEN); emit(lenReg); emit(collectionReg);

        uint8_t cmp = allocReg();
        emit(OP_LT); emit(cmp); emit(idxReg); emit(lenReg);

        emit(OP_JUMP_IF_FALSE);
        emit(cmp);
        emit(0); emit(0);
        size_t exitJump = bytecode.size() - 2;

        // 获取当前元素
        if (vars.size() >= 1) {
            uint8_t elemReg = allocReg();
            emit(OP_GET_ELEM); emit(elemReg); emit(collectionReg); emit(idxReg);
            storeToName(vars[0], elemReg);
        }
        if (vars.size() >= 2) {
            storeToName(vars[1], idxReg);
        }

        // 递增索引
        uint8_t one = allocReg();
        emit(OP_LOAD_CONST); emit(one); emit(addConstant(Value::fromInt(1)));
        uint8_t newIdx = allocReg();
        emit(OP_ADD_INT); emit(newIdx); emit(idxReg); emit(one);
        storeToName(vars.empty() ? "__idx" : vars[0] + "__idx", newIdx);

        // 回到循环开始
        emitJump(OP_LOOP);
        size_t loopJump = bytecode.size() - 2;
        size_t loopDist = bytecode.size() - loopStart;
        bytecode[loopJump] = loopDist & 0xFF;
        bytecode[loopJump + 1] = (loopDist >> 8) & 0xFF;

        patchJump(exitJump);
    }

    // Go 风格 panic/recover
    inline void parsePanic() {
        uint8_t valReg = parseExpression();
        emit(OP_PANIC);
        emit(valReg);
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    inline void parseRecover() {
        uint8_t dst = allocReg();
        emit(OP_RECOVER);
        emit(dst);
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    inline void parseVar() {
        Token name = nextToken();
        if (name.kind != TokenKind::IDENTIFIER) return;
        if (nextToken().kind != TokenKind::ASSIGN) return;
        uint8_t valReg = parseExpression();

        if (!scope.inFunction) globalNames_.insert(name.text);
        storeToName(name.text, valReg);
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    inline void parseReturn() {
        Token peek = nextToken();
        if (peek.kind == TokenKind::SEMICOLON || peek.kind == TokenKind::RBRACE ||
            peek.kind == TokenKind::END) {
            restorePos(savePos() - 1);
            uint8_t valReg = allocReg();
            emit(OP_LOAD_CONST);
            emit(valReg);
            emit(addConstant(Value::fromNil()));
            emit(OP_RETURN);
            emit(valReg);
        } else {
            restorePos(savePos() - 1);
            uint8_t firstReg = parseExpression();
            Token sep = nextToken();
            if (sep.kind == TokenKind::COMMA) {
                // 多返回值：return a, b, c
                std::vector<uint8_t> vals;
                vals.push_back(firstReg);
                while (true) {
                    uint8_t r = parseExpression();
                    vals.push_back(r);
                    Token next = nextToken();
                    if (next.kind != TokenKind::COMMA) {
                        if (next.kind != TokenKind::SEMICOLON) pos--;
                        break;
                    }
                }
                // 打包为数组（通过 OP_MULTI_RETURN）
                uint8_t countReg = allocReg();
                emit(OP_LOAD_CONST);
                emit(countReg);
                emit(addConstant(Value::fromInt(static_cast<int>(vals.size()))));
                // 将每个值 PUSH 到栈上
                for (uint8_t r : vals) {
                    emit(OP_PUSH);
                    emit(r);
                }
                uint8_t dstReg = allocReg();
                emit(OP_MULTI_RETURN);
                emit(dstReg);
                emit(static_cast<uint8_t>(vals.size()));
                emit(OP_RETURN);
                emit(dstReg);
            } else {
                if (sep.kind != TokenKind::SEMICOLON) pos--;
                emit(OP_RETURN);
                emit(firstReg);
            }
        }
    }

    inline void parseIf() {
        // 括号可选：if cond { ... } 或 if (cond) { ... }
        Token peekTk = peek();
        if (peekTk.kind == TokenKind::LPAREN) nextToken(); // 消费 '('
        uint8_t cond = parseExpression();
        Token after = peek();
        if (after.kind == TokenKind::RPAREN) nextToken(); // 消费 ')'

        emit(OP_JUMP_IF_FALSE);
        emit(cond);
        emit(0);
        emit(0);
        size_t thenJump = bytecode.size() - 2;

        parseBlockOrStatement(); // then 分支：{ ... } 或单条语句

        emitJump(OP_JUMP);
        size_t elseJump = bytecode.size() - 2;
        patchJump(thenJump);

        Token tok = nextToken();
        if (tok.kind == TokenKind::ELSE) {
            parseBlockOrStatement(); // else 分支：{ ... } 或单条语句
        } else {
            pos--; // 回退，交给外层继续解析
        }

        patchJump(elseJump);
    }

    inline void parseWhile() {
        size_t loopStart = bytecode.size();
        // 括号可选：while cond { ... } 或 while (cond) { ... }
        Token peekTk = peek();
        if (peekTk.kind == TokenKind::LPAREN) nextToken(); // 消费 '('
        uint8_t cond = parseExpression();
        Token after = peek();
        if (after.kind == TokenKind::RPAREN) nextToken(); // 消费 ')'

        emit(OP_JUMP_IF_FALSE);
        emit(cond);
        emit(0);
        emit(0);
        size_t exitJump = bytecode.size() - 2;

        loopStack_.push_back({loopStart, exitJump, {}, {}});
        parseBlockOrStatement(); // 循环体
        LoopInfo li = loopStack_.back();
        loopStack_.pop_back();

        // continue 目标 = 循环头（重新求值条件）
        patchContinues(li.continuePatches, loopStart);

        emitJump(OP_LOOP);
        size_t loopJump = bytecode.size() - 2;
        size_t loopDist = bytecode.size() - loopStart;
        bytecode[loopJump] = loopDist & 0xFF;
        bytecode[loopJump + 1] = (loopDist >> 8) & 0xFF;

        patchJump(exitJump);
        // patch 所有 break 跳转到 exit 之后
        patchContinues(li.breakPatches, bytecode.size());
    }

    inline void parseFor() {
        // Peek ahead to detect: for x := range collection { ... }
        // or for k, v := range collection { ... }
        size_t sp = savePos();
        Token first = nextToken();

        if (first.kind == TokenKind::IDENTIFIER) {
            Token afterIdent = nextToken();
            if (afterIdent.kind == TokenKind::COLON_ASSIGN) {
                // for x := range collection { ... }
                Token rangeKw = nextToken();
                if (rangeKw.kind == TokenKind::RANGE) {
                    parseForRangeGo(first.text, {});
                    return;
                }
            } else if (afterIdent.kind == TokenKind::COMMA) {
                // for k, v := range collection { ... }
                std::vector<std::string> vars = {first.text};
                Token nextVar = nextToken();
                if (nextVar.kind == TokenKind::IDENTIFIER) {
                    vars.push_back(nextVar.text);
                    Token sep = nextToken();
                    if (sep.kind == TokenKind::COLON_ASSIGN) {
                        Token rk = nextToken();
                        if (rk.kind == TokenKind::RANGE) {
                            parseForRangeGo(vars[0], {vars.begin() + 1, vars.end()});
                            return;
                        }
                    }
                }
            }
        }

        // Standard for (init; cond; update) loop
        //
        // 三段**都允许为空**（Go 允许；eko 原先不允许，见 13 步文档 §4.5）。
        // 原来三段无条件丢给 parseStatement() / parseExpression()，一进空段就拿
        // ';' 当表达式去解析，报出来的是莫名其妙的「Variable ';' not declared」。
        // 现在每段先 peek() 判一下是不是分隔符，是就跳过 —— **只在三段各自的
        // 入口处加判空，不改动非空路径**，所以已有写法一个字节都不受影响。
        restorePos(sp);
        Token firstTk = peek();
        bool hasParen = (firstTk.kind == TokenKind::LPAREN);
        if (hasParen) nextToken(); // 消费 '('

        // init 段：`for ; cond; update { }` —— 空段只消费 ';'，不解析语句
        if (peek().kind == TokenKind::SEMICOLON) {
            nextToken();
        } else {
            parseStatement();                                // init（自带 ';'）
        }
        size_t loopStart = bytecode.size();

        // cond 段：`for init; ; update { }` —— 空段等价于恒真。
        // isTrue() 对 bool 走 as_bool 分支（Value.hpp:78），所以直接发 true。
        uint8_t cond;
        if (peek().kind == TokenKind::SEMICOLON) {
            cond = allocReg();
            emit(OP_LOAD_CONST);
            emit(cond);
            emit(addConstant(Value::fromBool(true)));
        } else {
            cond = parseExpression();
        }
        if (nextToken().kind != TokenKind::SEMICOLON) pos--; // ';'

        // update 段：`for init; cond; { }` —— 空段不发射任何东西，
        // 于是 updateCode 为空，continue 的落点自然落回循环头。
        size_t updateStart = bytecode.size();
        if (peek().kind != TokenKind::SEMICOLON &&
            peek().kind != TokenKind::LBRACE &&
            peek().kind != TokenKind::RPAREN) {
            parseStatement();                                // update（停在 ')' 或 '{'）
        }
        std::vector<uint8_t> updateCode(bytecode.begin() + updateStart, bytecode.end());
        bytecode.resize(updateStart);
        if (hasParen) {
            if (nextToken().kind != TokenKind::RPAREN) pos--; // ')'
        }
        emit(OP_JUMP_IF_FALSE);
        emit(cond);
        emit(0);
        emit(0);
        size_t exitJump = bytecode.size() - 2;
        loopStack_.push_back({loopStart, exitJump, {}, {}});
        parseBlockOrStatement();                             // body
        LoopInfo li = loopStack_.back();
        loopStack_.pop_back();
        // continue 目标 = updateCode 的落点。updateCode 是 append 到末尾的
        // （不是放回 updateStart），所以它的位置就是「循环体刚结束处」，也就是
        // 此刻的 bytecode.size()。continue 必须先跑 update 再回条件。
        patchContinues(li.continuePatches, bytecode.size());
        bytecode.insert(bytecode.end(), updateCode.begin(), updateCode.end());
        emitJump(OP_LOOP);
        size_t loopJump = bytecode.size() - 2;
        size_t loopDist = bytecode.size() - loopStart;
        bytecode[loopJump] = loopDist & 0xFF;
        bytecode[loopJump + 1] = (loopDist >> 8) & 0xFF;
        patchJump(exitJump);
        // patch 所有 break 跳转
        patchContinues(li.breakPatches, bytecode.size());
    }

    inline void parseForRangeGo(const std::string& firstVar, const std::vector<std::string>& extraVars) {
        // Already consumed: firstVar := range
        uint8_t collectionReg = parseExpression();
        // 「{」在这里被消费掉了，所以下面必须直接调 parseBlock()。曾经错调
        // parseBlockOrStatement()，它会再取一个 token 发现不是「{」就只解析
        // 一条语句就返回，于是花括号里的其余语句和结尾的「}」全部泄漏到外层
        // 报 "unexpected token '}' at statement level" —— 也就是说整个
        // `for x := range c { ... }` 语法从来没通过编译（仓库自带的
        // test_range.eko 就编译不过，只因它没有 .expected 而从未被跑到）。
        if (nextToken().kind != TokenKind::LBRACE) return;

        // Allocate iterator register pair: iterReg + counterSlot
        uint8_t iterReg = allocReg();
        uint8_t counterSlot = allocReg();
        emit(OP_LOAD_CONST); emit(counterSlot); emit(addConstant(Value::fromInt(-1)));

        // Prepare iterator
        emit(OP_RANGE_PREP); emit(iterReg); emit(collectionReg);

        // Loop start
        size_t loopStart = bytecode.size();

        bool hasKey = !extraVars.empty();
        if (hasKey) {
            // for k, v := range ...
            uint8_t keyReg = allocReg();
            uint8_t valReg = allocReg();
            emit(OP_RANGE_NEXT_KV); emit(keyReg); emit(valReg); emit(iterReg);
            size_t endJump = bytecode.size();
            emit(0); emit(0); // placeholder for endOffset
            // Store key and value
            storeToName(firstVar, keyReg);
            storeToName(extraVars[0], valReg);
            // Body（「{」已在上方消费，故用 parseBlock）
            loopStack_.push_back({loopStart, endJump, {}, {}});
            parseBlock();
            LoopInfo li = loopStack_.back();
            loopStack_.pop_back();
            // continue 目标 = 迭代头（重新取下一个元素）
            patchContinues(li.continuePatches, loopStart);
            // Loop back
            emitJump(OP_LOOP);
            size_t loopJump = bytecode.size() - 2;
            size_t loopDist = bytecode.size() - loopStart;
            bytecode[loopJump] = loopDist & 0xFF;
            bytecode[loopJump + 1] = (loopDist >> 8) & 0xFF;
            // Patch end jump
            patchJump(endJump);
            patchContinues(li.breakPatches, bytecode.size());
        } else {
            // for v := range ...
            uint8_t valReg = allocReg();
            emit(OP_RANGE_NEXT); emit(valReg); emit(iterReg);
            size_t endJump = bytecode.size();
            emit(0); emit(0); // placeholder for endOffset
            // Store value
            storeToName(firstVar, valReg);
            // Body（「{」已在上方消费，故用 parseBlock）
            loopStack_.push_back({loopStart, endJump, {}, {}});
            parseBlock();
            LoopInfo li = loopStack_.back();
            loopStack_.pop_back();
            // continue 目标 = 迭代头（重新取下一个元素）
            patchContinues(li.continuePatches, loopStart);
            // Loop back
            emitJump(OP_LOOP);
            size_t loopJump = bytecode.size() - 2;
            size_t loopDist = bytecode.size() - loopStart;
            bytecode[loopJump] = loopDist & 0xFF;
            bytecode[loopJump + 1] = (loopDist >> 8) & 0xFF;
            // Patch end jump
            patchJump(endJump);
            patchContinues(li.breakPatches, bytecode.size());
        }
    }

    inline void parseBlock() {
        // 防御性终止：防止解析器回退逻辑缺陷导致的无限编译循环
        size_t _bg = 0;
        int depth = 1; // 进入本块时“{”已由调用方消费，深度从 1 起算
        while (pos < tokens.size()) {
            if (++_bg > tokens.size() * 16 + 64) break;
            // 一旦有编译错误就停止解析。
            //
            // 原来的 `break` 兜底是**静默**的：解析器卡住时它只是跳出循环，
            // 而此时块里后面的语句一条都没被编译。配合 parseStatement 里若干
            // 「不消费 token 就返回」的分支（裸标识符 / 未定义函数调用），
            // 症状是整个块的语句凭空消失，只留下一句指不到根因的
            // "parse stuck in infinite loop"。
            //
            // 现在那些分支会先 reportError，所以这里可以在第一个错误处停下：
            // 顶层 compile() 本来就是这么做的，块内保持一致，别让错误级联。
            if (hasError_) return;
            Token tok = nextToken();
            if (tok.kind == TokenKind::LBRACE) {
                // 嵌套块：递归交给 parseStatement（其内部会再次调用 parseBlock，各自独立计深度）
                pos--;
                parseStatement();
            } else if (tok.kind == TokenKind::RBRACE) {
                depth--;
                if (depth <= 0) return; // 消费与本块匹配的 “}”，结束
                // 否则为某个内层块的 “}”，已消费，继续
            } else if (tok.kind == TokenKind::END) {
                return;
            } else {
                pos--; // 回退，由 parseStatement 处理
                parseStatement();
            }
        }
    }

    // 解析一个块或单条语句；若为 { ... }，parseBlock 会负责消费右花括号
    inline void parseBlockOrStatement() {
        Token tok = nextToken();
        if (tok.kind == TokenKind::LBRACE) {
            parseBlock();
        } else {
            pos--;
            parseStatement();
        }
    }

    static bool isCompoundAssign(TokenKind k) {
        return k == TokenKind::PLUS_ASSIGN || k == TokenKind::MINUS_ASSIGN ||
               k == TokenKind::STAR_ASSIGN || k == TokenKind::SLASH_ASSIGN;
    }

    static Opcode compoundToOp(TokenKind k, bool /*isFloat*/) {
        if (k == TokenKind::PLUS_ASSIGN) return OP_ADD_INT;
        if (k == TokenKind::MINUS_ASSIGN) return OP_SUB_INT;
        if (k == TokenKind::STAR_ASSIGN) return OP_MUL_INT;
        if (k == TokenKind::SLASH_ASSIGN) return OP_DIV_INT;
        return OP_ADD_INT;
    }

    // 决定给 name 存值时该发哪条指令，out 传出槽位/索引：
    //   0 = STORE_LOCAL（out 是局部槽）   1 = STORE_UPVALUE（out 是 upvalue 索引）
    //   2 = STORE_GLOBAL（out 未用）
    // 优先级：局部 > upvalue（外层函数捕获）> 已登记的全局 > 新局部。
    // 「已登记的全局」这一档是 prescanGlobals() 带来的；缺了它，函数体里的
    // `cnt = 1` 会 declareLocal 出一个遮蔽全局的同名局部，赋值对全局无效。
    int resolveStoreTarget(const std::string& name, uint8_t& out) {
        int local = lookupLocal(name);
        if (local >= 0) {
            out = static_cast<uint8_t>(local);
            return 0;
        }
        if (!scopeChain.empty()) {
            auto uv = lookupInChain(name);
            if (uv.found) {
                out = addUpvalue(static_cast<uint8_t>(uv.scopeDepth), uv.slot, true);
                return 1;
            }
        }
        if (globalNames_.count(name)) {
            out = 0;
            return 2;
        }
        if (scope.inFunction) {
            out = declareLocal(name);
            return 0;
        }
        out = 0;
        return 2;
    }

    void storeToName(const std::string& name, uint8_t valReg) {
        uint8_t slot = 0;
        switch (resolveStoreTarget(name, slot)) {
            case 0: emit(OP_STORE_LOCAL);   emit(valReg); emit(slot); break;
            case 1: emit(OP_STORE_UPVALUE); emit(slot);  emit(valReg); break;
            default: emit(OP_STORE_GLOBAL); emit(valReg); emit(addStringConstant(name)); break;
        }
    }

    // load 侧的对应物，判定规则必须和 resolveStoreTarget 一致，否则会出现
    // 「从全局读、往局部写」这种读写不匹配（读旧值、丢掉新值）。
    // 0 = LOAD_LOCAL, 1 = LOAD_UPVALUE, 2 = LOAD_GLOBAL
    void loadName(const std::string& name, uint8_t dst) {
        uint8_t slot = 0;
        switch (resolveStoreTarget(name, slot)) {
            case 0: emit(OP_LOAD_LOCAL);   emit(dst); emit(slot); break;
            case 1: emit(OP_LOAD_UPVALUE); emit(dst); emit(slot); break;
            default: emit(OP_LOAD_GLOBAL); emit(dst); emit(addStringConstant(name)); break;
        }
    }

    void parseCompoundAssign(const std::string& name, TokenKind opKind) {
        // 注意：调用方（parseStatement 的 IDENTIFIER 分支）已消费复合赋值符
        uint8_t cur = allocReg();
        loadName(name, cur);
        uint8_t rhs = parseExpression();
        uint8_t dst = allocReg();
        if (compoundToOp(opKind, false) == OP_DIV_INT)
            emitDivZeroGuard(dst, rhs);
        emit(compoundToOp(opKind, false)); emit(dst); emit(cur); emit(rhs);
        storeToName(name, dst);
    }

    void parseIndexAssignment(const std::string& name) {
        // 注意：调用方（parseStatement 的 IDENTIFIER 分支）已消费 '['
        uint8_t base = allocReg();
        loadName(name, base);
        // 下标一律按表达式解析，**不再**对字符串字面量开快捷分支。
        //
        // 原来这里是 `if (peek().kind == STRING) { key = 字面量 } else { 表达式 }`，
        // 与 parseIndexPostfix 里那个被删掉的快捷分支是同一个陷阱：只看第一个
        // token，于是
        //     m["a"] = 1        ✅
        //     m["a" + "b"] = 1  ❌ "+" 被后面的「容错」吃掉，报
        //                          unexpected token ']' at statement level
        // 现在统一走 OP_SET_ELEM，VM 侧按对象实际类型分派（MAP 分支写
        // 之前先 getSlot 建槽，非 const 版本正是写入该有的语义）。
        uint8_t idxReg = parseExpression();
        // 赋值左侧出现切片：`a[1:2] = v`。不是合法目标 —— 切出来的是
        // **新**容器，`= v` 对它没有意义。
        //
        // 原来这里只有一句「容错」：读下标表达式之后发现下一个不是 ']' 就
        // 当没事发生，于是 ':' 被当成赋值运算符读走，后面的 `[2]` 落到
        // parseExpression 上，报
        //     期望表达式（遇到 ']'）
        // 报错位置在 `]`、真正的原因在 `:`，中间隔了 4 个字符，很难对上。
        if (peek().kind == TokenKind::COLON) {
            reportError("不能给切片赋值（切片产生新容器，不是可写目标）");
            return;
        }
        if (nextToken().kind != TokenKind::RBRACKET) { /* 容错 */ }
        // 后面还接着 `[` 或 `.` ⇒ 这是**链式**赋值（`t["x"]["y"] = v`、
        // `t["x"].y = v`）。本函数只处理一级，交给 parseMemberAssignment 走
        // 统一导航逻辑 —— 否则第二个 `[` 会被当成值表达式解析，报
        //     unexpected token ']' at statement level
        // base 寄存器已经装好了 name，但那个函数会自己重新 load 一次，
        // 所以这里让它从头开始（多一条 LOAD 是正确性的代价）。
        if (peek().kind == TokenKind::LBRACKET || peek().kind == TokenKind::DOT) {
            parseMemberAssignment(name, true, idxReg);
            return;
        }
        TokenKind opKind = nextToken().kind; // '=' 或复合赋值
        uint8_t val;
        if (isCompoundAssign(opKind)) {
            // 复合赋值（m[k] += 1）要先读旧值。统一走 OP_GET_ELEM：
            // map / slice / string 由 VM 按对象实际类型分派。
            uint8_t cur = allocReg();
            emit(OP_GET_ELEM); emit(cur); emit(base); emit(idxReg);
            uint8_t rhs = parseExpression();
            uint8_t dst = allocReg();
            if (compoundToOp(opKind, false) == OP_DIV_INT)
                emitDivZeroGuard(dst, rhs);
            emit(compoundToOp(opKind, false)); emit(dst); emit(cur); emit(rhs);
            val = dst;
        } else {
            val = parseExpression();
        }
        // 统一走 OP_SET_ELEM，VM 侧按对象实际类型分派。
        // map 分支用非 const 的 getSlot：key 不存在时建槽并插入 —— 正是写入语义。
        emit(OP_SET_ELEM); emit(base); emit(idxReg); emit(val);
        // SET_ELEM 可能在数组越界时扩容，并把**新数组**写回 base 寄存器。
        // 必须再存回变量，否则 `var b = []; b[0] = 5` 写的是那个没人引用的
        // 新数组，b 自己还是原来那个空的。
        // map 是原地改的，不受扩容影响，但这条 storeToName 对它无害。
        storeToName(name, base);
    }

    // 7.7 成员赋值（支持任意深度链式访问）：
    //   obj.x = v          obj.x += v
    //   obj.a.b = v        obj.a.b += v
    //   obj.x[idx] = v     obj.x["k"] += v
    //   obj.a.b[idx] = v   ...
    //   obj["a"]["b"] = v  （纯下标链，由 parseIndexAssignment 转进来）
    //
    // 调用方已消费首个 '.'，pos 位于第一个成员名。
    // firstIsIndex=true 时第一级**已经**由调用方解析好（在 idxReg 里），
    // 跳过「必须是 .member」的检查 —— 这样 `t["x"]["y"] = v` 这种纯下标链
    // 能走同一套导航逻辑。之前它落到 parseIndexAssignment，只处理一级，
    // 第二个 `[` 被当成值表达式，报 unexpected token ']'。
    void parseMemberAssignment(const std::string& name, bool firstIsIndex = false,
                               uint8_t firstIdxReg = 0) {
        uint8_t base = allocReg();
        int local = lookupLocal(name);
        if (scope.inFunction && local >= 0) {
            emit(OP_LOAD_LOCAL); emit(base); emit(static_cast<uint8_t>(local));
        } else {
            emit(OP_LOAD_GLOBAL); emit(base); emit(addStringConstant(name));
        }

        // 访问链的一步：成员(字符串键) 或 下标(整数/字符串键)
        struct Step { bool isMember; uint8_t fieldIdx; uint8_t idxReg; };
        std::vector<Step> steps;

        auto readMemberName = [&]() -> bool {
            Token m = nextToken();
            if (m.kind != TokenKind::IDENTIFIER) return false;
            Step s; s.isMember = true; s.fieldIdx = addStringConstant(m.text); s.idxReg = 0;
            steps.push_back(s);
            return true;
        };

        if (firstIsIndex) {
            Step s; s.isMember = false; s.fieldIdx = 0; s.idxReg = firstIdxReg;
            steps.push_back(s);
        } else if (!readMemberName()) {
            return; // 第一个成员名（必需）
        }

        TokenKind opKind = TokenKind::ASSIGN;
        bool done = false;
        while (!done) {
            Token n = nextToken();
            if (n.kind == TokenKind::DOT) {
                if (!readMemberName()) return;
            } else if (n.kind == TokenKind::LBRACKET) {
                // 一律按表达式解析下标，**不再**对字符串字面量开快捷分支 ——
                // 否则 `t["a" + "b"]["c"] = v` 里的 "+" 会被「容错」吃掉。
                // map / slice / string 由 VM 按对象实际类型分派。
                Step s; s.isMember = false; s.fieldIdx = 0; s.idxReg = parseExpression();
                if (nextToken().kind != TokenKind::RBRACKET) { /* 容错 */ }
                steps.push_back(s);
            } else {
                opKind = n.kind; // '=' 或复合赋值 → 针对末级访问步赋值
                done = true;
            }
        }

        // 导航到倒数第二个容器（即末级目标的宿主）
        uint8_t cur = base;
        for (size_t i = 0; i + 1 < steps.size(); ++i) {
            uint8_t nxt = allocReg();
            Step& s = steps[i];
            if (s.isMember) {
                emit(OP_GET_FIELD); emit(nxt); emit(cur); emit(s.fieldIdx);
            } else {
                emit(OP_GET_ELEM); emit(nxt); emit(cur); emit(s.idxReg);
            }
            cur = nxt;
        }

        Step& last = steps.back();
        uint8_t val;
        if (isCompoundAssign(opKind)) {
            // 读取末级当前值 → 运算 → 写回
            uint8_t curVal = allocReg();
            if (last.isMember) {
                emit(OP_GET_FIELD); emit(curVal); emit(cur); emit(last.fieldIdx);
            } else {
                emit(OP_GET_ELEM); emit(curVal); emit(cur); emit(last.idxReg);
            }
            uint8_t rhs = parseExpression();
            uint8_t dst = allocReg();
            if (compoundToOp(opKind, false) == OP_DIV_INT)
                emitDivZeroGuard(dst, rhs);
            emit(compoundToOp(opKind, false)); emit(dst); emit(curVal); emit(rhs);
            val = dst;
        } else {
            val = parseExpression();
        }

        if (last.isMember) {
            emit(OP_SET_FIELD); emit(cur); emit(last.fieldIdx); emit(val);
        } else {
            emit(OP_SET_ELEM); emit(cur); emit(last.idxReg); emit(val);
        }
    }

    void parseInputStatement() {
        // input; / input x; 或直接 input("prompt")（读入并丢弃）
        Token nxt = nextToken();
        if (nxt.kind == TokenKind::IDENTIFIER) {
            uint8_t dst = allocReg();
            emit(OP_INPUT); emit(dst);
            int local = lookupLocal(nxt.text);
            if (scope.inFunction && local >= 0) {
                emit(OP_STORE_LOCAL); emit(dst); emit(static_cast<uint8_t>(local));
            } else if (scope.inFunction) {
                uint8_t slot = declareLocal(nxt.text);
                emit(OP_STORE_LOCAL); emit(dst); emit(slot);
            } else {
                emit(OP_STORE_GLOBAL); emit(dst); emit(addStringConstant(nxt.text));
            }
        } else {
            if (nxt.kind == TokenKind::LPAREN) {
                // 跳过 input("prompt") 的提示参数
                int depth = 1;
                while (pos < tokens.size() && depth > 0) {
                    Token t = nextToken();
                    if (t.kind == TokenKind::LPAREN) depth++;
                    else if (t.kind == TokenKind::RPAREN) depth--;
                    else if (t.kind == TokenKind::END) break;
                }
            }
            uint8_t dst = allocReg();
            emit(OP_INPUT); emit(dst); // 读入并丢弃
        }
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    inline void parseStatement() {
        Token tok = nextToken();

        if (tok.kind == TokenKind::PRINT) {
            parsePrint();
        } else if (tok.kind == TokenKind::VAR) {
            parseVar();
        } else if (tok.kind == TokenKind::IF) {
            parseIf();
        } else if (tok.kind == TokenKind::WHILE) {
            parseWhile();
        } else if (tok.kind == TokenKind::FOR) {
            parseFor();
        } else if (tok.kind == TokenKind::FUNC) {
            parseFunctionDef();
        } else if (tok.kind == TokenKind::IMPORT) {
            // B0.3：import 现在被**消费**，不再是「一路跳到分号」的盲跳。
            //
            // 旧代码：
            //     while (pos < tokens.size() && tokens[pos].kind != SEMICOLON) pos++;
            // 两条实测缺陷（B0.3 之前）：
            //   1. import 后面没有 ';' 时，这个循环吃到 token 流末尾 ——
            //      `import gc\nprint(42)` 变成 rc=0 且**没有任何输出**，
            //      整段程序被静默吞掉。
            //   2. 遇到形状不对的 import（例如 `import gc`）不报任何错。
            // 「用户写了一行声明、程序照跑、那行什么也没做」比报错坏得多。
            //
            // 唯一合法形状：import "名字" ;   —— 少引号、少分号都在这里报错。
            //
            // **索引注意**：本函数开头是 `Token tok = nextToken();`，而
            // nextToken() 是 `return tokens[pos++]` —— 所以执行到这里时
            // `pos` 已经**指向 tok 的下一个** token 了。
            // 也就是说 tokens[pos] 已经是模块名字符串，不是 `import`。
            // （语义分析器那边是 `const Token& tok = tokens[pos]`，不推进 pos，
            //   所以两边的下标差 1。写错这个就是「合法 import 被判错」，
            //   本轮实测踩过一次。）
            //
            // import "gc" 的**运行期**效果（切 GC 策略）不在这里：
            // 策略由 Interpreter::preprocessImports 应用，因为 VM 携带的 GC
            // 在 Interpreter 构造时就定下了，改代码生成来不及。
            // 编译器这一层对任何 import 都不产生字节码。
            const Token importTok = tok;
            if (pos >= tokens.size() || tokens[pos].kind != TokenKind::STRING) {
                reportErrorAt(
                    "import 后面必须是带引号的模块名（代码生成）。写法：import \"gc\";",
                    importTok);
                return;
            }
            const std::string moduleName = tokens[pos].text;
            if (pos + 1 >= tokens.size() || tokens[pos + 1].kind != TokenKind::SEMICOLON) {
                reportErrorAt("import \"" + moduleName + "\" 后面缺少分号 ';'",
                              importTok);
                return;
            }
            pos += 2;   // 消费 模块名字符串 与 ';'（import 关键字已被 nextToken 消费）
        } else if (tok.kind == TokenKind::EXPORT) {
            // export 标记：跳过 export ident ;  整个语句
            // export 只是标记，不影响编译
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::SEMICOLON) pos++;
            if (pos < tokens.size()) pos++; // 跳过 ;
        } else if (tok.kind == TokenKind::CLASS) {
            parseClassDef();
        } else if (tok.kind == TokenKind::RETURN) {
            parseReturn();
        } else if (tok.kind == TokenKind::BREAK) {
            if (loopStack_.empty()) {
                reportError("'break' outside of loop");
            } else {
                // emit JUMP placeholder, 记录 patch 位置
                emit(OP_JUMP);
                emit(0); emit(0);
                loopStack_.back().breakPatches.push_back(bytecode.size() - 2);
            }
            if (nextToken().kind != TokenKind::SEMICOLON) pos--;
        } else if (tok.kind == TokenKind::CONTINUE) {
            if (loopStack_.empty()) {
                reportError("'continue' outside of loop");
            } else {
                // OP_JUMP 是绝对偏移，前向/后向都能跳。目标在循环收尾时才
                // 确定（见 LoopInfo::continuePatches 的说明），所以先占位。
                emit(OP_JUMP);
                emit(0);
                emit(0);
                loopStack_.back().continuePatches.push_back(bytecode.size() - 2);
            }
            if (nextToken().kind != TokenKind::SEMICOLON) pos--;
        } else if (tok.kind == TokenKind::LBRACE) {
            parseBlock();
        } else if (tok.kind == TokenKind::IDENTIFIER) {
            size_t sp = savePos();
            Token peek = nextToken();
            if (peek.kind == TokenKind::LPAREN) {
                if (isBuiltinName(tok.text)) {
                    parseBuiltinCall(tok.text);
                    // parseBuiltinCall 已消费到收尾的 ')'，pos 正指向下一条语句的
                    // 首 token，所以只能「可选地吃掉一个分号」，不能回退 ——
                    // `if (nextToken() != SEMICOLON) pos--;` 会退到 ')' 上，
                    // 下一轮 parseStatement 于是报 unexpected token ')'。
                    if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
                        nextToken();
                    }
                    return;
                }
                int fn = lookupFunction(tok.text);
                if (fn >= 0) {
                    // 检查是否是闭包（有 upvalue）
                    bool hasUV = (fn >= 0 && fn < static_cast<int>(functionUpvalues.size()) && !functionUpvalues[fn].empty());
                    if (hasUV) {
                        restorePos(sp);
                        int local = lookupLocal(tok.text);
                        uint8_t reg;
                        if (local >= 0) {
                            reg = allocReg();
                            emit(OP_LOAD_LOCAL); emit(reg); emit(static_cast<uint8_t>(local));
                        } else {
                            reg = allocReg();
                            emit(OP_LOAD_GLOBAL); emit(reg); emit(addStringConstant(tok.text));
                        }
                        nextToken(); // consume '('
                        parseClosureCall(reg);
                    } else {
                        parseCall(tok.text, static_cast<uint8_t>(fn));
                    }
                    if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                    return;
                }
                restorePos(sp);
            } else if (peek.kind == TokenKind::CHAN_RECEIVE) {
                // ch <- val：channel 发送（<- 已被 peek 消费）
                uint8_t chanReg;
                int local = lookupLocal(tok.text);
                if (local >= 0) {
                    chanReg = allocReg();
                    emit(OP_LOAD_LOCAL); emit(chanReg); emit(static_cast<uint8_t>(local));
                } else {
                    chanReg = allocReg();
                    emit(OP_LOAD_GLOBAL); emit(chanReg); emit(addStringConstant(tok.text));
                }
                uint8_t valReg = parseExpression();
                emit(OP_CHAN_SEND); emit(chanReg); emit(valReg);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::LBRACKET) {
                // 索引/字典赋值：a[i] = v 或 m["k"] = v
                parseIndexAssignment(tok.text);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::DOT) {
                // 检查是否是方法调用：obj.method(args)
                size_t dotPos = pos; // pos 当前在 DOT 之后
                Token memberName = nextToken();
                if (memberName.kind == TokenKind::IDENTIFIER && pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
                    // 方法调用：obj.method(args)
                    // 1. 加载对象
                    uint8_t base = allocReg();
                    int local = lookupLocal(tok.text);
                    if (scope.inFunction && local >= 0) {
                        emit(OP_LOAD_LOCAL); emit(base); emit(static_cast<uint8_t>(local));
                    } else {
                        emit(OP_LOAD_GLOBAL); emit(base); emit(addStringConstant(tok.text));
                    }
                    // 2. GET_FIELD 获取函数索引
                    uint8_t funcIdx = allocReg();
                    emit(OP_GET_FIELD); emit(funcIdx); emit(base);
                    emit(addStringConstant(memberName.text));
                    // 3. 消费 '('
                    nextToken();
                    // 4. 解析参数
                    uint8_t argc = 0;
                    while (pos < tokens.size() && tokens[pos].kind != TokenKind::RPAREN && tokens[pos].kind != TokenKind::END) {
                        uint8_t argReg = parseExpression();
                        emit(OP_PUSH); emit(argReg);
                        argc++;
                        if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) nextToken();
                    }
                    nextToken(); // 消费 ')'
                    // 5. OP_CALL_VALUE
                    uint8_t dst = allocReg();
                    emit(OP_CALL_VALUE); emit(dst); emit(funcIdx); emit(argc);
                    if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                    return;
                } else {
                    // 不是方法调用，回退，走成员赋值
                    restorePos(dotPos - 1);
                    pos = dotPos; // 恢复到 DOT 之后的位置（memberName 之前）
                    parseMemberAssignment(tok.text);
                    if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                    return;
                }
            } else if (peek.kind == TokenKind::COMMA) {
                // 多返回值解构：a, b := func()
                std::vector<std::string> names;
                names.push_back(tok.text);
                while (true) {
                    Token nxt = nextToken();
                    if (nxt.kind == TokenKind::IDENTIFIER) names.push_back(nxt.text);
                    else { restorePos(savePos() - 1); break; }
                    Token sep = nextToken();
                    if (sep.kind != TokenKind::COMMA) {
                        restorePos(savePos() - 1);
                        break;
                    }
                }
                // 期望 :=
                Token assign = nextToken();
                if (assign.kind == TokenKind::COLON_ASSIGN) {
                    uint8_t valReg = parseExpression();
                    // 解包数组：对每个变量，GET_ELEM
                    for (size_t i = 0; i < names.size(); ++i) {
                        uint8_t idxReg = allocReg();
                        emit(OP_LOAD_CONST); emit(idxReg);
                        emit(addConstant(Value::fromInt(static_cast<int>(i))));
                        uint8_t elemReg = allocReg();
                        emit(OP_GET_ELEM); emit(elemReg); emit(valReg); emit(idxReg);
                        if (scope.inFunction) {
                            uint8_t slot = declareLocal(names[i]);
                            emit(OP_STORE_LOCAL); emit(elemReg); emit(slot);
                        } else {
                            emit(OP_STORE_GLOBAL); emit(elemReg); emit(addStringConstant(names[i]));
                        }
                    }
                }
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::COLON_ASSIGN) {
                // Go 风格短变量声明：x := expr
                parseShortVarDecl(tok.text);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::PLUS_PLUS) {
                // x++ 后缀递增
                int local = lookupLocal(tok.text);
                uint8_t cur = allocReg();
                if (scope.inFunction && local >= 0) {
                    emit(OP_LOAD_LOCAL); emit(cur); emit(static_cast<uint8_t>(local));
                } else {
                    emit(OP_LOAD_GLOBAL); emit(cur); emit(addStringConstant(tok.text));
                }
                uint8_t one = allocReg();
                emit(OP_LOAD_CONST); emit(one); emit(addConstant(Value::fromInt(1)));
                uint8_t result = allocReg();
                emit(OP_ADD_INT); emit(result); emit(cur); emit(one);
                storeToName(tok.text, result);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::MINUS_MINUS) {
                // x-- 后缀递减
                int local = lookupLocal(tok.text);
                uint8_t cur = allocReg();
                if (scope.inFunction && local >= 0) {
                    emit(OP_LOAD_LOCAL); emit(cur); emit(static_cast<uint8_t>(local));
                } else {
                    emit(OP_LOAD_GLOBAL); emit(cur); emit(addStringConstant(tok.text));
                }
                uint8_t one = allocReg();
                emit(OP_LOAD_CONST); emit(one); emit(addConstant(Value::fromInt(1)));
                uint8_t result = allocReg();
                emit(OP_SUB_INT); emit(result); emit(cur); emit(one);
                storeToName(tok.text, result);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (isCompoundAssign(peek.kind)) {
                // 复合赋值：x += v 等
                parseCompoundAssign(tok.text, peek.kind);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::ASSIGN) {
                // 不回退：pos 已位于 '=' 之后的右值，交由下方 ASSIGN 分支解析
            } else if (peek.kind == TokenKind::LPAREN && isBuiltinName(tok.text)) {
                // 内置函数作为独立语句：close(conn)、send(c, "x")、yield()。
                // 这类语句丢弃返回值，形式上是函数调用而不是赋值。
                // 不加这个分支的话，restorePos 之后会走「变量 = 表达式」的路，
                // 把 close 当成一个待赋值的变量名去查找而失败。
                parseBuiltinCall(tok.text);   // parseBuiltinCall 自行处理 '(' 与 ')'
                // parseBuiltinCall 已消费到收尾的 ')'，pos 正指向下一条语句的
                // 首 token，所以这里只能「可选地吃掉一个分号」，不能回退
                // （回退会退到 ')' 上，下一轮就报 unexpected token ')'）。
                // 注意本函数内的局部变量 peek 遮蔽了 peek()，故直接看 tokens[pos]。
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) {
                    nextToken();
                }
                return;
            } else {
                restorePos(sp);
            }

            if (peek.kind == TokenKind::ASSIGN) {
                uint8_t valReg = parseExpression();
                if (!scope.inFunction) globalNames_.insert(tok.text);
                storeToName(tok.text, valReg);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
            } else {
                // 走到这里 = tok 是标识符，但它后面接的东西不构成任何一种语句：
                // 不是赋值、不是已知函数调用、不是内建、不是方法调用、不是下标 /
                // 通道发送、不是自增、不是复合赋值、不是 `:=`。实际就两种：
                //
                //   1) 裸标识符          func noop() {...}   然后单独一行写 noop
                //   2) 调用了不存在的函数 unknownFn(1, 2)
                //
                // 原实现在这里是 `pos--`，可上面 restorePos(sp) 已经把 pos 退到
                // sp（tok 之后一个），两者相抵 —— **一个 token 都没消费**。
                // parseStatement 返回，parseBlock 重新 nextToken() 读到同一个
                // tok，于是原地重复两万多次，直到兜底触发：
                //     错误 [4:15]: parse stuck in infinite loop, aborting
                // 而 parseBlock 的兜底是 `break`，会把**整个块剩余的语句丢掉**：
                // 上面那两行 print("before") / print("after") 一个都没打，
                // 报错位置还指在第一条 print 上，完全指不到真正的原因。
                //
                // Go 对这两种都直接报编译错（"evaluated but not used" /
                // "undefined: unknownFn"），这里也对齐。
                // pos 不需要再动：parseBlock 与 compile 见到 hasError_ 就会停。
                if (peek.kind == TokenKind::LPAREN) {
                    reportError("未定义的函数 '" + tok.text + "'");
                } else {
                    reportError("'" + tok.text + "' 只能作为赋值或调用的左值，"
                                + "不能单独作为语句");
                }
            }
        } else if (tok.kind == TokenKind::TRY || tok.kind == TokenKind::CATCH
                   || tok.kind == TokenKind::SELECT) {
            // 这三个关键字是**保留字但没有实现**，2026-09-29 起给明确报错。
            //
            // 之前它们 Lexer 认、Opcode 也预留了（OP_SELECT），但 Compiler 从不引用，
            // 于是用户写 try/catch 会收到莫名其妙的错误：
            //     try { } catch e { }  ->  "Variable 'e' not declared"   ← 完全指错地方
            //     try { } catch { }    ->  "unexpected token 'try'"
            //     select { case ... }  ->  "unexpected token 'select'"
            // 用户根本看不出「这个语言没有 try/catch」。
            //
            // 决定（见 docs/tech/13）：
            //   - try/catch **从规格删除**，遵循 Go 语义（Go 用 error 返回值 + panic/recover，
            //     刻意没有 try/catch）
            //   - select **标注未实现**（它还依赖 channel，而 channel 的 AST 节点也没有）
            //
            // 关键字本身保留在 Lexer 里继续当保留字，这样用户写 `try = 1` 仍会被拦下，
            // 而不是变成一个普通变量名。
            const char* name = (tok.kind == TokenKind::TRY)    ? "try"
                             : (tok.kind == TokenKind::CATCH) ? "catch"
                                                               : "select";
            std::string msg;
            if (tok.kind == TokenKind::SELECT) {
                msg = "'select' 尚未实现（它依赖 channel，而 channel 的 AST 节点也还不存在）";
            } else {
                msg = std::string("'") + name + "' 不受支持"
                    + "：eko 语言不提供 try/catch，请用 error 返回值 + panic/recover";
            }
            reportError(msg);
            // 跳过本行剩余 token，避免 parseBlock 继续往下解析引发连锁错误
            while (pos < tokens.size()) {
                TokenKind k = nextToken().kind;
                if (k == TokenKind::SEMICOLON || k == TokenKind::END) break;
            }
        } else if (tok.kind == TokenKind::INPUT) {
            parseInputStatement();
        } else if (tok.kind == TokenKind::SWITCH) {
            parseSwitch();
        } else if (tok.kind == TokenKind::DEFER) {
            parseDefer();
        } else if (tok.kind == TokenKind::STRUCT) {
            parseStructDef();
        } else if (tok.kind == TokenKind::TYPE) {
            parseTypeDef();
        } else if (tok.kind == TokenKind::INTERFACE) {
            parseInterfaceDef();
        } else if (tok.kind == TokenKind::GO) {
            Token fnTok = nextToken();
            if (fnTok.kind == TokenKind::IDENTIFIER) {
                int fn = lookupFunction(fnTok.text);
                if (fn >= 0) {
                    uint8_t argc = 0;
                    Token nxt = peek();
                    if (nxt.kind == TokenKind::LPAREN) {
                        nextToken();
                        Token p = peek();
                        while (p.kind != TokenKind::RPAREN && p.kind != TokenKind::END) {
                            uint8_t argReg = parseExpression();
                            emit(OP_PUSH); emit(argReg);
                            argc++;
                            p = peek();
                            if (p.kind == TokenKind::COMMA) { nextToken(); p = peek(); }
                        }
                        nextToken();
                    }
                    emit(OP_GO);
                    emit(static_cast<uint8_t>(fn));
                    emit(argc);
                }
            }
            // 收尾：可选地吃掉一个语句结束符。
            //
            // 这里不能沿用其他分支的 `if (nextToken() != SEMICOLON) pos--;` 写法 ——
            // 那种写法是「先吃掉一个 token，若它不是语句结束符就退回」，
            // 适用于刚消费完表达式最后一个 token 的场合。
            // 但本分支在参数表循环里已经消费掉了收尾的 ')'，pos 此时已经
            // 指向下一条语句的首 token，再退回一个就会退到 ')' 上，
            // 下一轮 parseStatement 于是报 "unexpected token ')' at statement level"。
            if (peek().kind == TokenKind::SEMICOLON) {
                nextToken();
            }
        } else if (tok.kind == TokenKind::CHAN) {
            // chan 类型声明（简化为 map）
            // ch := make(chan int, 10) 已通过 builtin 处理
        } else if (tok.kind == TokenKind::RANGE) {
            // range 在 for 中使用
        } else if (tok.kind == TokenKind::SEMICOLON) {
            // 空语句，忽略
        } else if (tok.kind == TokenKind::END) {
            // 文件结束，忽略
        } else {
            // 原来这里是英文的 "unexpected token 'X' at statement level"。
            // 判据要求错误信息说清「错在哪」：只说「unexpected token」不够 ——
            // 语句位置上出现一个单独的 ')' 或 ']'，绝大多数情况是**前面少了
            // 一个左括号/右括号**，所以把最可能的原因和检查方向一并给出。
            //
            // tok.text 对多数符号就是符号本身（")" / "]" / "}"），但也可能是
            // 一个多字符词块，所以统一按「这个符号」称呼，不假设它多长。
            {
                std::string t = tok.text.empty() ? lexer.kindToString(tok.kind)
                                                  : std::string(tok.text);
                reportError("这一行不该出现 " + t +
                            "（它出现在语句位置上）。若它本该属于上一条语句，"
                            "多半是上一句少了收尾符号：检查这一行之前"
                            "每个 '(' 都有配对的 ')'、每个 '{' 都有配对的 '}'、"
                            "每个 '[' 都有配对的 ']'，以及上一句末尾的分号 ';'。");
            }
        }
    }

public:
    Compiler() : nextReg(0), pos(0) {}

    const std::vector<CompileError>& getErrors() const { return errors_; }
    int lookupFunctionPublic(const std::string& name) const { return lookupFunction(name); }

    // 预扫顶层变量名。必须在编译任何语句之前调用（函数体可能出现在顶层
    // var 声明之前，所以不能边编译边登记）。
    //
    // 扫描规则：逐 token 走，处在「函数体之外」时记录
    //   var NAME   /   var NAME, NAME   /   NAME :=   /   NAME =
    // 遇到 func / class / struct / interface 时整块跳过（花括号配平），
    // 免得把函数内部的局部变量误登记成全局。
    // 从 i（某条声明的 FUNC/CLASS/STRUCT/INTERFACE token）出发，找到它**函数体**
    // 的那个 '{'，返回其下标。找不到（声明没有体）就返回 n（文件末尾）。
    //
    // 为什么要专门找一个：原来这里直接调 skipBracedBlock(i)，而 i 指向的是
    // `func` 本身 —— skipBracedBlock 只在 tokens[i] 是 '{' 时才跳整块，否则
    // 返回 i+1。于是扫描从函数**名字**继续往里走，把函数体内的
    //     x := 10
    // 当成顶层赋值登记进 globalNames_（下面的 `NAME := ...` 规则不看嵌套深度）。
    //
    // 后果：函数内的局部变量在 resolveStoreTarget 里被 globalNames_ 抢先命中
    // （判定顺序是 局部 > upvalue > **全局** > 新局部），于是发 STORE_GLOBAL
    // 而不是 STORE_LOCAL。整个闭包机制跟着废掉一半 —— 捕获到的根本不是局部量，
    // 而是全局量，upvalue 数是 0。
    //
    // 而且「哪些函数内的名字被误登记」取决于扫描在哪一刻失同步，同样写在
    // 函数里的两个变量可能一个进全局表一个不进：实测 counterDemo 的 x 变成
    // 全局、另一个文件的 c 没有。所以这不是一个能靠个别用例解释清楚的规则。
    size_t findDeclBodyBrace(size_t i) const {
        const size_t n = tokens.size();
        int depth = 0;
        while (i < n) {
            TokenKind k = tokens[i].kind;
            if (k == TokenKind::LPAREN || k == TokenKind::LBRACKET) {
                depth++;
            } else if (k == TokenKind::RPAREN || k == TokenKind::RBRACKET) {
                if (depth > 0) depth--;
            } else if (k == TokenKind::LBRACE && depth <= 0) {
                return i;   // 形参表已经收口，这个 '{' 就是函数体
            }
            i++;
        }
        return n;
    }

    void prescanGlobals() {
        globalNames_.clear();
        size_t i = 0;
        const size_t n = tokens.size();
        while (i < n) {
            const Token& t = tokens[i];
            if (t.kind == TokenKind::FUNC || t.kind == TokenKind::CLASS ||
                t.kind == TokenKind::STRUCT || t.kind == TokenKind::INTERFACE) {
                // 顶层 func 的**名字**要预登记，否则「A 调 B、B 定义在 A 之后」
                // 这种互相递归编不过。
                //
                // 现象：`func isEven(n){ ... return isOdd(n-1) }` 在编函数体时
                // lookupFunction("isOdd") 返回 -1（isOdd 还没被 parseFunctionDef
                // 登记），于是那句调用**不是**被当成调用，而是掉到
                // parseStatement 末尾的兜底 →
                //     错误 [3:15]: unexpected token '(' at statement level
                // 自递归没事（parseFunctionDef 在编函数体**之前**就把自己登记
                // 进去了，Compiler.hpp:285 的注释说的就是这件事），所以只有
                // 互相递归会炸 —— 这种「自递归行、互递归不行」的不对称很难查。
                //
                // 登记的是**占位**：entry 先记 0，真正 parseFunctionDef 编到它时
                // 会用同一个下标把 entry 覆盖成真实值（见 reserveFunctionSlot）。
                if (t.kind == TokenKind::FUNC && i + 1 < n &&
                    tokens[i + 1].kind == TokenKind::IDENTIFIER) {
                    reserveFunctionSlot(tokens[i + 1].text, i + 1);
                }
                // struct 的**字段表**也要预登记，否则
                //     p := new(Point)        // 写在 struct 声明之前
                // 查不到 Point，会退化成「0 字段的空对象」—— 与 new 分支
                // 修掉的那个 bug 完全同形，只是更难发现（因为声明确实在
                // 文件里，只是顺序反了）。这里用 scanStructFields，和真正
                // 发射时走的是同一个函数，两边不会漂。
                if (t.kind == TokenKind::STRUCT && i + 1 < n &&
                    tokens[i + 1].kind == TokenKind::IDENTIFIER) {
                    size_t open = (i + 2 < n && tokens[i + 2].kind == TokenKind::LBRACE)
                                      ? i + 3 : n;
                    size_t endPos = open;
                    if (open < n)
                        structTypes_[tokens[i + 1].text] = scanStructFields(open, endPos);
                }
                // class 同理：`class A` 的构造器 A() 也要能前置引用。
                //
                // 状态机是这条规则的直接受益者 —— 每个状态类都要构造下一个状态：
                //     class Red  { func Fire(self, ev) { ... return Green() } }
                //     class Green { ... }
                // 不预登记的话，编 Red 的方法体时 Green 还没进函数表，
                // `Green()` 不被当成调用而是掉到 parseStatement 的兜底 →
                //     错误 [7:17]: unexpected token '(' at statement level
                // 报错指在 Red 里的那一行，真因却是**下一行**的 class 声明 ——
                // 「循环依赖的状态机编不过」这种症状极难定位。
                if (t.kind == TokenKind::CLASS && i + 1 < n &&
                    tokens[i + 1].kind == TokenKind::IDENTIFIER) {
                    reserveFunctionSlot(tokens[i + 1].text, i + 1);
                }
                // 整条声明（签名 + 函数体）都跳掉。这里只登记**顶层**的名字 ——
                // globalNames_ 的定义就是「顶层（函数之外）声明过的变量名」，
                // 函数体内的局部量由 declareLocal 管，两套作用域不能混。
                size_t body = findDeclBodyBrace(i);
                if (body >= n) break;      // 声明没有体，后面也没有可扫的了
                i = skipBracedBlock(body);
                continue;
            }
            if (t.kind == TokenKind::VAR) {
                // var a = 1, b = 2 —— 记下本条声明里的所有顶层标识符
                size_t j = i + 1;
                int depth = 0;
                while (j < n) {
                    TokenKind kk = tokens[j].kind;
                    if (kk == TokenKind::LBRACE || kk == TokenKind::LPAREN || kk == TokenKind::LBRACKET) {
                        if (kk == TokenKind::LBRACE) { j = skipBracedBlock(j); continue; }
                        depth++;
                    } else if (kk == TokenKind::RPAREN || kk == TokenKind::RBRACKET) {
                        depth--;
                    } else if (depth == 0 && kk == TokenKind::SEMICOLON) {
                        j++;
                        break;
                    } else if (depth == 0 && isStmtStartAt(j)) {
                        // 本语言允许省略分号，所以「本条 var 声明的结尾」通常
                        // 不是分号，而是**下一条语句的第一个 token**。
                        //
                        // 不在这里停，扫描会一路吃到文件末尾：后面所有的
                        // func / var / 裸赋值分支都再也进不去。实测
                        //     var top = 99
                        //     func isEven(n) { ... return isOdd(n - 1) }
                        //     func isOdd(n)  { ... }
                        // 会让 isOdd 既没被 reserveFunctionSlot 预登记、也没进
                        // globalNames_，isEven 编函数体时 lookupFunction("isOdd")
                        // 返回 -1，那句调用掉到 parseStatement 的兜底分支 →
                        //     错误 [3:15]: unexpected token '(' at statement level
                        // 症状指向 isEven 里的调用，真因在上一行的 var 没有分号。
                        break;
                    } else if (depth == 0 && kk == TokenKind::IDENTIFIER && j == i + 1) {
                        globalNames_.insert(tokens[j].text);
                    } else if (depth == 0 && kk == TokenKind::COMMA) {
                        // 逗号后若紧跟标识符，则是又一个被声明的名字
                        if (j + 1 < n && tokens[j + 1].kind == TokenKind::IDENTIFIER) {
                            globalNames_.insert(tokens[j + 1].text);
                            j++;
                        }
                    }
                    j++;
                }
                i = j;
                continue;
            }
            // NAME := ... / NAME = ...（顶层裸赋值也算全局声明）
            if (t.kind == TokenKind::IDENTIFIER && i + 1 < n &&
                (tokens[i + 1].kind == TokenKind::COLON_ASSIGN ||
                 tokens[i + 1].kind == TokenKind::ASSIGN)) {
                globalNames_.insert(t.text);
                i += 2;
                continue;
            }
            i++;
        }
    }

    // tokens[at] 是不是一条**新语句的开头**？用于给 var 扫描划边界。
    //
    // 除了关键字形式，还要认**裸赋值** `x := 1` / `x = 1` —— 它以标识符开头，
    // 没有关键字可认。漏了它的话，`var a = 1` 那条扫描会越过 `b := 2` 继续
    // 往文件末尾走，于是 b 既没登记成全局、后面的声明也全被吞掉。
    //
    // 与 SemanticAnalyzer::prescanTopLevel 里的同名 lambda 是同一套规则，
    // 两边必须一致：Compiler 认得的分界点若比语义分析多/少，同一个程序的
    // 两套前端对「谁在顶层」的判断就不同，会造出只有一侧认的差分分歧。
    bool isStmtStartAt(size_t at) const {
        const size_t n = tokens.size();
        if (at >= n) return true;
        switch (tokens[at].kind) {
            case TokenKind::VAR: case TokenKind::CONST:
            case TokenKind::FUNC: case TokenKind::CLASS:
            case TokenKind::STRUCT: case TokenKind::INTERFACE:
            case TokenKind::IF: case TokenKind::WHILE:
            case TokenKind::FOR: case TokenKind::RETURN:
            case TokenKind::PRINT: case TokenKind::INPUT:
            case TokenKind::READ: case TokenKind::WRITE:
            case TokenKind::CLEAR: case TokenKind::PROMPT:
            case TokenKind::IMPORT: case TokenKind::EXPORT:
            case TokenKind::BREAK: case TokenKind::CONTINUE:
            case TokenKind::SWITCH: case TokenKind::CASE:
            case TokenKind::DEFAULT: case TokenKind::TRY:
            case TokenKind::CATCH: case TokenKind::DEFER:
            case TokenKind::GO: case TokenKind::TYPE:
            case TokenKind::LOG: case TokenKind::RANGE:
            case TokenKind::ELSE: case TokenKind::END:
                return true;
            case TokenKind::IDENTIFIER:
                return at + 1 < n &&
                       (tokens[at + 1].kind == TokenKind::COLON_ASSIGN ||
                        tokens[at + 1].kind == TokenKind::ASSIGN);
            default:
                return false;
        }
    }

    // 给一个**还没编译**的顶层函数预留槽位，让前面的函数体就能调用它。
    //
    // 为什么只是「预留」：函数体要等 parseFunctionDef 编到它时才有真实的
    // bytecode 偏移（entry）和 upvalue 列表。现在先占住下标并登记名字，
    // parseFunctionDef 编到时发现槽位已存在，就复用同一个下标把 entry 补上，
    // 而不是再 push 一个 —— 否则下标会错位，调用打到别的函数上。
    //
    // 嵌套在函数体内的 func 不走这里：它们是闭包，名字属于外层的局部作用域，
    // 提前登记成全局函数会把它变成另一个东西。prescanGlobals 只登记顶层。
    void reserveFunctionSlot(const std::string& name, size_t nameIdx) {
        if (functionIndex.count(name)) return;      // 已登记（自递归或重复定义）
        // 数出形参个数：parseCall 的 arity 检查要用真实的 arity，占位的 0 会让
        // 「参数个数不对」这条诊断在预登记过的函数上失效。
        uint8_t arity = 0;
        size_t j = nameIdx + 1;
        if (j < tokens.size() && tokens[j].kind == TokenKind::LPAREN) {
            ++j;
            // 数**每一个**标识符，不跳过第一个。
            //
            // 原来写成 `if (IDENTIFIER && !first) ++arity`，结果每个预登记的
            // 函数 arity 都是 0，于是 checkArity 对任何调用都报
            //     函数 'isOdd' 需要 0 个参数，但传入了 1 个
            // 而 isOdd 明明有一个形参。判据要和 parseFunctionDef 里数形参的
            // 那段一致（那边是 `if (p.kind == IDENTIFIER) params.push_back(...)`，
            // 第一个也照收），两边数法不同就必然对不上。
            while (j < tokens.size() && tokens[j].kind != TokenKind::RPAREN) {
                if (tokens[j].kind == TokenKind::IDENTIFIER) ++arity;
                ++j;
            }
        }
        FunctionInfo info;
        info.name = name;
        info.entry = 0;                              // parseFunctionDef 会回填
        info.arity = arity;
        functionIndex[name] = static_cast<uint8_t>(functions.size());
        functions.push_back(info);
        functionUpvalues.push_back({});              // 同样等回填
    }

    // 从 i 处（token i 必须是 '{'）开始，跳过整对花括号，返回 '}' 之后的位置
    size_t skipBracedBlock(size_t i) {
        if (i >= tokens.size() || tokens[i].kind != TokenKind::LBRACE) return i + 1;
        int depth = 0;
        while (i < tokens.size()) {
            if (tokens[i].kind == TokenKind::LBRACE) depth++;
            else if (tokens[i].kind == TokenKind::RBRACE) {
                depth--;
                if (depth == 0) return i + 1;
            }
            i++;
        }
        return i;
    }

    inline bool compile(const std::string& src) {
        tokens = lexer.tokenize(src);
        pos = 0;
        nextReg = 0;
        bytecode.clear();
        constants.clear();
        functions.clear();
        functionIndex.clear();
        scope = Scope{};
        errors_.clear();
        hasError_ = false;
        loopStack_.clear();
        // 类型名集合必须先于 prescanGlobals 就绪：prescanGlobals 自己就会调
        // scanStructFields 填 structTypes_，那时集合还是空的话，
        // `struct Outer { Inner a }`（类型在前 + 自定义类型）的字段名会被
        // 读成 `Inner`。顺序反了不会编译报错，只会静默读错字段表。
        collectDeclaredTypeNames();
        prescanGlobals();

        // 防御性终止：防止顶层解析陷入无限循环
        size_t _cg = 0;
        while (pos < tokens.size()) {
            if (++_cg > tokens.size() * 16 + 64) {
                reportError("parse stuck in infinite loop, aborting");
                break;
            }
            parseStatement();
            if (hasError_) break;
            nextReg = 0;
        }

        emit(OP_HALT);
        return !hasError_;
    }

    const std::vector<uint8_t>& getBytecode() const { return bytecode; }
    const std::vector<Value>& getConstants() const { return constants; }
    const std::vector<Token>& getTokens() const { return tokens; }

    // 暴露函数表供 VM 使用（5.2）
    const std::vector<FunctionInfo>& getFunctions() const { return functions; }
    // 方法分派表：`ClassName::method` -> 函数下标。
    // 运行期 OP_METHOD_CALL 靠它分派，VM 通过 Interpreter 拿到。
    const std::unordered_map<std::string, uint8_t>& getMethodIndex() const { return methodIndex_; }

    // 10.3 反汇编：输出可读的字节码清单（opcode 助记符 + 操作数）
    void disassemble(std::ostream& out = std::cout) const {
        // 操作数宽度表：opcode -> 其后的 operand 字节数
        auto opsz = [](uint8_t op) -> int {
            switch (op) {
                case 0x00: return 0;  // NOP
                case 0x10: return 2;  // LOAD_CONST dst idx
                case 0x11: return 2;  // LOAD_GLOBAL dst nameIdx
                case 0x12: return 2;  // STORE_GLOBAL src nameIdx
                case 0x13: return 2;  // LOAD_LOCAL dst slot
                case 0x14: return 2;  // STORE_LOCAL src slot
                case 0x15: return 2;  // MOVE dst src
                case 0x20: return 3;  // ADD_INT dst a b
                case 0x21: return 3;  // SUB_INT
                case 0x22: return 3;  // MUL_INT
                case 0x23: return 3;  // DIV_INT
                case 0x24: return 3;  // MOD_INT
                case 0x25: return 2;  // NEG_INT dst src
                case 0x26: return 3;  // ADD_FLOAT
                case 0x27: return 3;  // SUB_FLOAT
                case 0x28: return 3;  // MUL_FLOAT
                case 0x29: return 3;  // DIV_FLOAT
                case 0x2A: return 2;  // NEG_FLOAT dst src
                case 0x30: return 3;  // EQ dst a b
                case 0x31: return 3;  // NE
                case 0x32: return 3;  // LT
                case 0x33: return 3;  // LE
                case 0x34: return 3;  // GT
                case 0x35: return 3;  // GE
                case 0x36: return 3;  // AND dst a b
                case 0x37: return 3;  // OR
                case 0x38: return 2;  // NOT dst src
                case 0x40: return 2;  // JUMP offset(2)
                case 0x41: return 3;  // JUMP_IF_TRUE reg offset(2)
                case 0x42: return 3;  // JUMP_IF_FALSE reg offset(2)
                case 0x43: return 2;  // LOOP offset(2)
                case 0x50: return 3;  // CALL dst fnIdx argc
                case 0x54: return 3;  // CALL_VALUE dst funcReg argc
                case 0x51: return 1;  // RETURN src
                case 0x52: return 1;  // PUSH src
                case 0x53: return 0;  // POP
                case 0x60: return 1;  // NEW_OBJECT dst
                case 0x61: return 3;  // GET_FIELD dst objReg nameIdx
                case 0x62: return 3;  // SET_FIELD objReg nameIdx valReg
                case 0x63: return 2;  // NEW_ARRAY dst capReg
                case 0x64: return 3;  // GET_ELEM dst arrReg idxReg
                case 0x65: return 3;  // SET_ELEM arrReg idxReg valReg
                case 0x66: return 2;  // LEN dst objReg
                case 0x70: return 1;  // PRINT src
                case 0x71: return 1;  // INPUT dst
                case 0x72: return 0;  // HALT
                case 0x80: return 3;  // CONCAT dst a b
                case 0x81: return 3;  // INDEX dst objReg idxReg
                case 0x90: return 3;  // HAS dst mapReg keyReg
                case 0x91: return 3;  // MAP_DELETE dst mapReg keyReg
                case 0x92: return 2;  // MAKE_TYPE dst typeNameIdx
                case 0x93: return 4;  // METHOD_CALL dst recvReg nameIdx argc
                // Go 风格特性 (0xA0+)
                case 0xA0: return 1;  // PANIC src
                case 0xA1: return 0;  // RECOVER
                case 0xA2: return 1;  // DEFER_PUSH src
                case 0xA3: return 0;  // DEFER_POP
                case 0xA4: return 2;  // GO fnIdx argc
                case 0xA5: return 2;  // CHAN_MAKE dst size
                case 0xA6: return 2;  // CHAN_SEND chReg valReg
                case 0xA7: return 2;  // CHAN_RECV dst chReg
                case 0xA8: return 1;  // CHAN_CLOSE chReg
                case 0xA9: return 0;  // SELECT
                case 0xAA: return 1;  // MULTI_RETURN src
                case 0xAB: return 2;  // LOAD_MULTI_RETURN dst idx
                case 0xAC: return 2;  // STRUCT_NEW dst fieldCount
                case 0xAD: return 3;  // STRUCT_GET dst objReg nameIdx
                case 0xAE: return 3;  // STRUCT_SET objReg nameIdx valReg
                case 0xAF: return 2;  // PTR_ADDR dst srcSlot
                case 0xB0: return 2;  // PTR_DEREF dst srcReg
                case 0xB1: return 3;  // APPEND dst srcArr elemReg
                case 0xB2: return 3;  // SLICE_MAKE dst srcArr lenReg capReg
                case 0xB3: return 4;  // SLICE_EXPR dst srcArr low high
                case 0xB4: return 2;  // STRING_TO_INT dst src
                case 0xB5: return 2;  // STRING_TO_FLOAT dst src
                case 0xB6: return 2;  // INT_TO_STRING dst src
                case 0xB7: return 2;  // FLOAT_TO_STRING dst src
                case 0xB8: return 2;  // INT_TO_FLOAT dst src
                case 0xB9: return 2;  // FLOAT_TO_INT dst src
                case 0xBA: return 2;  // RANGE_PREP dst src
                case 0xBB: return 4;  // RANGE_NEXT dst iterReg jump(2)
                case 0xBC: return 5;  // RANGE_NEXT_KV dstKey dstVal iterReg jump(2)
                case 0xBD: return 3;  // CLOSURE dst fnIdx uvCount [uvRegs...]
                case 0xBE: return 2;  // LOAD_UPVALUE dst uvIdx
                case 0xBF: return 2;  // STORE_UPVALUE uvIdx src
                case 0xC0: return 3;  // CALL_CLOSURE dst closureReg argc
                // ↓ 0xC1 起是原来整段缺失的。缺这一段不是「显示成 ??」那么
                // 温和：opsz 落到 default 返回 0，反汇编器就会把 0xC1 当成
                // 零操作数指令，于是**后面每一条**指令的边界都错一位，整段
                // 之后全是垃圾 —— 任何用到 socket / task 的程序 --disassemble
                // 都是坏的。下面的操作数个数逐条对照 Compiler.hpp 的 emit
                // 调用数出来的，不是按注释抄的（close 只有 1 个操作数，
                // 因为它无返回值）。改 opcode 时两边必须同步。
                case 0xC1: return 3;  // SOCK_LISTEN dst host port
                case 0xC2: return 3;  // SOCK_DIAL   dst host port
                case 0xC3: return 2;  // SOCK_ACCEPT dst sock
                case 0xC4: return 2;  // SOCK_READ   dst sock
                case 0xC5: return 3;  // SOCK_WRITE  dst sock data
                case 0xC6: return 1;  // SOCK_CLOSE  sock（无返回值，不发 dst）
                case 0xC7: return 2;  // SOCK_PORT   dst sock
                case 0xC8: return 3;  // TASK_SPAWN  dst fnIdx argc（当前无 emit 点）
                case 0xC9: return 0;  // TASK_YIELD
                case 0xCA: return 1;  // TASK_COUNT  dst
                case 0xCB: return 2;  // TASK_JOIN   dst task（当前无 emit 点）
                case 0xCC: return 3;  // NATIVE1 dst arg0 nameIdx
                case 0xCD: return 4;  // NATIVE2 dst arg0 arg1 nameIdx
                default: return 0;
            }
        };

        auto opInfo = [](uint8_t op) -> const char* {
            switch (op) {
                case 0x00: return "NOP";
                case 0x10: return "LOAD_CONST";
                case 0x11: return "LOAD_GLOBAL";
                case 0x12: return "STORE_GLOBAL";
                case 0x13: return "LOAD_LOCAL";
                case 0x14: return "STORE_LOCAL";
                case 0x15: return "MOVE";
                case 0x20: return "ADD_INT";
                case 0x21: return "SUB_INT";
                case 0x22: return "MUL_INT";
                case 0x23: return "DIV_INT";
                case 0x24: return "MOD_INT";
                case 0x25: return "NEG_INT";
                case 0x26: return "ADD_FLOAT";
                case 0x27: return "SUB_FLOAT";
                case 0x28: return "MUL_FLOAT";
                case 0x29: return "DIV_FLOAT";
                case 0x2A: return "NEG_FLOAT";
                case 0x30: return "EQ";
                case 0x31: return "NE";
                case 0x32: return "LT";
                case 0x33: return "LE";
                case 0x34: return "GT";
                case 0x35: return "GE";
                case 0x36: return "AND";
                case 0x37: return "OR";
                case 0x38: return "NOT";
                case 0x40: return "JUMP";
                case 0x41: return "JUMP_IF_TRUE";
                case 0x42: return "JUMP_IF_FALSE";
                case 0x43: return "LOOP";
                case 0x50: return "CALL";
                case 0x54: return "CALL_VALUE";
                case 0x51: return "RETURN";
                case 0x52: return "PUSH";
                case 0x53: return "POP";
                case 0x60: return "NEW_OBJECT";
                case 0x61: return "GET_FIELD";
                case 0x62: return "SET_FIELD";
                case 0x63: return "NEW_ARRAY";
                case 0x64: return "GET_ELEM";
                case 0x65: return "SET_ELEM";
                case 0x66: return "LEN";
                case 0x70: return "PRINT";
                case 0x71: return "INPUT";
                case 0x72: return "HALT";
                case 0x73: return "PRINT_ARG";
                case 0x80: return "CONCAT";
                case 0x81: return "INDEX";
                case 0x90: return "HAS";
                case 0x91: return "MAP_DELETE";
                case 0x92: return "MAKE_TYPE";
                case 0x93: return "METHOD_CALL";
                case 0xA0: return "PANIC";
                case 0xA1: return "RECOVER";
                case 0xA2: return "DEFER_PUSH";
                case 0xA3: return "DEFER_POP";
                case 0xA4: return "GO";
                case 0xA5: return "CHAN_MAKE";
                case 0xA6: return "CHAN_SEND";
                case 0xA7: return "CHAN_RECV";
                case 0xA8: return "CHAN_CLOSE";
                case 0xA9: return "SELECT";
                case 0xAA: return "MULTI_RETURN";
                case 0xAB: return "LOAD_MULTI_RETURN";
                case 0xAC: return "STRUCT_NEW";
                case 0xAD: return "STRUCT_GET";
                case 0xAE: return "STRUCT_SET";
                case 0xAF: return "PTR_ADDR";
                case 0xB0: return "PTR_DEREF";
                case 0xB1: return "APPEND";
                case 0xB2: return "SLICE_MAKE";
                case 0xB3: return "SLICE_EXPR";
                case 0xB4: return "STRING_TO_INT";
                case 0xB5: return "STRING_TO_FLOAT";
                case 0xB6: return "INT_TO_STRING";
                case 0xB7: return "FLOAT_TO_STRING";
                case 0xB8: return "INT_TO_FLOAT";
                case 0xB9: return "FLOAT_TO_INT";
                case 0xBA: return "RANGE_PREP";
                case 0xBB: return "RANGE_NEXT";
                case 0xBC: return "RANGE_NEXT_KV";
                case 0xBD: return "CLOSURE";
                case 0xBE: return "LOAD_UPVALUE";
                case 0xBF: return "STORE_UPVALUE";
                case 0xC0: return "CALL_CLOSURE";
                case 0xC1: return "SOCK_LISTEN";
                case 0xC2: return "SOCK_DIAL";
                case 0xC3: return "SOCK_ACCEPT";
                case 0xC4: return "SOCK_READ";
                case 0xC5: return "SOCK_WRITE";
                case 0xC6: return "SOCK_CLOSE";
                case 0xC7: return "SOCK_PORT";
                case 0xC8: return "TASK_SPAWN";
                case 0xC9: return "TASK_YIELD";
                case 0xCA: return "TASK_COUNT";
                case 0xCB: return "TASK_JOIN";
                case 0xCC: return "NATIVE1";
                case 0xCD: return "NATIVE2";
                default: return "??";
            }
        };

        out << "=== Disassembly ===" << std::endl;
        for (const auto& f : functions) {
            out << "fn " << f.name << " entry=" << (int)f.entry
                << " arity=" << (int)f.arity << " nlocals=" << (int)f.nlocals
                << " upvalues=" << (int)f.upvalueCount << std::endl;
        }
        out << "--- bytecode ---" << std::endl;
        size_t i = 0;
        while (i < bytecode.size()) {
            uint8_t op = bytecode[i];
            int n = opsz(op);
            out << "  " << i << ": " << opInfo(op);
            for (int k = 0; k < n && i + 1 + k < bytecode.size(); ++k) {
                out << " " << (int)bytecode[i + 1 + k];
            }
            if (op == 0xBD && i + 3 < bytecode.size()) {
                uint8_t uvCountByte = bytecode[i + 3];
                for (int k = 0; k < uvCountByte && i + 4 + k < bytecode.size(); ++k) {
                    out << " uv" << k << "=r" << (int)bytecode[i + 4 + k];
                }
                n += uvCountByte; // 包含 upvalue 寄存器
            }
            out << std::endl;
            i += 1 + n;
        }
    }
};

#endif
