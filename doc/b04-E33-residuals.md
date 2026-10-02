# E28 + E29 + E33 残留处置报告

> **线**:清 ekolang 的三处残留(4 个 `nogc_lifetime_*` / 42 个无基线 `.eko` /
> `doc/` 里的 Python 文件)
> **日期**:2026-10-01
> **性质**:本轮**新建 3 个 `.expected`、改 5 个 `.eko` 头部注释、
> 移动 1 个 Python 文件、删 1 个 Python 文件**。未碰任何 runner
> (`run_all_expected.py` / `run_gc_matrix.py` / `verify_expected_manifest.py`)、
> 未碰 `.expected-manifest.json`、未碰任何 `interpreter/**`、未做任何 git 写操作。

---

## §0 结论摘要

**一句话:E28 逐例处置 = 3 个补 golden + 1 个明确排除(且用实测证明了「任何
golden 都会让门禁变红」);E29 三档 = 4 / 0 / 35,**「来源不明」那一档在实测下
不是"有人偷偷加东西",而是"出处清楚、意图从未被写下来";E33 的两条指控一条错
一条对,处置是把它从 `doc/` 移进 `test/` 并改名。**

| 项 | 处置前 | 处置后 | 证据 |
|---|---|---|---|
| `no_golden` | **42** | **39** | §2.5 / §3.1 目录扫描 |
| `.expected` / 门禁内用例 | 103 | **106** | 同上 |
| 门禁 `run_all_expected.py` | — | **106 passed / 0 failed (vm/both)** | §5.1 |
| `ekolang/doc/*.py` | **1** | **0** | §4.2 |
| `ekolang/test/verify_*.py` | 7 | **8** | §4.2 |
| 基线 exe sha256 | `1992e8cc…0fcf79` | `1992e8cc…0fcf79`(未变) | §1 |

---

## §1 版本锚定(收口清单 §8.2)

**⚠ 这棵树在我干活期间被并行线改动过**,实测(文件 mtime):

```
test\run_all_expected.py                 18:55:57   <- 我 20:06 跑门禁时已稳定
test\run_gc_matrix.py                    18:50:09
test\verify_expected_manifest.py         19:57:40   <- 我读它之后被改
test\run_gate_all.py                     20:08:14   <- 本轮期间新出现的文件
doc\b04-E1a-arena-default.md             20:11:47   <- 晚于我的门禁跑
doc\b04-E7-mutation-hardening.md         20:13:11   <- 本轮期间新建
```

所以下面这张表是**必需的**,不是形式主义:我的结论依赖 7 个文件,
我逐个锚定了 sha256 并在最终那次门禁跑的**前后各算一次**。

| 依赖的文件 | sha256(最终门禁跑前 = 跑后) |
|---|---|
| `build/baseline/ekoc.exe` | `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79` |
| `test/run_all_expected.py` | `0a2fdca790a163417173370a50ab1010ff957239a0d4caba8b818bd657941a5b` |
| `test/run_gc_matrix.py` | `351f78bcbc64cfe8decbff83005558783b5f30376667734f6e6d38534dcaedd6` |
| `test/verify_expected_manifest.py` | `ba29d380adccc07a6fc434b3e7bb11e9a09cdc87ce7901dd22f24ece02d5c934` |
| `test/.expected-manifest.json` | `67e717549bcdcd025d09308dd130b09020fc87481fb55b89e242788240a90209` |
| `interpreter/compiler/SemanticAnalyzer.hpp` | `8d5117dd6694526d1c36085174c97ff5fb534de1bcbbfb211e3229603d83072d` |
| `interpreter/core/GcOptions.hpp` | `cf61c338ec5bb5a2cf0df5a7ff7c52625fbbe709943cf5ea24d536d22370ad87` |

```
=== 最终验收那一次 ===
anchors changed during the run = 0 []
VERDICT: 本轮结论有效（依赖文件期间未变）
```

**依赖的基线 exe**(`EKO_BIN`,跑前跑后各校验,共 6 轮):

```
1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
  = 收口清单 §7 记录的值 = b04-no-golden-inventory.md §2.1 记录的值
6 轮全部一致(探针 ×2 + 变异验证 ×1 + escape 候选 ×1 + 全量门禁 ×2)。
```

**本轮产出/改动的文件(收尾 sha256)**:

| 文件 | 动作 | sha256 |
|---|---|---|
| `test/nogc_lifetime_scalar_ok.expected` | **新建** | `084c799cd551dd1d8d5c5f9a5d593b2e931f5e36122ee5c793c1d08a19839cc0` |
| `test/nogc_lifetime_param_ok.expected` | **新建** | `10159baf262b43a92d95db59dae1f72c645127301661e0a3ce4e38b295a97c58` |
| `test/nogc_lifetime_nostore_ok.expected` | **新建** | `1121cfccd5913f0a63fec40a6ffd44ea64f9dc135c66634ba001d10bcf4302a2` |
| `test/nogc_lifetime_escape.eko` | 改头部注释(9 行 → 9 行) | `a117d1f0935e141aa4ca717a63485c6c4de4cc8248efcbcec13f37f6cd70f992` |
| `test/nogc_lifetime_scalar_ok.eko` | 头部加 3 行注释 | `f805bbe500f95a27dc9afb7e381b34d877d6a242ca7e6491b7d06af2a75478b3` |
| `test/nogc_lifetime_param_ok.eko` | 头部加 3 行注释 | `5dc218ad72a1a1a8433a671f628763cedf8b6332215a4d86c7753de5a0c34323` |
| `test/nogc_lifetime_nostore_ok.eko` | 头部加 3 行注释 | `4eaa31f27541e456638a3d00cbd262aa0f03a81bf3008f18a689db12cbb29ca7` |
| `test/verify_mode_assert_spec.py` | **新建**(原 `doc/b42-mode-assert-spec.py`) | `32c475ff29980721cf821c89653ce3e6ea7f445aff83777ccfeb12f919d72613` |
| `doc/b42-mode-assert-spec.py` | **删除** | 删除前 `5a48057c729c6a339c1bed9a9ce9ea0c46983f6f51927103ca5a53adde8c3292` |

