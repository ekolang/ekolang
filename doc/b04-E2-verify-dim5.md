# B04 收口:E2 / E14 / E15 —— 维度 5 与 channel 门禁的诚实结论

**日期**:2026-10-01
**条目**:收口清单-20261001.md 的 **E2**、**E14**、**E15**(E4 的姊妹项一并处理)
**基线 exe**:`ekolang/build/baseline/ekoc.exe`,sha256 `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`
(与收口清单 §7 台账的 `1992e8cc…0fcf79` 一致;跑前跑后各测一次,未变)

---

## §0 结论(一句话)

**E2 已消除(500/500 稳定,且 `nogc_eq_chan.expected` 一个字节都没改);
E14 的误导性标签已去掉,但 OOM 断言**已经**由 E1b 的 `run_gc_matrix.py` 接进矩阵(不是我做的,也不需要我再做);
E15 是**否定结论 —— ≥16 字节对齐在本语言里无法被任何自动化验证**,方案 §4.3 的硬前置依赖了一个不可验证的前提。**

| 条目 | 处置 | 门禁现状 |
|---|---|---|
| **E2** | 选**①改成确定性**。根因不是用例写法,是运行期缺陷(见 §2) | `nogc_eq_chan` 500/500 稳定,golden 未改 |
| **E14** | 去掉 `OOM_CONTROLLED_OK` → `CHAIN_INTACT_OK`;注释改成「断言分两层」 | OOM/stats 断言已在 `run_gc_matrix.py` 落地并通过 |
| **E15** | **不能**验证。`ALIGN_16_OK` → `NO_CORRUPTION_OK`,头部写明四条不可验证的理由 | 用例保留但不再声称测对齐 |
| **E4 姊妹项** | `NO_FREE_IN_NONE_OK` → `PROT_INTACT_OK`;`:24-32` 的「实测应得」换成实测值 | 同上 |

**我改的 `.expected` 一共 3 个文件,每个只改末行一个 token。** 逐条论证见 §3.3 / §4.3 / §5.3。
**`nogc_eq_chan.expected` 未改** —— 修 E2 不需要动 golden(证据:改前改后 sha256 都是 `bb374f10…208c1`)。

---

## §1 版本锚定

只读线规矩:动手前和收尾各记一次依赖文件的 sha256。

### §1.1 我改的文件(8 个)

| 文件 | 改前 sha256 | 改后 sha256 |
|---|---|---|
| `nogc_eq_chan.eko` | `3e272dbe360c1af0331360efb7eaa92972603cc8002bdb323b0bc448dc310fa7` | `198874a278c51203811c147d36eff3e906eb8bdeb818d691c6f4e9dc5c72fe73` |
| `nogc_eq_chan.expected` | `bb374f10a3d181980704456eef2baff82cc0daa616e6777774dae10b299208c1` | `bb374f10a3d181980704456eef2baff82cc0daa616e6777774dae10b299208c1` **(未变)** |
| `nogc_oom_controlled.eko` | `e46991d554a58d4361fa88bf368737716d34185add5776787d796f40d161d13b` | `3ee2ed45c28c620a6bb0a2b5c9237794462f15fb84780cb0d72bd00a0d5dc12c` |
| `nogc_oom_controlled.expected` | `b14b412ef25cd8ff9fb9d2373e1cfb85ccc6636c9740f383a71f667e309a9933` | `3aceb91d64aba7bad2051d0ec3fb78c1d93ac30c28a1c99591bbc4fed105861a` |
| `nogc_oom_align_16.eko` | `ff8a928334a580e1371b92764f133ff65f9c97848848e81d61ab8bc6c60b29ba` | `1c339df7efbb118f362e07b5e4047e87c9474c2596d04bdde9d58b180c9b89cf` |
| `nogc_oom_align_16.expected` | `b2232688fe3ab215258bc764c41572fbc7ccdf265e249e999967feed28f02635` | `7f8dac969b1788c457db438c0f34e251adb2c4fac406ba4a13af1de2de52c984` |
| `nogc_oom_no_free_in_none.eko` | `c0015948b6eff58f5898b21ed8138dbdba0769f26fca65b7f0a60cdc9489088e` | `47be7e2b62bf6bcaa41402776ac65bf9a4bcbc4d8889bd100ea55dd3209cf363` |
| `nogc_oom_no_free_in_none.expected` | `dc94ae99a94f1331729da9e92b9d680fff5ef04c17df053841ca7fd3f6c1791c` | `5ddae9b36651fbfb2d694a1a9defb489fc2e75bc495e1909b0c1ca3f1c4d7474` |

### §1.2 我依赖但**没有**改的文件(只读)

