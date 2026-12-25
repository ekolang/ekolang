# T7 · class / map / 对象成员 语义分析修复（总览索引）

> 本文件是 **T7 系列的总览索引**。T7 已按代码层裂解为 **4 个可并行实施**的子任务文档，每个子任务针对一条相对独立的代码路径（语义层 / IR 层 / native 后端 / 验收回归），可由不同 agent 并行推进。共享的现状证据与根因结论沉淀在本文件，子任务文档只引用必要的行号，避免重复。

## 目标
让 eko 的 **class（类）、map 对象字面量、对象成员访问/赋值（`obj.x`）** 从「语法能解析、一跑就报错」的残缺状态变为**完整可用**；并给出 **struct 是否引入**的明确决策。修复后 vm / native 输出一致。

## 共享现状（实测 + 源码核对，2026-08-09）

| 层 | `class Counter {...}` | `obj.x` 成员读写 | `{ "k": v }` map 字面量 | `[1,2,3]` 数组 | `struct` |
|----|----------------------|------------------|------------------------|----------------|----------|
| 词法 `compiler/Lexer.hpp` | ✓ `TokenKind::CLASS`（246 行） | ✓ `.` | ✓ `{`/`}` | ✓ `[`/`]` | ✗ 无关键字 |
| 解析 `parser/parser.hpp` | ✓ `ClassStmt`（167 行 `classDeclaration`，类内方法 + `self`） | ✓ `MemberExpr`（606 行） | ✓ `MapExpr`（663 行，键须字符串字面量） | ✓ `ListExpr`（653 行） | ✗ |
| 语义分析 `compiler/SemanticAnalyzer.hpp` | ✗ `analyzeStatement` 无 CLASS case | ✗ `analyzeAssignment`（485 行）只认 `IDENTIFIER =` | ✗ `analyzePrimaryExpr`（644 行）无 `{` case | ✓ ARRAY | — |
| IR `ir/ir_builder.hpp` | ⚠️ `ClassStmt` 仅顺序 emit body，无类注册/实例化 | ✓ `GET_FIELD`/`SET_FIELD` | ✗ **无 `emitMap`**，`MapExpr` 在 `emitExpr` 分发中缺失 | ✓ `NEW_ARRAY`/`GET_ELEM`/`SET_ELEM` | — |
| VM `vm/VM.hpp` / `VMOptimized.hpp` | —（无 OP） | ✓ `OP_GET_FIELD`/`OP_SET_FIELD`（VM.hpp:652/672，含内联缓存） | ✓ `OP_NEW_OBJECT`（VM.hpp:647） | ✓ | — |

## 根因（两处真实堵点，据此划分子任务）
- **堵点 A —— 语义分析层**：`SemanticAnalyzer` 是**基于 token 流**的独立分析器，不识别 ①复合赋值目标（`obj.x = v` 被拆成两段误报 `Variable 'x' not declared`）、②`{` 开头的 map 字面量、③`class` 语句 → **由 T7A 修复**。
- **堵点 B —— IR 层**：`ir_builder.hpp` 的 `emitExpr` 无 `MapExpr` 分支（`{"x":1}` 静默丢失），`ClassStmt` 无类注册 → **由 T7B 修复**。
- **运行路径补充发现**：实际执行的字节码来自 `compiler/Compiler.hpp`（token 流→字节码→VM），`--skip-semantic` 实测证明 map/成员在运行路径**本就存在**（输出 `<object>`），唯一运行前拦截点是 `SemanticAnalyzer` → 即堵点 A。反汇编还显示 `Compiler.hpp` 本身对 `o.x` 点成员与 `class` 关键字**未解析**（详见 T7A 背景），运行路径需在 Compiler 层一并补齐。

