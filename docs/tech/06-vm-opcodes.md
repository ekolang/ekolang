# 06 · 虚拟机与指令集（VM & Opcodes）

> 实施对照文档（6/10）。主文档：[语言开发路线图](../语言开发路线图.md)。
> 模块位置：`interpreter/vm/VM.hpp` `VMBase.hpp` `VMOptimized.hpp`、`interpreter/core/Opcode.hpp`

## 1. 定位
寄存器式 VM 执行字节码。指令集**小而正交、语义显式**——每条指令做一件事、无隐式副作用，是 AI 友好的运行层：模型推理「这段代码跑起来会怎样」时无需猜测未言明的语义。

## 2. 命名与位置规范

| 项 | 规范 |
|----|------|
| 文件夹 | `interpreter/vm/`（虚拟机）、`interpreter/core/`（指令集） |
| 文件 | `interpreter/vm/VM.hpp`、`interpreter/vm/VMBase.hpp`、`interpreter/vm/VMOptimized.hpp`、`interpreter/core/Opcode.hpp` |
| 类名 | `VM`、`VMBase`、`VMOptimized`、`CallFrame` |
| 枚举 | `Opcode`（指令集）、`Opcode::Op` |
| 命名约定 | 指令枚举 `OP_XXX` 全大写；类 PascalCase；帧结构 `CallFrame` |

## 3. 现状（对照代码）
- `Opcode.hpp`：采用**分组编码**（`0x00`/`0x10`/`0x20`/…/`0x90` 字节块），共 **48 条**指令（`OP_COUNT` 为 `VMOptimized` computed-goto 分发表的哨兵，非真实指令）。实际定义（按编码块）：
  - `0x00`：`OP_NOP`
  - `0x10`：`OP_LOAD_CONST`/`OP_LOAD_GLOBAL`/`OP_STORE_GLOBAL`/`OP_LOAD_LOCAL`/`OP_STORE_LOCAL`/`OP_MOVE`
  - `0x20`：`OP_ADD_INT`/`OP_SUB_INT`/`OP_MUL_INT`/`OP_DIV_INT`/`OP_MOD_INT`/`OP_NEG_INT`（曾经的 `OP_ADD_FLOAT..OP_NEG_FLOAT` 死代码组已于 2026-10 删除，05 号报告 #16；`0xCE`/`0xCF` 预留超级指令 `OP_LOADI`/`OP_ADDK`）
  - `0x30`：`OP_EQ`/`OP_NE`/`OP_LT`/`OP_LE`/`OP_GT`/`OP_GE` 及 `OP_AND`/`OP_OR`/`OP_NOT`
  - `0x40`：`OP_JUMP`/`OP_JUMP_IF_TRUE`/`OP_JUMP_IF_FALSE`/`OP_LOOP`
  - `0x50`：`OP_CALL`/`OP_RETURN`/`OP_PUSH`/`OP_POP`
  - `0x60`：`OP_NEW_OBJECT`/`OP_GET_FIELD`/`OP_SET_FIELD`/`OP_NEW_ARRAY`/`OP_GET_ELEM`/`OP_SET_ELEM`/`OP_LEN`
  - `0x70`：`OP_PRINT`/`OP_INPUT`/`OP_HALT`
  - `0x80`：`OP_CONCAT`/`OP_INDEX`
  - `0x90`：`OP_HAS`（7.4 容器区分）
  - `0xD0`：`OP_CAP`（2026-10-17，06 报告 L1：`cap(x)` 读 `ArrayObject::capacity` 已分配槽位数，不再编成 `OP_LEN`；STRING 返回 length、map/chan/非容器返回 0。native 侧对应 `eko_runtime.h` 的 `eko_cap`，两边必须同步改。分发表 `VMOptimized` 的 `op_cap`，`VM.hpp` 也有同名 case）
  - `0xE0`：`OP_NATIVE3`（2026-10-17，06 报告 L14/L15：`OP_NATIVE1`/`OP_NATIVE2` 的三实参同族版，形状恒 6 字节 `op dst arg0 arg1 arg2 nameIdx(2)`。目前只有 `regex_replace` 走这档；VM 侧 `op_native3` 直接进 `stdlibCall`（数学表没有 3 参档），native 侧编译成 `eko_regex_replace`。名字清单的唯一来源是 `Builtins.hpp` 的 `ekoStdlibArity`。`VMOptimized` 的 `op_native1/2` 在 libm 表未命中时也转 `stdlibCall`（1 参 `json_parse`/`json_stringify`，2 参 `regex_match`/`regex_search`/`regex_find`））
  注：早期文档提及的 `OP_IMPORT`/`OP_CONST`/`OP_READ`/`OP_WRITE`/`OP_CLEAR`/`OP_PROMPT`/`OP_LOG` **均不存在**；`console` 命令（read/write/clear/prompt/log）由语义/编译阶段展开，不对应独立 opcode。