| 文件 | sha256 | 用途 |
|---|---|---|
| `ekolang/build/baseline/ekoc.exe` | `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79` | 全部实测的被测物 |
| `interpreter/vm/VMOptimized.hpp` | 见 §2.4 | E2 根因定位 |
| `interpreter/core/Object.hpp` | 见 §2.4 | E2 根因定位 |
| `interpreter/core/Types.hpp` | 见 §4.2 | E15 否定结论的根据 |
| `interpreter/core/Opcode.hpp` / `core/Builtins.hpp` | 见 §4.1 | E15 否定结论的根据 |

### §1.3 目录扫描得到的数字(不写死)

```
test/*.eko      = 145
test/*.expected = 103
门禁用例数(run_all_expected.py 自己枚举 .eko∧.expected)= 103
```

---

## §2 E2:`nogc_eq_chan` 随机红 —— 定位与处置

### §2.1 先复现

`[实测]` 200 次,默认后端(exe sha256 `1992e8cc…0fcf79`):

```
exe sha256 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
gc_arg     = <none>
unordered  = True
runs=200  match=188  mismatch=12  rate=6.00%
  FAIL iter=56 rc=0 stderr=<no stderr>
  ... (12 次全部 rc=0,全部无 stderr)
```

**12/12 是同一个形状**,没有一个是别的:

```
MISSING (在 .expected 里、stdout 里没有): ['H8-recv-4242']
EXTRA   (在 stdout 里、.expected 里没有): ['H8-recv-nil']
stdout 行数 = 19(与 .expected 的 19 行相同 —— 不少行,只是有一行的值错了)
```

**所以不是丢行、不是超时、不是 rc 不对** —— 是并发段第 1 行的值错了。这与 Y3 §3 的定位一致,并给出了具体是哪一行。

### §2.2 3% 发生在哪一步:接收,不是发送 / 关闭 / 缓冲

`[实测]` 分后端各 200 次(token 多重集比对,忽略行序与行切分):

| 后端 | token 不符 | 行不符 | rc≠0 | 不同的 token 形状 |
|---|---|---|---|---|
| 默认(mark-sweep) | 6/200 = **3.0%** | 6/200 | 0 | 2 |
| `--gc=none` | 18/200 = **9.0%** | 18/200 | 0 | 2 |
| `--gc=mark-sweep` | 21/200 = **10.5%** | 21/200 | 0 | 2 |

三档里**唯一多出来的 token 永远是 `H8-recv-nil`**,别的 token 一个都不多。
⇒ 失败点唯一:`worker()` 里的第一句 `print("H8-recv-" + (<-c0))`。

**⇒ 收口清单 §E2 记的「3%」实测复现了(默认后端 3.0%),但它随负载浮动到 9~10.5%。**
**⇒ 这不是 arena/GC 问题**:三种后端下失败形状完全一样,只是概率不同。
**⇒ E1 的 arena 门禁落地后(`run_gc_matrix.py` 现在 D 格真的跑 `--gc=none`),
这个用例的失败率会从 ~3% 升到 ~9%。**

### §2.3 决定性实验:值一直好好待在缓冲区里

`[实测]` 四个探针(源码见 §6),每个跑 200 次。

**探针 F —— 缓冲 1 且 `go` 之前填好**(接收方不可能 park,必走快速路径):

```
200/200 = 100.0%  rc=0  main-sent | recv=4242 | worker-end
```

⇒ channel 的传参、类型、快速路径**全都是好的**。

**探针 G —— 无缓冲 + `go` 之后立刻 send**(与 `nogc_eq_chan` 并发段同构):

```
193/200 = 96.5%  main-sent | recv=4242 | worker-end
  7/200 =  3.5%  main-sent | recv=nil  | worker-end
```

⇒ 复刻出 3.5%,与 §2.2 同量级。

**探针 H —— 强制 park**(`go` 之后主协程先忙 300000 轮再 send,收方几乎必然先到):

```
200/200 = 100.0%  tokens=[300000, main-sent, recv=nil, spin=, worker-end]
```

⇒ **1 次就复现,不需要跑 200 次。** 不同的 token 形状只有 1 种。

**探针 J —— 决定性**:同一个 channel 上连续收两次,发送方只发一次。

```
199/200 = 99.5%  tokens=[300000, a=nil, b=4242, main-sent, spin=, worker-end]
```

**这是全篇最关键的一条。** 它同时证明三件事:

1. 发送方的 `4242` **确实进了 channel 缓冲区**(否则第二次 recv 不可能拿到它);
2. 接收方的第一条 `OP_CHAN_RECV` **被整条跳过了**(值没被消费,所以留在缓冲区里等第二次 recv);
3. `registers[dst]` **从未被赋值** —— 所以打印出来的是接收前的残留值 `nil`。

