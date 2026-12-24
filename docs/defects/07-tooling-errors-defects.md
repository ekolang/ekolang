# 工具链与错误处理设计缺陷报告

> 分析日期：2026-10-11
> 分析范围：ekolang 工具链（ekoc/ekofmt/CI 脚本）、错误消息质量、构建系统、测试框架
> 对照基准：Go 工具链（cmd/go, cmd/gofmt, cmd/vet, cmd/pprof）、Rust 工具链（cargo, rustfmt, clippy, rust-analyzer）

---

## 缺陷清单（按严重程度排序）

### 1. VM 运行期错误消息过于笼统，缺乏具体诊断信息

**严重程度：高**

**位置：**
- `interpreter/vm/VMOptimized.hpp:2271` — `error_message = "defer 只能出现在函数体内"`
- `interpreter/vm/VMOptimized.hpp:2315` — `_eko_diag << "运行期错误: 协程调度器没有启用，go 语句无法启动新协程。"`
- `interpreter/vm/VM.hpp:728,753,792,851,866,896,1228,1246,1266,1291,1339` — 11 处 `error_message = "运行期错误"`
- `interpreter/vm/VMOptimized.hpp:3375,3379` — `RE_RUNTIME: ` 前缀的异常消息

**问题描述：**

VM 后端的错误消息存在两个极端：
1. **过度笼统**：11 处（VM.hpp）和 26 处（VMOptimized.hpp）只写 `"运行期错误"` 而不说明具体原因。用户看到这四个字无法判断是栈溢出、类型错误、还是函数不存在。
2. **不一致**：部分错误有详细消息（如 `"运行期错误: 试图调用一个不是函数的值"`），部分只有 `"运行期错误"`。

与 Go/Rust 对照：
- Go 的运行时错误总是包含具体信息（如 `runtime error: index out of range [5] with length 3`）
- Rust 的 panic 消息包含错误类型、位置和修复建议

**改进建议：**
- 为每种运行期错误定义结构化的错误码和消息模板
- 统一格式：`运行期错误 [错误码]: 具体描述 | 位置: 函数名/行号`
- 参考 Go 的 `runtime error:` 前缀和 Rust 的 `thread 'main' panicked at:` 格式

---

### 2. 非优化 VM（VM.hpp）仍泄漏 opcode 名到用户可见错误

**严重程度：高**

**位置：**
- `interpreter/vm/VM.hpp:719` — `std::cerr << "OP_CALL: unknown function #" << (int)fnIdx`
- `interpreter/vm/VM.hpp:741` — `std::cerr << "OP_CALL: arity mismatch (expected "`
- `interpreter/vm/VM.hpp:842` — `std::cerr << "OP_CALL_VALUE: non-integer function index"`
- `interpreter/vm/VM.hpp:857` — `std::cerr << "OP_CALL_VALUE: unknown function #"`
- `interpreter/vm/VM.hpp:1235` — `std::cerr << "OP_METHOD_CALL: bad function index #"`

**问题描述：**

文档 `doc/error-message-quality.md` 明确将 opcode 名列为「硬性禁止项」，但这 5 处仍在使用 `OP_CALL` / `OP_CALL_VALUE` / `OP_METHOD_CALL`。虽然当前 `use_optimized_vm` 默认 `true` 且没有关闭路径，但这是真实的债务：一旦有人添加 `--no-optimized` 开关，这些泄漏会立即暴露给用户。

`verify_errmsg.py` 的源码护栏只扫描 `VMOptimized.hpp`，不扫描 `VM.hpp`，所以这条债务不会被测试发现。

**改进建议：**
- 将 VM.hpp 的 5 处错误消息改为用户友好的中文描述（与 VMOptimized.hpp 保持一致）
- 或者删除不可达的 VM.hpp（如果确定不再使用）
- 扩展 `verify_errmsg.py` 的源码护栏覆盖 `VM.hpp`

---

### 3. native 后端缺乏完整的语义检查，错误定位依赖 g++ 输出

**严重程度：高**

