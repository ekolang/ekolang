# ekolang IR 设计与编译器架构缺陷报告

> 分析对象：`interpreter/ir/ir.hpp`、`ir_builder.hpp`、`ir_verifier.hpp`、`compiler/Compiler.hpp`
> 对照基准：LLVM IR（llvm-project-18.1.8）、Go SSA（go-compiler/src/cmd/compile/internal/ssa）
> 分析日期：2026-10-11

---

## 一、缺陷清单（按严重程度排序）

### 缺陷 1：IR 非 SSA 形式——无 BasicBlock、无 phi 节点

**严重程度：高**

**代码位置：** `ir.hpp:1-246`（全文）；`ir.hpp:149-163`（resolveLabels）

**问题描述：**

IR 的设计目标（`ir.hpp:12`）声称"三地址码 / SSA 风格"，但实际实现与 SSA 相去甚远：

1. **无基本块（BasicBlock）抽象**：所有指令存于一个扁平的 `std::vector<IRInstruction>`（`ir.hpp:121`），没有将指令按控制流划分为基本块。控制流只能靠 `JUMP` 指令的 `aux` 字段指向标签索引、再用 `NOP` 锚点（`aux` 字段）标记落点来模拟。
2. **无 phi 节点**：SSA 的核心是在控制流合并点插入 phi 节点来合并不同路径的定义。ekolang IR 没有 phi 节点，无法表达"一个变量在 if 两个分支中被赋予不同值"这种最基本的 SSA 场景。
3. **标签解析逻辑有 bug**：`resolveLabels()`（`ir.hpp:149-163`）中，`JUMP`/`JUMP_IF_TRUE`/`JUMP_IF_FALSE`/`LOOP` 指令的 `aux` 也会设置 `pos[label]`（`ir.hpp:156-160`），覆盖了 `NOP` 锚点设置的正确位置。当 `JUMP` 指令在 `NOP` 锚点之前被遍历时，标签落点会错误地指向 `JUMP` 指令本身而非其后的 `NOP` 锚点，导致跳转目标偏移。

**对照：**

- **LLVM**：`BasicBlock` 是一等公民（`BasicBlock.h:59`），继承自 `Value`，有父 `Function` 和指令链表。`PHINode` 是指令的子类（`Instructions.h:2717`），专门处理 SSA 合并点的值合并。Verifier 有 60+ 个 `visitInstruction` 特化（`Verifier.cpp:2995-4639`），逐指令类型详细校验。
- **Go SSA**：`Block` 是一等公民，`Value` 有 `Uses` 列表，phi 是标准指令。60+ 个优化 pass（`compile.go:457-520`）全部建立在 SSA + BasicBlock 之上。

**改进建议：**

1. 引入 `BasicBlock` 类，将指令按控制流划分到不同 block，每个 block 以 terminator 指令（JUMP/RETURN）结尾。
2. 引入 phi 节点（`PHI` 指令），在 if/while 等控制流合并点插入。
3. 修复 `resolveLabels`：移除 `JUMP` 类指令设置 `pos[label]` 的逻辑，仅由 `NOP` 锚点设置标签落点。

---

### 缺陷 2：IR 与 Compiler 完全脱节——两套独立系统

**严重程度：高**

**代码位置：** `Compiler.hpp:1-1075`（全文）；`ir_builder.hpp:28-32`（build 入口）

**问题描述：**

`Compiler.hpp` 直接遍历 AST 生成字节码（`parseFactor`/`parseStatement` 等），从不实例化 `IRModule`、`IRBuilder` 或 `IRVerifier`。IR 层（`ir.hpp`/`ir_builder.hpp`/`ir_verifier.hpp`）是独立于编译器的另一套系统，两者之间没有任何调用关系。

这意味着：
- IR 层形同虚设，无法作为优化基础；
- 两套系统（AST→字节码 和 AST→IR）的语义必须手动同步，维护成本翻倍；
- IR 层的类型标注、校验等能力无法为编译器服务。