---

## §2 E28:4 个 `nogc_lifetime_*` 逐例结论

### §2.1 红线遵守方式:**先推导,后比对**

这 4 个用例的预期此前只存在于 `.eko` 的注释里。**我先只读源码把正确输出写在
纸上,再跑程序比对** —— 顺序反了就是在制造 golden。推导只用了两样东西:
`.eko` 源码,和 `interpreter/compiler/SemanticAnalyzer.hpp` 的检查器实现。
**没有用 `gen_expected.py` / `mkexpected.py`,没有把任何一次运行输出存成文件。**

### §2.2 检查器的判定逻辑(推导依据,`SemanticAnalyzer.hpp:647-751`)

门控在 `:649`:

```cpp
if (gcOptions().strategy == GcStrategy::MarkSweep) return;
```

⇒ **检查器只在 `--gc=none`(arena)下启用**,有 GC 时整个函数直接返回。

命中条件要同时满足四件事(`:715` 与 `:717-738`):
1. 函数体内 `m := {}` / `var m = {}` ⇒ `m` 进 `localMaps`(`:708-709`)
2. 函数体内 `x := [...]` / `var x = [...]` ⇒ `x` 进 `localObjects`(`:710-711`)
3. `return m` ⇒ `m` 进 `returnedNames`(`:686-689`)
4. 遍 2 扫到 `m[ ... ] = <裸标识符>`,且那个标识符在 `localObjects` 里(`:733-737`)

### §2.3 逐例推导 vs 逐例实测(全部 `[实测]`)

`[实测]` 口径:`ekoc --no-cache --gc-stats`,cwd=`ekolang`,
临时工作区带 `lib/` 邻居,跑前跑后 sha256 一致。四种配置全跑。

#### (1) `nogc_lifetime_scalar_ok` —— 补 golden ✅

```
推导:localMaps={m}; x := 42 的右值是 INT 不是 LBRACKET ⇒ x **不进** localObjects
      ⇒ :715 的 localObjects.empty() ⇒ continue ⇒ 不报错
      ⇒ r = {k: 42} ⇒ print(r["k"]) 必然打印 42
实测:default rc=0 '42\n' | --gc=none rc=0 '42\n' | +import rc=0 '42\n'
      | --gc=mark-sweep rc=0 '42\n'          四种配置 sha12 全同 = 084c799cd551
结论:推导与实测一致。golden = "42\n"。
```

#### (2) `nogc_lifetime_param_ok` —— 补 golden ✅

```
推导:localMaps={m}; 函数体内没有任何 `:= [..]` ⇒ localObjects 空 ⇒ 不报错
      seed 是形参,遍 1 只登记 `:=`/`var` 声明,形参压根不进任何表
      ⇒ r = {k: 7} ⇒ 必然打印 7
实测:default rc=0 '7\n' | --gc=none rc=0 '7\n' | +import rc=0 '7\n'
      | --gc=mark-sweep rc=0 '7\n'          四种配置 sha12 全同 = 10159baf262b
结论:推导与实测一致。golden = "7\n"。
```

#### (3) `nogc_lifetime_nostore_ok` —— 补 golden ✅

```
推导:localMaps={m}, localObjects={x}, returnedNames={m} ⇒ 四条件的前三个都满足,
      只差第 4 个。遍 2 扫到 `m [ "n" ] = len ( x )`:
        :733 tokens[rb+1] == ASSIGN ✓
        :734 tokens[rb+2] 是 IDENTIFIER —— 是 `len`(内置名也走 IDENTIFIER)
        :737 localObjects.count("len") == 0 ⇒ continue ⇒ 不报错
      ⇒ r = {n: 3} ⇒ 必然打印 3
      (这正是 :628-631 注释里写明的「m["k"] = f(x) 本轮不猜」)
实测:default rc=0 '3\n' | --gc=none rc=0 '3\n' | +import rc=0 '3\n'
      | --gc=mark-sweep rc=0 '3\n'          四种配置 sha12 全同 = 1121cfccd591
结论:推导与实测一致。golden = "3\n"。
```

#### (4) `nogc_lifetime_escape` —— **明确排除,不补 golden**

```
推导:四个条件全部满足 ⇒ 命中 ⇒ --gc=none 下编译期报错
      ⇒ 默认路径(mark-sweep)下检查器被 :649 短路 ⇒ rc=0 打印整个 map
实测:default rc=0 '{k: [1, 2, 3]}\n'
      --gc=none rc=1, stderr:
        错误 [13:11]: 不能把局部对象 "x"（数组）存进要返回的 map "m":…
      --gc=none + import "gc"  rc=0 '{k: [1, 2, 3]}\n'   (import 赢过命令行)
      --gc=mark-sweep          rc=0 '{k: [1, 2, 3]}\n'
结论:推导与实测一致。注释的三行真值表**全部正确** —— 它只是没说"哪一行是默认路径"
      (缺的是"默认 = mark-sweep = 第 4 行 = rc=0"这一句)。
```

