# 构建新鲜度门禁 —— 交付报告

日期：2026-10-01
范围：`build.bat`、`build.ps1`、`tools/check_build_freshness.py`（新）、
`tools/verify_with_freshness.py`（新）、`tools/ci_check.py`（接入 1 处）

---

## 0. 一句话

问题不是「测试挂了」，是「测试通过了但什么都没证明」。
`test/run_all_expected.py:38` 拿 `interpreter/ekoc.exe` 去跑，判据是
`rc==0 且 stdout 逐字节匹配 .expected`。只要这个 exe 比源码旧，这个「通过」
证明的就是**旧代码**。它不响、不红、没人会发现 —— 绿色的 74/74 本身就是
最强的假信号，因为它让人以为改动被验证过了。

现在它会失败：`tools/check_build_freshness.py` 陈旧时 exit 1，
`tools/ci_check.py` 把它记成 P0 并 exit 2，
`tools/verify_with_freshness.py` 直接**拒绝**跑测试。

---

## 1. 复核了你给的事实（全部属实）

| 项 | 你的说法 | 我的复核 |
|---|---|---|
| `run_all_expected.py:38` 取 `EKO_BIN` 或 `interpreter/ekoc.exe` | 是 | 一致 |
| 共享 exe 时间戳 09-30 23:00:58 | 是 | 一致（当时） |
| 之后 6 个源文件被改 | 是 | 一致，逐个时间戳对得上 |
| `build.bat` 缺 `-lws2_32` | 是 | 复现：`undefined reference to __imp_accept` / `__imp_WSAStartup` / `__imp_htons` / `__imp_ioctlsocket` / `__imp_closesocket` / `__imp_send` / `__imp_WSAGetLastError` |
| `build.bat` 输出 `interp.exe`，测试要 `ekoc.exe` | 是 | 一致 |

**补一条你没提但同样致命的**：`build.ps1` 也坏了，而且更彻底。
它在第 4 行无条件调 gcc 编 `semantic\semantic.c`（该目录**整个不存在**，
实测 `Test-Path semantic` → False），第 5 行 `exit 1` ——
于是**整个构建在编 ekoc 之前就中止了**。实测 `powershell -File .\build.ps1`
输出 `cc1.exe: fatal error: semantic\semantic.c: No such file or directory`
然后 `exit=-1`。也就是说仓库里两个构建脚本，**没有一个能编出 ekoc.exe**。
这就是为什么大家都在 `build/` 下自己编、没人维护这两个脚本。

---

## 2. `build.bat` 修好了

### 2.1 真实编译输出

```
> cmd /c "build.bat"
=== skip semantic: semantic\ not present, see docs\tech\03-semantic-type.md ===
=== compile ekoc (C++ single exe) -> "interpreter\ekoc.exe"
[ok] "interpreter\ekoc.exe"
=== compile test_runner ===
=== build ok: "interpreter\ekoc.exe" ===
exit=0   用时 37 秒
```

产物与可用性：

```
interpreter\ekoc.exe   1322133 bytes   2026-10-01 00:32:28
test\test_runner.exe    144720 bytes   2026-10-01 00:32:30

> interpreter\ekoc.exe --version
ekoc 0.1.0
```

编译日志共 33015 行，其中 `error:` **2 条**，且都是修好之前那次误触发
semantic gcc 的残留；`__imp_*` 一条不剩。产物名字与 `run_all_expected.py`
期望的 `interpreter\ekoc.exe` 一致。

### 2.2 改了什么

