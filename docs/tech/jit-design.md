# JIT 后端设计（T6 · Phase 10.5，远期，纯设计文档）

> 本文档是 `T6-jit-design.md` 任务的最终交付物（设计文档，不含实现代码）。
> 配套：路线 A 原生后端（`interpreter/backends/NativeBackend.hpp` + `eko_runtime.h`）、Phase 4 IR（`interpreter/ir/ir.hpp`）、基准矩阵（T3 / `bench.ps1`）。

## 0. 为什么需要 JIT（问题陈述）

当前 eko 仅有一条运行后端 `--target=vm`（字节码解释）。实测瓶颈见路线图 4.5：

- 整型空循环 5000 万次：VM ≈ 1.94 s，同语义 C++ `-O2` ≈ 0.013 s → **慢约 150–190×**。
- 差距来自解释器固有的**指令分发 + 动态类型检查**开销，VM 内部优化（`switch` / computed-goto / 内联缓存）无法抹平。

`--target=native`（路线 A，已落地）通过「全程序 AOT→C++」抹平了解释开销，但代价是：
1. **启动即全编译**：短程序也要先 `g++` 整个程序，启动延迟高；
2. **无 VM 兜底**：运行期无法回退，也不利于 REPL / 交互场景。

**JIT 的目标**：保留 VM 作为默认执行与兜底，在运行期对**热点函数 / 热点循环**做增量编译为原生机器码，只编译「值得编译」的部分。JIT 关闭时行为与纯 VM **完全一致**（见 §7 约束）。

---

## 1. 触发策略（热度模型）

基于**执行计数**的两类计数器，阈值经 `--jit-threshold=N` 配置（默认建议 `N=10000`，可经 bench 调参）。

| 计数器 | 触发点 | 统计位置 | 说明 |
|--------|--------|----------|------|
| **函数调用计数器** | `OP_CALL` / `CallFrame` 进入 | `jit_profile.fn_calls[fn_id]` | 同一函数累计调用次数达阈值 → 编译该函数。 |
| **循环回边计数器** | 循环体末条 `LOOP` / 回边跳转 | `jit_profile.loop_backedges[pc]` | 同一回边累计回退次数达阈值 → 编译该循环体。 |

设计要点：
- 计数器挂在 `VM` / `JITEngine` 上，随 `Interpreter` 生命周期存在，**不污染 `Value` / 字节码布局**（保证 JIT 关闭时零开销）。
- `JITEngine` 持有一个 `std::unordered_map` 缓存：`fn_id → JitFn` 与 `loop_id → JitFn`（见 §3 的 ABI）。
- **指数回退**：命中的 JIT 入口若日后被 deopt（§5），降级为解释并清计数器，避免反复重编。
- 计数器与 GC 解耦：计数器是整数，不引用堆对象，无需作为 GC 根。

CLI（沿用 `interpreter/main.cpp` 现有约定：`--target` / `--dump-ir` / `--gc-stats` / `--trace`）：
- `--jit`：开启运行时 JIT（默认关；关闭时纯 VM，行为与现状一致）。
- `--jit-threshold=N`：覆盖默认热度阈值。
- `--dump-jit`：程序结束后打印被 JIT 编译的热点（函数名 / 循环 pc / 编译耗时 / 选用方案）。

---

## 2. 代码生成选型（对比与推荐）

三种方案，从「实现成本 / 启动延迟 / 质量 / 维护负担」权衡。

### 方案 a：接入 LLVM ORC JIT（路线 B 复用）
- **做法**：以 IR（`IRModule`）为输入 → 生成 LLVM IR → ORC 编译为机器码，运行时 `lookup` 拿函数指针。
- **优点**：生成质量最高、跨平台、可直接做标量/内联优化。
- **缺点**：**重依赖**（LLVM 工具链 + 头文件体积巨大）、构建链路显著变重、首次编译延迟大；与本项目「单文件配置 + 线性构建 + AI 友好」取向冲突。
- **适合**：成熟常驻 JIT（M3）。