> 那 1/200 的 `a=4242` 是**我探针自己造的死锁**,不是运行期缺陷:第一次 recv 走了快速路径把 4242 消费掉,第二次 recv 在空缓冲区上 park,而发送方不会再发。在 Go 里这同样死锁。
> 我一度把它当成「第二个缺陷」,自查后撤回。**这条要写清楚,免得下一个人当成 VM 缺陷去查。**
> 顺带实测到一件与门禁有关的事:这种死锁下 ekoc 走 `waitAllDone` 的 5s 看门狗,**`rc=0`**、stderr 一句 `warning: 协程未在 5s 内全部结束，强制退出`、stdout 静默截断(实测 `elapsed_ms=5104`)。
> ⇒ 对门禁的含义:一个挂死的用例会以「rc=0 + 输出少几行」的形式出现,而不是超时。`run_all_expected.py` 的 8s 超时抓不到它。这不是语言缺陷,是看门狗与退出码的契约问题,建议单独立项。

### §2.4 根因(读码,`[分析]`,但被 §2.3 的实测锁死)

`interpreter/vm/VMOptimized.hpp` 里 `#define ip (cur->pc)`(`:60`),所以「ip」就是任务自己的 pc。

**全 VM 的可挂起指令, park 之后都会把 pc 回退,好让恢复后重跑本指令:**

| 指令 | 位置 | 回退量 |
|---|---|---|
| `op_chan_send` | `:2104` | `cur->pc -= 3` |
| `op_sock_accept` | `:2820` | `cur->pc -= 3` |
| `op_sock_read` | `:2835` | `cur->pc -= 3` |
| `op_sock_write` | `:2854` | `cur->pc -= 4` |
| `op_task_join` | `:2942` | `cur->pc -= 3` |
| **`op_chan_recv`** | **`:2147-2151`** | **没有** |

```cpp
// VMOptimized.hpp:2147-2151
cur->wait_chan = chan;
cur->wait_chan_recv = true;
cur->park();
return 0;   // 必须退出解释循环并交还 OS 线程
```

`:2784-2785` 的设计约定写着「操作数在挂起前已全部读完,所以恢复时不需要重新取指 —— cur->ip 正好指向下一条指令」。
**这条约定对「park 前就把 `registers[dst]` 写好了」的指令成立;`op_chan_recv` 不满足它** ——
它在 park 路径上**既不回退 pc、也不写 `registers[dst]`**。于是唤醒后解释器从下一条指令继续,
接收结果寄存器保持原值。

`:2087-2091` 的发送侧解释了为什么这个缺陷只在**收方先到**时可见:

```cpp
if (chan->send(registers[valReg])) {      // 无缓冲时恒真(见下)
    if (sched) wakeChannelWaiter(chan, true);
    DISPATCH();
}
```

而 `core/Object.hpp:416`:

```cpp
if (capacity > 0 && buffer.size() >= capacity) return false;   // capacity==0 时短路
buffer.push_back(val);                                          // 无缓冲也照收
```

`capacity == 0` 时守卫被短路,**无缓冲 channel 的 send 永远成功进缓冲区,不做 rendezvous**。
这本身是第二处偏离 Go 的地方(Go 的无缓冲 send 必须等到有接收方),但正是它让 §2.3 的现象可观测。

### §2.5 处置:选①,把用例改成确定性的

**为什么不选②(挪出门禁 + 宽松比较):**

- 「宽松比较」解决不了这个问题。失败**不是顺序问题**,而是**内容错了**
  (`H8-recv-4242` vs `H8-recv-nil`)。宽松比较最多能容忍行序,容忍不了值错。
- `[实测]` 这不是抬杠:本文件带 `diff: unordered` 标记,`run_all_expected.py` 的
  `compare()`(`:120-123`)对它做的是**排序后的行多重集**比对 ——
  **它已经容忍行序了,而 3% 的失败照样穿透它**,因为多出来的是一个**新 token**
  (`H8-recv-nil`),排序救不了。
  我自己复核时还差点栽在这里:一次收尾脚本用了**有序**比较,`--gc=none` 下报了 DIFF,
  逐行看只是「协程的 8 行排在了主协程 3 行前面」—— 正是这个标记存在的理由。
  ⇒ **「已经开了宽松比较」不等于「宽松比较能解决」**,这两件事要分开说。
- 放宽比较会让这一行变成**永远不响的断言** —— 那正是 E14/E15 点的「误导性标签」,
  只是换了个方向:从「名字骗人」变成「断言不响」。
- 收口清单 §8 第 6 条:不许为了报出绿灯而放宽断言。

**① 具体怎么做(只改 `.eko`,golden 不动):**

把并发段交接从「无缓冲 + `go` 之后 send」改成「缓冲 1 + `go` 之前填好」:

```diff
-c10 := make(chan int, 0)
+c10 := make(chan int, 1)
 w1 := make(chan int, 3)
+c10 <- 4242
 w1 <- 101
 w1 <- 102
 w1 <- 103
 go worker(c10, w1)
-c10 <- 4242
 print("H8 main-sent")
```

四次接收全部命中 `ChannelObject::recv()` 快速路径,**没有一条会 park**。
`nogc_eq_chan.expected` 因此**一个字都不用改**(实测 sha256 改前改后相同)。

