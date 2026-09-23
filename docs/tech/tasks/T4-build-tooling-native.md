# T4 · 构建 / 工具链与原生开发者体验

## 目标
让「原生编译模式」在构建与日常使用上更顺手：一键 `build-native`、错误可定位、默认目标可配置，并修掉 PowerShell 路径等易踩坑。

## 前置
- `build.ps1`：用 `g++ -std=c++17 -O2 -Iinterpreter ...` 单文件编译 `main.cpp + console.cpp` 出 `interpreter/ekoc.exe`。**注意**：当前脚本不检查 g++ 退出码，编译失败会保留旧 exe 仍打印「完成」——本任务可顺手修掉。
- `eko.ps1`：已有 `-Repl`/`-NoCache`/`-Native`（映射 `--target=native`）。
- `interpreter/main.cpp`：`--target=native` 内部调 `g++ -std=c++17 -O2 -Iinterpreter/backends -o <base>.native.exe <base>.gen.cpp`。

## 范围
1. **并级重构（关键）**：将 `Interpreter::emitNativeCpp` 从 VM 类移出——改为顶层驱动（`main.cpp` 的 `Compiler`/`Driver`）在 `--target=native` 时直接调用**共享前端**（`Lexer`+`Parser`）→ `backends::NativeBackend::generate` → `g++`。使 `native` 与 `vm` 成为平级后端，互不嵌套、互不借用内部状态（对齐 Phase 4.5「并级关系」）。
2. **`eko.ps1 build-native <file>`**：语义等价于 `ekoc <file> --target=native`，但增加：
   - 编译失败时不删除 `.gen.cpp`，并高亮 g++ 报错；
   - 支持 `-KeepCpp` 保留中间文件；
   - 支持 `-Run` 默认即运行，`-EmitOnly` 只生成 cpp。
3. **错误可定位**：驱动层调 `g++` 失败（`rc != 0`）时，把 g++ 的 stderr 透传给用户（当前只打印「C++ 编译失败」）。建议用 `popen` 或把 g++ 输出重定向到临时文件再 `type` 出来；并将 g++ 报的 `foo.gen.cpp:行:列` 映射到 eko 源码行（可选，进阶）。
4. **默认目标可配置**：读环境变量 `EKO_DEFAULT_TARGET`（vm/native），驱动层在无 `--target` 时使用它。
5. **`build.ps1` 健康检查**：编译后检查 g++ 退出码，非 0 直接报错退出，不打印「=== 完成 ===」。
6. **`.gitignore`**：追加 `*.native.exe`、`*.gen.cpp`、`test/bench_cpp.exe`。

## 涉及文件
- 改：`eko.ps1`（加 `build-native` 子命令与 `-KeepCpp`/`-EmitOnly`）
- 改：`interpreter/main.cpp`（驱动层：按 `--target` 选择并级后端；透传 g++ 错误；读 `EKO_DEFAULT_TARGET`）
- 改：`interpreter/Interpreter.hpp`（移除寄生式 `emitNativeCpp`，VM 后端不再持有 native 逻辑）
- 新增/改：`interpreter/Compiler.hpp`（或 `main.cpp` 驱动层，按 `--target` 实例化 `VMBackend` 或 `NativeBackend`）
- 改：`build.ps1`（检查编译退出码）
- 改：`.gitignore`（忽略原生产物）

## 实现要点
- `eko.ps1` 用参数集 `$args` 透传：`& $ekoc $Source --target native @extras`。
- `main.cpp` 调 g++ 建议改为捕获输出：`std::string cmd = "... 2> ekoc_native_err.txt"; system(cmd);` 再读文件打印；或 `system((cmd + " 2>&1").c_str())` 但需避免与 stdout 混。
- `EKO_DEFAULT_TARGET` 用 `std::getenv`。

## 验收
- `.\eko.ps1 build-native test\probe_speed_arith.eko` 一键产出并运行原生 exe。
- 故意写错 eko 源码导致生成非法 C++ 时，用户能看到 g++ 真实报错（含 `.gen.cpp` 行号）。
- `build.ps1` 在 g++ 失败时不再谎报完成。

## 风险 / 注意
- `eko.ps1` 的路径分隔用 `test\...`（Windows）；若未来跨平台需调整，本任务先只保证 Windows。
- 不要破坏现有 `-Repl`/`-NoCache` 行为。
- g++ 路径：依赖 PATH 中的 mingw；若用户换工具链，`-Iinterpreter/backends` 需仍有效（runtime 头在该目录）。