### 方案 b：轻量 emit 器（asmjit / dynasm / 手写 x86-64）
- **做法**：直接发射 x86-64 机器码到 `VirtualAlloc(PROT_EXEC)` 页；以 IR 为输入做寄存器分配 + 指令选择。
- **优点**：自包含、启动快、无外部依赖、可对热点做精细控制（如类型特化）。
- **缺点**：需维护指令编码 / 调用约定 / 寄存器分配，正确性风险最高；x86-64 之外（ARM）要另写后端。
- **适合**：M3 的常驻高性能 JIT；asmjit 比手写更稳。

### 方案 c：复用 AOT→C++（运行期 `g++` 编译热点）
- **做法**：热点达阈值时，复用 `NativeBackend::generate()`（AST→C++，或 M2 后 IR→C++）生成该函数的 C++ 源 → `g++ -shared -fPIC -Iinterpreter/backends -o hot.dll hot.gen.cpp` → `LoadLibrary`/`dlopen` → `GetProcAddress` 拿 `JitFn`。
- **优点**：**实现最简单**，直接复用已落地的 `NativeBackend` + `eko_runtime.h` 运行时，与 `--target=native` 完全同构；语义与 VM 天然对齐（同一套 `eko_add` 等内建）。
- **缺点**：启动 / 编译延迟大（每次 JIT 一次 `g++` 进程，~数十 ms 到数百 ms），仅适合**长运行**或**极热**函数；不适合短脚本。
- **适合**：**M1 原型快速验证加速比**。

### 推荐

> **先方案 c 做 M1 原型**（复用 `NativeBackend`，最快拿到端到端加速比证据），**成熟后迁方案 a/b 做 M3 常驻 JIT**（质量 / 启动延迟兼得）。

理由：
- 方案 c 与现有 `--target=native` 共享全部代码（生成器 + 运行时），**零新依赖**即可验证「VM+JIT 混合执行」的正确性闭环。
- 方案 c 的编译延迟缺陷，正可在 M1→M3 之间用「热点已稳定才编译」「异步/后台编译」「编译结果缓存（`.jit_cache_<hash>.so`）」逐步缓解，但最终低延迟必须靠 a/b。
- M2 将 JIT 输入从 AST 切到 **T5 的 `IRModule`**（后端无关），届时 a/b/c 三个方案共用同一 IR lowering，迁移成本最低。

---

## 3. 与 VM 的互操作 / ABI

### 3.1 统一 JIT 函数签名

所有被 JIT 编译的函数 / 循环体，统一暴露同一 C ABI，与 VM 调用约定解耦：

```cpp
// JIT 编译产物统一签名（定义在 interpreter/jit/JITEngine.hpp，依赖 eko_runtime.h）
using JitFn = EkoValue(*)(EkoValue* args, int argc);
```

- **值类型复用 `EkoValue`**（`interpreter/backends/eko_runtime.h`）：NUM/BOOL/STR/NIL 联合，带 `type` 标签。选型理由：
  - 与 `--target=native` 运行期值**同一套**，JIT 编译的函数可直接调用 `eko_add` / `eko_println` 等内建，无需为 JIT 另写一套运行时；
  - 携带 `type` 标签 → 天然支持 §5 的**类型 guard / deopt**；
  - 避免与 VM 内部 `Value`（含 OBJECT 指针、GC 追踪）耦合，JIT 产物运行时不依赖 VM 内部结构。
- `args` 为调用方按 `arity` 排布的实参数组；`argc` 用于 arity 校验（防御性）。

### 3.2 VM 调用处的查表命中

VM 执行到 `OP_CALL fn_id` 时：
1. 先查 `JITEngine::lookup(fn_id)`；命中则 `JitFn(args, arity)` 直接调用，**跳过字节码分发**；
2. 未命中：正常解释执行，并 `fn_calls[fn_id]++`；达阈值则触发编译（§4），安装 `JitFn` 进缓存；
3. `JitFn` 内部如需调用其它函数，仍走统一 `JitFn` 入口（可递归命中 JIT），或回退 VM（见 §5）。

循环回边同理：`LOOP pc` 前查 `JITEngine::lookup_loop(pc)`，命中则调用循环体 `JitFn`（约入参为循环 Live 寄存器数组），由 JIT 代码自身处理回边条件；未命中则解释并 `loop_backedges[pc]++`。

### 3.3 与 GC 的边界