**对照：**

- **Go SSA**：`Compile(f *Func)`（`compile.go:30`）是唯一的编译入口，所有 60+ pass 都作用于同一个 SSA `Func` 对象，pass 之间通过 `passOrder` 约束系统（`compile.go:530-613`）保证顺序。
- **LLVM**：`PassManager` 管理所有优化 pass，每个 pass 作用于同一个 `Module`/`Function`。

**改进建议：**

1. 将 `Compiler` 改为使用 `IRBuilder` 生成 IR，再经 `IRVerifier` 校验后 lowering 到字节码。
2. 或者将 IR 作为编译器的中间层，在 AST→IR→优化→字节码的管线中使用。

---

### 缺陷 3：IR Verifier 寄存器检查严重不完整——漏检 b/c 操作数

**严重程度：高**

**代码位置：** `ir_verifier.hpp:100-120`（checkRegisters）

**问题描述：**

`checkRegisters` 函数声称校验"每条指令引用的寄存器（dest/a/b/c）不超过已分配范围"，但实际只检查 `ins.a`：

```cpp
if (isReadReg(ins.op)) {
    if (ins.a >= 0) {
        chk(ins.a, "a");
        auto it = defAt.find(ins.a);
        if (it == defAt.end() || it->second > (int)idx)
            err("寄存器 r" + std::to_string(ins.a) + " 在使用前未定义", ins.line);
    }
    // ins.b 和 ins.c 完全没有检查！
}
```

对于 `ADD r0, r1, r2`（三地址码），如果 `r2` 未定义，校验器不会报错。大量 IR 层面的错误（未定义寄存器、类型不匹配）会漏检。

**改进建议：**

1. 对每条指令的操作数（a/b/c）逐一检查是否已定义。
2. 建立 def-use 链，而不仅仅是 defAt 映射。

---

### 缺陷 4：break/continue 在 IR 层完全丢失

**严重程度：高**

**代码位置：** `ir_builder.hpp:357-361`

**问题描述：**

`emitStmt` 对 `BreakStmt`/`ContinueStmt` 的处理是空操作：

```cpp
if (dynamic_cast<const ast::BreakStmt*>(n) ||
    dynamic_cast<const ast::ContinueStmt*>(n)) {
    // 占位：需外层循环标签栈，校验阶段会捕获未解析跳转
    return;
}
```

循环中的 `break`/`continue` 在 IR 层完全丢失，不生成任何跳转指令。这意味着 IR 无法正确表达循环控制流。

**对照：**

- **Go SSA**：`break`/`continue` 在 SSA 构建阶段被翻译为到循环头/尾 block 的跳转（`shortcircuit.go`、`fuse.go`）。
- **LLVM**：`BranchInst` 无条件跳转到目标 block。

**改进建议：**

1. 维护循环标签栈，遇到 `break`/`continue` 时生成到对应标签的 `JUMP` 指令。

---

### 缺陷 5：标签解析逻辑 bug——JUMP 指令错误设置标签落点

**严重程度：高**

**代码位置：** `ir.hpp:156-160`

**问题描述：**

`resolveLabels()` 中，`JUMP`/`JUMP_IF_TRUE`/`JUMP_IF_FALSE`/`LOOP` 指令的 `aux` 也会设置 `pos[label]`：

```cpp
else if (ins.op == IROpcode::JUMP || ins.op == IROpcode::JUMP_IF_TRUE ||
         ins.op == IROpcode::JUMP_IF_FALSE || ins.op == IROpcode::LOOP) {
    if (ins.aux >= 0 && ins.aux < (std::int32_t)labels.size())
        pos[ins.aux] = static_cast<std::int32_t>(i);  // 覆盖了 NOP 锚点的正确位置
}
```

由于遍历是顺序的，当 `JUMP` 指令在 `NOP` 锚点之前被遍历时，`pos[label]` 先被设为 `JUMP` 指令的位置，之后 `NOP` 锚点遍历时又覆盖为正确位置。但如果 `NOP` 锚点在 `JUMP` 之前（某些 lowering 顺序下可能发生），`JUMP` 会覆盖 `NOP` 的正确位置，导致标签落点指向错误指令。

