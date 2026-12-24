#ifndef IR_HPP
#define IR_HPP

#include <string>
#include <vector>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>

// ---------------------------------------------------------------------------
// 语义层中间表示（IR）
//
// 设计目标（见 docs/tech/04-ir.md）：
//   4.1 指令集：三地址码 / SSA 风格，寄存器 + 标签，与字节码 Opcode 解耦
//   4.2 AST→IR lowering：作用域扁平化、临时寄存器命名
//   4.3 类型标注：每条指令携带结果类型，后端据此选择 INT/FLOAT 变体
//   4.4 IR 校验 pass：寄存器使用合法、类型闭合
//
// 命名约定：目录/文件小写 snake_case（.hpp），类 PascalCase，
//           指令枚举 IROpcode（与字节码 Opcode 区分）。
// ---------------------------------------------------------------------------

// 语义类型标注（4.3）：后端据此选择 INT / FLOAT 等字节码变体
enum class IRType : std::uint8_t {
    UNKNOWN = 0,   // 尚未推断
    NIL,
    BOOL,
    INT,
    FLOAT,
    STRING,
    OBJECT,        // 对象 / 数组 / 表
};

// 语义层指令码（与字节码 Opcode 解耦，见 4.1）
enum class IROpcode : std::uint8_t {
    NOP = 0,

    // ---- 常量与变量 ----
    LOAD_CONST,     // dest = const[aux]
    LOAD_GLOBAL,    // dest = global[name]
    STORE_GLOBAL,   // global[name] = a
    LOAD_LOCAL,     // dest = local[a]
    STORE_LOCAL,    // local[a] = b
    MOVE,           // dest = a

    // ---- 算术（类型标注决定 INT/FLOAT 变体，见 4.3）----
    ADD,            // dest = a + b
    SUB,            // dest = a - b
    MUL,            // dest = a * b
    DIV,            // dest = a / b
    MOD,            // dest = a % b
    NEG,            // dest = -a

    // ---- 比较 ----
    EQ,             // dest = (a == b)
    NE,             // dest = (a != b)
    LT,             // dest = (a < b)
    LE,             // dest = (a <= b)
    GT,             // dest = (a > b)
    GE,             // dest = (a >= b)

    // ---- 逻辑 ----
    AND,            // dest = a && b
    OR,             // dest = a || b
    NOT,            // dest = !a

    // ---- 控制流（标签寻址，见 4.2）----
    JUMP,           // goto label[aux]
    JUMP_IF_TRUE,   // if a goto label[aux]
    JUMP_IF_FALSE,  // if !a goto label[aux]
    LOOP,           // 回边：goto label[aux]（循环专用）

    // ---- 异常控制流（try/catch，见 4.2）----
    TRY_BEGIN,      // 进入受保护区域：aux = catch 块入口标签（LABEL_IDX）；
                    // 其后到配对 TRY_END 之间抛出的异常跳转到该标签
    TRY_END,        // 离开受保护区域：注销 TRY_BEGIN 注册的异常处理器

    // ---- 调用 ----
    CALL,           // dest = call name(aux 个参数，参数在 a..)
    RETURN,         // return a
    PUSH,           // 压栈 a
    POP,            // 弹栈到 dest

    // ---- 对象 / 容器 ----
    NEW_OBJECT,     // dest = new object
    GET_FIELD,      // dest = a.field[name]
    SET_FIELD,      // a.field[name] = b
    NEW_ARRAY,      // dest = new array[aux]
    GET_ELEM,       // dest = a[b]
    SET_ELEM,       // a[b] = c
    LEN,            // dest = len(a)

    // ---- I/O ----
    PRINT,          // print a
    INPUT,          // dest = input()
    HALT,           // 停机

    // ---- 字符串 ----
    CONCAT,         // dest = a + b（字符串拼接）
    INDEX,          // dest = a[b]（字符串下标）
};

// 常量池条目（语义层，与 Value 解耦）
struct IRConstant {
    IRType type = IRType::UNKNOWN;
    double number = 0;      // INT / FLOAT
    bool boolean = false;   // BOOL
    std::string text;       // STRING / 全局名 / 字段名
};

