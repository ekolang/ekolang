# B04-Y1 门禁地面真相（独立重跑）

**结论一句话：VM 门禁是绿的（103/103），但这个绿不成立为「质量已验证」——它建立在
14 份未登记清单的新 golden、27 份只被单根轴验证的 baseline、以及一个实测 3% 概率
真实失败的用例之上。任务书说的「33 个新 .expected」实际是 27 个；`verify_errmsg.py`
的 31 个 FAIL 全部是 DLL 环境假象，不是产品缺陷。**

跑动时间：2026-10-01 15:22–15:5x
被测二进制：`build/baseline/ekoc.exe`
sha256 跑前 = 跑后 = `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
（与 `{BL_SHA}` 一致 → 本轮全部结论有效；结尾再次复核仍一致）

```
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
Set-Location 'D:\project\litematica-preview\ekolang'
```

只读纪律：全程未修改 `test/`、`interpreter/`、`tools/`、任何 `.eko` / `.expected`；
未做任何 git 写操作。唯一新建文件是本报告
（`doc/b04-verify-Y1-gate-truth.md`，已确认是我这一轮唯一的 `??` 新增）。
临时脚本置于 `%TEMP%\opencode\`，收尾已清理。

> 开工时 `git status --porcelain` = **73 行**；收尾 = **77 行**。
> 差的 4 行是 `doc/b04-verify-Y1-gate-truth.md`（我的报告）
> ＋ `doc/b04-verify-Y3/Y4/Y5` 三份**别的验收线**在这期间各自落的报告。
> `test/` 下无任何变化：4 个 ` M`（gen_expected / mkexpected / verify_errmsg /
> verify_escape_summary）与 27 对 `nogc_*.eko`+`.expected` 的 untracked 状态
> 开工与收尾完全一致。
> `ci_check.py` 的报告写在 `build/agent-ci/`，而 `.gitignore:1` 就是 `build/`，
> 所以它不进入 porcelain —— 这不是「没写过」，是设计上就 gitignore。

> 采集原始输出时踩过一个坑，值得记下来：PowerShell 的 `Out-String` 会把 python 的
> UTF-8 输出按 GBK 解码，中文全变乱码（`閫€鍑虹爜` = 退出码）。**所有数字必须
> 贴原始输出**这条纪律在 Windows 上要求用 `cmd /c "python ... > file 2>&1"` 做
> 字节级重定向，再用 read 工具读，否则贴出来的就是乱码。

---

## 1. 权威数字表

| 项 | 数字 | 来源（命令 / 口径） |
|---|---|---|
| `test/*.eko` 总数 | **145** | `Get-ChildItem test -File -Filter *.eko` |
| 有 `.expected` 的 | **103** | 目录扫描 |
| 无 `.expected`（`no_golden`） | **42** | 目录扫描；`ci_check.py` 独立报同值 |
| 孤儿 `.expected`（有 expected 无 eko） | **0** | 目录扫描 |
| 门禁实际跑的用例数 | **103** | `run_all_expected.py` 汇总行 |
| **核对：门禁跑的 = 有 `.expected` 的** | **103 = 103 ✅** | 相等，无「expected 没被认」 |
| 存量 `.expected` | **76** | 清单内非 `nogc_` 条目 |
| 本轮新增 `.expected` | **27**（非 33 ❗） | `git status` `??` 计数 |
| 清单已登记的新增 | 13 | manifest 内 `nogc_*` |
| **清单未登记的新增** | **14** | manifest 校验 P0 |
| 子目录里门禁看不见的 `.eko` | 48 | `agent-chanmin` 34 + `agent-structmin` 4 + `typecheck` 7 + `lib` 1 等 |

**任务书两处数字与实测不符，均以实测为准：**
- 「33 个新 `.expected`」→ 实测 **27**（`git status` 里 `??` 的 `.expected` 计数，`test/nogc_*.eko` 同为 27）
- 「verify_errmsg 预期 exit 2」未提；实测 **exit 2**，但原因是缺驱动源码（见 §2.3）

---

## 2. 逐条原始输出

### 2.1 `run_all_expected.py` — exit 0
```
==== 103 cases: 103 passed / 0 failed (vm) ====
```
**可复现性另测 10 次，10/10 完全一致**（§4.1）。

### 2.2 `run_gc_matrix.py` — exit 0
```
ekoc: D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe
sha256 跑前 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
cwd  = D:\project\litematica-preview\ekolang

  A 格 已声明+--gc=mark-sweep → GC        74
  C 格 不声明（§3.4 排除，跑原文件）       27  nogc_ 前缀（它就是无 GC 用例，声明了就自相矛盾）
  C 格 不声明（§3.4 排除，跑原文件）        2  源码已有 import（它已经在测 import 路径）

==== 103 cases: 103 passed / 0 failed (A/C) ====
     未实现: B/D 格（需 §4.2 探针 nogc_mode_oracle 提供真值；解析接口 parse_mode_assertion 已就位）
     语料 test/*.eko sha256 跑前跑后一致（145 个文件）
     ekoc.exe sha256 跑后 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79（与跑前一致，本轮结论有效）
```
74 + 27 + 2 = 103 ✅ 自洽。

### 2.3 `verify_expected_manifest.py` — exit 2（与预期一致）
```
哈希比对:              89 / 103 一致
不一致:                0
未登记（磁盘有清单无）:14
僵尸条目（清单有磁盘无）:0
孤儿基线（有 .expected 无 .eko）: 0
...
  .expected 总数        103
  .eko 总数             145
  有基线（进门禁）      103
  有 .eko 无 .expected  42  ← 这些从不被任何 runner 跑到
  其中 nogc_* 无基线   4:
      · nogc_lifetime_escape.eko
      · nogc_lifetime_nostore_ok.eko
      · nogc_lifetime_param_ok.eko
      · nogc_lifetime_scalar_ok.eko

框架层问题 (14)
  [P0] nogc_eq_array.expected 在磁盘上但不在清单里 —— 带了新基线却没登记，清单从此漏盯它。请 --update 同步
  [P0] nogc_eq_chan.expected …（同样 14 条：eq_array/eq_chan/eq_closure/eq_ctrlflow/
       eq_map/eq_nested/eq_scalar/eq_string + oom_adjacent_no_overlap/oom_align_16/
       oom_alloc_zero/oom_controlled/oom_no_free_in_none/oom_small_block）
退出码 2 —— 框架层问题（golden 清单不自洽）
```
14 个 P0 逐条列在原始输出里，全部是「同一类」：**磁盘有、清单无**。
`不一致 = 0` 说明已登记的 89 份一个字节都没被偷改 —— 防线 2 抓的是漏登记，不是篡改。

清单账面核对：`manifest.count = 89`，实际 `len(files) = 89`（自洽）；其中 `nogc_*` 13 条，
非 nogc 76 条。13 + 14 = **27** ✅ 与 git 的 27 完全对上。

### 2.4 `tools\ci_check.py` — exit 2（完整版，非 --quick，用时 260.8s + 差分）
```
源码新鲜度  : 新鲜（比所有 48 个源文件都新）
用例发现    : test/ 下 .eko 共 145 个
             有基线（run_all 的范围）103 个
             其中 test_ 前缀（差分的范围）75 个
golden 可信度: 审计自报 L1=38  L2=13  L3=22  L4=0（共 73 份）
               本门禁逐例解析 L1=38  L2=13  L3=20  L4=0  未识别=32（共 103 份）
               ⚠ 32 份未被审计分层，本门禁一律按「不可信」计
                 · 27 个 nogc_*.expected  +  test_escape_rec / test_escape_summary /
                   test_gcmark / test_native_gaps / test_range_map
静默跳过:              42 个
                       ├ 仅差分有覆盖、无基线: 20 个
                       └ 完全无人运行:       22 个
VM:                    103/103 通过
native:                96/103 通过  （未构建 3：PARSE-GAP/COMPILE-FAIL）
VM-native 逐例比对:     一致(且双侧匹配基线) 72 | 分叉 7 | 两侧同错 0 | 不一致 0
逐例分类:              FORK=7  NOT_CORROBORATED=24  PASS=72
可信通过:              49 例带独立依据（L1/L2） ＋ 23 例仅自证（L3/未分级）
                       即「72 个通过」中只有 49 个携带关于实现对错的信息
ekoc 指纹:             全程未变（1992e8ccbe3c）
test/ 目录:            全程未变（5a5b5b514596）
框架层问题 (10)   [P0]×2 来自 .expected-audit.md（引用，非本轮复现）
退出码 2 —— 框架层问题（静默跳过 / 数据源不自洽）
```
`no_golden` 实测 **42**，与我的目录扫描一致。exit 2 的直接原因是 `no_golden > 0`
（`ci_check.py:857`），不是用例失败。

### 2.5 `classify_gc_declaration.py` — exit 0
```
GC 声明化分类器   测量时刻 2026-10-01 15:22:27
口径    : test/*.eko 且有同名 .expected(与 run_all_expected.py:149-150 一致)
门禁用例 103   无 golden 42   孤儿 .expected 0   本次分类 103
  声明 DECLARE       72
  不声明 NO-DECLARE   31
  需人工 MANUAL       0
  判据命中次数      R1=27  R2=2  R6=3
```
72 + 31 = 103 ✅。
**与 `run_gc_matrix.py` 的 74/29 差 2 例**：`classify` 多算 `test_coroutine_args` /
`test_goroutine` 为 NO-DECLARE（R6 unordered 判据），`run_gc_matrix` 的
`declare_decision` 没有 R6 规则所以把它们算进 A 格。两工具口径不同，不是 bug，
但**同一个「该不该声明 GC」的问题有两个不同答案**，收口时必须挑一个。

### 2.6 `verify_errmsg.py` — exit 1，但 31 个 FAIL 全是环境假象

**按任务书原样跑**（只设 `EKO_BIN`）：
```
  FAIL  semi_shortdecl_ok
        - 期望 rc=0，实际 rc=3221225781（stderr: ）
        ... 共 31 条 FAIL，全部 rc=3221225781
==== 32 checks: 1 passed / 31 failed ====
```
`3221225781 = 0xC0000135 = STATUS_DLL_NOT_FOUND`。

**根因（已定位，非产品缺陷）**：`verify_errmsg.py:41` 写死
`EKOC = os.path.join(ROOT, "interpreter", "ekoc.exe")`，**无视 `EKO_BIN`**；
而 `interpreter/` 目录下没有任何 MinGW DLL（实测 `Get-ChildItem interpreter -Filter *.dll`
返回空）。`build/baseline/` 里放着那三个 DLL，`interpreter/` 里没有。

受控 A/B 实测：
```
### TEST A: interpreter\ekoc.exe，无额外 PATH（门禁原本的跑法）
exit=-1073741515            (= 0xC0000135 STATUS_DLL_NOT_FOUND)
--- a.txt ---  (空)

### TEST B: 同一个 exe，加 mingw64 DLL 到 PATH
exit=0
--- b.txt ---  3
```
把 `build\baseline`（钉住的那三个 DLL）加进 PATH 重跑同一脚本：
```
==== 32 checks: 32 passed / 0 failed ====
```
并核对 `interpreter\ekoc.exe` 的 sha256 = `1992e8cc…fcf79`，与基线**完全相同** ——
所以「32/32 通过」跑的就是被钉住的那个二进制，结论有效。

> **这条必须上报**：任何按任务书原样跑的人，都会得到「31 个产品缺陷」，
> 而这 31 个缺陷一个都不存在。`gen_expected.py` / `mkexpected.py` 已改用
> `EKO_BIN` 优先（见其注释「与 run_all_expected.py:38 同一取值口径」），
> **但 `verify_errmsg.py` 是全仓最后一个漏网的写死路径**。
> 这是**验收线的发现**，不是我修的（禁止改 `test/`）。

### 2.7 `verify_escape_summary.py` — exit 2（环境缺件，非产品结论）
```
ENV: 缺少 D:\project\litematica-preview\ekolang\build\agent-b01\escape_summary.cpp（摘要驱动源码）
=======================================================================
B1 逃逸摘要验证
=======================================================================
用例总数：145（有 golden 103 / 无 golden 42）
  注：任务书写 74，实际 145 —— 套件在别的 session 里变动过，如实报告
[1/4] opcode 摘要表覆盖自检
  built cover_check.exe
  opcode 覆盖自检 PASS（99）
  PASS: 0 uncovered opcode / 0 unhandled AST node；1 项内建走保守兜底（安全方向，不计门禁）
[2/4] 逐用例跑摘要（判：崩溃 / 死循环 / 收敛）
```
该脚本 `build/` 到 `build/agent-b01/`（不在禁止范围），`git status` 前后 73 行不变。
阶段 [1/4] 通过，阶段 [2/4] 因驱动源码缺失而 `EXIT_ENV=2`。
**未验**：逃逸摘要在 103 个用例上的行为，只有 opcode 覆盖自检这一项拿到了结论。

### 2.8 `--force` 确实存在，且防线 1 真的拦得住
```
$ python test\gen_expected.py --help
usage: gen_expected.py [-h] [--force] name
options:
  --force     允许覆盖已存在的 .expected(默认拒绝并退出非 0)
覆盖已有 .expected 必须显式加 --force。golden 是门禁里唯一人工审过的真相,误覆盖等于把当前行为固化成正确。

$ python test\mkexpected.py --help
usage: mkexpected.py [-h] [--force] [names ...]
  --force     允许覆盖已存在的 .expected(默认拒绝并退出非 0)
```
`--help` 在 argparse 阶段就退出，不碰磁盘 —— 这次调用对仓库零写入（已由 porcelain 73 行不变佐证）。

**防线 1 实测**（拿一份已存在的 golden 试覆盖）：
```
$ python test\gen_expected.py nogc_eq_scalar     # 不带 --force
exit=1
refusing to overwrite existing D:\...\test\nogc_eq_scalar.expected
         确认新输出确实正确后,显式加 --force 重跑。
→ hash 未变 = True   mtime 未变 = True

$ python test\mkexpected.py nogc_eq_scalar       # 不带 --force
exit=1
refusing to overwrite existing test/nogc_eq_scalar.expected
→ hash 未变 = True
```
**实测通过**：两个脚本都在跑 VM 之前就拒绝，`mtime` 都没动。
§4.3 记的那个「顺手跑一下就固化基线」的入口确实被堵住了。

---

## 3. 33 份新 golden 到底是不是「手写且正确」？

这是本次验收的核心问题，逐项给证据。

### 3.1 不是机器抓取，至少两份有独立推导 ✅

`nogc_eq_scalar.eko:127-128` 在**源码注释里**写下了期望值：
```
整数: Σ(2i-(i+1)) = Σ(i-1) = N(N-1)/2 - N = 287988000 - 24000 = 287964000
浮点: Σ(2.0i-0.5)  = N(N-1) - 0.5N   = 575976000 - 12000 = 575964000
```
我**独立重算**（未运行 VM）：
```
sum_i        = 287988000
int  = sum(2i-(i+1)) = 287964000     ← 与 golden line 42 一致
float= sum(2.0i-0.5)  = 575964000     ← 与 golden line 43 一致
```
golden 实测：`churn int sum 287964000` / `churn float sum 575964000`。
**这是真独立依据**：期望值能从数学推出来，不必先问实现是什么。
L1 级，不是同义反复。

`nogc_mode_oracle.eko:20-26` 同样预先写明两种后端的 `--gc-stats` 期望值。我实测：
```
--gc=mark-sweep → collections:11  objects_alive:1756  bytes_freed:11525184
--gc=none       → collections:0   objects_alive:30004 bytes_freed:0
```
与注释**逐项吻合**，且 `bytes_freed` 在 arena 下恒为 0（维度 5 的前提）。
该探针**有真实区分度**（1756 vs 30004，约 17 倍）—— 注释里担心的
「普通小程序 stats 逐字节相同」在这里不成立。

### 3.2 但 golden 对内存策略不敏感，只能证明「自洽」不能证明「正确」⚠

27 份新 golden 在**两种后端**下各跑一次（源码复制到临时区，`test/` 零写入）：
```
  两种后端都与 golden 逐字节相同: 26
  仅一种后端匹配(模式敏感):        1
  两种后端都不匹配:                0
==== 27 cases: 26 both-mode-match / 1 mode-sensitive / 0 both-fail ====
```
26 份在 arena 和 mark-sweep 下输出完全一样。**这是必然的**——标量算术、map、
slice 的结果本来就与内存策略无关。所以「两种模式都过」这件事，
对绝大多数用例只能证明**当前实现与基线自洽**，不证明 GC 语义正确。

真正能区分后端的是 `--gc-stats` 的 `collections`，而 `run_gc_matrix.py`
的 `CELLS_ENABLED = ("A","C")` 明确写着 **B/D 格未实现**：
```
未实现: B/D 格（需 §4.2 探针 nogc_mode_oracle 提供真值；解析接口 parse_mode_assertion 已就位）
```
探针 `nogc_mode_oracle` **已经存在且实测有效**，但门禁还没用它。
**这是当前最值钱的一步**：一行 `CELLS_ENABLED` 就能把「模式断言」从零变成有。

### 3.3 实测发现：一个新用例有 3% 概率真失败 ❗

`nogc_eq_chan` 在我的双后端扫描里 `--gc=mark-sweep` 失败，定量复测：
```
nogc_eq_chan flake 率测量：默认模式 × 100 次
  匹配    97 / 100
  不匹配   3 / 100   → flake 率 = 3.0%
---- 第 35 次失败 (rc=0, 实得 19 行 / golden 19 行) ----
  缺行: ['H8-recv-4242']
  多行: ['H8-recv-nil']
（第 36、54 次失败形状完全相同）
```
按后端分开测（各 120 次）：
```
后端             与 golden 匹配     出现 H8-recv-nil
none           120/120           0
mark-sweep     118/120           2
```
失败时 stdout **行数不变**，只是 `H8-recv-4242` 变成 `H8-recv-nil`：
```
  10| nogc_eq_chan sync done
  11| H8 main-sent
  12| H9 main-dispatched
  13| nogc_eq_chan done
  14| H8-recv-nil          ← 应为 H8-recv-4242
  15| H9-val-101
```
**定性：值错，不是打印顺序问题。** `c0` 是 cap=0 无缓冲 channel，主协程
`c10 <- 4242`，worker 执行 `print("H8-recv-" + (<-c0))`。协程**偶尔收到 nil**。

这正是 `.eko` 头部 [缺陷 A]（`nogc_eq_chan.eko:25-27`）描述的那类问题的**变种**：
无缓冲 channel 交接在时序不巧时给出 nil 而非阻塞/报错，**静默给错答案**。
而头部 `:169-174` 自称「1 个协程 + 主协程 send 的组合实测 20/20 稳定」——
**这句被我的 100 次实测证伪**（3/100 失败）。20 次的采样量根本看不出 3% 的 flake。

`test/agent-chanmin/P10_unbuffered_handoff_go.eko` 是同一形状的探针，
100 次实测只有两种输出、两种都**语义正确**（仅并发打印顺序不同）：
```
  99 x  rc=0 | MAIN SENT 5 / RECEIVER GOT: 5
   1 x  rc=0 | RECEIVER GOT: 5 / MAIN SENT 5
```
所以缺陷**不在**「无缓冲交接」这个机制本身，而在 `nogc_eq_chan` 的具体形状
（它先做了 3000 次分配压力 + 多 channel，再起协程）。
**这一点很重要**：说明 flake 有触发条件，不是纯随机噪声，值得单独定位。

**对门禁的影响**：`run_all_expected.py` 每例只跑 1 次，所以它有约 3% 概率
把这一条报成 FAIL —— **「103/103」不是稳定数字**。不过我也实测了 10 次连跑：
10/10 全部 103/103（§4.1），因为 97%^10 ≈ 74%，10 次内不撞上很正常。
**结论：103/103 在实践中大体稳定，但它是单次采样的结果，不是保证。**

### 3.4 native 侧：7 个 FORK，4 个是新增用例 ✅（golden 抓到了真东西）

`run_all_expected.py --target native --list-classes`：
```
[FAIL] nogc_eq_array.eko              (COMPILE-FAIL, exit=1)
[FAIL] nogc_eq_chan.eko               (ERROR(rc=1), exit=1)
[FAIL] nogc_eq_closure.eko            (COMPILE-FAIL, exit=1)
[FAIL] nogc_scope_shadow_redeclare.eko(COMPILE-FAIL, exit=1)
[FAIL] test_chan_type.eko             (ERROR(rc=1), exit=1)
[FAIL] test_channels.eko              (ERROR(rc=1), exit=1)
[FAIL] test_escape_summary.eko        (ERROR(rc=1), exit=1)
==== 103 cases: 96 passed / 7 failed (native) ====
```
我逐个抓了 g++ 的真实报错（不是转述）：
```
nogc_eq_array.gen.cpp:129: error: no match for 'operator<' (operand types are 'EkoValue' and 'long long int')
nogc_eq_array.gen.cpp:130: error: cannot convert 'EkoValue' to 'long long int'
nogc_eq_closure.gen.cpp:249: error: invalid initialization of reference of type 'const EkoValue&' from expression of type 'long long int'
nogc_scope_shadow_redeclare.gen.cpp:94: error: redeclaration of 'EkoValue x'
nogc_eq_chan: 原生编译错误: native backend: 不支持的语句类型
```
**4 个是本轮新增用例**（都是 `??` untracked）：数值/闭包场景下 `EkoValue` 与
`long long` 的 C++ 类型不匹配、作用域遮蔽 redeclaration 撞车、chan 整类语句
native 后端不支持。这正是 `.expected` 该干的活——**抓到了实现落后于语料**。
另外 3 个（`test_chan_type` / `test_channels` / `test_escape_summary`）
是**存量**问题：`.expected` 为 TRACKED 且清单哈希一致（`不一致: 0`），
与本轮 16 条线无关。

### 3.5 门禁看不见的地方 ⚠

`test/` 的子目录里有 **48 个 `.eko`、0 个 `.expected`**。两个 runner 都是
非递归扫描（`run_all_expected.py:149`、`ci_check.py:155`），所以：
- `test/agent-chanmin/` 34 个 channel 探针（**含 P08/P09/P10 这些缺陷挖掘点**）
- `test/agent-structmin/` 4、`test/typecheck/` 7、`test/lib/` 1

全部不在任何门禁范围内。**语料比门禁认的多 48 份**。这不是本轮引入的，
但它意味着「103」这个数字离「测试资产总量」差得很远，
报数时必须写清楚分母是「有基线的」，不是「仓库里的」。

---

## 4. 分类：实测通过 / 实测不通过 / 只是分析 / 没验

### 4.1 实测通过 ✅
| 事项 | 证据 |
|---|---|
| `run_all_expected.py` 103/103 且可复现 | 汇总行 + 10 次连跑 10/10 一致 |
| `run_gc_matrix.py` 103/103，74+27+2 自洽 | 原始输出；跑前跑后 exe/语料哈希一致 |
| 门禁跑的用例数 = 有 `.expected` 的数 | 103 = 103，无未识别 expected |
| 已登记的 89 份 golden 未被篡改 | 清单校验 `不一致: 0` |
| `--force` 存在且防线 1 拦得住覆盖 | 两个脚本 exit 1，mtime 未变 |
| `nogc_eq_scalar` 的两个校验和是独立推导 | 我独立重算 287964000 / 575964000，与 golden 一致 |
| `nogc_mode_oracle` 探针有真实区分度 | 实测 collections 11 vs 0，objects_alive 1756 vs 30004 |
| 27 份新 golden 无孤儿、无篡改 | 孤儿 0、僵尸 0 |
| `no_golden = 42` 三处口径一致 | 目录扫描 / ci_check / manifest 校验 |
| 基线 exe 全程未变 | 跑前跑后 sha256 相同，ci_check 自身也报「全程未变」 |

### 4.2 实测不通过 ❌
| 事项 | 证据 |
|---|---|
| **`verify_expected_manifest.py` exit 2** | 14 份新 golden 未登记清单（§2.3） |
| **`tools\ci_check.py` exit 2** | `no_golden=42` + 32 份未被审计分层 + 7 个 FORK |
| **`verify_escape_summary.py` exit 2** | 缺 `build/agent-b01/escape_summary.cpp`，阶段 2/4 未验 |
| **`verify_errmsg.py` 原样跑 exit 1（31 FAIL）** | 假缺陷：DLL 环境问题，真值 32/32（§2.6） |
| **`nogc_eq_chan` 有 3% 概率真失败** | 100 次 97/100，值错 `H8-recv-nil`（§3.3） |
| 4 个新用例 native 编译失败 | g++ 报错原文（§3.4） |
| `.eko` 头部「20/20 稳定」不成立 | 被 100 次实测证伪 |
| 48 个子目录 `.eko` 无基线、门禁看不见 | 目录扫描 |
| `classify` 与 `run_gc_matrix` 声明口径差 2 例 | 72/31 vs 74/29（§2.5） |

### 4.3 只是分析（我没跑出结论，只是读代码/看别人的结论）
- `.expected-audit.md` 的 L1/L2/L3/L4 分级是**审计作者的手工清点**，
  `ci_check` 自己解析出 L3=20 而审计称 22（差 2），并如实报出这个差额。
  我**没有独立复核分级本身是否正确**，只核实了「32 份未被识别」这一事实。
- 引用 `ci_check` 转述的 `[来自 .expected-audit.md P0-A/P0-B]` 两条 P0，
  我**没有独立复现**它们。
- `native 96/103` 中的「未构建 3：PARSE-GAP/COMPILE-FAIL」分类，
  我只逐个抓了 4 个新用例的 g++ 报错；`test_chan_type` 等 3 个存量的
  具体失败原因**没逐个深挖**（只确认与本轮无关）。
- `run_gc_matrix.py` 的 lexical_preflight 只告警不否决，我**没有**统计
  有多少用例带告警（正常输出里不打印）。
- `diff_backends` 本轮**没有真跑**：`ci_check` 复用了 14:31 的旧报告
  （mtime 早于我这一轮，且报告文件里不含 ekoc 指纹 —— 这正是 ci_check 自己
  报的 P1-2）。**所以「VM-native 逐例比对 72 一致 / 7 分叉」这个数字
  是基于复用报告的，不是本轮新测**。这是本报告最大的证据强度缺口。

### 4.4 没验
- 逃逸摘要在用例上的实际行为（驱动源码缺失，只拿到 opcode 覆盖自检）。
- B/D 格模式断言（探针已就位，门禁未启用）。
- 48 个子目录 `.eko` 的任何行为。
- `--target both` 下 native 与 VM 的**本轮**一致性（见 4.3 最后一条）。
- 27 份新 golden 里另外 24 份的语义正确性 ——
  我只逐字节验证了「与实现输出一致 + 两后端一致」，
  **没有**为其中每一份独立推导期望值。`nogc_eq_scalar` 和 `nogc_mode_oracle`
  有独立依据；其余 25 份的 golden **仍可能是从实现抓回去的同义反复**
  （`ci_check` 把它们全算进「未识别 = 一律按不可信计」的 32 份里，这个判断我认同）。

---

## 5. 建议（按性价比排序，均需实现线动手，我只报告）

1. **补 14 份清单**：`python test\verify_expected_manifest.py --update`
   —— 一条命令，消掉 exit 2 里最大的一块。
2. **`verify_errmsg.py:41` 改成 `EKO_BIN` 优先**（照抄 `gen_expected.py:19-21`
   的三行）。不改的话下一个人还会看到 31 个假缺陷。
3. **`nogc_eq_chan` 定位 nil 交接的时序条件**。它已经把 arena/mark-sweep
   的差异和触发形状缩小到「压力分配 + 多 channel 之后再起协程」，
   是很有价值的一手线索。修好之前，golden 记录的是 97% 的幸运结果。
4. **`run_gc_matrix.py` 的 `CELLS_ENABLED` 加 B/D**：探针已实测有效，
   这一步把「模式断言」从零变成有，且能顺手抓 4 个 native 编译失败。
5. **统一声明口径**：`classify_gc_declaration.py` 的 R6 与
   `run_gc_matrix.declare_decision` 取一个，别留 72/31 和 74/29 两个答案。
6. **门禁的「跑 1 次」改成至少对 unordered 用例跑 N 次**，
   否则 3% flake 会让权威数字自己漂。

## 6. 一句话交账

VM 门禁**形式上全绿**（103/103，可复现），但这轮验出的实质问题是：
**14 份新 golden 未登记清单（exit 2）、27 份新 baseline 只被单根轴验证且未进审计分级、
4 个新用例 native 编译不过、1 个新用例有 3% 概率真失败**。
另有**一个验收线自己的发现**：`verify_errmsg.py` 写死 exe 路径且缺 DLL，
会把 31 个不存在的缺陷报成 FAIL —— 这是全仓最后一个漏网的写死路径。
任务书的「33 个新 .expected」实为 **27** 个。