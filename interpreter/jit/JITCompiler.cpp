#include "JITCompiler.hpp"
#include <stdexcept>
#include <cstring>
#include <iostream>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace jit {

// ---------------------------------------------------------------------------
// SimpleJITCompiler - 简单的 JIT 编译器原型
//
// 设计目标：
//   1. 演示如何将 IR 指令编译为机器码
//   2. 支持基本指令子集（算术、控制流、函数调用）
//   3. 提供与 GC 的集成点
//   4. 作为更复杂 JIT 编译器的基础
//
// 当前实现：
//   - 直接生成 x86-64 机器码
//   - 支持基本指令子集
//   - 使用简单的寄存器分配策略
//   - 支持 GC 根注册
//
// 限制：
//   - 只支持 x86-64 架构
//   - 只支持基本指令子集
//   - 没有优化
//   - 没有去优化支持
// ---------------------------------------------------------------------------

// 函数信息
struct FunctionInfo {
    size_t entry_offset = 0;    // 函数入口在代码中的偏移
    size_t frame_size = 0;      // 栈帧大小
    int num_args = 0;           // 参数个数
    std::vector<size_t> stack_slots; // 栈槽位置
};

// 编译后的模块
struct CompiledModule {
    uint8_t* code = nullptr;
    size_t code_size = 0;
    std::unordered_map<size_t, FunctionInfo> functions;
};

// 编译上下文
struct CompileContext {
    const IRModule* module = nullptr;
    std::vector<uint8_t> code;
    size_t code_size = 0;
    std::unordered_map<size_t, FunctionInfo> functions;
    std::unordered_map<size_t, size_t> label_positions; // 标签 -> 代码偏移
};

class SimpleJITCompiler : public JITCompiler {
public:
    SimpleJITCompiler() {
        options_.enable_optimization = false;
        options_.enable_inlining = false;
        options_.optimization_level = 0;
        options_.enable_profiling = false;
        options_.hot_threshold = 1000;
    }

    ~SimpleJITCompiler() override {
        // 释放所有编译后的代码
        for (auto& pair : compiled_modules_) {
            releaseCode(static_cast<CompiledModule*>(pair.first));
        }
    }

    // 编译 IR 模块
    JITCodeHandle compile(const IRModule& module) override {
        // 检查模块是否有效
        if (!module.valid) {
            std::cerr << "JIT: IR module is invalid" << std::endl;
            return nullptr;
        }

        // 创建编译上下文
        CompileContext ctx;
        ctx.module = &module;

        // 第一遍：收集信息
        // - 函数边界
        // - 标签位置
        // - 寄存器使用
        collectInfo(ctx);

        // 第二遍：生成机器码
        // - 为每条 IR 指令生成对应的机器码
        // - 处理重定位
        generateCode(ctx);

        // 创建代码句柄
        auto handle = std::make_shared<CompiledModule>();
        handle->code = ctx.code.empty() ? nullptr : new uint8_t[ctx.code.size()];
        if (handle->code) {
            std::memcpy(handle->code, ctx.code.data(), ctx.code.size());
        }
        handle->code_size = ctx.code_size;
        handle->functions = std::move(ctx.functions);

        // 保存编译后的模块
        compiled_modules_[handle.get()] = handle;

        return handle;
    }

    // 获取编译后的函数
    JITFunction getFunction(JITCodeHandle handle, size_t func_idx) override {
        if (!handle) return nullptr;

        auto* module = static_cast<CompiledModule*>(handle.get());
        if (!module) return nullptr;

        // 查找函数
        auto it = module->functions.find(func_idx);
        if (it == module->functions.end()) return nullptr;

        // 返回函数包装器
        FunctionInfo info = it->second;
        return [this, module, info](const Value* args, size_t argc, IGC& gc) -> Value {
            return callJITFunction(module, info, args, argc, gc);
        };
    }

    // 释放编译后的代码
    void release(JITCodeHandle handle) override {
        if (!handle) return;

        auto* module = static_cast<CompiledModule*>(handle.get());
        if (!module) return;

        releaseCode(module);
        compiled_modules_.erase(module);
    }