// aux 字段语义分类（消除多义性，见 T14）
// 不同指令中 aux 含义不同，用 auxKind 显式标注，避免解码时猜测
enum class IRAuxKind : std::uint8_t {
    NONE = 0,       // 未使用（aux 无意义）
    CONST_IDX,      // 常量池索引（LOAD_CONST）
    LABEL_IDX,      // 标签索引（JUMP / JUMP_IF_TRUE / JUMP_IF_FALSE / LOOP / NOP）
    ARG_COUNT,      // 参数个数（CALL）
    ELEM_COUNT,     // 元素个数（NEW_ARRAY）
};

// 单条 IR 指令（三地址码，见 4.1）
struct IRInstruction {
    IROpcode op = IROpcode::NOP;
    IRType type = IRType::UNKNOWN;  // 结果类型标注（4.3）
    std::int32_t dest = -1;              // 目标寄存器，-1 表示无
    std::int32_t a = -1;                 // 源操作数寄存器，-1 表示无
    std::int32_t b = -1;
    std::int32_t c = -1;
    // aux 字段含义由 auxKind 决定，各指令语义如下：
    //   LOAD_CONST  : aux = 常量池索引（CONST_IDX）
    //   JUMP / JUMP_IF_TRUE / JUMP_IF_FALSE / LOOP : aux = 标签索引（LABEL_IDX）
    //   TRY_BEGIN : aux = catch 块入口标签索引（LABEL_IDX）
    //   NOP         : aux = 标签索引，作为标签锚点（LABEL_IDX）
    //   CALL        : aux = 参数个数（ARG_COUNT）
    //   NEW_ARRAY   : aux = 元素个数（ELEM_COUNT）
    //   其余指令    : aux 未使用（NONE）
    std::int32_t aux = -1;               // 辅助值（含义见 auxKind）
    IRAuxKind auxKind = IRAuxKind::NONE; // aux 的语义分类
    std::string name;               // 全局名 / 字段名
    int line = 0;                   // 源位置（调试）
    int column = 0;
};

// 函数实体（T09）：每个函数拥有独立的指令流 / 常量池 / 标签表，
// 局部变量通过 LOAD_LOCAL / STORE_LOCAL 访问，不再扁平化为全局。
class IRFunction {
public:
    std::string name;
    std::vector<std::string> params;            // 形参名（对应局部槽位 0..n-1）
    std::vector<IRInstruction> instructions;    // 函数独立指令流
    std::vector<IRConstant> constants;         // 函数级常量池
    std::vector<std::string> labels;           // 函数级标签

    const IRInstruction& at(size_t i) const { return instructions[i]; }
    size_t size() const { return instructions.size(); }

    // 将标签索引解析为指令下标（与 IRModule::resolveLabels 逻辑一致）
    std::vector<std::int32_t> resolveLabels() const {
        std::vector<std::int32_t> pos(labels.size(), -1);
        for (size_t i = 0; i < instructions.size(); i++) {
            const IRInstruction& ins = instructions[i];
            if (ins.op == IROpcode::NOP && ins.aux >= 0 &&
                ins.aux < (std::int32_t)labels.size())
                pos[ins.aux] = static_cast<std::int32_t>(i);
            else if (ins.op == IROpcode::JUMP || ins.op == IROpcode::JUMP_IF_TRUE ||
                     ins.op == IROpcode::JUMP_IF_FALSE || ins.op == IROpcode::LOOP) {
                if (ins.aux >= 0 && ins.aux < (std::int32_t)labels.size())
                    pos[ins.aux] = static_cast<std::int32_t>(i);
            }
        }
        return pos;
    }
};

// IR 模块：指令序列 + 常量池 + 全局名表 + 标签表（见 4.1）
class IRModule {
public:
    std::vector<IRInstruction> instructions;
    std::vector<IRConstant> constants;
    std::vector<std::string> globalNames;   // 全局名索引 -> 名字
    std::vector<std::string> labels;        // 标签索引 -> 名字（调试用）
    std::vector<IRFunction> functions;      // 函数表（T09）：每个函数独立指令流

    // 4.4 校验结果
    bool valid = true;
    std::vector<std::string> errors;

    // 便捷访问
    const IRInstruction& at(size_t i) const { return instructions[i]; }
    size_t size() const { return instructions.size(); }

    // 已分配寄存器上界（校验用）：遍历所有指令取最大寄存器号 +1
    int nextRegHint() const {
        int maxReg = -1;
        for (const auto& ins : instructions) {
            maxReg = std::max(maxReg, ins.dest);
            maxReg = std::max(maxReg, ins.a);
            maxReg = std::max(maxReg, ins.b);
            maxReg = std::max(maxReg, ins.c);
        }
        return maxReg + 1;
    }

