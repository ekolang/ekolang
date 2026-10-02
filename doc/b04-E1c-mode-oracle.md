# E6 —— `nogc_mode_oracle` 模式判据落地

**线**:E6 | **日期**:2026-10-01 | **收口清单**:§3 高,`E6`
**依据**:清单 E6 条目(「模式断言未接线。golden 30 字节全是常量;`churn(30000)`→`churn(1)`
仍全绿。stdout 与分配量无关 ⇒ golden **结构上**守不住前提」)+ Y2 F2 + Y7 M1。

## 结论(一句话)

**清单 E6 的判断成立且我独立复现:stdout 结构上抓不住后端前提;我已把前提搬到
`collections` 层并实测出悬崖位置 `n=2570`,建成会变红的判据
`test/verify_mode_oracle.py`(变异验证 5/5 抓住),`.expected` 内容一字未改、
降级声明写在 `.eko` 头部 —— 但「接进门禁」这一步我做不到,且这不是我的文件。**

---

## §0 版本锚定

| 文件 | sha256 (动手前) | sha256 (收尾) |
|---|---|---|
| `ekoc.exe` (`build/baseline/`) | `1992e8cc…0fcf79` | `1992e8cc…0fcf79` **未变** |
| `nogc_mode_oracle.eko` | `a1e8fb0d…bd615f` | `708c6a86…9f5cc` **(我改的,只动注释,见 §4)** |
| `nogc_mode_oracle.expected` | `fb585ad0…75ff1c` | `fb585ad0…75ff1c` **未变**(与 manifest pin 仍逐字节一致) |
| `verify_mode_oracle.py` | (不存在) | `d19d6e52…c890d1` (新建) |
| `run_gc_matrix.py` | `12352681…ac1832` | `8c16e213…410874` **(别人改的,见 §7)** |

exe 与台账 §7 的 `1992e8cc…0fcf79` 一致,全程 4 次独立核验。
`verify_mode_oracle.py` 跑前跑后各算一次 exe sha256,不一致直接 `exit 2`
(方案 §3.3 约束 3)。

---

## §1 独立确认基线(清单要求「先自己独立确认一遍」)

`[实测]` stderr 分流(**清单要求我自己查它在 stdout 还是 stderr**):

```
none       : stdout bytes=280  stderr bytes=0   <- stderr 是空串
mark-sweep : stdout bytes=290  stderr bytes=0
```

⇒ **`--gc-stats` 打在 stdout,stderr 实测 0 字节。** 清单 §4.2 写的「解析 stderr」
**是错的**。`Interpreter.hpp:960-964` 用 `std::cout`,与 `.eko` 头部原记载一致。
我的判据把这条**钉成断言**(`check_stats_on_stdout()`),统计块一旦改道就红。

`[实测]` 两模式统计块:

```
--gc=none        collections=0   objects_alive=30004  bytes_freed=0         bytes_allocated=12240120
--gc=mark-sweep  collections=11  objects_alive=1756   bytes_freed=11525184  bytes_allocated=714936
```

与清单 §0.4 基线(0 / 11)**完全一致**。区分度存在,问题只在于它会被分配量吃掉。

---

## §2 悬崖实测 —— 本条线的核心产出

`[实测]` 逐档扫描(原始输出见下),**悬崖正好落在 `n=2570`**:

```
n        col(none)  alive(none)  col(ms)  alive(ms)  DISCRIMINATES
2568     0          2572         0        2572        NO
2569     0          2573         0        2573        NO     <- 悬崖下沿
2570     0          2574         1        6          yes   <- 悬崖上沿
2571     0          2575         1        7          yes
5000     0          5004         1        2436       yes
10000    0          10004        3        2300       yes
30000    0          30004        11       1756       yes
```

**2569/2570 边界重复 6 次,6/6 完全一致** —— 是确定性阈值,不是时序抖动。

`[实测]` 悬崖下方**整块 stdout 逐字节相同**,不只是 `collections`:

```
n=2568  none:{...objects_alive:2572, collections:0}  ms:{同上}
        full stdout blocks byte-identical across modes = True
n=2570  ...                                              = False
```