- JIT 编译产物（`.dll` / `.so`）由 `JITEngine` 持有，**随 `Interpreter` 析构 `FreeLibrary`/`dlclose`**，不进 GC 链表（非 `Object`）。
- JIT 函数若**嵌入常量**（如字符串字面量 `EkoValue::string_`），这些 `EkoValue` 可能包裹 `Object*`（见 8.3 的 `StringObject`），须作为 **GC 根**注册（复用 8.3 的 `registerObject` + `addRootRange`）——否则被回收后 JIT 代码访问悬垂指针。
- JIT 执行期间，调用方传给 `JitFn` 的 `EkoValue* args` 仍存活于 VM 寄存器 / 调用栈（已是 GC 根），满足 8.3 的 `savedRegs` 扫描约定，无需额外处理。

### 3.4 与 `--target=native` 的关系（验收要点）

| 维度 | `--target=native` | `--jit`（本设计） |
|------|-------------------|-------------------|
| 编译时机 | 启动即**全程序** AOT→C++ | 运行期**增量**编译热点 |
| 运行期是否含 VM | 否（产物不依赖 ekoc/VM） | 是（VM 常驻，作默认执行 + 兜底） |
| 启动延迟 | 高（先 `g++` 整个程序） | 低（默认纯 VM，热点才编） |
| 适用 | 长运行 / 已定型程序 | 任意程序，尤其含热循环/热函数 |
| 编译依赖 | 机器上有 `g++` | M1：同 native；M3：a/b 自包含 |

**二者可共存**：`--target=native` 产物内仍可保留 VM + JIT 引擎，使「已 AOT 的程序」在运行期对极少数未预见热点继续 JIT（验收要求）。关系结论写入文档供路线图引用。

---

## 4. 编译流水线（分阶段接入）

```
源码 ──parse──> AST ──(M1: NativeBackend)──> C++源 ──g++──> hot.dll ──dlopen──> JitFn
                 │
                 └──(M2: IRBuilder)──> IRModule ──(M2+: IR→C++)──> C++源 ──…──> JitFn
                                       │
                                       └──(M3: a/b)──> LLVM IR / x86-64 ──> 机器码 ──> JitFn
```

- **M1（方案 c）**：`JITEngine` 拿到 `ast::Program` 中某 `FuncDecl` → `NativeBackend::generate()` 仅对该函数发 C++ → 编译为 DLL。循环体需先由 `IRBuilder` 或轻量 extractor 从 AST 切出可编译子图（M1 可先只支持函数级 JIT，循环级留 M2）。
- **M2**：接入 T5 `IRModule` 作为 JIT 输入。`IRInstruction`（`IROpcode`：ADD/SUB/MUL/DIV/MOD/NEG/EQ/NE/LT/…/CALL/RETURN/LOOP/JUMP_IF_*）已是三地址、带 `IRType` 标注，天然适合 lowering；`IRType` 直接决定生成 `eko_add`（NUM）或字符串拼接分支。
- **M3（方案 a/b）**：`IRModule` → LLVM IR 或 x86-64 发射器，去掉 `g++` 进程依赖，实现常驻低延迟 JIT。

---

## 5. 去优化（deopt）

简化策略，匹配 eko 的动态类型语义：

1. **类型 guard 编译**：JIT 编译函数时，依据**首次/累计观测到的实参类型**做类型特化（如全 NUM → 生成 `num` 直算路径）。在 `JitFn` 入口插入**类型 guard**（`args[i].type == 期望 type`），不符则跳转到解释器。
2. **deopt 触发**：guard 失败 / 运行期类型漂移 / 自修改（如热函数被重新定义）→ 调用方回到 VM 解释该调用（设置 `deopt_happened`，清该 `fn_id` 的 JIT 缓存与计数器，未来重新统计）。
3. **保守默认（零 JIT 风险）**：若某函数历史上出现过**多类型**（多态），则**永不 JIT** 该函数（只走 VM），等价于 JIT 关闭行为——保证「关闭 JIT 时行为与纯 VM 完全一致」这一硬约束不被破坏。
4. **栈/寄存器映射**：因 JIT 与 VM 共用 `EkoValue` 值表示，deopt 时只需把 `EkoValue* args` 拷回 VM 对应寄存器即可恢复解释，无需值重写。

> 不做：跨函数 OSR（栈替换）、on-stack replacement 复杂态映射。M1 先以「函数级整体 deopt」起步。

---

