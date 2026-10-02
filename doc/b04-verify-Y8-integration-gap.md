# B04 验收 Y8 —— 并行收口缺口定义与修复顺序

**结论:14 个 P0 的成因判断成立(实测 14/14 全部晚于清单快照),但"先跑 `--update` 再验收"是错的顺序;
更要紧的是 —— 四道防线里有两道对这 14 个文件实际是空的(防线 3 覆盖率 0、防线 4 完全未实现),
所以即使 `--update` 之后清单全绿,清单绿灯也不代表可信。**

我的职责是**定义缺口和顺序**,不是替 Y2 判定那 14 个 `.expected` 内容对不对。
下面每一条都区分「实测通过」「实测不通过」「只是分析」「没验」。

---

## 0. 本次实测环境(所有数字的来源)

```powershell
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
Set-Location 'D:\project\litematica-preview\ekolang'
```

`ekoc.exe` sha256 = `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
(与派单给定值一致;`run_gc_matrix.py:95` 硬编码的 `BASELINE_SHA256` 也一致)

**只读纪律遵守情况(自查)**:
- 未修改 `test/` 下任何文件、`interpreter/**`、`tools/**`、任何 `.eko` / `.expected`
- 未执行任何 git 写操作
- `test/.expected-manifest.json` **未被写入** —— 唯一一次 `--update` 语义模拟在
  `%TEMP%\opencode\update_sandbox` 的副本上做,跑完即删
- 新建文件只有本报告 `doc/b04-verify-Y8-integration-gap.md`
- 所有临时脚本/垫片在 `%TEMP%\opencode\`,已清理

---

## 1. 现状复现:exit=2,14 个 P0

```
$ python test\verify_expected_manifest.py
...
哈希比对:              89 / 103 一致
不一致:                0
未登记（磁盘有清单无）:14
僵尸条目（清单有磁盘无）:0
孤儿基线（有 .expected 无 .eko）: 0
...
框架层问题 (14)
  [P0] nogc_eq_array.expected 在磁盘上但不在清单里 —— 带了新基线却没登记，清单从此漏盯它。请 --update 同步
  [P0] nogc_eq_chan.expected ...
  [P0] nogc_eq_closure.expected ...
  [P0] nogc_eq_ctrlflow.expected ...
  [P0] nogc_eq_map.expected ...
  [P0] nogc_eq_nested.expected ...
  [P0] nogc_eq_scalar.expected ...
  [P0] nogc_eq_string.expected ...
  [P0] nogc_oom_adjacent_no_overlap.expected ...
  [P0] nogc_oom_align_16.expected ...
  [P0] nogc_oom_alloc_zero.expected ...
  [P0] nogc_oom_controlled.expected ...
  [P0] nogc_oom_no_free_in_none.expected ...
  [P0] nogc_oom_small_block.expected ...

退出码 2 —— 框架层问题（golden 清单不自洽）
EXIT=2
```

派单里的 14 个 P0 名单**逐条一致,一个不多一个不少**。

### 1.1 缺的 14 个具体清单(全部)

| # | 文件 | 归属线(按 `.eko` 命名推断) |
|---|---|---|
| 1 | `nogc_eq_array.expected` | eq 系列 |
| 2 | `nogc_eq_chan.expected` | eq 系列 |
| 3 | `nogc_eq_closure.expected` | eq 系列 |
| 4 | `nogc_eq_ctrlflow.expected` | eq 系列 |
| 5 | `nogc_eq_map.expected` | eq 系列 |
| 6 | `nogc_eq_nested.expected` | eq 系列 |
| 7 | `nogc_eq_scalar.expected` | eq 系列 |
| 8 | `nogc_eq_string.expected` | eq 系列 |
| 9 | `nogc_oom_adjacent_no_overlap.expected` | oom 系列 |
| 10 | `nogc_oom_align_16.expected` | oom 系列 |
| 11 | `nogc_oom_alloc_zero.expected` | oom 系列 |
| 12 | `nogc_oom_controlled.expected` | oom 系列 |
| 13 | `nogc_oom_no_free_in_none.expected` | oom 系列 |
| 14 | `nogc_oom_small_block.expected` | oom 系列 |

规律:**只有两个前缀受影响** —— `nogc_eq_*` 8 个 + `nogc_oom_*` 6 个。
其他新基线(`nogc_alias_*` 4 个、`nogc_root_*` 5 个、`nogc_scope_*` 2 个、
`nogc_escape_return_array`、`nogc_mode_oracle`,共 13 个)**全部已在清单里**。

---

## 2. 成因验证:14/14 全部晚于清单快照 —— **实测通过**

判断依据两条独立证据。

### 2.1 mtime 证据

清单文件 mtime:

```
manifest mtime : 2026-10-01 14:18:57.495
```

27 个新增(未 tracked)`.expected` 逐个对比清单快照时刻:

```
name                                 exp_mtime             eko_mtime             inmanifest  after_snapshot
nogc_alias_arena_adjacent.expected   10-01 14:11:48.525    10-01 14:11:08.470    True        no
nogc_alias_closure_capture_ref.exp   10-01 14:12:08.419    10-01 14:11:26.529    True        no
nogc_alias_two_refs_mutate.expected  10-01 14:11:48.525    10-01 14:08:46.071    True        no
nogc_alias_write_through.expected    10-01 14:11:48.524    10-01 14:08:46.071    True        no
nogc_eq_array.expected               10-01 15:03:39.603    10-01 15:03:26.813    False       YES
nogc_eq_chan.expected                10-01 14:22:48.545    10-01 14:21:39.216    False       YES
nogc_eq_closure.expected             10-01 14:22:40.855    10-01 14:17:47.797    False       YES
nogc_eq_ctrlflow.expected            10-01 14:22:32.535    10-01 14:13:41.357    False       YES
nogc_eq_map.expected                 10-01 15:03:39.650    10-01 15:02:32.720    False       YES
nogc_eq_nested.expected              10-01 14:22:32.535    10-01 14:13:24.647    False       YES
nogc_eq_scalar.expected              10-01 15:03:39.572    10-01 15:03:15.105    False       YES
nogc_eq_string.expected              10-01 15:03:39.696    10-01 15:02:56.821    False       YES
nogc_escape_return_array.expected    10-01 14:17:17.589    10-01 14:16:48.207    True        no
nogc_mode_oracle.expected            10-01 14:08:31.790    10-01 14:07:22.081    True        no
nogc_oom_adjacent_no_overlap.exp     10-01 14:33:14.766    10-01 14:37:31.672    False       YES
nogc_oom_align_16.expected           10-01 14:33:14.767    10-01 14:26:34.454    False       YES
nogc_oom_alloc_zero.expected         10-01 14:33:14.768    10-01 14:28:05.754    False       YES
nogc_oom_controlled.expected         10-01 14:33:24.132    10-01 14:29:21.240    False       YES
nogc_oom_no_free_in_none.expected    10-01 14:33:24.133    10-01 14:30:36.449    False       YES
nogc_oom_small_block.expected        10-01 14:33:24.132    10-01 14:37:31.672    False       YES
nogc_root_constants.expected         10-01 14:11:30.254    10-01 14:08:45.179    True        no
nogc_root_gc_parity.expected         10-01 14:11:30.255    10-01 14:11:03.302    True        no
nogc_root_globals.expected           10-01 14:08:31.790    10-01 14:07:49.604    True        no
nogc_root_string_intern.expected     10-01 14:11:30.254    10-01 14:09:29.658    True        no
nogc_root_survives_churn.expected    10-01 14:11:30.254    10-01 14:10:01.962    True        no
nogc_scope_loop_reuse.expected       10-01 14:16:31.969    10-01 14:16:13.915    True        no
nogc_scope_shadow_redeclare.expected 10-01 14:17:47.000    10-01 14:17:17.796    True        no

created AFTER manifest snapshot: 14 / 27
```

**14/14,精确等于缺的那 14 个。零例外。**
另外 13 个已登记的,全部早于快照 —— 说明清单确实把它们收进去了,
不是"碰巧登记了别的"。

反向证据(排除"清单根本没收全"的解释):

```
registered-but-mtime-after-manifest = 0 []
unregistered-but-mtime-BEFORE-manifest = 0 []
```

**已登记的文件没有一个在快照之后被改过。** 时间线是干净的:
`14:18:57` 快照 → 14:22 起陆续有新 `.expected` 落地。

### 2.2 时间聚簇证据 —— 补一个派单没提的发现

把 14 个按写入时间聚类(同一毫秒/同一批):

```
batch span=0.000s  n=2   14:22:32.535  nogc_eq_ctrlflow / nogc_eq_nested
batch span=0.000s  n=1   14:22:40.855  nogc_eq_closure
batch span=0.000s  n=1   14:22:48.545  nogc_eq_chan
batch span=0.002s  n=3   14:33:14.766~768  nogc_oom_adjacent_no_overlap / align_16 / alloc_zero
batch span=0.001s  n=3   14:33:24.132~133  nogc_oom_controlled / small_block / no_free_in_none
batch span=0.124s  n=4   15:03:39.572~696  nogc_eq_scalar / array / map / string
total groups = 6
```

**这不是人手一个个写的,是 6 批机器写的。** 6 批里最大的跨度 124ms。

这条证据直接关系到 Y2 的核心问题("33 个新 `.expected` 是不是手写且正确"):
- 「手写」这个前提**不成立** —— 它们是脚本批量产出的
- 尤其最后一批(15:03:39)只有 124ms 跨度,是**在清单已经过期之后又重新生成了一遍**,
  说明写这批的人知道(或不知道)清单已过期,但没有 `--update`

> 我全仓扫过 `*.py`,**没有任何脚本引用 `nogc_eq_` / `nogc_oom_`** ——
> 也就是说写这 6 批的脚本**没有留在仓库里**。这本身是个可追溯性缺口。

### 2.3 关于"33 个新 .expected"

派单说 33,我从目录扫描得出的是 **27**:

```
.expected tracked in HEAD = 76
disk .expected            = 103
=> brand-new .expected    = 27
untracked new .expected   = 27
untracked new .eko        = 27
new .eko WITHOUT .expected = []     ← 27 个新 .eko 全部配了基线
```

**"33" 这个数字我复现不出来。** 可能来源:某条线在别的时刻点的计数(§0.1 的老问题 ——
门禁数字是移动靶),或者把 `.eko` 和 `.expected` 加起来了。
**以 27 为准。** 27 个新 `.expected` 里,14 个未登记、13 个已登记。

---

## 3. 这 14 条 P0 盖住了什么 —— 逐类排查

我按 `verify_expected_manifest.py` 自己声明的 5 类 P0 口径逐类扫,
外加几类它**声明了但扫不到**的。

| 类别 | 口径 | 结果 | 命令/依据 |
|---|---|---|---|
| 哈希不符 | golden 被改 | **0** | `mismatch = 0` |
| 未登记 | 磁盘有清单无 | **14** | 本次缺口 |
| 僵尸条目 | 清单有磁盘无 | **0** | `stale = 0` |
| 孤儿基线 | 有 `.expected` 无 `.eko` | **0** | `orphan = 0` |
| 空基线 | 0 字节 | **0** | `empty .expected = 0 []` |
| 重复内容 | 两个 `.expected` 逐字节相同 | **0** | `duplicate groups = 0` |
| JSON 重复键 | `object_pairs_hook` 计数 | **0** | 无输出 |
| 元数据不符 | 清单里的 `bytes`/`lines` 对不上 | **0** | `metadata mismatch = 0 []` |
| 清单 `count` 字段 | 应等于 `len(files)` | **89 == 89 ✓** | 但 89 ≠ 磁盘 103 |
| 子目录 `.expected` | 非递归口径会漏 | **0** | `recursive total = 103, in subdirs = 0` |
| 行尾/结尾卫生 | CRLF、尾随空行 | **14 个全部 LF、单个尾 LF、无尾随空行** | 逐个打印 |

**所以:除"未登记"外,脚本能看见的其它 4 类问题一个都没有。这 14 条 P0 没有盖住任何东西。**

但我扫出了 **2 个脚本结构上就看不见的问题** —— 见 §3.1。

### 3.1 【新发现,实测】2 个 `.expected` 比它的 `.eko` 还旧

```
STALE (.expected older than its .eko): 2
  ['nogc_oom_adjacent_no_overlap.expected', 'nogc_oom_small_block.expected']

nogc_oom_adjacent_no_overlap
  .expected mtime 2026-10-01 14:33:14.766
  .eko      mtime 2026-10-01 14:37:31.672   <-- 晚 4.3 分钟

nogc_oom_small_block
  .expected mtime 2026-10-01 14:33:24.132
  .eko      mtime 2026-10-01 14:37:31.672   <-- 晚 4.1 分钟
```

**这是 14 个里的 2 个。** 含义:基线写完之后,**源文件又被改了**,
但基线没有跟着重新生成。`verify_expected_manifest.py` 永远看不到这件事 ——
它只哈希 `.expected`,**从不去看 `.eko` 变没变**。

好消息(实测):这 2 个当前仍然自洽,没造成实际错误:

```
nogc_oom_adjacent_no_overlap    rc=0   MATCH  exp=105B  got=105B
nogc_oom_small_block            rc=0   MATCH  exp=139B  got=139B
```

**但这是运气,不是防线。** 下次有人再动这两个 `.eko`,基线就会静默失配 ——
而门禁会报"golden 被改了",把锅甩给改 golden 的人,而不是真正该看的 `.eko`。

这属于方案 §4.3 四道防线**都没有覆盖**的类别:
- 防线 1 管"能不能覆盖 golden" —— 无关
- 防线 2 只哈希 `.expected` —— **看不见**
- 防线 3 是 native 交叉 —— 无关(见 §5)
- 防线 4 是双模式 —— 无关

`run_gc_matrix.py:251-257` 有 `corpus_manifest()` 能算 `.eko` 的 sha256,
但它只做**单次运行前后**的一致性检查(防"跑的过程中有人改语料"),
**不做跨时间的基线-vs-语料绑定**。功能已存在,接线没做。

### 3.2 【新发现,实测】6 个老基线含错误关键字 —— 全部是误报,不是问题

扫全部 103 个 `.expected` 找错误关键字,命中 6 个,**全部已登记、全部是正常业务输出**:

```
test_builder_pattern  ['错误']   ← "=== 4. 校验：非法配置被拒绝 ===" 测试故意打印错误
test_chan_type        ['error']  ← "any/error: 7 8 9 10"
test_delete           ['失败']   ← "--- 不存在的 key ---" 分支
test_flyweight        ['错误']   ← "== 4. 错误写法：外在状态污染共享对象 =="
test_memento          ['失败','错误']
test_state_machine    ['错误']   ← "非法迁移" 分支
```

**这 6 个不是缺口。** 记在这里只是为了说明:§4.3 威胁里"gen_expected 把错误输出写进 golden"
这件事**在这批新文件上没有留下痕迹**(14 个新基线扫错误关键字 = 0 命中,
0 字节基线 = 0 个)。**但这只说明没踩那个坑,不说明内容对** —— 内容对不对是 Y2 的活。

### 3.3 那 14 个 golden 当前与 VM 是否一致(实测,只说明"一致",不说明"正确")

```
=== the 14 unregistered: does current VM output still equal the golden? ===
nogc_eq_array.expected               rc=0   MATCH  exp=1440B got=1440B
nogc_eq_chan.expected                rc=0   MATCH  exp=267B  got=267B
nogc_eq_closure.expected             rc=0   MATCH  exp=318B  got=318B
nogc_eq_ctrlflow.expected            rc=0   MATCH  exp=396B  got=396B
nogc_eq_map.expected                 rc=0   MATCH  exp=1831B got=1831B
nogc_eq_nested.expected              rc=0   MATCH  exp=295B  got=295B
nogc_eq_scalar.expected              rc=0   MATCH  exp=901B  got=901B
nogc_eq_string.expected              rc=0   MATCH  exp=973B  got=973B
nogc_oom_adjacent_no_overlap.expected rc=0  MATCH  exp=105B  got=105B
nogc_oom_align_16.expected           rc=0   MATCH  exp=119B  got=119B
nogc_oom_alloc_zero.expected         rc=0   MATCH  exp=127B  got=127B
nogc_oom_controlled.expected         rc=0   MATCH  exp=94B   got=94B
nogc_oom_no_free_in_none.expected    rc=0   MATCH  exp=125B  got=125B
nogc_oom_small_block.expected        rc=0   MATCH  exp=139B  got=139B
```

门禁腿也逐个跑过(`run_all_expected.py --target vm --only <name>`),14/14 passed。

**⚠️ 这条 MATCH 恰恰是威胁本身,不能当"内容正确"的证据。**
`.expected` 就是当前 VM 输出生成的,那它当然等于当前 VM 输出。
**MATCH 只排除了"基线已过期",完全没排除"基线记录了错误行为"。**
Y2 必须独立推导语义预期再比对 —— 不能拿这条 MATCH 当背书。

### 3.4 14 个里有没有 `.expected` 内容上的"硬伤"(实测,机械层面)

`nogc_oom_*` 6 个的 `.expected` 里全是 `*_bad = 0` 形式的自校验计数 + 一个 `*_OK` 标志行,
和 `.eko` 里的 `print()` 语句逐条对得上:

```
nogc_oom_small_block --- .expected ---
rows= 260  cols= 110  kmax= 37
cells_checked= 28600
checksum= 408994300
len_bad= 0  order_bad= 0
stamp_bad= 0  spill_bad= 0
SMALL_BLOCK_OK

--- .eko: print() lines ---
    print("rows=", ROWS, " cols=", COLS, " kmax=", KMAX)
    print("cells_checked=", cells_checked)
    print("checksum=", checksum)
    print("len_bad=", len_bad, " order_bad=", order_bad)
    print("stamp_bad=", stamp_bad, " spill_bad=", spill_bad)
    print("SMALL_BLOCK_OK")
```

机械层面(行数、`*_bad=0`、标志行)看着是设计中的样子,不是随手粘的。
**这仍然只是机械层面。** `len_bad=0` 是不是真的覆盖了 `.eko` 注释里声称的所有不变式,
是不是漏检了某种越界 —— **没验,是 Y2 的活。**

---

## 4. 正确修复顺序 —— 以及为什么不能反

### 4.1 顺序(必须按这个走)

```
第 0 步  冻结写入。所有线停下,不再往 test/ 加 .eko / .expected。
         理由:清单是时间点快照,只要还在并行写入,第 3 步做完还会再过期。

第 1 步  Y2 独立验收这 14 个 .expected 的内容对不对。
         —— 这一步不跑 --update,不碰清单,不碰 .expected。

第 2 步  对的内容:什么都不用改,直接进第 3 步。
         不对的内容:先改 .expected(手写或 gen_expected --force),再进第 3 步。
         —— 改完必须重跑 run_all_expected.py --target vm --only <name> 确认绿。

第 3 步  python test\verify_expected_manifest.py --update     ← 只登记 14 条新增

第 4 步  python test\verify_expected_manifest.py              ← 必须 exit 0

第 5 步  处理 §3.1 那 2 个 stale 的 .eko(重新生成基线 or 确认无需改),
         然后再跑一次第 3、4 步。
         —— 顺序上放在 --update 之后,因为它们会改动 .expected 内容。
            先登记再改,第 4 步会重新红一次,白跑一轮。

第 6 步  把 verify_expected_manifest.py 接进 ci_check.py(B4.5)。
         —— 现在它没有任何自动化调用方,详见 §6.3。
```

### 4.2 为什么不能反 —— 「先 `--update`,后验收」为什么是错的

先 `--update` 会**一次性销毁掉防线 2 对这 14 个文件的所有保护**,而且是**不可逆**的:

**理由一:未登记状态是唯一还在生效的信号。**

`--update` 之前,这 14 个文件处于「P0 未登记」状态 —— 门禁红的。
`--update` 之后,它们的哈希进了清单,和 89 个老基线**享受完全同等的信任级别**:

```
原清单 89 个 → 现磁盘 103 个
改动(golden 会被换掉) = 0 []
新增(纯登记)          = 14
   + nogc_eq_array.expected
   ... (14 条)
移除                  = 0 []

=> --update 的净效果 = 纯登记 14 条, 不改任何已有 golden
```

(上面是在 `%TEMP%` 副本上跑的模拟,仓库清单未被写入。
注意 `改动 = 0`:这一步**一个已有 golden 都没动**,纯新增 14 条 ——
也就是说 `--update` 这一下**没有付出任何"改动显眼"的代价**,
review 里只看到清单 `+14 行`,看不到任何 golden 被动过。
**这正是它危险的地方:它看起来像一次无害的登记。**)

`--update` 之后,再有人 `gen_expected --force` 改这 14 个里的任意一个,
门禁**不会**报「这个新文件的基线被换了」—— 它只会报「89 个老文件之一的哈希变了」,
指向完全错误的文件。**新登记的文件从此和 89 个老文件混在一起,失去了"新"这个标记。**

**理由二:`--update` 之后,review 里就看不出这 14 个基线是谁在什么时候认可的了。**

Y2 的验收结论(通过/不通过/改了什么)本来会形成一个自然的检查点:
清单 diff 出现 14 行 `+`,紧跟着 Y2 的报告说"这 14 个我逐个推导过语义,都对"。
先 `--update` 的话,清单 diff 和验收结论之间**没有任何绑定关系** ——
下一个人看到清单里多了 14 条,无法判断这些基线到底被审过没有。
这正是 §4.3 说防线 2 的意图:

> 它不是靠「禁止改」,而是靠**让改动显眼**

而"新增登记"这种改动**在 review 里最不显眼** —— 它长得就像一次例行的清单同步。

**理由三:`--update` 会把"未登记"和"内容错"两种 P0 混成一种。**

现在这 14 条 P0 的语义非常干净:**全部是同一个原因**(并行写入导致的快照过期),
**零内容指控**。这是一个可以直接照着修的收口缺口。

如果先 `--update`,Y2 后续发现其中 3 个内容错了要改,那这 3 个改动就会和
"其余 11 个是对的"混在同一份 diff 里 —— 事后无法区分
"哪些是修 bug 的、哪些只是补登记的"。**先验收再登记,能把内容修正做成一次独立、可审计的 diff。**

**理由四(最实际):顺序反了,Y2 的验收就没有稳定的被测对象。**

Y2 验收期间如果别的线还在改 `.eko`(§3.1 已经实测到有 `.eko` 在基线之后被改),
Y2 结论出来的那一刻对应的文件状态可能已经变了。
第 0 步的"冻结写入"不是形式主义 —— 它是 Y2 结论有效性的前提。

### 4.3 一个反直觉的实测:`--update` 本身其实是安全的写出口

值得记录,因为它容易被误解成"`--update` 很危险":

`verify_expected_manifest.py:214-248` 的 `cmd_update` 只写清单 JSON 自身,
**从不打开任何 `.expected`**。我的沙盒模拟也证实了净效果是"纯登记 14 条,0 改动"。

所以真正的危险不是 `--update` 这个动作,是**它的调用时机**:
- 时机对了(内容已验收)→ 它是正确工具
- 时机错了(内容未验收)→ 它把"待审"变成"已审",而且不留痕迹

---

## 5. 清单机制有没有被彻底堵死 —— 四道防线实测盘点

派单问的核心:**"改 `.expected` → `--update` → 清单一致 → 门禁绿"这条绕过路径,
防线 1 和防线 4 到位了吗?**

我按方案 §4.3 的四道防线逐道实测。结论:**对全局是 2 空 1 半 1 实;
对这 14 个具体文件,是 3 空 1 实。**

### 5.1 防线 1(`--force`) —— **到位,但有一个残留缺口**

实测不带 `--force` 拒绝覆盖:

```
$ python test\gen_expected.py test_arith_coerce
refusing to overwrite existing D:\project\litematica-preview\ekolang\test\test_arith_coerce.expected
         确认新输出确实正确后,显式加 --force 重跑。
EXIT=1

$ python test\mkexpected.py test_arith_coerce
refusing to overwrite existing test/test_arith_coerce.expected
         确认新输出确实正确后,显式加 --force 重跑。
EXIT=1
```

**✅ 两个脚本都拒绝,「顺手跑一下」这个入口堵死了。**

**⚠️ 但残留缺口:`gen_expected.py` 的"先写后检查 rc"没被修。**

原威胁(`gen_expected.py:22-25`)是"先写 `.expected`,再检查 rc"。
加了 `--force` 之后,这个顺序**原封不动保留**。实测(`%TEMP%` 沙盒,不碰仓库):

```
=== gen_expected --force on a SYNTAX-BROKEN program that HAS a good golden ===
--- golden BEFORE ---  GOOD GOLDEN CONTENT
错误 [1:1]: 无法识别的字'�'...
wrote ...\broken.expected  (0 bytes, exit=1)
EXIT=1
--- golden AFTER ---
--- size ---  0
```

**程序 rc=1 编译失败,`--force` 照样把一个好基线覆盖成 0 字节。**
换句话说:`--force` 挡住的是"忘了加参数",挡不住"加了 `--force` 但程序是坏的"。
防线 1 把「意外」变成了「明确决定」,这是真实改进;
但方案 §4.3 那句"**程序失败也照样把错误输出写进 golden**"在 `--force` 路径上**依然成立**。

对比 `mkexpected.py` —— **它做对了**:

```
=== mkexpected --force on a BROKEN program ===
--- BEFORE ---  PREVIOUS GOOD GOLDEN
VM failed on broken:
错误 [1:1]: 无法识别的字...
EXIT=1
--- AFTER ---   PREVIOUS GOOD GOLDEN
--- size ---    20        ← 基线完好无损
```

`mkexpected.py:57-61` 在写盘**之前**就 `if v.returncode != 0: continue`,**好基线被保住了**。
`gen_expected.py:38-45` 是先 `f.write(out)` 再 `if r.returncode != 0: exit(1)`。

**两个脚本同一道防线,一个修了一个没修。** 这是一行改动的事
(把 `gen_expected.py` 的写盘挪到 rc 检查之后),建议记入 B4.0.1 的收尾。

> 顺带实测到一个独立 bug:`mkexpected.py` 的**批量模式(不给名字)直接崩**。
> ```
> $ python test\mkexpected.py
> FileNotFoundError: [WinError 3] 找不到路径: 'D:\...\ekolang\test\test'
> EXIT=1
> ```
> `mkexpected.py:96` 扫的是 `os.path.join(HERE, 'test')`,而 `HERE` 已经是 `test/` 了 ——
> 多拼了一层 `test`。文档字符串里"批量模式只处理还没有 `.expected` 的 `.eko`"这段承诺
> 目前**不可用**。同一文件,建议一并修。

### 5.2 防线 4(双模式交叉抽查) —— **完全没实现,是空的**

`run_gc_matrix.py:118` 一行决定:

```python
CELLS_ENABLED = ("A", "C")
```

A 格 = `--gc=mark-sweep`,C 格 = `--gc=mark-sweep`。**两格用的是同一个内存模式。**
`--gc=none` 那两格(D 格,以及 B 格)在代码里存在,但没被启用。

我用一个记录 argv 的垫片 `.cmd` 套在 exe 外面,跑完整一轮,把真实调用全抓下来:

```
==== 103 cases: 103 passed / 0 failed (A/C) ====
===== TOTAL invocations recorded =====
103
===== breakdown by --gc= flag =====
--gc=none       : 0
--gc=mark-sweep : 103
--gc-stats      : 0
===== distinct flags in ANY invocation =====
--gc=mark-sweep   103
--no-cache        103
```

**103 次调用,全部 `--gc=mark-sweep`,`--gc=none` 出现 0 次。**

**防线 4 一次都没有执行。** 「103 passed / 0 failed」这个漂亮数字**只验证了单一模式**,
它证明不了任何"双模式"性质。防线 4 号称要抓的是
「某个用例偷偷依赖了 GC,以后在默认路径上是假绿」—— 而现在**没有任何机制在抓这个**。

**而且阻塞它的理由已经不成立了。** `run_gc_matrix.py:145-158` 说 B/D 格要等 §4.2 的探针
`nogc_mode_oracle` 落地。我实测了这个探针 —— **它已经落地,而且有区分度了**:

```
test/nogc_mode_oracle.eko   3381 B   2026/10/1 14:07:22

--gc=none        plain     rc=0 collections=0  objects_alive=30004   ← arena
--gc=none        declared   rc=0 collections=11 objects_alive=1756    ← GC(命令行不能覆盖 import)
--gc=mark-sweep  plain     rc=0 collections=11 objects_alive=1756
--gc=mark-sweep  declared   rc=0 collections=11 objects_alive=1756
```

第一行 `collections=0` vs 其余 `collections=11`,**判别力完全够** ——
`parse_mode_assertion()` 解析的三个字段(`collections` / `bytes_freed` / `objects_alive`)全部有值。
探针在,解析函数在,`run_one(stats=True)` 接口在。**唯一缺的就是把 `CELLS_ENABLED` 打开。**

> 这是我在这轮里发现的**最高性价比的可执行缺口**:改一行,防线 4 从 0 变成有。
> 但要注意:`CELLS_ENABLED = ("A","C","D")` 会让 27 个 `nogc_*` 用例第一次真正跑 arena,
> 里面大概率会暴露一批新失败 —— 那正是防线 4 该抓的东西,不是回归。

### 5.3 防线 3(native 三源交叉) —— **对这 14 个文件覆盖率 0**

`diff_backends.py:291` 的筛选条件:

```python
if f.startswith("test_") and f.endswith(".eko"))
```

**`nogc_*` 前缀的文件根本不在 native 差分的范围里。**
`ci_check.py` 自己也把这个报成 P1 了(实测输出):

```
[P1] **有基线但不在差分范围**（run_all 只看 .eko+.expected，差分额外要求 test_ 前缀）：
     nogc_alias_arena_adjacent.eko, nogc_alias_closure_capture_ref.eko,
     nogc_alias_two_refs_mutate.eko, nogc_alias_write_through.eko,
     nogc_eq_array.eko, nogc_eq_chan.eko, nogc_eq_closure.eko, nogc_eq_ctrlflow.eko,
     nogc_eq_map.eko, nogc_eq_nested.eko, nogc_eq_scalar.eko, nogc_eq_string.eko,
     nogc_escape_return_array.eko, nogc_mode_oracle.eko,
     nogc_oom_adjacent_no_overlap.eko, nogc_oom_align_16.eko, nogc_oom_alloc_zero.eko,
     nogc_oom_controlled.eko, nogc_oom_no_free_in_none.eko, nogc_oom_small_block.eko,
     nogc_root_constants.eko, nogc_root_gc_parity.eko, nogc_root_globals.eko,
     nogc_root_string_intern.eko, nogc_root_survives_churn.eko,
     nogc_scope_loop_reuse.eko, nogc_scope_shadow_redeclare.eko, test2.eko
     —— 这些用例的通过只被一根轴验证
```

**28 个文件,其中 27 个正是本轮新增的,加上 `test2`。全部只有 VM 一根轴。**

### 5.4 汇总:绕过路径逐道防线实测

假设有人做:`改 nogc_eq_scalar.expected → gen_expected --force → --update → 门禁绿`

| 防线 | 实测状态 | 能否抓住这次改动 |
|---|---|---|
| 防线 1 `--force` | **到位**,但 `gen_expected` 残留"先写后查 rc" | ❌ `--force` 就是那个"明确决定",放行 |
| 防线 2 清单 | **自洽**(89→103 后哈希全对) | ❌ `--update` 同步了,一致 |
| 防线 3 native | **`nogc_*` 覆盖率 0** | ❌ 文件不在差分范围 |
| 防线 4 双模式 | **未实现**(`--gc=none` 调用 0 次) | ❌ 一次都没跑 |

**四道防线对这 14 个文件的实际拦截能力:0。**

**所以必须明确说:即使 `--update` 之后清单全绿、`verify_expected_manifest.py` exit 0,
这 14 个文件的正确性也只有"人工看过"这一个保证,没有任何自动化交叉验证兜底。**
清单绿灯对它们而言 = 「这些文件被登记过」,**不等于「这些文件是对的」**。

对那 89 个老 `test_*` 基线,防线 3 是有效的(在差分范围内),
情况好一些 —— 但防线 4 对它们同样也是空的。

---

## 6. 其它收口缺口(实测,不属于本次 14 条 P0,但影响可信度)

### 6.1 两道防线都没有自动化调用方 —— **实测**

方案 §4.3 说"门禁每次重算并比对"。实际:

```
=== does anything import/exec verify_expected_manifest or run_gc_matrix from a runner? ===
NONE (no code invokes either script)

=== is there any CI config at all? ===
(empty = no CI config)
```

`ci_check.py` 里搜 `manifest|gc_matrix|expected_manifest` → **NONE**。
`ci_check.py:107` 唯一的 subprocess 目标是 `RUN_ALL`。

**`verify_expected_manifest.py` 和 `run_gc_matrix.py` 都是「靠人记得手动跑」的工具。**
现在它们 exit 2 / exit 1 都不影响任何自动判定。
这也是为什么"清单过期"能持续存在 —— **没人被它挡过,它就不疼。**

顺带实测:当前 `ci_check.py` 本身就 exit 2:

```
$ python tools\ci_check.py
框架层问题(10)
  [P0] [来自 .expected-audit.md P0-A] run_all_expected.py 的文档性断言是假的,且它是整个叙事的承重墙
  [P0] [来自 .expected-audit.md P0-B] 唯一的失败用例恰好是人写 golden 之一
  ...
  [P1] **42 个 .eko 没有 .expected,被 run_all_expected.py:149-150 静默跳过**,而汇总行只报 103 例,不提示差额
退出码 2 —— 框架层问题（静默跳过 / 数据源不自洽）
CI_EXIT=2
```

**注意:这个 exit 2 跟 `.expected-manifest.json` 一点关系都没有。**
`ci_check.py` 报的 42 个无基线用例,和清单的 14 条 P0 是两笔完全不同的账,
**别在收口时混成一起处置**。

### 6.2 42 个 `.eko` 有语料无基线 —— 清单脚本报了但不 P0

`verify_expected_manifest.py` 自己如实报了(退出码不受影响):

```
.expected 总数        103
.eko 总数             145
有基线（进门禁）      103
有 .eko 无 .expected  42  ← 这些从不被任何 runner 跑到
  其中 nogc_* 无基线   4:
      · nogc_lifetime_escape.eko
      · nogc_lifetime_nostore_ok.eko
      · nogc_lifetime_param_ok.eko
      · nogc_lifetime_scalar_ok.eko
    注: nogc_lifetime_* 把预期写在注释里却没有 .expected,
        「注释里的预期」不构成基线 —— 没有任何东西会比对它。
```

**这个设计取舍是对的**(口径所有权归 `ci_check.py`,两处都退 2 会分不清是谁报的)。
但那 4 个 `nogc_lifetime_*` 值得单独点名:**它们把预期写在注释里,却没有任何东西会比对。**
注释不是基线。这 4 个用例目前的"通过"是 0 验证。

### 6.3 §3.1 的 stale 检测能力缺失,`corpus_manifest()` 已存在但没接线

见 §3.1。`run_gc_matrix.py:251` 的 `corpus_manifest()` 算的就是 `.eko` 的 sha256,
差一个"跟基线绑定期"就能抓 §3.1 那类问题。**建议 B4.3 一并做掉。**

---

## 7. 并发收口的通用教训(以后多线并行新增基线文件时怎么做)

这次 14 个 P0 是**并行必然**的产物,不是任何一条线的失误 ——
清单是时间点快照,并行写入必然让它过期。**要怪只能怪"收口没单独排一步"。**

### 7.1 规则一:清单/快照类文件必须有"唯一的收口步骤",且必须在所有写入者停下之后

清单、索引、manifest、汇总报告 —— 这类文件**不能由任何一条工作线在干活期间更新**。
它们的价值全部来自"某一刻的完整快照",边写边更新等于自毁。

具体到本仓库:

```powershell
# ❌ 错:边干活边登记。每加一个 .expected 就得跟一次,漏一次就欠一条 P0。
python test\verify_expected_manifest.py --update     # 在干活期间反复跑

# ✅ 对:所有线停下之后,收口的人跑一次。
python test\verify_expected_manifest.py               # 先看现状
python test\verify_expected_manifest.py --update      # 登记
python test\verify_expected_manifest.py               # 必须 exit 0
```

### 7.2 规则二:收口期间必须冻结 `test/` 写入 —— 冻结要在 `--update` **之前**

这是本轮最容易踩的坑。冻结点定错了,--update 做完还会再过期,白跑一轮。
本次实测证据:清单快照 `14:18:57` 之后,`test/` 一直被写到 `15:03:39`。

```powershell
# 收口前:确认没人还在写 test/
git status --porcelain=v1 -- test/       # 记下当前状态,收口后对比

# 冻结期间:任何线都不得新增/修改 .eko / .expected
# 冻结确认后,再跑 --update
```

### 7.3 规则三:`--update` 必须在内容验收**之后**

见 §4.2。压缩成一句:**`--update` 是"盖章",不是"初审"。**
盖章之前必须有人逐个看过内容。新登记的文件一旦进了清单,
就失去了"这是新来的、还没人审"这个标记 —— 而那正是它最需要被看见的状态。

### 7.4 规则四:清单脚本报的每一类 P0 都要单独归因,不要合并处置

本轮 5 类 P0 里只有 1 类命中。合并处置会丢掉归因能力。
`verify_expected_manifest.py` 的分类设计(哈希不符 / 未登记 / 僵尸 / 孤儿 / 清单不可用)
就是为了这个 —— **每一类对应完全不同的成因,处置方式也完全不同**。

### 7.5 规则五:收口时顺手扫一遍脚本"结构上扫不到"的类别

本轮扫出 §3.1 那 2 个 stale(`黄金比源文件旧`)—— 清单脚本按设计只看 `.expected`。
收口 checklist 应该包含一条:**每个 `.expected` 的 mtime 是否晚于它的 `.eko`**。
这个检查脚本不会替你做,但它 5 行就能写。

### 7.6 规则六:门禁数字必须从目录扫描,不许写死 —— 且要在报告里贴命令+原始输出

§0.1 的老教训本轮再次生效:派单说"33 个新 `.expected`",我扫出来是 **27**。
如果我直接采信 33,后面所有推理的基数就错了。
**每个数字都要能追到一条命令。**

---

## 8. 我没验的(明确交出边界)

| 项 | 状态 | 原因 |
|---|---|---|
| 这 14 个 `.expected` 的**语义正确性** | **没验** | Y2 的活。我只验了机械层面(非空、行数、`*_bad=0` 形态、无错误关键字、当前 VM 一致) |
| `nogc_eq_*` 8 个的内部逻辑覆盖度 | **没验** | 同上 |
| `nogc_oom_*` 6 个的不变式是否覆盖完整 | **没验** | 同上。`len_bad=0` 是否真覆盖了 `.eko` 注释声称的所有越界形态,未查 |
| 那 27 个新 `.eko` 的语料质量 | **没验** | 不在我职责内 |
| 42 个无基线 `.eko` | **只报事实** | 口径归 `ci_check.py`,不归清单脚本 |
| 开启 `CELLS_ENABLED = ("A","C","D")` 后会失败多少 | **没验** | 我只验了探针有判别力,没跑完整 D 格(会污染当前基线状态,且属 B4.3) |
| 6 个老基线的错误关键字 | **已查,是误报** | §3.2,全是测试故意打印的业务输出 |

---

## 9. 建议的动作清单(按性价比)

| 优先 | 动作 | 依据 |
|---|---|---|
| **P0** | 按 §4.1 顺序收口:冻结 → Y2 验收 → `--update` → 复验 | 本报告 §4 |
| **P0** | `gen_expected.py` 把写盘挪到 rc 检查之后(照抄 `mkexpected.py:57-61` 的写法) | §5.1,实测 `--force` 会把好基线覆盖成 0 字节 |
| **P1** | `CELLS_ENABLED = ("A", "C", "D")`,把防线 4 从 0 变成有 | §5.2,探针已实测有判别力,只差一行 |
| **P1** | `verify_expected_manifest.py` 接进 `ci_check.py` | §6.1,现在没有任何自动调用方 |
| **P1** | 处理 §3.1 那 2 个 stale `.eko`(重新生成基线) | §3.1 |
| **P2** | `mkexpected.py:96` 批量模式多拼了一层 `test/`,直接崩 | §5.1,实测 `FileNotFoundError` |
| **P2** | 基线绑定 `.eko` mtime / sha256(复用 `corpus_manifest()`) | §3.1,四道防线都盖不住的类别 |
| **P2** | 那 4 个 `nogc_lifetime_*` 补 `.expected`,或明确标注"注释预期不参与门禁" | §6.2 |

---

## 附:本次跑过的全部命令(可复现)

```powershell
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
Set-Location 'D:\project\litematica-preview\ekolang'

python test\verify_expected_manifest.py                    # exit 2,14 P0
python test\run_gc_matrix.py --list                         # 103 cases A/C
python test\run_gc_matrix.py                                # 103/103 passed(单模式,见 §5.2)
python tools\ci_check.py                                    # CI_EXIT=2(与清单无关)
python test\gen_expected.py test_arith_coerce               # EXIT=1,拒绝覆盖
python test\mkexpected.py test_arith_coerce                 # EXIT=1,拒绝覆盖
python test\mkexpected.py                                    # EXIT=1,FileNotFoundError
python test\run_all_expected.py --target vm --only <name>   # 14 个逐个,全 passed
```

加上 %TEMP% 沙盒里的四组探针:`--update` 语义模拟(§4.2)、
argv 记录垫片(§5.2)、`gen_expected --force` 破坏性写入(§5.1)、
`mkexpected --force` 非破坏性对照(§5.1)。全部已清理,仓库未被写入。
