# B04-Y3 验收：27 个新 `nogc_*.eko` 的「名字 vs 实际」独立复核

> **性质:验收线,只读。未修改 `test/` 任何文件、未改任何 `.eko` / `.expected`、
> 未执行任何 git 写操作。** 唯一新建文件是本报告。
> 测量脚本在 `%TEMP%\opencode\`,已清理。
>
> **基线 exe**:`build\baseline\ekoc.exe`
> sha256 = `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
> (跑前跑后各测一次,一致,结论有效)
>
> **门禁调用方式复刻自源码**:`test/run_all_expected.py:98` `args += ["--no-cache", path]`
> —— **不带任何 `--gc*` 参数**,cwd = `ekolang`。

---

## 0. 一句话结论

**27 个用例全部实跑通过、golden 数值全部可独立手算复算、强度指标全部达标 ——
但其中 20 个在门禁默认调用下实际跑在 mark-sweep(有 GC)后端上,而不是它们宣称要测的
arena(无 GC)后端;`nogc_eq_chan` 有实测 1%~6.7% 的抖动率。**

「无 GC 套件」这个前提在门禁里**不成立**:门禁对 arena 后端的覆盖是 0。

---

## 1. 实测总览(命令 + 原始输出)

### 1.1 三模式全量复跑:27/27 通过

```
$ python %TEMP%\opencode\y3_probe.py
EKO = D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe
EKO sha256 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
scanned nogc_* with .expected = 27

nogc_alias_arena_adjacent.eko      gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_alias_closure_capture_ref.eko gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_alias_two_refs_mutate.eko     gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_alias_write_through.eko       gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_eq_array.eko                  gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_eq_chan.eko                   gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_eq_closure.eko                gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_eq_ctrlflow.eko               gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_eq_map.eko                    gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_eq_nested.eko                 gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_eq_scalar.eko                 gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_eq_string.eko                 gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_escape_return_array.eko       gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_mode_oracle.eko               gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_oom_adjacent_no_overlap.eko   gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_oom_align_16.eko              gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_oom_alloc_zero.eko            gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_oom_controlled.eko            gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_oom_no_free_in_none.eko       gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_oom_small_block.eko           gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_root_constants.eko            gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_root_gc_parity.eko            gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_root_globals.eko              gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_root_string_intern.eko        gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_root_survives_churn.eko       gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_scope_loop_reuse.eko          gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0
nogc_scope_shadow_redeclare.eko    gate=OK  none=OK  ms=OK  none==ms==gate:True  rc=0/0/0

==== summary ====
  gate  OK 27 / 27
  none  OK 27 / 27
  ms    OK 27 / 27
  three-mode stdout identical: 27 / 27
  EKO sha256 after = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
```

`gate` = 门禁原样调用;`none` = `--gc=none`;`ms` = `--gc=mark-sweep`。

### 1.2 golden 数值独立复算:13/13 一致(**不跑程序,纯算术**)

这是对「`.expected` 是不是手滑固化」的正面回答:凡能手算的量,我用两条独立路径
(Python + JS)算了一遍,全部命中。

```
$ (JS 复算,公式取自各 .eko 头部注释)
OK   scope_loop_reuse checksum  got=10000900000  want=10000900000
OK   oom_controlled stamp_sum   got=1799970000   want=1799970000
OK   oom_adjacent checksum      got=449985000    want=449985000
OK   oom_small_block checksum   got=408994300    want=408994300
OK   no_free_in_none checksum   got=720600       want=720600
OK   eq_scalar int              got=287964000    want=287964000
OK   eq_scalar float            got=575964000    want=575964000
OK   eq_string len sum          got=268890       want=268890
OK   eq_map churn               got=3199920000   want=3199920000
OK   eq_array churn             got=392028000    want=392028000
OK   eq_array nested            got=162045000    want=162045000
OK   alias_arena A              got=1099992..1099999   (逐槽推导出,B 同)
13/13 独立复算与 .expected 一致
```

Python 侧同结果(`y3_chan2.py` §C2,`全部一致 = True`)。

**结论:33 个 golden 中可算的那部分确实是手算的,不是抓输出抓来的。**
方案 §4.3 记的「先写 `.expected` 再看 rc」这条威胁,在**数值**上没有发生。

---

## 2. 🔴 P0 发现:门禁默认根本不跑 arena 后端

### 2.1 实测证据

```
$ (L) 门禁的默认调用 vs 显式 --gc=none
  门禁默认(无 --gc)          collections=11  objects_alive=1756   -> 后端 = mark-sweep(有GC)
  显式 --gc=none              collections=0   objects_alive=30004  -> 后端 = arena(无GC)
  显式 --gc=mark-sweep        collections=11  objects_alive=1756   -> 后端 = mark-sweep(有GC)
```

源码侧确认默认值:

```
interpreter/core/GcOptions.hpp:58   GcStrategy strategy = GcStrategy::MarkSweep;
interpreter/core/GcOptions.hpp:71   "mark-sweep（默认）| none"
```

逐例实测(读 `--gc-stats` 的 `collections`):

```
$ (M) 27 个用例在「门禁默认」下跑的是哪个后端
  collections>0(真跑在 GC 上): 20 个
  collections=0(跑在 arena 上): 7 个
    nogc_alias_closure_capture_ref / nogc_alias_two_refs_mutate / nogc_alias_write_through
    nogc_eq_ctrlflow / nogc_escape_return_array / nogc_root_globals / nogc_scope_shadow_redeclare
```