`[分析]` **机制**(行号已按 `HeapGC.hpp` sha256 `4d99266f…f87dc3a` 复核,内容逐条比对过):
`:424` `DEFAULT_THRESHOLD = 1024 * 1024`;`:184` 触发条件
`bytes_allocated_ + size > next_gc_threshold_`;`:356-358` 回收后阈值置
`bytes_allocated_ * 2` 但被夹回 1 MiB ⇒ **阈值不长**,
所以 `collections ≈ 总分配量 / 1 MiB`。本探针每轮 408 字节:

```
n=2569  408*2569+120 = 1048272  <= 1048576  -> 不触发   (实测 col=0)  ✓
n=2570  408*2570+120 = 1048680  >  1048576  -> 触发     (实测 col=1)  ✓
n=30000 12240120/1048576 = 11.67 -> floor 11                          ✓
```

模型 4/4 吻合。**悬崖不是玄学,是 1 MiB 阈值除以每轮 408 字节。**

---

## §3 建一个真的判据 —— `test/verify_mode_oracle.py`(新建)

5 条断言,顺序**不是随意的**:

| # | 断言 | 钉住什么 |
|---|---|---|
| 1 | `check_precondition` | **两个后端 `collections` 必须不同**(否则「分配量不足,探针无区分度」) |
| 2 | `check_none_never_collects` | `--gc=none` 下 `collections==0` 且 `bytes_freed==0` |
| 3 | `check_mark_sweep_collects` | `--gc=mark-sweep` 下 `collections>0` |
| 4 | `check_stats_on_stdout` | 统计块在 stdout、stderr 空(钉住 §1 的实测更正) |
| 5 | `check_stdout_vs_expected` | stdout 两行常量(唯一归 `.expected` 的部分) |

**断言 1 必须排第一**,这是我 `--self-test` 实测撞出来的:分配量不足时
断言 3 也会红(`collections=0` 不 `>0`),但那句话说错了 —— 它会把
「分配量不足」报成「默认后端不是 mark-sweep」,把人引去查 `GcOptions.hpp:58`
(默认值是对的),真正原因完全在别处。**失败理由必须指向真正的病因。**

`[实测]` 判据对语料的结果:

```
  --gc=none        collections=0      objects_alive=30004  bytes_freed=0
  --gc=mark-sweep  collections=11     objects_alive=1756   bytes_freed=11525184
PASS: 两个后端可区分(none=0 / mark-sweep=11),stdout 与 .expected 一致
```

`[实测]` **悬崖不是写死的常数,每次运行重新二分实测**(`measure_cliff()`)。
判据里的 `PRECONDITION_MIN_CHURN = 2570` 是**结论**;实测值变了就红,
逼改常数的人同时面对「实测值变了」这个证据。

### 一个设计决定:`parse_stats()` 宁可返回 `None` 也不返回部分结果

`[实测]` 我在探索阶段被这个坑咬过一次 —— 用 PowerShell 写临时探针时,
`Get-Content -Raw` 破坏了编码、吞掉换行,exe 报 `变量 'n' 未声明` 且 `rc=1`,
而我的正则**没匹配上 → 默认成 0 → 两种模式都「0」→ 静默通过**。
差点把「程序根本没跑起来」写成「arena 一次没回收」。

所以 `parse_stats()` 缺任何一个键就返回 `None`,`measure()` 见 `None` 立刻 `Fail`
并说明「这不是 collections=0,是解析失败」。`[实测]` 反向验证:喂它一段
无统计块的 stdout,返回 `None` 并让断言 4 变红。

`[实测]` 这不是假想:`Interpreter.hpp:956` 有一条**降级分支** ——
VM 没暴露 GC 时统计块会变成一句 `=== GC Stats: 不可用（VM 未暴露 GC） ===`
而不是四个数字(该文件 `:950-953` 的注释说这条路径**曾经一直**在走)。
若把它读成 `collections=0`,判据会在「压根没拿到统计」时**静默通过**。
已加成变异 M5 钉住。

---

## §4 决定 `.expected` 怎么办 —— 保留 + 明确降级

**决策:保留内容一字不改,在 `.eko` 头部写降级声明。**

`[实测]` 决定性证据 —— golden 对后端的分辨率是**零**:

```
  n        none==golden   ms==golden   none==ms   backend resolution
  1        True           True         True       NONE
  100      True           True         True       NONE
  2569     True           True         True       NONE
  2570     True           True         True       NONE
  5000     True           True         True       NONE
  30000    True           True         True       NONE
```

6 档全部逐字节相同。**golden 无法区分「两个后端等价」与「arena 压根没跑到」** ——
stdout 层面这两件事同形。它不是后端判据的载体。

**但它不是废的。**`[实测]` stdout 层变异它抓得住:

```
  baseline (unmutated)              golden=match
  len(last) -> len(last)+1          golden=CAUGHT  got='oracle_last 11 1 10'
  drop ORACLE_OK print              golden=CAUGHT
  churn loop never entered          golden=CAUGHT  got='oracle_last 1 0 nil'
  no allocation in churn (tmp=7)    golden=CAUGHT  got='oracle_last 0 nil nil'
```

**它的分辨率下限正好是 `churn(1)`:`[实测]` `churn(0)` 被抓,`churn(1)` 及以上全绿。**
即「循环有没有执行过」它能测,「循环跑了多少次」它一点都测不到 ——
而「跑了多少次」恰恰是 E6 的前提。所以:**保留,降级,后端判据交给专用脚本。**

**为什么降级声明只能写在 `.eko` 而不是 `.expected` 里** `[分析]`:
`run_all_expected.py:342` 把 `.expected` 逐行与 stdout 比对
(`e, g = exp.splitlines(), got.splitlines()`),多一行注释就会让门禁红。
`[实测]` 另有一条硬约束:`test/.expected-manifest.json` 按
sha256 钉住全部 89 个 `.expected`,`nogc_mode_oracle.expected` 的 pin
就是当前的 `fb585ad0…75ff1c`。**改它就得 `--update` 清单 = 触发 E16
那条「`--update` 会引入绕过路径」的已知坑**,而本条线没有任何理由去动它。
⇒ 内容保持逐字节不变是**唯一正确**的选择,降级说明放 `.eko` 头部。
`[实测]` 已确认 `.eko` 里的注释不进 stdout(加注释前后 stdout 与 golden 仍逐字节相同)。

`.eko` 头部新增:悬崖机制与实测值、「`n=30000` 是下界 11 倍余量」、
`churn` 调用处的警告、`.expected` 降级声明及其理由。**代码一行未改**
(`churn(30000)` 与两条 `print` 原样)。

---

## §5 变异验证:证明判据抓得住错

`[实测]` `--self-test`,**只在 `tempfile.mkdtemp()` 的副本上做,仓库语料零改动**
(`finally` 里 `shutil.rmtree`):

```
  [PASS] M1 churn(30000)->churn(1)（悬崖以下，Y7 M1 用的那个变异）
         -> 判据变红: 分配量不足，探针无区分度。
  [PASS] M2 churn(2569)（悬崖下沿，差一个触发点）
         -> 判据变红: 分配量不足，探针无区分度。
  [PASS] M3 模拟『--gc=none 未生效』（用 mark-sweep 的统计冒充 none）
         -> 判据变红: --gc=none 下 collections=11，应为 0。
  [PASS] M4 改坏 stdout 常量（ORACLE_OK -> ORACLE_BROKEN）
         -> 判据变红: --gc=none 的 stdout 与 .expected 不一致
  [PASS] M5 统计块降级为『GC Stats: 不可用』（VM 未暴露 GC）
         -> 判据变红: --gc=none 的 stdout 里没有 '=== GC Stats ==='。
  实测: churn(2569) 无区分度 / churn(2570) 有区分度
  判据里写死: PRECONDITION_MIN_CHURN = 2570
  [PASS] 悬崖位置与写死值一致
self-test: 全部变异都被判据抓住          EXIT: 0
```

M1/M2 是派单点名的那个变异(`churn(30000)`→`churn(1)`,Y7 M1 报 SURVIVED),
现在它**变红且理由正确**。`[实测]` 收尾复核:`.expected` sha256 仍是
`fb585ad0…75ff1c`(与 manifest pin 一致),`.eko` 的 `708c6a86…` 即我注释后的版本。

`[实测]` 额外的反向对照(临时脚本,已清理):

