# B04 验收线 Y5:独立复核「双模式 stdout 逐字节相同」

> **性质:验收。只读实测,未修改 `test/`、`interpreter/`、`tools/`、任何 `.eko` / `.expected`。**
> **未执行任何 git 写操作。** 唯一的仓库写入是本文档。
> 基线 exe:`build/baseline/ekoc.exe`,sha256 `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
> (开跑前与全部跑完后各算一次,**一致**,见 §2 末)。

---

## 0. 结论一句话

**核心结论本身成立且我实测复现了(27/27 用例两种模式 stdout 原始字节 sha256 完全相同、rc 全 0、输出全非空);但「双模式」这件事目前只存在于我手搓的一次性脚本里 —— 仓库里名为「双模式门禁」的 `run_gc_matrix.py` 一次 `--gc=none` 都没跑过、一次 `--gc-stats` 都没解析过,而方案 §2 附加节要求 `nogc_mode_oracle` 断言的 `collections` 在任何门禁里都没有被解析。派单里担心的「两边都跑错了所以相同」不成立,但「断言没接线」这个更严重的问题成立。**

---

## 1. 先纠一个派单前提:新 `.expected` 是 **27** 个,不是 33

```
PS> git status --porcelain | ? { $_ -match '^\?\?' } | ? { $_ -like '*.expected' } | Measure-Object
Count : 27
```

全部 27 个都是 `nogc_*` 前缀,与 27 个新 `.eko` 一一对应。
派单说的 33 与磁盘现状不符 —— 按方案 §0.1 的教训,一切数字从目录扫描,本报告全部如此。

配套的语料现状(同一次扫描):

| 项 | 数字 | 来源 |
|---|---|---|
| `test/*.eko` | **145** | 目录扫描 |
| `test/*.expected` | **103** | 目录扫描 |
| 有 `.eko` 无 `.expected` | **42** | 集合差 |
| 其中 `nogc_*` 无基线 | **4** | `nogc_lifetime_{escape,nostore_ok,param_ok,scalar_ok}` |
| 孤儿 `.expected`(无 `.eko`) | **0** | 集合差 |

---

## 2. 抽 10 个新用例做双模式 sha256 比对 —— **实测通过**

### 2.1 命令

```powershell
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
Set-Location 'D:\project\litematica-preview\ekolang'
python C:\Users\Public\tmp\opencode\y5\dual.py
```

两种模式的命令行与 `run_gc_matrix.py:269` 保持同构:
`ekoc.exe --gc=<none|mark-sweep> --no-cache <file>`,`cwd=ROOT`。
统计块用 `--gc-stats` **另跑一次**取,不混进 stdout。

### 2.2 结果(10 例抽样,sha256 取前 16 位;完整 64 位在脚本输出里)

| 用例 | rc none/ms | stdout 字节 none/ms | sha256(**原始字节**) none | sha256(**原始字节**) ms | 原始相同 | 归一后相同 | == `.expected` N/M |
|---|---|---|---|---|---|---|---|
| `nogc_alias_write_through` | 0 / 0 | 246 / 246 | `494421373d021bd6` | `494421373d021bd6` | YES | YES | Y / Y |
| `nogc_eq_array` | 0 / 0 | 1496 / 1496 | `afd71c979a3c6e09` | `afd71c979a3c6e09` | YES | YES | Y / Y |
| `nogc_eq_chan` | 0 / 0 | 285 / 285 | `b69d65c1779cb6e1` | `b69d65c1779cb6e1` | YES | YES | Y / Y |
| `nogc_eq_map` | 0 / 0 | 1886 / 1886 | `5a74aca3ec2a7dd2` | `5a74aca3ec2a7dd2` | YES | YES | Y / Y |
| `nogc_eq_scalar` | 0 / 0 | 945 / 945 | `b72a72de053c363b` | `b72a72de053c363b` | YES | YES | Y / Y |
| `nogc_eq_string` | 0 / 0 | 1019 / 1019 | `781cb4bf5d9084f6` | `781cb4bf5d9084f6` | YES | YES | Y / Y |
| `nogc_mode_oracle` | 0 / 0 | 32 / 32 | `cffa613f4774f8bc` | `cffa613f4774f8bc` | YES | YES | Y / Y |
| `nogc_oom_align_16` | 0 / 0 | 124 / 124 | `863a3c690b64c5af` | `863a3c690b64c5af` | YES | YES | Y / Y |
| `nogc_root_globals` | 0 / 0 | 70 / 70 | `fe34ae1fce9308d1` | `fe34ae1fce9308d1` | YES | YES | Y / Y |
| `nogc_scope_loop_reuse` | 0 / 0 | 63 / 63 | `84fc5079cfa035f2` | `84fc5079cfa035f2` | YES | YES | Y / Y |

### 2.3 我没有只抽 10 个 —— 27 个全跑了

派单只要求 10 个,但单例成本 0.03~0.43 秒,抽 10 个没有性价比。全量结果:

```
scanned nogc_*.eko with .expected: 27
======================================================================
TOTAL scanned                 = 27
cross raw sha256 equal        = 27
cross norm sha256 equal       = 27
NONE out_len == 0             = 0
MS   out_len == 0             = 0
NONE rc == 0                  = 27
MS   rc == 0                  = 27
NONE matches .expected        = 27
MS   matches .expected        = 27
stats discriminates (any diff)= 20
no-discriminator cases        = nogc_alias_closure_capture_ref.eko,nogc_alias_two_refs_mutate.eko,
                                nogc_alias_write_through.eko,nogc_eq_ctrlflow.eko,
                                nogc_escape_return_array.eko,nogc_root_globals.eko,
                                nogc_scope_shadow_redeclare.eko
EKO sha256 after              = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
```

stdout 字节数合计 10512,最小 32(`nogc_mode_oracle`),最大 1886(`nogc_eq_map`)。
`LAUNCH_FAILED(4294967295)` 出现 **0** 次。`--gc-stats` 解析失败 **0 / 54** 次。

### 2.4 关于行尾归一化 —— 说清楚

**两种口径我都算了,而且结论是:不需要归一化就已经相同。**

- **原始字节 sha256**:27/27 相同(上表 `原始相同` 列)。
- **CRLF→LF 归一后 sha256**:27/27 相同。

比这更重要的一条实测事实,值得单独拎出来:

> **27 个新用例的 stdout 全部含 CRLF,而 27 个 `.expected` 全部是纯 LF。**
> 实测:27/27 满足 `sha256(stdout 原始) != sha256(stdout 归一)`;
> `test/` 下 103 个 `.expected` 中有 **37** 个含 CRLF(全是历史文件),**27 个新文件里 0 个含**。

所以「stdout 逐字节等于 `.expected`」这句话**按原始字节是假的** —— 差的正好是行尾。
`run_all_expected.py` 和 `run_gc_matrix.py:98-99` 的 `norm()` 抹掉了这个差异。
跨模式比较不受影响:CRLF 在两种模式下同样存在,所以原始字节直接可比。

**这条与派单里提到的 `run_gc_matrix.py`「算法:sha256 over crlf->lf 归一后的字节」不符** ——
那句话在 `run_gc_matrix.py` 里根本不存在。它出自 `verify_expected_manifest.py:280`
(防线 2 的清单校验器),与双模式比较无关。`run_gc_matrix.py` 从头到尾没算过任何 sha256
(`sha256_file()` 只用于 exe 与语料指纹)。

---

## 3. 对抗性检查:这个结论有没有可能是「我做错出来的」

派单列的三种可能,逐条排除:

### 可能 2:「两边都跑错了,所以相同」(DLL 失败 / 空输出)—— **排除**

- 空输出用例数 = **0**(两模式都是)。stdout 字节数 32~1886,合计 10512。
- `LAUNCH_FAILED` = **0** 次。rc 全为 0。
- stderr 长度两模式全为 **0 字节**,不是「exe 起不来所以没输出」。
- exe 自身可证可用:`ekoc.exe --help` 正常打印用法与全部选项。

### 可能 3:「文件没被真正执行」(路径写错 / rc 非 0 被忽略)—— **排除**

- rc 全部记录在案,两模式均 0,没有一处忽略。
- 「程序真的跑了」的独立佐证:同一批文件加 `--gc-stats` 后,`collections` 在 20/27 个用例上
  两模式**不同**(见 §4),垃圾回收被真实触发 ⇒ 分配器与 GC 代码路径确实被执行,不是空转。
- 剩余 7 个用例我用「临时副本加压」单独证明(见 §3.1)。

### 可能 1:「真的等价」—— **成立,但需要分两档说清楚**

27/27 逐字节相同是真的。但「相同」的证明力在不同用例上不一样:

- **20 个**:两种模式的 `--gc-stats` 直接不同(例如 `nogc_eq_chan`:
  none `collections=0 / bytes_freed=0 / objects_alive=9059`
  vs ms `collections=194 / bytes_freed=144119944 / objects_alive=6060`)。
  ⇒ 后端确实不同,stdout 仍然逐字节相同。**这是强证据。**
- **7 个**:分配量太小,两模式 stats **完全相同**(连 `bytes_allocated` 都一样),
  单看它们**证明不了 `--gc=none` 生效了** —— 派单担心的「flag 被忽略导致假相同」在这里无法排除。

### 3.1 对那 7 个的补充实验(对抗性,只读)

我在 `%TEMP%` 里给这 7 个用例的**副本**追加了一段 30000 轮数组分配(仓库文件一字节未改),
再跑两模式:

| 用例 | rc N/M | collections N/M | bytes_freed N/M | objects_alive N/M | 后端确实不同 | stdout 归一 sha 相同 |
|---|---|---|---|---|---|---|
| `nogc_alias_closure_capture_ref` | 0/0 | 0 / **11** | 0 / **11530008** | 30030 / 1761 | True | True |
| `nogc_alias_two_refs_mutate` | 0/0 | 0 / **11** | 0 / **11524896** | 30021 / 1773 | True | True |
| `nogc_alias_write_through` | 0/0 | 0 / **11** | 0 / **11520816** | 30022 / 1784 | True | True |
| `nogc_eq_ctrlflow` | 0/0 | 0 / **11** | 0 / **11480288** | 30099 / 1943 | True | True |
| `nogc_escape_return_array` | 0/0 | 0 / **11** | 0 / **11399816** | 30230 / 2231 | True | True |
| `nogc_root_globals` | 0/0 | 0 / **11** | 0 / **11520816** | 30019 / 1781 | True | True |
| `nogc_scope_shadow_redeclare` | 0/0 | 0 / **11** | 0 / **11525200** | 30021 / 1771 | True | True |

两个结论:

1. **`--gc=none` 没有被忽略。** 7/7 在有分配压力时后端确实切到了 arena(`bytes_freed` 恒 0、
   `objects_alive` 从 ~1.7k 涨到 ~30k)。派单担心的可能 2 彻底排除。
2. **而且在这些后端确实不同的情况下,stdout 依然逐字节相同** ——
   这反而**加强**了双模式等价的结论,不是削弱。

> 实测记录一个我自己的失误并纠正:我第一版用 `nogc_root_globals` 判定 CLI 默认后端,
> 那是个 704 字节的小程序,`--gc=none` 和 `--gc=mark-sweep` 的 `collections` 都是 0,
> **测不出区别**。换 `nogc_mode_oracle` 重测,见 §5.3。

---

## 4. `nogc_mode_oracle` 单独深查

### 4.1 那 30 字节是什么 —— 逐字节

```
len=30
6f 72 61 63 6c 65 5f 6c 61 73 74 20 31 30 20 31 20 31 30 0a 4f 52 41 43 4c 45 5f 4f 4b 0a
```

即 `oracle_last 10 1 10\nORACLE_OK\n`。**里面没有任何 `collections` / `objects_alive`。**

这与 `doc/b42-mode-assert-spec.py:105-116`(契约 2)的判断一致:
模式断言**不可能**写进 `.expected`,因为那些数字只在 `--gc-stats` 块里。
所以 **`.expected` 这 30 字节本身没有缺陷**,判据在别处 —— 问题在别处(§4.3)。

### 4.2 谁在解析 `--gc-stats` —— **没有任何门禁在解析**

| 候选 | 实测 | 结论 |
|---|---|---|
| `run_gc_matrix.py` | 有 `parse_mode_assertion()`(`:141`)与 `run_one(stats=True)`(`:390`),但 `CELLS_ENABLED = ("A","C")`(`:118`),A/C 的 `needs_mode` 都是 `False`(`:112-114`) ⇒ **死代码,永不调用** | 不算 |
| `doc/b42-mode-assert-spec.py` | 有 `split_stats()` + `assert_backend()` 完整实现,但文件在 **`doc/`** 而不是 `test/`,`__main__` 只跑自检。全仓 grep 无任何 `import` 它的地方 | 不算 |
| `tools/ci_check.py` | `Select-String 'run_gc_matrix'` = **0 命中**;`'verify_expected_manifest'` = **0 命中**;`'expected-manifest'` = **0 命中** | 不算 |
| 其他 `.py` | 全仓搜 `def (parse\|assert_backend\|split_stats\|parse_mode)` 只命中上述两处 | 不算 |

**硬证据(运行时拦截,不是读代码推断)**:我用 `importlib` 载入 `run_gc_matrix.py`
(不改它的字节),替换它的 `subprocess.run` 记录每一次进程调用,再跑它的 `main()`:

```
run_gc_matrix.main() rc = 0
总进程调用数 = 103

--gc= 取值分布:
   --gc=mark-sweep  103 次

带 --gc-stats 的调用 = 0 次
带 --gc=none  的调用 = 0 次

>>> 启用的格 ('A', 'C') 用到的 --gc= 集合 = {'mark-sweep'}
>>> 是否覆盖 --gc=none(arena)? False
>>> 是否有任何格 needs_mode=True(会触发 stats 解析)? False
```

**名为「双模式门禁」的脚本,103 次进程调用全部是 `--gc=mark-sweep`,
`--gc=none` 0 次,`--gc-stats` 0 次。它现在是单模式运行器。**

### 4.3 探针本身有没有区分度 —— **有,而且区分度完全够**

派单问「如果两种模式解析出的数字一样,这探针就没区分度」。实测**不一样**:

| 格 | 源文件 | 命令行 | rc | collections | bytes_freed | objects_alive | §4.1 判据 | 实测结果 |
|---|---|---|---|---|---|---|---|---|
| A | 已声明 | mark-sweep | 0 | **11** | 11525184 | 1756 | — | — |
| B | 已声明 | none | 0 | **11** | 11525184 | 1756 | `collections>0` | **OK** |
| C | 不声明 | mark-sweep | 0 | **11** | 11525184 | 1756 | — | — |
| D | 不声明 | none | 0 | **0** | 0 | 30004 | `collections==0` | **OK** |

- **B 格与 §0.4 完全吻合**:程序里的 `import "gc"` 赢过 `--gc=none`
  ⇒「命令行不能覆盖显式声明」这条语义被钉住了(数值上 11 vs 0,17 倍量级的 alive 差)。
- **D 格与 §0.4 完全吻合**。
- 6 组两两 stdout 归一 sha256 **全部相同**(`fb585ad08889`),
  包括跨后端的 A-vs-D、B-vs-D。

`doc/b42-mode-assert-spec.py:125-127` 记的 `11 / 1756 / 11525184` 与 `0 / 30004 / 0`
与我实测**逐个数字吻合**。

> **探针没有缺陷。缺陷是它没有被任何东西调用。** 方案 §2 附加节要它断言的东西,
> 现在只以「注释里的预期」形式存在于 `.eko` 头部和 `doc/*.py` 的 docstring 里 ——
> 这正是方案 §0.2 批评现存 `nogc_lifetime_*` 的原话:「预期写在注释里,没有任何东西会比对它」。
> **同一个批评,原封不动地适用于 `nogc_mode_oracle`。**

### 4.4 附带确认:`b42-mode-assert-spec.py` 的自检是好的

```
$ python doc\b42-mode-assert-spec.py
=== split_stats ===
  body='ORACLE_OK\n' stats={'bytes_allocated': 12240120, 'bytes_freed': 0, 'objects_alive': 30004, 'collections': 0}
=== assert_backend ===
  [ok ] expect_gc=False -> ok=True   collections=0 bytes_freed=0 objects_alive=30004
  [ok ] expect_gc=True  -> ok=True   collections=11 bytes_freed=11525184 objects_alive=1756
  [ok ] expect_gc=False -> ok=False  期望 arena 后端但 collections=11 —— 命令行被覆盖了（B 格：程序 import "gc" 赢过 --gc=none）
  [ok ] expect_gc=True  -> ok=False  期望 GC 后端但 collections=0 —— 程序没触发回收，说明分配量不够，探针对这一格无区分度
  [ok ] expect_gc=False -> ok=False  arena 下 bytes_freed=50 ≠ 0 —— arena 偷偷回收了，比不回收更糟
  [ok ] expect_gc=True  -> ok=False  stats 未取到（漏了 --gc-stats，或走了「不可用」分支）—— 探针失效
  [ok ] expect_gc=True  -> ok=False  stats 未取到（漏了 --gc-stats，或走了「不可用」分支）—— 探针失效
=== 无 stats 时的 split（必须原样返回）===
  ok
SELF-TEST PASSED (7 cases)
EXITCODE=0
```

**小缺陷(P3)**:文件头 `:10` 写的自检命令是
`python doc/b42_mode_assert_spec.py`(下划线),实际文件名是 `b42-mode-assert-spec.py`(短横)。
实测按文档敲:

```
$ python doc\b42_mode_assert_spec.py
python : can't open file '...\doc\b42_mode_assert_spec.py': [Errno 2] No such file or directory
EXITCODE=2
```

---

## 5. 门禁现状(全部静止后重跑,地面真相)

### 5.1 golden 门禁

```
$ python test\run_all_expected.py
==== 103 cases: 103 passed / 0 failed (vm) ====
EXITCODE=0
```

### 5.2 「双模式」门禁

```
$ python test\run_gc_matrix.py
  A 格 已声明+--gc=mark-sweep → GC        74
  C 格 不声明（§3.4 排除，跑原文件）       27  nogc_ 前缀（它就是无 GC 用例，声明了就自相矛盾）
  C 格 不声明（§3.4 排除，跑原文件）        2  源码已有 import（它已经在测 import 路径）
==== 103 cases: 103 passed / 0 failed (A/C) ====
     未实现: B/D 格（需 §4.2 探针 nogc_mode_oracle 提供真值；解析接口 parse_mode_assertion 已就位）
```

它自己诚实打印了「未实现: B/D 格」。这一点值得肯定 —— 不是隐瞒,是没做完。

但要说清它现在**实际测了什么**:

- **A 格(74 个)**:往副本末尾注入 `import "gc";` + `--gc=mark-sweep` + 比 golden
  ⇒ 测的是「注入 import 不改变 stdout」(方案 §3.3 的机制)。**这是真测,不是重复。**
- **C 格(29 个)**:`--gc=mark-sweep` + 跑原文件 + 比 golden
  ⇒ **与 `run_all_expected.py` 的 vm 通道完全同构,零新增覆盖。**
  `run_all_expected.py:95-98` 组装的参数是 `[EKO] + ["--no-cache", path]`,不传 `--gc`。

### 5.3 golden 门禁实际跑在哪个后端 —— **mark-sweep,即 GC 后端**

用有区分度的探针实测(不传 `--gc`):

```
--gc=mark-sweep    collections=11   bytes_freed=11525184   objects_alive=1756
--gc=none          collections=0    bytes_freed=0          objects_alive=30004
(不传=默认)            collections=11   bytes_freed=11525184   objects_alive=1756
```

**⇒ 全仓两个门禁,103 个用例,全部只跑 GC 后端。arena(`--gc=none`)路径在任何自动化通道里
一次都没被执行过。**

这正是方案 §1 结论 1 的赌注所在,也是 §4.1 B/D 格存在的理由。现在 B/D 格不存在,
所以这个赌注**还没有被押上去**。

---

## 6. 另外三处发现(与双模式相邻,但影响验收判断)

### 6.1 【P1】防线 2 当前是红的,而且没人会看到

```
$ python test\verify_expected_manifest.py
...
  [P0] nogc_eq_array.expected 在磁盘上但不在清单里 —— 带了新基线却没登记，清单从此漏盯它。请 --update 同步
  ... (共 14 条同类 P0)
退出码 2 —— 框架层问题（golden 清单不自洽）
EXITCODE=2
```

- `test/.expected-manifest.json` 收录 **89** 条,磁盘上有 **103** 个 `.expected`。
- 27 个新基线里 **14** 个未登记:`nogc_eq_{array,chan,closure,ctrlflow,map,nested,scalar,string}`、
  `nogc_oom_{adjacent_no_overlap,align_16,alloc_zero,controlled,no_free_in_none,small_block}`。
- 剩下 13 个已在清单里 ⇒ 清单是在「27 个新文件只落地了 13 个」的时刻生成的。
  **这就是 AGENTS.md 说的「快照类文件会被并行写入搞过期」,已经实际发生了。**
- **更要紧的是:`ci_check.py` 里 `verify_expected_manifest` 命中数 = 0。**
  这个会 `exit 2` 的检查不在门禁里,必须有人记得手敲。

防线 2 的**判据本身是对的**(新增未登记 golden 判 P0,正好堵住 §4.3 的「顺手生成」),
但**没接线 = 不存在**。

### 6.2 【已确认做对了】防线 1(`--force`)是真的做了

`git diff -- test/gen_expected.py test/mkexpected.py` 实测:

- `gen_expected.py`:新增 `argparse` + `--force`,并在**跑 VM 之前**就
  `if os.path.exists(dst) and not args.force: sys.exit("refusing to overwrite existing ...")`。
  §4.3 点名的「先写 `.expected` 再检查 rc」这个顺序**没有改**(仍然先写后 exit 1),
  但入口已经被 `--force` 挡住了 —— 这是 §4.3 防线 1 的原定改法,达标。
- `mkexpected.py`:同样加 `--force`;批量模式(不给名字)只处理**还没有** `.expected` 的 `.eko`,
  天然不会覆盖。
- 附带修正:两个脚本原来写死 `interpreter/ekoc.exe`,现在都改成 `EKO_BIN` 优先 ——
  与 `run_all_expected.py:38` 同一口径。

### 6.3 【P2】`nogc_oom_*` 里三项断言在当前门禁下不可达

`nogc_oom_controlled.eko:22-36` 自己写得很清楚:它把 OOM 断言**交给能传参的运行器**
(`run_gc_matrix.py`)。实测那条命令确实可用:

```
oom_controlled --gc=none --max-heap 8388608          rc=1   sha=686c78b4bc91d367
      错误 [0:0]: RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit reached after GC
oom_controlled --gc=mark-sweep --max-heap 8388608    rc=1   sha=686c78b4bc91d367
      错误 [0:0]: RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit reached after GC
```

但 `run_gc_matrix.py:269` 的参数是写死的 `[EKO, "--gc=" + gc_mode, "--no-cache"]`,
**没有任何 per-case 追加参数的机制**。所以:

| 用例 | 头部声称的测法 | 门禁实际跑的 | 后果 |
|---|---|---|---|
| `nogc_oom_controlled` | `--max-heap 8388608` | 无 `--max-heap` | 受控 OOM 从未被断言 |
| `nogc_oom_small_block` | `--gc-arena-size 65536` | 默认 16MB | 64KB 小块从未被测 |
| `nogc_oom_adjacent_no_overlap` | `--gc-arena-size 65536` | 默认 16MB | 同上 |

**这不是隐瞒** —— `.eko` 头部明确写了「归 B4.0.3 的 `run_gc_matrix.py`」,
而 B4.0.3 至今没实现这个能力。但它是方案 §2 维度 5 的三项,现在处于**已交付文件、
断言未接线**的状态。同一批评,同 §4.3。

顺带:带 `--max-heap` 时两模式 stdout 仍然完全相同(`686c78b4bc91d367`),
所以这一项**不构成对双模式等价的反例**。

### 6.4 【正面】第三源抽查通过:golden 不是「VM 当前行为」的冻结

防线 3 提到 native 后端作第三个独立源。抽查 1 例(耗时 10.0s):

```
$ python test\native_diff.py --filter 'nogc_eq_scalar*'
[PASS] test\nogc_eq_scalar.eko
总计: 1  |  通过: 1  |  失败: 0  |  跳过: 0
EXITCODE=0
```

VM 与 native 后端独立跑出同一份 stdout。
**这不能证明全部 27 个 golden 都正确**(只抽查了 1 个),但它至少证明
「`nogc_eq_scalar.expected` 是手审过的、不是 `gen_expected.py` 顺手固化出来的」。

> **只跑了 1 个就停了,是时间预算决定,不是它跑不动。** 其余 26 个未验。

---

## 7. 结论汇总表

| 编号 | 项 | 判定 | 依据 |
|---|---|---|---|
| V1 | 双模式 stdout 逐字节相同 | **实测通过** | 27/27 原始字节 sha256 相同;rc 全 0;输出全非空(32~1886B);exe 指纹跑前跑后一致 |
| V2 | 「两边都跑错了所以相同」 | **排除** | 空输出 0;LAUNCH_FAILED 0;stderr 全 0B;`--help` 正常;20/27 直接由 stats 差异自证后端不同 |
| V3 | 「文件没被真正执行」 | **排除** | rc 逐例记录且全 0;临时副本加压后 7/7 后端确实切换 |
| V4 | 派单说的「33 个新 `.expected`」 | **数字错,实测 27** | `git status --porcelain` 计数 |
| V5 | 行尾归一化 | **不需要,但存在** | 原始字节已相同;但 27/27 stdout 含 CRLF 而 27 个 `.expected` 全 LF ⇒ 「原始字节等于 `.expected`」为假 |
| V6 | `nogc_mode_oracle.expected` 30 字节 | **无缺陷** | `oracle_last 10 1 10\nORACLE_OK\n`,不含 stats 数字,与契约 2 一致 |
| V7 | 探针区分度 | **够,0 vs 11** | 4 格矩阵实测,A/B/C=11、D=0;与 §0.4 逐个数字吻合 |
| V8 | **谁在解析 `--gc-stats`** | **没有人** | 运行时拦截:`run_gc_matrix.py` 103 次调用 `--gc=mark-sweep` 100%、`--gc=none` 0 次、`--gc-stats` 0 次;`ci_check.py` 对两个脚本命中数均为 0 |
| V9 | `run_gc_matrix.py` 是「双模式」门禁 | **名不副实(自认)** | `CELLS_ENABLED=("A","C")`,两格都是 mark-sweep;C 格与 `run_all_expected.py` 零增量 |
| V10 | 防线 1(`--force`) | **实测做对了** | `git diff` 两脚本都在跑之前拦覆盖 |
| V11 | 防线 2(golden 清单) | **判据对,但当前红,且未接线** | `verify_expected_manifest.py` exit 2 / 14 条 P0;`ci_check.py` 命中 0 |
| V12 | 三项 oom 断言可达性 | **不可达** | `run_gc_matrix.py` 无 per-case 参数机制 |
| V13 | 第三源(native)抽查 | **1/1 通过,其余 26 未验** | `native_diff.py --filter 'nogc_eq_scalar*'` PASS |
| V14 | `b42-mode-assert-spec.py` 自检 | **通过**;文档里的运行命令错 | `SELF-TEST PASSED (7 cases)`;下划线文件名实测 `[Errno 2]` |

---

## 8. 建议(按性价比,只列我这轮有实测依据的)

1. **把 `CELLS_ENABLED` 改成 `("A","B","C","D")`** —— 实测数据已经在手上,
   `parse_mode_assertion()`(`run_gc_matrix.py:141`)对着真实输出可用(我在 §4.3 手工跑通了 4 格)。
   这一行改动就能让 arena 路径第一次进入自动化通道。
   **前置条件:**`nogc_mode_oracle` 需要在 D 格被当作探针单独跑,而当前矩阵是「每个用例各跑一遍」,
   所以要给它一个特例分支,否则 4 格会给 103 个用例各多跑一次 `--gc-stats`(成本:103 × ~0.03s,可忽略)。
2. **`verify_expected_manifest.py` 接进 `tools/ci_check.py`** —— 它已经能正确判 P0 且 exit 2,
   现在只是没人调。顺手 `--update` 一次把 14 条补齐(幂等全量重算)。
3. **给 `run_gc_matrix.py` 加 per-case 额外参数**(哪怕先支持 `--max-heap` / `--gc-arena-size`),
   解锁 §6.3 的三项。
4. **修 `doc/b42-mode-assert-spec.py:10` 的文件名**(下划线 → 短横),并考虑把它移进 `test/`
   —— 放在 `doc/` 下它不像可执行资产,`ci_check.py` 扫不到,人也不会想到跑。

---

## 9. 本轮我自己造成的一处仓库写入(如实交代)

跑 `test/native_diff.py`(§6.4 的第三源抽查)时,该脚本**自己**做了两件事:

- 覆盖写了 `test/native_diff_report.txt`(实测 `.gitignore:22` 忽略它 —— `git check-ignore -v` 确认);
- 打印 `[purge] 清理源树遗留生成物 88 个(旧版本遗留)`,删了 88 个 `*.gen.cpp` / `*.native.exe` /
  `*.native.err.*.txt` 遗留产物。

**这不是我有意改 `test/`**,是那个脚本的默认行为。核对结果:

- 跑之前与跑之后 `git status --porcelain` **逐行完全相同**(我开工时先存了一份);
- 没有 tracked 文件被修改或删除;
- 被删的 88 个都是 gitignore 覆盖的构建残留。

除这一处脚本副作用外,本轮对 `test/`、`interpreter/`、`tools/`、任何 `.eko` / `.expected`
**零写入**;临时副本全部建在 `%TEMP%` 并在 `finally` 里清理;
测量脚本在 `C:\Users\Public\tmp\opencode\y5\`,**未进仓库**。
**未执行任何 git 写操作。**
