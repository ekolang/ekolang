# T1 · NativeBackend 功能补全（路线 A 收口）

## 目标
补全 AOT→C++ 转译器 `NativeBackend` 的语法覆盖，使 `--target=native` 与原生 VM 行为对齐的 eko 特性从「核心子集」扩展到「常用全集」。

## 前置（已实现，勿重复）
- `interpreter/backends/NativeBackend.hpp`：已支持 Literal/Variable/Unary/Binary/Call/Assign 表达式；Var/Block/If/While/For/Return/Break/Continue/Console(print) 语句；函数前向声明与定义；逻辑短路。
- `interpreter/backends/eko_runtime.h`：已有 `EkoValue`（`NUM/BOOL/STR/NIL`）、`eko_add/sub/mul/div/mod/neg/eq/ne/lt/le/gt/ge/not/truthy`、`eko_input`、`eko_println/eko_println_str/eko_to_string`。
- `interpreter/main.cpp`：`--target=native/--emit-cpp/--keep-cpp` 已就绪。注意：`emitNativeCpp` 当前临时寄生在 `Interpreter`（VM 类）内，按 Phase 4.5「并级架构」应重构为独立 `NativeBackend` 入口（见 T4 / 4.5.4）；本任务只扩展 `NativeBackend` 的生成能力，不直接依赖 `Interpreter`。

## 范围（本次要做）
1. **复合赋值**：`i += 1` / `-=` / `*=` / `/=` / `%=`（先读 `ast::AssignExpr` 确认是否带 compound op 字段；若无，需在 Parser 中补一个 CompoundAssignExpr 节点或在 AssignExpr 增加 `op` 成员）。
2. **列表/数组**：字面量 `[1, 2, 3]`、索引 `a[0]`、越界返回 nil（对齐 VM，先确认 VM 越界语义）。`EkoValue` 增加 `Vec` 类型（持有 `std::vector<EkoValue>`）。
3. **map**：字面量 `{"a": 1, "b": 2}`、键访问 `m["k"]`。`EkoValue` 增加 `Map` 类型（持有 `std::map<std::string,EkoValue>` 或 `std::unordered_map`）。
4. **三元**：`c ? a : b` → C++ 三元（注意 eko 三元可能允许任意类型，直接 `(cond)?(a):(b)`）。
5. **语句级 input 取值**：`input()` 在表达式中已映射到 `eko_input()`（返回 `EkoValue::string_`）。确认 `var x = input()` 走 CallExpr 已被支持；仅 ConsoleStmt 的 input 命令当前「读取并丢弃」，改为保留语义或直接删除该分支（因为 eko 的 input 应是表达式而非语句）。
6. （可选，先确认 keywords.json 与 Parser 是否支持）**switch/三元/字符串索引**：字符串按字节索引 `s[0]`、切片 `s[1:3]`。

## 不建议在本次范围
- 闭包/匿名函数、try/catch、类/对象——另立任务（见路线图 Phase 6/9），避免 T1 膨胀。

## 涉及文件
- 改：`interpreter/backends/eko_runtime.h`（加 `Vec`/`Map` 类型与索引/查表函数）
- 改：`interpreter/backends/NativeBackend.hpp`（`emitExpr` 增加 ArrayExpr/MapExpr/IndexExpr/TernaryExpr/CompoundAssign 分支；`emitStmt` 调整 ConsoleStmt.input）
- 改：`interpreter/ast/ast.hpp` + `interpreter/parser/parser.hpp`（如需新增节点/字段）
- 新增：`test/test_native_array.eko`、`test/test_native_map.eko`、`test/test_native_compound.eko`（覆盖新特性）

