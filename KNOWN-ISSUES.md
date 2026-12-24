# KNOWN-ISSUES — eko 0.1.0

发布前请连同 `docs/上架清单.md` 一起读：那份列的是**必须做完才能上架**的工程项，
本文列的是**可以带已知问题上架**的语言/运行时缺口。

所有条目均为实测，不是推测。日期：2026-12-16。

## 已修（记在这里，避免旧文档继续把已修的说成缺陷）

| 曾经的缺陷 | 现状（实测） |
|---|---|
| 浮点 `%` 按整数截断（`7.5 % 2` → `1`） | **已修**：任一侧是 float 时走 `std::fmod`，`7.5 % 2` → `1.5`、`-7.5 % 2` → `-1.5`；两侧都是整数才走向零截断取余（`-7 % 2` → `-1`）。VM 与 native 同一口径，`test/test_float_mod.eko` 钉住 |
| `fmod(x, 0)` 返回 0 | **已修**：与 C 一致返回 `NaN`（不 panic，打印 `nan`；`nan == nan` 为 `false`） |
| 浮点打印格式未写成规格 | **已写成规格**，见下方「浮点打印格式」 |
| `for <cond> { }` / `for (cond) { }` / `for { }` 解析失败 | **已修**：四种 `for` 形状都可解析，见 `test/test_for_cond.eko` |
| `select` 只支持接收分支、无 default 时忙等 | **已修**：接收 / 发送 / `v, ok` / 无括号体都支持；无 default 时走调度器 `wait_map_` 原子登记（主程序等 epoch），不忙等 |
| 无缓冲 channel 无真正 rendezvous | **已修**：goroutine 与主线程的 `ch <- v` 都等接收者就位；同线程先发后收会阻塞（与 Go 一致） |
| `close(ch)` 在 VM 上是空操作 | **已修**：`close(x)` 按值的运行期类型分派 socket / channel |
| 函数里 >255 个局部变量静默算错 | **已修**：VM 编译期拒绝；native 无此结构（真实后端差异） |

## 语义与运行时（仍然存在）

| # | 问题 | 实测 | 影响 / 现状 |
|---|---|---|---|
| 1 | `select` 的 case 内 `break` 跳出外层循环 | `select` 写在 `for` 里时，`break` 结束的是 `for` | Go 语义是只跳出 select；需要跳出循环时优先用 `return` 或标志变量 |
| 2 | `defer` + `panic` | 被展开帧的 `defer` **不执行** | 与 Go 的「defer 先于恢复执行」不同；已在 `test_try` 注明 |
| 3 | 无缓冲 channel 的同线程先发后收会阻塞 | `c := make(chan int, 0); c <- 1; print(<-c)` 挂住 | 与 Go 一致（Go 报 all goroutines asleep）；需要协程配合 |
| 4 | `TypeChecker` 未接入 | `EKO_TYPE_STATS=1` 没有任何输出（`runTypeCheck` 无调用点） | 类型统计功能实际不可用；真正的检查由 `SemanticAnalyzer` 承担 |
| 5 | 两套 VM | 模块顶层仍用 `vm/VM.hpp`，主路径用 `VMOptimized` | 新 opcode（select/try）在模块顶层路径不可用；语义漂移风险 |
| 6 | 类型错误只报第一条 | `main.cpp` 取 `getErrors()[0]` | 一处笔误可能掩盖后面的错误 |
| 7 | `select` 多路等待是「尝试 + 唤醒重试」 | 调度器已做原子登记，但仍可能多一次重试 | 不会丢唤醒；不是内核级就绪通知 |

## 浮点约定（规格）

这两条以前是「实现细节意外变成事实」，现在是**写明的规格**：

- **打印格式**：等价于 C 的 `%.6g`（两端同一实现）。
  `1.0` → `1`，`1.5` → `1.5`，`0.1 + 0.2` → `0.3`，`1.0/3.0` → `0.333333`，
  `1e20` → `1e+20`，`1e-6` → `1e-06`，`-0.0` → `0`，`NaN` → `nan`。
  60+ 个 golden 依赖这个格式；改它等于改语言规范，必须整体重生成基线。
- **`%` 的类型规则**：任一侧是 float → `fmod`（结果 float）；两侧都是整数 →
  向零截断取余（结果 int）。`fmod(x, 0)` → `NaN`（不 panic）；`% 0`（任何类型）仍然 panic。

## 类型检查覆盖