**覆盖面收窄了,如实说明:** 不再覆盖 rendezvous(阻塞式交接)语义。
**这不是我选择的取舍 —— 无缓冲交接的值传递在这个 VM 上当前根本不存在**
(值送不到收方,§2.3),所以门禁**没有任何东西可以断言**。断言一个 3% 不成立的行为、
就是把 bug 固化成基线,那是本项目的红线。
修好 `op_chan_recv` 之后应当把无缓冲交接补回来,`.eko` 头部第 9 节写了怎么补。

**H1~H7 七个非并发断言一个都没动**(缓冲、关闭后取完、交错收发、跨函数、
分配压力后取出、字符串混装)—— 收窄只发生在并发段。

### §2.6 处置后的验证

`[实测]` **500 次 × 2 后端**,token 级与行级都比:

```
nogc_eq_chan  default    N=500  token-mismatch=0  line-mismatch=0  rc!=0=0  distinct-token-shapes=1
nogc_eq_chan  --gc=none  N=500  token-mismatch=0  line-mismatch=0  rc!=0=0  distinct-token-shapes=1
```

- 「不同的 token 形状 = 1」比「mismatch = 0」更强:它说明 500 次输出的
  **token 多重集完全相同**,不是「碰巧没踩到」。
- `run_gc_matrix.py --only nogc_eq_chan`:**2 runs / 2 passed**(C 格 mark-sweep + D 格 arena)。
- `run_all_expected.py` 全量:**103 passed / 0 failed**。

---

## §3 E14:`nogc_oom_controlled` 的误导性标签

### §3.1 受控 OOM 能力:实测存在,而且**已经接进门禁了**

`[实测]` 派单里说「缺的只是把它接进门禁的机制」。**复核结果:那条机制现在有了,是另一条线做的。**

```
ekoc --gc=none --max-heap 8388608 --no-cache test/nogc_oom_controlled.eko
  rc     = 1
  stdout = <完全为空>
  stderr = 错误 [0:0]: RE_RUNTIME: OutOfMemory: requested 408 bytes but heap limit reached after GC
```

三种传法都成立(默认后端 / `--gc=none` / `--gc=none --gc-arena-size 65536 --max-heap 65536`),
都是 `rc=1` + 同一条 stderr。

**关键实测:OOM 时 stdout 一行都没有。** ⇒ OOM 的证据**只能**来自 rc + stderr,
stdout 永远拿不到。这是「断言必须在 runner 侧」的根本原因。

`test/run_gc_matrix.py`(`OOM_EXPECT`, `:440-455`)已实现,且**分三次独立运行**:

1. `rc==0` 那次:stdout 与 `.expected` 逐字节比对;
2. 不带 `--max-heap` 那次:`--gc-stats` 拿 `collections`/`bytes_freed`,**分后端写死判据**;
3. `--max-heap 8388608` 那次:`rc` **必须等于约定值 1**(不是「非零就算过」),
   stderr 必须匹配正则,请求字节数必须落在 `[1, 65536)`。

`[实测]` 我跑它,我的用例全过:

```
[OK] nogc_oom_controlled.eko  cell=C rc=0
    受控 OOM: --max-heap 8388608 → rc=1（= 约定值）  stderr=OutOfMemory: requested 408 bytes（∈ [1,65536)）
    stats 层(mark-sweep) collections=5 bytes_freed=0 objects_alive=60017  OK
[OK] nogc_oom_controlled.eko  cell=D rc=0
    受控 OOM: --max-heap 8388608 → rc=1（= 约定值）  stderr=OutOfMemory: requested 408 bytes（∈ [1,65536)）
    stats 层(none) collections=0 bytes_freed=0 objects_alive=60017  OK
```

**它的 `stats_by_gc` 期望值与我独立实测的完全一致**(none: `collections=0 bytes_freed=0`;
mark-sweep: `collections=5 bytes_freed=0`),互为印证。

### §3.2 本语言为什么自己做不到(所以断言归 runner)

`[实测]` + `[分析]`:

- 语言**没有 try/catch**。`recover()` 是 `Compiler.hpp:1252-1264` 的编译期报错(结构性死代码),
  `panic()` 直接终止。⇒ `.eko` 里**观测不到 OOM 的类型**。
- `--max-heap` / `--gc-stats` 是 **runner 侧命令行开关**。`core/Builtins.hpp` 的内建清单里
  没有任何内存尺寸查询或分配控制(`alloc` 实测 `变量 'alloc' 未声明`)。
  ⇒ `.eko` **无法自己设置这些开关**,也无法自己表达「本用例期望非零退出」。
- OOM 时 stdout 为空(§3.1)。⇒ 就算能观测类型,也观测不到。

**⇒ 派单要求的「断言是 `OutOfMemoryError` 且 rc 明确」,`.eko` 结构上做不到。**
这条断言的正确归属就是 `run_gc_matrix.py`,而它已经在那里了。