| 改动 | 为什么 |
|---|---|
| 补 `-lws2_32`（按平台选） | `interpreter\runtime\` 的 NetPoller/Syscall/Hook 用 winsock2，少了链接失败 |
| 输出名 `interp.exe` → `ekoc.exe` | 测试找的是 `ekoc.exe`；原来编出来的东西没人要 |
| `semantic\` 步骤加存在性判断 | 目录已不存在，原来每次构建都报错 |
| 补 `if errorlevel` 检查 + `exit /b` | 原来一条错误检查都没有，编译失败也报「完成」 |
| `pushd "%~dp0"` | 原来必须在仓库根跑，换目录就找不到 `interpreter\` |
| 新增 `EKO_OUT` / `%1` 自定义输出路径 | 共享 exe 是并发争用点（见 §5.3） |

### 2.3 `-Wall` 我故意留着

它刷 33000 行 `computed-goto` / shadow 警告，全部来自
`interpreter\vm\VMOptimized.hpp`，是既有的，跟本脚本无关。
**没删**：悄悄删掉 `-Wall` 等于把还没人看的诊断信息永久删掉，这个决定不该由
一个构建脚本替大家做。脚本注释里给了取真正错误的方法：

```
build.bat > build.log 2>&1
findstr /C:"error:" build.log
```

---

## 3. 新鲜度门禁 `tools/check_build_freshness.py`

### 3.1 判据与退出码

| 状态 | 条件 | 退出码 |
|---|---|---|
| 新鲜 | exe 的 mtime ≥ 所有 `interpreter/**/*.{cpp,hpp,h}` | **0** |
| 陈旧 | 任一源文件比 exe 新 | **1** |
| 查不了 | 找不到 exe / 找不到源目录 | **2** |

退出码刻意与 `tools/ci_check.py` 的既有约定对齐（0 全绿 / 1 有失败 /
2 框架层），好在同一个门禁里串联。

**「查不了」不是「通过」**，是 2 不是 0。这条是硬要求：如果门禁自己跑不动
却返回 0，它就成了摆设，还给了虚假的安全感。

### 3.2 三种状态实测

**新鲜**（`build.bat` 刚编出来）→ exit 0：

```
被测二进制  : interpreter/ekoc.exe
             1322133 字节   mtime 2026-10-01 00:32:28
             sha256:7fd3e0d4241f2be1e705bb70d3a49db7632bdaa1d19a73de253826bc01246fb9
参与构建的源: 48 个（interpreter/**/*.{cpp,hpp,h}）
             最新的一个是 interpreter/vm/VMOptimized.hpp  mtime 2026-10-01 00:31:53
结论: 新鲜。本轮测试结果对当前源码有效。
exit=0
```

**陈旧** → exit 1。为了不靠 `touch` 制造副作用，这里直接喂一个**真实存在
的旧二进制** `interpreter/ekoc_base.exe`（09-30 22:42:54）：

```
结论: **陈旧** —— 本轮所有测试结果**不证明**任何东西。
比 exe 新的源文件（11 个）:
  2026-10-01 00:31:53  interpreter/vm/VMOptimized.hpp
  2026-10-01 00:31:35  interpreter/compiler/EscapeSummary.hpp
  2026-09-30 23:57:30  interpreter/Interpreter.hpp
  2026-09-30 23:55:02  interpreter/compiler/SemanticAnalyzer.hpp
  2026-09-30 23:48:12  interpreter/compiler/Compiler.hpp
  2026-09-30 23:45:38  interpreter/bytecode/BytecodeFile.hpp
  2026-09-30 23:38:31  interpreter/core/GcOptions.hpp
  2026-09-30 23:00:22  interpreter/main.cpp
  2026-09-30 22:58:23  interpreter/vm/VM.hpp
  2026-09-30 22:54:26  interpreter/core/HeapGC.hpp
  2026-09-30 22:50:30  interpreter/core/IGC.hpp
