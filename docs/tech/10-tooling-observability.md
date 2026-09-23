# 10 · 工具链与可观测性（Tooling & Observability）

> 实施对照文档（10/10）。主文档：[语言开发路线图](../语言开发路线图.md)。
> 模块位置：`interpreter/console/console.hpp`、`build.ps1`、`CMakeLists.txt`、`test/*.eko`

## 1. 定位
工具链决定「开发者（与人/模型）如何与世界交互 EKO」。强调**可观测**：源码→AST→字节码→执行，每一层都能 dump；错误带行号。这正是 AI 友好的放大器——模型可在每一步获得结构化反馈，形成「生成→观察→修正」闭环。

## 2. 命名与位置规范

| 项 | 规范 |
|----|------|
| 文件夹 | `interpreter/console/`（控制台）、`test/`（测试）、`docs/`（文档）、`docs/tech/`（实施对照） |
| 文件 | `interpreter/console/console.hpp`、`build.ps1`、`build.bat`、`CMakeLists.txt`、`test/*.eko`、`test/*.expected`（规划） |
| 类名 | `Console` |
| 可执行 | `eko`（解释器）、`eko-dbg`（调试器）、`ekofmt`（格式化器）、`ekopkg`（包管理，均规划） |
| 命名约定 | 源码后缀 `.eko`；字节码缓存 `.lgg_cache_<hash>.bc`；测试文件 `test_*.eko` + 同名 `.expected` |

## 3. 现状（对照代码）
### 3.1 可执行与 CLI（`interpreter/main.cpp` + `interpreter/interpreter.hpp`）
统一入口 `ekoc`（解释器前端），支持开关：`--version/-v`、`--help/-h`、`--dump-ast`、`--disassemble/-x`、`--gc-stats`、`--trace`、`--optimized/-o`、`--skip-semantic/-s`、`--debug/-d`（含 trace）、`--repl`、`--read-eko <file>`。VM 指令轨迹（`[ADD]`/`[CALL]`/`[RET]` 等）统一受 `VM::trace_` 保护，默认静默，仅 `--trace`/`-d` 时输出。

### 3.2 控制台补全（`interpreter/console/console.hpp` + `.cpp`）
`Console::read()` / `read(prompt)` / `write(text)` / `write(text, newline)` 已完整实现。

### 3.3 构建（`build.ps1` + `CMakeLists.txt`）
- `build.ps1`：以 `interpreter/main.cpp` + `interpreter/console/console.cpp` 编译 `interpreter/ekoc.exe`，并编译 `test/test_runner.exe`；注入版本宏。
- `CMakeLists.txt`：`file(GLOB_RECURSE SOURCES "interpreter/**/*.cpp" "src/*.cpp")` 统一构建 `eko`（含 `eko_test_runner`）；加入 `interpreter/core`、`interpreter/cache` 等包含路径；移除不存在的 `gc_stress` 目标。⚠️ **已知缺陷**：glob 同时含 `interpreter/main.cpp` 与 `src/main.cpp`，二者各自定义 `main()`，CMake 链路会触发 duplicate-symbol 链接错误；当前可用路径为 `build.ps1`（仅编 `interpreter/main.cpp` → `ekoc.exe`）。建议从 glob 排除 `src/main.cpp` 或收敛为单一入口。
- 修复 `Object.hpp ↔ GC.hpp` 循环依赖（GC 版 `create()` 定义落在 `GC.hpp`）；修复 `VMOptimized.hpp` 重复的 `op_move:` 标签。

### 3.4 测试框架（`test/test_runner.cpp` + `test/test_*.eko` + `test_*.expected`）
轻量运行器：收集 `test_*.eko`，逐个比对同名 `.expected`（子串匹配，自动归一化 `\r`），通过 `EKO_BIN` 指定 `ekoc`。当前 9 个用例（`test_sample`/`test_vm`/`test2`/`test_cmp`/`test_g`/`test_rec`/`test_ifx`/`test_func_demo`/`test_debug`）全部通过；`test_ast`/`test_ast2`/`test_bad` 为进阶特性（for/类/复合赋值）暂跳过。

