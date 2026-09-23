# T5 · IR 中间表示层（Phase 4，多后端稳定基座）

## 目标
实现 eko 的 IR 层（三地址码 / 轻量 SSA），作为「VM 后端、Native 后端、远期 JIT 后端」共享的稳定抽象。当前 VM 与 Native 都直接从 AST  lowering，未来维护成本高；IR 让各后端共享优化 pass。

## 前置
- 路线 A（`NativeBackend`）已基于 AST 落地并跑通核心子集（见 T1/T2/T3）。本任务是**并行**推进的「更规范基座」，不阻塞路线 A 收口。
- `interpreter/ast/ast.hpp`：`ast::Program` 及全部节点（路线 A 已依赖）。
- 路线图 `docs/语言开发路线图.md` Phase 4 已描述 IR 目标。

## 范围
1. **IR 数据结构**：定义 `ir::Function` / `ir::BasicBlock` / `ir::Instruction`（三地址：`dst = op(src1, src2)`），值类型沿用 `NUM/BOOL/STR/NIL`（与 `EkoValue` 对应）。
2. **IR Builder**：新增 `interpreter/ir/ir_builder.hpp`，从 `ast::Program` 生成 IR（递归下降，表达式→临时寄存器，控制流→基本块 + 跳转）。
3. **IR 文本 dump**：`Interpreter` 加 `--dump-ir` 开关，输出可读 IR（便于调试与测试）。
4. **IR 校验 pass**（Phase 4.4）：检查寄存器使用合法、类型闭合、无未定义跳转。
5. （本任务**不**要求把 NativeBackend 迁移到 IR——迁移列为后续；但接口上让 NativeBackend 未来可吃 IR。）

## 不建议本次做
- 把 VM 后端也改为从 IR 生成字节码（工作量大，单独任务）。
- SSA 形式化（先用普通三地址码，留 `φ` 节点扩展位）。

## 涉及文件
- 新增：`interpreter/ir/ir.hpp`（IR 数据结构）
- 新增：`interpreter/ir/ir_builder.hpp`（AST→IR）
- 改：`interpreter/Interpreter.hpp`（加 `dumpIR()`，CLI 分发）
- 改：`interpreter/main.cpp`（`--dump-ir` 选项）

## 实现步骤
1. 定 IR 指令集：至少覆盖 `CONST/MOV/ADD/SUB/MUL/DIV/MOD/NEG/CMP_*/JMP/JZ/JNZ/CALL/RET/PRINT/PHI(预留)`。
2. `ir_builder` 遍历 AST：`Literal→CONST`，`Binary→op + 临时dst`，`If/While/For→BasicBlock + 条件跳转`，`Func→ir::Function`，`print→PRINT`。
3. `dumpIR` 输出每函数每基本块的指令序列。
4. 写 `test/test_ir_*.eko` 并人工核对 dump 是否合理。

## 验收
- `--dump-ir` 对 `test_feature_for_var.eko`/`test_feature_func.eko` 输出结构化 IR，无崩溃。
- IR 校验 pass 能捕获一个手工构造的非法 IR（如未定义寄存器使用）。
- 不影响现有 vm / native 行为（新增开关，默认关闭）。

## 风险 / 注意
- IR 类型系统先与 `EkoValue` 对齐（动态类型），不要过早引入静态强类型导致与现有语义冲突。
- 与 T1 的接口约定：未来 NativeBackend 迁移到 IR 时，`emitNativeCpp` 的输入从 `ast::Program` 换为 `ir::Program`，文档在本任务末尾留迁移说明。
- 不要引入 LLVM 依赖（那是路线 B，见路线图）。

## 完成状态（实施记录）
IR 数据结构 / Builder / 校验 pass 已在前期落地（`interpreter/ir/ir.hpp`、`ir_builder.hpp`、`ir_verifier.hpp`、`ir.cpp`）。本批完成「接线 + 验收」：

- **范围 3（IR 文本 dump）已落地**
  - `interpreter/Interpreter.hpp`：新增 `Config.dump_ir` / `Config.verify_ir` 开关；新增 `dumpIR(source)` 方法（tokenize → `parser::Parser::parse` → `IRBuilder::build` → 可选 `IRVerifier::verify` → `IRModule::dump()` 输出）。IR 类型在全局命名空间（非 `ir::`），已修正 namespace 误用。
  - `interpreter/main.cpp`：新增 `--dump-ir`、`--verify-ir` 选项；在分发处 `config.dump_ir` 时调用 `interp.dumpIR(source)` 后直接返回（不执行）。
  - help 文本补充两项说明。

- **范围 4（IR 校验 pass）已接线**：`IRVerifier::verify` 汇总错误到 `module.errors`，`--verify-ir` 时附 `; IR verify: OK/FAILED` 与逐条错误。

- **测试**：`test/test_ir_basic.eko`（变量/算术/控制流/数组字面量）、`test/test_ir_func.eko`（函数/while）。

### 验收结果
- 独立编译 `interpreter/ir/*` + lexer + parser 链路，对文档验收指定的两个文件核对：
  - **`test_feature_for_var.eko`**（for 循环）：verify OK，输出 `LOAD_CONST/STORE_GLOBAL/LT [bool]/JUMP_IF_FALSE/LOOP` 结构化三地址码，无崩溃。
  - **`test_feature_func.eko`**（函数 / 嵌套调用）：verify OK，函数降格为 `LOAD_GLOBAL + ADD + RETURN`，调用降格为 `PUSH + CALL + PRINT`，无崩溃。
- 额外基础样例 `test_ir_basic.eko`（变量/算术/控制流/数组字面量）同样 verify OK，输出：
  ```
  ; verify: OK
  0: LOAD_CONST [int] r0 #0
  1: LOAD_CONST [int] r1 #1
  2: ADD [int] r2 r0 r1
  3: STORE_GLOBAL r2 #0 'x'
  ...
  13: NEW_ARRAY r7 #2
  16: SET_ELEM r7 r9 r8
  ...
  21: HALT
  ```
- **校验 pass 捕获手工非法 IR**（验收 36）：构造 `ADD dest=2, a=5, b=1`（r5 未定义），verify 返回 FAILED 并报告 `寄存器 r5 在使用前未定义`，符合预期。
- **关于类型闭合检查的修正**：eko 为动态类型，函数参数相加（如 `a+b`）builder 无法静态推导类型（`a/b` 走 `LOAD_GLOBAL` 参数槽、`type=UNKNOWN`），原校验把算术结果 UNKNOWN 判为错误会**误报**合法代码。已将 `ir_verifier.hpp::checkTypes` 放宽——算术/拼接结果允许 UNKNOWN，仅当结果类型已知却自相矛盾（如算术结果为 BOOL）才报错；比较/逻辑仍需 BOOL。放宽后 `test_feature_func.eko` 由误报转为通过，未定义寄存器检测不受影响。
- 三地址码正确（`dst = op(src1, src2)`）；类型标注 `[int]`/`[bool]` 正确闭合（与 7.3 的 INT 推断一致）。`if` 降格为 `GT [bool] + JUMP_IF_FALSE + JUMP`；数组字面量降格为 `NEW_ARRAY + SET_ELEM`。
- 新增开关默认关闭，**不影响**现有 vm / native 行为。

### 备注
- 主干 `Interpreter.hpp` 的 `run()` / `printGCStats()` 等存在**预存在编译错误**（属 05/06 进行中，与 T5 无关），T5 仅新增 `dumpIR` 与 include，未触碰这些路径。IR dump 链路已通过独立 TU 编译验证。
- 范围 5（NativeBackend 迁移到 IR）未做，按任务约定列为后续。