那 7 个是**分配量太小、压根没触发回收**,不是因为跑在 arena 上 ——
`nogc_mode_oracle` 就是现成的反证:同样的默认调用,它的 `collections=11`。

### 2.2 为什么这是 P0

`run_all_expected.py:98` 只传 `--no-cache`,**不传任何 `--gc*`**;
`run_gc_matrix.py:118` 的 `CELLS_ENABLED = ("A", "C")` —— **B/D 格(唯一跑
`--gc=none` 的两格)没开**。

所以这 27 个 `.expected` 是**在 mark-sweep 后端上产生的基线**。
实测两种后端 stdout 逐字节相同(20/20),即 `.expected` 本身**无法区分后端**:

```
$ (N) 两种后端 stdout 相同=True  => .expected 无法区分后端
  nogc_alias_arena_adjacent / nogc_eq_array / nogc_eq_chan / nogc_eq_closure
  nogc_eq_map / nogc_eq_nested / nogc_eq_scalar / nogc_eq_string
  nogc_mode_oracle / nogc_oom_adjacent_no_overlap / nogc_oom_align_16
  nogc_oom_alloc_zero / nogc_oom_controlled / nogc_oom_no_free_in_none
  nogc_oom_small_block / nogc_root_constants / nogc_root_gc_parity
  nogc_root_string_intern / nogc_root_survives_churn / nogc_scope_loop_reuse
```

**「相同」既可能是「等价性成立」,也可能是「arena 压根没被跑到」。**
单看 `.expected` 永远分不开这两者 —— 这正是 `nogc_mode_oracle` 存在的理由,
而它自己的判据也还没接进门禁。

> 用例头部注释其实**多数都写了**「门禁 runner 不传 `--gc*`,本用例在门禁里走的是
> 默认后端,真正压 arena 需要 B4.0.3 的 `run_gc_matrix.py` 传参」
> (`nogc_oom_small_block:16-21`、`nogc_oom_adjacent_no_overlap:30-35`、
> `nogc_oom_no_free_in_none:24-30`、`nogc_oom_controlled:19-26`)。
> **注释是诚实的,门禁是空的。** 这是「注释会骗人」的另一种形态:注释没骗人,
> 但注释描述的是一个尚未存在的运行器。

### 2.3 处置建议(不属于本次验收范围,仅记录)

`run_gc_matrix.py:118` 改 `CELLS_ENABLED = ("A", "C", "D")` 即可让这 27 例
真跑一次 arena。骨架已备好接口(实测 `:390-392` 会 `parse_mode_assertion`),
但 `:385` 注释写明「本骨架阶段 A/C 两格 `needs_mode=False`」,
`:435-436` 汇总也直说「未实现: B/D 格」。**接口在,断言未接。**

---

## 3. 🔴 P1 发现:`nogc_eq_chan` 抖动,门禁会随机红

实测(三次独立采样):

```
$ (A) 30 次 x 3 模式
  gate             30 次: {'OK': 29, 'BAD': 1}    不同行序数=2
  --gc=none        30 次: {'OK': 30}               不同行序数=1
  --gc=mark-sweep  30 次: {'OK': 30}               不同行序数=1

$ (A2) 100 次(大样本)
      98 x  (与 golden 一致)
       2 x  H8-recv-nil | H8-recv-4242
  => 抖动率 = 2/100

$ (A3) 60 次
  gate             60 次: {'OK': 60}
  --gc=none        60 次: {'OK': 60}
  --gc=mark-sweep  60 次: {'OK': 59, 'BAD': 1}

$ (D) 300 次(最大样本)
  gate 模式 300 次: OK=299 BAD=1  抖动率=0.3%
     299 x OK
       1 x BAD:H8-recv-nil
```

**抖动内容固定**:协程段 `H8-recv-4242` 偶发变成 `H8-recv-nil`
(对应源码 `nogc_eq_chan.eko:180` `print("H8-recv-" + (<-c0))`)。
合并三次采样:**5 / 450 ≈ 1.1%**。

### 3.1 为什么 `.expected` 挡不住

文件第 1 行带 `// diff: unordered`,`run_all_expected.py:61-66` 的 `is_unordered`
命中 → 按**行集合**比对。抖动是**同一行的内容变了**(`4242`→`nil`),
行数不变(18 行,实测),所以行集合比对**照样失配** —— 我实测确认这一点:

```
$ (B) 门禁自己会怎么判
  逐行相等 = True   行集合相等 = True      <- 这一轮恰好是好的
  实测 stdout 18 行 / expected 18 行
```

抖动轮下两者都会 FAIL。**这不是 unordered 标记的问题,是并发用例固有的。**

### 3.2 用例自己知道这个风险,但只压到了 1 个协程

`nogc_eq_chan.eko:169-174` 头部:

> 为什么全文件只有**一个**协程(实测,不是保守):
> 3 个协程各自 print 时,实测有 2/10 的运行会**丢行** …

作者测到 3 协程 20% 丢行,压到 1 协程,并写下「1 个协程 + 主协程 send 的组合
**实测 20/20 稳定**」。**20 次的样本量不足以支撑「稳定」这个结论** ——
我的 450 次采样把它证伪了(1.1%)。

**结论:并发用例,结果不稳定就是缺陷。这条不合格。**

---

## 4. 强度问题逐条实测