    // 获取编译器名称
    const char* name() const override {
        return "SimpleJIT";
    }

    // 获取编译器版本
    const char* version() const override {
        return "0.1.0";
    }

    // 检查编译器是否可用
    bool isAvailable() const override {
#if defined(__x86_64__) || defined(_M_X64)
        return true;
#else
        return false;
#endif
    }

    // 设置编译选项
    void setOptions(const JITOptions& options) override {
        options_ = options;
    }

    // 获取编译选项
    JITOptions getOptions() const override {
        return options_;
    }

private:
    JITOptions options_;
    std::unordered_map<void*, JITCodeHandle> compiled_modules_;

    // 收集信息
    void collectInfo(CompileContext& ctx) {
        const auto& instructions = ctx.module->instructions;

        // 收集标签位置
        for (size_t i = 0; i < instructions.size(); i++) {
            const auto& ins = instructions[i];
            if (ins.op == IROpcode::NOP && ins.aux >= 0) {
                // 标签锚点
                ctx.label_positions[ins.aux] = i;
            }
        }

        // 收集函数边界（简化：假设每个模块只有一个函数）
        // 实际实现需要更复杂的函数边界检测
        FunctionInfo main_func;
        main_func.entry_offset = 0;
        main_func.num_args = 0; // 简化：假设没有参数
        ctx.functions[0] = main_func;
    }

    // 生成机器码
    void generateCode(CompileContext& ctx) {
        const auto& instructions = ctx.module->instructions;

        // 分配代码缓冲区
        ctx.code.resize(instructions.size() * 32); // 每条指令最多 32 字节
        ctx.code_size = 0;

        // 生成函数入口代码
        pushFunctionPrologue(ctx);

        // 为每条 IR 指令生成机器码
        for (size_t i = 0; i < instructions.size(); i++) {
            const auto& ins = instructions[i];
            generateInstruction(ctx, ins, i);
        }

        // 生成函数出口代码
        pushFunctionEpilogue(ctx);
    }

    // 生成单条指令
    void generateInstruction(CompileContext& ctx, const IRInstruction& ins, size_t index) {
        switch (ins.op) {
            case IROpcode::NOP:
                // 标签锚点，不需要生成代码
                break;

            case IROpcode::LOAD_CONST:
                generateLoadConst(ctx, ins);
                break;

            case IROpcode::ADD:
            case IROpcode::SUB:
            case IROpcode::MUL:
            case IROpcode::DIV:
                generateArithmetic(ctx, ins);
                break;

            case IROpcode::JUMP:
                generateJump(ctx, ins, index);
                break;

            case IROpcode::JUMP_IF_FALSE:
                generateJumpIfFalse(ctx, ins, index);
                break;

            case IROpcode::RETURN:
                generateReturn(ctx, ins);
                break;

            default:
                // 不支持的指令，生成错误处理代码
                generateUnsupported(ctx, ins);
                break;
        }
    }

    // 生成 LOAD_CONST 指令
    void generateLoadConst(CompileContext& ctx, const IRInstruction& ins) {
        if (ins.aux < 0 || ins.aux >= (int)ctx.module->constants.size()) {
            generateUnsupported(ctx, ins);
            return;
        }

        const auto& constant = ctx.module->constants[ins.aux];

        // 生成加载常量的机器码
        // mov reg, imm64
        // 这里简化实现，只支持整数常量
        if (constant.type == IRType::INT) {
            int64_t value = static_cast<int64_t>(constant.number);
            // mov rax, value ( imm64 )
            pushByte(ctx, 0x48); // REX.W
            pushByte(ctx, 0xB8); // mov rax, imm64
            pushInt64(ctx, value);
            // mov [rsp + offset], rax
            // 简化：假设寄存器映射到栈槽
            pushByte(ctx, 0x48); // REX.W
            pushByte(ctx, 0x89); // mov [rsp+disp32], rax
            pushByte(ctx, 0x84);
            pushByte(ctx, 0x24);
            pushInt32(ctx, ins.dest * 8); // 简化的栈槽偏移
        } else {
            generateUnsupported(ctx, ins);
        }
    }