### §3.3 我改了什么,以及 `.expected` 那一行为什么是对的

**改动:**末行 token `OOM_CONTROLLED_OK` → `CHAIN_INTACT_OK`。头部注释改成「断言分两层」。

**为什么这个新值是正确的(不是「跑一遍存下来」):**

1. 本文件从头到尾**没有断言过 OOM**,所以任何含 `OOM` 的名字都是假的。
   新名字只描述它真正断言的那件事:**一条 60000 层的链建完之后完整无损**
   (`walked` / `stamp_bad` / `shape_bad` / `stamp_sum` 四行就是那个断言)。
2. 新名字**不覆盖范围**:它没说「没有 OOM」,也没说「arena 正确」,只说「链没坏」。
3. **独立验证方式(不是靠跑):**
   - 逐字比对:`.expected` 只改了第 5 行一个 token,其余 4 行**逐字节未动**
     (改前 `b14b412e…` / 改后 `3aceb91d…`,长度 94 → 92,差 2 字节
     = `OOM_CONTROLLED_OK`(18) − `CHAIN_INTACT_OK`(16))。**长度差与 token 长度差精确相符**,
     说明没有顺手改到别的东西。
   - 语义验证:那 4 行的值(`depth=60000` / `walked=60000` / `stamp_bad=0 shape_bad=0` /
     `stamp_sum=1799970000`)是 `arrival` 顺序推出来的独立可复算量,不是我重新生成的。
   - 门禁验证:`run_all_expected.py` 全量 103/103 通过,且 `run_gc_matrix.py` 的
     C/D 两格都 `[OK]` —— **stdout 与新 golden 逐字节相符**。
     如果 token 只改了 `.expected` 没改 `.eko`(或反过来),这两处都会红。

---

## §4 E15:≥16 字节对齐 —— **否定结论**

**结论:不能。这个前置在本语言里无法被任何自动化验证。**
派单给的处置是「不能 → 把 `.eko` 注释改成明确的『本语言无法验证此前置』」,我按这个做了,
并把末行 token 从 `ALIGN_16_OK` 改成 `NO_CORRUPTION_OK`。

### §4.1 理由一:语言里拿不到地址 `[实测]`

```
var p = &x        → rc=1  错误 [2:9]: 期望表达式（遇到 '&'）
var p = alloc(16) → rc=1  错误 [1:9]: 变量 'alloc' 未声明
```

`&` **不在文法里**(不是「未实现」,是解析器直接拒)。没有 `alloc` 内建。
`core/Builtins.hpp` 的内建清单里没有任何地址/尺寸查询。

### §4.2 理由二:接上死掉的 opcode 也看不到分配器 `[分析]`

`VMOptimized.hpp` 的分发表里有 `OP_PTR_ADDR` / `OP_PTR_DEREF`(`:798-799`,实现 `:2316-2337`),
但 `Compiler.hpp` 里**零处**发射它们(全仓 grep 只命中 `Opcode.hpp` 的枚举、
`EscapeSummary.hpp` 的 case 标签、VM 分发表)。**即使接上:**

```cpp
// VMOptimized.hpp:2320-2321
registers[dst] = Value::fromInt(reinterpret_cast<int64_t>(&registers[src]));
```

`op_ptr_addr` 返回的是**寄存器窗口里某个槽的地址**,不是分配器块的地址。
寄存器窗口的对齐由编译器和 `Value` 数组决定,与 `ArenaAllocator` 毫无关系。
⇒ 这条路看到的是「VM 寄存器槽」,**永远测不到 arena 块**。

### §4.3 理由三(最根本):语言里没有任何类型要求 16 字节对齐 `[分析]`

`core/Types.hpp` 的类型集是 `NIL / INT / FLOAT / DOUBLE / STR / BOOL / LIST / DICTIONARY`。

- 最宽的标量是 `DOUBLE`(float64)⇒ 要求 **8** 字节对齐;
- `STR` / `LIST` / `DICTIONARY` 是对象头 ⇒ 也是 8;
- 其余更窄。

**⇒ 一个把指针对齐到 8 而不是 16 的分配器,能让本用例的每一条断言都通过。**
断言再密也分辨不出 8 与 16 —— 因为语言里**没有任何值的读写会因此出错**。

**这不是推测,恰恰就是本用例头部自己引用的那个历史 bug 的形态。**
`ArenaAllocator.hpp` 的 Block 注释记录:初版 `dataOffset()` 返回 32 而 `blk->data` 实际在 24,
**所有返回指针 mod 16 == 8**。而那个用例头部写着「所以本用例的作用是:
**在标记位方案落地之前就把对齐回归钉住**」。

**⇒ 本用例(以及任何后果代理式的 .eko)根本抓不到它要抓的那个 bug。**
「少 8 字节对齐」在 x64 上不立刻崩,double 照样读得出 —— 这正是 `.eko` 测不出的原因。

### §4.4 理由四:对齐取整策略也无法从 `.eko` 里观测 `[实测]` + `[分析]`