**位置：**
- `interpreter/backends/NativeBackend.hpp:65-80` — 注释说明「以前 native 只共用 Lexer，不跑 SemanticAnalyzer」
- `interpreter/main.cpp:138-189` — `reportNativeGxxAsEkoErrors()` 函数
- `doc/error-message-quality.md` §5 遗留项 L1

**问题描述：**

native 后端历史上不运行语义分析器，导致：
1. 变量未声明、`break` 不在循环内等错误一路漏到 g++
2. 用户看到的是 `.gen.cpp` 的行号，与 `.eko` 源码没有映射
3. 需要 `reportNativeGxxAsEkoErrors()` 做脆弱的字符串匹配来「翻译」g++ 错误

虽然后来补了部分语义检查（`NativeBackend.hpp:65-80` 注释提到「复用 VM 的 SemanticAnalyzer」），但：
- 翻译逻辑仍是字符串匹配，覆盖不全
- 翻译出的提示不带行列号
- 文档明确标记为「过渡措施」

与 Go/Rust 对照：
- Go 的 `go build` 直接报告源文件行列号
- Rust 的 `cargo build` 直接报告源文件行列号，且错误信息包含修复建议

**改进建议：**
- 在 native 前端完整接入 `SemanticAnalyzer`（与 VM 共享同一份实现）
- 错误信息直接带 eko 源码的行列号
- 删除 `reportNativeGxxAsEkoErrors()` 的字符串匹配逻辑

---

### 4. VM 侧括号不闭合时静默跳过，程序看起来成功执行

**严重程度：高**

**位置：**
- `test/verify_errmsg.py:327-339` — 三条测试用例 `lparen_unclosed_SILENT` / `brace_unclosed_SILENT` / `bracket_unclosed_SILENT`
- `doc/error-message-quality.md` §5 遗留项 L2

**问题描述：**

VM 的 parser 对未闭合的 `(` / `{` / `[` 过于宽松，导致：
- 程序**看起来成功跑完了**（rc=0）
- 实际**一行都没执行**
- 无任何错误输出

这比「文案难看」严重得多：用户会怀疑自己的代码，不会怀疑编译器。native 后端的 parser 能正确报错，但 VM 不能。

**改进建议：**
- 在 VM 的 parser 中添加括号匹配检查
- 或者词法器在遇到未闭合字符串/括号时产生 ERROR token
- 修复后更新 `verify_errmsg.py` 的三条测试用例（它们当前钉住的是错误行为）

---

### 5. 缺少统一的工具链入口（`eko` 命令）

**严重程度：中**

**位置：**
- `tools/ci_check.py` — 调用 `run_all_expected.py` / `diff_backends.py` / `verify_expected_manifest.py`
- `test/run_gate_all.py` — 聚合多个 `verify_*.py` 脚本
- `tools/check_build_freshness.py` — 独立的构建新鲜度检查
- `tools/verify_with_freshness.py` — 新鲜度 + 测试的包装

**问题描述：**

ekolang 的工具分散在多个 Python 脚本中，没有统一入口：
- 构建：`build.bat` / `build.ps1` / `cmake`（三条路径）
- 测试：`run_all_expected.py` / `run_gate_all.py` / `ci_check.py`（三个入口）
- 验证：10+ 个 `verify_*.py` 脚本
- 格式化：`ekofmt`（独立可执行文件）

与 Go/Rust 对照：
- Go：`go build` / `go test` / `go vet` / `go fmt` / `go pprof`（统一入口）
- Rust：`cargo build` / `cargo test` / `cargo clippy` / `cargo fmt` / `cargo doc`（统一入口）

用户需要记住多个脚本名称和参数，学习曲线陡峭。

**改进建议：**
- 创建统一的 `eko` 命令行工具（可以是 Python 脚本或编译后的二进制）
- 提供 `eko build` / `eko test` / `eko fmt` / `eko verify` 子命令
- 或者提供 `Makefile` / `justfile` 作为统一入口

---

### 6. 构建系统不支持增量构建和交叉编译

**严重程度：中**