重编：build.bat
exit=1
```

（这就是你报的那次事故，只是这期间又多了几次改动。）

**查不了** → exit 2：

```
被测二进制  : interpreter\nope.exe
结论: 查不了 —— 找不到被测二进制
这一项**不算通过**。门禁查不了时不要当成新鲜。
exit=2
```

### 3.3 sha256

**已打印**，三种模式的输出里都有，完整 64 位十六进制：

```
sha256:7fd3e0d4241f2be1e705bb70d3a49db7632bdaa1d19a73de253826bc01246fb9
sha256:2d05124902091e29c268436224fbcdc598a9de2635fc4cb7877884eb72978790
```

`--json` 模式下同一个值进 `exe_sha256` 字段（已用 `json.load` 验过是合法
JSON，两种状态都验了）。

### 3.4 口径必须和测试一致，否则门禁是摆设

`find_ekoc()` 复刻 `run_all_expected.py:38` 的取值顺序
（`EKO_BIN` 优先，其次 `interpreter/ekoc.exe`）。
理由：门禁查的必须是**测试真正会跑的那个二进制**。两者口径不一致时会出现
「门禁说新鲜、测试跑的是另一个二进制」—— 这比没有门禁更糟，因为它给了
虚假的安全感。已用 `EKO_BIN` 实测两个方向都对。

### 3.5 为什么是 mtime，不是 sha256 对表

sha256 只能回答「这个 exe 是不是这一份源码编的」，前提是**先有一张可信的
表**。那张表只能由构建过程自己写。在有表之前只能退化成 mtime 比对。

mtime 是**下界**：它可能把「内容没变的 touch」误报成陈旧（吵，但不会放过
真的陈旧），不会把「真的陈旧」误报成新鲜。门禁宁可吵不可漏 ——
漏一次就是一轮无效的验证。

已知误报方向（诚实交代）：
- 改了一个**没被 include** 的头文件 → 报陈旧，但二进制其实不需要重编。
- 并发 session 提交任何改动 → 报陈旧。这是 §5.5 要解决的问题。

已知漏报方向（更危险，如实说明）：
- 有人把**旧的** exe 拷回 `interpreter/ekoc.exe`，mtime 变新 → 门禁放行。
  要堵这个得让构建过程写 manifest 落 sha256，本轮没做。

### 3.6 扫描范围

只扫 `interpreter/**/*.{cpp,hpp,h}`，当前 **48 个**。

`.json` **故意不算**：`interpreter/` 下没有 json，Lexer 读的是仓库根的
`keywords.json`，而它是**运行期**读的（`Lexer.hpp` 里现读现解析），不参与
编译。把它算进来会让「只改了关键字表」误报成「二进制该重编」。

`test/test_runner.cpp` 也不在内 —— 它是 `test_runner.exe` 的输入，不是
`ekoc.exe` 的输入。这个门禁只管被测的那个编译器。

---

## 4. 测试入口带上了门禁，且**没改** `run_all_expected.py`

### 4.1 没改，有证据

```
test\run_all_expected.py   2026/9/30 12:49:32   12305 bytes
```

这个时间戳和**本次会话开始时我第一次读它**完全一致，一个字节没动。

（附注：这个目录当前不是 git 仓库，所以拿不到 `git diff`；上面用 mtime + 大小
作为证据。）

### 4.2 接在 `tools/ci_check.py` 的前置检查里（改 1 处）

它本来就是 CI 门禁，且已有 `fingerprint(ekoc)`，是正确落点。
记成 **P0** 而不是 P1：下面每一行数字都建立在「二进制 == 当前源码」这个
前提上，前提不成立时整份报告都不成立。

喂旧二进制实测：

```
ekoc        : interpreter\ekoc_base.exe
  [P0] **ekoc 比 11 个源文件旧** —— 本轮全部测试数据证明的是旧代码。
       先 build.bat 重编再跑。见 tools/check_build_freshness.py
ci_check exit=2
```

`_freshness` import 失败或 `check()` 抛异常时，一律降级成
`unknown` → P0 + 「查不了不等于通过」，不会静默放行。

### 4.3 新增 `tools/verify_with_freshness.py`（门禁 + 测试，一个进程）

**为什么需要它**，这不是假想的问题，是这次真踩到了：

我在 `00:32:28` 用 `build.bat` 编完 `ekoc.exe`，
`00:33:06` 别的 session 改了 `interpreter/vm/VMOptimized.hpp`，
然后 `run_all_expected.py` 报 **`75 cases: 75 passed / 0 failed`** ——
而那一刻二进制比源码旧 **40 秒**。那个绿是假的，长得跟真绿一模一样。

「先 build、再 check、再 test」是三个独立命令，中间就有窗口，仓库里多个
session 同时改源码时这个窗口必然被踩。所以门禁和测试必须在同一个进程里
连着做：

```
步骤 1/2  构建新鲜度
  被测二进制: interpreter/ekoc.exe
  sha256    : 2dfc51ae545eccdccf8b75fb3e589134ad2b1f9f18498b69b18b5e5f912e506f
  48 个源文件，exe 不比任何一个旧 -> 新鲜

步骤 2/2  测试（新鲜度已判过，间隔 0 秒）
  $ run_all_expected.py
==== 75 cases: 75 passed / 0 failed (vm) ====

结论: 绿，且二进制是这轮开始时新鲜的。
exit=0
```

陈旧时它**拒绝跑测试**，并说明为什么：

```
**拒绝执行测试。**在陈旧二进制上跑出来的绿不证明当前源码，
报出去只会把「没验证」说成「验证过了」。
  重编: build.bat