**改进建议：**

移除 `JUMP` 类指令设置 `pos[label]` 的逻辑，仅由 `NOP` 锚点（`bindLabel` 生成的）设置标签落点。

---

### 缺陷 6：寄存器不回收——255 上限成为实际瓶颈

**严重程度：中**

**代码位置：** `Compiler.hpp:215-228`（allocReg）；`ir_builder.hpp:36`（nextReg）

**问题描述：**

`Compiler::allocReg()`（`Compiler.hpp:215-228`）中 `nextReg` 单调递增，整个编译单元只清零一次（在 `compile()` 里），没有寄存器回收机制。注释自己承认："寄存器**不做回收**（nextReg 单调递增，整个编译单元只清零一次），所以这是「按语句数累积」的，长函数很容易撞上"。

`IRBuilder` 的 `nextReg`（`ir_builder.hpp:36`）同样不回收。

这意味着限制的是**整个文件的语句总数**而非表达式复杂度，长函数极易撞上 255 上限。

**对照：**

- **LLVM**：虚拟寄存器无限，由寄存器分配 pass（`regalloc`）映射到物理寄存器。
- **Go SSA**：`regalloc` pass（`compile.go:517`）将无限虚拟寄存器分配到物理寄存器+栈槽。

**改进建议：**

1. 引入寄存器回收机制（如基于引用计数的寄存器释放）。
2. 或引入寄存器分配 pass，将无限虚拟寄存器映射到有限物理寄存器。

---

### 缺陷 7：无常量折叠

**严重程度：中**

**代码位置：** `ir_builder.hpp:103-125`（emitLiteral）；`ir_builder.hpp:156-170`（emitBinary）

**问题描述：**

`emitLiteral` 总是生成 `LOAD_CONST` 指令，即使所有操作数都是字面量。`emitBinary` 对 `1 + 2` 这样的常量表达式会生成三条指令（`LOAD_CONST 1`、`LOAD_CONST 2`、`ADD`），而不是在编译期折叠为一条 `LOAD_CONST 3`。

**对照：**

- **Go SSA**：`opt` pass（`compile.go:464`）包含常量折叠；`known bits` pass（`compile.go:475`）做更精细的位级常量传播。
- **LLVM**：`ConstantFolding` pass 在 IR 层做常量折叠。

**改进建议：**

在 `emitBinary` 中检测两个操作数是否都是 `LOAD_CONST`，如果是则在编译期计算结果并直接生成 `LOAD_CONST`。

---

### 缺陷 8：类型系统过于简单，类型标注不可靠

**严重程度：中**

**代码位置：** `ir.hpp:22-30`（IRType）；`ir_verifier.hpp:123-142`（checkTypes）

**问题描述：**

1. **类型种类过少**：`IRType` 只有 7 种（`UNKNOWN`、`NIL`、`BOOL`、`INT`、`FLOAT`、`STRING`、`OBJECT`），没有函数类型、指针类型、数组类型等。
2. **类型检查过于宽松**：`checkTypes`（`ir_verifier.hpp:123-142`）对算术运算只检查"结果不为 BOOL"（`ir_verifier.hpp:129`），完全不检查操作数类型是否匹配。`ADD INT, BOOL` 不会报错。对比较/逻辑只检查结果是否为 BOOL 或 UNKNOWN（`ir_verifier.hpp:136`）。
3. **类型传播不可靠**：`constType`（`ir_builder.hpp:173-178`）通过反向线性扫描指令推断寄存器类型，无法处理控制流合并后的类型变化。

**对照：**

- **LLVM**：完整的类型系统（`Type` 层级），包括整数/浮点/指针/数组/结构体/函数类型，宽度标注（`i32`、`i64` 等）。
- **Go SSA**：每个 `Value` 有明确的 `Types`，`checkFunc` 在每个 pass 后验证类型一致性。