**位置：**
- `CMakeLists.txt:16` — `file(GLOB_RECURSE SOURCES ...)` 不支持增量构建
- `CMakeLists.txt` — 没有 `install()` 目标
- `build.bat` / `build.ps1` — 全量编译，无增量支持

**问题描述：**

1. **GLOB_RECURSE 问题**：新增源文件后必须重新运行 `cmake`，否则新文件不会被编译。这在大型项目中是常见痛点。
2. **无增量构建**：`build.bat` 每次都重新编译所有 `.cpp` 文件，即使只有一个文件改动。
3. **无交叉编译支持**：没有 toolchain 文件，无法轻松切换到其他目标平台。
4. **无安装目标**：没有 `install()` 规则，用户无法通过 `make install` 安装 ekoc。

与 Go/Rust 对照：
- Go：`go build` 自动增量编译，缓存编译结果
- Rust：`cargo build` 自动增量编译，支持 `cargo install`

**改进建议：**
- 使用 `configure_file()` 或 `aux_source_directory()` 替代 `GLOB_RECURSE`
- 或者提供 `build.bat` 的增量版本（只编译改动过的文件）
- 添加 `install()` 目标
- 提供 CMake toolchain 文件示例

---

### 7. ekofmt 只是骨架实现，不保证语义保持

**严重程度：中**

**位置：**
- `tools/ekofmt/ekofmt.cpp:1-149` — 完整实现只有 149 行
- `tools/ekofmt/ekofmt.cpp:10-11` — 注释「不保证 100% 语义保持，但 token 序列与原始一致」

**问题描述：**

ekofmt 的当前实现：
1. 只做 token 级别的空白调整，不解析 AST
2. 不处理注释（注释可能丢失或错位）
3. 不保证复杂表达式的格式化正确性
4. 没有配置文件（如 `.ekofmt.toml`）
5. 没有 `--check` 模式（只检查不修改）

与 Go/Rust 对照：
- Go 的 `gofmt`：完整的 AST 级格式化，保证语义不变，有 `--check` 模式
- Rust 的 `rustfmt`：完整的 AST 级格式化，支持 `rustfmt.toml` 配置，有 `--check` 模式

**改进建议：**
- 基于 AST 实现格式化（复用 `parser/` 的解析器）
- 添加 `--check` 模式
- 支持配置文件
- 添加测试：格式化后再解析，比较 AST 是否相同

---

### 8. 测试框架依赖正则解析文本输出，格式变化会静默误解析

**严重程度：中**

**位置：**
- `tools/ci_check.py:301-342` — `RE_BUCKET` / `RE_BOTH_SUM` / `RE_CASE_LINE` / `RE_LANE_CELL` 正则
- `tools/ci_check.py:407-462` — `parse_run_all()` 函数
- `tools/ci_check.py:518-555` — `parse_diff_progress()` / `parse_diff_report()` 函数

**问题描述：**

`ci_check.py` 通过正则解析 `run_all_expected.py` 和 `diff_backends.py` 的文本输出：
1. 输出格式一改，正则就会失配
2. 失配时返回 `None`，触发「找不到汇总行」错误
3. 但如果是部分失配（如某些行格式变了），可能静默解析出错误的数据

文档 `tools/ci_check.py` 自己承认了这一点：
> 「两个 runner 都只输出人类可读文本，没有 `--json`（本脚本已列 P1）。所以本脚本只能正则解析……格式一改就会静默误解析」

与 Go/Rust 对照：
- Go 的 `go test -json` 输出结构化 JSON
- Rust 的 `cargo test --format json` 输出结构化 JSON

**改进建议：**
- 为 `run_all_expected.py` 和 `diff_backends.py` 添加 `--json` 输出选项
- 或者使用 `subprocess` 直接调用 Python 模块，获取结构化数据

---

### 9. 缺少代码覆盖率度量

**严重程度：中**

**位置：**
- 整个代码库没有覆盖率相关的配置或脚本
- `test/coverage_audit.py` 存在但只是审计 `.expected` 文件的覆盖情况，不是代码覆盖率