    // 将标签索引解析为指令下标（4.2 控制流）
    // 两种锚点：① JUMP 类指令的 aux 指向标签；② NOP 的 aux 标记该标签的落点。
    // 返回 label -> 落点指令下标；未放置的标签返回 -1。
    std::vector<std::int32_t> resolveLabels() const {
        std::vector<std::int32_t> pos(labels.size(), -1);
        for (size_t i = 0; i < instructions.size(); i++) {
            const IRInstruction& ins = instructions[i];
            if (ins.op == IROpcode::NOP && ins.aux >= 0 &&
                ins.aux < (std::int32_t)labels.size())
                pos[ins.aux] = static_cast<std::int32_t>(i);
            else if (ins.op == IROpcode::JUMP || ins.op == IROpcode::JUMP_IF_TRUE ||
                     ins.op == IROpcode::JUMP_IF_FALSE || ins.op == IROpcode::LOOP) {
                if (ins.aux >= 0 && ins.aux < (std::int32_t)labels.size())
                    pos[ins.aux] = static_cast<std::int32_t>(i);
            }
        }
        return pos;
    }

    // 人类可读 dump（AI 友好，见 4.1）
    std::string dump() const {
        std::string out;
        for (size_t i = 0; i < instructions.size(); i++) {
            const IRInstruction& ins = instructions[i];
            out += std::string("  ") + std::to_string(i) + ": " + std::string(opName(ins.op));
            if (ins.type != IRType::UNKNOWN)
                out += std::string(" [") + typeName(ins.type) + "]";
            if (ins.dest >= 0) out += " r" + std::to_string(ins.dest);
            if (ins.a >= 0) out += " r" + std::to_string(ins.a);
            if (ins.b >= 0) out += " r" + std::to_string(ins.b);
            if (ins.c >= 0) out += " r" + std::to_string(ins.c);
            if (ins.aux >= 0) out += " #" + std::to_string(ins.aux);
            if (ins.auxKind != IRAuxKind::NONE)
                out += std::string(" <") + auxKindName(ins.auxKind) + ">";
            if (!ins.name.empty()) out += " '" + ins.name + "'";
            out += "\n";
        }
        return out;
    }

    static const char* opName(IROpcode op) {
        switch (op) {
            case IROpcode::NOP: return "NOP";
            case IROpcode::LOAD_CONST: return "LOAD_CONST";
            case IROpcode::LOAD_GLOBAL: return "LOAD_GLOBAL";
            case IROpcode::STORE_GLOBAL: return "STORE_GLOBAL";
            case IROpcode::LOAD_LOCAL: return "LOAD_LOCAL";
            case IROpcode::STORE_LOCAL: return "STORE_LOCAL";
            case IROpcode::MOVE: return "MOVE";
            case IROpcode::ADD: return "ADD";
            case IROpcode::SUB: return "SUB";
            case IROpcode::MUL: return "MUL";
            case IROpcode::DIV: return "DIV";
            case IROpcode::MOD: return "MOD";
            case IROpcode::NEG: return "NEG";
            case IROpcode::EQ: return "EQ";
            case IROpcode::NE: return "NE";
            case IROpcode::LT: return "LT";
            case IROpcode::LE: return "LE";
            case IROpcode::GT: return "GT";
            case IROpcode::GE: return "GE";
            case IROpcode::AND: return "AND";
            case IROpcode::OR: return "OR";
            case IROpcode::NOT: return "NOT";
            case IROpcode::JUMP: return "JUMP";
            case IROpcode::JUMP_IF_TRUE: return "JUMP_IF_TRUE";
            case IROpcode::JUMP_IF_FALSE: return "JUMP_IF_FALSE";
            case IROpcode::LOOP: return "LOOP";
            case IROpcode::TRY_BEGIN: return "TRY_BEGIN";
            case IROpcode::TRY_END: return "TRY_END";
            case IROpcode::CALL: return "CALL";
            case IROpcode::RETURN: return "RETURN";
            case IROpcode::PUSH: return "PUSH";
            case IROpcode::POP: return "POP";
            case IROpcode::NEW_OBJECT: return "NEW_OBJECT";
            case IROpcode::GET_FIELD: return "GET_FIELD";
            case IROpcode::SET_FIELD: return "SET_FIELD";
            case IROpcode::NEW_ARRAY: return "NEW_ARRAY";
            case IROpcode::GET_ELEM: return "GET_ELEM";
            case IROpcode::SET_ELEM: return "SET_ELEM";
            case IROpcode::LEN: return "LEN";
            case IROpcode::PRINT: return "PRINT";
            case IROpcode::INPUT: return "INPUT";
            case IROpcode::HALT: return "HALT";
            case IROpcode::CONCAT: return "CONCAT";
            case IROpcode::INDEX: return "INDEX";
        }
        return "?";
    }

