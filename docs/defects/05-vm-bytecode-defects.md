# ekolang VM 与字节码设计缺陷分析报告

## 概述

本报告基于对 ekolang 解释器核心源码的深入分析，对照 Lua 5.4.9 和 JVM HotSpot 的实现，识别出 **20 项设计缺陷**，其中 **高严重度 6 项**、**中严重度 9 项**、**低严重度 5 项**。

---

## 高严重度缺陷

### 1. 双 VM 影子实现导致维护灾难

**严重程度：高**

**位置：**
- `interpreter/vm/VM.hpp`（传统 switch-case 实现）
- `interpreter/vm/VMOptimized.hpp`（computed-goto 实现）

**问题描述：**
ekolang 维护了两个完整的 VM 实现，分别用于不同场景：
- `VM.hpp`：使用 `switch(op)` 分派，CallFrame 包含 `std::vector<Value> savedRegs`（256 个 Value 的全量快照）
- `VMOptimized.hpp`：使用 `goto *dispatch_table[op]` 分派，用寄存器开窗（`reg_base` + `WINDOW`）替代快照

两个实现必须手动保持同步，代码注释中多次提到"技术债 #2"和"影子实现必须同步"。这种设计导致：
1. 任何语义修改必须同时改两处，遗漏即产生行为分歧
2. 测试覆盖翻倍，但仍有遗漏风险
3. 编译时间显著增加（VMOptimized.hpp 超过 3500 行）

**改进建议：**
- 短期：建立自动化测试，对同一程序在两个 VM 上运行并比较输出
- 长期：废弃 VM.hpp，统一到 VMOptimized.hpp；或反向废弃 VMOptimized.hpp，用 VM.hpp 的清晰性换取性能

---

### 2. 内联缓存 shape 概念缺失导致缓存污染

**严重程度：高**

**位置：** `interpreter/cache/InlineCache.hpp:116-118`

**问题描述：**
```cpp
static inline void* shapeOf(Object* obj) {
    return reinterpret_cast<void*>(static_cast<uintptr_t>(obj->type));
}
```

`shapeOf` 只返回对象类型（`obj->type`），所有 MAP 对象共享同一个 shape。这意味着：
1. 对象 A 的字段访问会缓存结果
2. 对象 B（同类型但不同字段）的字段访问会命中错误缓存
3. 没有真正的"形状"（字段布局）概念，只有类型

**实际影响：**
```eko
a := {"x": 1, "y": 2}
b := {"z": 3}
print(a.x)  // 缓存 "x" -> 偏移
print(b.x)  // 命中错误缓存，返回 nil 或垃圾值
```

**改进建议：**
- 为每个 MapObject 维护字段布局（插入顺序或哈希值）
- 缓存键应包含对象身份或布局版本号
- 参考 Lua 5.4 的 table 实现：每个 table 有自己的 metatable 和布局

---

### 3. 全局变量内联缓存越界风险

**严重程度：高**

**位置：** `interpreter/vm/VMOptimized.hpp:145, 1031, 1050`

**问题描述：**
```cpp
static constexpr int MAX_CACHE_SIZE = 1024;
InlineCache global_caches[MAX_CACHE_SIZE];

// 使用时无边界检查
InlineCache& gcache = global_caches[idx];  // idx 来自常量池索引
```

`global_caches` 按常量池索引访问，但：
1. 常量池可以超过 1024 个条目
2. 没有运行时边界检查
3. 越界访问会导致未定义行为（可能崩溃或数据损坏）

**改进建议：**
- 添加 `if (idx >= MAX_CACHE_SIZE) { /* 回退到无缓存路径 */ }`
- 或改用 `std::unordered_map<size_t, InlineCache>` 动态分配

---

### 4. 字节码格式频繁不兼容升级且无迁移路径

**严重程度：高**

**位置：** `interpreter/bytecode/BytecodeFile.hpp:74`

**问题描述：**
字节码格式版本从 1 升到 5，每次升级都是**破坏性**的：

| 版本 | 变更 | 影响 |
|------|------|------|
| 2 | entry 从 1 字节变 2 字节 | 旧缓存失效 |
| 3 | 算术语义改变（INT vs FLOAT） | 旧缓存给出错误结果 |
| 4 | OP_DEFER_PUSH/OP_CLOSURE 操作数改变 | 旧缓存崩溃 |
| 5 | 字段位宽修正（int64/uint32） | 旧缓存数据截断 |