**问题描述：**

ekolang 没有代码覆盖率度量：
1. 不知道哪些代码路径被测试覆盖
2. 不知道哪些错误处理分支从未被执行
3. 无法量化测试完备性

与 Go/Rust 对照：
- Go：`go test -cover` 自动生成覆盖率报告
- Rust：`cargo tarpaulin` 或 `cargo llvm-cov` 生成覆盖率报告

**改进建议：**
- 使用 `gcov` / `llvm-cov` 收集覆盖率数据
- 添加 `test/coverage_report.py` 脚本生成 HTML 报告
- 在 CI 中设置覆盖率阈值（如 70%）

---

### 10. 缺少 flaky test 检测机制

**严重程度：中**

**位置：**
- `tools/ci_check.py` — 只跑一次测试，不检测 flaky
- `test/run_gate_all.py` — 只跑一次测试，不检测 flaky

**问题描述：**

ekolang 的测试框架没有 flaky test 检测：
1. 某些测试可能有时通过、有时失败（如依赖时间、随机数、并发）
2. 单次运行无法发现这类问题
3. CI 报告的数字可能不可复现

与 Go/Rust 对照：
- Go：`go test -count=10` 可以重复运行检测 flaky
- Rust：`cargo test -- --test-threads=1` + 自定义 harness 可以检测 flaky

**改进建议：**
- 在 `ci_check.py` 中添加 `--repeat N` 选项，重复运行测试
- 或者在 CI 配置中定期重复运行关键测试

---

### 11. 缺少性能分析工具（profiler）

**严重程度：中**

**位置：**
- `test/bench_ekovalue.py` — 存在但只是简单的基准测试
- `test/bench_cpp.cpp` — C++ 级别的基准测试

**问题描述：**

ekolang 没有集成性能分析工具：
1. 用户无法直接分析 eko 程序的性能瓶颈
2. 需要通过外部工具（如 `perf` / `VTune`）分析 ekoc.exe
3. 没有针对 eko 语言的专用 profiler

与 Go/Rust 对照：
- Go：`go tool pprof` 集成 CPU/内存/阻塞分析
- Rust：`cargo bench` + `perf` / `flamegraph` 集成

**改进建议：**
- 添加 `ekoc --profile` 选项，输出性能数据
- 或者提供 `eko profile` 子命令，使用 `perf` / `VTune` 分析

---

### 12. 缺少调试器支持

**严重程度：中**

**位置：**
- `interpreter/main.cpp:102-103` — `--debug` 和 `--trace` 选项
- `interpreter/vm/VMOptimized.hpp` — `trace_` 成员变量

**问题描述：**

ekolang 的调试支持非常有限：
1. `--trace` 只输出指令轨迹，不能单步执行
2. `--debug` 只输出详细日志，不能设置断点
3. 没有 DWARF 调试信息，无法用 `gdb` / `lldb` 调试

与 Go/Rust 对照：
- Go：`delve` 调试器支持断点、单步、变量查看
- Rust：`gdb` / `lldb` 支持 Rust 语言的调试

**改进建议：**
- 生成 DWARF 调试信息（`-g` 编译选项）
- 或者实现简单的 REPL 调试器

---

### 13. 缺少包管理器

**严重程度：中**

**位置：**
- `interpreter/Interpreter.hpp:90-100` — `loadModule()` 只支持本地文件路径
- `doc/error-message-quality.md` — `import` 语句的加载逻辑

**问题描述：**

ekolang 的模块系统只支持本地文件路径：
1. `import "gc"` 只能加载 `./gc.eko`
2. 没有版本管理
3. 没有依赖解析
4. 没有包索引

与 Go/Rust 对照：
- Go：`go.mod` + `go.sum` 管理依赖，`go get` 安装包
- Rust：`Cargo.toml` + `Cargo.lock` 管理依赖，`cargo add` 添加包

**改进建议：**
- 设计 `ekoproj.toml` 或 `eko.mod` 文件
- 实现包索引（可以是简单的 Git 仓库）
- 添加 `eko get` / `eko install` 命令