    static const char* typeName(IRType t) {
        switch (t) {
            case IRType::UNKNOWN: return "unknown";
            case IRType::NIL: return "nil";
            case IRType::BOOL: return "bool";
            case IRType::INT: return "int";
            case IRType::FLOAT: return "float";
            case IRType::STRING: return "string";
            case IRType::OBJECT: return "object";
        }
        return "?";
    }

    static const char* auxKindName(IRAuxKind k) {
        switch (k) {
            case IRAuxKind::NONE: return "none";
            case IRAuxKind::CONST_IDX: return "const";
            case IRAuxKind::LABEL_IDX: return "label";
            case IRAuxKind::ARG_COUNT: return "argc";
            case IRAuxKind::ELEM_COUNT: return "elems";
        }
        return "?";
    }
};

// ---------------------------------------------------------------------------
// 优化 Pass（T12）
//
// 在 IR 层面实现基本的优化 pass，包括：
//   - 常量折叠：将常量操作数的运算在编译期求值
//   - 死代码消除：移除结果不被使用且无副作用的指令
//   - 公共子表达式消除：识别并合并相同的表达式计算
//
// Pass 管理器支持 pass 顺序配置和启用/禁用。
// ---------------------------------------------------------------------------

// ---- Pass 基类 ----
class IRPass {
public:
    virtual ~IRPass() = default;
    virtual const char* name() const = 0;
    // 返回 true 表示模块被修改
    virtual bool run(IRModule& module) = 0;
};

// ---- 常量折叠 pass ----
// 将两个常量操作数的算术/比较/逻辑运算在编译期求值，替换为 LOAD_CONST。
// 迭代到不动点，因为一次折叠可能暴露新的折叠机会。
class ConstantFoldingPass : public IRPass {
public:
    const char* name() const override { return "ConstantFolding"; }
    bool run(IRModule& module) override;
};

// ---- 死代码消除 pass ----
// 移除结果从不被使用且无副作用的指令。
// 有副作用的指令（CALL、PRINT、STORE 等）不会被删除。
class DeadCodeEliminationPass : public IRPass {
public:
    const char* name() const override { return "DeadCodeElimination"; }
    bool run(IRModule& module) override;
};

// ---- 公共子表达式消除 pass ----
// 识别计算相同表达式的指令，用 MOVE 指令复用第一次计算的结果。
// 只处理无副作用的纯计算指令。
class CommonSubexpressionEliminationPass : public IRPass {
public:
    const char* name() const override { return "CSE"; }
    bool run(IRModule& module) override;
};

// ---- Pass 管理器 ----
// 管理 pass 的注册、启用/禁用和执行顺序。
class PassManager {
public:
    void addPass(std::unique_ptr<IRPass> pass);
    void setEnabled(const std::string& name, bool enabled);
    void run(IRModule& module);

private:
    std::vector<std::unique_ptr<IRPass>> passes_;
    std::unordered_map<std::string, bool> enabled_;
};

// ---------------------------------------------------------------------------
// 常量折叠实现
// ---------------------------------------------------------------------------