- `VMBase.hpp`：抽象接口 `load/run/stop/setGlobal/getGlobal`。
- `VM.hpp`：256 寄存器、`globals`、`CallFrame` 调用栈；`run()` 大 `switch` 解释；接入 `GC`、`InlineCache`、`PropertyCache`；已实现 `GET_FIELD`/`SET_FIELD`/`NEW_OBJECT`/`NEW_ARRAY`/`GET_ELEM`/`SET_ELEM`/`LEN`/`CONCAT`/`MOD_INT`/`INPUT`/`INDEX` 等指令及 `valueToString` 辅助。
- `VMOptimized.hpp`：computed-goto 分发（`goto *dispatch_table[op]`），`dispatch_table` 已指向全部真实指令 case；指令集与 `VM.hpp` 对齐。
- `OP_CALL`/`OP_RETURN`/`OP_LOAD_LOCAL`/`OP_STORE_LOCAL`（函数调用与局部变量指令）**已实现执行路径**：实参由 `OP_PUSH` 压入 `call_stack`，`OP_CALL` 跳转 `function_table[fnIdx].entry` 并保存/清零寄存器窗口，`OP_LOAD_LOCAL`/`OP_STORE_LOCAL` 按绝对 `frame_pointer+slot` 访问局部槽，`OP_RETURN` 恢复调用者寄存器窗口并写回返回值（详见缺口 1、6.2）。

## 4. 缺口
1. ~~函数调用与局部变量指令无执行分支 → 函数不能真正运行。~~ → 【已完成】6.2：`OP_CALL`/`OP_RETURN`/`OP_LOAD_LOCAL`/`OP_STORE_LOCAL` 已实现，`VM.hpp` 与 `VMOptimized.hpp` 的调用约定（寄存器窗口保存/恢复）已对齐，并通过表达式内多调用、递归端到端测试。
2. ~~对象/数组/字段指令未实现。~~ → 【已完成】6.1：`GET_FIELD`/`SET_FIELD`/`NEW_OBJECT`/`NEW_ARRAY`/`GET_ELEM`/`SET_ELEM`/`LEN`/`CONCAT`/`MOD_INT`/`INPUT`/`INDEX` 均已实现并单测通过。
3. ~~`VMOptimized` 未落地。~~ → 【已完成】：computed-goto 分发，指令集与 `VM.hpp` 对齐并通过 `MOD_INT` 单测。
4. ~~无 `--disassemble` 反汇编输出。~~ → 【已完成】6.5：`Interpreter::disassemble()` + `src/main.cpp` 的 `-x`/`--disassemble` 选项。

## 5. 实施步骤（小阶段）
- **6.1 指令补全**：【已完成】对象/数组/字段/`CONCAT`/`栈操作`（详见缺口 2）。
- **6.2 调用约定**：【已完成】`OP_CALL`/`OP_RETURN`/`OP_LOAD_LOCAL`/`OP_STORE_LOCAL` 实现，`VM.hpp`/`VMOptimized.hpp` 寄存器窗口保存/恢复对齐（详见缺口 1）。
- **6.3 内建注册**：`print/input` 走统一 `OP_CALL`（保留 `OP_PRINT` 作快路径）。【待做】
- **6.4 尾调用优化**：尾位置 `OP_CALL` 复用帧。【待做】
- **6.5 反汇编**：【已完成】`--disassemble` 输出可读指令流（详见缺口 4）。

## 6. AI 友好性
- ✅ 显式、正交指令 → 模型可「心智模拟」执行，预测输出。
- ✅ `--disassemble` 提供**人类与模型共享的执行视图**。
- ✅ 函数指令已执行，`VM.hpp` 与 `VMOptimized.hpp` 调用约定对齐，含函数/递归程序可被模型稳定验证运行语义。
- 反例：C++ 的未定义行为（UB）使同一代码在不同优化下结果不同，模型无法稳定预测；EKO 字节码**语义确定、无 UB**。
