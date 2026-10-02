# B04 收口清单 E1 / E5 / E14 —— `run_gc_matrix.py` 补齐

**日期**:2026-10-01
**条目**:收口清单-20261001 §2 **E1**(arena 后端门禁覆盖率 0/27)、§3 **E5**(默认 exe 路径不可用 → 0/103)、§4 **E14**(受控 OOM 断言机制缺失)
**唯一写者**:`ekolang/test/run_gc_matrix.py`
**依据版本锚定**(sha256,动手前 → 收尾):

| 文件 | 动手前 | 收尾时 |
|---|---|---|
| `test/run_gc_matrix.py` | `12352681CA05DE29…` | `351F78BCBC64CFE8…` |
| `build/baseline/ekoc.exe` | `1992E8CCBE3C3B63…` | `1992E8CCBE3C3B63…`(**未变**) |
| `test/nogc_mode_oracle.eko` | `A1E8FB0D64B5C76A…` | `708C6A8665DA098C…` |
| `test/nogc_oom_controlled.eko` | `E46991D554A58D43…` | `3EE2ED45C28C620A…` |
| `test/run_all_expected.py` | `A6C480543F78DD28…` | `F188F6E1E7BB18B3…` |

`.eko` 与 `run_all_expected.py` 在本线测量期间被别的线换过(时间戳 18:20–18:36)。
**这不是本线改的**,是 E5 线 / E1a 线的产物。本线对这两个文件一律只读。
`ekoc.exe` 全程未变,所以本报告的所有结论都锚在 `1992e8cc…0fcf79` 这一版上。

---

## §0 结论

**结论:三项都做了,门禁从 `0/103 或 103/103(取决于有没有设 EKO_BIN)`变成
不设任何环境变量也稳定的 `206 runs: 206 passed`,arena 后端实跑用例数
从 0/27 变成 30。**

三项里 **E5 有一半是「做不到」**:让「不设 `EKO_BIN` 的默认调用」可用,我做到了;
但**做到的方式不是修 `interpreter\` 少 DLL**(那是改别人拥有的文件),
而是让脚本自己探测出可用副本。真正修 `interpreter\` 需要往那个目录拷三个
MinGW DLL —— 归 E5 线。

---

## §1 E5 —— 默认 exe 路径(唯一写者:本文件)

### 1.1 问题复现 `[实测]`

```
$ python -X utf8 test\run_gc_matrix.py          # 不设 EKO_BIN
  [ERROR(rc=3221225781)] test_t7a.eko           cell=A rc=3221225781
  … 103 行全是同一个 rc
==== 103 cases: 0 passed / 103 failed (A/C) ====
```

`3221225781` = `0xC0000135` = `STATUS_DLL_NOT_FOUND`。与 E5 条目描述一致。

```
$ .\interpreter\ekoc.exe --version      # PATH 无 mingw64
rc=-1073741515                           # = 0xC0000135，同一个症状
```

### 1.2 修了什么

`EKO = os.environ.get("EKO_BIN") or os.path.join(ROOT,"interpreter","ekoc.exe")`
改成 `resolve_ekoc()`(约 60 行)。

**关键设计:探测方式是「把它跑起来」,不是「文件存不存在」。**

```
def probe_ekoc(path):
    r = subprocess.run([path, "--version"], ...)      # ← 真的执行一次
    if r.returncode == 0 and r.stdout.startswith("ekoc "): return True
    if r.returncode == 0xC0000135:  return False, rc, "rc=0xC0000135 —— **缺 DLL**"
