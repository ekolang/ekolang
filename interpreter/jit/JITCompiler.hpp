#ifndef JIT_COMPILER_HPP
#define JIT_COMPILER_HPP

#include "../ir/ir.hpp"
#include "../core/Value.hpp"
#include "../core/IGC.hpp"
#include "../vm/VMBase.hpp"
#include <cstdint>
#include <vector>
#include <memory>
#include <functional>
#include <unordered_map>

// ---------------------------------------------------------------------------
// JIT 编译器抽象接口
//
// 设计目标：
//   1. 将 IRModule 编译为可执行的机器码
//   2. 支持与现有 VM 的互操作（JIT 代码可以调用解释器代码，反之亦然）
//   3. 支持 GC 集成（JIT 代码分配的对象需要被 GC 追踪）
//   4. 支持去优化（当 JIT 假设失败时，可以回退到解释器）
//
// 架构概述：
//   - JITCompiler 是抽象基类，定义了 JIT 编译的通用接口
//   - 具体实现可以是：
//     * LLVMJITCompiler：将 IR lowering 到 LLVM IR，利用 LLVM JIT
//     * SimpleJITCompiler：直接生成机器码（x86-64）
//     * TracingJITCompiler：基于 tracing 的 JIT（记录热点路径并编译）
//
// 与 VM 的集成：
//   - JIT 编译的代码与解释器代码共享相同的 Value 类型
//   - JIT 代码分配的对象通过 IGC 接口注册到 GC
//   - JIT 代码可以通过函数表调用解释器代码
// ---------------------------------------------------------------------------

namespace jit {

// JIT 编译的代码句柄
using JITCodeHandle = std::shared_ptr<void>;

// JIT 编译选项
struct JITOptions {
    bool enable_optimization = true;      // 启用优化
    bool enable_inlining = true;          // 启用函数内联
    int optimization_level = 2;           // 优化级别（0-3）
    bool enable_profiling = false;        // 启用性能分析
    size_t hot_threshold = 1000;          // 热点阈值（执行次数）
};

// JIT 编译的函数签名
// 参数：
//   - args: 参数数组
//   - argc: 参数个数
//   - gc: GC 接口（用于分配对象）
// 返回值：
//   - 函数返回值
using JITFunction = std::function<Value(const Value* args, size_t argc, IGC& gc)>;

// JIT 编译器抽象基类
class JITCompiler {
public:
    virtual ~JITCompiler() = default;

    // 编译 IR 模块，返回编译后的代码句柄
    virtual JITCodeHandle compile(const IRModule& module) = 0;

    // 获取编译后的函数
    // 参数：
    //   - handle: 编译后的代码句柄
    //   - func_idx: 函数索引
    // 返回值：
    //   - JIT 函数，如果编译失败返回 nullptr
    virtual JITFunction getFunction(JITCodeHandle handle, size_t func_idx) = 0;

    // 释放编译后的代码
    virtual void release(JITCodeHandle handle) = 0;

    // 获取编译器名称
    virtual const char* name() const = 0;

    // 获取编译器版本
    virtual const char* version() const = 0;

    // 检查编译器是否可用
    virtual bool isAvailable() const = 0;

    // 设置编译选项
    virtual void setOptions(const JITOptions& options) = 0;

    // 获取编译选项
    virtual JITOptions getOptions() const = 0;
};

// JIT 编译器工厂
class JITCompilerFactory {
public:
    // 创建 JIT 编译器
    // 参数：
    //   - name: 编译器名称（"llvm", "simple", "tracing" 等）
    // 返回值：
    //   - JIT 编译器实例，如果创建失败返回 nullptr
    static std::unique_ptr<JITCompiler> create(const std::string& name);

    // 获取所有可用的编译器名称
    static std::vector<std::string> availableCompilers();

    // 检查编译器是否可用
    static bool isAvailable(const std::string& name);
};

// JIT 集成接口
// 用于将 JIT 编译器与 VM 集成
class JITIntegration {
public:
    virtual ~JITIntegration() = default;

    // 初始化 JIT 集成
    virtual bool initialize(VMBase* vm, std::unique_ptr<JITCompiler> compiler) = 0;

    // 尝试 JIT 编译热点函数
    // 参数：
    //   - func_idx: 函数索引
    // 返回值：
    //   - 如果编译成功返回 true，否则返回 false
    virtual bool tryCompileHotFunction(size_t func_idx) = 0;

    // 获取 JIT 编译的函数
    virtual JITFunction getJITFunction(size_t func_idx) = 0;

    // 检查函数是否已被 JIT 编译
    virtual bool isCompiled(size_t func_idx) const = 0;

    // 获取 JIT 编译统计信息
    struct Stats {
        size_t total_compiled = 0;      // 总共编译的函数数
        size_t total_invocations = 0;   // 总共调用次数
        size_t hot_spots_found = 0;     // 发现的热点数
        double total_compile_time = 0;  // 总编译时间（毫秒）
    };
    virtual Stats getStats() const = 0;
};

} // namespace jit

#endif // JIT_COMPILER_HPP