---

### 14. 缺少语言服务器（LSP）支持

**严重程度：低**

**位置：**
- 整个代码库没有 LSP 相关的实现

**问题描述：**

ekolang 没有语言服务器支持：
1. 编辑器只能提供语法高亮，不能提供智能提示
2. 没有跳转定义、查找引用功能
3. 没有实时错误检查

与 Go/Rust 对照：
- Go：`gopls` 官方语言服务器
- Rust：`rust-analyzer` 社区语言服务器

**改进建议：**
- 实现 LSP 协议（JSON-RPC）
- 提供 VS Code / Neovim 插件

---

### 15. 缺少官方 IDE 插件

**严重程度：低**

**位置：**
- 整个代码库没有编辑器插件

**问题描述：**

ekolang 没有官方 IDE 插件：
1. 用户需要手动配置编辑器
2. 没有语法高亮、自动补全、错误提示

**改进建议：**
- 提供 VS Code 插件（语法高亮 + LSP）
- 提供 Neovim 插件

---

### 16. build.ps1 和 build.bat 容易漂移

**严重程度：低**

**位置：**
- `build.ps1:19-24` — g++ 编译命令
- `build.bat:108-113` — g++ 编译命令

**问题描述：**

`build.ps1` 和 `build.bat` 是两条独立的构建路径：
1. 编译选项可能不一致
2. 错误处理逻辑不同
3. 用户可能只测试其中一个

**改进建议：**
- 统一使用 CMake 或 `just`
- 或者让 `build.ps1` 调用 `build.bat`

---

### 17. 缺少文档生成工具

**严重程度：低**

**位置：**
- 整个代码库没有文档生成工具

**问题描述：**

ekolang 没有文档生成工具：
1. API 文档需要手工编写
2. 没有从注释提取文档的功能

与 Go/Rust 对照：
- Go：`go doc` 从注释生成文档
- Rust：`cargo doc` 从文档注释生成 HTML

**改进建议：**
- 添加 `ekoc --doc` 选项，从注释生成文档
- 或者使用 Doxygen

---

### 18. 缺少 REPL 的持久化历史

**严重程度：低**

**位置：**
- `interpreter/main.cpp:104` — `--repl` 选项
- `interpreter/Interpreter.hpp` — `repl()` 方法

**问题描述：**

ekolang 的 REPL 功能：
1. 没有命令历史（按上键不能查看历史命令）
2. 没有 Tab 补全
3. 不能保存会话

**改进建议：**
- 使用 `linenoise` 或 `readline` 库
- 添加 Tab 补全

---

### 19. 错误消息的多语言支持不完整

**严重程度：低**

**位置：**
- `interpreter/backends/eko_runtime.h` — `no method 'appendn' on type 'map'` 是英文
- 其他所有错误消息都是中文

**问题描述：**

native 后端的运行时错误消息是英文，而 VM 后端是中文：
1. 用户体验不一致
2. 文档只描述了中文消息

**改进建议：**
- 统一为中文（与 VM 后端一致）
- 或者实现 i18n 支持

---

### 20. 缺少迁移工具

**严重程度：低**

**位置：**
- 整个代码库没有迁移相关的工具

**问题描述：**

当 ekolang 语法变化时：
1. 用户需要手工修改代码
2. 没有自动化迁移工具

**改进建议：**
- 提供 `ekofmt --migrate` 选项
- 或者提供 `eko fix` 命令（类似 Rust 的 `cargo fix`）

---

## 总结表格

