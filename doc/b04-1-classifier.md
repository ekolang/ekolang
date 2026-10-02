# B4.1 前置 —— GC 声明化分类器

> **性质:只出分类器,不做声明化本身。**
> 本批**改动 `.eko` / `.expected` 各 0 个,语料零字节变动**(`git diff --numstat -- 'test/*.eko' 'test/*.expected'` 输出为空,§4)。
> **新建 2 个文件**:`test/classify_gc_declaration.py`(分类器)+ 本文。
> 编写方:B4.1 线
> 基线:`build/baseline/ekoc.exe` sha256 `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`(跑前跑后各校验一次,一致)

---

## §0 结论先行

**一句话:分类器已可用(实测跑通全部门禁),但方案 §3.4 的判据表有三处需要更正 ——
其中一处是真 bug(会让 7 个用例假失败),一处判据在门禁集上恒为 0 命中(空转),
一处判据被别线实现成了硬编码名单(实测已漏 2 个用例)。**

| 产出 | 位置 |
|---|---|
| 分类器 | `test/classify_gc_declaration.py` |
| 本报告 | `doc/b04-1-classifier.md`(本文) |
| 声明化本体 | **不做**,归 B4.1 下一步(依赖 `run_gc_matrix.py` 骨架,已存在) |

**给 B4.1 下一步的直接输入**(实测时刻 `2026-10-01 14:18:14`):
- **不声明 17 例**:`nogc_*` 14 + `test_import` / `test_native_gaps` 2 + 并发 2(`test_goroutine` / `test_coroutine_args`)
- **声明 72 例**(其余门禁用例)
- 分类器输出可 `--json` 直接喂给合成器

> ⚠ **这 17 个数字是某一瞬间的快照。** 并行线在持续加 `nogc_*`,
> 门禁数在本次会话内从 76 涨到 89(§6.4)。**不要把 17 抄进任何文档或常量** ——
> 要用就现跑 `python test/classify_gc_declaration.py --probe --include-ungated --json`。

---

## §1 判据从伪码变成脚本

方案 §3.4 给的是三行伪码:

```
若  basename 以 nogc_ 开头            → 不声明
或   源码含 import "math" / import "  → 不声明
或   该用例的断言依赖编译期错误        → 不声明
否则                                  → 声明
```

`test/classify_gc_declaration.py` 把它落成 **6 条带规则码的判据**,每条都能说清
「命中的是哪一条、为什么」:

| 规则 | 判据 | 结论 | 方案出处 | 本轮实测命中 |
|---|---|---|---|---|
| **R1** | basename 以 `nogc_` 开头 | 不声明 | §3.4 第 1 行 | **17** |
| **R2** | 源码含 `import "..."` 语句 | 不声明 | §3.4 第 2/3 行 | **2** |
| **R3** | 控制组复现不了基线(rc≠0 或 stdout≠golden) | 不声明 + 告警 | 新增 | **0** |
| **R4** | `--gc=none` 下 rc≠0 | 不声明 | §3.4 第 4 行 | **0**(门禁内)/ **4**(门外) |
| **R5** | 末尾追加后状态相对控制组变化 | 不声明 | 新增(§3.2 约束兜底) | **0** |
| **R6** | 命中并发/顺序无关标记 | 不声明(软) | §3.4 第 5 行 | **2** |

R3/R5 是本批新增的两条:R3 挡住「基线本身坏了还去动它」,R5 把 §3.2 说的
「逐例用解析器验证,不靠目测」变成自动判定 —— 判定器就是 ekoc 自己
(追加后 rc=0 且 stdout==golden 才算安全)。

**不硬编码任何用例名单。** §0.1 的教训是「门禁数字是移动靶」,本轮实测坐实:

```
14:08:15  门禁 79   (all .eko 121)
14:11:23  门禁 82
14:12:43  门禁 87
14:13:46  门禁 87
14:17:17  门禁 88
14:18:14  门禁 89
```

**10 分钟内从 79 涨到 89**,全是并行线加的 `nogc_*`。分类器对此免疫:
每条判据都从目录状态推导,加用例不用改脚本。**每一次运行都是重新扫描**,
输出里带 `measured_at`,谁也不会拿旧数字当现状。