| 注入的故障 | 判据的反应 |
|---|---|
| 语料 `churn(2000)`(悬崖下) | `FAIL: 分配量不足，探针无区分度` + 打印实测悬崖位置 |
| stdout 无统计块 | `parse_stats` 返回 `None`(不是 `0`),断言变红 |
| `--eko` 指向不存在的路径 | `exit 2` + 提示 E5 的 DLL 坑 |

`[实测]` M5(统计块降级)是后来补的第 5 条,触发原因值得记下来:
`Interpreter.hpp:956` 有一条**真实存在**的降级分支,VM 没暴露 GC 时统计块会变成
一句提示而不是四个数字 —— 而本线扫源码时**第一遍把它当成了无关代码**。
把「解析不到数字」和「数字是 0」区分开,在这一条上直接决定门禁会不会静默放行。

---

## §6 变异验证抓出了我自己判据的两个 bug

诚实记录 —— 这两个都是 `--self-test` 报的,不是别人发现的(这也是派单要求
「必须证明判据抓得住错」的实际回报:第一次跑就红了两处):

1. **二分搜索的边界断言写反了。** 我原写 `if disc(hi): raise`,结果
   `churn(6000)` 确实有区分度 ⇒ 每次 `--self-test` 都在这里崩。
   正确的是:下界侧应**无**区分度、上界侧应**有**区分度,两端各测一次,
   否则二分可能停在「整段都无区分度」的区间上,得出假悬崖。
2. **锚点 `churn(30000)` 在我新写的注释里也出现了一次**,`src.replace()`
   于是改写两个位置 —— 首次 `--self-test` 直接抛 `Fail`。
   改成 `_rewrite_churn()`:按行 `partition("//")`,**只改代码段、注释一字不动**,
   并要求代码里恰好命中一次(不唯一就抛 `Fail` 要求人工确认)。
   顺带保证了副本与真语料的差别**只有分配量本身**。

第 2 条的教训:`verify_mode_oracle.py` 自己写的注释里含锚点,
就能把「改副本」这件事变得不确定 —— 与判据要解决的问题同源。

---

## §7 交付不了的部分 ——「接进门禁」不是我的文件

**派单第 2 条要求「跑两次(两个后端)」,我做到了;但要让这条判据在常规门禁里
生效,需要动 `run_gc_matrix.py`(`:118` `CELLS_ENABLED` / `:390` 接线),
而该文件归 E1b 线,我按隔离纪律没碰。**

`[实测]` 附带证据:`run_gc_matrix.py` 的 sha256 在我工作期间从
`12352681…ac1832` 变成 `8c16e213…410874` —— **E1b 正在改它**,我读到的
`:390-392` 接线位置可能已经移动。交接时以 E1b 的当前版本为准。

**当前状态:判据是绿的,但只有手动跑才会红。** 它是一个**可用且已验证**的零件,
不是已接线的门禁。在 `run_gc_matrix.py` 接上之前,分配量被人改小**仍然不会被发现** ——
这一点我不想说得比实际更乐观。

**顺带确认(对 E1b 有用):** `[实测]` 我用**同一个探针**实测了 §4.1 B 格
(「已声明 + `--gc=none` → 命令行不能覆盖显式声明」),结论是**该格的断言成立**:

```
undeclared (真探针)        --gc=none: collections=0    <- arena 赢
import "gc"; (声明版)     --gc=none: collections=11   <- GC 赢，声明未被覆盖
```

⚠ 但有个语法坑:`import "gc"` **必须带分号**,否则报
`错误 [1:1]: import "gc" 后面缺少分号 ';'`(第 3 步我先写成不带分号,
三个后端全部 `rc=1` 才定位到)。

**`[实测]` 另一个可能影响 E1b 的事实(数字在测量期间变了,两次扫描都要贴):**

```
第一次扫描（本线早期）  : 145 个 .eko,真正声明 import "gc"; 的 = 0
第二次扫描（收尾,18:26）: 145 个 .eko,真正声明 import "gc"; 的 = 1
                          -> test_class_map.eko:31  import "gc";
                          LastWriteTime = 2026-10-01 18:20:26
```