    // 生成算术指令
    void generateArithmetic(CompileContext& ctx, const IRInstruction& ins) {
        // 简化的实现：假设所有操作数都在栈上
        // 实际实现需要更复杂的寄存器分配

        // mov rax, [rsp + a*8]
        pushByte(ctx, 0x48); // REX.W
        pushByte(ctx, 0x8B); // mov rax, [rsp+disp32]
        pushByte(ctx, 0x84);
        pushByte(ctx, 0x24);
        pushInt32(ctx, ins.a * 8);

        // mov rbx, [rsp + b*8]
        pushByte(ctx, 0x48); // REX.W
        pushByte(ctx, 0x8B); // mov rbx, [rsp+disp32]
        pushByte(ctx, 0x9C);
        pushByte(ctx, 0x24);
        pushInt32(ctx, ins.b * 8);

        // 执行算术操作
        switch (ins.op) {
            case IROpcode::ADD:
                // add rax, rbx
                pushByte(ctx, 0x48); // REX.W
                pushByte(ctx, 0x01); // add rax, rbx
                pushByte(ctx, 0xD8);
                break;
            case IROpcode::SUB:
                // sub rax, rbx
                pushByte(ctx, 0x48); // REX.W
                pushByte(ctx, 0x29); // sub rax, rbx
                pushByte(ctx, 0xD8);
                break;
            case IROpcode::MUL:
                // imul rax, rbx
                pushByte(ctx, 0x48); // REX.W
                pushByte(ctx, 0x0F); // imul rax, rbx
                pushByte(ctx, 0xAF);
                pushByte(ctx, 0xC3);
                break;
            case IROpcode::DIV:
                // cqo; idiv rbx
                pushByte(ctx, 0x48); // REX.W
                pushByte(ctx, 0x99); // cqo
                pushByte(ctx, 0x48); // REX.W
                pushByte(ctx, 0xF7); // idiv rbx
                pushByte(ctx, 0xFB);
                break;
            default:
                break;
        }

        // mov [rsp + dest*8], rax
        pushByte(ctx, 0x48); // REX.W
        pushByte(ctx, 0x89); // mov [rsp+disp32], rax
        pushByte(ctx, 0x84);
        pushByte(ctx, 0x24);
        pushInt32(ctx, ins.dest * 8);
    }

    // 生成 JUMP 指令
    void generateJump(CompileContext& ctx, const IRInstruction& ins, size_t index) {
        // 查找标签位置
        auto it = ctx.label_positions.find(ins.aux);
        if (it == ctx.label_positions.end()) {
            generateUnsupported(ctx, ins);
            return;
        }

        size_t target_index = it->second;
        // 简化：假设目标位置就是下一条指令
        // 实际实现需要计算相对偏移

        // jmp rel32
        pushByte(ctx, 0xE9);
        pushInt32(ctx, 0); // 占位符，需要重定位
    }

    // 生成 JUMP_IF_FALSE 指令
    void generateJumpIfFalse(CompileContext& ctx, const IRInstruction& ins, size_t index) {
        // 简化的实现：假设条件值在栈上
        // 实际实现需要更复杂的条件判断

        // mov rax, [rsp + a*8]
        pushByte(ctx, 0x48); // REX.W
        pushByte(ctx, 0x8B); // mov rax, [rsp+disp32]
        pushByte(ctx, 0x84);
        pushByte(ctx, 0x24);
        pushInt32(ctx, ins.a * 8);

        // test rax, rax
        pushByte(ctx, 0x48); // REX.W
        pushByte(ctx, 0x85); // test rax, rax
        pushByte(ctx, 0xC0);

        // je rel32
        pushByte(ctx, 0x0F);
        pushByte(ctx, 0x84);
        pushInt32(ctx, 0); // 占位符，需要重定位
    }