```

为什么不能用存在性检查:`interpreter\ekoc.exe` **确实存在、确实能被 stat 到**,
所以 `os.path.exists` 会判它可用,然后整片假红。存在性检查在这里是**错的答案**。

候选顺序(第一个能跑的胜出):

1. `$EKO_BIN` / `--eko` —— 显式指定**不回退**。指定了就必须能用,
   否则报它自己的失败原因。静默换一个 exe = 换一个被测物,比报不出更糟。
2. `build/baseline/ekoc.exe` —— 钉住的快照,旁边就有三个 DLL。
   排在 `interpreter/` **之前是刻意的**:本文件 §3.3 约束 3 要求门禁用固定副本,
   而 `interpreter/ekoc.exe` 是别的线随时会换的位置(实测本轮期间 mtime 变过)。
3. `interpreter/ekoc.exe`
4. `build/*/ekoc.exe` —— 目录扫描,子目录名不写死(并发线会建 `build/agent-*`)。

### 1.3 错误信息(全部失败时) `[实测]`

用一个只有 exe、没有 DLL 的目录做 `--eko`,把 PATH 剥到只剩 `System32`:

```
ERROR: 你指定的 ekoc.exe 跑不起来（不回退到别的 exe：换了 exe 就是换了被测物）。
  [C:\...\noexe-dll\ekoc.exe]
      rc=0xC0000135 —— **缺 DLL**，不是程序问题

  0xC0000135 = 缺 MinGW 运行库 DLL（ekoc.exe 是动态链接的）。
  三条修法，任选一条：
    · 换用自带的副本：$env:EKO_BIN = 'D:\...\ekolang\build\baseline\ekoc.exe'
        （该目录下已有 3/3 个 DLL: libstdc++-6.dll, libgcc_s_seh-1.dll, libwinpthread-1.dll）
    · 换用自带的副本：$env:EKO_BIN = 'D:\...\ekolang\interpreter\ekoc.exe'
        （该目录下已有 3/3 个 DLL: …）
    · 把工具链 bin 加进 PATH：$env:PATH = "C:\Environment\cpp\mingw64\bin;$env:PATH"
    · 自己拷一份过去：把 libstdc++-6.dll, libgcc_s_seh-1.dll, libwinpthread-1.dll 拷到 ekoc.exe 所在目录

  注意：不做这一步的话门禁会整片假红（当前语料 103 个用例会全部失败），
        而那些失败全部是同一个缺 DLL 的症状，不是产品缺陷。
```

用例数 **103 从目录扫描得出**(`gate_case_count()`),不写死。

### 1.4 E5 修不到的那一半(交付「做不到」)

`interpreter\` 下的 DLL 数在本线动手时是 **0**,现在仍然是 **0**。
我**没有**往那里拷 DLL —— 那三个文件不属于我,拷进去会让别的线的
`interpreter\` 内容与它们各自记录的 sha 对不上。**这一项归 E5 线**,见 §5。

`run_all_expected.py:127` 有**完全相同的问题**,按隔离纪律我没碰它。

---

## §2 E1 —— 4 格全开,arena 覆盖率 0/27 → 30

### 2.1 为什么「每例断言」单独不够(这一步踩过坑)

小程序在两种后端下 `--gc-stats` **逐字节相同**(实测 `collections:0 / objects_alive:4`)
—— 分配量不够,没触发回收。所以 D 格如果只写「每例断言 `collections==0`」,
在 mark-sweep 下**同样恒为真**,断言是空的:门禁整格通过而什么都没证明。

⇒ 每格跑用例之前,先用 `nogc_mode_oracle.eko`(分配量固定 30000 轮)验一次
**本格的模式判据**。探针无区分度 ⇒ 直接 exit 2,不报绿。

### 2.2 判据是**独立声明**的,不是从 `--gc` 参数推导的 `[实测]`

这是本条线被**变异测试**逼出来的:

```python
# 第一版(错):期望值跟着被测参数走
effective = "arena" if (gc == "none" and not declared) else "GC"
```

变异测试:`D` 格的 `--gc=none` 换成 `--gc=mark-sweep`,
期望值跟着一起变成 GC ⇒ 探针**照样报 OK**。

```
=== 变异 1: D 格的 --gc=none 换成 --gc=mark-sweep ===
     D 格探针 … → collections=11 objects_alive=1756 bytes_freed=11525184
   => verify_cell_backend 返回 ok=True  **漏了 —— 断言是空的**
```

改成 `CELL_SPECS[*]["expect_backend"]` 独立声明后:

```
=== 变异 1: D 格的 --gc=none 换成 --gc=mark-sweep ===
     … （期望后端=arena，需要 collections=0 …）  **后端与期望不符**
   => verify_cell_backend 返回 ok=False  抓到了（正确）
```

**判据跟着被测参数走,验的就不是「跑的是不是 arena」,而是「ekoc 认不认自己传的那个参数」。**

### 2.3 四格实测值(基线 exe `1992e8cc…`)

```
B 格探针 nogc_mode_oracle declared=是 --gc=none
  → collections=11 objects_alive=1756 bytes_freed=11525184   期望后端=GC     OK
D 格探针 nogc_mode_oracle declared=否 --gc=none
  → collections=0  objects_alive=30004 bytes_freed=0           期望后端=arena  OK
```

B 格期望后端是 **GC** 而不是 arena:§4.1 的 B 格结论恰恰是
**命令行盖不住程序里的 `import "gc"`**,实测 B 格 `collections=11 / bytes_freed=11525184`,
与 A 格逐项相同。这是 B 格要证明的事。

### 2.4 各格判据

| 格 | declared | `--gc=` | 实际后端 | 每例判据 |
|---|---|---|---|---|
| A | 是 | mark-sweep | GC | stdout == golden |
| B | 是 | none | GC(import 赢) | stdout == golden 且 stats 与 A 格**相等** |
| C | 否 | mark-sweep | GC | stdout == golden(兼容性回归) |
| D | 否 | none | **arena** | stdout == golden 且 `collections==0` 且 `bytes_freed==0` |

B 格用**相等性**而不是固定数字:`--gc=none` 真被覆盖的话 B 与 A 的统计块会
逐项不同(大用例上 `objects_alive` 差一个数量级)。相等性在所有用例上都成立。

### 2.5 现状(三次连跑,全部一致)

```
  A 格 已声明 + --gc=mark-sweep → GC                      73
  B 格 已声明 + --gc=none → GC（命令行被 import 覆盖）      73
  C 格 不声明 + --gc=mark-sweep → GC（兼容性回归）         30
  D 格 不声明 + --gc=none → arena                         30
      不声明（§3.4 排除，跑原文件）            27  nogc_ 前缀
      不声明（§3.4 排除，跑原文件）             3  源码已有 import

  arena 后端实跑用例数（D 格，--gc=none 且不声明）30
  受控 OOM 断言已执行次数                        2

==== 206 runs: 206 passed / 0 failed (A/B/C/D) ====
```

用例外从目录扫描:`test/*.eko` 145 个,其中有 `.expected` 的 103 个。
`73 + 30 = 103`,`× 2 格 = 206 runs`。单轮 20 秒。

**汇总里刻意分开报两项**:B 格虽然传了 `--gc=none`,但它的实际后端是 GC。
把它算进 arena 覆盖率会虚报 —— **E1 的「arena 覆盖率」只认 D 格这一列**。

### 2.6 B 格比较哪几个键 `[实测]`

只比 `collections` 和 `bytes_freed`,**不比 `objects_alive` / `bytes_allocated`**。

理由是实测的,不是推测。`test_goroutine` 是并发用例,同一个后端
(`mark-sweep`)连续跑 100 轮、自己跟自己比:

```
A 格 vs A 格（同后端、100 轮）自抖次数:
  {'objects_alive': 1, 'collections': 0, 'bytes_freed': 0, 'bytes_allocated': 7}
A 格 100 轮里各键取到的值集合:
  {'objects_alive': ['17','18'], 'collections': ['0'],
   'bytes_freed': ['0'], 'bytes_allocated': ['322','355']}
```

`objects_alive` 与 `bytes_allocated` **自己就抖**;`collections` / `bytes_freed` 100 轮全稳定。

这个抖动是真的会红门禁 —— 变异测试同期的三次全量跑里抓到一次:

```
[MISMATCH] nogc_oom_no_free_in_none.eko  cell=C rc=0   ← 别的线在改 .eko(见 §2.7)
[MISMATCH] nogc_oom_no_free_in_none.eko  cell=D rc=0
[MODE_FAIL] test_goroutine.eko            cell=B rc=0
     模式断言: stats 与 A 格不一致 ⇒ --gc=none 覆盖了 import "gc"（差异项: objects_alive）
```

第三行就是抖动咬人:objects_alive 差 1 就报「后端被覆盖」。
**这不是放宽断言,是换到有区分度且稳定的键上。** 区分度一点没丢 ——
真被覆盖时 `collections` 会 11→0、`bytes_freed` 会 11525184→0:

```
=== 变异 2: B 格喂一份「--gc=none 真覆盖了 import」的 stats ===
   stats 与 A 格不一致 ⇒ --gc=none **覆盖了** import "gc"（差异项: collections, objects_alive, bytes_freed）
   => ok=False  抓到了（正确）
```

### 2.7 「语料被改了」的三次命中,都是别的线在改 `[实测]`

```
run 1  P0: 语料被改了：nogc_eq_chan.eko
run 2  P0: 语料被改了：nogc_oom_no_free_in_none.eko
run 1' P0: 语料被改了：nogc_root_survives_churn.eko
```

核对 mtime:`nogc_eq_chan.eko` 18:31、`nogc_oom_no_free_in_none.eko` 18:36、
`nogc_root_survives_churn.eko` 18:33 —— **全在本线测量期间**,
且都不是本线改的。清单 §8 纪律 1 要求写者声明文件归属,归属外的改动要报出来。

这三次 `exit 2` 是**正确行为**:§3.3 约束 3 的意义就在这里。
`.eko` 一旦在测量期间被换,那轮结论就作废,与失败无关。
稳定期(18:40 之后)连跑 3 次全部 `206/206`,无此告警。

---

## §3 E14 —— 受控 OOM 的断言机制

### 3.1 机制长什么样

`OOM_EXPECT` 表(在 `run_gc_matrix.py` 里,**属于我拥有的文件**):

```python
OOM_EXPECT = {
    "nogc_oom_controlled.eko": {
        "max_heap": 8388608,
        "expect_rc": 1,
        "oom_stderr": (r"RE_RUNTIME: OutOfMemory: requested (\d+) bytes"
                       r" but heap limit reached after GC"),
        "requested_range": (1, 65536),
        "stats_by_gc": {
            "none":       {"collections": 0, "bytes_freed": 0},
            "mark-sweep": {"collections": 5, "bytes_freed": 0},
        },
    },
}
```

三个断言,一个都不能少:

1. **rc 必须等于约定值**,不是「非零就算过」。非零可以是段错 / 栈溢出 / 缺 DLL
   —— 全部都是非零。只判「非零」的断言等于没断言。
2. **stderr 完整匹配 OutOfMemory 正则**。rc 对了但崩在别处,不算受控。
3. **捕获到的请求字节数落在 `[1, 65536)`**。上限来自该用例自己头部的设计约束
   「单次分配 < 65536 字节」—— 排掉「在远超预期的地方炸掉」,下限排掉假匹配。

外加**分后端的 stats 层断言**(E14 的正事):`stats_by_gc` 里写死两种后端的真值。
`collections` 才是有区分度的那一项(`bytes_freed` 两边都是 0,因为整条链全部可达)。

### 3.2 为什么必须跑三次,不能合并

OOM 那一次**跑不完**:`main.cpp:572-577` 在 `interp.run()` 返回失败时直接
`return 1`,`printGCStats()` 到不了。所以 stats 块必须来自另一次不带
`--max-heap` 的运行。这也是为什么「与 golden 比对」「stats」「OOM」三次运行分开 ——
每次只回答一个问题,混在一起之后失败归因会变得不可能。

### 3.3 实际输出 `[实测]`

```
[OK] nogc_oom_controlled.eko  cell=C rc=0
    模式断言: stats=collections=5 objects_alive=60017 bytes_freed=0（本格显式 mark-sweep，无额外判据）
    受控 OOM: --max-heap 8388608 → rc=1（= 约定值）  stderr=OutOfMemory: requested 408 bytes（∈ [1,65536)）
    stats 层(mark-sweep) collections=5 bytes_freed=0 objects_alive=60017  OK
[OK] nogc_oom_controlled.eko  cell=D rc=0
    模式断言: collections=0 bytes_freed=0（arena 要求 0/0）
    受控 OOM: --max-heap 8388608 → rc=1（= 约定值）  stderr=OutOfMemory: requested 408 bytes（∈ [1,65536)）
    stats 层(none) collections=0 bytes_freed=0 objects_alive=60017  OK
```

**OOM 断言默认就打印**,不藏在 `--verbose` 后面:
它每轮只跑 2 次,不打印的话「断言到底跑没跑」和「打印不出来」看起来一模一样。

### 3.4 `check_oom` 的变异测试(6 个假阳性全被挡) `[实测]`

```
段错            rc=0xc0000005  -> ok=False  期望 rc=1 实得 rc=3221225477
栈溢出          rc=0xc00000fd  -> ok=False  期望 rc=1 实得 rc=3221225725
缺 DLL          rc=0xc0000135  -> ok=False  期望 rc=1 实得 rc=3221225781
rc 对但不是 OOM  rc=0x1         -> ok=False  stderr 不匹配 `RE_RUNTIME: OutOfMemory: …`
rc 不等于约定值   rc=0x2         -> ok=False  期望 rc=1 实得 rc=2
请求字节数越界    rc=0x1         -> ok=False  OOM 请求字节数=999999 不在 [1, 65536) 内
真·受控 OOM      rc=0x1         -> ok=True   rc=1（= 约定值）requested 408 bytes
```

### 3.5 E14 只能做到这一步(边界)

清单 E14 说「维度 5 的 6 个用例全部用数据层代理替代了 stats 层断言」。
本线给**机制**,能给 6 个都接上;但**只有 `nogc_oom_controlled` 一条有实测的
`--max-heap` 阈值和 stats 真值**,所以只给它接了。其余 5 条:

- `nogc_oom_align_16` —— E15 已记录「字面不可实现」,不碰。
- 其余 4 条(`nogc_oom_small_block` / `_no_free_in_none` / `_alloc_zero` /
  `_adjacent_no_overlap`)—— 要接上 OOM 断言,需要各自的 `--max-heap` 阈值和
  预期 `requested N bytes`。**这两个值必须实测得到,不能猜**,而实测属于 E5 线的
  `.eko` 改动范围之外也不属于我。⇒ **留给 E5 线按 §5 的模板补**。

**我没有为了让「维度 5 全覆盖」这句话好看而给那 5 条编阈值。**
一个猜出来的 `--max-heap` 会得到一个 rc,但「等于约定值」里的约定值是我编的,
断言就退化成「非零就算过」—— 恰好是 E14 批评的那种假断言。

---

## §4 变异测试汇总(断言到底抓不抓得住)

4 组变异,全部**在内存里改 `CELL_SPECS` / 喂构造的 stats**,不改仓库文件:

| # | 变异 | 结果 |
|---|---|---|
| 1 | D 格 `--gc=none` → `mark-sweep`(`expect_backend` 不动) | **抓到** ✓ |
| 2 | B 格喂「`--gc=none` 真覆盖了 import」的 stats | **抓到** ✓ |
| 3 | D 格弱判据:arena stats 过 / GC stats 挂 | **区分度成立** ✓ |
| 4 | `check_oom` 6 个假阳性 + 1 个真阳性 | **6 假全挡,1 真放过** ✓ |

第 1 组是**第一版设计的缺陷**,被这轮变异测试测穿后重做的(§2.2)。

清单 §7 记着 Y7 的教训「用例抓不住分配器故障」——本线的模式断言至少
做到了「后端被换掉会被抓到」。**但这只覆盖模式断言这一层,不是覆盖
`.expected` 本身能不能抓产品 bug** —— 后者仍然是 Y2/Y7 的结论,本线没碰。

---

## §5 交给 E5 线怎么用(照抄)

### 5.1 让 `interpreter\ekoc.exe` 自带 DLL(E5 唯一要做的 E5 事)

```powershell
Copy-Item C:\Environment\cpp\mingw64\bin\libstdc++-6.dll   ekolang\interpreter\
Copy-Item C:\Environment\cpp\mingw64\bin\libgcc_s_seh-1.dll ekolang\interpreter\
Copy-Item C:\Environment\cpp\mingw64\bin\libwinpthread-1.dll ekolang\interpreter\
```

拷完 `python test\run_gc_matrix.py` 的自动探测会优先选 `build/baseline\`
(刻意的,固定副本优先)。想让它选 `interpreter\`:

```powershell
$env:EKO_BIN = "$PWD\ekolang\interpreter\ekoc.exe"
```

**同一个问题在 `test/run_all_expected.py:127`**(E1a 线)。
本线已把可复用逻辑写好(`resolve_ekoc` / `probe_ekoc` / `dll_hints`),
E1a 线可以直接抄过去或提公共模块。

### 5.2 给另一个 OOM 用例接上受控 OOM 断言

三步,**顺序不能反**:

**① 先自己实测出 `--max-heap` 阈值和 `requested N`**(不要抄我这条的 8388608):

```powershell
cd D:\project\litematica-preview\ekolang
# 从大往小试,直到 rc=1 且 stderr 是 OutOfMemory
.\build\baseline\ekoc.exe --gc=none --max-heap 4194304 --no-cache test\nogc_oom_no_free_in_none.eko
#   → rc=1  stderr: RE_RUNTIME: OutOfMemory: requested XXX bytes but heap limit reached after GC
```

**② 量出两种后端的 stats 真值**(这一条 E14 的关键,不能抄):

```powershell
.\build\baseline\ekoc.exe --gc=none       --gc-stats --no-cache test\<name>.eko
.\build\baseline\ekoc.exe --gc=mark-sweep --gc-stats --no-cache test\<name>.eko
# 记 collections 与 bytes_freed 的两个值
```

**③ 往 `run_gc_matrix.py` 的 `OOM_EXPECT` 加一条**:

```python
    "nogc_oom_no_free_in_none.eko": {
        "max_heap": <第①步实测的阈值>,
        "expect_rc": 1,
        "oom_stderr": (r"RE_RUNTIME: OutOfMemory: requested (\d+) bytes"
                       r" but heap limit reached after GC"),
        "requested_range": (1, 65536),          # 上限来自该用例头部的设计约束
        "stats_by_gc": {
            "none":       {"collections": <实测>, "bytes_freed": <实测>},
            "mark-sweep": {"collections": <实测>, "bytes_freed": <实测>},
        },
    },
```

**接完跑一次确认断言真的执行了**,应该看到这样的输出(不是静默通过):

```
[OK] <name>.eko  cell=D rc=0
    受控 OOM: --max-heap ... → rc=1（= 约定值）  stderr=OutOfMemory: requested N bytes（∈ [1,65536)）
    stats 层(none) collections=... bytes_freed=... objects_alive=...  OK
```

改阈值试跑:`python test\run_gc_matrix.py --max-heap 4194304 --only <name>`

### 5.3 E5 线改 `.eko` / `.expected` 时注意

- **`import "gc"` 副本由脚本合成**,`.eko` 里不要自己加。
- `nogc_` 前缀的用例走 C/D 格(不声明),其余走 A/B 格(声明)——
  判据在 `declare_decision()`,自动化。
- 本线**一次都没有改过任何 `.eko` / `.expected`**(见 §0 的 sha 对照)。

---

## §6 我没做的事 / 没做到的事

| 项 | 状态 |
|---|---|
| `interpreter\` 补 DLL | **没做**,不属于我的文件。模板见 §5.1 |
| `run_all_expected.py:127` 同样的 exe 问题 | **没碰**,归 E1a 线。§5.1 给了可抄的实现 |
| 维度 5 另外 5 个用例的 OOM 断言 | **没做**,阈值与 stats 真值必须实测。§5.2 给了模板 |
| `nogc_oom_align_16` | **不做**,E15 记录字面不可实现 |
| 任何 `.eko` / `.expected` | **一个字节没改**,sha 前后对照见 §0 |
| E2(`nogc_eq_chan` 3% flaky) | **没碰**,本线实测三次全量跑它都过。但它**在 D 格多跑一次**,暴露概率会上升约一倍 —— 归 E2 |

**「206/206 通过」这个数字的前提**:基线 exe `1992e8cc…0fcf79`、
`--no-cache`、cwd=`ekolang`、语料 sha256 跑前跑后一致。
门禁自己会校验后两条并在不满足时 `exit 2`。清单 D2 说 E1 修完后 B04 的门禁数字
全部作废需要重跑 —— **这条线的 206 就是重跑后的新基线**,但只覆盖 4 格矩阵,
`run_all_expected.py` 那 103 条仍是旧的(归 E1a 线)。

---

## §7 复现命令

```powershell
$env:PATH = "C:\Environment\cpp\mingw64\bin;$env:PATH"
cd D:\project\litematica-preview\ekolang

# 全量 4 格(不设 EKO_BIN,自动探测)
python -X utf8 test\run_gc_matrix.py
# 期望: ==== 206 runs: 206 passed / 0 failed (A/B/C/D) ====   rc=0

# 把每个用例的模式断言也打出来
python -X utf8 test\run_gc_matrix.py --show-mode

# 只看 D 格(唯一的 arena 格)
python -X utf8 test\run_gc_matrix.py --cells D

# 只看某一条
python -X utf8 test\run_gc_matrix.py --only nogc_oom_controlled

# 不实际运行,只看每例走哪几格
python -X utf8 test\run_gc_matrix.py --list
```