**改进建议：**

1. 扩展类型系统，增加函数类型、指针类型等。
2. 强化类型检查，检查操作数类型与结果类型的一致性。

---

### 缺陷 9：函数没有独立指令流——全部扁平化到模块级

**严重程度：中**

**代码位置：** `ir_builder.hpp:343-349`（emitStmt 的 FuncStmt 分支）

**问题描述：**

函数定义只是将名称登记为全局名，然后直接顺序 emit 函数体到模块级指令流：

```cpp
if (auto* p = dynamic_cast<const ast::FuncStmt*>(n)) {
    int gi = addGlobal(p->name);
    (void)gi;
    if (p->body) emitStmt(p->body.get());
    return;
}
```

没有函数边界，没有独立的函数指令流。`LOAD_LOCAL`/`STORE_LOCAL` 指令虽然存在于 IR 指令集中，但 `IRBuilder` 从不生成它们（所有变量都通过 `LOAD_GLOBAL`/`STORE_GLOBAL` 访问）。

**对照：**

- **LLVM**：`Function` 是一等公民，有自己的 `BasicBlock` 列表和符号表。
- **Go SSA**：`Func` 有自己的 `Blocks` 列表和局部变量。

**改进建议：**

1. 引入 `IRFunction` 类，每个函数有独立的指令流和基本块。
2. 使用 `LOAD_LOCAL`/`STORE_LOCAL` 访问局部变量，而非全部扁平化为全局。

---

### 缺陷 10：switch 语句降级错误——default 处理不正确

**严重程度：中**

**代码位置：** `ir_builder.hpp:367-387`

**问题描述：**

`SwitchStmt` 的 lowering 为每个 case 生成独立的比较+跳转，但存在多个问题：

1. 每个 case 的 `endLabel` 都是独立的，导致每个 case 执行完后跳转到自己的 `endLabel`，而不是共享一个出口（没有 fallthrough 也没有正确的控制流）。
2. `default` 只是最后一个没有 `value` 的 case（`ir_builder.hpp:382-384`），前面所有 case 都不匹配时不会自动落到 `default`——因为每个 case 的 `JUMP_IF_FALSE` 跳到自己的 `endLabel` 而非下一个 case。

**改进建议：**

1. 让所有 case 的 `JUMP_IF_FALSE` 跳到下一个 case 的比较处（而非各自 endLabel），最后一个 case 跳到 default。
2. default 和所有 case body 执行完后共享一个 endLabel。

---

### 缺陷 11：异常处理未实现——try/catch 只是顺序 emit

**严重程度：中**

**代码位置：** `ir_builder.hpp:362-366`

**问题描述：**

`TryStmt` 只是顺序 emit try 块和 catch 块，没有异常控制流：

```cpp
if (auto* p = dynamic_cast<const ast::TryStmt*>(n)) {
    if (p->tryBlock) emitStmt(p->tryBlock.get());
    if (p->catchBlock) emitStmt(p->catchBlock.get());
    return;
}
```

这意味着 try 块中的异常不会跳转到 catch 块，catch 块总是被执行（无论是否有异常），异常语义完全丢失。

**对照：**

- **LLVM**：异常处理通过 `invoke`/`landingpad` 指令表达，有明确的控制流边。
- **Go SSA**：panic/recover 通过 `Defer` 和 `Panic` 指令表达。

**改进建议：**

引入异常控制流指令（如 `TRY_BEGIN`/`TRY_END`/`CATCH`），或使用 LLVM 的 `invoke`/`landingpad` 模型。

---

### 缺陷 12：无优化 pass 管线

**严重程度：中**

**代码位置：** `Compiler.hpp`（全文）

**问题描述：**

编译器直接从 AST 到字节码一步到位，没有任何优化层。没有常量折叠、死代码消除、公共子表达式消除、循环优化等基本优化。

**对照：**