---

## §2 判据 3「断言依赖编译期错误」:静态做不到,换成运行时探针

### §2.1 为什么静态不可行 —— 附实测反例

语法错误与语义错误在源码文本上**没有可靠区分特征**。本轮实测(固定基线 exe,
cwd=`test`):

```
test_ast.eko      rc=1  错误 [34:5]: 'break' / 'continue' 只能出现在循环里      ← 语义
test_ast2.eko     rc=1  错误 [7:5]: 变量 'arr' 未声明                          ← 语义
test_bad.eko      rc=1  错误 [2:13]: 期望表达式（遇到 ';'）                     ← 语法
test_bad_bare.eko rc=1  错误 [10:1]: 'noop' 只能作为赋值或调用的左值...          ← 语义
```

四个都是「一行文本 + 一个错误串」,没有任何词法标志能把两类分开。
**假装能静态判定,就是在给未来的自己埋一个错名单。**

### §2.2 采用的可执行判据:R4(运行时探针)

> **R4:`--gc=none` 下 rc≠0 → 不声明。**

理由不是「错误路径与内存策略无关」这句定性,而是一条**已实测的因果链**:

1. §0.4 第 4 行实测:显式声明 GC **会覆盖** `--gc=none`(`collections` 11 vs 0)
2. 所以给这种用例声明 GC ⇒ 它在 `--gc=none` 下**本该报的编译错误会静默变成通过**
3. 这比行号位移严重得多:测试从「有断言」变成「没有断言」

### §2.3 ⚠ R4 在门禁集上恒为 0 命中 —— 这是结构性的,不是巧合

**本轮实测:门禁 87 例在 `--gc=none` 下 rc≠0 的数量 = 0。**

推导也对得上:门禁用例必须满足 `run_all_expected.py:175` 的 `rc == 0`
(否则永远 FAIL、不可能算门禁通过),而「断言依赖编译期错误」的用例**必然 rc≠0**。
于是:

> **门禁集 ∧ (断言依赖编译期错误) = ∅**

**判据 3 只在门禁之外才有真实命中。** 所以分类器有 `--include-ungated`,
把无 golden 的用例一并分类 —— R4 在那里抓到 4 个(上表四个),全是 `rc=1`。
这 4 个正是 §3.4 第 4 行想表达的东西,只是方案没说清它们根本不在门禁里。

### §2.4 「需人工判定」清单 —— 本批为空,但桶是留着的

分类器有第三个桶 `MANUAL`,本轮 **42 例**(全部无 `.expected` 的用例)。
它明确标注:「不在门禁内,分类只作参考,**补 golden 前不要按结论动手**」。

理由是 §0.2:无 golden 的用例**从不被任何 runner 跑到**,对着一个没人验证过的
输出改语料,是在制造假绿。

> **本批没有假装能自动判定「阶段 B 用例」**(§3.4 第 6 行「未来的阶段 B 用例
> 测的正是默认路径」)。阶段 B 要等 B2 逃逸分析落地(方案 §6 V1),
> 判据本身还不存在,现在写只能是占位符。这类用例只能靠
> `nogc_stageb_` 命名约定 + 人工清单,分类器**不假装**能推出来。

---

## §3 ⚠ 实测更正:cwd 假失败的真正机制是 `keywords.json`

**这是本批最有价值的发现,直接影响正在写的 `run_gc_matrix.py`。**

### §3.1 现象:7 个用例,cwd 一换就假失败

```
cwd=ekolang/test  →  7 个通过
cwd=<临时目录>      →  同样 7 个 rc=1
```

7 例:`test_astar` / `test_class_map` / `test_incdec` / `test_lang_fixes` /
`test_native_features` / `test_num_semantics` / `test_t7a`

### §3.2 与「文件位置」无关,**只与 cwd 有关**

这一点很容易误判成「复制到临时目录破坏了文件」。分离变量实测:

```
同一文件 test/test_t7a.eko:
  cwd=ekolang/test          rc=0  输出 1 11 9 100 300 9 7 10
  cwd=ekolang               rc=0  同上
  cwd=C:\Users\...\tmp\...  rc=1  错误 [3:5]: 无法识别的字符 '+='
```