## 6. CLI（沿用 `interpreter/main.cpp` 现有开关风格）

新增（与 `--target` / `--dump-ir` / `--gc-stats` / `--trace` 同级）：

| 开关 | 含义 |
|------|------|
| `--jit` | 开启运行时 JIT（默认关）。 |
| `--jit-threshold=N` | 热度阈值（函数调用 / 循环回边次数），默认 10000。 |
| `--dump-jit` | 程序结束后打印被编译热点清单（函数/循环、编译方案、耗时）。 |

关闭 `--jit` 时上述开关被忽略，`Interpreter` 不构造 `JITEngine`，执行路径与现状逐字节一致。

---

## 7. 约束与风险

- **硬约束**：`--jit` 关闭时，行为与纯 VM **完全一致**（不构造 `JITEngine`、不增计数器、不改字节码）。所有 JIT 改动必须默认关、可一键回退。
- **不超 Phase 10.5 范围**：不做 GPU offload、不做多后端并行执行等远期承诺。
- **正确性优先于性能**：deopt 保守策略保证「宁可不加 JIT，也不产生错误结果」。
- **M1 启动延迟**：方案 c 每次 JIT 起一个 `g++` 进程，仅适合长运行/极热函数；短脚本加速比可能为负（编译开销 > 解释开销）——M1 验收应以 `bench.ps1` 的 `loop/fib` 热点探针为准，而非微基准。
- **DLL 句柄泄漏**：`JITEngine` 析构必须 `FreeLibrary` 全部热点 DLL；重复编译同一函数须先卸载旧 DLL 再加载（或用版本化文件名 `.jit_<id>_<ver>.dll`）。
- **GC 根注册**：JIT 嵌入的常量对象必须注册 GC 根（§3.3），否则 8.3 回收会误删。

---

## 8. 里程碑

| 里程碑 | 内容 | 依赖 | 验收手段 |
|--------|------|------|----------|
| **M1** | 方案 c 原型：运行期 `g++` 编译**热点函数**（复用 `NativeBackend` + `eko_runtime.h`），DLL 加载 + `JitFn` 查表命中。 | 路线 A 已落地、`Interpreter::Config` 加 `enable_jit`/`jit_threshold`。 | `test/probe_speed_call.eko`（fib 热点）→ `--jit` 相比 `--target=vm` 加速；`--dump-jit` 打印热点。 |
| **M2** | JIT 输入切到 **T5 `IRModule`**（AST→IR 已存在）；支持**循环级 JIT**（回边计数）；类型 guard 初版。 | T5 IR 接入管线。 | `test/probe_speed_loop.eko` 回边热点被编译；多态函数不 JIT（行为=VM）。 |
| **M3** | 常驻 JIT：迁方案 **a（LLVM ORC）或 b（asmjit）**，去 `g++` 进程依赖，低延迟；完善 deopt / 编译缓存 `.jit_cache_<hash>.so`。 | M2 稳定、IR lowering 成熟。 | `bench.ps1`（T3 矩阵）加 `NATIVE-JIT` 列，相对 C++ 基线加速 ≥ 50× 且启动延迟远低于 M1。 |

---

## 9. 验收（设计文档）

- 文档覆盖：触发策略（§1）、三种代码生成选型对比与推荐（§2）、ABI/互操作（§3）、deopt（§5）、CLI（§6）、里程碑（§8）。
- 明确指出 JIT 与现有 `--target=native` 的关系（§3.4）：native 是启动即全编译、运行期无 VM；JIT 是运行期增量编译、VM 常驻兜底；二者可共存（native 产物内仍可含 JIT 热点）。
- 引用 **T5 的 IR**（`IRModule` / `IROpcode` / `IRType`）作为 JIT 输入（§2 方案 c 迁移路径、§4 流水线、§8 M2）。
- 引用 **T3 基准**（`bench.ps1` + `test/bench_cpp.cpp` + `test/probe_speed_*.eko`）作为加速比验收手段（§8）。
- 风险与约束（§7）保证「JIT 关闭时行为与纯 VM 完全一致」。

---

*设计基线：`eko v0.1.0`（路线 A 与 T5-IR 脚手架已落地；`Value`/`EkoValue` 双值体系并存，JIT 采用 `EkoValue`）。最后更新：2026-08-09。*