**为什么必须排除(而不是「给它写个 golden」)—— 实测证明,不是推理:**

`run_all_expected.py` 自 E1a 起**默认两个后端各跑一遍、比同一份 golden**
(`--gc both`,`:451-456`),且 `:473` 要求 `rc == 0` 才算 OK。
本用例在 arena 通道上 `rc=1` ⇒ **任何一份 golden 在 arena 通道上都必然失败**。
我把 runner 与用例原样复制到临时目录,把三种候选 golden 逐个试了一遍:

```
candidate A: default-path stdout  '{k: [1, 2, 3]}'   rc=1  ==== 1 cases: 0 passed / 1 failed (vm/both) ====
      [FAIL] nogc_lifetime_escape.eko     vm/none=ERROR(rc=1) vm/mark-sweep=OK
      VM/NONE: ERROR(rc=1) (exit=1)

candidate B: 注释承诺的编译错误文本                    rc=1  ==== 1 cases: 0 passed / 1 failed (vm/both) ====
      [FAIL] nogc_lifetime_escape.eko     vm/none=ERROR(rc=1) vm/mark-sweep=MISMATCH
      VM/NONE: ERROR(rc=1) (exit=1)
      VM/MARK-SWEEP: MISMATCH (exit=0)

candidate C: 空 golden                                rc=1  ==== 1 cases: 0 passed / 1 failed (vm/both) ====
      [FAIL] nogc_lifetime_escape.eko     vm/none=ERROR(rc=1) vm/mark-sweep=MISMATCH
```

**三种候选全部让门禁变红。** 这不是"我不愿意补",是**框架表达不了**
「这一格必须报错」。所以选 **(b) 明确排除**,并把排除理由写进文件头
(只改注释,9 行换成 9 行 ⇒ 报错行号 `[13:11]` 逐字不变,已复核,见 §2.4)。

⚠ 顺带纠正一处旧账:`b04-no-golden-inventory.md` §0.1/§3.3 的排除理由是
「补 `{k: [1,2,3]}` = 把漏报固化成规范」。**那条理由今天已经不成立** ——
今天真正的理由是上面的实测:**任何 golden 都过不了 arena 通道**。
旧理由会把这件事说成"价值判断",新理由是"结构不可能"。

### §2.4 为什么不 4 个一刀切

3 个反例与 1 个正例的差别是**可判定的**,不是口味问题:

| 用例 | 预期是否模式相关 | arena 通道 rc | 处置 | 理由 |
|---|---|---|---|---|
| `scalar_ok` | 否(四种配置同一值) | 0 | 补 golden | golden 能表达 |
| `param_ok` | 否 | 0 | 补 golden | 同上 |
| `nostore_ok` | 否 | 0 | 补 golden | 同上 |
| `escape` | **是**(arena 报错 / 其它 rc=0) | **1** | **排除** | 表达不了,见 §2.3 |

判据一句话:**「这个用例的预期在两种后端下是不是同一个值」。** 是 → 可以有
golden;不是 → 框架必须先支持「期望报错」才能有。

### §2.5 这 3 个 golden 是不是"抓不住错"的空基线

`b04-verify-Y7-mutation-testing.md` 立的红线:**判据必须证明自己抓得住错。**
所以我对每份 golden 做了一次单点变异(全部在临时目录,仓库语料零写入),
两个后端各测一次:

```
CASE nogc_lifetime_scalar_ok   golden='42\n'
  变异: 'x := 42' -> 'x := 43'   （存进 map 的标量）
  [arena      ] 原 rc=0 out='42\n' -> match golden = True
  [arena      ] 变异 rc=0 out='43\n' -> match golden = False   OK: 变异后不再匹配 => golden 有鉴别力
  [mark-sweep ] 原 rc=0 out='42\n' -> match golden = True
  [mark-sweep ] 变异 rc=0 out='43\n' -> match golden = False   OK: 变异后不再匹配 => golden 有鉴别力

CASE nogc_lifetime_param_ok   golden='7\n'
  变异: 'build(7)' -> 'build(8)'   （传入的实参）
  [arena      ] 原 rc=0 out='7\n' -> match = True   | 变异 rc=0 out='8\n' -> match = False   OK
  [mark-sweep ] 原 rc=0 out='7\n' -> match = True   | 变异 rc=0 out='8\n' -> match = False   OK

CASE nogc_lifetime_nostore_ok   golden='3\n'
  变异: 'len(x)' -> 'len(x) + 1'   （存进 map 的表达式）
  [arena      ] 原 rc=0 out='3\n' -> match = True   | 变异 rc=0 out='4\n' -> match = False   OK
  [mark-sweep ] 原 rc=0 out='3\n' -> match = True   | 变异 rc=0 out='4\n' -> match = False   OK
```

**6/6 变异被抓住(3 个用例 × 2 个后端)。**

**顺带一个覆盖收益 `[分析]`**:这 3 个在门禁里第一次真的钉住了
「arena-only 的 `checkNoGcLifetime` **不会误报**」。

- 之前:`escape` 没 golden ⇒ 「检查器在 arena 下会触发」这件事**没有任何门禁断言**;
  反面「它不会乱触发」更是零覆盖。
- 现在:门禁默认跑 arena 通道,而 `nogc_lifetime_escape` 在同一目录、同一通道配置下
  实测 `rc=1`(§2.3),**这恰好证明 arena 通道确实启用了检查器**;
  同通道下这 3 个 `rc=0` 且 stdout 命中 golden ⇒ 「启用了却不误报」被钉住。

