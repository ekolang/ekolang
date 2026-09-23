#ifndef IR_HPP
#define IR_HPP

#include <string>
#include <vector>
#include <cstdint>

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

// 单条 IR 指令（三地址码，见 4.1）
struct IRInstruction {
    IROpcode op = IROpcode::NOP;
    IRType type = IRType::UNKNOWN;  // 结果类型标注（4.3）
    std::int32_t dest = -1;              // 目标寄存器，-1 表示无
    std::int32_t a = -1;                 // 源操作数寄存器，-1 表示无
    std::int32_t b = -1;
    std::int32_t c = -1;
    std::int32_t aux = -1;               // 辅助：常量索引 / 标签索引 / 参数个数
    std::string name;               // 全局名 / 字段名
    int line = 0;                   // 源位置（调试）
    int column = 0;
};

// IR 模块：指令序列 + 常量池 + 全局名表 + 标签表（见 4.1）
class IRModule {
public:
    std::vector<IRInstruction> instructions;
    std::vector<IRConstant> constants;
    std::vector<std::string> globalNames;   // 全局名索引 -> 名字
    std::vector<std::string> labels;        // 标签索引 -> 名字（调试用）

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
};

#endif