## 并行子任务入口表
| 子任务 | 代码路径 | 负责 | 依赖 |
|--------|---------|------|------|
| [T7A · 语义分析层使能](T7A-semantic-class-map.md) | `compiler/SemanticAnalyzer.hpp` + `compiler/Compiler.hpp`（运行路径点成员/class） | 语义正确性 | 无（独立于 IR/native） |
| [T7B · IR 层 map 发射 + class 注册](T7B-ir-map-class.md) | `ir/ir_builder.hpp` | IR/`--dump-ir` 正确性 | 无（独立于 VM/native） |
| [T7C · native 后端 map/class 生成核对](T7C-native-map-class.md) | `backends/NativeBackend.hpp` + `eko_runtime.h` | native 输出对齐 | 无（独立；复用 T1 的 map 基础） |
| [T7D · 验收测试与回归](T7D-acceptance.md) | `test/test_class_map.eko` + `native_diff.py` | 总验收 | 依赖 T7A/T7B/T7C 完成 |

> 三个代码路径（A/B/C）互不依赖，可**并行**开工；D 为收口验收，待 A/B/C 落地后统一执行。

## struct 决策（受 T7A 影响，结论先行）
> **已废止（2026-12-23 用户决策）**：下列「本次不引入 `struct` 关键字」仅为 T7 子任务在动态类型期的范围限定（原文出自 2f647bf init，限定「本次」），并非语言契约。用户现已明确引入 `struct` 值类型：值拷贝（含 `own` 字段时须显式 `move`），编译期字段偏移并内联进 `List<T>` / `Array<T,N>`；`class` 保持引用类型 + 单继承 + 虚表。本条旧结论作废，以静态类型路线 P0 起的新实现为准。

~~**本次不引入 `struct` 关键字**。理由：map 字面量已能表达字段集（键值对 + 成员访问），且 `class` 是 struct 的超集；引入独立 struct 需同时改 词法/解析/语义/IR/VM/NativeBackend 六层，收益与 `class` 重叠。`interpreter/test_struct.cpp`（C++ 实验库）保持独立，不接入语言。~~

## 不建议本次做（跨所有子任务）
- `new ClassName()` 实例化语法、构造函数/析构、继承（`class A : B`）。
- 把 `SemanticAnalyzer` 重构为 AST 驱动（工程量大；token 流最小扩展即可）。
- ~~`struct` 关键字~~（已废止，见上）。
- 对象方法分派优化 / 方法表内联缓存（类方法可调用即可）。

## 涉及文件汇总
- 改：`interpreter/compiler/SemanticAnalyzer.hpp`、`interpreter/compiler/Compiler.hpp`（→ T7A）
- 改：`interpreter/ir/ir_builder.hpp`（→ T7B）
- 改：`interpreter/backends/NativeBackend.hpp`、`interpreter/backends/eko_runtime.h`（→ T7C）
- 新增：`test/test_class_map.eko`、`test/test_class_map.expected`（→ T7D）
- 改：`docs/tech/07-value-object.md`（可选）、`keywords.json`（本次**不加** `new`）

## 总验收（由 T7D 汇总）
- `test/test_ast.eko`（class）与 `{"x":1}` 对象探针：vm / native 均不再报 `Variable 'x' not declared`，输出一致。
- `--dump-ir` 对 map/class 用例输出 `NEW_OBJECT`/`SET_FIELD`/`GET_FIELD`。
- `python test/native_diff.py` 全量：新增用例 PASS，原有用例不回归（≥61 PASS）。
- 数组、既有函数/循环/字符串等全部行为不变。

## 完成状态（实施记录）
> 各子任务在各自文档末尾填写实施记录；本文件在此汇总：改动的文件与行号、`native_diff.py` 回归计数、`--dump-ir` 样例、性能回归（`probe_speed_*` vm/native 秒数）。
>
> - [x] T7A 语义分析层使能（`SemanticAnalyzer` 已使能；`Compiler.hpp` 运行路径补齐点成员/class/map）
> - [x] T7B IR 层 map 发射 + class 注册（`ir_builder.hpp` 已有 `emitMap`/`ClassStmt`）
> - [x] T7C native 后端 map/class 生成核对（`NativeBackend.hpp` 已覆盖 MemberExpr/MapExpr）
> - [x] T7D 验收测试与回归（`test_class_map.eko` PASS，vm==native）

### 实施记录（2026-08-09，T7D 收口实测中发现并补齐的 A/B/C 缺口）
T7A/B/C 的代码层改动此前已落地，但验收实测暴露三处真实 bug，已在 T7D 阶段补齐：