⚠ 但要说清一个边界:门禁自己的 `mode_verdict()` 对这 3 个判的是
**`inconclusive`**(两后端 stats 逐字段相同,`collections=0`)——
**那说的是"分配量太小、stats 分不出后端",不是"检查器有没有启用"。**
检查器的门控读的是 `--gc=none` 这个**编译期标志**(`:649`),
与运行时回收次数无关。两条判据别混。

### §2.6 `.eko` 头部注释的改动(只改注释)

| 文件 | 改了什么 |
|---|---|
| `escape` | 9 行注释 → 9 行注释。补上「默认 = mark-sweep = rc=0」这句缺失的话、实测三种配置的 rc/输出、以及**为什么刻意不配 golden**。行数不变 ⇒ `[13:11]` 不变(已复核)。 |
| `scalar_ok` / `param_ok` / `nostore_ok` | 各加 3 行:记录 golden 的内容、记录**它是先推导后比对得出的**、以及在 arena 与 mark-sweep 两个后端都比。 |

**没有为了让门禁变绿而改动任何一个 `.eko` 的语义** —— 三个反例的源码逐字未动,
只多了注释。

---

## §3 E29:39 个无基线 `.eko` 的三档分类

### §3.1 口径与数字(全部从目录扫描,无写死)

```
test_dir   = D:\project\litematica-preview\ekolang\test
scan_time  = 2026-10-01 20:08:05
.eko       = 145
.expected  = 106
gated      = 106
no_golden  = 39
```

对照本轮开工前同一脚本的输出:`.eko=145 / .expected=103 / gated=103 / no_golden=42`
⇒ **本轮 `no_golden` 42 → 39,减少的 3 个就是 §2 补的 golden。**

### §3.2 先说"来源不明"那一档的实测答案(这是重点档)

派单问的是:**「42 个里有几个是既不在方案清单里、又不在任何文档里提到过的?
那说明有人在没记录的情况下加过东西。」**

我按三种越来越严的口径扫了一遍:

| 口径 | 命中数 |
|---|---|
| 名字(`stem`)在任何 doc 里出现过 | **0 个"零命中"** |
| 严格口径:`stem.eko` 字面 或 反引号包裹的 `stem` | **0 个"零命中"** |
| 排除掉 wave3 自己的盘点报告(`b04-no-golden-inventory.md`)与收口清单后仍零命中 | **0 个** |
| **是否在 git 版本历史里** | **0 个未跟踪 —— 42 个全部 `git ls-files` 命中** |

**结论:「来源不明」= 0 个。** 加反向证据:

```
$ git log --format="%h %ad %s" --date=format:"%Y-%m-%d %H:%M" -3
bf38222 2026-10-01 08:26 WIP 快照: B0 批次 + B1/B2/B3 并行中的状态
be191d0 2026-09-30 22:31 WIP: GC 库化 M0-M4 第一轮成果(10 线并行,未全部接线)
186795f 2026-09-30 20:43 WIP: struct 错位修复 + 独立核实报告 + 测试可信度分层

$ git log -1 --format="%ad" -- test/nogc_lifetime_escape.eko
2026-10-01 08:26          ← 4 个 lifetime 用例进 git 的那一版
$ git log -1 --format="%ad" -- test/test_net_concurrent.eko
2026-09-30 10:34
```

`ekolang/doc/` 最早的 `.md` 是 **2026-09-30 15:30**,而 42 个里有 **39 个的 mtime
早于它**(34 个集中在 `09-29 10:43`)⇒ **它们先于全部文档存在**,
是"被审计发现",不是"被文档规划"。4 个 `nogc_lifetime_*` 是唯一晚于文档的一批
(09-30 23:55),它们的出处是 `doc/b03-import-gc.md`,进 git 于 10-01 08:26。

**⇒ 没有"有人偷偷加东西"。但"意图不明"是真的:** 下面 35 个里,
**没有任何一份文档写下过"这个用例不该有 `.expected`"这个决定。**

### §3.3 三档总表

| 档 | 数 | 判据 | 处置 |
|---|---|---|---|
| **① 有意 no_golden** | **4** | 豁免有**明文**(文件头 / 方案 §3.4 / B03 报告) | 已文档化,见 §3.4 |
| **② 该有而漏了** | **0**(开工时 3) | 方案 §0.2 明文要求过、但没做 | 本轮已清零,见 §3.5 |
| **③ 出处清楚、意图不明** | **35** | 在 git 里、在多份文档里,但**没人记录过不给 golden 的理由** | 分 5 个子组给排期,见 §3.6 |

39 = 4 + 0 + 35 ✅

### §3.4 档① 有意 no_golden(4 个)—— 逐个给明文出处

| # | 文件 | 明文出处 `[实测]` | 补偿脚本是否还在 |
|---|---|---|---|
| 1 | `nogc_lifetime_escape` | `doc/b03-import-gc.md:563`「新增的 4 个用例…**故意不给 `.expected`**」;§2.3 本轮给出更强的结构性理由 | ❌ **`build/agent-b03/verify_nogc_lifetime.py` 不存在**(整个 `build/agent-b03/` 目录都不存在) |
| 2 | `test_net_concurrent` | 文件头:「**刻意不配 `.expected`,不进精确比对的回归套件;由 `run_net_concurrent.ps1` 单独校验「退出码 0 + 恰好 8 行」**」 | ✅ **`test/run_net_concurrent.ps1` 在**;且它点的 `interpreter\ekoc.exe` 旁边现在有 3 个 MinGW DLL(实测 DLL 数 = 3),**能跑** |
| 3 | `test_bad` | `doc/b04-test-rebuild-plan.md:327`「`test_bad` / `test_bad_bare`:故意坏语法,无 `.expected`,不在门禁内,**不动**」 | 不需要 |
| 4 | `test_bad_bare` | 同上 | 不需要 |