- **Go SSA**：60+ 个优化 pass（`compile.go:457-520`），包括 `deadcode`、`cse`、`licm`（循环不变量外提）、`prove`（边界检查消除）、`branchelim`（分支消除）、`divmod`、`knownBits` 等。每个 pass 后可运行 `checkFunc` 做一致性验证（`compile.go:138-140`）。
- **LLVM**：`PassManager` 管理数百个优化 pass，有完善的 pass 依赖管理和调试工具。

**改进建议：**

1. 在 IR 层实现基本的优化 pass：常量折叠、死代码消除、公共子表达式消除。
2. 引入 pass 管理器，支持 pass 顺序配置和每 pass 后的验证。

---

### 缺陷 13：Verifier 缺少 def-use 链和支配分析

**严重程度：中**

**代码位置：** `ir_verifier.hpp:1-163`（全文）

**问题描述：**

Verifier 只有简单的 `defAt` 映射（寄存器→定义指令下标），没有建立 def-use 链。无法检查"定义的寄存器是否被使用"（死代码检测）、"使用是否在其支配者路径上"（支配分析）等。

**对照：**

- **LLVM Verifier**：有 `verifyDominatesUse`（`Verifier.cpp:4639`），验证每个 use 在其 def 的支配路径上。
- **Go SSA**：`checkFunc` 在每个 pass 后验证 SSA 性质的完整性。

**改进建议：**

1. 建立 def-use 链（每个 Value 的 users 列表）。
2. 引入支配树分析，验证 use 被 def 支配。

---

### 缺陷 14：指令格式不统一——aux 字段含义多变

**严重程度：低**

**代码位置：** `ir.hpp:112`（IRInstruction.aux）

**问题描述：**

`aux` 字段在不同指令中含义不同：
- `LOAD_CONST`：`aux` = 常量池索引
- `JUMP`/`JUMP_IF_TRUE`/`JUMP_IF_FALSE`/`LOOP`：`aux` = 标签索引
- `CALL`：`aux` = 参数个数
- `NEW_ARRAY`：`aux` = 元素个数
- `NOP`：`aux` = 标签索引（作为标签锚点）
- `GET_FIELD`/`SET_FIELD`：`aux` 未使用，字段名放在 `name` 字段

这种多义性增加了出错概率，也使指令解码复杂化。

**改进建议：**

统一操作数编码，或使用明确的操作数结构体替代裸 `int` 字段。

---

### 缺陷 15：常量池上限 256

**严重程度：低**

**代码位置：** `Compiler.hpp:366-389`（addConstant）

**问题描述：**

常量池上限 256（`Compiler.hpp:370`），因为常量在字节码中用单字节下标寻址。注释说明"目前没有命令行开关能调大它"。

**改进建议：**

将常量下标扩展为 `uint16_t`，或引入多级常量池。

---

### 缺陷 16：无 JIT 支持

**严重程度：低**

**代码位置：** 整体架构

**问题描述：**

ekolang 是纯字节码解释执行，没有 JIT 编译路径。所有代码都通过 VM 解释执行。

**对照：**

- **LLVM**：有 ORC JIT、MCJIT 等完善的 JIT 框架。
- **Go**：运行时编译（虽然 AOT 为主，但有 `plugin` 和 `runtime` 编译支持）。

**改进建议：**

如果性能成为瓶颈，可考虑将 IR lowering 到 LLVM IR 并利用 LLVM JIT。

---

### 缺陷 17：Verifier "悬空标签"检查逻辑与注释不符

**严重程度：低**

**代码位置：** `ir_verifier.hpp:55-58`

**问题描述：**

注释说"悬空标签：定义了但从未被任何 JUMP 引用"，但代码实际检查的是 `labelPos[li] < 0`（标签没有落点指令），即"有标签定义但无 NOP 锚点"。注释与代码逻辑不一致，容易误导维护者。

**改进建议：**

修正注释以匹配代码逻辑，或修正代码以匹配注释意图（检查标签是否被 JUMP 引用）。

---

### 缺陷 18：constType 线性扫描效率低

**严重程度：低**