| # | 缺陷 | 严重程度 | 影响范围 | 修复成本 |
|---|------|----------|----------|----------|
| 1 | VM 运行期错误消息过于笼统 | 高 | 所有 VM 用户 | 中 |
| 2 | 非优化 VM 泄漏 opcode 名 | 高 | 潜在用户（添加开关后） | 低 |
| 3 | native 后端缺乏完整语义检查 | 高 | 所有 native 用户 | 高 |
| 4 | VM 侧括号不闭合静默跳过 | 高 | 所有 VM 用户 | 中 |
| 5 | 缺少统一工具链入口 | 中 | 所有用户 | 中 |
| 6 | 构建系统不支持增量/交叉编译 | 中 | 所有开发者 | 中 |
| 7 | ekofmt 只是骨架实现 | 中 | 所有用户 | 高 |
| 8 | 测试框架依赖正则解析文本 | 中 | CI 维护者 | 中 |
| 9 | 缺少代码覆盖率度量 | 中 | 所有开发者 | 中 |
| 10 | 缺少 flaky test 检测 | 中 | CI 维护者 | 低 |
| 11 | 缺少性能分析工具 | 中 | 高级用户 | 高 |
| 12 | 缺少调试器支持 | 中 | 所有用户 | 高 |
| 13 | 缺少包管理器 | 中 | 所有用户 | 高 |
| 14 | 缺少 LSP 支持 | 低 | 所有用户 | 高 |
| 15 | 缺少官方 IDE 插件 | 低 | 所有用户 | 中 |
| 16 | build.ps1 和 build.bat 容易漂移 | 低 | Windows 开发者 | 低 |
| 17 | 缺少文档生成工具 | 低 | 文档维护者 | 中 |
| 18 | 缺少 REPL 持久化历史 | 低 | REPL 用户 | 低 |
| 19 | 错误消息多语言支持不完整 | 低 | native 用户 | 低 |
| 20 | 缺少迁移工具 | 低 | 版本升级用户 | 中 |

**总计：20 个缺陷**
- 高严重程度：4 个
- 中严重程度：10 个
- 低严重程度：6 个

**最高严重程度：高**

---

## 与 Go/Rust 工具链的对比总结

| 功能 | Go | Rust | ekolang |
|------|-----|------|---------|
| 统一入口 | `go` | `cargo` | 无（分散脚本） |
| 构建 | `go build`（增量） | `cargo build`（增量） | `build.bat`（全量） |
| 测试 | `go test`（JSON 输出） | `cargo test`（JSON 输出） | `run_all_expected.py`（文本输出） |
| 格式化 | `gofmt`（AST 级） | `rustfmt`（AST 级） | `ekofmt`（token 级，骨架） |
| Lint | `go vet` | `cargo clippy` | 无 |
| 性能分析 | `go tool pprof` | `cargo bench` + `perf` | 无 |
| 调试 | `delve` | `gdb` / `lldb` | `--trace`（有限） |
| 包管理 | `go mod` | `cargo` | 无 |
| 语言服务器 | `gopls` | `rust-analyzer` | 无 |
| 文档生成 | `go doc` | `cargo doc` | 无 |
| 覆盖率 | `go test -cover` | `cargo tarpaulin` | 无 |

**核心差距：**
1. **统一入口**：Go/Rust 有统一的命令行工具，ekolang 没有
2. **结构化输出**：Go/Rust 的测试工具输出 JSON，ekolang 输出文本
3. **AST 级工具**：Go/Rust 的格式化器基于 AST，ekolang 的基于 token
4. **包管理**：Go/Rust 有成熟的包管理系统，ekolang 没有

---

## 建议的优先级

**立即修复（高严重程度）：**
1. 修复 VM 侧括号不闭合静默跳过（缺陷 #4）
2. 统一 VM 运行期错误消息格式（缺陷 #1）
3. 修复非优化 VM 的 opcode 名泄漏（缺陷 #2）
4. 完善 native 后端的语义检查（缺陷 #3）

**短期改进（中严重程度）：**
5. 创建统一的 `eko` 命令行入口（缺陷 #5）
6. 为测试工具添加 `--json` 输出（缺陷 #8）
7. 添加代码覆盖率度量（缺陷 #9）
8. 改进 ekofmt 基于 AST 实现（缺陷 #7）

**长期规划（低严重程度）：**
9. 实现 LSP 支持（缺陷 #14）
10. 实现包管理器（缺陷 #13）
11. 实现调试器支持（缺陷 #12）