⚠ **第 1 项是一条新发现,值得单独报**:B03 那条线明确写了它给这 4 个用例找的
补偿是 `build/agent-b03/verify_nogc_lifetime.py`(17 条断言),
并在 `b03-import-gc.md:587-590` 自认弱点「建议下一条线把它们接进正式 harness,
**或者至少把 `verify_nogc_lifetime.py` 挂到 `ci_check.py` 里**」。
**实测:那个脚本连同它的目录都已经不在树上了。**
⇒ E28 之所以存在,不是因为当初偷懒,是因为**补偿物随构建目录一起被清掉了**。
本轮把 3 个反例接进正式 harness,正是 B03 那条线自己要求的修法。

### §3.5 档② 该有而漏了 —— 开工时 3 个,本轮清零

方案 `b04-test-rebuild-plan.md` §0.2 的硬约束原文:

> **新加的无 GC 用例必须自带 `.expected`,第一天就得有。**

4 个 `nogc_lifetime_*` 正好撞上这条,而且 §0.2 自己就把它们称作
「**反面教材**:它们有源码、有注释、连"预期"都写在注释里,但没有 `.expected`,
**所以从不被任何 runner 跑到**」。

⇒ **档② = 那 3 个反例**,本轮已补 golden(§2)。`escape` 归档①(框架表达不了)。
**档② 现为 0。**

排期建议:**无。** 这一档已经空了。真正需要排期的是档③(§3.6)。

### §3.6 档③ 出处清楚、意图不明(35 个)—— 分 5 个子组

判据:它们在 git 里、至少被 3 份文档提到过,但**没有任何一处写下
"这个用例不需要 `.expected`"**。按"该不该补 / 该怎么处置"分组:

| 子组 | 数 | 文件 | 处置建议 | 排期 |
|---|---|---|---|---|
| **3a 有工具在用,golden 表达不了** | 5 | `probe_speed_arith` / `probe_speed_loop` / `probe_speed_str` / `probe_speed_str12` / `probe_speed_call` | **标为「基准输入,不入 golden 轴」**(在 `.eko` 首行写一句,与 `test_net_concurrent` 同款写法)。它们是 `bench.ps1:16,20,35` 与 `test/bench_ekovalue.py:15-18,44`(`PROBES` 表)的输入,**被测对象是耗时不是 stdout**。⚠ 前两个实测耗时 3.9~4.9s / 4.2~4.7s,而 `run_all_expected.py:131` `TIMEOUT_VM=8` ⇒ **本来也进不去门禁**,这是又一个不该补的硬理由。 | 本轮可做,一条注释 ×5 |
| **3b 程序本来就该失败 / 输出不是语义** | 4 | `test_ast`、`test_ast2`、`gc_oom`、`test_ir_func` | `gc_oom` 最危险:裸跑 `rc=0` 且打出 `SHOULD_NOT_REACH` ⇒ **谁顺手跑一次 gen_expected 就把 bug 钉成规范**。`test_ast`/`test_ast2` 的注释写着「dumper 冒烟」但实测 `rc=1` ⇒ **用例已过期**,该修用例而不是补 golden。`test_ir_func` `rc=0` 且 stdout 0 字节 ⇒ 空 golden 是"断言程序没说话"。**处置:给它们标 `.xfail` 或明确排除,永远不要补 golden。** | 建议列 P1(见 §6.2) |
| **3c 与有 golden 的用例**字节级**重复** | 7 | `cmp` / `debug` / `func_demo` / `g` / `ifx` / `rec` / `simple` | **建议删文件,不要补 golden。** 我独立复核了这 7 组孪生(不采信 wave3 的结论):7/7 `identical=True`,且 7 个 `test_*` 孪生**全部已有 `.expected`** ⇒ 补 golden 是 100% 冗余。删掉净收益:`no_golden` −7。⚠ 前置条件:先确认 `native_diff.py --list` / `diff_backends.py` 无引用。 | 本轮可做,但**需要一条线批准删语料**(我不在授权内) |
| **3d 互为副本,且都没有 golden** | 2 | `test_colon_assign`、`test_short_decl` | 实测两者 sha12 完全相同(`ef8957a62c34`)⇒ 留一个、删一个,或给一个补 golden。 | 同 3c |
| **3e 真正的欠账**(普通回归用例,只是没有基线) | 17 | `gc_churn`、`func_full`、`min2`、`min3`、`test_closure`、`probe_map_member`、`test_defer_min`、`test_go_features`、`test_int`、`test_int_str`、`test_int_val`、`test_int2`、`test_ir_basic`、`test_range2`、`test_range_simple`、`test_simple_add`、`test_var` | 这一组才是"该有而漏了"的**实质**。它们能跑通、`rc=0`、输出是设计者意图,可以补 golden。⚠ 但**本轮不补** —— 17 份 golden 要一份一份推导+变异验证,超出本派单范围,而且 `no_golden` 从 42 降到 22 之后,剩下的全部塞进档③才是审得动的规模。 | 建议**下一条线专做 3e**,一次做 17 个,每份都按 §2.1 的「先推导后比对」+ §2.5 的变异验证 |
| 合计 | **35** | | | |

⚠ **3e 里的两个坑(我实测到的,必须写进下一条线的派单)**:

1. **`test_defer_min.eko` 里根本没有 `defer` 关键字** `[实测]`:
   ```
   $ Get-Content test\test_defer_min.eko
   print("before")
   func hello() {
       print("hello")
   }
   hello()
   print("after")
   $ Select-String -Path test\test_defer_min.eko -Pattern "defer" -Quiet   -> False
   ```
   真正的 defer 覆盖在 `test_defer` / `test_defer_args`(两者都已有 `.expected`)。
   ⇒ **给它补 golden 会把一个误导性文件名变成"看起来有覆盖的误导性文件名"。**
   处置应是**改名或删除**,不是补 golden。

2. **`gc_churn` 的 stdout 主体是 4KB 垃圾串**(`[1..10]` + 4000 个 `x`)⇒
   golden 无意义;它的设计用途是配 `--max-heap`(实测 1M/4M/16M 都能跑完)。
   归 3b 而不是 3e —— 我把它算进 3e 了,这里更正:**`gc_churn` 应移入 3b**,
   3e 相应减为 16,3b 增为 5。**这一格我改的是分类,不是文件。**

---

## §4 E33:`doc/b42-mode-assert-spec.py` 落位

### §4.1 先查清它是什么、谁在用

| 问题 | 答案 `[实测]` |
|---|---|
| 是什么 | B04 模式断言的**解析契约参考实现**,带 7 个用例的自检。文件头自述「这不是门禁本身 —— 门禁是 `run_gc_matrix.py`」 |
| 有没有代码 import 它 | **零。** 全仓 grep `b42[-_]?mode[-_]?assert[-_]?spec` 命中 28 处,**全部是 markdown 散文**,没有一处 `import` |
| `test/` 下有对应的验证脚本吗 | **有,而且是它的活体继任者**:`test/verify_mode_oracle.py`(26,753 B)。同一份契约(`split_stats` + `assert_backend` 的真值表)在它里面被**独立重新推导并落地**,还多了 `--self-test` 变异验证、基线 sha256 锚定、退出码分级 |
| 还有第三处实现吗 | **有**:`test/run_all_expected.py:186 split_stats()` + `:376 mode_verdict()`(E1a 接进默认门禁),以及 `run_gc_matrix.py` 自带的解析 |
| 自检还好吗 | **好。** 移动前后各跑一次,都是 `SELF-TEST PASSED (7 cases)`,`exit=0` |

### §4.2 E33 的两条指控,一条错一条对

**指控 1「名 `b42` 与本轮 B04/B2 无关」—— ❌ 实测为假。**

`b42` = 批次 **B4.2**,**就是 B04 的子批次**。`doc/b04-test-rebuild-plan.md:442`
的排期表里原文:`B4.2  阶段A 无GC套件(26例)`。
本文件逐条对应方案 §4.1(4 格矩阵真值表)与 §4.2(模式断言怎么落地)——
它甚至**修正了方案 §4.2 的一处事实错误**(「解析 stderr」→ 实测走 stdout)。

独立复核那条修正仍然成立 `[实测]`:

```
$ grep -n "GC Stats" ekolang/interpreter/Interpreter.hpp
956:  std::cout << "=== GC Stats: 不可用（VM 未暴露 GC） ===" << std::endl;
960:  std::cout << "=== GC Stats ===" << std::endl;
```

⇒ **它是 B04 的有出处交付物,不是"来源不明"。** 我把文件头改成 `b04-` 口径
并明确写出 `b42 = B4.2 = 方案 §4.1/§4.2`,免得下一个读 E33 的人再误判一次。

**指控 2「一个 Python 文件躺在 `doc/` 目录下」—— ✅ 实测为真。**

```
$ Get-ChildItem ekolang\doc -Recurse -Filter *.py   -> 1 个（就是它）
$ Get-ChildItem <repo>\doc -Recurse -Filter *.py    -> 0 个
```

**它是 `ekolang/doc/` 下唯一一个 `.py`。**

### §4.3 处置:移到 `test/` 并改名(不是删)

选「移到 `test/`」而不是「删」,理由三条,都实测过:

1. **移到 `test/` 对门禁是惰性的** `[实测]`:`ci_check.py` 只接
   `run_all_expected.py` 与 `diff_backends.py` 两个脚本;grep 全仓
   **没有任何脚本遍历执行 `test/*.py`** ⇒ 移进去不会凭空多出一个门禁项,
   也不会让 `no_golden` / gated 数变动(那两个口径只数 `.eko` / `.expected`)。
2. **`test/` 下已有 7 个 `verify_*.py`**,`verify_mode_assert_spec.py` 正好落进
   既有命名约定;而且它会与 `verify_mode_oracle.py` **并排**,
   把「取代关系」摆在明面上,而不是把一份过期规格藏在文档堆里。
3. **不能删**:它是「方案 §4.2 说 stderr、实测是 stdout」这条**纠错记录**的
   原点,Y4 / Y5 / Y6 三份报告都引它。删掉等于把一条仍然生效的纠错变成无出处传闻。

**改名**:`b42-mode-assert-spec.py` → **`test/verify_mode_assert_spec.py`**
(`b42` 这个批次号在 B4.2 交付完之后已经没有信息量;`verify_*` 才是它现在的身份)。

### §4.4 移动时顺手修的 3 处(都在我拥有的文件里)

1. **修好一处会误导人的 usage 行** `[实测]`:原文件头写
   `python doc/b42_mode_assert_spec.py`(下划线),而实际文件名是连字符 ——
   **照抄必然 `FileNotFoundError`**。这是 Y5 §4.4 记的 P2,现在改成新名字。
