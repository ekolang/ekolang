# B4.2 维度 5 —— arena 耗尽 实测发现

> **性质:只读实测 + 新增 6 个用例。未改 `interpreter/**` 一行,未改任何别人的
> `.eko` / `.expected`,未执行任何 git 写操作。**
>
> 基线:`build/baseline/ekoc.exe`
> sha256 = `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
> (跑前跑后各校验一次,一致。本机 g++ 16.2.0 MinGW-w64。)
>
> 工作目录一律 `ekolang`;临时工作区 `C:\Users\Public\tmp\opencode\d5` 并复制了
> `test/lib/` 作邻居。

---

## §0 一句话结论

**派单的前提「现状 `gc_oom.eko` rc=0xC00000FD(栈溢出)⇒ 不满足受控 OOM」实测无法复现;
受控 OOM 今天就能做到(靠 `--max-heap`,rc=1 + `RE_RUNTIME: OutOfMemory`)。**
**但同一轮排查里撞出一个更严重的缺陷:`--gc=none` 在「单次分配 > 块大小」时会越界写,
多数情况下 rc=0 而数据是错的 —— 静默损坏,比段错误更难查。**

6 个用例全部落地并全部实测通过(VM + native 双后端 + 三种内存模式)。

---

## §1 派单前提的复核:`gc_oom.eko` 不栈溢出,受控 OOM 已可用

### §1.1 实测(全部 rc 已换算成 16 进制)

| 命令(`test/gc_oom.eko`) | rc | stdout | stderr |
|---|---|---|---|
| 默认(mark-sweep),无 `--max-heap` | **0** | `SHOULD_NOT_REACH` | — |
| `--gc=none`,无 `--max-heap` | **0** | `SHOULD_NOT_REACH` | — |
| `--max-heap 8388608` | **1** | (空) | `RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit reached after GC` |
| `--gc=none --max-heap 8388608` | **1** | (空) | 同上 |
| `--gc=none --gc-arena-size 65536 --max-heap 8388608` | **1** | (空) | 同上 |

带/不带字节码缓存(`--no-cache`)结果一致,排除了缓存干扰。

### §1.2 结论,以及为什么原判会错

`0xC00000FD`(STATUS_STACK_OVERFLOW)**在本基线上一次都没出现**。`gc_oom.eko` 建的
10 万层数组链总共 40800088 字节(实测 `--gc-stats`),约 39MB —— 既不会耗尽堆,
也没有递归,不可能栈溢出。**原判极可能是把别的程序的现象记到了它头上。**

而「受控 OOM」这件事**已经做到了**:`ArenaAllocator` 的 `max_heap_` 路径
(`ArenaAllocator.hpp:312-319` 的 `exceedsMaxHeap`)在**热路径和慢路径都判**,
`--max-heap` 一设就确定性地走完 OOM 路径,rc=1、消息固定、不依赖系统内存状况。
两条路都抛同一个 `OutOfMemoryError`,由 VM 转成 `RE_RUNTIME`。

> **对方案 §6 V2 的回答:V2 可以结清。** `--gc=none` 下 arena 耗尽是**受控 OOM**,
> 不是段错误 —— 前提是**单次分配不超过块大小**(见 §2)。

### §1.3 顺带发现的一处措辞缺陷(不影响功能)

`--gc=none` 走的是 `NoneGC`,它**从不 collect**,但 OOM 消息仍然写
`heap limit reached after GC`。实测 `--gc=none --max-heap` 输出与 mark-sweep
**逐字节相同**。文案在 `--gc=none` 下是错的(说了一个不存在的动作),
属于会误导排查方向的描述错误,归实现线。

---

## §2 【P0 新缺陷】单次分配 > 块大小 ⇒ 越界写,多数情况下静默损坏

这是本轮最重要的产出。**它不属于维度 5 的测试范畴,是维度 5 顺手挖出来的。**

### §2.1 最小复现(14 行)

```eko
var big = [0]
var i = 1
while (i < 2046) { big = append(big, 0); i = i + 1 }   // 请求 65560 字节
print("big len=", len(big))
var small = [7, 7, 7, 7]                                 // ← 越界就发生在这一次
print("small0=", small[0], " big0=", big[0])
```

命令与实测结果:

| 命令 | rc | 结果 |
|---|---|---|
| `ekoc --gc=none --gc-arena-size 65536 probe.eko` | **0** | `small0= nil` ← **错值,应为 7** |
| 同上,另一批运行 | `0xC0000005` / `0xC0000374` | 访问违例 / 堆损坏 |
| `ekoc --gc=none probe.eko`(默认 16MB 块) | **0** | 正确 |
| `ekoc probe.eko`(mark-sweep) | **0** | 正确 |

**8 次连跑:7 次 rc=0 且 `small0= nil`(静默错值),1 次崩溃。**
另一次批跑里同一程序崩了 3 次。**表现形式不确定,而「rc=0 + 数据错」是最坏的一种。**

### §2.2 触发阈值:分界线精确落在块大小上

数组 K 个元素的请求字节数实测为 `88 + 32K`(由 `NoneGC.hpp` 的
`sizeof(ArrayObject)=24 + slotsFor(10)=24 槽 × 16 = 408` 反推,与实测阈值吻合):

| K | 请求字节 | 64KB 块下 | rc |
|---|---|---|---|
| 2044 | 65496 | 放得进当前块 | 0,正确 |
| **2045** | **65528** | 放得进当前块 | **0,正确** |
| **2046** | **65560** | **> 65536 ⇒ 开专用块** | **0 但错值 / 崩溃** |

分界线正好卡在 65536,而 65536 正是 `--gc-arena-size` 的**合法下界**
(实测 `--gc-arena-size 65535` 被 `main.cpp:303` 拒绝并报错)。
**参数自己的下界值就是最容易触发该缺陷的值。**

### §2.3 机制(代码层面,行号对应本基线)

```cpp
// ArenaAllocator.hpp:322 —— 专用块的容量直接取 want,不向上取整
size_t pickBlockSize(size_t want) const { return want > block_size_ ? want : block_size_; }

