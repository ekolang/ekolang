# ekolang JIT 编译器设计文档

## 1. 概述

本文档描述 ekolang JIT 编译器的设计方案。当前 ekolang 是纯字节码解释执行，没有 JIT 编译路径。本设计旨在为 ekolang 添加 JIT 支持，提升性能。

## 2. 当前架构分析

### 2.1 VM 架构

ekolang 当前有两个 VM 实现：

1. **VM**（`interpreter/vm/VM.hpp`）：
   - 经典 switch-case 解释器
   - 256 个寄存器
   - 支持基本字节码指令
   - 内联缓存（字段访问、调用点）

2. **VMOptimized**（`interpreter/vm/VMOptimized.hpp`）：
   - computed-goto 优化解释器
   - 支持协程（EkoTask、Scheduler）
   - 更复杂的运行时支撑
   - 闭包、defer、原生函数调用

### 2.2 IR 层

ekolang 已有 IR 层（`interpreter/ir/`）：

- **IRModule**：IR 模块，包含指令序列、常量池、全局名表、标签表
- **IRInstruction**：三地址码指令
- **IRBuilder**：AST → IR lowering
- **IRType**：类型标注（INT, FLOAT, STRING, BOOL, NIL, OBJECT）
- **IROpcode**：IR 指令集（与字节码 Opcode 解耦）

### 2.3 核心层

- **Value**：动态类型值（tagged union）
- **Object**：对象基类
- **Opcode**：字节码指令集
- **IGC** / **HeapGC**：GC 接口与实现

## 3. JIT 方案评估

### 3.1 方案 A：将 IR lowering 到 LLVM IR 并利用 LLVM JIT

**优点**：
- 项目已有 IR 层（IRModule），可以作为 lowering 的起点
- LLVM 有成熟的 JIT 基础设施（ORC JIT）
- 优化能力强

**缺点**：
- 需要引入 LLVM 依赖（增加构建复杂度）
- Value 是动态类型（tagged union），需要类型推断才能生成高效的 LLVM IR
- 需要处理 GC 与 LLVM JIT 的交互
- 工作量大

**可行性**：中等。需要大量重构，引入外部依赖。

### 3.2 方案 B：实现简单的 JIT 编译器（直接生成机器码）

**优点**：
- 不依赖外部库
- 可以针对 ekolang 的字节码特性定制
- 可以逐步实现，先支持热点指令

**缺点**：
- 需要处理平台相关的机器码生成（x86/x64）
- 工作量大，容易出 bug
- 需要处理重定位、异常处理等

**可行性**：中等。可以实现一个简单的 JIT，但完整实现需要大量工作。

### 3.3 方案 C：至少添加 JIT 的接口预留（如 JITCompiler 抽象类）

**优点**：
- 风险低，不破坏现有架构
- 为未来实现留出空间
- 可以快速完成

**缺点**：
- 没有实际性能提升

**可行性**：高。可以快速完成。

## 4. 推荐方案

基于以上评估，推荐采用 **方案 C + 部分方案 B** 的混合策略：

1. **添加 JIT 接口预留**：
   - 创建 `JITCompiler` 抽象类
   - 定义 JIT 编译的接口（编译 IRModule、执行编译后的代码等）

2. **实现简单的 JIT 编译器原型**：
   - 基于 IR 到机器码的简单映射
   - 先支持基本指令（LOAD_CONST, ADD, SUB, MUL, DIV, JUMP, CALL, RETURN 等）
   - 使用简单的代码生成策略（如直接生成 x86-64 机器码）

3. **提供详细的设计文档**：
   - 说明 JIT 架构设计
   - 说明如何将 IR 编译为机器码
   - 说明如何与现有 VM 集成

## 5. 实现细节

### 5.1 JIT 接口设计

```cpp
namespace jit {

// JIT 编译的代码句柄
using JITCodeHandle = std::shared_ptr<void>;

// JIT 编译选项
struct JITOptions {
    bool enable_optimization = true;
    bool enable_inlining = true;
    int optimization_level = 2;
    bool enable_profiling = false;
    size_t hot_threshold = 1000;
};

// JIT 编译的函数签名
using JITFunction = std::function<Value(const Value* args, size_t argc, IGC& gc)>;

// JIT 编译器抽象基类
class JITCompiler {
public:
    virtual ~JITCompiler() = default;
    virtual JITCodeHandle compile(const ir::IRModule& module) = 0;
    virtual JITFunction getFunction(JITCodeHandle handle, size_t func_idx) = 0;
    virtual void release(JITCodeHandle handle) = 0;
    virtual const char* name() const = 0;
    virtual const char* version() const = 0;
    virtual bool isAvailable() const = 0;
    virtual void setOptions(const JITOptions& options) = 0;
    virtual JITOptions getOptions() const = 0;
};

} // namespace jit
```