**问题：**
1. 没有迁移路径，旧缓存直接丢弃
2. 版本 3 的语义变化是**静默的**（7/2 从 3.5 变 3）
3. 用户无法预知缓存何时失效

**改进建议：**
- 引入语义版本和格式版本分离
- 对静默语义变化提供警告机制
- 考虑向前兼容设计（如可选字段）

---

### 5. 调用约定混乱：寄存器 + 调用栈混合模型

**严重程度：高**

**位置：**
- `interpreter/vm/VM.hpp:43, 56`（registers[256] + call_stack）
- `interpreter/vm/VMOptimized.hpp:60-64`（宏重定向到 cur->regBase() + cur->stack）

**问题描述：**
ekolang 使用混合存储模型：
- **临时值/中间结果**：存于 `registers[256]`（寄存器）
- **局部变量/实参**：存于 `call_stack`（调用栈）

这种设计导致：
1. 编译器需要决定哪些值放寄存器、哪些放栈
2. 函数调用时需要同时管理两种存储
3. 寄存器溢出处理复杂（没有明确的溢出策略）
4. 与 Lua（纯寄存器）和 JVM（纯栈）的简洁模型相比，理解成本高

**改进建议：**
- 统一为纯寄存器式（参考 Lua）：所有局部变量分配寄存器，栈只用于调用帧
- 或统一为纯栈式（参考 JVM）：所有操作数在栈上，局部变量是栈槽

---

### 6. 内联缓存无去优化机制

**严重程度：高**

**位置：** `interpreter/cache/InlineCache.hpp:34-50, 121-132`

**问题描述：**
`PropertyCache::getProperty` 缓存字段查找结果，但：
1. 当对象字段被删除或重新排列时，缓存不会失效
2. 没有版本号或世代计数来检测变化
3. MEGAMORPHIC 状态定义了但从未使用

**实际影响：**
```eko
m := {"a": 1}
print(m.a)  // 缓存 "a" -> 值 1
delete(m, "a")
print(m.a)  // 可能返回缓存的 1，而非 nil
```

**改进建议：**
- 为每个 MapObject 维护修改版本号
- 缓存条目记录版本号，访问时比较
- 或参考 JVM 的 deoptimization 机制：检测到不匹配时回退到通用路径

---

## 中严重度缺陷

### 7. VM.hpp 的 savedRegs 全量拷贝性能问题

**严重程度：中**

**位置：** `interpreter/vm/VM.hpp:35, 777-778, 826, 1325-1326`

**问题描述：**
```cpp
std::vector<Value> savedRegs;  // 每个 CallFrame 256 个 Value

// 每次函数调用
frame.savedRegs.assign(registers, registers + MAX_REGISTERS);  // 拷贝 256 个 Value
std::fill(registers, registers + MAX_REGISTERS, Value::fromNil());

// 每次函数返回
std::copy(frame.savedRegs.begin(), frame.savedRegs.end(), registers);  // 再拷贝 256 个 Value
```

**性能影响：**
- 每次函数调用/返回都有 O(256) 的内存拷贝
- 对于深度递归或频繁调用的小函数，开销显著
- VMOptimized.hpp 用寄存器开窗是 O(1)，但 VM.hpp 没有

**改进建议：**
- 改用寄存器开窗（参考 VMOptimized.hpp 的 `enterFrame`/`leaveFrameBase`）
- 或只保存实际使用的寄存器（需要编译器提供活跃寄存器信息）

---

### 8. 没有 JIT 编译路径

**严重程度：中**

**位置：** 整个 `interpreter/vm/` 目录

**问题描述：**
ekolang 是纯解释执行，没有 JIT 编译：
- Lua 有 LuaJIT（追踪 JIT，性能接近 C）
- JVM 有 C1（客户端 JIT）和 C2（服务端 JIT）
- ekolang 只有解释器，计算密集型任务性能差距巨大

**影响：**
- 数值计算、字符串处理等热点代码无法优化
- 无法与编译型语言竞争
- 限制了语言的应用场景