inline bool ConstantFoldingPass::run(IRModule& module) {
    bool changed = false;
    bool localChanged;

    // 迭代到不动点
    do {
        localChanged = false;
        // 建立寄存器 -> 常量索引的映射
        std::unordered_map<std::int32_t, std::int32_t> constRegs;

        for (const auto& ins : module.instructions) {
            if (ins.op == IROpcode::LOAD_CONST && ins.dest >= 0 && ins.aux >= 0) {
                constRegs[ins.dest] = ins.aux;
            }
        }

        // 尝试折叠每条算术/比较/逻辑指令
        for (size_t i = 0; i < module.instructions.size(); ++i) {
            auto& ins = module.instructions[i];

            // 只处理单目或双目运算
            bool isUnary = (ins.op == IROpcode::NEG || ins.op == IROpcode::NOT);
            bool isBinary = (ins.op == IROpcode::ADD || ins.op == IROpcode::SUB ||
                             ins.op == IROpcode::MUL || ins.op == IROpcode::DIV ||
                             ins.op == IROpcode::MOD || ins.op == IROpcode::EQ ||
                             ins.op == IROpcode::NE || ins.op == IROpcode::LT ||
                             ins.op == IROpcode::LE || ins.op == IROpcode::GT ||
                             ins.op == IROpcode::GE || ins.op == IROpcode::AND ||
                             ins.op == IROpcode::OR || ins.op == IROpcode::CONCAT);

            if (!isUnary && !isBinary) continue;
            if (ins.dest < 0) continue;

            if (isUnary) {
                auto it = constRegs.find(ins.a);
                if (it == constRegs.end()) continue;

                const IRConstant& c = module.constants[it->second];
                IRConstant result;
                bool canFold = false;

                if (ins.op == IROpcode::NEG) {
                    if (c.type == IRType::INT) {
                        result.type = IRType::INT;
                        result.number = -c.number;
                        canFold = true;
                    } else if (c.type == IRType::FLOAT) {
                        result.type = IRType::FLOAT;
                        result.number = -c.number;
                        canFold = true;
                    }
                } else if (ins.op == IROpcode::NOT) {
                    if (c.type == IRType::BOOL) {
                        result.type = IRType::BOOL;
                        result.boolean = !c.boolean;
                        canFold = true;
                    }
                }

                if (!canFold) continue;

                // 替换为 LOAD_CONST
                ins.op = IROpcode::LOAD_CONST;
                ins.type = result.type;
                ins.a = -1;
                ins.b = -1;
                ins.aux = static_cast<std::int32_t>(module.constants.size());
                ins.auxKind = IRAuxKind::CONST_IDX;
                module.constants.push_back(result);
                constRegs[ins.dest] = ins.aux;
                localChanged = true;

            } else { // binary
                auto itA = constRegs.find(ins.a);
                auto itB = constRegs.find(ins.b);
                if (itA == constRegs.end() || itB == constRegs.end()) continue;

                const IRConstant& ca = module.constants[itA->second];
                const IRConstant& cb = module.constants[itB->second];
                IRConstant result;
                bool canFold = false;

                // 算术运算
                if (ins.op == IROpcode::ADD || ins.op == IROpcode::SUB ||
                    ins.op == IROpcode::MUL || ins.op == IROpcode::DIV ||
                    ins.op == IROpcode::MOD) {
                    if (ca.type == IRType::INT && cb.type == IRType::INT) {
                        // 整数运算
                        std::int64_t av = static_cast<std::int64_t>(ca.number);
                        std::int64_t bv = static_cast<std::int64_t>(cb.number);
                        result.type = IRType::INT;
                        switch (ins.op) {
                            case IROpcode::ADD: result.number = static_cast<double>(av + bv); canFold = true; break;
                            case IROpcode::SUB: result.number = static_cast<double>(av - bv); canFold = true; break;
                            case IROpcode::MUL: result.number = static_cast<double>(av * bv); canFold = true; break;
                            case IROpcode::DIV:
                                if (bv == 0) continue;
                                result.number = static_cast<double>(av / bv); canFold = true; break;
                            case IROpcode::MOD:
                                if (bv == 0) continue;
                                result.number = static_cast<double>(av % bv); canFold = true; break;
                            default: break;
                        }
                    } else if ((ca.type == IRType::INT || ca.type == IRType::FLOAT) &&
                               (cb.type == IRType::INT || cb.type == IRType::FLOAT)) {
                        // 浮点运算
                        double av = ca.number;
                        double bv = cb.number;
                        result.type = IRType::FLOAT;
                        switch (ins.op) {
                            case IROpcode::ADD: result.number = av + bv; canFold = true; break;
                            case IROpcode::SUB: result.number = av - bv; canFold = true; break;
                            case IROpcode::MUL: result.number = av * bv; canFold = true; break;
                            case IROpcode::DIV:
                                if (bv == 0.0) continue;
                                result.number = av / bv; canFold = true; break;
                            case IROpcode::MOD: continue; // 浮点不支持取模
                            default: break;
                        }
                    }
                }
                // 比较运算
                else if (ins.op == IROpcode::EQ || ins.op == IROpcode::NE ||
                         ins.op == IROpcode::LT || ins.op == IROpcode::LE ||
                         ins.op == IROpcode::GT || ins.op == IROpcode::GE) {
                    if (ca.type == cb.type) {
                        result.type = IRType::BOOL;
                        if (ca.type == IRType::INT || ca.type == IRType::FLOAT) {
                            double av = ca.number;
                            double bv = cb.number;
                            switch (ins.op) {
                                case IROpcode::EQ: result.boolean = (av == bv); canFold = true; break;
                                case IROpcode::NE: result.boolean = (av != bv); canFold = true; break;
                                case IROpcode::LT: result.boolean = (av < bv); canFold = true; break;
                                case IROpcode::LE: result.boolean = (av <= bv); canFold = true; break;
                                case IROpcode::GT: result.boolean = (av > bv); canFold = true; break;
                                case IROpcode::GE: result.boolean = (av >= bv); canFold = true; break;
                                default: break;
                            }
                        } else if (ca.type == IRType::STRING) {
                            const std::string& av = ca.text;
                            const std::string& bv = cb.text;
                            switch (ins.op) {
                                case IROpcode::EQ: result.boolean = (av == bv); canFold = true; break;
                                case IROpcode::NE: result.boolean = (av != bv); canFold = true; break;
                                default: break; // 字符串不支持 < > <= >=
                            }
                        }
                    }
                }
                // 逻辑运算
                else if (ins.op == IROpcode::AND || ins.op == IROpcode::OR) {
                    if (ca.type == IRType::BOOL && cb.type == IRType::BOOL) {
                        result.type = IRType::BOOL;
                        if (ins.op == IROpcode::AND) {
                            result.boolean = ca.boolean && cb.boolean;
                        } else {
                            result.boolean = ca.boolean || cb.boolean;
                        }
                        canFold = true;
                    }
                }
                // 字符串拼接
                else if (ins.op == IROpcode::CONCAT) {
                    if (ca.type == IRType::STRING && cb.type == IRType::STRING) {
                        result.type = IRType::STRING;
                        result.text = ca.text + cb.text;
                        canFold = true;
                    }
                }

                if (!canFold) continue;

                // 替换为 LOAD_CONST
                ins.op = IROpcode::LOAD_CONST;
                ins.type = result.type;
                ins.a = -1;
                ins.b = -1;
                ins.aux = static_cast<std::int32_t>(module.constants.size());
                ins.auxKind = IRAuxKind::CONST_IDX;
                module.constants.push_back(result);
                constRegs[ins.dest] = ins.aux;
                localChanged = true;
            }
        }

        changed = changed || localChanged;
    } while (localChanged);

    return changed;
}