```

`--` 之后的参数原样转交 `run_all_expected.py`（`--target both`、`--filter` 等都能用）。

### 4.4 陈旧时同时写 stdout 和 stderr

`--quiet` + 陈旧时，同一份报告写两个流。这看着像冗余，是故意的：
有的 CI 只收 stdout，有的只收 stderr，重要的失败信息不该赌哪边在收。
实测：stdout 1477 字节、stderr 1477 字节、exit 1。
新鲜时 `--quiet` 完全静默（stdout 0 字节、stderr 0 字节、exit 0）。

---

## 5. 过程中撞到的 5 个真问题

### 5.1 `.bat` 里的中文注释会把构建吃掉

我在重写的第一版 `build.bat` 里写了中文注释，并在注释里**自己预言**了这个
坑（「某些代码页下多字节序列可能被当成命令分隔符」），然后照样写了中文。
当场自打脸：

```
'，然后跑' 不是内部或外部命令，也不是可运行的程序或批处理文件。
'件可执行，Interpreter.hpp' 不是内部或外部命令，...
[FAIL] semantic: gcc exit=!errorlevel!
```

原因：`cmd.exe` 按**控制台代码页**逐字节读 `.bat`，本机是 **936（GBK）**。
一个 UTF-8 中文字符 3 字节，GBK 解码在任意位置切断，剩下那个尾字节经常
落在 `0x26 &` / `0x7C |` / `0x3E >` / `0x0D 0x0A` / `0x21 !` 上 ——
全是命令分隔符。注释于是变成命令，把真正的构建行吃掉了。

**`build.bat` 现在是纯 ASCII（实测 non-ASCII 字节 = 0）**，中文说明挪到了
本文档。CRLF，无 BOM（实测 CR=170 LF=170）。文件头写了「不要为了美观
加中文」的警告，因为下一个人会想加。

### 5.2 cmd 的 `if/else` 配对把两个分支都跑了

原本写的是 `if exist (...) else (...)`，块里套了一个 `if errorlevel 1`。
cmd 把 `else` 绑到了**最近一个未闭合的 `if`**，也就是内层那个。实测结果：

```
cc1.exe: fatal error: semantic\semantic.c: No such file or directory
[FAIL] semantic: gcc failed
=== skip semantic: semantic\ not present, ... ===      <-- 两个分支都跑了
=== build FAILED, exit 1 ===                             <-- 而二进制其实是好的
```

即：`semantic\` 明明不存在，gcc 还是被调了；skip 消息也打了；最终 exit 1，
**但那个二进制完全能用**。这比任何一个单独分支都糟。

**修法：整个文件不用 `else`**，两分支一律用 `goto` 标签。这不是风格偏好，
是那个形状已经产出了「同时执行两边」的行为。文件头也写了不许改回去。

### 5.3 共享 exe 是并发争用点

第一次跑 `build.bat`（默认路径）时：

```
ld.exe: cannot open output file interpreter\ekoc.exe: Permission denied
```

查进程，两个 `ekoc.exe`、两个 `g++`、两个 `cc1plus` 都在跑 ——
别的 session 正在用。**Windows 拒绝替换正在运行的 `.exe`**，
所以这不是编译器 bug，但它长得极像。

`build.bat` 现在会区分这两件事（`type nul >> f` 是批处理里经典的锁探针）：

```
[LOCKED] "interpreter\ekoc.exe" is in use by another process.
         Windows cannot replace a running .exe, so this is NOT a compiler
         problem. Close whatever is running it, or build a private copy:
             set EKO_OUT=build\agent-mywork\ekoc.exe
             build.bat
             set EKO_BIN=build\agent-mywork\ekoc.exe
             python test\run_all_expected.py
```

私有输出路径的编法也实测过（`build.bat build\agent-p0fresh\ekoc2.exe` →
exit 0，产物 1321621 字节，`--version` → `ekoc 0.1.0`），临时目录已清理。

### 5.4 树有大约一分钟是编不过的

跑 `build.ps1` 时撞到真的编译错误：

```
interpreter\compiler/Compiler.hpp:3123:64: error: 'kindDisplay' was not declared in this scope
```

一分钟后同一行变成 `lexer.kindToString(tok.kind)`，`kindDisplay` 在整个仓库
里搜不到（Select-String 全 `*.hpp` 零命中）。是 `Compiler.hpp` 的属主 session
改到一半。`build.bat` 在同一时刻也复现了同一个错。

这条不是本轮引入的，但它说明两件事：构建脚本在源码坏掉时**确实会失败并报出
原因**（这是本轮要的效果）；以及**「源码是绿的」本身就是个时间敏感假设**。
`Compiler.hpp` 归属 M3-A，我没碰。

### 5.5 官方编码检查脚本会被并发 session 打断

`powershell -File ...\check-encoding.ps1 -Root ...\ekolang` 连跑两次都是
exit 1：

```
[IO.File]::ReadAllBytes 时出现异常: 未能找到文件
  ...\ekolang\test\_vpi_scratch\panic_float.eko
  ...\ekolang\test\_vpi_scratch\panic_halts_loop.eko