**文件一直在 `test/` 里没动过,只换 cwd 就挂了。**

### §3.3 机制(读源码 + 因果验证)

`interpreter/compiler/Lexer.hpp:817-823` 的 `config()` 用**相对 cwd** 的路径找配置:

```cpp
const char* candidates[] = {
    "keywords.json", "../keywords.json", "../../keywords.json",
    "./config/keywords.json", "config/keywords.json",
};
```

找不到就退回 `applyBuiltin(Lexer.hpp:361-377`),而那个内置算符表是:

```cpp
const char* ops[] = {"=","==","+","-","*","/","%",">","<",">=","<=",
                     "!=","&&","||","!","->","?"};
```

**没有 `+= -= *= /= ++ --`。** 于是 `+=` 被判成「无法识别的字符」。

实测 `keywords.json` 的 `operators` 段(23 项)含 `+= -= *= /= ++ --`,**不含 `%=`**。

**因果验证**(把一份 `keywords.json` 放进临时 cwd,其他一切不变):

| 用例 | cwd=temp | cwd=temp + keywords.json |
|---|---|---|
| `test_astar` | rc=1 | **rc=0** |
| `test_class_map` | rc=1 | **rc=0** |
| `test_incdec` | rc=1 | **rc=0** |
| `test_lang_fixes` | rc=1 | **rc=0** |
| `test_native_features` | rc=1 | **rc=0** |
| `test_num_semantics` | rc=1 | **rc=0** |
| `test_t7a` | rc=1 | **rc=0** |

**7/7 全部翻转。** 机制坐实,不是相关。

### §3.4 为什么这条必须写下来

§3.3 约束表说「cwd 必须是 `ekolang` 或 `ekolang/test`」——
**结论对,但没给理由**,于是下一个人很可能「顺手优化」成 `cwd=临时工作区`
(文件在那儿,不用绝对路径,看起来更自然),然后 7 个用例集体假红。

**处置:分类器把这条做成启动自检。** 按 `Lexer.hpp:817-823` 的候选表
逐个试,解析不到就直接 `exit 3` 拒绝运行,并打印会假失败的算符清单。
`run_gc_matrix.py` 也应该加同样的自检。

### §3.5 顺带更正:方案 §3.1 关于 `test_t7a` 的说法

§3.1 写「开头插入导致 `test_t7a` `[3:5]`→`[4:5]`」,暗示**原文就报错**。

实测:

```
test_t7a.eko 原文件      rc=0  stderr=''    ← 原文根本不报错
pre 变体(首行插 import) rc=1  错误 [4:5]: 无法识别的字符 '+='
```

原文 rc=0、干净通过。`[3:5]` 那个报错是 §3.3 的 cwd 问题**顺带**造成的
(当时的测量 cwd 解析不到 `keywords.json`),与「插在开头」无关。
**§3.1 用它当「行号 +1」的例证,是把一个假象当成了规律。**
结论(末尾追加优于开头插入)不受影响 —— 选末尾追加的理由 §3.2 列的三条仍然成立。

### §3.6 exe 是动态链接的

实测该 exe import `libgcc_s_seh-1.dll` / `libstdc++-6.dll` / `libwinpthread-1.dll`。
三个 dll 缺失时**全部 87 个用例 rc=`0xC0000135`**(STATUS_DLL_NOT_FOUND)。

> 本人一度把这当成「87 个用例全挂」,差点写进报告。
> **看到这个返回码先怀疑编译器没起来,不是用例坏了。**
> 修法:dll 放到 exe 旁边(现已在 `build/baseline/`)或 PATH 上。

---

## §4 语料零改动证明

硬要求「`.eko` 一个字节都不许改」。实测:

```
$ git diff --numstat -- 'test/*.eko' 'test/*.expected'
(输出为空)

$ git status --porcelain -- test/ | Select-String '\.eko$'
?? test/nogc_alias_arena_adjacent.eko      ← 别的线新建的,不是我
?? test/nogc_alias_closure_capture_ref.eko
... (共 22 个 untracked .eko,全部带 .expected,全部是并行线产物)

$ git status --porcelain -- test/ | Select-String 'classify'
?? test/classify_gc_declaration.py          ← 我的全部产出,就这一个文件
```