// ---------------------------------------------------------------------------
// 死代码消除实现
// ---------------------------------------------------------------------------

inline bool DeadCodeEliminationPass::run(IRModule& module) {
    bool changed = false;

    // 判断指令是否有副作用（不能删除）
    auto hasSideEffect = [](IROpcode op) {
        switch (op) {
            case IROpcode::CALL:
            case IROpcode::PRINT:
            case IROpcode::STORE_GLOBAL:
            case IROpcode::STORE_LOCAL:
            case IROpcode::SET_FIELD:
            case IROpcode::SET_ELEM:
            case IROpcode::INPUT:
            case IROpcode::PUSH:
            case IROpcode::HALT:
            case IROpcode::RETURN:
            case IROpcode::NEW_OBJECT:
            case IROpcode::NEW_ARRAY:
                return true;
            default:
                return false;
        }
    };

    // 判断指令是否是控制流（总是活跃的）
    auto isControlFlow = [](IROpcode op) {
        return op == IROpcode::JUMP || op == IROpcode::JUMP_IF_TRUE ||
               op == IROpcode::JUMP_IF_FALSE || op == IROpcode::LOOP ||
               op == IROpcode::NOP;
    };

    bool localChanged;
    do {
        localChanged = false;
        std::unordered_set<std::int32_t> liveRegs;

        // 从后往前扫描，标记活跃寄存器
        for (int i = static_cast<int>(module.instructions.size()) - 1; i >= 0; --i) {
            const auto& ins = module.instructions[i];

            // 如果有副作用或是控制流指令，则该指令的源操作数都是活跃的
            bool isLive = hasSideEffect(ins.op) || isControlFlow(ins.op);
            if (ins.dest >= 0 && liveRegs.count(ins.dest)) {
                isLive = true;
            }

            if (isLive) {
                // 标记源操作数为活跃
                if (ins.a >= 0) liveRegs.insert(ins.a);
                if (ins.b >= 0) liveRegs.insert(ins.b);
                if (ins.c >= 0) liveRegs.insert(ins.c);
            }
        }

        // 删除死代码
        std::vector<IRInstruction> newInstructions;
        for (const auto& ins : module.instructions) {
            bool isLive = hasSideEffect(ins.op) || isControlFlow(ins.op) ||
                         (ins.dest >= 0 && liveRegs.count(ins.dest));

            if (isLive) {
                newInstructions.push_back(ins);
            } else {
                localChanged = true;
            }
        }

        if (localChanged) {
            module.instructions = std::move(newInstructions);
            changed = true;
        }
    } while (localChanged);

    return changed;
}

