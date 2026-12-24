# eko（ekolang）

一门**动态类型、Go 风格语法**的小语言，带两条后端：

- `--target=vm`：寄存器式字节码 + 计算跳转解释器（默认，零外部依赖）
- `--target=native`：AOT 生成 C++，再用 MinGW `g++` 编译成本机可执行文件

> 状态：**0.1.0，实验性**。核心语言与两条后端已可用，工具链/生态仍在早期。
> 发布前必须处理的事项见 [`docs/上架清单.md`](docs/上架清单.md)，
> 已知语义缺口见 [`KNOWN-ISSUES.md`](KNOWN-ISSUES.md)。

## 快速开始（Windows）

要求：**Windows 10/11** + **MinGW-w64 g++**（实测 16.2.0，需在 `PATH` 中）。
`--target=native` 在运行期调用 `g++`；只用 VM 时不需要。

```bat
build.bat
interpreter\ekoc.exe examples\narcissistic.eko
```

输出：

```text
153
370
371
407
...
```

### 运行测试

```bat
python test\run_all_expected.py
python test\run_all_expected.py --target=native
```

差分用例：**139 个**，两条后端各跑一遍（VM 还跑 arena / mark-sweep 两种 GC）。

性能/内存基线**单独跑**（不在语义门禁里，只比输出不比时间）：

```bat
python tools\perf_baseline.py
```

修前/修后数字、根因与仍然开着的缺口见 `docs/性能基线.md`。

## 语言一览

- 变量 / 常量 / 短声明：`var x = 1`、`x := 1`、`const N = 10`
- 控制流：`if/else`、`while`、`for` 四种形状（`for cond`、`for (cond)`、`for { }`、三段式）、`for ... range`、`switch`、`match`（常量模式子集）
- 函数 / 递归 / 闭包 / 多返回值
- 数据：数组、map、字符串、`struct`、`class` + 方法
- 错误：`defer`、`panic`、`try/catch`
- 并发：`go`、channel（有/无缓冲、真 rendezvous）、`select`（接收/发送/default/`v, ok`）、`yield`、`tasks`
- 模块：`import "name";`（顶层展开）
- 类型标注：`var x int`、`[]T` / `[N]T` / `map[K]V`、函数返回类型与形参类型
  （标注只做**编译期检查**，运行期仍是动态类型；只核对字面量/稳定变量，不猜）

## 类型检查（零误报口径）

会检查：

- `var x <类型> = <字面量>`
- 函数返回类型、形参对**孤立字面量**实参
- 显式标注变量的赋值、struct 字段赋值
- `[]T` / `map[K]V` 字面量逐元素（只查孤立字面量）
- 变量到变量、字段读：仅当该名字**全文件所有赋值都是同一类型**时

不猜：任意表达式、形参/返回值当变量用、嵌套容器。

## CLI

```text
ekoc <源文件> [选项]
  --target <vm|native>   vm（默认）或 native（AOT→C++）
  --dump-ast / --dump-ir / --disassemble (-x)
  --gc <mark-sweep|none>  GC 策略（默认 mark-sweep）
  --gc-stats             结束后打印 GC 统计
  --max-heap <N>         堆上限（受控 OOM）
  --repl                 交互式 REPL
  --no-cache (-nc)       禁用字节码缓存
  --artifacts <dir>      native 产物目录（默认系统临时目录，用完即弃）
  --emit-cpp             只生成 C++，不编译/运行
  --read-eko <file>      执行 .bc 字节码
  --help / --version
```

## 两条后端

| | VM | native（AOT） |
|---|---|---|
| 启动 | 立即 | 调 `g++` 编译后运行（秒级；`--emit-cpp` 可只生成源码） |
| 依赖 | 无 | 运行期需要 `g++` |
| 性能（vs C / C++） | 慢约 18–47× | fib **1.03× / 0.84×**、loop **0.39×**、str12 **0.96×** |
| 调试信息 | 运行期错误报 `[行:列]`（语句起始） | 同左 |