那个文件**不是我写的**(不在本线拥有的文件清单里,时间戳落在两次扫描之间)
—— 是**并发线**在测量期间新增的。这正是清单 §8 纪律 1 要防的情况,
我自己撞上了:**「0 个」这个数字在 6 分钟内就过期了。**

⇒ 稳定结论是:**B 格的语料从 0 个变成了 1 个**,且 12 个文件仍只在**注释里**
提到这串字(`nogc_eq_chan.eko:5` 等)。按 §3.3 的做法(在副本末尾追加
`import "gc";`)可对任意语料合成;我的实测说明合成后 B 格判据成立(见上表)。
**任何基于「全仓 N 个」的计数都必须现扫现用,不许写进文档当常量。**

---

## §8 回归核对

`[实测]` 动完 `.eko` 头部后跑全量门禁(`EKO_BIN` 指向带 DLL 的 baseline exe):

```
  both-ok   103
  vm-only   0
  vm-bad    0
  both-bad  0
==== 103 cases: 103 passed / 0 failed (vm/both) ====
```

**103/103,零回归。** 门禁自己对这个用例的判定是 `differential`
(两后端 stats 不同 ⇒ arena 确实被实例化),与我的悬崖结论一致。

`[实测]` `verify_expected_manifest.py` 当前 **exit 2**,报 8 个 `.expected`
在磁盘但不在清单 + `nogc_alias_arena_adjacent.expected` 哈希不一致。
**这不是我造成的**,两条独立证据:

1. 我只改了 `.eko` 的注释,`.expected` 一个字节都没动 ——
   `nogc_mode_oracle.expected` 的 sha256 收尾时仍是 `fb585ad0…75ff1c`,
   与 `.expected-manifest.json` 的 pin **逐字节一致**(已用 Python 核对两次)。
2. `[实测]` `nogc_alias_arena_adjacent.eko` / `.expected` 的 mtime 是 **18:27:48**,
   落在我的工作窗口内但**不在我拥有的文件清单里** —— 是并发线正在改它。

这是清单 **E16**(哈希清单未接入门禁且漏 14 个)的既有状态,归 E16 线。
⚠ 提醒 E16 线:我观察期间那条线正在被并发修改,`--update` 前请确认所有线静止,
否则会把别人**改到一半**的状态登记成基线(清单 §6 D3 已经预警过这条)。

---

## §9 数字台账(全部来自扫描,无写死)

| 项 | 值 | 来源 |
|---|---|---|
| 悬崖位置 | `churn(2569)` 无 / `churn(2570)` 有 | `[实测]` 二分 + 6 次重复 |
| 每轮分配字节 | 408 | `[实测]` `(1048680-1048272)/1` |
| GC 阈值 | 1 MiB (`1048576`) | `[分析]` `HeapGC.hpp:424` |
| `run_all_expected.py` 用例数 | 103 | `[实测]` 全量跑 |
| 真正声明 `import "gc";` 的 `.eko` | **0 → 1 / 145**(测量期间并发线新增 `test_class_map.eko`) | `[实测]` 两次目录扫描,见 §7 |
| 只在注释里提到该串的 `.eko` | 12 | `[实测]` 目录扫描 |
| golden 对后端的分辨率 | **0**(6/6 档逐字节相同) | `[实测]` |
| golden 的分辨率下限 | `churn(0)` 抓得住 / `churn(1)` 抓不住 | `[实测]` |

---

## §10 留给下一线

1. **E1b**:`CELLS_ENABLED` 接上后,B/D 格的判据可以直接调
   `verify_mode_oracle.verify_corpus()`;注意 `import "gc";` 的分号,
   以及全仓 0 个语料声明 GC 这个事实。
2. **`verify_mode_oracle.py` 目前无自动发现者** `[实测]`:仓库里没有任何
   runner 会调它(与其他 5 个 `verify_*.py` 同样处境)。要不要进 CI 属
   清单 §6 的决策范围,我不自行接。
3. **悬崖是 1 MiB 阈值的函数,不是玄学** `[分析]`。若 `HeapGC.hpp` 的
   `DEFAULT_THRESHOLD` 被合法调整,`--self-test` 与 `--measure-cliff`
   会红并打印新实测值 —— **那时该改的是先查清谁动了阈值,不是直接改常数**。
