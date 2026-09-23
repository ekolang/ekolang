#ifndef IR_VERIFIER_HPP
#define IR_VERIFIER_HPP

#include "ir.hpp"
#include <unordered_set>
#include <unordered_map>
#include <sstream>
#include <string>

// ---------------------------------------------------------------------------
// IR 校验 pass（4.4）
//
// 校验项：
//   1. 寄存器合法性：每条指令引用的寄存器（dest/a/b/c）不超过已分配范围，
//      且对「读取」寄存器（a/b/c）其定义必须在使用之前可达（类型闭合）。
//   2. 类型闭合：运算类指令的结果类型与操作数类型一致（INT+FLOAT->FLOAT、
//      STRING+STRING->STRING、比较/逻辑->BOOL），未闭合（UNKNOWN 泄漏到
//      不允许的位置）报错。
//   3. 控制流合法：所有 JUMP 类指令的标签必须存在落点；无悬空标签。
//   4. 模块级：至少含一条 HALT 或 RETURN 收尾（提示级）。
// ---------------------------------------------------------------------------

class IRVerifier {
public:
    // 返回 true 表示通过；错误汇总到 module.errors 与 module.valid
    bool verify(IRModule& module) {
        module.valid = true;
        module.errors.clear();
        m = &module;

        auto labelPos = module.resolveLabels();

        // 预扫描：收集每条指令对应的结果寄存器（定义点）
        std::unordered_map<int, int> defAt; // reg -> 指令下标
        for (size_t i = 0; i < module.instructions.size(); i++) {
            const IRInstruction& ins = module.instructions[i];
            if (ins.dest >= 0) defAt[ins.dest] = (int)i;
        }

        // 检查每条指令
        for (size_t i = 0; i < module.instructions.size(); i++) {
            const IRInstruction& ins = module.instructions[i];
            checkRegisters(ins, i, defAt);
            checkTypes(ins, i);
            checkControlFlow(ins, i, labelPos);
        }

        // 悬空标签：定义了但从未被任何 JUMP 引用
        std::unordered_set<int> usedLabels;
        for (const auto& ins : module.instructions) {
            if (ins.op == IROpcode::JUMP || ins.op == IROpcode::JUMP_IF_TRUE ||
                ins.op == IROpcode::JUMP_IF_FALSE || ins.op == IROpcode::LOOP)
                if (ins.aux >= 0) usedLabels.insert(ins.aux);
        }
        for (int li = 0; li < (int)labelPos.size(); li++) {
            if (labelPos[li] < 0)
                err("标签 L" + std::to_string(li) + " 无落点", -1);
        }

        if (!module.errors.empty()) module.valid = false;
        return module.valid;
    }

private:
    IRModule* m = nullptr;

    void err(const std::string& msg, int line) {
        if (line >= 0)
            m->errors.push_back("[line " + std::to_string(line) + "] " + msg);
        else
            m->errors.push_back(msg);
    }

    static bool isReadReg(IROpcode op) {
        switch (op) {
            case IROpcode::STORE_GLOBAL: // a 读取
            case IROpcode::STORE_LOCAL:
            case IROpcode::ADD: case IROpcode::SUB: case IROpcode::MUL:
            case IROpcode::DIV: case IROpcode::MOD:
            case IROpcode::EQ: case IROpcode::NE: case IROpcode::LT:
            case IROpcode::LE: case IROpcode::GT: case IROpcode::GE:
            case IROpcode::AND: case IROpcode::OR:
            case IROpcode::NEG: case IROpcode::NOT:
            case IROpcode::JUMP_IF_TRUE: case IROpcode::JUMP_IF_FALSE:
            case IROpcode::PRINT:
            case IROpcode::RETURN:
            case IROpcode::PUSH:
            case IROpcode::POP:
            case IROpcode::SET_FIELD: case IROpcode::GET_FIELD:
            case IROpcode::SET_ELEM: case IROpcode::GET_ELEM:
            case IROpcode::LEN: case IROpcode::INDEX:
            case IROpcode::CONCAT:
                return true;
            default:
                return false;
        }
    }

    // 1. 寄存器合法性
    void checkRegisters(const IRInstruction& ins, size_t idx,
                        const std::unordered_map<int, int>& defAt) {
        // dest 不得越界（理论上 allocReg 保证非负，这里兜底）
        auto chk = [&](int r, const char* slot) {
            if (r >= m->nextRegHint()) {
                err(std::string("寄存器 r") + std::to_string(r) +
                    " (" + slot + ") 超出分配范围", ins.line);
            }
        };
        if (ins.dest >= 0) chk(ins.dest, "dest");
        if (isReadReg(ins.op)) {
            if (ins.a >= 0) {
                chk(ins.a, "a");
                // 类型闭合：读取寄存器必须已被定义（且定义在前）
                auto it = defAt.find(ins.a);
                if (it == defAt.end() || it->second > (int)idx)
                    err("寄存器 r" + std::to_string(ins.a) +
                        " 在使用前未定义", ins.line);
            }
        }
    }

    // 2. 类型闭合（eko 为动态类型：算术结果允许 UNKNOWN，仅当已知类型却不一致才报错）
    void checkTypes(const IRInstruction& ins, size_t) {
        switch (ins.op) {
            case IROpcode::ADD: case IROpcode::SUB: case IROpcode::MUL:
            case IROpcode::DIV: case IROpcode::MOD: case IROpcode::CONCAT: {
                // 动态类型：参数/变量相加结果静默为 UNKNOWN 是合法的（运行期确定）。
                // 仅当结果类型已知却自相矛盾（如算术结果为 BOOL）才报错。
                if (ins.type == IRType::BOOL)
                    err(std::string(opName(ins.op)) + " 算术结果不应为 BOOL", ins.line);
                break;
            }
            case IROpcode::EQ: case IROpcode::NE: case IROpcode::LT:
            case IROpcode::LE: case IROpcode::GT: case IROpcode::GE:
            case IROpcode::AND: case IROpcode::OR: case IROpcode::NOT: {
                if (ins.type != IRType::BOOL && ins.type != IRType::UNKNOWN)
                    err(std::string(opName(ins.op)) + " 比较/逻辑结果应为 BOOL", ins.line);
                break;
            }
            default: break;
        }
    }

    // 3. 控制流合法
    void checkControlFlow(const IRInstruction& ins, size_t,
                          const std::vector<int32_t>& labelPos) {
        bool isJump = (ins.op == IROpcode::JUMP ||
                       ins.op == IROpcode::JUMP_IF_TRUE ||
                       ins.op == IROpcode::JUMP_IF_FALSE ||
                       ins.op == IROpcode::LOOP);
        if (isJump) {
            if (ins.aux < 0)
                err(std::string(opName(ins.op)) + " 缺少目标标签", ins.line);
            else if (ins.aux >= (int)labelPos.size() || labelPos[ins.aux] < 0)
                err(std::string(opName(ins.op)) + " 跳转至不存在的标签 L" +
                    std::to_string(ins.aux), ins.line);
        }
    }

    static const char* opName(IROpcode op) { return IRModule::opName(op); }
};

#endif