**改进建议：**
- 短期：添加热点检测 + 字节码到 LLVM IR 的翻译
- 长期：实现追踪 JIT（参考 LuaJIT）或方法 JIT（参考 JVM C1）

---

### 9. 字节码缺少行号信息导致调试困难

**严重程度：中**

**位置：** `interpreter/vm/VMOptimized.hpp:1374-1376`（错误信息注释）

**问题描述：**
```cpp
// 行号列号恒 0 不是漏填 —— VMOptimized 根本
// 没有行号信息（VMBase.hpp 含 line 标识符 0 次，字节码里也没有行号
// opcode），要真行列得先改编译器与字节码格式。
```

**影响：**
- 运行时错误只能报告 `[0:0]`
- 用户无法定位错误位置
- 调试体验极差

**改进建议：**
- 在字节码中插入行号表（line number table）
- 或在每个基本块入口插入 `OP_LINE` 指令
- 参考 JVM 的 LineNumberTable 属性

---

### 10. panic 不执行 defer 与 Go 语义不一致

**严重程度：中**

**位置：** `interpreter/vm/VMOptimized.hpp:2223-2240`

**问题描述：**
```cpp
op_panic: {
    // ...
    // ⚠ panic **不执行** defer，这与 Go 不同（Go 的 panic 会沿调用栈展开
    // 并逐层跑 defer）。
    running = false;
    return 1;
}
```

**影响：**
- 与 Go 的 `panic`/`recover` 语义不一致
- 资源清理（defer）在 panic 时不执行
- 可能导致资源泄漏

**改进建议：**
- 实现栈展开机制：panic 时遍历调用栈执行 defer
- 或明确文档说明与 Go 的差异，提供替代方案

---

### 11. OP_SELECT 未实现但保留在分发表

**严重程度：中**

**位置：** `interpreter/vm/VMOptimized.hpp:2451-2479`

**问题描述：**
```cpp
op_select: {
    // 未实现：select 语句 2026-09-29 起被明确标注为「不支持」。
    // Compiler 不会发射这个操作码（遇到 `select` 关键字直接报编译错误），
    // 所以这段代码**不可达**，保留只是因为 OP_SELECT 在 Opcode.hpp 里占着号。
    error_message = "...";
    running = false;
    return 1;
}
```

**影响：**
- 死代码增加维护负担
- 用户可能误以为 select 可用
- 分发表空间浪费

**改进建议：**
- 从 Opcode.hpp 移除 OP_SELECT
- 或实现完整的 select 语义

---

### 12. 函数表和常量池索引用 uint8_t 限制规模

**严重程度：中**

**位置：**
- `interpreter/vm/VMBase.hpp:27`（arity, nlocals）
- `interpreter/vm/VMOptimized.hpp:1360`（fnIdx = readByte()）
- `interpreter/vm/VMOptimized.hpp:1020`（idx = readByte()）

**问题描述：**
```cpp
uint8_t fnIdx = readByte();  // 最多 256 个函数
uint8_t idx = readByte();    // 最多 256 个常量
```

**影响：**
- 大型程序（>256 个函数或常量）无法编译
- 错误信息不明确（静默回绕或越界）

**改进建议：**
- 改用 `uint16_t` 或 `uint32_t`
- 或实现扩展机制（如 OP_LOAD_CONST_EXT）

---

### 13. 协程状态用宏重定向增加编译错误难度

**严重程度：中**

**位置：** `interpreter/vm/VMOptimized.hpp:60-67`

**问题描述：**
```cpp
#define registers   (cur->regBase())
#define ip          (cur->pc)
#define frames      (cur->call_frames)
#define call_stack  (cur->loc_stack)
#define running     (cur->is_running)
```

**影响：**
- 编译错误信息难以理解（宏展开后的代码）
- IDE 无法正确解析符号
- 调试时看到的是宏展开后的代码

**改进建议：**
- 改用 `thread_local` 变量直接访问
- 或将执行状态封装为结构体，通过引用访问

---

### 14. 字符串转换在热路径上性能差

**严重程度：中**

**位置：** `interpreter/vm/VMOptimized.hpp:308-360`（valueToString）

**问题描述：**
`valueToString` 在多处热路径使用：
- `op_concat`：字符串拼接
- `op_get_elem`：map 键转换
- `op_set_elem`：map 键转换
- `op_has`：map 键转换
- `op_map_delete`：map 键转换