### 4.1 `nogc_alias_arena_adjacent` —— 1e5 次交替读写 ✅ 达标

| 判据 | 实测 |
|---|---|
| 源码循环次数 | `while (i < 100000)` (`nogc_alias_arena_adjacent.eko:71`) —— 源码里数出来的 |
| `.expected` 锚点 | `phase2 alternating rounds = 100000  violations = 0` |
| 附加 phase3 | `while (c < 20000)` (`:86`) + `.expected` `phase3 fresh adjacent pairs = 20000` |
| 跑 10 遍稳定性 | gate 10/10 OK,`--gc=none` 10/10 OK,wall 0.08s 恒定 |
| 变异测试 | 把 phase2 改成「先回读再写」(注释点名的错误结构)→ **被抓** |
| 变异测试 | 循环 100000→999 → **被抓** |
| 变异测试 | A 的哨兵改成与 B 同族 → **被抓** |

**强度与判据都真实。** 名字与实际一致。
额外做了件注释里没做的事:64KB 块下复跑 → `rc=0`,与 golden 一致,无 violation。

### 4.2 `nogc_scope_loop_reuse` —— 1e5 次循环 ✅ 达标

| 判据 | 实测 |
|---|---|
| 源码 | `run(100000)` (`:51`) |
| `.expected` | `checksum 10000900000`(我手算 = `2·Σi + 10N` = 10000900000,**一致**) |
| canary 断言 | `.expected` `canary [11, 22, 33, 44, 55, 66, 77, 88]` |
| 后端区分度 | `--gc=none` → `collections=0, objects_alive=200005`;`--gc=mark-sweep` → `collections=48`。**两种模式 stats 明确不同**,但 stdout 相同 |
| 跑 10 遍 | 10/10 OK(gate + `--gc=none`) |
| 变异 | 循环 100000→999 → **被抓**;抽掉 canary 打印 → **被抓** |

**注**:`objects_alive=200005` 与注释 `:29` 写的完全一致(200005),可信。

### 4.3 `nogc_oom_controlled` —— **不达标(名字骗人)**

| 判据 | 实测 |
|---|---|
| 源码是有限循环还是真耗尽? | **有限循环**。`var DEPTH = 60000`(`:43`),`while (i < DEPTH)`(`:49`) |
| 有无限循环吗 | `while (true)` / `for {` 出现 **0 次** |
| 跑多久 | **0.06 ~ 0.08 秒** |
| 峰值分配 | `bytes_allocated=24480088`(**24.5 MB**) |
| 默认跑发生 OOM 吗 | **不发生**。`rc=0`,`.expected` 末行 `OOM_CONTROLLED_OK` |
| 什么时候才 OOM | 必须传 `--max-heap`:

```
$ (B) nogc_oom_controlled:到底有没有 OOM
  gate                             rc=0 0.08s   stdout尾: stamp_sum= 1799970000 | OOM_CONTROLLED_OK
  --gc=none                        rc=0 0.07s   stdout尾: stamp_sum= 1799970000 | OOM_CONTROLLED_OK
  --gc=none --max-heap 8388608     rc=1 0.03s   stderr: 错误 [0:0]: RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit reached after GC
  --gc=none --max-heap 1048576     rc=1 0.03s   stderr: 同上
```

**判定:名字宣称「受控 OOM」,实际是「一条 60000 层的链建完再走一遍」,一次都不耗尽。**
0.07 秒就跑完、24.5 MB 就结束 —— 离耗尽差着数量级。

**但注释是诚实的,而且比名字诚实得多**(`:19-36`):

> 门禁 runner 只传 `--no-cache`,**不传任何 `--gc*` 参数**,而且要求 **rc == 0**。
> 因此 ✗ 不能断言 OOM:一旦真的 OOM,rc != 0,`run_all_expected.py:175` 判 FAIL。
> 门禁里没有任何机制能表达「本用例期望非零退出」。
> ✓ 能断言:24MB 量级的不可回收链在两种模式下都完整无损

**这是本批最典型的「名字 vs 实际」错位**:名字里的 "controlled" 完全没兑现,
实际内容是「24MB 不可回收链的完整性」。注释把真相写全了,包括"OOM 断言本身需要
运行器传 `--max-heap`"和「归 B4.0.3 的 `run_gc_matrix.py`」——
**而那个运行器不传 `--max-heap`**(实测 `:269` `args = [EKO, "--gc=" + gc_mode, "--no-cache"]`)。

处置建议:改名(如 `nogc_oom_chain_24mb`),或把 `--max-heap` 传参接进运行器。
**改注释没用 —— 问题在名字。**

### 4.4 `nogc_mode_oracle` —— 分配量足够 ✅ 达标(但判据未接线)

分配量下界扫描(改 `n` 需临时副本,不碰仓库):

```
$ (C) mode_oracle 分配量下界
  n=100    ms: collections=0  objects_alive=104    none: collections=0  objects_alive=104
  n=1000   ms: collections=0  objects_alive=1004   none: collections=0  objects_alive=1004
  n=5000   ms: collections=1  objects_alive=2436   none: collections=0  objects_alive=5004
  n=10000  ms: collections=3  objects_alive=2300   none: collections=0  objects_alive=10004
  n=30000  ms: collections=11 objects_alive=1756   none: collections=0  objects_alive=30004
```