```

`test\_vpi_scratch\` 下的 `.eko` 正被 `verify_panic_input.py` 建了又删，
脚本扫到一半文件没了。那是上一轮交付物的 scratch 目录，那个脚本在跑。

`check-encoding.ps1` 在 `C:\poject\litematica-preview\tools\` 下，
**不在本轮所有权内，我没改**。改法很短（`if (-not (Test-Path)) { continue }`），
留给它的属主。绕法：扫 `ekolang\tools`（当前无并发写入）→ 干净通过。

---

## 6. 最终验证

| 项 | 结果 |
|---|---|
| `build.bat`（默认路径） | **exit 0**，37 秒，产出 `interpreter\ekoc.exe` |
| 产物可用 | `ekoc --version` → `ekoc 0.1.0` |
| `build.ps1` | 修掉 semantic 后能编到 ekoc 那一步（撞上 §5.4 的并发中间态） |
| 门禁 新鲜 | **exit 0** |
| 门禁 陈旧 | **exit 1**，列出 11 个文件 |
| 门禁 查不了 | **exit 2** |
| sha256 | 三种模式均打印 64 位全值 |
| `EKO_BIN` 口径 | 与 `run_all_expected.py:38` 一致（两个方向实测） |
| `--json` 合法 | `json.load` 通过（新鲜/陈旧两种） |
| `--quiet` | 陈旧时 stdout+stderr 各 1477 字节 / exit 1；新鲜时全静默 / exit 0 |
| `ci_check.py` 接入 | 陈旧 → P0 + exit 2（实测） |
| `verify_with_freshness.py` | 新鲜 + `75 cases: 75 passed / 0 failed` → **exit 0** |
| `run_all_expected.py` | **未改**（mtime/size 与会话开始一致） |
| `verify_typecheck.py` | **exit 0**（上一轮交付物未被新二进制改坏） |
| `verify_panic_input.py` | **23 passed / 0 failed**（上一轮交付物未被改坏） |
| 编码（官方脚本，扫 tools） | `OK no fatal encoding issues`（1 条 advisory，行尾） |
| 编码（本轮 5 文件严格自检） | 全过：严格 UTF-8、无 BOM、无落单 CR/LF、无裸控制字符 |

golden 套件从上一轮的 74 变成 **75**，是并发 session 加的用例，不是本轮。
本轮没有新增或修改任何 `.eko` / `.expected`。

---

## 7. 没做的事

- **没给构建过程写 manifest 落源文件 sha256。** 这才是能堵住 §3.5 那个漏报
  方向（旧的 exe 被拷回来、mtime 变新）的办法。代价是 `build.bat` 要多写
  一个文件、门禁要多一条比对路径，且老二进制没有 manifest 时只能退回 mtime。
  本轮先上 mtime 这个下界，因为它零依赖、当天就能挡住真实发生的那次事故。
- **没碰 `check-encoding.ps1`**（不在所有权内），它被并发删除打断的问题只
  记录在 §5.5。
- **没碰 `run_all_expected.py`**，按要求。
- **没碰 `test/_vpi_scratch/`**，那是 `verify_panic_input.py` 的运行时产物。
- **没做任何 git 操作**（`commit` / `add` / `reset` / `stash`），本轮全部改动
  未提交。提交需你另行指示。
- **`interpreter/` 下的源文件一个字节没动**，包括 `Compiler.hpp`（§5.4 那个
  编译错误不是本轮造成的，我没去修它）。

---

## 8. 给下一个人的三句话

1. 改完源码跑 **`python tools\verify_with_freshness.py`**，不要单独跑
   `run_all_expected.py` —— 少了前半段，那个绿不说明任何问题。
2. **`build.bat` 是纯 ASCII 的，不要往里加中文**（§5.1），也**不要把 `goto`
   改回 `if/else`**（§5.2）。
3. `interpreter\ekoc.exe` 是共享争用点。别人在用就
   `set EKO_OUT=... & build.bat`，配合 `EKO_BIN` 跑测试（§5.3）。