`[实测]` `--gc-stats` 的**全部**输出只有四个计数:

```
=== GC Stats ===
  bytes_allocated: 259483200
  bytes_freed: 0
  objects_alive: 749729
  collections: 0
```

**没有地址、没有块尺寸、没有对齐字段。**
`--gc-arena-size` / `--max-heap` 都是 runner 侧命令行开关,语言里没有内建能设。

`[分析]` 而且即使能测,量到的也只是**步长**(每次分配占多少字节)。
**步长是 16 的倍数并不蕴含基址是 16 对齐** —— 基址偏 8、步长 16 同样给出 16 的倍数步长,
**恰恰就是那个历史 bug 的形状**。

### §4.5 对方案 §4.3 的实质性修正

**方案 §4.3 把「分配器返回 ≥16 字节对齐的指针」当硬前置。这个前置在语言层不可验证。**
⇒ 它不能靠 `.eko` 门禁来兜底。要验证必须在 **C++ 侧**加探针,二选一:

1. **直接断言**:在 `ArenaAllocator` 的返回路径上断言
   `reinterpret_cast<uintptr_t>(p) % 16 == 0`(白盒单测);
2. **变异测试(更强,推荐)**:注入一个**故意少对齐 8** 的分配器,
   确认 C++ 探针会红。这能证明探针本身有区分度 ——
   这正是收口清单 §0 第 2 条表扬 Y7 的那种手法(变异测试证明用例抓得住故障)。

**在 C++ 探针落地之前,方案 §4.3 不应假定这条前置已被守住。**

### §4.6 那本用例还测什么,以及 `.expected` 那一行为什么是对的

**保留**,因为它测的是上面 (3) 的反面:「即使对齐不是 16,分配器也没有踩坏别人的数据」。
这件事可测且有价值 —— 它守「块边界算错」「padding 算错」「相邻块互相覆盖」,
这类缺陷不依赖具体对齐值,正是 arena 相对 mark-sweep 最容易出问题的地方。

**`.expected` 改动论证(同 §3.3 的标准):**

1. `ALIGN_16_OK` 宣称了一件本用例做不到的事(§4.1~4.4),属收口清单 E14 同类的误导性标签,
   且派单明令「**不许留一个『看起来在测对齐』的用例**」。
2. 新 token `NO_CORRUPTION_OK` 只描述它真正断言的那件事:`len_bad` / `stamp_bad` /
   `spill_bad` / `str_bad` / `canary_bad` **五个全 0**,即多种尺寸紧挨分配后没有任何块被踩坏。
3. **独立验证方式:**
   - 长度对账:119 → 124 字节,差 **+5** = `NO_CORRUPTION_OK`(16) − `ALIGN_16_OK`(11)。
     **精确相符**,说明只改了末行一个 token。
   - 前 4 行逐字节未动(`rounds= 300  kmax= 48` / `objs_checked= 14400` / 五个 bad 计数)。
   - 门禁验证:`run_all_expected.py` 103/103 + `run_gc_matrix.py --only` C/D 两格全过。
   - **文件名保留 `align_16`** —— 改名会打乱门禁用例清单和 E16 的哈希清单,
     而 `.expected-manifest.json` 不是我的文件。**改名是管理者的决定**,我在 §7 提出来。
     头部注释已把这件事写明,不留「看起来在测对齐」的暗示。

---

## §5 E4 姊妹项:`nogc_oom_no_free_in_none`

### §5.1 把「实测应得」的**预测**换成**实测值**

原 `:24-32` 写的是「实测应得:bytes_freed: 0 / collections: 0」。我实测了(§1.2 的同一个 exe):

```
nogc_oom_no_free_in_none  --gc=none   bytes_freed: 0        collections: 0     objects_alive: 75025
nogc_oom_no_free_in_none  默认后端    bytes_freed: 73540336 collections: 100   objects_alive: 1727
```

**⇒ 预测成立,但有一处必须补上的事实:有区分度的是 `collections`(0 vs 100),不是 `bytes_freed`。**
默认后端下 `bytes_freed` 高达 **73MB**,因为它**真的回收了**。
所以「bytes_freed 恒为 0」这句话**只在 `--gc=none` 下成立**,必须分后端写死判据。
这一条我写进了 `.eko` 头部 —— **用同一个判据套两种模式,等于把两者的差异抹掉,
而那正是本用例要守的东西。**

### §5.2 门禁里做不到的部分(结论不变)

`run_all_expected.py` 只传 `--no-cache`,只比 stdout、不看 stderr、不解析统计字段
⇒ 「bytes_freed / collections 恒为 0」在它里面做不到。这条归 `run_gc_matrix.py`。
**我没有在 `OOM_EXPECT` 里给它加条目**(那是 E1b 的文件);建议加,值就是上面两行。

### §5.3 `.expected` 那一行为什么是对的