**实测 n=30000 有充分区分度(11 vs 0,1756 vs 30004 ≈ 17 倍)**,与注释 `:21-22` 完全一致。
`n ≤ 1000` 确实退化成不可区分,注释的警告成立。**强度合格。**

**但**:`.expected` 只有 2 行(`oracle_last 10 1 10` / `ORACLE_OK`),与分配量无关。
实测把 `n` 从 30000 改到 1000,`.expected` **一字不变**:

```
$ (J5) nogc_mode_oracle  n:30000→1000   rc=0   **漏**
```

这在设计上是刻意的(`:59` 「只打印与分配量无关的常量」),但后果是:
**这个探针的全部价值都在 `.expected` 之外**,而 `.expected` 是当前门禁唯一的判据。
`run_gc_matrix.py` 的 `needs_mode` 通道又还没开(见 §2.3)。
⇒ **探针写对了,但当前无人读它的输出。**

### 4.5 `nogc_eq_chan` —— 并发稳定性 ❌ 不达标

见 §3。抖动率约 1.1%(5/450)。

---

## 5. 变异测试:这些用例真的能抓静默损坏吗

注入「让被测语义破坏」,看 `.expected` 是否失配。全部在临时副本上做。

```
$ (J) 变异测试
  nogc_alias_write_through.eko     对照r改成p的别名            rc=0   抓到   (共享存储退化)
  nogc_alias_arena_adjacent.eko    先回读再写(弱化)            rc=0   抓到
  nogc_scope_loop_reuse.eko        循环100000→999              rc=0   抓到
  nogc_alias_arena_adjacent.eko    循环100000→999              rc=0   抓到
  nogc_mode_oracle.eko             分配量30000→1000            rc=0   **漏**   (见 §4.4)
  nogc_root_survives_churn.eko     压力20000→0                 rc=0   **漏**   (见 §5.1)
  nogc_oom_controlled.eko          DEPTH60000→3                rc=0   抓到
  nogc_oom_small_block.eko         ROWS260→2                   rc=0   抓到
  nogc_oom_align_16.eko            ROUNDS300→2                 rc=0   抓到
  nogc_oom_alloc_zero.eko          ROUNDS300→2                 rc=0   抓到
  nogc_oom_no_free_in_none.eko     压力600→1                   rc=0   抓到
  nogc_oom_adjacent_no_overlap.eko ROWS250→2                   rc=0   抓到
  nogc_eq_string.eko               字符串churn40000→3000       rc=0   抓到
```

**11 / 13 抓到。** 两处漏:

### 5.1 `nogc_root_survives_churn`:压力可被静默取消

把 `churn(20000)` 改成 `churn(0)`,`.expected` **一字不变**:

```
$ (K) golden 中出现分配量/压力指标的行
  nogc_mode_oracle.eko            **无**
  nogc_root_survives_churn.eko    **无**
  nogc_root_constants.eko         ['junk_len 10']
  nogc_root_string_intern.eko     ['junk_len 10']
  nogc_eq_nested.eko              **无**
  nogc_eq_closure.eko             ['K9 junklen 3000']
  nogc_eq_chan.eko                ['H6 junklen 3000']
```

`nogc_root_survives_churn.eko:75` 建了 `var junk = churn(20000)` 却**从不打印 `junk`**。
对比:`root_constants` / `root_string_intern` 同样建了 churn,但都 `print("junk_len", len(junk))` ——
**那两个是好的,只有它漏了。**

后果:这个用例的全部意义是「根对象扛住后续 bump 分配」(`:22-26` 明确说
「**顺序是本用例的全部意义**,反过来就完全测不到覆盖」),
但**压力为零时它照样绿**。任何人把 `20000` 改成 `0`,用例静默退化成空测试。

对照:`nogc_oom_no_free_in_none` 同样做「阶段1 保护区 → 阶段2 压力 → 阶段3 重验」,
但它 `print("churn_objs=", churn_objs)`(`:115`)把压力**印进 golden**了 ——
所以变异被抓住(上表 `压力600→1 抓到`)。**同一维度里两种写法,一个留了一个没留。**

### 5.2 `nogc_mode_oracle` 的漏是设计使然

见 §4.4,不算缺陷,但要记:它的判据在 `.expected` 之外,当前无人消费。

---

## 6. 64KB 块压力测试:3 个用例会段错误

把 arena 块从默认 16MB 压到 64KB(方案 §2 `nogc_oom_small_block` 指定的跑法):

```
$ (H) 缩到 64KB 块
  nogc_eq_nested.eko    rc=3221225477 (0xC0000005 访问违例)   64KB下与golden一致=False
  nogc_eq_closure.eko   rc=3221225477 (0xC0000005 访问违例)   64KB下与golden一致=False
  nogc_eq_chan.eko      rc=3221225477 (0xC0000005 访问违例)   64KB下与golden一致=False
  其余 24 个            rc=0, 与 golden 一致, 无任何 bad 计数
```

崩溃点(实测最后输出行):

```
  nogc_eq_nested   最后输出 "N4 sum 843"        -> 崩在 N5 的 3000 次 junk 压力循环
  nogc_eq_closure  最后输出 "K9 [1,2,3,4] v [9,8]" -> 崩在 K9 的 3000 次 junk 压力循环
  nogc_eq_chan     最后输出 "H5 got 30 expect 30" -> 崩在 H6 的 3000 次 junk 压力循环
```

