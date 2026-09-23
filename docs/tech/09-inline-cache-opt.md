# 09 · 内联缓存与优化（Inline Cache & Optimization）

> 实施对照文档（9/10）。主文档：[语言开发路线图](../语言开发路线图.md)。
> 模块位置：`interpreter/cache/InlineCache.hpp`、`interpreter/vm/VMOptimized.hpp`

## 1. 定位
内联缓存（IC）缓存「属性/全局查找结果」，把热路径的字典查询降为指针偏移，是动态语言性能的关键。对 AI 友好在于：它是**实现细节而非用户可见语义**，模型无需理解它即可写出正确代码——优化对生成代码透明。

## 2. 命名与位置规范

| 项 | 规范 |
|----|------|
| 文件夹 | `interpreter/cache/`（缓存）、`interpreter/vm/`（优化 VM） |
| 文件 | `interpreter/cache/InlineCache.hpp`、`interpreter/vm/VMOptimized.hpp` |
| 类名 | `InlineCache`、`CallCache`、`PropertyCache` |
| 枚举 | `CacheState`（UNINITIALIZED/MONOMORPHIC/POLYMORPHIC/MEGAMORPHIC） |
| 结构 | `InlineCache`（`state`/`cached_key`/`cached_value`）、`CallCache`（`state`/`cached_func`/`cached_arity`）、`PropertyCache`（`get_cache`/`set_cache` + `shapeOf()` 以对象类型近似 shape） |
| 命名约定 | 缓存类 PascalCase；状态枚举 PascalCase；条目结构 `Entry` |

## 3. 现状（对照代码）
- `InlineCache.hpp`：`CacheState{UNINITIALIZED,MONOMORPHIC,POLYMORPHIC,MEGAMORPHIC}`；`InlineCache` 以 `cached_key`/`cached_value` 缓存最近命中，`update`/`lookup`/`isHit` 实现单态→多态演化；`CallCache` 以 `cached_func`/`cached_arity` 缓存调用目标；`PropertyCache` 维护 `get_cache`/`set_cache` 两份独立 `InlineCache`，`shapeOf()` 以对象类型近似 shape，`getProperty`/`setProperty` 对 MAP 走 `getSlot`/`getByHash` 并刷新缓存。
- `VM.hpp` / `VMOptimized.hpp`：字段访问 `OP_GET_FIELD`/`OP_SET_FIELD`/`OP_NEW_OBJECT` 已接入 `PropertyCache`；两 VM 的 `OP_CALL` 经 `CallCache` 跳转；`VMOptimized` 另为每个全局名常量索引挂 `InlineCache`（`global_caches`），`OP_LOAD_GLOBAL`/`OP_STORE_GLOBAL` 单态命中走缓存（详见 9.1–9.4 实施记录）。

## 4. 缺口
1. ~~IC 未接入 VM 执行 → `getProperty` 返回空。~~ → 【已完成】9.1：字段访问经 `PropertyCache` 缓存命中。
2. ~~`VMOptimized` 未落地。~~ → 【已完成】9.3：computed-goto 分发 + 数值强制 `toFloat`，与参考 VM 对齐。
3. ~~全局名查找未用缓存。~~ → 【已完成】9.4：`VMOptimized` 的 `global_caches` 单态命中走缓存（参考 VM 仍走 `globals` 映射，语义一致）。

## 5. 实施步骤（小阶段）
- **9.1 IC 接入 VM**：字段/全局访问走 `PropertyCache`，命中 `lookup` 则直接取 `offset`。
- **9.2 调用缓存**：`OP_CALL` 经 `CallCache` 直接跳到 `cached_func`（arity 校验）。
- **9.3 优化 VM**：落地 `VMOptimized`——直接计算、合并分发、减少 `Value` 装箱。
- **9.4 寄存器分配**：从线性 `nextReg` 升级为线性扫描/图着色分配（接 04/05）。
- **9.5 字节码缓存默认开**：接 05.5，带版本校验。

## 6. AI 友好性
- ✅ 优化对用户**语义透明** → 模型只写正确代码，性能由运行时保证（同 Python 的 `__slots__`/IC 思路，但 EKO 全自动）。
- ✅ 可观测统计（`PropertyCache::stats` 输出 mono/poly/mega 分布）→ 模型可判断「是否类型抖动」（megamorphic）。
- ✅ IC 已接入两 VM（`PropertyCache`/`CallCache`/`global_caches`），字段与调用点热路径已加速，对模型生成代码透明生效。
- 反例：C++ 的零成本抽象要求模型理解「哪些写法被优化」才能写快；EKO 的 IC **与写法无关地加速**。

## 7. 实施记录（2026-08-08）

按「代码缺口」落地，而非逐字照搬步骤标题（原 9.4 的寄存器分配属 04/05 的大任务，此处改为更贴合现状的全局查找缓存）：

- **9.1 字段内联缓存**：`cache/InlineCache.hpp` 的 `PropertyCache` 落地为可用的 MAP 字段偏移缓存（`getProperty`/`setProperty` 经 `get_cache`/`set_cache`，单态命中直接走偏移，多态/超态回退通用查找）。`VM.hpp` 与 `VMOptimized.hpp` 的 `OP_GET_FIELD`/`OP_SET_FIELD`/`OP_NEW_OBJECT` 均已接入。
- **9.2 调用缓存**：两个 VM 的 `OP_CALL` 经 `CallCache` 跳转，首次/目标切换时记录 `cached_func` 与 `cached_arity`，命中后仅做 arity 一致性校验。
- **9.3 落地 VMOptimized**：把原「按 0x00/0x10/0x20 手工分段填充」的脆弱分发表，改为由 `Opcode` 枚举名显式 `set(op, label)` 的稳健表（避免 opcode 增删错位）；保留 computed-goto 直接分发、寄存器直接计算、避免 `Value` 装箱（`toFloat` 统一数值强制）。**附带修复**：原优化 VM 的 `load_local`/`store_local`/`popLocals` 与编译器（`OP_PUSH` 压参 + call_stack 基局部区）调用约定不一致，已对齐到参考 VM，函数调用语义恢复正确。
- **9.4 全局查找缓存（变体）**：`VMOptimized` 的每个全局名常量索引挂一份 `InlineCache`（`global_caches[idx]`），`OP_LOAD_GLOBAL`/`OP_STORE_GLOBAL` 单态命中直接取 `cached_value`；参考 VM 仍走 `globals` 映射（语义一致）。
- **9.5 字节码缓存**：`InterpreterConfig::enable_bytecode_cache` 默认 `true`（沿用）；`BytecodeFile` 增加 `formatVersion()`，命中缓存时打印格式版本，缓存头已含 `VERSION` 校验与源码哈希校验（`validate`）。

**回归校验**：`-o`（优化 VM）与默认 VM 在 `g`/`test_vm`/`simple`/`func_demo`/`ifx`/`test_bad` 等用例上输出逐字节一致。修复前默认 VM 因整数字面量以 `INT` 存储却被浮点算子按位解释（`4.94e-324` 之类），已在默认 VM 增加 `toFloat` 强制，与优化 VM 对齐。

**未做（原 9.4 字面含义）**：线性扫描/图着色的真·寄存器分配（依赖 04/05 的 SSA/生存期分析），作为后续任务。