2. **加「哪些结论仍有效 / 哪些已被推翻」对照表**。原文件通篇是**规范口吻**,
   但其中两条已被后来的实现取代,照抄会引入错误:
   - **契约 4「跑两次」已被取代**:`run_all_expected.py:334-337` 选了相反的路
     (每次运行都带 `--gc-stats`,从尾部摘块),理由是省掉后端判据要再跑一遍、
     进程数直接翻倍。两种做法各有取舍。
   - **`assert_backend()` 是一条恒假判据**:它的 `expect_gc=True` 分支要求
     `bytes_freed > 0`,而分配量小 ⇒ `collections=0` ⇒ 先被上一条判掉。
     **它自己文件里的契约 3 就承认了这件事**,但函数仍按它写。
     活的判据是 `mode_verdict()`:两后端差分 + 诚实的 `inconclusive`。
   - `ORACLE_ARENA_ALIVE_MIN = 1000` 是**死常量**,全仓无人 import(已 grep)。
3. **`assert_backend()` / `split_stats()` 的逻辑逐字未动**,用 AST 比对证明:

```
$ python -c "<ast 比对，剥掉 docstring>"
  assert_backend   AST(doc-stripped) identical = True
  self_test        AST(doc-stripped) identical = False
  split_stats      AST(doc-stripped) identical = True
VERDICT: assert_backend logic changed = False
VERDICT: self_test logic changed      = True (expected: added a print block)
```

`self_test` 的差异只有我加的一段"复核:活的判据在那里"的打印,自检仍然 7/7 通过。

---

## §5 验收

### §5.1 全量门禁原始输出

本节贴**两次**独立全量跑(数字一致):第一次 `20:06` 手工跑,第二次 `20:20:02`
脚本化跑并带 7 个依赖文件的 sha256 前后锚定(锚定表见 §1)。

**第二次(带锚定的那次)的完整关键输出:**

```
=== ANCHOR sha256 BEFORE (t=2026-10-01 20:20:02) ===
  build\baseline\ekoc.exe          1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
  test\run_all_expected.py         0a2fdca790a163417173370a50ab1010ff957239a0d4caba8b818bd657941a5b
  test\run_gc_matrix.py            351f78bcbc64cfe8decbff83005558783b5f30376667734f6e6d38534dcaedd6
  test\verify_expected_manifest.py ba29d380adccc07a6fc434b3e7bb11e9a09cdc87ce7901dd22f24ece02d5c934
  test\.expected-manifest.json     67e717549bcdcd025d09308dd130b09020fc87481fb55b89e242788240a90209
  interpreter\compiler\SemanticAnalyzer.hpp  8d5117dd6694526d1c36085174c97ff5fb534de1bcbbfb211e3229603d83072d
  interpreter\core\GcOptions.hpp   cf61c338ec5bb5a2cf0df5a7ff7c52625fbbe709943cf5ea24d536d22370ad87

ekoc : D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe
sha256 跑前 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
cwd   = D:\project\litematica-preview\ekolang   (硬约束：见本文件头部 §cwd)
gc    = both   target = vm   native-gc = mark-sweep

  nogc_lifetime_nostore_ok.eko       coll=0 alive=4 freed=0  coll=0 alive=4 freed=0  inconclusive
  nogc_lifetime_param_ok.eko         coll=0 alive=3 freed=0  coll=0 alive=3 freed=0  inconclusive
  nogc_lifetime_scalar_ok.eko        coll=0 alive=3 freed=0  coll=0 alive=3 freed=0  inconclusive

  both-ok   106
  vm-only     0
  vm-bad      0
  both-bad    0

==== 106 cases: 106 passed / 0 failed (vm/both) ====
     ekoc.exe sha256 跑后 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79（与跑前一致，本轮结论有效）

gate exit code = 0   window = 2026-10-01 20:20:02 .. 2026-10-01 20:20:14
anchors changed during the run = 0 []
VERDICT: 本轮结论有效（依赖文件期间未变）
```

**第一次(手工,20:06)的模式判据汇总**,两跑一致(22 + 84 = 106 ✅):

```
  硬证据 differential   22   两后端 stats 不同 ⇒ arena 确实被实例化
  不可判定 inconclusive  84   两后端 stats 逐字段相同 ⇒ 结构上区分不了
  无判据   no-stats      0   stats 块没拿到
```

**零 `[FAIL]`、零 `GC-DIVERGENCE`、两次 exe 跑前跑后 sha256 都一致、退出码 0。**

⚠ **这 106 个里有几条是别人正在改的**(`nogc_eq_*` / `nogc_oom_*` /
`nogc_root_survives_churn` 等的 mtime 在 18:20~19:28)。所以
**「106/106」描述的是 `2026-10-01 20:20:02` 那一刻那棵树**,不保证下一分钟还成立
——这正是收口清单 §8.5「全部静止后重跑一次才是地面真相」。
我对自己这 3 个用例的判定不依赖这一点:它们的源码与 golden 都是本轮落的、
sha256 已列在 §1。

### §5.2 只跑我这 3 个用例

```
  both-ok     3
  vm-only     0
  vm-bad      0
  both-bad    0

==== 3 cases: 3 passed / 0 failed (vm/both) ====
     ekoc.exe sha256 跑后 = 1992e8cc…0fcf79（与跑前一致，本轮结论有效）
```

`nogc_lifetime_escape` **不出现在门禁里**(无 `.expected`),已复核:
`Select-String gate 输出 "lifetime_escape"` → 零命中。

### §5.3 逐例判定(派单要求:不把总数当成就)