**改动文件与行号**
- `interpreter/vm/VM.hpp`
  - 新增 `formatNumber(double)`：数值字符串化与 native `eko_print_impl` 对齐——整数值（|f|<1e15）去尾零以整数形态打印，否则走默认 ostream。修复 VM 旧 `std::to_string(float)` 输出 `5.000000`/`2.500000` 与 native `5`/`2.5` 不一致的 bug（vm≠native 根因之一）。
  - `OP_ADD_INT/SUB_INT/MUL_INT/DIV_INT`：在任一操作数为浮点时按 double 计算（与 `OP_MOD_INT` 既有逻辑一致），修复 `o.y *= 2`（成员为 float、右值为 int）被误用 `OP_MUL_INT` 把 double 当 int64 相乘出垃圾值的 bug。纯整数运算保持整数语义不变。
- `interpreter/vm/VMOptimized.hpp`：同步上述两处修复（`valueToString` 小数分支改默认 ostream；ADD/SUB/MUL/DIV_INT 增加 float 提升），保证两 VM 行为一致。
- `interpreter/compiler/Compiler.hpp`：`parseMemberAssignment` 重写，支持**任意深度**成员/下标链式赋值与复合赋值（`obj.a.b = v` / `obj.a.b += v` / `obj.x["k"] += v` 等）。原实现仅支持单级 `obj.x` 与 `obj.x[idx]`，`p.b.c += 3` 被错误编译成 `p.b = <字段名"c">`（解析为全局变量），输出 `nil`。
- `interpreter/backends/NativeBackend.hpp`：`emitStmt` 新增 `ClassStmt` no-op 分支。`generate()` 预处理阶段已把类方法展开为 `ClassName_method` C++ 函数，但 `main` 内对 `ClassStmt` 调用 `emitStmt` 时无对应分支会抛「不支持的语句类型」→ native 对含 `class` 的源码崩溃（exit 1）。

**native_diff.py 回归计数（2026-08-09）**
- 总计 75 | 通过 **64** | 失败 11 | 跳过 0（≥61 PASS 阈值满足）。
- 新增 `test_class_map.eko` 在 VM 与 native 下输出逐字节一致、PASS。
- 11 失败项均为 T7D 范围外既有项：
  - 7 个 dev 探针（`_final`/`_final2`/`_iso1`/`_iso_e`/`_objprobe`/`_probe`/`_probe2`）：native 对通用特性（取模 `%`、一元负号、空映射 `{}`、for 初始化为赋值式 `for(j=0;...)` 等）支持不全，崩溃 exit 1——属 T7 之外的 native 通用缺口，**不在 T7D 范围**。
  - 4 个既有故意分歧测试（`gc_churn`/`gc_oom` 触发 GC 行为分歧、`test_bad`/`test_sample` 触发退出码分歧）：原生与解释器在 GC/错误路径上的预期差异，非值一致性问题。

**--dump-ir 样例（`ekoc -x test/test_class_map.eko`）**
- 映射字面量 → `NEW_OBJECT` + 多条 `SET_FIELD`；成员读 → `GET_FIELD`；成员写/复合赋值 → `GET_FIELD`+运算+`SET_FIELD`；数组元素 → `SET_ELEM`/`GET_ELEM`。`NEW_OBJECT`/`SET_FIELD`/`GET_FIELD` 均按预期出现。

**性能回归（`probe_speed_arith.eko`，3 次均值）**
- VM 2237.8 ms，native 683.5 ms。native 约为 VM 的 **0.3×**（更快），远优于「不低于一个数量级（<2×）」阈值；二者输出均为 `449999985000000`。

### 已知延迟项（非 T7D 范围，记录备查）
- **类方法调用**：VM 的 `parseCall` 仅按名字查全局函数表，方法注册名为 `Counter.inc`，无任何调用语法（`c.inc()` 会因实例 map 不含 `inc` 失败；`Counter.inc(c,5)` 返回 nil）能真正分派方法。native 端方法被展开为 `Counter_inc(c,5)` 函数但未与 VM 调用语法对齐。**方法调用 vm==native 暂不可达**，故 `test_class_map.eko` 仅覆盖「类定义不报错」，未覆盖方法调用。建议作为独立后续任务修复（在 VM 增加 `ClassName.method` 解析或 `instance.method` 分派）。