**改动:**`NO_FREE_IN_NONE_OK` → `PROT_INTACT_OK`。

1. 本文件**无法**断言「没有 free」—— 那要看 `bytes_freed`,而门禁里看不到(§5.2)。
   所以 `NO_FREE_IN_NONE_OK` 与 `OOM_CONTROLLED_OK` 是**同一类误导性标签**,
   收口清单 E14 点名的是后一个,但标准应当一致。
2. `PROT_INTACT_OK` 只描述它真正断言的那件事:阶段 3 重验保护区时
   `early_bad=0 late_bad=0` 且 `checksum=720600`(手算 `1200*1201/2`,可独立复算)。
3. **独立验证方式:**
   - 长度对账:125 → 121 字节,差 **−4** = `PROT_INTACT_OK`(15) − `NO_FREE_IN_NONE_OK`(19)。
     **精确相符**,只改了末行一个 token。
   - 前 4 行逐字节未动。
   - 门禁验证:`run_all_expected.py` 103/103 + `run_gc_matrix.py --only` C/D 两格全过。

---

## §6 复现材料(E2 的四个探针)

放在 `%TEMP%\opencode\probes\`,**没有进仓库**(隔离纪律第 4 条)。
要固化进仓库需要管理者授权(那会新增 `test/*.eko`,而 `.eko` 在 `run_gc_matrix.py` 里
会被自动纳入用例清单,属于别人的文件)。

`pH_forced_park.eko`(1 次就复现 E2 的失败):

```eko
// PROBE H —— 强制 park:go 之后主协程先忙 300000 轮再 send,
//         worker 几乎必然先跑到 <-ch 并挂起。
func worker(ch) {
    print("recv=" + (<-ch))
    print("worker-end")
}
c := make(chan int, 0)
go worker(c)
var spin = 0
var i = 0
while (i < 300000) { spin = spin + 1; i = i + 1 }
c <- 4242
print("main-sent spin=", spin)
```

`pJ_double_recv.eko`(决定性证据,`a=nil` 然后 `b=4242`):

```eko
func worker(ch) {
    print("a=" + (<-ch))
    print("b=" + (<-ch))
    print("worker-end")
}
c := make(chan int, 0)
go worker(c)
var spin = 0
var i = 0
while (i < 300000) { spin = spin + 1; i = i + 1 }
c <- 4242
print("main-sent spin=", spin)
```

`pF_prefilled_buffered.eko` / `pG_unbuffered_racy.eko` 分别是「不 park 的对照组」
和「与 `nogc_eq_chan` 并发段同构的复刻」。

---

## §7 跨线观察与需要管理决策的事

### §7.1 E1 / E14 的 runner 那一半已经落地(不是我的活,但影响我的结论)

`test/run_gc_matrix.py` 实测:

```
格子 = A,B,C,D
arena 后端实跑用例数（D 格，--gc=none 且不声明）30
受控 OOM 断言已执行次数                        2
==== 206 runs: 204 passed / 2 failed (A/B/C/D) ====
```

- **收口清单 E1 的 0/27 已经变成 30**(`--gc=none` 且不声明)。
- **E14 要的 `--max-heap` + 约定 rc + stderr 正则 + stats 层断言,全部已实现**(`OOM_EXPECT`,`:440`)。
  ⇒ 我 §3 里「需要 runner 提供什么」的答案是:**它已经提供了,并且我的用例在它上面通过。**
- ⚠️ **注意 E2 与 E1 的交互**:D 格现在真的跑 `--gc=none`,而 E2 实测 `--gc=none` 下
  `nogc_eq_chan` 的失败率是 **9.0%**(默认后端 3.0%)。
  **⇒ 如果 E2 不修,E1 落地会把这条用例的门禁失败率从 3% 抬到 9%。** 这两条有耦合。

### §7.2 E16:我改的 3 个 golden 本来就不在哈希清单里(不是我造成的)

`[实测]` `verify_expected_manifest.py` 退出码 2,两类问题:

1. **「在磁盘上但不在清单里」14 个**,其中**我改的 3 个都在内**:
   `nogc_eq_chan.expected`、`nogc_oom_align_16.expected`、`nogc_oom_controlled.expected`、
   `nogc_oom_no_free_in_none.expected`,以及另外 10 个我没碰的
   (`nogc_eq_array` / `eq_closure` / `eq_ctrlflow` / `eq_map` / `eq_nested` / `eq_scalar` /
   `eq_string` / `oom_adjacent_no_overlap` / `oom_alloc_zero` / `oom_small_block`)。
   **⇒ 这就是收口清单 E16 说的「漏 14 个」。我的改动没有新增任何不一致。**
2. **「哈希不符 — golden 被改动」2 个**:`nogc_alias_arena_adjacent.expected`、
   `nogc_scope_loop_reuse.expected` —— **都不是我的文件**,是别的线改的。

**我没有跑 `--update`**:`.expected-manifest.json` 不是我的文件,而且收口清单 D3 + Y4 §3.3
明确说 `--update` 会引入「先改 golden 再登记就合法」的绕过路径。
⇒ **需要管理者在我这条线收尾后,把 §1.1 表里的 8 个 sha256 作为「已人工审过的版本」登记进去**,
而不是用 `--update` 一把梭。

### §7.3 测量期间有别的线在改同一批文件(版本漂移是活的)

`[实测]` 我在 18:37~18:40 之间连续撞到两次,都**不是**我造成的:

| 文件 | LastWriteTime | 现象 |
|---|---|---|
| `nogc_scope_loop_reuse.eko` | **18:38:08**(我查看时是 18:38:13) | 2490 → **16213** 字节。`run_gc_matrix.py` 报 C/D 两格 MISMATCH(`guard_last_buf` 期望 `[509999,…]` 实得 `[599999,…]`);静置后重跑 `--only` **2/2 通过** |
| `nogc_root_survives_churn.eko` | **18:39:27** | 涨到 10811 字节,输出多出 6 行(`root_control_violations` / `churn_rounds` / `junk` / `root_digest` / `violations` …),而 `.expected` 仍是 14:11:30 的旧版 ⇒ 全量门禁 **102/103**,红的正是它 |

**两者都不是 flake**(各自 5/5 输出逐字节相同,两种后端都一样),是**别的线改完语料还没更新 golden**。
**我没有碰这两个文件任何一个字节。**
**⇒ 请注意:收口清单 §8 第 5 条「全部静止后重跑一次才是地面真相」在本轮是硬要求,
我这份报告的所有数字都只在「我改的 8 个文件静止」的前提下成立。**

### §7.4 需要管理决策的三件事

1. **`op_chan_recv` 的 pc 回退**(`VMOptimized.hpp:2147-2151`):这是 E2 的真根因,
   是运行期改动,不在任何人的分配里。**不修,无缓冲 channel 的值传递就一直是坏的**,
   而 §2.5 收窄掉的覆盖面也就一直补不回来。建议单独立项,修时务必带上 §6 的 `pJ` 探针
   (它能区分「值没送到」和「指令被跳过」)。
2. **`nogc_oom_align_16` 要不要改名**:文件名现在与它实际断言的东西不符。
   改名会动用例清单 + E16 哈希清单,那两个不是我的文件。
3. **`nogc_oom_no_free_in_none` 要不要进 `OOM_EXPECT`**:值我已经测好(§5.1),
   加进去就能在 D 格真正断言 `collections=0`,而现在只有 `nogc_oom_controlled` 有这条。

### §7.5 建议单独立项的一条(与语言缺陷无关)

5s 看门狗触发时 `rc=0` + stdout 静默截断(§2.3)。
⇒ 一个挂死的用例会以「rc=0 + 少几行」的形式混进门禁,而 `run_all_expected.py` 的 8s 超时抓不到它。
本轮它没有造成误判,但它是一条能造成误判的路径。

---

## §8 我做了什么 / 没做什么

**做了:**
- E2 定位到具体一行(`H8-recv-4242` → `H8-recv-nil`,12/12 同形)+ 定位到具体一条指令
  (`op_chan_recv` 是唯一 park 后不回退 pc 的),并用决定性实验(`pJ`)证明值在缓冲区里没被消费。
- E2 改成确定性,500×2 验证,golden 未改。
- E14 / E4 姊妹项 / E15 的误导性 token 全部去掉,换成只描述真实断言的名字,
  并把「为什么这个新值是对的 + 怎么独立验证的」逐条写在 §3.3 / §4.6 / §5.3。
- E15 给出**否定结论**并论证到四条理由,含一条「本用例抓不到它自己声称要抓的 bug」的硬结论。

**没做(以及为什么):**
- **没修 `op_chan_recv`**:那是 `VMOptimized.hpp`,不在我的分配里。§2.4 给了确切位置和修法方向。
- **没改 `run_gc_matrix.py` / `.expected-manifest.json`**:不是我的文件。
- **没跑 `--update`**:D3 + Y4 §3.3 说明那会引入绕过路径。
- **没碰 `nogc_scope_loop_reuse` / `nogc_root_survives_churn`**:不是我的文件(§7.3)。
- **没有生成任何 `.expected`**:`nogc_eq_chan.expected` 一个字节都没改;
  另外 3 个只改末行一个 token,且都是先论证「为什么这个值正确」再改,不是「跑一遍存下来」。
- **没有为了让门禁变绿放宽任何断言**:E2 走的是「改成确定性」,
  §2.5 如实写明覆盖面收窄了什么、为什么收窄。

**红线自查:**没有为了让报出绿灯而删检查、跳过用例或放宽断言。
E2 的失败率 3% → 0% 靠的是定位到运行期缺陷并绕开 park 路径,
**代价是覆盖面收窄,这一点写在用例头部和本报告 §2.5 里,没有被藏起来。**