- **`git diff` 对 `.eko` / `.expected` 输出为空** ⇒ 被跟踪的语料零改动
- 22 个 untracked `.eko` 是并行线(4 条 nogc 维度线)新建的,**每个都带同名
  `.expected`**,§0.2 的 `no_golden` 硬约束没被违反(42 个数字未增加)
- 我没建任何 `.expected`,没改任何 `.eko`
- exe 指纹跑前跑后一致;`interpreter/ekoc.exe` 我全程没碰
- **未执行任何 git 写操作**

分类器本身也是 §3.3 卖点的证明:它做完全部 87 例的判定,
`test/` 里没有一个字节被它改过(临时副本建在 `%TEMP%`,`finally` 清理)。

---

## §5 与方案 §3.4 表格对账

### §5.1 逐行对账

| 方案 §3.4 | 方案说的 | 实测 | 一致? |
|---|---|---|---|
| 第 1 行 | `nogc_*`(全部,含现存 4 个)不声明 | 命中 14 个 `nogc_*` | ✅ 判据对,但**数字全变了** |
| 第 2 行 | `test_import` 不声明 | 命中,R2,import 在第 1 行 | ✅ |
| 第 3 行 | `test_native_gaps` 不声明 | 命中,R2,import 在第 68 行 | ✅ |
| 第 4 行 | `test_bad` / `test_bad_bare` 不声明 | 命中 R4,但**无 golden**,在 MANUAL 桶 | ⚠️ 见下 |
| 第 5 行 | `test_goroutine` 等并发用例「无收益」 | R6 命中 2 例 | ⚠️ 见 §5.2 |
| 第 6 行 | 未来阶段 B 用例不声明 | **无法判定**,本批不做 | ✅ 分类器不假装 |
| 伪码第 2 行 | `源码含 import "math" / import "` | R2 实现为 `import "..."`(通配) | ✅ 更宽,不改结论 |

### §5.2 两处不一致

**(1)「现存 4 个 `nogc_*`」这句话已经过期。**
方案写于本批之前,当时 `nogc_lifetime_*` 4 个全部无 golden。
实测现在:`nogc_*` 门禁内 **14 个**(另 4 个 `nogc_lifetime_*` 仍在 MANUAL 桶)。
**「含现存 4 个」这个括注现在会误导人以为只有 4 个。**

> 这正是 §0.1 教训的又一次复现:方案里任何写死的用例个数,
> 在别的线还在往 `test/` 里加用例时,过期是**默认状态**而不是意外。

**(2) §3.4 第 5 行的「无收益」被 R6 硬化成了「不声明」。**
方案原文是「加 import 不改变并发语义,**但也无收益**」—— 这是个**判断**,
不是可自动化的判据。分类器把它实现为「带 `diff: unordered` 标记 → 不声明」,
并**标注为软判据**(R6)。理由:能测到的部分只有「它是并发用例」,
「无收益」是人的判断。

实测这 2 例:`test_goroutine` / `test_coroutine_args`。
它们标了 `diff: unordered`,按内容集合比对(§`run_all_expected.py:61`),
追加 import 确实不改语义 —— 但保留「不声明」是保守取值:
**声明化本身不该改变一个用例的比对方式。**

### §5.3 ⚠ 与 `run_gc_matrix.py` 的分歧(实测,不是推测)

该文件已由另一条线建好(`test/run_gc_matrix.py:178`)。我直接调它的
`declare_decision()` 与本分类器逐例对账:

```
gated = 87
DISAGREEMENTS = 2
  test_coroutine_args.eko   本分类器=NO-DECLARE   run_gc_matrix=DECLARE   [R6]
  test_goroutine.eko         本分类器=NO-DECLARE   run_gc_matrix=DECLARE   [R6]
```

**分歧的根因是判据 3 的实现方式。** `run_gc_matrix.py:178` 写的是:

```python
COMPILE_ERROR_CASES = {"test_bad.eko", "test_bad_bare.eko"}   # ← 硬编码名单
```

这正是我被要求避免的东西(「不许硬编码用例名单」),而且**已经漏了 2 个**:

| 无 golden 且 rc≠0 | 在硬名单里? |
|---|---|
| `test_bad.eko` | ✅ |
| `test_bad_bare.eko` | ✅ |
| `test_ast.eko` | ❌ **漏** |
| `test_ast2.eko` | ❌ **漏** |

**建议(不是我的文件,我不改,只报告):** 把 `COMPILE_ERROR_CASES` 换成
「探针跑一遍看 rc≠0」的运行时判据(本分类器的 R4),
或至少加一条 `--include-ungated` 路径。
硬名单在有人补 golden 的那天就会静默过期。

另注:`run_gc_matrix.py:36-38` 已经写了「本脚本显式 `cwd=ROOT`」——
**方向正确**,但理由写的是「模块搜索路径与源码所在目录无关,只看 cwd」。
§3.3 给了更硬的机制:**不是模块搜索,是 `keywords.json` 的 lexer 配置找不到,
兜底算符表缺 `+= -= *= /= ++ --`**。建议把理由换成后者,并加 §3.4 的启动自检 ——
否则有人改成 `cwd=临时工作区` 时,没人知道会炸在哪。

---

## §6 实测数据(测量时刻与命令)

### §6.1 环境与指纹

```
$ $env:EKO_BIN='D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
$ (Get-FileHash $env:EKO_BIN -Algorithm SHA256).Hash.ToLower()
1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79      ← 跑前

... 跑完全部分类 ...

$ (Get-FileHash $env:EKO_BIN -Algorithm SHA256).Hash.ToLower()
1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79      ← 跑后,一致
```

cwd=`ekolang` 与 `ekolang/test` 都实测过,均通过 `keywords.json` 解析。

### §6.2 门禁基线(独立复算,不引用方案数字)

```
$ python C:\...\b41_survey.py
gated total = 76
MATCH golden = 76 / 76
MISMATCH cases = 0

--- gated with NON-EMPTY stderr ---
   count = 0
```

(该次扫描时门禁为 76;§6.3 的分类运行期间并行线又加了 11 个,现为 87。
**这正是 §0.1「移动靶」的复现。**)

`--gc=none` 全量探测 + 末尾追加全量探测(同一脚本):

```
=== gated under --gc=none (arena) ===
  rc!=0 count = 0

=== append import "gc"; at EOF (temp workspace + lib/ neighbour) ===
  status-changed vs control = 0 / 76
```

**独立复现了方案 §0.4 与 §1 结论 2。**

### §6.3 分类器运行

```
$ python test/classify_gc_declaration.py --probe --include-ungated --json
exit 0

measured_at  2026-10-01 14:18:14
gated  89     ungated  42     orphan_expected  []
sha256  1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
verdicts  {'NO-DECLARE': 17, 'DECLARE': 72, 'MANUAL': 42}
rules     {'R1': 17, 'R2': 2, 'R4': 4, 'R6': 2}

--- gated NO-DECLARE (17) ---
  nogc_alias_arena_adjacent.eko        R1
  nogc_alias_closure_capture_ref.eko   R1
  nogc_alias_two_refs_mutate.eko       R1
  nogc_alias_write_through.eko         R1
  nogc_escape_return_array.eko         R1
  nogc_mode_oracle.eko                 R1
  nogc_root_constants.eko              R1
  nogc_root_gc_parity.eko              R1
  nogc_root_globals.eko                R1
  nogc_root_string_intern.eko          R1
  nogc_root_survives_churn.eko         R1
  nogc_scope_loop_reuse.eko            R1
  nogc_scope_shadow_redeclare.eko      R1
  test_coroutine_args.eko              R6
  test_goroutine.eko                   R6
  test_import.eko                      R2
  test_native_gaps.eko                 R2

gated DECLARE 72
R3 命中 0
R5 命中 0
R4 门禁内命中 0 / 门禁外命中 4 (test_ast, test_ast2, test_bad, test_bad_bare)
```

**`R3 = 0` 说明 89 个门禁的基线全部健康**(控制组 rc=0 且 stdout==golden)。
**`R5 = 0` 说明 89 个用例末尾追加 `import "gc";` 后状态零变化** ——
再次确认 §3.3 运行时合成零风险。