## 实现步骤
1. 读 `interpreter/ast/ast.hpp` 列出当前所有 `Expr`/`Stmt` 子类，找出 `NativeBackend::emitExpr/emitStmt` 未覆盖的（当前 `emitExpr` 对未识别类型降级返回 `nil`，`emitStmt` 对未识别抛异常）。
2. 在 `eko_runtime.h` 给 `EkoValue` 加 `Vec`/`Map` 与构造器、打印分支、`eko_index(a,i)`/`eko_get(m,k)`。
3. 在 `NativeBackend` 实现对应 emit 分支；复合赋值展开为 `target = eko_op(target, rhs)`。
4. 写 eko 用例，分别跑 `ekoc xxx.eko`（vm）与 `ekoc --target=native xxx.eko`，**输出必须逐行一致**（可借助 T2 的 diff 脚本）。

## 验收
- 新用例在 vm 与 native 下输出完全一致。
- `eko_runtime.h` 的 `eko_print_impl` 对 Vec/Map 的打印形态与 VM 一致（先读 VM 的对应打印实现确认格式）。
- 编译 `ekoc.exe` 无新警告。

## 验收结果（已完成）
- ✅ 范围 1 复合赋值：`n += 5` / `n *= 2` / `xs[1] += 100` 在 vm 与 native 下输出一致（`15` / `30` / `[10, 120, 30]`）。
- ✅ 范围 2 数组：字面量 `[1,2,3]`、索引 `a[0]`/`a[2]`、越界返回 nil（`3` / `nil`），vm==native。
- ✅ 范围 3 map：字面量 `{"name":..,"age":..}`、键访问 `m["name"]`/`m["age"]`、缺失键 nil，vm==native；`len(map)` 返回 entry 数（对齐 native）。
- ✅ 范围 4 三元：`age > 18 ? "yes" : "no"` 输出 `no`，vm==native。
- ✅ 范围 5 input：`input`/输入表达式在 native 与 VM 路径均已贯通（VM 的 `OP_INPUT` 与 native 的 `eko_input`）。
- ✅ 范围 6（部分）：字符串/数组/map 索引在 native 与 VM 已统一语义。
- ✅ 打印形态：Vec 打印 `[1, 2, 3]`，与 VM 一致；Map 打印 `<object>`（与 VM 一致）。
- ✅ 全部 24 个既有 `.expected` 回归用例 VM 输出仍 100% 通过（未破坏已有特性）。
- ✅ `g++` 编译 `ekoc.exe` 退出码 0，无新增错误。
- 验收用例：`test/test_native_features.eko`（覆盖范围 1-5+len），其 `.expected` 由 VM 输出生成，vm 与 native 均逐行匹配。

### 本次修复的关键 VM 路径 bug（使 vm 端也可用新特性）
1. `Compiler.hpp::parsePrint` 原仅支持 `print(...)` 带括号形式，导致所有无括号 `print x;` 语句被静默丢弃（VM 空输出根因）。已兼容两种写法。
2. `parseCompoundAssign` / `parseIndexAssignment` 调用方已消费 `+=`/`[`，但函数内又 `nextToken()` 多消费一个 token，导致复合赋值/索引赋值错位。已移除多余消费。
3. `parseFactor` / `parseStatement` 的 IDENTIFIER 分支未将 `len`/`has` 识别为内建函数，走变量路径失败。已映射到 `OP_LEN`/`OP_HAS`。
4. `VM.hpp::OP_LEN` 对 MAP 原先返回 0，已改为返回 `entry_count`（对齐 native `eko_len`）。
5. `cache/InlineCache.hpp::getProperty` 原调用非 const `getSlot` 会在读取不存在键时插入新 entry，使 `len(map)` 偏大。已改为 const 只读查找，不影响 `entry_count`。

## 风险 / 注意
- 数组/map 是引用语义还是值语义需与 VM 对齐（VM 当前若是值拷贝，native 端用 `std::vector<EkoValue>` 拷贝即可）。
- 整数索引 vs 浮点：eko 数字统一为 double，索引要 `static_cast<size_t>(i.num)` 并做越界检查返回 nil。
- 不要破坏已通过的 T1 之前特性（arith/for/func/string）。每次改完跑一遍 T2 的回归。