只检查「字面量」「已知返回类型的调用」「全文件赋值一致的变量」「已知 struct 的字段读」。
以下**不检查**（动态类型下按声明猜会误报）：

- 任意表达式（`var y int = x + 1`）
- 形参、函数返回值再传给别的变量
- 嵌套容器
- 容器的元素类型跨语句传播

## 标准库

已有：数学（libm + `abs/min/max/clamp/sign/floor/ceil/trunc/round`）、字符串、
正则、JSON、`copy/rand/now`、`sort`、文件 I/O（`readFile/writeFile/appendFile/exists`）、
socket 一组。

缺：

- 时间格式化 / 时区
- 集合（set / heap）
- 目录操作（列目录 / 删除 / 重命名）
- **没有内建 `math` 模块**：`test/lib/math.eko` 只是 import 用例的测试夹具
  （里面的 `PI = 3` 是故意的最小样例，不是标准库常量）。三角/幂等函数是
  **内建全局函数**（`sqrt` / `pow` / `sin` / …），不需要 import。

## 性能（实测基线，见 `docs/性能基线.md`）

`python tools/perf_baseline.py` 跑 `test/perf/*.eko`，VM / native 各记「最短时间 + 峰值
RSS」，和 `test/perf/baseline.json` 比阈值（时间 2.5×、内存 2×+32MB）。**这套不进 139 例
语义门禁** —— 语义门禁只比输出、不看时间/内存、也不让 n 变大。2026-12 的排查正是在
139/139 全绿的情况下发现 native `append` 建 20k 数组要 4.1GB 然后 `bad_alloc`。

这一轮修掉的（同机同参）：

| 场景 | 修前 | 修后 |
|---|---:|---:|
| native `append` 建 20k 数组 | **崩溃**（4.1GB，`bad_alloc`） | 0.013s / 4.5MB |
| native map 查找 20 万次（20k 键） | 0.19s | 0.039s |
| VM map 查找 20 万次（20k 键） | 1.19s | 0.10s |
| native `len(map)` 20 万次（1000 键） | 0.107s | 0.009s |
| VM `s = s + "x"` 4 万次 | 3.0s / **879MB** | 0.17s / 6.6MB |
| native 编译 hello | 2.72s | 1.25s |

仍然开着：

- **VM 的 `append` 仍是 O(n²)**（20k 次 0.95s、累计分配 6.4GB）。native 已 O(n)，
  同一段代码差 70×。修法要么给 VM 上引用计数/逃逸分析，要么把 `append` 改成原地
  语义（语言变更，基线整体重生成）。在此之前大数组用 `a[len(a)] = v`（20k 0.029s）。
- native 容器回收是**引用计数**，环（`a[0] = a`）仍泄漏（需要 trace GC）。
- native 编译剩下的 ~1.3s 是 `-O3` 下运行时表面的 codegen，PCH 只省解析那一段。
- VM 启动 ~21ms 底噪（`ekoc --help` 21.5ms）。

## 工具链 / 工程

- **无 CI 托管**：回归靠本地脚本（`tools/ci_check.py` 已 **exit 0**：双端 139/139、
  差分 139/139、0 静默跳过、manifest 0 未登记）；没有 GitHub Actions 或其它 CI 服务。
- **无包管理 / LSP / 调试器**；`tools/ekofmt` 是早期格式化器。
- **JIT 是未接入的原型**（`interpreter/jit/*` 不在 `build.bat` 里）。
- **文档重复**：`doc/` 是历史记录，`docs/` 是当前文档；`doc/` 里部分结论已过时。
- **`verify_errcode.py` 太慢**（历史记录 30 分钟超时），不在常规门禁里。
- **`test/manual/` 不在门禁内**：27 个探针 / 演示 / 负向 / 工具 / 网络用例，
  只做人工参考（`run_all_expected.py` 与 `ci_check.py` 都只扫 `test/` 根目录）。

## 平台

- 只在 **Windows 10/11 + MinGW-w64 g++ 16.2** 上实测；Linux 未见构建脚本/CI 验证。
- native 默认 `-O3 -march=native`，产物绑定本机 CPU；可移植产物要
  `EKO_NATIVE_CXXFLAGS="-O2"`。
- `ekoc.exe` 已默认静态链接（不再依赖 `libgcc_s_seh-1.dll` / `libstdc++-6.dll` /
  `libwinpthread-1.dll`），但 **native 模式运行期仍需要 `g++`**。
