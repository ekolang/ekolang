# B04 验收 Y4 —— 16 条线的隔离边界审计

> **性质:只读审计。** 未修改 `test/` 下任何文件、未改 `interpreter/**`、未改任何
> `.eko` / `.expected`、未执行任何 git 写操作。唯一产出:本文档。
> 临时脚本与沙箱在 `%TEMP%`(`C:\Users\Public\tmp\opencode\`)下,`finally` 清理,已确认删除。
> 基线 exe:`build/baseline/ekoc.exe`,本文所有实跑的 sha256 均为
> `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`。

---

## 0. 一句话结论

**禁令全部守住:没有第 5 个、第 6 个越界文件,`interpreter/**` 零改动,基线 exe 未被换过,
27 个新 `.eko` 全部落在方案 §2 的命名表内、零重名覆盖 —— 唯一实质问题是
`test/.expected-manifest.json` 少了 14 条,且我实测证明 `--update` 可以把一份
「明显错误但自洽」的基线登记成合法(退出码 0),防线 2 目前**既没接进门禁、也留了
一个可被主动利用的口子**。另有一处落位错误:`doc/b42-mode-assert-spec.py`。**

---

## 1. 禁令文件零改动(git 直接验)

### 1.1 已跟踪文件的改动面 —— 实测通过

```
> git -C <ek> diff --stat
 test/gen_expected.py          |  29 +++--
 test/mkexpected.py            |  42 ++++++--
 test/verify_errmsg.py         |  13 ++-
 test/verify_escape_summary.py | 241 +++++++++++++++++++++++++++++++-----------
 4 files changed, 242 insertions(+), 83 deletions(-)
```

```
> git -C <ek> status --porcelain
 M test/gen_expected.py
 M test/mkexpected.py
 M test/verify_errmsg.py
 M test/verify_escape_summary.py
 ?? doc/... (11 个 .md + 1 个 .py)
 ?? test/.expected-manifest.json
 ?? test/classify_gc_declaration.py
 ?? test/run_gc_matrix.py
 ?? test/verify_expected_manifest.py
 ?? test/nogc_*.eko / .expected  (27 + 27)
```

**改动总数 74 条**(`status --porcelain -uall | Measure-Object` → `total changed/new
entries = 74`)。其中已跟踪修改恰好 4 个,与派单给的已知清单**完全一致 —— 没有第 5 个、
没有第 6 个**。

### 1.2 逐项禁令核验

| 禁令对象 | 验证命令 | 原始结果 | 判定 |
|---|---|---|---|
| `test/run_all_expected.py` | `git status --porcelain -- test/run_all_expected.py` | 空 | **零改动** |
| `tools/ci_check.py` | `git status --porcelain -- tools/ci_check.py` | 空 | **零改动** |
| `tools/` 整目录 | `git status --porcelain -- tools` | 空 | **零改动** |
| `interpreter/**` | `git status --porcelain -- interpreter` | 空 | **零改动** |
| 已跟踪 `.eko`(166 个) | `git status --porcelain -- 'test/*.eko'` | 27 行全是 `??`(未跟踪新文件),无一行 `M` | **零改动** |
| 已跟踪 `.expected`(76 个) | 逐个 `git hash-object` vs `git rev-parse HEAD:<f>` | `checked 76 tracked .expected, differing = 0` | **零改动** |
| `test/nogc_lifetime_*`(4 个) | `git status --porcelain -- 'test/nogc_lifetime*'` | 空 | **零改动** |

对两个「全程不动」的重点文件,我额外做了 blob 级比对,不只是看 status:

```
> git hash-object test/run_all_expected.py   → 18d12954...
> git rev-parse HEAD:test/run_all_expected.py → 18d12954...   same=True
  mtime = 09/30/2026 12:49:32
> git hash-object tools/ci_check.py           → 264030d3...
> git rev-parse HEAD:tools/ci_check.py        → 264030d3...   same=True
  mtime = 10/01/2026 00:33:05
```

两个 mtime 都早于 wave1 开工(14:06),且与 HEAD 的 blob 逐字节相同。**实测通过。**

### 1.3 仓库外溢检查 —— 实测通过

```
> git status --porcelain -uall | 按顶层目录分组
 doc            11
 M test          4
 test           58
```

仓库里除 `test/` 与 `doc/` 外**没有任何新增/修改文件**。`build/` 被 `.gitignore`
第 1 行 `build/` 覆盖,所以 `build/agent-*` 下的产物不进版本库 —— 这是既有设计,
不是本轮越界(但见 §5 的一个副作用)。

### 1.4 四个改动文件的归属判定

| 文件 | 归属 | 依据 |
|---|---|---|
| `test/gen_expected.py` | **B4.0.1 合法目标** | 方案 §4.3 防线 1 原文授权改它;实测 `--force` 已落地(见 §4.1) |
| `test/mkexpected.py` | **B4.0.1 合法目标** | 同上 |
| `test/verify_errmsg.py` | **B01 线在制品,非 wave1 造成** | mtime `2026-10-01T08:27:02`,早于 wave1(14:06);`+6/-7`;全文搜 `nogc_\|B04\|B4\.` **零命中** |
| `test/verify_escape_summary.py` | **B01 线在制品,非 wave1 造成** | mtime `2026-10-01T08:55:56`,早于 wave1;`+178/-63`;全文只有 1 处 `nogc_lifetime_param_ok`(引用既有文件,非 B04 用例) |

后两个的 mtime 比 wave1 早 5 小时以上,且**不含任何 B04 用例足迹**,与派单描述一致。

---

## 2. 基线 exe 完整性 —— 实测通过,整轮 16 条线的结论不作废

```
> Get-FileHash build\baseline\ekoc.exe -Algorithm SHA256
1992E8CCBE3C3B632E4EE8F1E97544E95E18547D9412CA0E50F27688DD0FCF79
```

与派单给的 `{BL_SHA}` 一致。`build/baseline/SHA256.txt` 里的记录值也一致:

```
> Get-Content build\baseline\SHA256.txt
1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
```

### 2.1 `interpreter/ekoc.exe` 与基线的比对

```
> Get-FileHash interpreter\ekoc.exe -Algorithm SHA256
1992E8CCBE3C3B632E4EE8F1E97544E95E18547D9412CA0E50F27688DD0FCF79     ← 相同
> fsutil file queryfileid build\baseline\ekoc.exe → 0x...4000000095df4
> fsutil file queryfileid interpreter/ekoc.exe     → 0x...4000000095def     ← 不同 inode
```

两个是**独立副本**(不是硬链接),大小相同(1333206 字节),字节序列完全相同:

```
interpreter len=1333206  baseline len=1333206
identical bytes = True
```

mtime 精确到毫秒:

```
build\baseline\ekoc.exe   2026-10-01T13:45:17.7564797+08:00
interpreter\ekoc.exe      2026-10-01T13:45:17.7564797+08:00
```

两者 mtime **完全相同** —— 这是「基线 exe 是从 `interpreter/ekoc.exe` 拷出来的快照」
的特征,而不是「有人在 wave1 期间重编过 `interpreter/ekoc.exe`」的特征
(重编会得到一个更晚的 mtime)。

### 2.2 反向证据:13:45:17 之后没有任何重编痕迹

```
> Get-ChildItem interpreter -Recurse -File | Where LastWriteTime > 13:45:17
  interpreter\ekoc.exe   2026/10/1 13:45:17     ← 只有它自己(拷贝源),无源码

> interpreter 源码最新 5 个
  NativeBackend.hpp   2026/10/1 1:11:52
  Interpreter.hpp     2026/10/1 1:10:58
  Lexer.hpp           2026/10/1 1:09:38
  Compiler.hpp        2026/10/1 1:01:13
  SemanticAnalyzer.hpp 2026/10/1 0:53:02
```

**13:45:17 之后 `interpreter/` 下没有任何文件被写过。** 全部源码的 mtime 都早于
基线 exe 12 小时以上。

```
> Get-ChildItem -Recurse -Include *.obj,*.o | Where LastWriteTime > 13:45:18
(空 = 基线快照之后无重编)
```

**判定:实测通过。** 没有任何一条线偷偷跑 `build.bat` 换过 `interpreter/ekoc.exe`。
这一条不成立的话整轮结论作废 —— 它成立了。

### 2.3 exe 确实可跑(DLL 搜索顺序验证)

```
> $env:EKO_BIN = build\baseline\ekoc.exe
> ekoc --no-cache test\nogc_mode_oracle.eko
oracle_last 10 1 10
ORACLE_OK
EXIT=0
```

顺带实测了 `doc/b42-mode-assert-spec.py` 契约 1 的说法(`--gc-stats` 打在 stdout):

```
> ekoc --no-cache --gc=mark-sweep --gc-stats test\nogc_mode_oracle.eko
oracle_last 10 1 10
ORACLE_OK
=== GC Stats ===
  bytes_allocated: 714936
  bytes_freed: 11525184
  objects_alive: 1756
  collections: 11
```

与该文件注释里记的实测数字(`collections=11 / bytes_freed=11525184 /
objects_alive=1756`)逐字一致。**契约 1 的实测结论成立**(方案 §4.2 原文写 stderr 是错的)。

---

## 3. 越界文件的两处可疑点

### 3.1 `doc/b42-mode-assert-spec.py` —— 落位错误,确认

**它是什么(实测):** 一个 208 行的 Python 3 文件,含 4 个函数
(`split_stats` / `assert_backend` / `build_manifest`… 实为 `self_test`)和 7 条
`SELF_CHECK` 用例,是「模式断言解析契约」的可执行规格 + 自检脚本。
mtime `2026-10-01T14:12:14`,落在 wave1 窗口内。

**是不是第 11 条线的产物?** 全仓搜索引用:

```
> Select-String test\*.py tools\*.py -Pattern 'b42|mode_assert|b42_mode'
  test\run_gc_matrix.py:60   ...`parse_mode_assertion()` + `run_one(stats=True)`）...
  test\run_gc_matrix.py:141  def parse_mode_assertion(stdout_text):
  test\run_gc_matrix.py:392  mode = parse_mode_assertion(mout)
  test\run_gc_matrix.py:436  ...解析接口 parse_mode_assertion 已就位）
```

**零个引用。** `run_gc_matrix.py`(B4.0.3 线)自己实现了 `parse_mode_assertion` 和
`strip_stats`,**没有 import 也没有读取 `doc/b42-mode-assert-spec.py`**。它自称的用途
「让 B4.0.3 / B4.3 两条线接过来时不用重新踩坑」**没有兑现** —— 接收方已经各写了一份。

**名字与位置的两处错:**

1. **位置错:** 一个**可执行**的 Python 脚本躺在 `doc/`。`doc/` 在本仓的既有惯例是
   Markdown 报告(该目录下 30 个文件里 29 个是 `.md`,唯一的例外就是它自己)。
   它甚至在 `doc/` 下留下了 `__pycache__/`:
   ```
   doc\__pycache__\b42-mode-assert-spec.cpython-311.pyc   5940 bytes  14:12:33
   ```
   (.gitignore 第 31 行 `__pycache__/` 覆盖了它,所以没进版本库 —— 但它证明
   这个文件被人 `import` 或 `py_compile` 过。)
2. **名字错:** 文件名 `b42` = B4.2(维度 6 常驻对象),但它的内容是**模式断言**,
   属于方案 §2 的「附加:模式断言探针」,对应 §5 排期里的 **B4.0.3 / B4.3**,
   不是 B4.2。而且它自己的 docstring 第 10 行给出的自检命令是错的:
   ```
   9: 用法（自检）：
   10:     python doc/b42_mode_assert_spec.py        ← 下划线
   ```
   文件名是**连字符**。实测:
   ```
   > python doc\b42_mode_assert_spec.py
   python.exe: can't open file '...doc\b42_mode_assert_spec.py': [Errno 2] No such file or directory
   EXIT=2
   ```
   **它文档里的自检入口是坏的。** 正确写法应是
   `python doc\b42-mode-assert-spec.py`。

**该放哪 / 怎么处置(建议,非我能决定):** 这份契约的**内容**有价值(契约 1 的
stdout/stderr 更正已被我实测复现),但它的**形态**是错的。三个选项,按我的推荐排序:

- **推荐:删掉它,把契约 1/3/4/5 的结论合并进 `test/run_gc_matrix.py` 的模块 docstring
  和 `doc/b04-test-rebuild-plan.md` 的勘误。** 理由:`run_gc_matrix.py` 已经实现了
  同一套契约(`STATS_MARKER` / `strip_stats` / `parse_mode_assertion`),
  两份并存就是方案 §4.3 说的「耦合复制成两份」,而且接收方根本没接。留着的实际效果
  是**一份没人看的规格 + 一个没人跑的坏自检入口**。
- 次选:改名 `test/mode_assert_contract.py` 并让它成为 `run_gc_matrix.py` 的
  import 源(`run_gc_matrix.py` 自己说明了「不能 import `run_all_expected.py`」是因为
  那个文件结尾直接 `sys.exit` —— 本文件结尾是 `raise SystemExit(self_test())`,
  **同样不能 import**,所以必须把 `self_test()` 那段拆出去)。
- 最低:`git mv` 到 `doc/` 之外的归档目录,标注「已废弃,结论已并入 run_gc_matrix.py」。

**边界判定:不是越界**(新建文件、没碰别人的东西、没改禁令文件),**但是明显的落位错误
+ 命名错误 + 自检入口损坏**,符合派单的怀疑。

### 3.2 `test/.expected-manifest.json` 少 14 条 —— 机制已查明

**实测(跑校验器本身):**

```
> python test\verify_expected_manifest.py
哈希比对:              89 / 103 一致
不一致:                0
未登记（磁盘有清单无）:14
僵尸条目（清单有磁盘无）:0
孤儿基线（有 .expected 无 .eko）: 0
...
框架层问题 (14)
  [P0] nogc_eq_array.expected 在磁盘上但不在清单里 —— 带了新基线却没登记...
  ... (共 14 条)
退出码 2 —— 框架层问题（golden 清单不自洽）
EXITCODE = 2
```

清单自带 `count = 89`,实际属性数 `89`(自洽);磁盘上 `.expected` 共 103 个;
`103 - 89 = 14`,与报出的缺口精确吻合。

**缺口机制:100% 是并行写入的时间顺序,不是选择性遗漏。** 我按 mtime 把 103 个
`.expected` 分成「清单生成前」和「清单生成后」两组,再与清单交叉:

```
manifest mtime = 14:18:57
written BEFORE manifest: 89  | in manifest: 89
written AFTER  manifest: 14  | in manifest: 0
--- 清单生成前写入、却不在清单里的:  (空)
--- 清单生成后写入、却在清单里的:    (空)
```

**双向都空。** 即:清单生成时,磁盘上的 89 个 `.expected` 一个不落地被登记;
之后落地的 14 个一个都没被追记。清单是一次性快照,之后再没人重跑它。

**这 14 个是谁的**(mtime 排序):

```
14:22:32  nogc_eq_nested / nogc_eq_ctrlflow.expected
14:22:40  nogc_eq_closure.expected
14:22:48  nogc_eq_chan.expected
14:33:14  nogc_oom_adjacent_no_overlap / oom_align_16 / oom_alloc_zero.expected
14:33:24  nogc_oom_small_block / oom_controlled / oom_no_free_in_none.expected
15:03:39  nogc_eq_scalar / eq_array / eq_map / eq_string.expected     ← 最后落地的 4 个
```

对应两条线:维度 1(基础等价 8 例,`nogc_eq_*`)和维度 5(arena 耗尽 6 例,`nogc_oom_*`)。
它们的 `.eko` 也是这批最晚写的(`nogc_eq_scalar.eko` mtime `15:03:15`)。
**清单由 B4.0.2 线在 14:18:57 生成,而这两条线 14:22~15:03 还在产出** ——
纯并行的必然后果,与派单猜测一致。

### 3.3 `--update` 补齐后会不会引入新漏洞 —— **会。我实测复现了。**

派单的怀疑方向正确,但我要给一个更精确的结论:`--update` **不能**用来登记「孤儿」
错基线(有自检兜着),但**能**用来登记「自洽的」错基线,而且**退出码 0**。

**沙箱实验 1(孤儿基线,被拦下):**

```
$ 造 test/intentionally_wrong.expected（无同名 .eko）
> python test\verify_expected_manifest.py --update
  已写 test\.expected-manifest.json
  EXIT=0
> python test\verify_expected_manifest.py            ← 再校验
  [P0] intentionally_wrong.expected 没有同名 .eko —— 没有任何 runner 会比对它，
        是一份永不生效的基线
  EXIT=2
```

登记动作本身成功了,但下一轮校验会因「孤儿」报 P0。**这一层兜底有效。**

**沙箱实验 2(自洽的错基线 —— 漏洞):**

```
$ 造一对自洽文件:
    bogus_case.eko      ← print("hello")
    bogus_case.expected ← "SEGFAULT AT 0x0\ntotally wrong output\n"   ← 与 .eko 毫无关系
> python test\verify_expected_manifest.py            （清单不存在）
  [P0] 清单文件不存在: ...\.expected-manifest.json（无法校验 ≠ 通过）
  EXIT=2
> python test\verify_expected_manifest.py --update
  按当前磁盘重建: 1 个 .expected
  已写 test\.expected-manifest.json
  EXIT=0
> python test\verify_expected_manifest.py            ← 再校验
  框架层问题: 无
  退出码 0 —— 全部一致
  EXIT=0        ← 一份内容明显错误的基线,已被登记成合法,门禁全绿
```

两个沙箱都已 `Remove-Item -Recurse -Force` 删除并确认(`sandbox removed: True`),
不进仓库。

**漏洞的精确形状:** 防线 2 的检测能力**完全等于「清单 == 磁盘」这一个等式**。
清单是从磁盘算出来的,所以 `--update` 在定义上就是「让等式成立」。
它能抓的是「改了 `.expected` 但没改清单」,抓不到:
- 「`.expected` 和清单一起改」—— 这正是 §4.3 威胁模型里要挡的那件事
- 「`.expected` 内容是错的」—— 清单不判断内容对错

方案 §4.3 对防线 2 的定位其实是对的(它明说「改 golden 必须同时改清单,而清单的 diff
在 review 里极其显眼」——**它把检出责任押在 review 上,不在工具上**)。
但这个前提在当前形态下有两个漏洞:

1. **`--update` 没有任何前置校验。** `cmd_update()`(`verify_expected_manifest.py:214-248`)
   直接 `disk = scan_expected()` → `build_manifest(disk)` → `write_manifest(man)`,
   中间只打印 diff 供人看,**不检查任何 `.expected` 的内容是否与当前 exe 的实际输出一致**。
   一个 `--update` 就把 14 条(以及未来的任何错基线)全部洗白。
2. **校验器没接进门禁,`exit 2` 不会自动发生。**
   ```
   > Select-String tools\ci_check.py test\run_all_expected.py
       -Pattern 'verify_expected_manifest|expected-manifest|run_gc_matrix'
   (空)
   ```
   `ci_check.py` 只跑 `run_all_expected.py --target both` 和 `diff_backends.py`
   (`ci_check.py:107-108`)。清单校验器和 `run_gc_matrix.py` **都还没接进去**。
   换句话说,**现在 14 条 P0 是「我自己记得去跑才会看到」的状态**,
   任何人不跑它就当没这回事。

**建议(不属于边界问题,但属于「防线是否真在防线」的问题):**

- 短期:`--update` 补齐这 14 条(它们是 wave1 正常产出,不是错基线),**但在补齐之前
  先人工过一遍这 14 份 `.expected` 的内容** —— 这才是关键动作,不是 `--update` 本身。
- 中期:给 `--update` 加一道硬闸,例如「新增/变更的 `.expected` 必须能被固定的基线 exe
  复现出相同 stdout,否则拒绝写入并退出非 0」。这就把 `--update` 从「按磁盘重算」
  变成「按磁盘重算 + 用第三方源验证」,对应 §4.3 防线 3 的思路。
- 收口:B4.5 独占窗口时把 `verify_expected_manifest.py` 和 `run_gc_matrix.py` 一起
  接进 `ci_check.py`。在那之前,「14 条 P0」不是门禁红,是**口头约定**。

---

## 4. 每条线的文件面是否越界

### 4.1 27 个新 `.eko` 全部落在方案 §2 命名表内 —— 实测通过

```
> git status --porcelain | 统计
total untracked/modified lines: 73
new .eko     : 27
new .expected: 27
```

27 对 `.eko`/`.expected`,一一配对(见 §4.3),零孤儿、零重名。

**逐个核对是否在方案 §2 的表里**(脚本按目录扫描得出,不是写死):

```
nogc_alias_arena_adjacent          inPlan§2=True
nogc_alias_closure_capture_ref     inPlan§2=True
nogc_alias_two_refs_mutate         inPlan§2=True
nogc_alias_write_through           inPlan§2=True
nogc_eq_array                      inPlan§2=True
nogc_eq_chan                       inPlan§2=True
nogc_eq_closure                    inPlan§2=True
nogc_eq_ctrlflow                   inPlan§2=True
nogc_eq_map                        inPlan§2=True
nogc_eq_nested                     inPlan§2=True
nogc_eq_scalar                     inPlan§2=True
nogc_eq_string                     inPlan§2=True
nogc_escape_return_array           inPlan§2=True
nogc_mode_oracle                   inPlan§2=True
nogc_oom_adjacent_no_overlap       inPlan§2=True
nogc_oom_align_16                  inPlan§2=True
nogc_oom_alloc_zero                inPlan§2=True
nogc_oom_controlled                inPlan§2=True
nogc_oom_no_free_in_none           inPlan§2=True
nogc_oom_small_block               inPlan§2=True
nogc_root_constants                inPlan§2=True
nogc_root_gc_parity                inPlan§2=True
nogc_root_globals                  inPlan§2=True
nogc_root_string_intern            inPlan§2=True
nogc_root_survives_churn           inPlan§2=True
nogc_scope_loop_reuse              inPlan§2=True
nogc_scope_shadow_redeclare        inPlan§2=True
scanned new .eko count = 27
```

**27/27 全在方案 §2 的用例表里。没有一条线写了不属于自己的文件名。**
全部带 `nogc_` 前缀(§5 表格「用例名一律加 `nogc_` 前缀,零重名风险」的要求已满足)。

### 4.2 逐维度数量核对 —— 27 = 26 阶段 A + 1 超出分配

把 27 个按方案 §2 的六个维度归位,和 §2 汇总表(阶段 A 可写 26 例)对账:

| 维度 | 方案 §2 阶段 A 可写 | 磁盘实测 | 差 |
|---|---|---|---|
| 1 基础等价 | 8 | 8(`nogc_eq_*`) | 0 |
| 2 作用域边界 | 2 | 2(`nogc_scope_loop_reuse` / `_shadow_redeclare`) | 0 |
| 3 逃逸判定 | 1 | 1(`nogc_escape_return_array`) | 0 |
| 4 别名可见性 | 4 | 4(`nogc_alias_*`) | 0 |
| 5 arena 耗尽 | 6 | 6(`nogc_oom_*`) | 0 |
| 6 常驻对象 | **4** | **5**(`nogc_root_*`) | **+1** |
| 模式断言探针 | 1 | 1(`nogc_mode_oracle`) | 0 |
| **合计** | **26** | **27** | **+1** |

**多出来的那一个是 `nogc_root_gc_parity.eko`。** 方案 §2 把维度 6 的 5 例拆成
「4 例阶段 A + 1 例阶段 B」,`nogc_root_gc_parity` 是那个阶段 B 的
(「同一程序在 GC 模式与 arena 模式下 globals 读出相同」)。写它的那条线在文件头
明确论证了它可以当阶段 A 写(`nogc_root_gc_parity.eko:31-36`):

```
// ── 需要逃逸分析吗？不需要（实测）──────────────────────────────────────
// 方案 §2 把本例列为阶段 B，隐含前提是「要保证一致性得等逃逸分析」。
// 实测否定了这个前提：本例**只读全局**，不构造任何逃逸对象，...
```

**判定:不是越界。** 文件名在方案 §2 的表里,阶段归类有书面论证,
不算「写了不属于自己的文件名」。但这是**一处对方案分配表的实质偏离**,
收口时应当由方案作者(B04 线)裁决:要么认可它是阶段 A 并把 §2 汇总表改成
「维度 6 阶段 A 可写 5」,要么它其实还带着阶段 B 的义务(将来默认路径变逃逸分析后
要继续通过),被提前登记成阶段 A 会让人误以为它已经完事。**这一点必须写进方案。**

### 4.3 配对完整性 —— 实测通过

```
> .expected 有而 .eko 无:  (空)
> test/ 下 .eko 无 .expected 的 42 个,全部是既有文件,含:
    nogc_lifetime_escape.eko / nogc_lifetime_nostore_ok.eko
    nogc_lifetime_param_ok.eko / nogc_lifetime_scalar_ok.eko
    gc_churn.eko / gc_oom.eko / test_bad.eko / probe_speed_*.eko ...
```

27 个新 `.eko` **全部有配对 `.expected`**(方案 §0.2「no_golden 硬约束」对这批成立)。
42 个无基线的是既有文件,`git status` 显示它们零改动 —— **没有一条线顺手给别人的
用例补了 `.expected`**(这本来是好意,但会踩「不碰不属于自己的 `.expected`」的禁令)。

磁盘上 `.expected` 无重复文件:

```
> Get-ChildItem test -Filter *.eko | Group-Object Name | Where Count > 1
(空 = no dup)
```

### 4.4 头部注释是否按 §2 要求标注阶段 —— 实测通过(27/27)

方案 §2:「每个用例头部注释必须写:阶段 A 还是阶段 B、它覆盖的具体风险、
它在两种模式下的预期」。逐个扫描头部:

```
nogc_eq_scalar            stage=A  15:03:15  // 阶段:**阶段 A**（`--gc=none`，arena 后端，今天就能跑）
nogc_eq_array             stage=A  15:03:26  // 阶段:**阶段 A**...
nogc_eq_map               stage=A  15:02:32  // 阶段:**阶段 A**...
nogc_eq_string            stage=A  15:02:56  // 阶段:**阶段 A**...
nogc_eq_nested            stage=A  14:13:24  // 阶段 A(`--gc=none` 今天就能跑;本文件不 import "gc"...)
nogc_eq_ctrlflow          stage=A  14:13:41  // 阶段 A(...)
nogc_eq_closure           stage=A  14:17:47  // 阶段 A(`--gc=none` 今天就能跑)...
nogc_eq_chan              stage=A  14:21:39  // 阶段 A(...)
nogc_scope_shadow_redeclare stage=A 14:17:17 // B4.2 维度 2「作用域边界」阶段 A 用例 2/2
nogc_scope_loop_reuse     stage=A  14:16:13  // B4.2 维度 2「作用域边界」阶段 A 用例 1/2
nogc_escape_return_array  stage=A  14:16:48  // 维度 3「逃逸判定」/ 阶段 A（--gc=none）
nogc_alias_write_through  stage=A  14:08:46  // B04 维度 4 / 阶段 A（`--gc=none`）
nogc_alias_two_refs_mutate stage=A  14:08:46  // ...
nogc_alias_arena_adjacent stage=A  14:11:08  // ...
nogc_alias_closure_capture_ref stage=A 14:11:26 // B04 维度 4 / **阶段 A**（`--gc=none`）
nogc_root_globals         stage=A  14:07:49  // 阶段 A（--gc=none 与 --gc=mark-sweep 下 stdout 必须逐字节相同）
nogc_root_constants       stage=A  14:08:45  // ...
nogc_root_string_intern   stage=A  14:09:29  // ...
nogc_root_survives_churn  stage=A  14:10:01  // ...
nogc_root_gc_parity       stage=A  14:11:03  // 阶段 A 可写（实测确认...），并为阶段 B 预留。
nogc_mode_oracle          stage=A  14:07:22  // 阶段 A（--gc=none / mark-sweep 均可跑）
nogc_oom_controlled       14:29:21  // 阶段:A(`--gc=none` 可跑;本文件不 import "gc")
nogc_oom_small_block      14:37:31  // 阶段:A(...)
nogc_oom_alloc_zero       14:28:05  // 阶段:A(...)
nogc_oom_align_16         14:26:34  // 阶段:A(...)
nogc_oom_adjacent_no_overlap 14:37:31 // 阶段:A(...)
nogc_oom_no_free_in_none  14:30:36  // 阶段:A(...)
```

**27/27 都标了阶段,且全部是阶段 A**(与 §4.2 的数量对账一致)。
标注风格有 3 种写法(带空格 `阶段 A`、紧凑 `阶段:A`、`**阶段 A**`),
但**没有一条漏标**。

---

## 5. 另外两个边界观察(非派单要求,但与边界相关)

### 5.1 `build/agent-b01/cover_check.cpp` —— 一个 `.cpp` 出现在 `build/` 下

```
build\agent-b01\cover_check.cpp    34676 bytes  2026/10/1 14:13:36
build\agent-b01\cover_check.exe   460779 bytes  2026/10/1 15:22:32
```

文件头自述由 `test/verify_escape_summary.py` 的 `build_cover_check()` 编译
(`cover_check.cpp:4-7`),即 **B01 线的在制品**,不是 wave1 越界。
`.gitignore` 第 1 行 `build/` 覆盖了它,没进版本库。

**但它是一个真实副作用:** 这个 exe 是 15:22:32 编译的,而 `verify_escape_summary.py`
在 08:55 就改了 241 行 —— 也就是说 B01 线的门禁产物和它的脚本版本**不同步**
(脚本 08:55,exe 15:22,exe 更新,所以方向上没问题;但如果有人在 08:55~15:22 之间
跑过一次,拿到的是旧 exe 的结论)。**我没有验这条**(属于 B01 线的验收范围),
只标出这个时间差供 B01 验收线注意。

### 5.2 `git reflog` —— 无 wave1 期间的 git 写操作痕迹

```
> git reflog -15
bf38222 HEAD@{0}: commit: WIP 快照: B0 批次 + B1/B2/B3 并行中的状态   2026-10-01 08:26:46
be191d0 HEAD@{1}: checkout: moving from ... to ai/20261001-snapshot-b0
... (更早的都是 wave1 之前)
> git stash list
(空)
```

最新一次 commit 是 `bf38222`,时间 `2026-10-01 08:26:46`,**早于 wave1(14:06)**。
stash 为空。**wave1 期间没有任何 commit / stash / reset / checkout** ——
与禁令一致,实测通过。

---

## 6. 结论汇总

### 实测通过

1. **禁令文件零改动。** 已跟踪改动恰好 4 个,与已知清单一致,**无第 5、第 6 个**。
2. **`interpreter/**` 零改动。** `git status --porcelain -- interpreter` 输出为空,
   且 13:45:17 之后该目录下无任何文件被写过。
3. **`test/run_all_expected.py` 与 `tools/ci_check.py` blob 级未变**,
   mtime 均早于 wave1。
4. **已跟踪的 166 个 `.eko` 与 76 个 `.expected` 零改动**
   (`.expected` 逐个 `hash-object` vs HEAD,`differing = 0`)。
5. **`test/nogc_lifetime_*` 零改动。**
6. **基线 exe 完好。** sha256 与 `{BL_SHA}` 一致;`interpreter/ekoc.exe` 与基线
   **字节完全相同、mtime 完全相同(13:45:17.7564797)**;全仓 13:45:17 之后
   无任何 `.obj`/`.o`。**整轮 16 条线的结论不作废。**
7. **27 个新 `.eko` 27/27 落在方案 §2 命名表内**,零重名覆盖既有文件。
8. **27 个新用例 27/27 都有配对 `.expected`**(§0.2 硬约束成立)。
9. **27/27 头部都标注了阶段。**
10. **仓库外溢为零。** 除 `test/` 与 `doc/` 外无任何新增/修改文件。
11. **wave1 期间无 git 写操作**(reflog 最新 commit 08:26,stash 空)。

### 实测不通过 / 存在的问题

1. **`test/.expected-manifest.json` 缺 14 条**(`nogc_eq_*` 8 个 + `nogc_oom_*` 6 个)。
   - **机制已查明:100% 并行写入的时间顺序。** 清单生成于 14:18:57,
     这 14 份 `.expected` 落地于 14:22~15:03。交叉验证双向都空
     (清单前的 89 个全在、清单后的 14 个全不在)—— 是单次快照,不是选择性遗漏。
   - **`verify_expected_manifest.py` 当前实测 `EXITCODE = 2`,报 14 条 P0。**
   - **漏洞(实测复现):`--update` 可以把一份「与 `.eko` 毫无关系的错误输出」
     登记成合法,之后校验 `EXIT=0`。** `cmd_update()` 不做任何内容校验,
     只按磁盘重算哈希。孤儿基线有自检兜住(实验 1),**自洽的错基线兜不住**(实验 2)。
   - **且校验器没接进门禁**(`ci_check.py` / `run_all_expected.py` 里搜不到任何引用),
     那 14 条 P0 目前**不会自动发生**,只是「记得去跑才看到」。
2. **`doc/b42-mode-assert-spec.py` 落位错误。** 可执行 Python 躺在 `doc/`;
   名字 `b42`(B4.2 维度 6)与内容(模式断言 = B4.0.3/B4.3)对不上;
   **它 docstring 里给的自检命令是坏的**(下划线 vs 连字符,实测 `EXIT=2`);
   **全仓零引用** —— `run_gc_matrix.py` 自己实现了同一套契约,接收方没接。

### 只是分析(未实测)

- `nogc_root_gc_parity` 提前从阶段 B 升到阶段 A 的**合理性**。我核实了
  它在方案 §2 的表里、有书面论证、头部标注完整,但**没有独立实测**它的判据
  是否真的不依赖逃逸分析(那是它自己声称的)。这是方案作者的裁决事项。
- 33 份新 `.expected` 的**内容正确性**。派单把「是不是真手写且正确」列为验收核心,
  但那是 golden 内容验收线的职责,不是边界线。我的职责范围内只能确认:
  它们**存在**、**成对**、**没覆盖任何既有基线**、**14 份已进清单校验器的视野但清单未跟上**。
  内容对错**我没验**。

### 没验

- `build/agent-b01/cover_check.cpp` / `.exe` 与 `verify_escape_summary.py`
  版本是否同步(B01 线的范围)。
- `tools/ci_check.py --quick` 的 300 秒超时(V5 线已有报告 `doc/b04-v5-ci-check-timing.md`,
  我未复核其数字)。
- `run_gc_matrix.py` 骨架的实际可运行性(B4.0.3 线的范围)。
- 11 份 `.md` 报告里引用的所有实测数字。**本报告的所有数字都来自我自己的命令输出,
  没有引用任何一条线的自报数字。**

---

## 7. 复现本文全部实测的命令清单

```powershell
$ek = 'D:\project\litematica-preview\ekolang'
$env:EKO_BIN = "$ek\build\baseline\ekoc.exe"
Set-Location $ek
$g = 'D:\cangku\Git\cmd\git.exe'

# §1 禁令
& $g -C $ek diff --stat
& $g -C $ek status --porcelain -uall
& $g -C $ek status --porcelain -- interpreter tools test/run_all_expected.py tools/ci_check.py
& $g -C $ek hash-object test/run_all_expected.py ; & $g -C $ek rev-parse HEAD:test/run_all_expected.py
& $g -C $ek hash-object tools/ci_check.py ; & $g -C $ek rev-parse HEAD:tools/ci_check.py
foreach ($f in (& $g -C $ek ls-files -- 'test/*.expected')) {
  if ((& $g -C $ek hash-object $f) -ne (& $g -C $ek rev-parse "HEAD:$f")) { "DIFFERS $f" }
}
& $g -C $ek stash list ; & $g -C $ek reflog -15

# §2 基线 exe
(Get-FileHash "$ek\build\baseline\ekoc.exe" -Algorithm SHA256).Hash
(Get-FileHash "$ek\interpreter\ekoc.exe"  -Algorithm SHA256).Hash
Get-Content "$ek\build\baseline\SHA256.txt"
Get-ChildItem "$ek\interpreter" -Recurse -File | ? LastWriteTime -gt (Get-Date '2026-10-01 13:45:17')
Get-ChildItem $ek -Recurse -Include *.obj,*.o -File | ? LastWriteTime -gt (Get-Date '2026-10-01 13:45:18')

# §3 清单
python test\verify_expected_manifest.py ; $LASTEXITCODE
#   §3.3 的两个沙箱实验见正文,均在 %TEMP%\opencode\ 下,已删除

# §4 用例面
Get-ChildItem "$ek\test" -Filter *.eko -File | ? LastWriteTime -gt (Get-Date '2026-10-01 13:50') | % BaseName
Get-ChildItem "$ek\test" -Filter *.expected -File | Measure-Object
```