`--target=native` 默认带 `-O3 -march=native`，产物绑定本机 CPU；需要可移植产物时
设 `EKO_NATIVE_CXXFLAGS="-O2"`。

## 发布产物布局

`ekoc.exe` 只依赖 Windows 系统 DLL（构建默认 `-static`）。**native 模式还需要
runtime 头**：把 `backends/eko_runtime.h` 放在 `ekoc.exe` 旁边：

```text
eko/
  ekoc.exe
  backends/
    eko_runtime.h
    pch/                 # 可选：预编译头变体（4 个 .h，一共 ~1.5KB）
      rt_noexc_nogo.h
      rt_noexc_go.h
      rt_exc_nogo.h
      rt_exc_go.h
```

这样从任意工作目录运行 `ekoc foo.eko --target=native` 都能编译。
`ekoc.exe` 会先找 `<exe目录>/backends`，再退回仓库根目录的 `interpreter/backends`。

`pch/` 目录是**可选加速**：带着它、并用 `python tools\build_native_pch.py` 生成
`.gch`（或在发布包里直接放 `.gch`），hello 编译 1.5s；不带也能编译（生成代码用
`__has_include` 自动退回旧写法），只是回到 2.8s。**`.gch` 是编译器版本相关的**，
换工具链要重新生成，所以默认不建议放进发布包。

## 目录结构

| 目录 | 内容 |
|---|---|
| `interpreter/` | 编译器、VM、native 后端、运行时 |
| `test/` | 差分用例、验证器、基准脚本 |
| `examples/` | 示例程序 |
| `docs/` | 完成度评估、上架清单、技术文档 |
| `doc/` | 历史设计与排查记录（部分已过时） |
| `tools/` | `ci_check.py`、`ekofmt`、doctest 等 |

## 已知限制

见 [`KNOWN-ISSUES.md`](KNOWN-ISSUES.md)。最常被问到的几条：

- 动态类型：类型标注只做编译期检查，不改变运行期行为
- `select` 的 case 内 `break` 会跳出外层循环（Go 只跳出 select）
- `defer` + `panic`：被展开帧的 `defer` 不执行
- 标准库缺时间格式化、集合（set/heap）、目录操作
- 没有包管理 / LSP / 调试器 / CI 托管

## 浮点约定

- `%`：任一侧是 float 时走 `fmod`（`7.5 % 2 == 1.5`）；两侧都是整数才向零截断取余
  （`-7 % 2 == -1`）。`fmod(x, 0)` 是 `NaN`（不 panic）；`% 0`（任何类型）会 panic。
- 打印等价于 C 的 `%.6g`：`1.0`→`1`、`0.1+0.2`→`0.3`、`1.0/3.0`→`0.333333`、
  `1e20`→`1e+20`、`1e-6`→`1e-06`、`-0.0`→`0`、`NaN`→`nan`。
  这个格式是规格的一部分，改它必须整体重生成基线。

## 文档

- [`docs/完成度评估.md`](docs/完成度评估.md) — 一页结论
- [`docs/完成度评估-细版.md`](docs/完成度评估-细版.md) — 分层详解与实测数据
- [`docs/性能基线.md`](docs/性能基线.md) — 性能/内存修前修后、根因、仍开着的缺口
- [`docs/上架清单.md`](docs/上架清单.md) — 发布前必须完成的事项
- [`docs/提交清单.md`](docs/提交清单.md) — 提交拆分与建议命令
- [`docs/待删杂物清单.md`](docs/待删杂物清单.md) — 根目录/test 杂物逐项核对
- [`docs/tech/`](docs/tech/) — 词法/VM/native 等技术文档（部分有历史注记）

## License

MIT — 见根目录 [`LICENSE`](LICENSE)。

Copyright (c) 2026 eko contributors