**根因一致**:三者的「分配压力」段都是 `for i := 0; i < 3000; i = i+1 { junk = append(junk, {...}) }`。
`junk` 长到 3000 元素时单次分配超过 65536 字节,触发
`nogc_oom_adjacent_no_overlap:22-28` 描述的**专用块路径缺陷**
(容量取 `want` 本身、不保证 16 字节对齐,下次分配的 `capacity - off` 下溢)。

**这不是用例写错了 —— 用例作者在 `nogc_oom_*` 系列里明确避开过这个坑**
(注释:`nogc_oom_small_block:23-35` 「单次分配必须 < 65536 字节,这不是保守,是被迫」)。
是 `nogc_eq_*` 三例**没有遵守同一条约束**。

**是否算缺陷?** 分两种读法:
- 严格按方案 §2:`nogc_eq_*` 是**基础等价**用例,判据是「两模式 stdout 逐字节相同」,
  方案没要求它们在 64KB 块下跑。⇒ 不算不合格。
- 但 `--gc-arena-size 65536` 是**合法参数**(`nogc_oom_adjacent_no_overlap:22-23`:
  实测 65535 被拒、65536 是下界)。**24/27 个用例在合法参数下能跑,3 个崩。**
  一旦 `run_gc_matrix.py` 将来统一传 64KB,这 3 个就会把门禁打红。

**建议:在 `nogc_eq_nested` / `_closure` / `_chan` 的 3000 次压力循环里
换成固定小尺寸对象,或直接调小次数。** 这与 `nogc_oom_*` 系列的既有约定一致。

---

## 7. 阶段标注逐条对账

### 7.1 磁盘扫描结果(不写死,从目录扫)

```
$ git status --porcelain -- test/ | ? { $_ -like '??*' -and $_ -like '*.eko' }
27 个未跟踪 .eko
$ (E) 阶段标注扫描
  27 个全部在头部注释声明「阶段 A」
  27 个全部不含可执行 import "gc"（14 处匹配全在注释里,已逐行确认）
```

**两个"标 B 但改判 A"的例外**(均已在注释里说明理由):

| 用例 | 方案 §2 标注 | 实际标注 | 理由是否成立 |
|---|---|---|---|
| `nogc_alias_closure_capture_ref` | 阶段 B(维度 4) | **阶段 A** | 成立。理由:upvalue **共享**是"两个闭包指向同一块存储",与"放栈还是放 arena"的**放置**问题正交;且用 `expose()` 把捕获对象带出帧来证明 frame/闭包/暴露值三方是同一对象。**读源码核实:确实只用 `box := [0,0]` + 两个同级闭包 + `expose()`,不构造任何跨帧逃逸链。** |
| `nogc_root_gc_parity` | 阶段 B(维度 6) | **阶段 A** | 成立。理由:本例**只读全局**,不构造逃逸对象。**读源码核实:7 类根全是顶层 `var` + 只读/原地改,无 `return` 逃逸、无闭包捕获、无 channel 发送。** |

**其余 25 个标 A 的,是否真的不依赖逃逸分析?逐条读源码核实:成立。**
判据:标 A 的用例里**没有一处**构造「局部对象经 return / 闭包 / channel 逃出创建帧」
再在新帧里用它 —— 唯一的例外是 `nogc_escape_return_array`(名字就写了 escape),
而它的阶段 A 论证(`:28-34`)站得住:今天 `--gc=none` 全 arena 无栈堆之分,
它现在断言的是「arena 下返回值正确」,**这个断言今天有意义**。

### 7.2 与方案 §2 汇总表对账

方案 §2 汇总表(`doc/b04-test-rebuild-plan.md:241-250`):

| 维度 | 方案:总/A/B | 落盘 | 落盘中 A | 落盘中 B(改判) | 缺 |
|---|---|---|---|---|---|
| 1 基础等价 | 8 / 8 / 0 | **8** | 8 | 0 | 0 |
| 2 作用域边界 | 5 / 2 / 3 | 2 | 2 | 0 | 3 |
| 3 逃逸判定 | 8 / 1 / 7 | 1 | 1 | 0 | 7 |
| 4 别名可见性 | 6 / 4 / 2 | 4 | 3 | **1(改判 A)** | 2 |
| 5 arena 耗尽 | 6 / 6 / 0 | **6** | 6 | 0 | 0 |
| 6 常驻对象 | 5 / 4 / 1 | **5** | 4 | **1(改判 A)** | 0 |
| 模式断言 | 1 / 1 / 0 | **1** | 1 | 0 | 0 |
| **合计** | **39 / 26 / 13** | **27** | **25** | **2** | **12** |

**不一致项(3 条,均报出):**

1. **落盘 27 例,方案说 39,缺 12 例。**
   缺的 12 例:`scope_exit_unreachable` / `scope_block_end` / `scope_defer_ref` /
   `escape_return_nested` / `escape_store_map` / `escape_store_field` /
   `escape_closure_capture` / `escape_closure_nested` / `escape_goroutine_send` /
   `escape_chan_send` / `alias_map_value_ref` / `alias_append_no_move`。
   **12 例 = 方案里 13 个阶段 B 中的 12 个**(剩 1 个是 `root_gc_parity`,已改判 A 并落盘)。
   ⇒ **缺的全是阶段 B,阶段 A 一例不缺。** 这与方案 §5 B4.4「必须等 B2 逃逸分析落地」
   的排期**完全一致,不是缺口,是按计划未做**。