**性能问题：**
- 每次调用都构造 `std::string`
- 浮点转字符串使用 `ostringstream`（慢）
- 没有字符串驻留（interning）机制

**改进建议：**
- 为常见类型（int, bool）提供快速路径
- 实现字符串驻留池
- 使用 `std::to_chars` 替代 `ostringstream`

---

### 15. 指针操作简化实现不是真正的内存操作

**严重程度：中**

**位置：** `interpreter/vm/VMOptimized.hpp:2610-2631`

**问题描述：**
```cpp
op_ptr_addr: {
    // 简化：用整数模拟指针地址
    registers[dst] = Value::fromInt(reinterpret_cast<int64_t>(&registers[src]));
}

op_ptr_deref: {
    // 简化：从模拟地址取值
    int64_t addr = toInt(registers[src]);
    Value* ptr = reinterpret_cast<Value*>(addr);
    if (ptr >= registers && ptr < registers + MAX_REGISTERS) {
        registers[dst] = *ptr;
    }
}
```

**影响：**
- 只能访问 VM 寄存器堆，不能访问真实内存
- 与 C/Go 的指针语义完全不同
- 用户可能误以为可以操作任意内存

**改进建议：**
- 移除指针操作，或明确文档说明限制
- 或实现真正的内存操作（需要内存管理支持）

---

## 低严重度缺陷

### 16. 死代码 opcode 增加维护负担

**严重程度：低**

**位置：** `interpreter/core/Opcode.hpp:33-37`

**问题描述：**
```cpp
OP_ADD_FLOAT, OP_SUB_FLOAT, OP_MUL_FLOAT, OP_DIV_FLOAT, OP_NEG_FLOAT,
```

这些浮点运算指令**编译器从不发射**，仅为兼容旧缓存保留。

**影响：**
- 分发表空间浪费
- 代码维护负担
- 可能误导开发者

**改进建议：**
- 移除这些 opcode，或标记为 deprecated
- 在文档中明确说明

---

### 17. 内联缓存统计接口未使用

**严重程度：低**

**位置：** `interpreter/cache/InlineCache.hpp:151-160`

**问题描述：**
```cpp
void stats(int& mono, int& poly, int& mega) const {
    // 统计缓存状态分布
}
```

**影响：**
- 死代码
- 无法用于性能分析

**改进建议：**
- 移除或接入性能分析工具

---

### 18. trace_ 开关增加分支预测压力

**严重程度：低**

**位置：** `interpreter/vm/VMOptimized.hpp` 多处

**问题描述：**
```cpp
if (trace_) {
    std::cerr << "..." << std::endl;
}
```

**影响：**
- 每个错误路径都有 `if (trace_)` 检查
- 增加分支预测压力
- 代码体积增大

**改进建议：**
- 使用编译期开关（`#ifdef DEBUG`）
- 或用函数指针/回调替代

---

### 19. 没有超级指令（superinstruction）

**严重程度：低**

**位置：** `interpreter/core/Opcode.hpp`

**问题描述：**
ekolang 没有融合常见指令模式：
- Lua 有 `ADDI`（寄存器 + 立即数）、`SUBK`（寄存器 + 常量）
- JVM 有 `iadd`、`isub` 等融合指令

**影响：**
- 解释执行时需要更多指令分派
- 性能略低于有超级指令的 VM

**改进建议：**
- 识别热点指令模式（如 LOAD_CONST + ADD）
- 添加融合指令

---

### 20. 字节码缓存路径硬编码

**严重程度：低**

**位置：** `interpreter/bytecode/BytecodeFile.hpp:143-145`

**问题描述：**
```cpp
static std::string defaultCachePath(const std::string& source) {
    return ".lgg_cache_" + hashSource(source) + ".bc";
}
```

**影响：**
- 缓存文件在当前目录，可能污染工作区
- 无法配置缓存位置
- 多项目共享时可能冲突

**改进建议：**
- 支持环境变量配置（如 `EKO_CACHE_DIR`）
- 或使用系统临时目录

---

## 总结表格