    // 生成 RETURN 指令
    void generateReturn(CompileContext& ctx, const IRInstruction& ins) {
        // 简化的实现：假设返回值在栈上
        // mov rax, [rsp + a*8]
        pushByte(ctx, 0x48); // REX.W
        pushByte(ctx, 0x8B); // mov rax, [rsp+disp32]
        pushByte(ctx, 0x84);
        pushByte(ctx, 0x24);
        pushInt32(ctx, ins.a * 8);

        // ret
        pushByte(ctx, 0xC3);
    }

    // 生成不支持的指令的处理代码
    void generateUnsupported(CompileContext& ctx, const IRInstruction& ins) {
        // 生成错误处理代码
        // 简化：直接返回 0
        pushByte(ctx, 0x48); // REX.W
        pushByte(ctx, 0x31); // xor rax, rax
        pushByte(ctx, 0xC0);
        pushByte(ctx, 0xC3); // ret
    }

    // 生成函数入口代码
    void pushFunctionPrologue(CompileContext& ctx) {
        // push rbp
        pushByte(ctx, 0x55);
        // mov rbp, rsp
        pushByte(ctx, 0x48);
        pushByte(ctx, 0x89);
        pushByte(ctx, 0xE5);
        // sub rsp, 0x100 (为局部变量预留空间)
        pushByte(ctx, 0x48);
        pushByte(ctx, 0x83);
        pushByte(ctx, 0xEC);
        pushByte(ctx, 0x00); // 简化：预留 0 字节
    }

    // 生成函数出口代码
    void pushFunctionEpilogue(CompileContext& ctx) {
        // mov rsp, rbp
        pushByte(ctx, 0x48);
        pushByte(ctx, 0x89);
        pushByte(ctx, 0xEC);
        // pop rbp
        pushByte(ctx, 0x5D);
        // ret
        pushByte(ctx, 0xC3);
    }

    // 辅助函数：推送字节
    void pushByte(CompileContext& ctx, uint8_t byte) {
        ctx.code.push_back(byte);
        ctx.code_size++;
    }

    // 辅助函数：推送 32 位整数
    void pushInt32(CompileContext& ctx, int32_t value) {
        for (int i = 0; i < 4; i++) {
            pushByte(ctx, static_cast<uint8_t>((value >> (i * 8)) & 0xFF));
        }
    }

    // 辅助函数：推送 64 位整数
    void pushInt64(CompileContext& ctx, int64_t value) {
        for (int i = 0; i < 8; i++) {
            pushByte(ctx, static_cast<uint8_t>((value >> (i * 8)) & 0xFF));
        }
    }

    // 调用 JIT 函数
    Value callJITFunction(CompiledModule* module, const FunctionInfo& info, const Value* args, size_t argc, IGC& gc) {
        // 简化的实现：直接返回 0
        // 实际实现需要：
        // 1. 设置参数
        // 2. 调用 JIT 代码
        // 3. 处理返回值
        (void)module;
        (void)info;
        (void)args;
        (void)argc;
        (void)gc;
        return Value::fromInt(0);
    }

    // 释放代码
    void releaseCode(CompiledModule* module) {
        if (module && module->code) {
            delete[] module->code;
            module->code = nullptr;
            module->code_size = 0;
        }
    }
};

// ---------------------------------------------------------------------------
// JIT 编译器工厂实现
// ---------------------------------------------------------------------------

std::unique_ptr<JITCompiler> JITCompilerFactory::create(const std::string& name) {
    if (name == "simple") {
        return std::make_unique<SimpleJITCompiler>();
    }
    // 可以添加更多编译器实现
    // if (name == "llvm") {
    //     return std::make_unique<LLVMJITCompiler>();
    // }
    return nullptr;
}

std::vector<std::string> JITCompilerFactory::availableCompilers() {
    std::vector<std::string> compilers;
    compilers.push_back("simple");
    // 可以添加更多编译器
    // compilers.push_back("llvm");
    return compilers;
}

bool JITCompilerFactory::isAvailable(const std::string& name) {
    if (name == "simple") {
        return true;
    }
    // 可以添加更多编译器
    return false;
}

} // namespace jit