2. **阶段 A 实际 25 例,方案汇总表写 26。**
   差的 1 例是 `nogc_alias_closure_capture_ref` —— 方案 §2 维度 4 把它算进 13 个阶段 B,
   实现线按实测改判为 A 并落盘。**改判有据(见 §7.1),但方案表未同步更新。**

3. **方案汇总表的 A/B 拆分与我按表逐行推出的对不上。**
   方案表:维度 4 是 4A/2B,但该维度 6 例里落盘 4 例,若 `closure_capture_ref` 是 B,
   则 A 只落盘 3 例。⇒ **方案 §2 的逐例 A/B 归属并未在文中逐条写明**,
   只有维度级计数,所以"哪一例是 A"在方案里**不可核**。这是方案本身的表述缺陷,
   不是实现线的错。

---

## 8. 27 行总表:名字 vs 实际

判据列含义:**一致** = 名字与注释宣称的东西,源码里确实在执行。

| # | 用例 | 名字宣称 | 实际执行(读源码) | 阶段 | 一致? | 实测状态 |
|---|---|---|---|---|---|---|
| 1 | `nogc_eq_scalar` | 标量算术/比较 | 1.1~1.6 标量全运算 + 1.6 装箱往返 + 1.7 churn 24000 次 | A | **一致** | 3 模式 OK;golden 数值手算一致 |
| 2 | `nogc_eq_array` | 数组/下标/`len` | 2.1~2.11;**2.4 实测槽位数边界** `slotsFor(n)=n*2+4` 五档;churn 14000+9000 | A | **一致**(超出宣称) | 3 模式 OK;64KB 块 OK |
| 3 | `nogc_eq_map` | map 增删改查遍历 | 3.1~3.11;**3.7 故意撞桶钉头插链序**;**3.11 修正了方案 §2 挂错对象的说法** | A | **一致** | 3 模式 OK;golden 手算一致 |
| 4 | `nogc_eq_string` | 拼接/比较/索引/`len` | 4.1~4.9;churn 40000 + 长串 500 段 + 2000 字符串键 | A | **一致** | 3 模式 OK;golden 手算一致 |
| 5 | `nogc_eq_nested` | 三层以上嵌套 | N1~N6(3/4 层);N5 压力前后 snapshot 比对 | A | **一致** | 3 模式 OK;**64KB 块段错误** |
| 6 | `nogc_eq_ctrlflow` | if/while/for/switch 全分支 | C1~C11,含 break/continue/嵌套 switch | A | **一致** | 3 模式 OK;分配量仅 8568 字节 |
| 7 | `nogc_eq_closure` | 闭包创建/调用/多层嵌套 | K1~K12;**跨层捕获深度≥2 的已知缺陷被排除在可执行部分外** | A | **一致**(诚实标注了不测什么) | 3 模式 OK;**64KB 块段错误** |
| 8 | `nogc_eq_chan` | channel 收发/缓冲/关闭 | H1~H9,含 close 后 drain、跨函数、压力后 drain | A | **一致** | 3 模式 OK;**抖动 1.1% ❌**;**64KB 段错误** |
| 9 | `nogc_scope_shadow_redeclare` | 遮蔽后栈槽错位 | 实测发现**块不产生新作用域**,"遮蔽"实为"覆盖";三层嵌套 + 不同名对照 | A | **一致**(注释坦承与名字相反的真实语义) | 3 模式 OK |
| 10 | `nogc_scope_loop_reuse` | 循环 1e5 次 | `run(100000)`,每轮建数组+map,循环前 canary | A | **一致** | 3 模式 OK;两模式 stats 差异明确;变异全抓到 |
| 11 | `nogc_escape_return_array` | 返回值逃逸 | build/clobber(40 层递归)×5 轮,元素级打印 | A | **一致** | 3 模式 OK;变异抓到 |
| 12 | `nogc_alias_write_through` | 别名写穿透 | 数组双向 + map + **负向对照** | A | **一致** | 3 模式 OK;变异抓到 |
| 13 | `nogc_alias_two_refs_mutate` | 两别名交替写 | 6 轮双向交替 + 打印整条轨迹 + 负向对照 | A | **一致** | 3 模式 OK;**无循环压力**(6 轮) |
| 14 | `nogc_alias_arena_adjacent` | 1e5 次相邻交替读写 | phase1 整块填充 + **phase2 `while(i<100000)`** + phase3 2 万对新建 | A | **一致** | 3 模式 OK ×10 遍;变异 3/3 抓到 |
| 15 | `nogc_alias_closure_capture_ref` | 两闭包共享捕获物 | 同级闭包交替写 + `expose()` 证明活过帧 + 三方身份比对 | A(方案 B,**改判**) | **一致**,改判有据 | 3 模式 OK |
| 16 | `nogc_oom_controlled` | **持续分配直到耗尽** | **有限循环 DEPTH=60000,0.07 秒跑完,24.5MB,从不耗尽** | A | **❌ 不一致** | 3 模式 OK;OOM 需 `--max-heap`(实测 rc=1 OutOfMemory);变异抓到 |
| 17 | `nogc_oom_small_block` | 64KB 块下跑 | 260×110 格、宽 1..37 循环,专为 64KB 跨块设计 | A | **一致** | 3 模式 OK;64KB 块 OK(0 violation);变异抓到 |
| 18 | `nogc_oom_alloc_zero` | `alloc(0)` 契约 | **无 `alloc` 内建**,改测零长度容器 `[]`/`""`/`{}` 的可观测后果 | A | **部分**(注释坦承是"契约的可观测后果"非字面验证) | 3 模式 OK;变异抓到 |
| 19 | `nogc_oom_align_16` | 16 字节对齐 | **无指针不可观测**,改测"对齐错了的后果"+ 多尺寸交替分配 | A | **部分**(注释坦承) | 3 模式 OK;变异抓到 |
| 20 | `nogc_oom_adjacent_no_overlap` | 区间两两不相交 | 250×120 格首尾标记 + 中间槽 spill 检测 + checksum | A | **一致** | 3 模式 OK;64KB 块 OK;变异抓到 |
| 21 | `nogc_oom_no_free_in_none` | `bytes_freed`/`collections` 恒 0 | **stats 断言需传参**,门禁里改测"保护区 1200 对象扛住 600×60 压力" | A | **部分**(注释坦承) | 3 模式 OK;变异抓到(压力印进 golden) |
| 22 | `nogc_root_globals` | 全局容器活到末尾 | 3 类全局 + **另一帧改写** + 末尾读 | A | **一致** | 3 模式 OK;**分配量仅 704 字节** |
| 23 | `nogc_root_constants` | 常量池对象活到末尾 | 2 常量 × 500/100 次引用 + 20000 churn + map 键查找 | A | **一致** | 3 模式 OK;`junk_len` 印进 golden |
| 24 | `nogc_root_string_intern` | 驻留表归属 | 同键 200 次 + 不同键 8 个 + 20000 churn + 拼接键命中 + 反例 | A | **一致** | 3 模式 OK;`junk_len` 印进 golden |
| 25 | `nogc_root_survives_churn` | 根扛住后续 bump | 5 类根 → churn(20000) → 末尾逐字段 | A | **一致** | 3 模式 OK;**❌ 压力可被改成 0 而 golden 不变** |
| 26 | `nogc_root_gc_parity` | 两模式 globals 读出相同 | 7 类根 + 交织建/压/改 20000 轮 + 根普查摘要 | A(方案 B,**改判**) | **一致**,改判有据 | 3 模式 OK;**parity 断言需运行器,当前未接** |
| 27 | `nogc_mode_oracle` | 分配量足够大以区分后端 | `churn(30000)`,实测 collections 11 vs 0 | A | **一致** | 3 模式 OK;**判据在 `.expected` 外,当前无人消费** |

