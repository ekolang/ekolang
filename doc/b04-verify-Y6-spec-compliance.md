# B04 验收线 Y6:交付物 vs 方案规格 逐条对账

> **性质:独立复验,不是转述。** 本线未参与任何实现。
> 基线:`build/baseline/ekoc.exe`
> sha256 = `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
> (本线开工前 + 全部测量跑完后各校验一次,一致)
> cwd 一律 `D:\project\litematica-preview\ekolang`
>
> **只读纪律遵守情况:** 未修改 `test/` 任何文件、未改 `interpreter/**`、
> 未改 `tools/**`、未改任何 `.eko` / `.expected`,未执行任何 git 写操作。
> 唯一新建文件 = 本文。临时脚本在 `%TEMP%\opencode\`,已清理。

---

## §0 结论先行

**规格对账整体成立,但有 5 处实质偏离、3 处「比方案多做了」、1 处新发现的
P0 级问题(27 个新 `.expected` 里有 1 个是竞态固化),以及 3 条被点名复核的
结论里 2 条「结论对、理由错」。**

一句话分档:

| 档 | 数 | 说明 |
|---|---|---|
| ✅ 规格符合 | 8 线 | 维度 1a/1b、维度 2、维度 3a、维度 3b、B4.1、no_golden、B4.0.3(骨架存在)、B2 |
| ⚠ 偏离规格 | 5 处 | B4.0.1 改动量超 4~9 倍;B4.0.2 清单当前不自洽;维度 6 多交 1 例;V5 数字比实测低;B01 只跑通 1/4 |
| ⬆ 比方案多做了 | 3 处 | 维度 4 一例 B→A 改判、维度 6 一例 B→A 改判、B01 线额外交了 `doc/b01-escape-summary.md` |
| 🔴 新发现 | 1 | `nogc_eq_chan` 是竞态用例,golden 记录的行为有 **3% 概率不成立** |

---

## §1 全量数字(目录扫描,未写死)

```
$ python -c "import glob,os; ..."
test/*.eko      = 145
test/*.expected = 103
no_golden       = 42
orphan golden   = 0
subdir .eko     = 48
```

```
$ git status --porcelain | Select-String '^\?\?.*\.expected'   → 28 条
  其中 27 条是 test/nogc_*.expected,第 28 条是 test/.expected-manifest.json
$ git status --porcelain | Select-String '^ M.*\.expected$'   → 空
```

**⇒ 新 `.expected` 实测 = 27 个,不是派单里写的 33 个。**
按维度拆分(全部实测):

```
dim1 eq_*      = 8
dim2 scope_*   = 2
dim3 escape_*  = 1
dim4 alias_*   = 4
dim5 oom_*     = 6
dim6 root_*    = 5
probe oracle   = 1
─────────────────────
小计(新交付)   = 27   ← 全部自带 .expected,no_golden 未增
lifetime_*     = 4     ← 方案 §0.2 点名的历史欠账,4 个仍无 .expected(合规,不在本批)
```

方案 §2 汇总表给的「阶段 A 可写 = 26」。**实际交付 27,多 1 例,原因见 §3.6。**
`no_golden = 42` 与方案 §0.2 一致 —— §0.2 那条硬约束(新用例第一天就得有 golden)
**实测成立**,27 个新用例无一落入 `no_golden`。

---

## §2 逐线对账表

| 线 | 方案要求 | 交付物(实测存在) | 判定 |
|---|---|---|---|
| B4.0.1 | 防线1:两个脚本加 `--force`,**各 3~5 行** | `test/gen_expected.py` `test/mkexpected.py` | ❌ **改动量 4~9 倍超规格** |
| B4.0.2 | 防线2:`.expected-manifest.json` + 校验,**不碰 ci_check** | 两个文件都在;`ci_check.py` 零改动 ✅ | ⚠ 文件齐但**清单当前不自洽,校验 exit 2** |
| B4.0.3 | `run_gc_matrix.py` 骨架,**不动 run_all_expected** | `test/run_gc_matrix.py`(389 行) | ✅ `run_all_expected.py` **零改动** |
| 维度 1a/1b | 8 例,全阶段 A | `nogc_eq_{scalar,array,map,string,nested,ctrlflow,closure,chan}` | ✅ 8/8 齐,每个都带 `.expected` |
| 维度 2 | **A2/B3** —— B 的 3 个只调研不建 `.eko` | 2 `.eko` + `b04-d2-scope-findings.md` | ✅ 3 个阶段 B **实测零 `.eko`** |
| 维度 3a | **A1/B3** | 1 `.eko` + `b04-d3-escape-findings.md` | ✅ 合规 |
| 维度 3b | **A0/B4** —— 一个 `.eko` 都不该建 | `b04-d3b-stageB-criteria.md` | ✅ **实测零 `.eko`** |
| 维度 4 | A4/B2 | 4 `.eko` + findings | ⬆ 交付 4 例,但**含 1 例 B→A 改判** |
| 维度 5 | A6/B0 —— 全阶段 A | 6 `.eko` | ✅ 6/6 |
| 维度 6+探针 | A4/B1 + 探针 | **6** `.eko`(5 root + 1 oracle) | ⚠ **比方案多 1 例** |
| V5 | 查清 `--quick` 是慢还是卡 | `b04-v5-ci-check-timing.md` | ✅ 回答了「慢」;数字比实测低 ~20% |
| B01 | 重建 `cover_check.cpp` | `build/agent-b01/` | ⚠ 文件在,**脚本 4 步只跑通 1 步** |
| no_golden | 只读盘点 | `b04-no-golden-inventory.md` | ✅ 真只读,42 核对无误 |
| B2 | 只读调研 | `b2-escape-analysis-plan.md` | ✅ 真只读,结论成立(§5.3) |
| B4.1 | 判据脚本化 | `test/classify_gc_declaration.py` | ✅ 实跑 exit 0 |

### 2.1 B4.0.1:改动量远超「各 3~5 行」

```
$ git diff --numstat test/gen_expected.py test/mkexpected.py
23	6	test/gen_expected.py
35	7	test/mkexpected.py

$ foreach ... Measure-Object -Line
test/gen_expected.py: HEAD=25 now=36 delta=11
test/mkexpected.py:  HEAD=60 now=80 delta=20
```

方案 §4.3 防线 1 写「**改动量:两个脚本各加 3~5 行**」。实测:
`gen_expected` 改了 29 行(6.5 倍),`mkexpected` 改了 42 行(**9 倍**)。

超出部分不只是行数,**还有两处顺手改了别的东西**:

1. **两个脚本都把 `EKO` 写死改成读 `EKO_BIN` 环境变量**(超出防线 1 范围)。
   —— 这个改动本身是**对的**(原实现是全仓唯一不能换被测二进制的 runner,
   本线所有测量都得靠它),但它不是防线 1 的内容,方案里没有这一条。
2. `mkexpected` 批量模式的措辞从「regenerating」改成「generating」——
   顺手修正,无争议但同样不在规格内。

**判定:偏离规格,但偏离方向是「多做」而不是「做错」。** `--force` 语义本身实现正确:
两个脚本都在**跑 VM 之前**就拒绝(`gen_expected.py:35-37`、`mkexpected.py:47-54`),
拒绝时 exit 非 0。

> 顺带纠正一个方案 §4.3 表格里的**过期行号**:方案写 `gen_expected.py:22-25`、
> `mkexpected.py:46`。实测这两个脚本已被 B4.0.1 改动,行号失效。
> 今天的等价坐标是 `gen_expected.py:38-45`(先 `f.write` 再查 rc,
> **缺陷仍在** —— `--force` 只挡住了「顺手跑」,没挡住「明知失败还 --force」)
> 与 `mkexpected.py:57-61`(**已修**:`if v.returncode != 0: continue` 在 `io.open` 之前)。
> 两个脚本的残留风险等级现在不一样了,方案 §4.3 应更新。

### 2.2 B4.0.2:没偷偷接 ci_check,但清单当前是红的

```
$ Select-String -Path tools\ci_check.py -Pattern 'manifest|expected-manifest|verify_expected'
(空 —— 没接进去)✅ 符合方案「不碰 ci_check」

$ python test\verify_expected_manifest.py
  [P0] nogc_eq_array.expected 在磁盘上但不在清单里 …
  [P0] nogc_eq_oom_*.expected … (共 14 条 P0)
退出码 2 — 框架层问题（golden 清单不自洽）
EXIT=2

$ python -c "import json,glob,os; …"
manifest declared count field = 89
manifest files entries       = 89
on-disk .expected             = 103
on disk NOT in manifest: 14 个 (nogc_eq_* 8 + nogc_oom_* 6)
in manifest NOT on disk: []
```

**判定:「没偷偷接 ci_check」这一条通过。但防线 2 交付当天就是 exit 2。**
清单生成于维度 1 / 维度 5 两条线交 `.expected` 之前(89 vs 103),
**14 个新 golden 从此不被清单盯住** —— 这正是防线 2 自己要防的那类漏洞,
只不过发生在清单自己身上。修法就是文档自己写的 `python test\verify_expected_manifest.py --update`。

### 2.3 B4.0.3:run_all_expected.py 零改动 ✅,但新 runner 自己报 1 个失败

```
$ git status --short test/run_all_expected.py tools/ci_check.py
(空 —— 两个文件零改动)✅

$ python test\run_gc_matrix.py
[MISMATCH] nogc_eq_chan.eko  cell=C rc=0
    line 12: expected='H8-recv-4242'  got='H8-recv-nil'
==== 103 cases: 102 passed / 1 failed (A/C) ====
EXIT=1   elapsed=10.5s
```

骨架功能(`合成副本 / 固定 exe + 跑前跑后 sha256 / cwd=ROOT / is_unordered`)
全部在位,A/C 两格可跑,B/D 格按方案 §4.2 刻意留空并写明了接口预留 —— **符合方案要求**。

**但它第一次跑就抓到了一个真问题,见 §4。**

### 2.4 三个「全阶段 B / 不该建 `.eko`」的零 `.eko` 实测

```
$ Test-Path test\<name>.eko   逐个
nogc_scope_exit_unreachable  eko=False   nogc_scope_block_end      eko=False
nogc_scope_defer_ref         eko=False   nogc_escape_return_nested eko=False
nogc_escape_store_map        eko=False   nogc_escape_store_field   eko=False
nogc_escape_closure_capture  eko=False   nogc_escape_closure_nested eko=False
nogc_escape_goroutine_send   eko=False   nogc_escape_chan_send     eko=False
nogc_alias_map_value_ref     eko=False   nogc_alias_append_no_move eko=False
```

**12/12 全 False。维度 2 的 3 个阶段 B、维度 3 的 7 个阶段 B(3a/3b 合起来 8 个里只交 1 个)、
维度 4 的 2 个阶段 B —— 全部零 `.eko`,零改名偷建。**
这是本次验收里最干净的一条:**「不该建的真的没建」,而且是可验证的。**

### 2.5 V5:回答了「慢还是卡」,我独立复现了,且数字偏低

```
$ python tools\ci_check.py --quick   (复用已有差分报告)
=== EXIT=2 elapsed=5.3s ===

$ python tools\ci_check.py --quick --no-reuse-diff
  · diff_backends          exit=1  用时 289.8s
=== EXIT=2 elapsed=294.7s ===
```

**答案:慢,不是卡。** 与交付文档一致。而且我实测的因果链也对上了:
复用差分报告时 5.3 秒跑完,不复用时 294.7 秒,**全部时间在 `diff_backends` 这一步**
(289.8s / 294.7s = 98.4%)。交付文档定位的根因 —— `ci_check.py:598` 给 `--quick`
的 `diff_err` 只赋了一句文案、**没有任何控制流挡住 `:620-623` 真的去跑差分** ——
我读代码独立确认成立,不是编的。

**偏离:交付文档报 220.1~237.2s,我实测 289.8s,低约 20%。**
方向不变(仍是「慢」,且远超 300s 超时的解释),但**那些秒数不能当基线引用**。

另外交付文档漏报了一件事,`--quick` 自己的退出码是 **2**,报告末尾写:
> 「`--quick` 不是完整门禁,不能用于判定『全绿』」
—— 也就是说 `--quick` 这个名字有误导性:它既不 quick(294.7s),也不完整(native 全未验证)。
这是比「慢还是卡」更有用的一条结论,交付物没把它放在 §0。

### 2.6 B01:4 步只跑通 1 步

```
$ Get-ChildItem build\agent-b01
cover_check.cpp   34676
cover_check.exe  460779
libgcc_s_seh-1.dll / libstdc++-6.dll / libwinpthread-1.dll

$ python test\verify_escape_summary.py --help
[1/4] opcode 摘要表覆盖自检
  built cover_check.exe
  opcode 覆盖自检 PASS（99）
  PASS: 0 uncovered opcode / 0 unhandled AST node
[2/4] 生成逐函数摘要（形参判定 / 递归 / 收敛）
ENV: 缺少 D:\...\build\agent-b01\escape_summary.cpp（摘要驱动源码）
EXIT=2
```

脚本要求的 5 个源文件里,**只有 `cover_check.cpp` 在**:
`escape_summary.cpp`(`:138`)、`EkoEscapeProbe.hpp`(`:176`)、
`probe_dump.cpp`(`:506`)、`probe_escape_positive.eko`(`:784`)全部缺失。

**判定:`[1/4]` 跑通,`[2/4]` 环境失败,`[3/4]` `[4/4]` 根本没到。**
方案派单要求「脚本 4 步都跑通了吗」—— **答案是否**。
`doc/b01-escape-summary.md` §4 那张「全部实测,无估算」的表(118/118、21/21、
阳性对照 PASS、反向不一致 0)**今天无法复现**,因为驱动它的源码不在仓库里。

> 注意 `build/` 在 `.gitignore` 里(实测 `.gitignore` 含 `build/`),
> 所以这些源码从设计上就不该只活在 `build/` 下。**这是交付形态问题,不是执行问题。**

### 2.7 no_golden / B2:真只读 ✅

- `test/` 下 62 条改动**全部是 16 条线自己的交付物**,`git status` 里没有任何
  「说不清是谁改的」条目。
- `no_golden = 42` 我独立扫描复现,与交付文档逐名一致,**无虚报**。
- `orphan golden = 0` —— 103 个 `.expected` 全有同名 `.eko`,包括
  `test2.expected` ↔ `test2.eko` 这种非常规命名,没有漏配。
- B2 文档 64868 字节纯文本,`git status` 无对应代码改动,**只读成立**。

---

## §3 三处「比方案多做了」的地方(逐条列出,不算错)

### 3.1 维度 4:`nogc_alias_closure_capture_ref` 从 B 改判为 A

`doc/b04-d4-alias-findings.md:27` 自己标了 **「B → 改判 A(依据见 §2.4)」**。
改判给了依据,不是偷偷改。**接受。**

### 3.2 维度 6:`nogc_root_gc_parity` 从 B 改判为 A

`test/nogc_root_gc_parity.eko:4` 头部:
> `阶段 A(它的实战价值在阶段 B,预设判据)。如果默认路径真的实现,这仍是阶段 B 预设判据`

同一句既说 A 又说 B,但**今天确实可跑、确实进了门禁**,所以算 A 交付。
**接受,但措辞要改** —— 一个用例的头部同时声明两个阶段,是给未来的自己埋歧义。

### 3.3 维度 6 交付 5 例 vs 方案 A4 —— **这才是 §1 那个「多 1 例」的来源**

方案 §2 维度 6 汇总写「5 例 / A4 / B1」。实测交付 **5 个 `nogc_root_*` 全带 `.expected`**,
加上 `nogc_mode_oracle` 共 6 个新 `.eko`。

维度 6 的 5 例里,方案标 B 的那 1 例就是 `nogc_root_gc_parity`
(它的风险原文:「两种模式对根集合的定义一致」—— 在默认路径落地前确实测不到新增量)。
该线把它的**第一阶段**做成了可跑的 A 版本。**这是加法不是减法,接受。**

### 3.4 B4.1:方案 §3.4 伪码被换成 6 条规则码判据

`doc/b04-1-classifier.md` §0 报方案 §3.4 判据表「有三处需要更正」,其中
「判据 3『断言依赖编译期错误』静态做不到」这一条我认同并实测认可:
`test_bad` / `test_ast` / `test_ast2` / `test_bad_bare` 四个都是「一行文本 + 一个错误串」,
没有任何词法标志能分开语法/语义。该线改用运行时探针 R4(`--gc=none` 下 rc≠0 → 不声明),
**这是把不可执行规格换成可执行规格,方向正确。**

### 3.5 B4.1「不硬编码名单」实测成立

```
$ python test\classify_gc_declaration.py     → EXIT=0
```
脚本每条判据都从目录状态推导,与 §0.1 的「门禁数字是移动靶」一致。
脚本自己的输出也带「这是某一时刻的快照,不要抄进常量」的警告。**合规。**

### 3.6 额外发现:一个**不在派单清单里**的交付物

`doc/b42-mode-assert-spec.py` 未出现在任何一条派单里,但它是维度 6 线交的
「模式断言解析契约参考实现」。实测能跑:

```
$ python doc\b42-mode-assert-spec.py
SELF-TEST PASSED (7 cases)   EXIT=0
```

小瑕疵:文件头 usage 写 `python doc/b42_mode_assert_spec.py`(下划线),
实际文件名是连字符 `b42-mode-assert-spec.py`。**照抄 usage 会 FileNotFound。**

---

## §4 🔴 新发现:`nogc_eq_chan` 的 golden 记录了一个 3% 不成立的行为

这是本次验收最重要的独立发现,**16 条线没有一条报出来**。

### 4.1 现象

```
$ 300 次连跑 test/nogc_eq_chan.eko(默认路径,--no-cache)
RESULT nogc_eq_chan 300 runs: ok=291 nil=9
```

`nil` 出现在 `H8-recv-nil` 这一行,而 golden 写的是 `H8-recv-4242`。
两次独立抽样一致:

```
20 次:  4242=18  nil=2
8 次:   两个变体 {bb374f10a3d1: 7, 5a783541a835: 1}
40 次:  4242=40  nil=0        ← 也会完全不出现
300 次: ok=291    nil=9
```

`bb374f10a3d1` 就是 golden 的 sha(实测 `nogc_eq_chan.expected` 的 sha256 前 12 位)。
**⇒ 失败率约 3%,且不是每次都能复现。**

### 4.2 竞态根源在用例自己

`test/nogc_eq_chan.eko:179-194`:

```go
func worker(c0, w1) {
    print("H8-recv-" + (<-c0))     // ← 协程侧 park 在 <-c0 上
    …
}
c10 := make(chan int, 0)            // 无缓冲
go worker(c10, w1)
c10 <- 4242                         // ← 主协程侧可能 park 在 <-c0 上
```

无缓冲 channel 上的 send/recv 交接,谁先 park 决定这条 `H8-recv-` 会不会拿到 `nil`。
用例头部注释里引用的「缺陷 A」只覆盖了「**主协程 receive**」的方向,
**没覆盖「主协程 send 时协程先 park 在 recv 上」这个对称方向**。

### 4.3 为什么会固化进 golden —— 正是方案 §4.3 记录的那个威胁

方案 §4.3 原文:
> 「**任何一次「手滑跑一下」都能把当前错误行为固化成基线。**」

`.expected` 里写的是 `H8-recv-4242`,而这**恰好是多数派**。
写 golden 的那一轮(以及之后每一轮验证)跑的都是多数派那一支,所以看不出问题。
**防线 1/2 都防不住这个**:哈希一致、清单登记、`gen_expected` 拒绝覆盖 —— 全部通过,
因为 golden 本身记录的就是「偶尔错」的程序。

### 4.4 用例头部那句自评已被实测推翻

`test/nogc_eq_chan.eko:174`:
> 「1 个协程 + 主协程 send 的组合实测 **20/20 稳定**(两种模式各 10 次)」

**实测 300 次跑出 9 次不一致。20/20 的样本量不够。**
这条自评不是编的(20 次确实全过),但它被当成了「已证明稳定」的依据 ——
而 §0.1 的教训正是「小样本数字是移动靶」。

### 4.5 它已经造成了一次实测失败

`run_gc_matrix.py` 第一次跑就抓到了(`§2.3`),`run_all_expected.py` 我连跑 3 次
恰好全过(103/103 ×3)。**所以这是一个潜伏的、概率约 3% 的门禁随机失败。**

### 4.6 处置建议(本线无权改,只给方向)

1. `.eko` 的并发段要么去掉这个交接点,要么**换成有缓冲 channel**
   (`make(chan int, 1)` 让 send 不 park),把竞态从用例里拿掉。
2. 若要保留这个形状,则该用例**必须**带 known-flaky 标记,且门禁要有重试语义 ——
   现状 `run_all_expected.py:175` 是单次比对,3% 的随机红灯没人受得了。
3. 独立于本条:`nogc_eq_chan.eko` 头部列的缺陷 B「协程碰过 channel 之后主协程
   append/len 会被写坏,实测 len 变成 3015~3269」—— 这是 §4.3 说的
   「**只有 arena 才暴露的静默损坏**」的教科书案例,而该线选择**绕开**它而不是钉住它。
   绕过是合理的工程选择,但方案 §2 维度 1 `nogc_eq_chan` 的原始意图
   (「channel 缓冲队列是常驻结构,跨 goroutine」)**实际上没有被测到**。

---

## §5 三条被点名复核的结论

### 5.1 维度 5:反转**成立**,但它给的**理由是错的**

派单/方案 §2 维度 5 第 1 行:
> `nogc_oom_controlled | 持续分配直到耗尽,断言是 OutOfMemoryError 且 rc 明确 | 现状 gc_oom.eko 在 VM 下实测 rc=0xC00000FD(栈溢出)⇒ 现状不满足,这正是要修的`

第 10 条线回来说「派单的前提错了,受控 OOM 今天就能做到」。

**反转成立 —— 我独立实测:**

```
$ ekoc --no-cache test\gc_oom.eko
SHOULD_NOT_REACH
rc=0

$ ekoc --no-cache --max-heap 8388608 test\gc_oom.eko
错误 [0:0]: RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit reached after GC
rc=1
```

`0xC00000FD` 今天**一次都没出现**。受控 OOM 确定性地可达(rc=1 + 固定消息)。

**但该线给出的诊断是错的。** 它在 findings §1.2 写:
> 「**原判极可能是把别的程序的现象记到了它头上。**」

**这不对。`0xC00000FD` 是真的,而且已经被修了 —— 只是方案没跟上。** 三处独立证据:

```
$ grep -n 'gc_oom|0xC00000FD' docs\语言技术文档.md
269: | gc_oom.eko | **VM 缺陷** | GC 标记阶段无界递归,10 万层数组链撑爆线程栈
     → 0xC00000FD、零输出 | ✅ 已修 |
1906: (记录的是 test/gc_oom.eko 的 10 万层 a[0]=chain 链)

$ interpreter\core\HeapGC.hpp:443-453
  // 这里**只残留一段历史**:mark 阶段原来是**直接递归**… 曾经**真实发生过**
  // 10 万层嵌套数组(test/gc_oom.eko)会在 mark 阶段把 1MB 的线程栈撑爆
  // -> 0xC00000FD,这**不是杜撰**
  // 修好之后改为:发现递归路径就切换到工作栈(迭代)…
```

**⇒ 正确答案:不是「记错了程序」,是「方案 §2 那一格写的是一个已经修掉的历史缺陷,
用现在时写了出来」。谁该更正:`doc/b04-test-rebuild-plan.md:211` 那一行自己。**

这个区别不是学术性的 —— 该线的错误诊断已经被写进了
`test/nogc_oom_controlled.eko:8-11` 这个**永久仓库产物**:

```
// 派单里记的现状缺陷是「gc_oom.eko 在 VM 下实测 rc=0xC00000FD(栈溢出)」——
// **实测无法复现**,见 doc/b04-d5-arena-findings.md §1。
```

漏掉的是:不是无法复现,是**已经被 drainMark 工作栈修好了**。
留着这条会让下一个读者再去「重新诊断」一次。

**另外两条要如实记下:**

1. **`nogc_oom_controlled` 已经不再测方案要求的东西。**
   方案该行要求「断言是 `OutOfMemoryError` 且 rc 明确」。实测该用例的断言是
   「24MB 不可回收链在两种模式下完整无损」,**没有任何 OOM 断言、没有 rc 断言**。
   文件名仍叫 `oom_controlled`、仍打印 `OOM_CONTROLLED_OK`。该线在 findings §3 里
   如实写明了原因(门禁 `run_all_expected.py:175` 只认 rc==0,语言又没有 try/catch),
   **所以这不是造假,是一次有记录的重新定义** —— 但方案 §2 那一行应当被标注
   「已改判,见 findings §3」,而不是继续挂着。

2. **该线挖出的新缺陷(arena 越界写)是真的,但我没独立复现。**
   结论「`--gc=none` 单次分配 > 块大小时越界写,多数 rc=0 而数据是错的」在文档里
   定位到 `ArenaAllocator.hpp:200-201` / `:322`,并做了 2045 干净 / 2046 越界的
   夹逼实验 + 一次判别性实验(后续不再分配 ⇒ 正常)。**证据结构扎实,但我没跑过。**
   我把它标为「**只是分析(证据链完整但未由我复现)**」,并认为它是本批最值得优先修的东西。

### 5.2 维度 3b:「三种原因是语言问题」—— **方向对,但那篇文档自己前后矛盾**

该线声称:
> 「方案把 4 例全标成阶段 B 是对的,但『写不出』的原因**只有一种跟 B2 有关** ——
> 另外三种是本语言今天的问题」

**先给合规判定:零 `.eko` 实测成立(§2.4),方案 §2 未被改写(只读核过)。**

**归因部分:四条卡点我逐条到源码核实,全部成立:**

| 卡点 | 依赖特性 | 源码证据 |
|---|---|---|
| 闭包不能返回后调用 | 函数不是一等值 | `Compiler.hpp:3049-3050` 调用非函数标识符即报「未定义的函数」 |
| 多层 upvalue 链解析错 | `isLocal=false` 调用点 | 字段在 `Compiler.hpp:137-140`;2 个 `addUpvalue` 调用点(`:858`/`:2493`)**全传 `true`** ⇒ `isLocal=false` 是死代码 |
| 缓存路径不启调度器 | 冷/热路径初始化等价 | `Interpreter.hpp:573-604` 缓存命中路径**无 `enableScheduler`**;全仓唯一调用点 `:779`(非缓存路径) |
| `op_chan_recv` park 不可观测 | 可恢复的阻塞接收 | `VMOptimized.hpp:2147-2151` park 后直接 `return 0` |

顺带核实该线引用的「语言没有 try/catch」:**核实通过,行号精确**。
`Compiler.hpp:1252-1264` 逐字是 `recover() 尚不可用…` 的 `reportError`;
另有 `SemanticAnalyzer.hpp:515-526` 在语句分析前拦 `TRY`/`CATCH`。**不是编的。**

**但那句话本身在文档里找不到对应物 —— 它自相矛盾:**

- §0 开篇说「只有一种跟 B2 有关,另外**三种**是本语言今天的缺陷」
- 紧接着 §0 的表里,**四行的「真正卡在哪」全部标注「与 B2 无关 / 不卡 B2」**

「那一种跟 B2 有关的」在全文里**没有对应的第五种原因**。
按我读完的证据,真实结构是:4 例**全部**卡在语言自身;
而它们**额外**依赖 B2 的是另一根轴 —— 判据里的「放置」断言
(「这个对象必须落 arena」需要 B2 提供放置 oracle)。**两件事被揉进了一句话。**

**这不影响验收判定**(零 `.eko` 合规、方案未被改、四条归因都真),
但如果这句话被后续线当结论引用,B2 会误以为自己只背 1/4 的锅。

### 5.3 B2:「Escape analysis code exists」字面成立,但它是一片**零出边的叶子**

**先回答核心问题:B4.4 到底还缺什么?**

**存在的(我逐行读过 `interpreter/compiler/EscapeSummary.hpp`,1427 行):**
`EscapeKind` 六态序关系、99 个真实 opcode 的**穷举**摘要表
(`opcodeSummary()` + `uncoveredOpcodes()` 自检)、`builtinSummary()`、
溯源集合传播的 worklist 不动点、4 个沉降点(return/send/go/defer)、
互递归 DFS 的 `recursive` 判定。**算法是真的实现了,不是骨架 + TODO。**

**缺席的(全部实测):**

| # | 缺什么 | 证据 |
|---|---|---|
| M1 | 编译器实际调用它 | `#include.*EscapeSummary` **全仓 0 命中**;`Compiler.hpp` 搜 escape **0 命中** |
| M2 | 分配点粒度判定 | `FunctionSummary` 只有 `params[]`;无「第 k 个产生对象的表达式」结构 |
| M3 | 放置决策的落脚点 | `VMOptimized.hpp` 24 个 `Object::create(` 点**全硬编码 `gc_.get()`**;map 连专属 opcode 都没有 |
| M4 | 决策的消费方 | `escapes()` 外部消费者 **0**;无 `if (escapes) arena else stack` |
| M5 | `Value` 区分堆/栈 | `core/Value.hpp` 的 `as_object` 是**裸 `void*`**,零标记位 |
| M6 | 可查询的 oracle | 唯一的 oracle 驱动脚本**今天跑不起来**(见 §2.6) |
| M7 | 能打印 escapes 的开关 | `--target` 是后端选择;`--dump-ast`/`--dump-ir` 不含逃逸信息。**无任何 escape dump flag** |

**⇒ B4.4 缺的不是一个「还没写的算法」,是四样同时到位的接线:**
①分配点粒度的判定 ②把判定搬进 VM 的通道 ③`Value` 的一个标记位
④一个已定义的 `objects_alive` 分母(否则「全判逃逸」这种假实现差分对完全无感)。

**所以方案 §5/§6 把 B4.4 的阻塞点写成「B2 逃逸分析未落地」是准确的**
—— B2 线自己也没有虚报,它的结论比方案更精确。

**给 B04 的一条不同意见(B2 线没提,但比它的结论更有用):**
B4.4 的 13 例里,真正必须等 B2 的只有「放置」断言。
**stdout 正确性断言今天就能写,而且即使 B2 永远不落地也会全绿。**
建议现在就写 stdout 断言 + 一条显式 known-missing 的放置断言
(写死「今天实测是 X」,把 Y 留空标注「待 B2 定义」),
让它随 B2 落地从红变绿。这比「等」有用。

---

## §6 本线跑了什么 / 没跑什么(如实分档)

### 实测通过(我亲自跑的,命令与输出在上文)

- `test/run_all_expected.py` → `==== 103 cases: 103 passed / 0 failed (vm) ====`,连跑 3 次一致
- `test/run_gc_matrix.py` → 102/103,抓出 `nogc_eq_chan`
- `test/verify_expected_manifest.py` → EXIT=2,14 条 P0
- `test/classify_gc_declaration.py` → EXIT=0
- `test/run_gc_matrix.py --help` / `doc/b42-mode-assert-spec.py` → EXIT=0
- `tools/ci_check.py --quick`(5.3s)与 `--quick --no-reuse-diff`(294.7s)
- 27 个新 `.eko` × 3 种内存模式(default / `--gc=mark-sweep` / `--gc=none`)
  全量 sha256 三方比对 —— **27/27 三种模式的 stdout 与 golden 逐字节相同**,
  rc 全 0。**这是「等价性」这条地基成立的直接证据。**
- `nogc_eq_chan` 300 次竞态压测(发现 §4)
- `test/gc_oom.eko` 四种模式(验证 §5.1 的反转)
- 目录扫描:145 / 103 / 42 / 0 / 48,新 `.expected` = 27
- `git diff --numstat` / `git status` 全量对账

### 只是分析(读了源码/文档,未由我复现)

- 维度 5 的 arena 越界写 P0(`ArenaAllocator.hpp:200-201`/`:322`)
- B2 线的全部运行时数字(我只核实了源码层结构事实)
- 维度 3b 的 4 条卡点的**现象**(我只核实了它们**必然**发生的代码依据)
- V5 交付文档的 220.1~237.2s(我实测是 289.8s,方向一致、数字偏低)

### 没验

- B01 的 `[3/4]` `[4/4]`(源码缺失,无法验)
- native 后端能否跑 §2 的用例(V6/V7,不在本线范围)
- `--target=native` 下这 27 个用例的表现(`run_all_expected.py --target both` 需要 g++,本线未跑)

---

## §7 需要别人动手的清单(按严重度)

| # | 事项 | 归属 | 严重度 |
|---|---|---|---|
| 1 | `nogc_eq_chan` 3% 竞态未被发现,`.eko` 头部「20/20 稳定」已被 300 次实测推翻 | 维度 1a/1b 线 | **P0** |
| 2 | `python test\verify_expected_manifest.py --update`(补 14 个新 golden 进清单),否则防线 2 自己漏盯 14 个文件 | B4.0.2 | **P0** |
| 3 | `doc/b04-test-rebuild-plan.md:211` 的 `0xC00000FD` 是**已修历史缺陷**,该行该改 | 方案作者 | **P1** |
| 4 | 同上,`test/nogc_oom_controlled.eko:8-11` 的「实测无法复现」诊断错误且已固化在仓库里 | 维度 5 线 | **P1** |
| 5 | `nogc_oom_controlled` 不再测方案 §2 该行要求的 OOM 断言,文件名与输出仍宣称 OOM | 维度 5 线 | P1 |
| 6 | `build/agent-b01/` 缺 4 个源码,`verify_escape_summary.py` 今天 exit 2,B01 报告的实测表无法复现 | B01 线 | P1 |
| 7 | 「三种原因是语言问题、只有一种跟 B2 有关」在 `b04-d3b-stageB-criteria.md` 内部自相矛盾,B2 的锅可能被低估 | 维度 3b 线 | P1 |
| 8 | 48 个子目录 `.eko`(`agent-chanmin` 34 / `agent-structmin` 5 / `typecheck` 8 / `lib` 1)既不在 `no_golden` 也不在任何门禁视野 | 收口时决定 | P2 |
| 9 | `doc/b42-mode-assert-spec.py` 头里 usage 写下划线名,与实际连字符文件名不符 | 维度 6 线 | P2 |
| 10 | `nogc_root_gc_parity.eko:4` 头部同时声明阶段 A 与阶段 B | 维度 6 线 | P2 |
| 11 | B4.0.1 顺手改了 `EKO` → `EKO_BIN`(改动本身对,但方案无此条,行号已漂移) | B4.0.1 / 方案 | P2 |
| 12 | `ci_check.py --quick` 名字双误导:294.7s 且 native 全未验证,退出码 2 | 门禁线 | P2 |
| 13 | `build/agent-ci/ci_check_report.txt` 磁盘上躺着一份 g++ 缺失环境下的假报告(`native 0/103`、`FORK=103`),任何人读到会误判 | V5 线 | P2 |