// ArenaAllocator.hpp:348 / :360 / :361 —— cap 因此可能不是 16 的倍数
const size_t cap = pickBlockSize(want);
blk->capacity = cap;      // cap ≡ 8 (mod 16)
blk->used     = want;

// ArenaAllocator.hpp:200-201 —— 下一笔分配:off > capacity,减法下溢
const size_t off = alignUp(current_->used, kAlign);   // = alignUp(want,16) > want = capacity
if (want <= current_->capacity - off) {               // capacity - off 下溢成 ~SIZE_MAX
    ...
    return dataOf(current_) + off;                    // ← 落在 ::operator new 缓冲区之外
}
```

`:201` 的注释写着「写成减法而不是相加,防溢出」—— 减法确实防了**加法**溢出,
却没防**减法下溢**,而这里恰恰需要防的是后者:`off` 可以合法地大于 `capacity`。

`::operator new` 只申请了 `dataOffset() + cap` 字节,`off = cap + 8` 已经越界。
数组的请求字节 `88 + 32K` **恒为 8 (mod 16)**,所以**每一个超过块大小的数组
都会踩中**,不是偶发的边界巧合。

### §2.4 判别实验:确认是「下一笔分配」触发,不是分配本身

| 变体 | 结果 |
|---|---|
| 超块分配之后**不再分配**(K=2046) | rc=0,输出**正确** |
| 超块分配之后**再分配一次**(K=2046) | rc=0 但 `small0= nil`,或崩溃 |

这与「`capacity - off` 下溢发生在下一笔分配的 `alloc()` 里」一致。

### §2.5 波及范围:默认块大小同样中招

`probe10` 是一个 14 行的字符串倍增程序(把字符串倍增到 32MB):

| 命令 | rc | 结果 |
|---|---|---|
| `ekoc probe10.eko`(mark-sweep) | 0 | `doublings=21 len=33554432 ... P10_OK` 正确 |
| `ekoc --gc=none probe10.eko`(**默认 16MB 块**) | **0xC0000005** | **崩溃** |

**所以这不是「小块的边角问题」。** `--gc=none` 在默认配置下,
只要程序有**任何一次超过 16MB 的分配**(一个 32MB 字符串、一张大数组、
一段大文本),就会越界写。这已经落在普通程序的范围内,
而 `--gc=none` 正是未来默认路径的 arena 那一半。

### §2.6 要修需要动 `interpreter/**` 哪几行(**我没有动**)

归属 M1-B / B2 线。三个改法,任选其一即可,**推荐第一个**:

| # | 位置 | 改法 |
|---|---|---|
| **A(推荐)** | `ArenaAllocator.hpp:322` `pickBlockSize` | 返回 `alignUp(want > block_size_ ? want : block_size_, kAlign)`。让 capacity 恒为 kAlign 的倍数,`off <= capacity` 恒成立,下溢不可能发生。**一处改动,不动热路径。** |
| B | `ArenaAllocator.hpp:201` | 改成 `if (off <= current_->capacity && want <= current_->capacity - off)`。挡住下溢,但没修「capacity 不是对齐倍数」这个状态。 |
| C | `ArenaAllocator.hpp:360` | `blk->capacity = alignUp(cap, kAlign)` 并同步 `::operator new` 的字节数(`:353`)。等价于 A,只是落点不同。 |

**A 的额外好处**:它同时让 `reserved_bytes_` 的语义更准(现在预留的是未取整的 `cap`)。

**修完之后的验收判据**(可以直接用,不用新写测试):
```powershell
ekoc --gc=none --gc-arena-size 65536 <§2.1 的复现程序>   # 期望 small0= 7, rc=0
ekoc --gc=none <§2.5 的 probe10>                          # 期望 P10_OK, rc=0
```
两个都要**连跑 8 次**都稳定 —— 现状是不稳定的,单次通过说明不了问题。

### §2.7 对本维度 6 个用例的直接影响

维度 5 派单里 `nogc_oom_small_block` 那一行写的是「`--gc-arena-size` 调到 64KB
跑同一程序」,**这条命令在修好之前是不安全的**:只要用例里有任何一次 >64KB 的分配,
它就会崩或者静默出错。

因此这 6 个用例全部加了一条**硬设计约束:单次分配 < 65536 字节**
(= `--gc-arena-size` 的合法下界)。这样它们在 64KB 块下能完整跑完、
跨几百次块边界,又不碰专用块路径。约束写在每个文件的头部,
理由指向本文档 §2。**§2.6 修好之后这条约束可以放宽,但不必放宽。**

---

## §3 语言能力边界:维度 5 的哪些断言在 `.eko` 层写不出来

这是维度 5 落地时的真正约束,不是实现 bug,是语言/工具的边界。逐条实测:

| 想要断言的 | 能不能在 `.eko` 里写 | 实测依据 |
|---|---|---|
| 指针 16 字节对齐 | **不能** | 语言无指针类型、无地址运算符、无 `alloc` 内建。`Builtins.hpp:19-35` 的内置表里没有 `alloc`/`malloc`/任何堆接口。 |
| 区间两两不相交 / 单调递增 | **只能间接** | 同上。改用「唯一标记 + 全部存活 + 事后读回」表达(见各用例头部)。 |
| `alloc(0)` 返回唯一非空指针 | **只能间接** | 无 `alloc`。改用零长度容器 `[]` / `""` / `{}` 表达「不得互相污染」。 |
| 捕获 `OutOfMemoryError` | **不能** | 语言**没有 try/catch**;`recover()` 是 `Compiler.hpp:1252-1264` 的**编译期报错**(结构性死代码);`panic()` 直接终止程序。 |
| 断言「rc 明确」 | **不能在门禁里** | `run_all_expected.py:175` 要求 `rc == 0` 且只比 stdout。一旦真 OOM(rc=1)门禁判 FAIL。**门禁里没有任何机制能表达「本用例期望非零退出」。** |
| 读 `--gc-stats` 的 `collections`/`bytes_freed` | **不能在门禁里** | `run_all_expected.py:92` 的命令行只有 `--target=native` + `--no-cache`,**不传任何 `--gc*` 参数**;`ci_check.py:578-581` 也不加。 |

**结论:6 个用例里有 3 条的核心断言(`oom_controlled` 的 rc、`small_block` 的
`--gc-arena-size`、`no_free_in_none` 的 `--gc-stats`)结构性地落在门禁之外。**
这三条我按下面 §3.1 的方式处理,**没有**写成假绿的 `.expected`。

### §3.0 收尾时的实测:`run_gc_matrix.py` 已落地,但 **D 格还没实现**

本维度开工期间 B4.0.3 落地了 `test/run_gc_matrix.py`。实测:

```
$ python test\run_gc_matrix.py --list
  A 格（已声明 + --gc=mark-sweep → GC）      74
  C 格（未声明，合成去 import 副本）        27
  C 格（源文件本身）                         2
==== 103 cases: 103 passed / 0 failed (A/C) ====
  未实现: B/D 两格（§4.2 探针 nogc_mode_oracle 提供阈值，
             解析函数 parse_mode_assertion 已到位）
```

**它现在只跑 A/C 两格,也就是「`--gc=mark-sweep`」那一侧。**
而本维度 6 个用例缺的恰恰是 **D 格(`--gc=none`)** —— 也就是真正压 arena 的那一格。

**这从「推断」变成了「实测」**:§3.1 里那三条「留给 `--gc*` 参数的部分」
目前**确实没有任何 runner 会去跑它们**,因为承载它们的那一格还没写。
B4.3 落地后应当把本维度的 6 个用例纳入 D 格,判据已在各用例头部与本文档 §4.2 写好:

- `nogc_oom_no_free_in_none` → D 格断言 `collections == 0` 且 `bytes_freed == 0`
- `nogc_oom_controlled` → D 格加 `--max-heap 8388608`,断言 `rc == 1`
  且 stderr 含 `OutOfMemory`(§1.1 已实测该输出逐字节确定)
- `nogc_oom_small_block` → D 格加 `--gc-arena-size 65536`(§2 修好后跨 319 次块边界)

**顺带:这 6 个用例在 `run_gc_matrix.py` 的 A/C 格下已经实测 103/103 全绿**
(含本维度的 6 个),说明它们对 GC 后端无害。

### §3.1 处理方式:数据层等价物 + 头部写清边界 + 实测证据留给矩阵运行器

每个用例的头部都有一段「断言范围」,明确写出:门禁里断言什么、
**不能**断言什么、不能断言的原因、以及将来由谁(`run_gc_matrix.py`,B4.0.3)接。
所有 6 个用例在门禁里断言的都是**真实且非平凡**的东西(不是空跑):

| 用例 | 门禁里实际断言的 | 留给 `--gc` 参数的部分 |
|---|---|---|
| `nogc_oom_controlled` | 24MB 不可回收链建完后逐层走完,标记与链结构完好 | `--max-heap` 下的 rc=1 + `OutOfMemory`(§1.1 已实测) |
| `nogc_oom_small_block` | 28600 次相邻分配内容完好(默认 16MB 块下跨 2 次边界) | `--gc-arena-size 65536` 下跨 **319** 次块边界 |
| `nogc_oom_no_free_in_none` | 压力(约 17 倍分配量)之后,保护区 1200 个对象**一个字节都没变** | `--gc-stats` 的 `bytes_freed==0` / `collections==0`(§4 已实测) |

---

## §4 实测数据:三种模式逐字节一致,且模式断言有区分度

§4.2 警告过「小程序的 `--gc-stats` 两种策略下逐字节相同,没区分度」。
**本维度的 6 个用例全部有区分度**,分配量是按这个警告刻意堆上去的。

### §4.1 stdout 一致性(6 用例 × 3 模式 = 18 次运行,0 次不一致)

| 用例 | 默认(mark-sweep) | `--gc=none` | `--gc=none --gc-arena-size 65536` |
|---|---|---|---|
| `nogc_oom_adjacent_no_overlap` | 一致 | 一致 | 一致 |
| `nogc_oom_align_16` | 一致 | 一致 | 一致 |
| `nogc_oom_alloc_zero` | 一致 | 一致 | 一致 |
| `nogc_oom_controlled` | 一致 | 一致 | 一致 |
| `nogc_oom_small_block` | 一致 | 一致 | 一致 |
| `nogc_oom_no_free_in_none` | 一致 | 一致 | 一致 |

(比对方式与 `run_all_expected.py:52-54` 的 `norm()` 一致:CRLF→LF 后逐字节相等。)

### §4.2 `--gc-stats` 区分度

| 用例 | mark-sweep `collections` | mark-sweep `bytes_freed` | arena `collections` | arena `bytes_freed` | arena `objects_alive` |
|---|---|---|---|---|---|
| `adjacent_no_overlap` | **19** | 58951768 | **0** | **0** | 60521 |
| `align_16` | **267** | 258467133 | **0** | **0** | 749729 |
| `alloc_zero` | **12** | 12380181 | **0** | **0** | 83133 |
| `controlled` | **5** | 0 | **0** | **0** | 60017 |
| `small_block` | **70** | 304283992 | **0** | **0** | 572531 |
| `no_free_in_none` | **100** | 73540336 | **0** | **0** | 75025 |

**每个用例的 `collections` 都 > 0(mark-sweep)且 == 0(arena)** ——
6 个都可以直接当 §4.2 意义上的模式探针用。

### §4.3 ⚠ `nogc_oom_controlled` 不能当模式探针(唯一一个)

它的 mark-sweep 与 arena 统计**几乎逐项相同**(`collections` 5 vs 0 是唯一差别,
`objects_alive` 两边都是 60017,`bytes_freed` 两边都是 0)。

**这是设计使然,不是 bug**:不可回收的链在 mark-sweep 下同样一个都回收不掉。
所以 `nogc_mode_oracle` **不要**挑这个用例,挑 `align_16`(267 vs 0)或
`small_block`(70 vs 0)区分度更好。写在这里免得后来的人随机挑一个踩坑。

---

## §5 顺带查清的两件事

### §5.1 方案 §6 V4 是过期条目,不是待修 bug

V4 记的是「`ArenaAllocator.hpp:189` 指针比较缺 cast」。实测:

- 当前文件 390 行,`:189` 在 `~ArenaAllocator()` 里的 `head_ = nullptr;` 附近,
  **与指针比较无关**。
- 真正的指针比较在 `:245-246`:
  `ptr == dataOf(current_) + last_off_`。`ptr` 是 `void*`,右值是 `uint8_t*`,
  `uint8_t*` 会隐式转成 `void*`,**比较是良定义的,不需要 cast,也不会告警**。

该行的注释还专门论证了为什么用「显式记录法」而不是算术比较法(三条理由,
并注明「两种方法恒等价」)。**V4 可以结清,不需要 M1-B 动它。**
`NoneGC.hpp` 文件头也写过同类警告:硬写行号的坐标会过期,应按符号搜。

### §5.2 【native 后端缺陷,与维度 5 无关】同深度兄弟块里重复 `var` 同名变量 → 编译失败

写用例时踩到,已在本维度 6 个用例里规避(两条路径各用各的变量名),但缺陷是真的:

```eko
var c = 0
while (...) { var a = [0]; var c = 0; ... }   // 第一处:生成 long long c = 0LL;
while (...) { var b = grid[r]; var c = 0; ... } // 第二处:生成裸的 c = 0LL;  ← 没有声明
```

生成的 C++ 里,第一处是 `long long c = 0LL;`(行内局部),
第二处只有 `c = 0LL;` —— **声明被丢掉**,g++ 报
`error: 'c' was not declared in this scope`。而 C++ 里第一个 `c` 的作用域
随第一个 while 体结束,第二个 while 体里根本没有 `c`。

机制:native 后端按**嵌套深度**记录已声明变量,而这两个 while 在**同一深度**,
于是第二次 `var` 被当成重复声明。VM 侧完全正常(`nogc_*` 用例在 VM 上全绿),
**只有 `--target=native` 编不过**。

归 B3 线(V6/§2.7 的 native 硬阻塞清单里可以加这一条)。
规避写法:同一个深度上的兄弟块不要重复 `var` 同名变量。

---

## §6 6 个用例的清单与门禁实测结果

全部 `nogc_` 前缀,零重名风险;**全部第一天就带手写 `.expected`**。

| 用例 | 断言的核心 | 单跑耗时 |
|---|---|---|
| `nogc_oom_adjacent_no_overlap` | 30000 个相邻分配,标记唯一、顺序正确、中间槽未被侵入 | ~1.0s |
| `nogc_oom_align_16` | 1..48 宽度数组与等长字符串交替分配,标记/长度/溢出全对 | ~1.0s |
| `nogc_oom_alloc_zero` | 零长度容器与真实对象交替;16 个同键空 map 互不污染 | ~1.0s |
| `nogc_oom_controlled` | 60000 层不可回收链走完,标记和为 1799970000 | ~1.0s |
| `nogc_oom_small_block` | 宽度循环 1..37 的 28600 个 cell,跨 319 次 64KB 块边界 | ~1.0s |
| `nogc_oom_no_free_in_none` | 36000 个对象的压力之后,1200 个保护区对象完好(和 720600) | ~1.0s |

**门禁实测(全部实测通过,非推导):**

```
$ python test\run_all_expected.py --target vm
==== 103 cases: 103 passed / 0 failed (vm) ====

$ python test\run_all_expected.py --target both
==== 103 cases: 95 both-ok / 8 need attention ====
```

那 8 个 `need attention` **全部是别的线的文件**,与本维度无关
(`nogc_eq_array` / `nogc_eq_closure` / `nogc_eq_string` / `nogc_scope_shadow_redeclare` /
`test_chan_type` / `test_channels` / `test_escape_summary` / `nogc_eq_chan`),
**本维度 6 个全部 `both-ok`**(逐条确认过没有任何一条 `nogc_oom_*` 出现在失败列表里)。

**`no_golden` 硬约束(§0.2):实测 42 个,与本维度开工前一致,一个都没增加。**
(145 个 `.eko`,103 个有 `.expected`。)

**`.expected` 全部手写**,未使用 `gen_expected.py` / `mkexpected.py`(§4.3 防线 1 的动机)。
每个 `.expected` 里的数字都独立手算过并与实测对齐 —— 其中
`small_block` 的 checksum 我**先算错了**(写成 409094300,正确是 408994300),
是程序输出纠正了我的注释。这条已写进该用例的注释,作为「golden 不对时先怀疑自己」
的现场记录。

### §6.1 ⚠ 交接项:我的 6 个 `.expected` 尚未登记进哈希清单

本维度开工期间,另一条线落地了防线 2(`test/verify_expected_manifest.py` +
`test/.expected-manifest.json`)。它的规则是
「**磁盘上有 `.expected` 但清单里没有 → P0**」(`verify_expected_manifest.py:318-319`),
所以**本维度新增的 6 个 `.expected` 需要登记**。

实测当前状态:

```
$ python test\verify_expected_manifest.py
未登记（磁盘有清单无）: 14        退出码 2
  · nogc_eq_array / nogc_eq_chan / nogc_eq_closure / nogc_eq_ctrlflow
  · nogc_eq_map / nogc_eq_nested / nogc_eq_scalar / nogc_eq_string   ← 维度 1 的,不是本维度的
  · nogc_oom_adjacent_no_overlap / nogc_oom_align_16 / nogc_oom_alloc_zero
  · nogc_oom_controlled / nogc_oom_no_free_in_none / nogc_oom_small_block  ← 本维度的 6 个
哈希比对: 89 / 103 一致        不一致: 0        僵尸条目: 0        孤儿基线: 0
```

**我没有执行 `--update`,这是有意的,理由三条:**

1. `--update` 是**全量**的(它扫整个 `test/` 重算所有 `.expected` 的哈希),
   会把维度 1 那 8 个不是本维度的、也不是本线审过的 golden 一并登记。
2. `test/.expected-manifest.json` 是 B4.0.2 的交付物,不在本维度分配的文件里
   (派单第 5 条:只碰分配给你的文件名)。
3. 此刻仓库里有 16 条线在并发写入,`--update` 会把别人**可能还在改**的中间态
   哈希固化进清单,反而制造假 P0。

**本维度 6 个 `.expected` 的规范化哈希**(CRLF→LF 归一后,与
`verify_expected_manifest.py` 的 `sha256_normalized` 同口径;6 个文件磁盘上本来就是 LF,
`raw == bytes`,与机器无关):

| 文件 | sha256 | 字节 |
|---|---|---|
| `nogc_oom_adjacent_no_overlap.expected` | `d2f03086002fa60e473afd1c1e773c4320f08a420b9af676170a87c4b3fb41d9` | 105 |
| `nogc_oom_align_16.expected` | `b2232688fe3ab215258bc764c41572fbc7ccdf265e249e999967feed28f02635` | 119 |
| `nogc_oom_alloc_zero.expected` | `1f5eb5836c9a5d572cbc696172e2e7a76144bec863250ec63c277af0db56289f` | 127 |
| `nogc_oom_controlled.expected` | `b14b412ef25cd8ff9fb9d2373e1cfb85ccc6636c9740f383a71f667e309a9933` | 94 |
| `nogc_oom_no_free_in_none.expected` | `dc94ae99a94f1331729da9e92b9d680fff5ef04c17df053841ca7fd3f6c1791c` | 125 |
| `nogc_oom_small_block.expected` | `f880bb72f6e5ea52129f1f71270b58001b8908caeec6dc8303c26c7e9f9bca86` | 139 |

**处置:等 16 条线都落定后,跑一次**
`python test\verify_expected_manifest.py --update` 即可全部登记(它是幂等的全量重算)。
在那之前这道防线是红的,但**它现在就已经是红的**(维度 1 的 8 个),与本维度无关。

---

## §7 需要别的线接手的事项

| # | 事项 | 归属 | 优先级 |
|---|---|---|---|
| 1 | §2 的 arena 越界写(3 处改法已给出,推荐改 `pickBlockSize`) | M1-B / B2 | **P0** |
| 2 | §1.3 `--gc=none` 的 OOM 消息误称 "after GC" | 实现线 | P2 |
| 3 | §5.2 native 后端同深度兄弟块重复 `var` 编译失败 | B3 | P2 |
| 4 | §6 那 8 个 native 失败用例 | 各自的线 | — |
| 5 | §3 的三条「需要 `--gc*` 参数」的断言接入矩阵运行器(`test/run_gc_matrix.py` 已落地) | B4.0.3 | 按原排期 |
| 6 | §6.1 我的 6 个 `.expected` 登记进 `.expected-manifest.json`(**我没有跑 `--update`**,理由与哈希表见 §6.1) | B4.0.2 / 收尾窗口 | 收尾时一次性 |

## §8 本维度的 V 项状态

| 编号 | 状态 |
|---|---|
| **V2**(`--gc=none` 下 arena 耗尽是受控 OOM 还是段错误) | **可结清:受控 OOM**,实测 rc=1 + `RE_RUNTIME: OutOfMemory`。但附 §2 的前置条件。 |
| **V4**(16 字节对齐在 arena 下是否处处满足) | **可结清**:§5.1 的坐标已过期,`:245` 的比较是良定义的。**对齐本身没找到反例**(6 个用例在 64KB 块下全绿),但对齐的**逐字**验证需要 C++ 侧探针,`.eko` 做不到(§3)。 |
| **V3**(`nogc_alias_arena_adjacent` 能否撞出边界 bug) | 本维度**间接支持**:§2 就是一个真实的、能撞出来的 arena 边界 bug,且比 V3 预期的严重。 |