// ---------------------------------------------------------------------------
// 公共子表达式消除实现
// ---------------------------------------------------------------------------

inline bool CommonSubexpressionEliminationPass::run(IRModule& module) {
    bool changed = false;

    // 判断指令是否可 CSE（无副作用的纯计算）
    auto isCSEable = [](IROpcode op) {
        switch (op) {
            case IROpcode::ADD:
            case IROpcode::SUB:
            case IROpcode::MUL:
            case IROpcode::DIV:
            case IROpcode::MOD:
            case IROpcode::NEG:
            case IROpcode::EQ:
            case IROpcode::NE:
            case IROpcode::LT:
            case IROpcode::LE:
            case IROpcode::GT:
            case IROpcode::GE:
            case IROpcode::AND:
            case IROpcode::OR:
            case IROpcode::NOT:
            case IROpcode::CONCAT:
                return true;
            default:
                return false;
        }
    };

    // 表达式签名
    struct ExprKey {
        IROpcode op;
        std::int32_t a, b;
        bool operator==(const ExprKey& o) const {
            return op == o.op && a == o.a && b == o.b;
        }
    };

    struct ExprKeyHash {
        size_t operator()(const ExprKey& k) const {
            return std::hash<int>()(static_cast<int>(k.op)) ^
                   std::hash<int>()(k.a) ^
                   std::hash<int>()(k.b);
        }
    };

    // 表达式签名 -> 结果寄存器
    std::unordered_map<ExprKey, std::int32_t, ExprKeyHash> exprMap;

    for (size_t i = 0; i < module.instructions.size(); ++i) {
        auto& ins = module.instructions[i];

        // 如果当前指令写入某个寄存器，清除所有相关的表达式签名
        // （因为该寄存器的值可能已改变，之前的表达式不再有效）
        if (ins.dest >= 0) {
            for (auto it = exprMap.begin(); it != exprMap.end();) {
                // 清除以该寄存器为操作数或结果的签名
                if (it->first.a == ins.dest || it->first.b == ins.dest || it->second == ins.dest) {
                    it = exprMap.erase(it);
                } else {
                    ++it;
                }
            }
        }

        if (!isCSEable(ins.op) || ins.dest < 0) continue;

        // 计算签名
        ExprKey key;
        key.op = ins.op;
        key.a = ins.a;
        key.b = ins.b;

        auto it = exprMap.find(key);
        if (it != exprMap.end()) {
            // 找到相同表达式，替换为 MOVE
            std::int32_t prevReg = it->second;
            ins.op = IROpcode::MOVE;
            ins.a = prevReg;
            ins.b = -1;
            ins.aux = -1;
            ins.auxKind = IRAuxKind::NONE;
            ins.name.clear();
            changed = true;
        } else {
            exprMap[key] = ins.dest;
        }
    }

    return changed;
}

// ---------------------------------------------------------------------------
// Pass 管理器实现
// ---------------------------------------------------------------------------

inline void PassManager::addPass(std::unique_ptr<IRPass> pass) {
    passes_.push_back(std::move(pass));
}

inline void PassManager::setEnabled(const std::string& name, bool enabled) {
    enabled_[name] = enabled;
}

inline void PassManager::run(IRModule& module) {
    for (auto& pass : passes_) {
        auto it = enabled_.find(pass->name());
        // 默认启用（除非显式禁用）
        bool isEnabled = (it == enabled_.end()) || it->second;
        if (isEnabled) {
            pass->run(module);
        }
    }
}

#endif