| 用例 | 门禁内 | arena 通道 | mark-sweep 通道 | 判定 |
|---|---|---|---|---|
| `nogc_lifetime_scalar_ok` | 是 | rc=0 / 命中 `42\n` | rc=0 / 命中 `42\n` | **通过**,golden 已推导+变异验证 |
| `nogc_lifetime_param_ok` | 是 | rc=0 / 命中 `7\n` | rc=0 / 命中 `7\n` | **通过**,同上 |
| `nogc_lifetime_nostore_ok` | 是 | rc=0 / 命中 `3\n` | rc=0 / 命中 `3\n` | **通过**,同上 |
| `nogc_lifetime_escape` | **否**(刻意排除) | rc=1(编译期拒绝,实测) | rc=0 `{k: [1, 2, 3]}` | **不在门禁**,理由见 §2.3 |

---

## §6 我制造/发现的问题,交给别人

### §6.1 我给 E16 / D3 增加了 3 个欠账(**必须报**)

防线 2 的清单 `.expected-manifest.json` 不归我,我也**没有跑 `--update`**
(Y4 §3.3 实测 `--update` 会引入绕过路径,正是 D3 要先解决的事)。

```
$ python -X utf8 -c "<读清单 vs 扫磁盘>"
manifest count field = 89  manifest keys = 89
.expected on disk     = 106
UNREGISTERED (disk, no manifest) = 17
   nogc_eq_array / nogc_eq_chan / nogc_eq_closure / nogc_eq_ctrlflow / nogc_eq_map
   nogc_eq_nested / nogc_eq_scalar / nogc_eq_string          <- 8 个,先前就有
   nogc_lifetime_nostore_ok / nogc_lifetime_param_ok / nogc_lifetime_scalar_ok  <- 本轮新增 3 个
   nogc_oom_adjacent_no_overlap / nogc_oom_align_16 / nogc_oom_alloc_zero
   nogc_oom_controlled / nogc_oom_no_free_in_none / nogc_oom_small_block       <- 6 个,先前就有
ZOMBIE (manifest, no disk) = 0
```

**收口清单 E16 记的"漏 14 个",本轮因为新增 3 份 golden 变成 17 个。**
清单**未接入门禁**(`ci_check.py` 只接 `run_all_expected.py` + `diff_backends.py`,
实测 grep),所以**当前没有任何门禁因此变红**;但 E16 一旦收口,这就是 3 个待登记项。
⇒ 正确顺序仍是 D3 说的:先让 `--update` 不能变成「先改 golden 再登记就合法」,
再登记这 3 份。

### §6.2 一条现在就会误导人的过期提示(不在我授权内,只报不改)

`test/verify_expected_manifest.py:854` 里有一句写死的提示:

```
say("    注: nogc_lifetime_* 把预期写在注释里却没有 .expected，")
```

**本轮之后这句话对 4 个里的 3 个已经不成立。** 该文件归 wave4 的线,我没碰。
建议改成「`nogc_lifetime_escape` 刻意不配 `.expected`(预期模式相关,门禁表达不了);
另 3 个已于 2026-10-01 配基线」。

### §6.3 一条我建议排 P1 的产品级风险

`gc_oom.eko` 裸跑 `rc=0` 并打印哨兵 `SHOULD_NOT_REACH`
(`b04-no-golden-inventory.md` §4.5 实测,本轮复核该文件仍在无基线集合里)。
**它是 39 个里唯一一个"补 golden 就等于把 bug 钉成规范"的。**
⇒ 建议在 `gen_expected.py` / `mkexpected.py` 的 `--force` 防线之外,
再加一条「输出含哨兵字面量(`SHOULD_NOT_REACH` / `XXX_NOT_REACHED` / `TODO`)
⇒ 拒绝写入 golden」。这是**机制级**防护,比逐个文件标注可靠。

### §6.4 残留物

`ekolang/doc/__pycache__/b42-mode-assert-spec.cpython-311.pyc`(5,940 B,
2026-10-01 14:12:33)是移动前那一次 import 留下的孤儿。
`.gitignore:31` 已忽略 `__pycache__/`(`git check-ignore -v` 实测命中),
且 Python 不会在没有源文件时从 `__pycache__` 做 sourceless import
⇒ **无害,但它是死字节**。该目录不归我,没删,交给下一条顺手清。

---

## §7 纪律自查

| 项 | 状态 |
|---|---|
| git 写操作 | **零**(只用过 `git ls-files` / `git log` / `git status` / `git check-ignore`,全为读) |
| 越权文件 | **零**。未碰 `run_all_expected.py` / `run_gc_matrix.py` / `verify_expected_manifest.py` / `.expected-manifest.json` / 任何 `interpreter/**` / 任何别人拥有 `.eko` |
| `.eko` 改动 | **只有头部注释**。`escape` 9 行换 9 行(报错行号 `[13:11]` 不变,已复核);3 个反例各加 3 行注释。**源码语义零改动** |
| `.expected` 生成方式 | **先推导(只读源码 + 读检查器实现),后实测比对**。未用 `gen_expected.py` / `mkexpected.py`,未把任何一次运行输出存成文件 |
| `.expected` 鉴别力 | **6/6 变异被抓住**(§2.5) |
| 门禁数字 | 未当成就。§5.3 只逐例报判定 |
| 临时脚本 | 全部在 `%TMP%`/`C:\Users\Public\tmp\opencode`,全部 `finally` 清理(每次输出都打印了 `exists=False` 复核) |
| 放宽断言 / 删检查 / 跳用例 | **零**。§2.3 的三种 escape 候选全部如实报为"门禁变红",没有为了变绿去动 runner |