| 编号 | 缺陷 | 严重程度 | 位置 | 影响 |
|------|------|----------|------|------|
| 1 | 双 VM 影子实现 | 高 | VM.hpp / VMOptimized.hpp | 维护成本翻倍，行为分歧风险 |
| 2 | 内联缓存 shape 概念缺失 | 高 | InlineCache.hpp:116 | 缓存污染，错误结果 |
| 3 | 全局变量缓存越界风险 | 高 | VMOptimized.hpp:1031 | 未定义行为，崩溃 |
| 4 | 字节码格式频繁不兼容升级 | 高 | BytecodeFile.hpp:74 | 缓存失效，静默语义变化 |
| 5 | 调用约定混乱 | 高 | VM.hpp:43,56 | 复杂性高，出错概率大 |
| 6 | 内联缓存无去优化机制 | 高 | InlineCache.hpp:34 | 缓存失效，错误结果 |
| 7 | savedRegs 全量拷贝 | 中 | VM.hpp:777 | O(256) 开销 |
| 8 | 没有 JIT 编译路径 | 中 | 整个 vm/ | 性能差距巨大 |
| 9 | 字节码缺少行号信息 | 中 | VMOptimized.hpp:1374 | 调试困难 |
| 10 | panic 不执行 defer | 中 | VMOptimized.hpp:2223 | 与 Go 语义不一致 |
| 11 | OP_SELECT 未实现 | 中 | VMOptimized.hpp:2451 | 死代码，用户困惑 |
| 12 | uint8_t 索引限制规模 | 中 | VMBase.hpp:27 | 最多 256 函数/常量 |
| 13 | 宏重定向增加编译错误难度 | 中 | VMOptimized.hpp:60 | IDE 支持差 |
| 14 | 字符串转换性能差 | 中 | VMOptimized.hpp:308 | 热路径瓶颈 |
| 15 | 指针操作简化实现 | 中 | VMOptimized.hpp:2610 | 语义误导 |
| 16 | 死代码 opcode | 低 | Opcode.hpp:33 | 维护负担 |
| 17 | 统计接口未使用 | 低 | InlineCache.hpp:151 | 死代码 |
| 18 | trace_ 开关增加分支 | 低 | VMOptimized.hpp 多处 | 性能略降 |
| 19 | 没有超级指令 | 低 | Opcode.hpp | 性能略低 |
| 20 | 缓存路径硬编码 | 低 | BytecodeFile.hpp:143 | 灵活性差 |

---

## 与 Lua/JVM 的对比

| 特性 | ekolang | Lua 5.4 | JVM HotSpot |
|------|---------|---------|-------------|
| **VM 架构** | 混合（寄存器+栈） | 纯寄存器 | 纯栈 |
| **分派方式** | switch / computed-goto | computed-goto | 模板解释器 |
| **内联缓存** | 有（但 shape 概念缺失） | 无（依赖 metatable） | 有（多态 IC + 去优化） |
| **JIT** | 无 | LuaJIT（追踪 JIT） | C1/C2（方法 JIT） |
| **字节码格式** | 自定义（版本 5） | 自定义（紧凑） | 自定义（紧凑） |
| **行号信息** | 无 | 有（lineinfo） | 有（LineNumberTable） |
| **函数/常量限制** | 256（uint8_t） | 65536（uint16_t） | 65536（uint16_t） |
| **调用约定** | 混乱 | 清晰（寄存器窗口） | 清晰（栈帧） |

---

## 建议优先级

### 立即修复（影响正确性）
1. **#3 全局变量缓存越界风险** - 添加边界检查
2. **#2 内联缓存 shape 概念缺失** - 实现真正的 shape 机制
3. **#6 内联缓存无去优化机制** - 添加版本号检测

### 短期改进（影响可维护性）
4. **#1 双 VM 影子实现** - 建立自动化同步测试
5. **#4 字节码格式升级** - 引入语义版本
6. **#12 uint8_t 索引限制** - 改用 uint16_t

### 长期优化（影响性能）
7. **#8 JIT 编译路径** - 实现热点检测 + LLVM IR 翻译
8. **#7 savedRegs 全量拷贝** - 改用寄存器开窗
9. **#14 字符串转换性能** - 实现快速路径和驻留池

---

**报告生成时间：** 2026-10-11  
**分析工具：** 静态代码分析 + 源码对照  
**源码版本：** ekolang interpreter（当前工作副本）
