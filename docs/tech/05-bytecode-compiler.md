# 05 · 字节码编译器（Bytecode Compiler）

> 实施对照文档（5/10）。主文档：[语言开发路线图](../语言开发路线图.md)。
> 模块位置：`interpreter/compiler/Compiler.hpp`、`interpreter/bytecode/BytecodeFile.hpp`

## 1. 定位
将 AST/IR 编译为寄存器式字节码，并支持 `.lgg_cache_<hash>.bc` 字节码缓存。编译器输出**确定性、可序列化**的产物——模型可在不运行的情况下检视编译结果，缓存机制则降低重复生成的执行成本。

## 2. 命名与位置规范

| 项 | 规范 |
|----|------|
| 文件夹 | `interpreter/compiler/`（编译器）、`interpreter/bytecode/`（字节码文件） |
| 文件 | `interpreter/compiler/Compiler.hpp`、`interpreter/bytecode/BytecodeFile.hpp` |
| 类名 | `Compiler`、`BytecodeFile` |
| 结构 | `BytecodeFile::Header`、`BytecodeFile::ConstantTag`、`BytecodeFile::DebugInfo` |
| 常量 | 魔数 `MAGIC = 0x4C4B4742`（"LKGB"）、`VERSION` |
| 命名约定 | 类 PascalCase；嵌套结构 PascalCase；字节码缓存文件名为 `.lgg_cache_<hash>.bc` |

## 3. 现状（对照代码）
- `Compiler.hpp`：递归下降发射字节码，含 `emit`/`emitJump`/`patchJump`/`addConstant`；`nextReg` 线性分配寄存器；`globalNames` 映射全局名→索引；支持 `var/print/if/while/算术`。
- 已实现 `OP_PUSH`/`OP_POP`（栈操作）、`OP_CALL`/`OP_RETURN`/`OP_LOAD_LOCAL`/`OP_STORE_LOCAL` 已定义但**未发射、未执行**（见 06）。
- `BytecodeFile.hpp`：魔数 `0x4C4B4742`("LKGB")、版本字段、`save`/`load`（默认文件名 `.lgg_cache_<hash>.bc`）；`Interpreter::Config.enable_bytecode_cache` 默认 `true`（与 09.5 一致）。
- `Interpreter::Result` 含 `error_line`/`error_column`，供编译错误回带。

## 4. 缺口
1. 函数体未被编译（`func` 仅被语义器记为符号）；`OP_CALL`/`OP_RETURN` 无生成与执行路径。
2. 局部变量未用（`OP_LOAD_LOCAL`/`OP_STORE_LOCAL` 空置），全靠全局。
3. ~~字节码缓存默认关闭、无失效策略。~~ → 【已默认开】`enable_bytecode_cache` 默认 `true`，`BytecodeFile` 以 `VERSION` + 源码哈希（`validate`）做失效校验。
4. 常量池未去重/字符串未驻留。

## 5. 实施步骤（小阶段）
- **5.1 IR→字节码**：以 IR（04）为输入，复用 `emit`，解耦 token 直编。
- **5.2 函数编译与调用**：真正实现 `OP_CALL`/`OP_RETURN`/`OP_PUSH`/`OP_POP`；验收 `func add(a,b){return a+b} print(add(1,2));` 输出 `3`。
- **5.3 局部变量与帧**：实现 `OP_LOAD_LOCAL`/`OP_STORE_LOCAL`，替换纯全局方案。
- **5.4 常量池优化**：去重常量、字符串驻留。
- **5.5 缓存默认开启**：`enable_bytecode_cache` 默认 `true`，魔数 `LKGB` + 版本校验 + 源码哈希失效。

## 6. AI 友好性
- ✅ `.lgg_cache_<hash>.bc` 缓存让模型「生成→运行」循环更快，且产物可比对。
- ✅ 确定性编译 → 相同源码恒得相同字节码，便于模型做差异分析。
- ⚠️ 当前函数未编译，模型生成的含函数代码无法端到端验证。
- 反例：C++ 编译依赖复杂头文件图与 UB，输出不可预测；EKO 字节码**自包含、可重放**。