**代码位置：** `ir_builder.hpp:173-178`

**问题描述：**

`constType` 每次调用都反向线性扫描所有已生成指令来推断寄存器类型：

```cpp
IRType constType(int reg) {
    for (auto it = m.instructions.rbegin(); it != m.instructions.rend(); ++it) {
        if (it->dest == reg) return it->type;
    }
    return IRType::UNKNOWN;
}
```

对于大函数，这会导致 O(n²) 的复杂度。

**改进建议：**

维护一个 `unordered_map<int, IRType>` 缓存寄存器类型，在 `allocReg` 和指令生成时更新。

---

## 二、总结表格

| 编号 | 缺陷 | 严重程度 | 代码位置 | 类别 |
|:---:|------|:------:|------|------|
| 1 | IR 非 SSA 形式，无 BasicBlock/phi | **高** | `ir.hpp:1-246` | IR 设计 |
| 2 | IR 与 Compiler 完全脱节 | **高** | `Compiler.hpp` 全文 | 架构 |
| 3 | Verifier 漏检 b/c 操作数 | **高** | `ir_verifier.hpp:100-120` | Verifier |
| 4 | break/continue 完全丢失 | **高** | `ir_builder.hpp:357-361` | IR Builder |
| 5 | 标签解析逻辑 bug | **高** | `ir.hpp:156-160` | IR 设计 |
| 6 | 寄存器不回收，255 上限 | 中 | `Compiler.hpp:215-228` | 架构 |
| 7 | 无常量折叠 | 中 | `ir_builder.hpp:103-125` | IR Builder |
| 8 | 类型系统过简，检查不可靠 | 中 | `ir.hpp:22-30`, `ir_verifier.hpp:123-142` | IR 设计 |
| 9 | 函数无独立指令流 | 中 | `ir_builder.hpp:343-349` | IR Builder |
| 10 | switch 降级错误 | 中 | `ir_builder.hpp:367-387` | IR Builder |
| 11 | 异常处理未实现 | 中 | `ir_builder.hpp:362-366` | IR Builder |
| 12 | 无优化 pass 管线 | 中 | `Compiler.hpp` 全文 | 架构 |
| 13 | Verifier 缺 def-use/支配分析 | 中 | `ir_verifier.hpp` 全文 | Verifier |
| 14 | aux 字段含义多变 | 低 | `ir.hpp:112` | IR 设计 |
| 15 | 常量池上限 256 | 低 | `Compiler.hpp:366-389` | 架构 |
| 16 | 无 JIT 支持 | 低 | 整体架构 | 架构 |
| 17 | 悬空标签检查注释与代码不符 | 低 | `ir_verifier.hpp:55-58` | Verifier |
| 18 | constType 线性扫描 O(n²) | 低 | `ir_builder.hpp:173-178` | IR Builder |

**缺陷统计：** 共 18 个缺陷。高 5 个、中 8 个、低 5 个。

**最高严重程度：高**

**核心结论：**

ekolang 的 IR 设计存在根本性缺陷：它声称 SSA 风格但实际上是线性指令流+标签跳转，缺少 BasicBlock 和 phi 节点这两个 SSA 的核心构件。更严重的是，IR 层与编译器完全脱节——`Compiler.hpp` 直接 AST→字节码，从不使用 IR 层，导致 IR 形同虚设。Verifier 的检查也严重不完整（漏检 b/c 操作数）。

与 LLVM（BasicBlock + phi + 60+ Verifier 特化 + PassManager）和 Go SSA（60+ 优化 pass + checkFunc + passOrder 约束）相比，ekolang 在 IR 设计、优化能力、验证机制三个维度均有显著差距。

建议优先修复的 5 个高严重度缺陷：
1. 引入 BasicBlock + phi 节点，真正实现 SSA
2. 将 IR 层集成到编译管线中
3. 补全 Verifier 的 b/c 操作数检查
4. 实现 break/continue 的 IR lowering
5. 修复标签解析逻辑 bug