### §6.4 分类器在并发加用例时是否还成立

**成立,已实测。** 判据全部从目录推导,不含常量名单:

| 时刻 | 门禁数 | 分类器行为 |
|---|---|---|
| 14:08:15 | 79 | 正常 |
| 14:11:23 | 82 | 正常,新增 `nogc_*` 立刻被 R1 命中 |
| 14:12:43 | 87 | 正常 |
| 14:18:14 | 89 | 正常,`nogc_scope_loop_reuse` / `nogc_scope_shadow_redeclare` 立刻被 R1 命中 |

每次运行都重新扫描,**新用例零配置自动进不声明名单**。

一次真实的「边跑边变」:14:10 那轮 `nogc_root_constants.eko` 与
`nogc_root_string_intern.eko` 命中了 **R3**(控制组 rc=0 但 stdout≠golden)。
单独复查(各连跑 3 次)证明是**误报**:

```
三次输出逐字节相同 = True
expected 12 行, got 12 行     ← 逐行 diff 为空
--gc=none rc=0 与 default 输出相同 = True
```

原因:那两份 `.expected` 的 mtime 是 `14:11:30`,**晚于 14:10 那轮分类**——
并行线当时正在写。**R3 抓的是「读到半成品基线」,不是真故障。**

> 这是 R3 的已知局限:**它无法区分「基线坏了」和「别人正在写基线」**。
> 处置:命中 R3 时**重跑一遍**再下结论(分类器的报告文本已提示
> 「先修基线再谈声明化」);或等 `.expected` mtime 稳定后再跑。
> **不要因为一次 R3 就去改别人的 golden。**

---

## §7 待验清单(交给 B4.1 下一步)

| 编号 | 待验项 | 为什么本批没验 | 谁能验 |
|---|---|---|---|
| **W1** | 72 例声明化后是否 stdout 逐字节不变 | 分类器只判定,不合成;`R5=0` 是强证据但不是实测全量 | B4.1 下一步 |
| **W2** | §4.1 B 格探针(`collections>0`)是否真能钉死优先级 | 依赖 `nogc_mode_oracle` 落地(已出现)+ `run_gc_matrix.py` 的 stats 解析 | B4.3 |
| **W3** | `run_gc_matrix.py` 是否需要加 `keywords.json` 启动自检 | 该文件不是我的,只报告不改 | 该文件作者 |
| **W4** | `COMPILE_ERROR_CASES` 硬名单是否换成 R4 探针 | 同上,实测已漏 2 例 | 该文件作者 |
| **W5** | 阶段 B 用例的分类判据 | **依赖 B2 逃逸分析落地**,判据本身还不存在(方案 §6 V1) | B2 之后 |
| **W6** | R3 的误报率 | 并行写 `.expected` 期间必然误报;需跨线协调测量窗口 | 独占窗口时 |

---

## §8 本批改动清单

**代码改动:0 个既有文件。**
**`.eko` 改动:0 个。**
**`.expected` 改动:0 个。**

**新建 2 个文件:**
- `test/classify_gc_declaration.py` —— 分类器
- `doc/b04-1-classifier.md` —— 本文

测量脚本写在 `%TEMP%\opencode\`,未进仓库。所有临时副本建在 `%TEMP%`
并在 `finally` 中清理(分类器 `main()` 的 `finally`)。

**未执行任何 git 写操作**(commit / add / reset / stash / checkout / clean 均无)。

---

## §9 复现命令

```powershell
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
$env:EKO_BIN_SHA = '1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79'
$env:PYTHONIOENCODING = 'utf-8'

# 静态分类(不需要 exe,秒级)
python test\classify_gc_declaration.py

# 完整分类:控制组 + --gc=none + 末尾追加三组探针
python test\classify_gc_declaration.py --probe --include-ungated

# 机器可读(可直接喂 B4.1 的合成器)
python test\classify_gc_declaration.py --probe --include-ungated --json

# 只看某类
python test\classify_gc_declaration.py --only nogc_
```

退出码:`0` 正常 / `2` `--strict` 且 MANUAL 桶非空 / `3` 自检失败(不该继续跑)