### 5.2 简单 JIT 编译器原型

`SimpleJITCompiler` 是一个简单的 JIT 编译器原型，支持基本指令子集：

- **支持的指令**：
  - `LOAD_CONST`：加载常量
  - `ADD`, `SUB`, `MUL`, `DIV`：算术运算
  - `JUMP`, `JUMP_IF_FALSE`：控制流
  - `RETURN`：函数返回

- **实现策略**：
  - 直接生成 x86-64 机器码
  - 简化的寄存器分配（假设寄存器映射到栈槽）
  - 简化的重定位（占位符）

- **限制**：
  - 只支持 x86-64 架构
  - 只支持基本指令子集
  - 没有优化
  - 没有去优化支持

### 5.3 与 VM 的集成

JIT 编译器与 VM 的集成需要考虑：

1. **函数调用**：
   - JIT 代码可以调用解释器代码
   - 解释器代码可以调用 JIT 代码
   - 需要统一的函数调用约定

2. **GC 集成**：
   - JIT 代码分配的对象需要被 GC 追踪
   - 需要提供 GC 根注册接口

3. **去优化**：
   - 当 JIT 假设失败时，可以回退到解释器
   - 需要保存去优化信息

## 6. 文件结构

```
interpreter/jit/
├── JITCompiler.hpp      # JIT 编译器抽象接口
├── JITCompiler.cpp      # 简单 JIT 编译器实现
└── README.md            # JIT 模块说明

docs/
└── jit-design.md        # JIT 设计文档（本文件）
```

## 7. 使用示例

```cpp
#include "jit/JITCompiler.hpp"

// 创建 JIT 编译器
auto compiler = jit::JITCompilerFactory::create("simple");
if (!compiler || !compiler->isAvailable()) {
    std::cerr << "JIT compiler not available" << std::endl;
    return 1;
}

// 编译 IR 模块
ir::IRModule module;
// ... 填充 IR 模块 ...
auto handle = compiler->compile(module);
if (!handle) {
    std::cerr << "JIT compilation failed" << std::endl;
    return 1;
}

// 获取编译后的函数
auto func = compiler->getFunction(handle, 0);
if (!func) {
    std::cerr << "Failed to get JIT function" << std::endl;
    return 1;
}

// 调用 JIT 函数
std::vector<Value> args;
Value result = func(args.data(), args.size(), gc);

// 释放编译后的代码
compiler->release(handle);
```

## 8. 未来扩展

### 8.1 支持更多指令

- 添加更多算术指令（MOD, NEG 等）
- 添加比较指令（EQ, NE, LT, LE, GT, GE 等）
- 添加逻辑指令（AND, OR, NOT 等）
- 添加对象操作指令（NEW_OBJECT, GET_FIELD, SET_FIELD 等）

### 8.2 优化

- 常量折叠
- 公共子表达式消除
- 循环优化
- 函数内联

### 8.3 去优化

- 支持去优化（当 JIT 假设失败时回退到解释器）
- 保存去优化信息（栈帧、寄存器状态等）

### 8.4 性能分析

- 添加性能分析支持
- 记录热点函数
- 自动触发 JIT 编译

### 8.5 LLVM 集成

- 将 IR lowering 到 LLVM IR
- 利用 LLVM JIT 基础设施
- 获得更好的优化能力

## 9. 总结

本设计为 ekolang 添加了一个简单的 JIT 编译器原型，支持基本指令子集。该原型可以作为更复杂 JIT 编译器的基础，并提供了清晰的接口和扩展点。

当前实现是一个原型，主要用于演示 JIT 编译的基本原理。实际生产环境需要更完整的实现，包括更多指令支持、优化、去优化等。

## 10. 参考资料

- [LLVM ORC JIT](https://llvm.org/docs/ORCv2.html)
- [LuaJIT](http://luajit.org/)
- [V8](https://v8.dev/)
- [Java HotSpot JVM](https://openjdk.org/)