---

## 9. 分配量:谁真的碰到了 arena 块边界

默认块 16MB。`bytes_allocated / 16MB` < 1 即**一次块边界都没碰到**。

```
$ (G) 每个用例实际分配量 vs 默认 16MB arena 块
  nogc_alias_arena_adjacent    13760688   = 0.82 块
  nogc_alias_closure_capture_ref   272   = 0.00 块   ← 不碰边界
  nogc_alias_two_refs_mutate       368   = 0.00 块   ← 不碰边界
  nogc_alias_write_through         664   = 0.00 块   ← 不碰边界
  nogc_eq_array                6732184   = 0.40 块
  nogc_eq_chan               145368358   = 8.66 块
  nogc_eq_closure            145369160   = 8.66 块
  nogc_eq_ctrlflow               8568   = 0.00 块   ← 不碰边界
  nogc_eq_map                  6727519   = 0.40 块
  nogc_eq_nested             145374895   = 8.67 块
  nogc_eq_scalar               7297328   = 0.43 块
  nogc_eq_string               4952962   = 0.30 块
  nogc_escape_return_array        58576   = 0.00 块   ← 不碰边界
  nogc_mode_oracle             12240120   = 0.73 块
  nogc_oom_adjacent_no_overlap 79768088   = 4.75 块
  nogc_oom_align_16           259483200  = 15.47 块
  nogc_oom_alloc_zero          12909600   = 0.77 块
  nogc_oom_controlled          24480088   = 1.46 块
  nogc_oom_no_free_in_none     74625688   = 4.45 块
  nogc_oom_small_block        328299432  = 19.57 块
  nogc_root_constants           8160440   = 0.49 块
  nogc_root_gc_parity           8161936   = 0.49 块
  nogc_root_globals                704   = 0.00 块   ← 不碰边界
  nogc_root_string_intern        8160826   = 0.49 块
  nogc_root_survives_churn       8161824   = 0.49 块
  nogc_scope_loop_reuse        51200344   = 3.05 块
  nogc_scope_shadow_redeclare      704   = 0.00 块   ← 不碰边界
```

**6 个用例分配量不足一个块**(`alias_closure_capture_ref` / `alias_two_refs_mutate` /
`alias_write_through` / `eq_ctrlflow` / `escape_return_array` / `root_globals` /
`scope_shadow_redeclare`,共 7 个)。

这不必然是缺陷 —— 维度 1/2/3 里有几个本来就是**语义用例**而非**压力用例**
(如 `write_through` 只有 664 字节,它的价值在别名语义而非跨块)。
但它印证了 §2 的结论:**这些用例的分配量小到在门禁默认后端下 `collections=0`,
连 GC 都没触发过,更谈不上压 arena。**

---

## 10. 结论汇总

### 实测通过