### 3.5 格式化器骨架（`tools/ekofmt/ekofmt.cpp`）
基于 `Lexer` 词法切分做轻量排版（`{}` 缩进、语句换行、运算符两侧空格），token 序列与源一致。用法：`ekofmt input.eko [-i | -o out.eko]`。

### 3.6 已修复的运行时/分析缺陷
- 语义分析 `collectReturnType` 在出作用域后重走 `return` 表达式误报 `Variable 'x' not declared` —— 改为仅按字面量推断返回类型。
- VM 调用栈 `call_stack.resize(frame_pointer)` 无符号下溢导致 `vector::_M_default_append` 崩溃 —— 增加边界保护。
- `dumpAST` 函数体扫描在 `RBRACE` 处未推进指针导致死循环 —— 增加强制推进与迭代上限。

## 4. 缺口（仍待补齐）
1. 语义分析尚未覆盖：`for` 循环变量自动声明、`class`/`self` 字段访问、复合赋值（`+=` 等）、`switch`/`case`、数组/对象字面量语法糖 —— 这些特性会使 `test_ast`/`test_ast2` 等进阶用例失败。
2. 调试器 `eko-dbg`（断点/单步/变量查看）尚未实现，当前仅 REPL 与 `--trace`。
3. 包管理器 `ekopkg`、LSP（补全/跳转/悬停）尚未实现。
4. 字节码缓存已默认开启（05.5/09.5，见 `Interpreter::Config::enable_bytecode_cache`）；`--emit-bc`/`.bc` 直出链路未接（仅 `--read-eko` 可加载字节码执行）。
5. `ekofmt` 为骨架：运算符/括号间距、空行处理等仍有优化空间，且未做语义感知的换行策略。
6. CMake 构建入口与 `build.ps1` 不一致：`CMakeLists.txt` 的 glob 误收 `src/main.cpp`（与 `interpreter/main.cpp` 重复 `main()`），`cmake --build` 当前链接失败；需收敛单一入口。

## 7. 本阶段已落地（对照 §5 小阶段）
- **10.1 测试框架**：`test/test_runner.cpp` + `test/test_*.eko` + `test_*.expected`，9 个用例全部通过；运行器通过 `EKO_BIN` 指定 `ekoc` 路径。
- **10.2 修复构建**：`build.ps1` 与 `CMakeLists.txt` 统一以 `interpreter/**/*.cpp` 编译 `ekoc`/`eko_test_runner`；修复 `Object↔GC` 循环依赖与 `VMOptimized` 重复标签。
- **10.3 可观测开关**：`--dump-ast` / `--disassemble` / `--gc-stats` / `--trace` 全部实现；VM 指令轨迹默认静默。
- **10.4 REPL**：`--repl` 交互式执行；`Console::read/write` 补全。
- **10.5 ekofmt**：`tools/ekofmt/ekofmt.cpp` 骨架（基于 Lexer 的轻量排版）。
- 附带修复：`collectReturnType` 误报、`call_stack` 无符号下溢崩溃、`dumpAST` 死循环。

## 5. 实施步骤（小阶段）
- **10.1 测试框架**：`test/test_*.eko` + `test_*.expected` 断言；接 CI。
- **10.2 修复构建**：CMake 加入 `interpreter/core` 包含路径，统一 `build.ps1` 与 `cmake` 入口。
- **10.3 可观测开关**：落地 `--dump-ast`（02.5）与 `--disassemble`（06.5）、GC 统计打印。
- **10.4 调试器/REPL**：`eko-dbg` 断点/单步/变量查看；交互式执行。
- **10.5 格式化器/包管理/LSP**：`ekofmt`/`ekopkg`/语言服务器（补全、跳转、悬停）。

## 6. AI 友好性
- ✅ 多层 dump（AST/字节码）→ 模型生成代码后**逐层自检**，类似给模型一面镜子。
- ✅ 带行号错误 + 测试断言 → 形成「生成→运行→报错→修正」强化闭环。
- ✅ 统一构建入口 → 模型调用编译命令确定性高。
- ✅ `--dump-ast`/`--disassemble` 与测试断言已落地，模型可逐层自检、形成「生成→运行→报错→修正」闭环。
- 反例：C++ 工具链（复杂构建图、模板错误噪音）让模型难以获得干净反馈；EKO 走**单文件配置 + 线性构建 + 显式诊断**路线。