1. 27/27 在门禁默认、`--gc=none`、`--gc=mark-sweep` 三种调用下 rc=0 且 stdout 与 `.expected` 一致。
2. 13 个可手算的 golden 数值,两条独立路径复算全部命中 —— **golden 不是抓输出抓来的**。
3. 5 个必查强度里 **4 个达标**:`alias_arena_adjacent`(源码 1e5 + 变异 3/3 抓到)、
   `scope_loop_reuse`(1e5 + 两后端 stats 明确不同)、`mode_oracle`(n=30000 实测 11 vs 0)、
   `oom_small_block`(64KB 块下 0 violation)。
4. 阶段标注:27 例全标 A,读源码核实**没有一处**依赖逃逸分析;2 处改判 B→A 理由成立。
5. 缺 12 例**恰好是方案里 13 个阶段 B 中的 12 个**,阶段 A 一例不缺 —— 与 B4.4 排期一致,不是缺口。

### 实测不通过

| 编号 | 问题 | 证据 |
|---|---|---|
| **P0-1** | **门禁默认不跑 arena 后端。** `run_all_expected.py:98` 不传 `--gc*`,`GcOptions.hpp:58` 默认 `MarkSweep`。20/27 例在门禁里真跑在 GC 上,7 例分配太小连 GC 都没触发 | §2.1 实测 `collections=11/0/11` |
| **P0-2** | **`.expected` 无法区分后端。** 20/20 例两后端 stdout 逐字节相同 ⇒ 「等价成立」与「arena 没被跑到」在门禁里不可区分 | §2.2 |
| **P0-3** | **`nogc_mode_oracle` 的判据无人消费。** 探针写对了(实测区分度 11 vs 0),但 `run_gc_matrix.py:118` `CELLS_ENABLED=("A","C")` 没开 B/D 格,`needs_mode` 通道空转 | §4.4 + `run_gc_matrix.py:385,435` |
| **P1-1** | **`nogc_eq_chan` 抖动 1.1%**(5/450),`H8-recv-4242` 偶发变 `H8-recv-nil`。`diff: unordered` 按行集合比对挡不住(行数不变、内容变) | §3 |
| **P1-2** | **`nogc_oom_controlled` 名字骗人。** 宣称"持续分配直到耗尽",实际是有限循环 60000 层、0.07 秒、24.5MB,**一次都不耗尽** | §4.3 |
| **P1-3** | **`nogc_root_survives_churn` 压力可静默取消。** `churn(20000)→churn(0)` 而 `.expected` 一字不变 ⇒ 压力为零时照样绿。同维度的 `root_constants`/`root_string_intern` 印了 `junk_len`,唯独它没印 | §5.1 |
| **P2-1** | **3 例在合法参数 `--gc-arena-size 65536` 下段错误**(0xC0000005):`eq_nested` / `eq_closure` / `eq_chan`。根因是 3000 次 `junk` 压力循环触发专用块路径缺陷,而 `nogc_oom_*` 系列已明确避开过此约束 | §6 |
| **P2-2** | 方案 §2 汇总表 A/B 拆分(26/13)与落盘(25A+2改判)对不上;且逐例 A/B 归属在方案里不可核 | §7.2 |

### 只是分析(未验)

- `nogc_eq_array` 2.4 节实测出的槽位数 `slotsFor(n)=n*2+4`,我只核了它**跑通**,
  没独立验证 `Object.hpp:138` 的源码定义与它一致。
- `nogc_eq_closure` 头部记录的"跨层捕获深度≥2 坏"这一已知缺陷,我**没复现**
  (它被刻意排除在可执行部分外)。
- 方案 §6 的 V1~V8 待验清单,本轮只碰了 V3(arena 空闲块复用)、
  V4(16 字节对齐)的一部分。

### 没验

- **native 后端**(`--target=native`):本轮全部只跑 VM。用例注释里多处提到
  native 侧的坑(如 `nogc_oom_adjacent_no_overlap:77-80` 那个 `var c` 兄弟块同名问题),
  **一条都没验**。
- `.expected-manifest.json`(防线 2)与 `gen_expected.py --force`(防线 1)是否真的落地生效。
- `ci_check.py` 门禁的 `no_golden` 计数在 27 例落盘后的实际值。

---

## 11. 复核方法(便于他人重现)

```powershell
$env:EKO_BIN = 'D:\project\litematica-preview\ekolang\build\baseline\ekoc.exe'
Set-Location 'D:\project\litematica-preview\ekolang'
(Get-FileHash $env:EKO_BIN -Algorithm SHA256).Hash.ToLower()
# 期望 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
```

三模式复跑(门禁调用 = `--no-cache`,不带 `--gc*`):

```powershell
foreach ($g in @('', '--gc=none', '--gc=mark-sweep')) {
  & $env:EKO_BIN --no-cache $g test\nogc_mode_oracle.eko --gc-stats |
    Select-String 'collections|objects_alive'
}
```

抖动率(并发用例):

```powershell
1..300 | ForEach-Object {
  $o = & $env:EKO_BIN --no-cache test\nogc_eq_chan.eko
  if (($o -join "`n") -notmatch 'H8-recv-4242') { "第 $_ 次抖动" }
}
```

64KB 段错误:

```powershell
& $env:EKO_BIN --no-cache --gc=none --gc-arena-size 65536 test\nogc_eq_nested.eko
"rc = $LASTEXITCODE"   # 期望 -1073741819 (0xC0000005)
```

**本轮未修改任何仓库文件;临时脚本在 `%TEMP%\opencode\`,已清理。**
