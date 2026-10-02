# B04 / 收口清单 E1 —— 让 arena 成为门禁默认后端

**线**:E1a
**日期**:2026-10-01
**收口清单条目**:**E1**(`doc/收口清单-20261001.md:42-70`)、**E5**(`:112`)、**E2**(`:74-82`)、**E6**(`:113`)、**D2**(`:170-174`)、**§8.2/§8.5**(`:210`/`:215`)

---

## 0. 一句话结论

**arena 现在真的在门禁默认路径上跑了**(`--gc both` 成为默认,不设任何环境变量即覆盖),
**27 个 `nogc_*` 的 golden 在 arena 下一个都不矛盾** `[实测]`,其中 **23/27 有逐例硬证据**
证明 arena 真的被执行,剩 4 个写明「结构上不可判定」并给了为什么。
门禁在快照 t6 语料下 `exit=0` 103/103(连续 4 次)。**另有两个 P0 级发现**:门禁的 `cwd` 依赖
(换个目录跑静默掉 7 个用例,报错消息还指错了方向)、`nogc_eq_chan` 的实测 flake 率是 **13.0%**
而不是清单 E2 记的 3%;收尾时又发现第三个 P0:**native 侧缺 `g++` 会被报成「每个用例都是
代码生成缺陷」**(§4 P0-D,交付时 106 例),已加预检修掉。

**但门禁的「绿」不是持久的。** 19:19 语料被并发线改动后,
`nogc_scope_shadow_redeclare` 把门禁拉红到 102/103;19:28 对方补上 golden 后又绿了。
同一个二进制、同一份 runner,8 分钟里红 -> 绿,依赖的是语料而不是代码。
本线没有代劳修那一份 golden(§8.4)。

**不宣称的部分**:语料在本线测量期间被别人动了 **19 个文件**
(10 个 `.eko` 重写 + 6 个 `.expected` 重新生成 + 3 个 `.expected` 新增,
`.expected` 重新生成**累计 10 次**、分布在 10 个不同的文件上)。
清单 D2 说的「全部静止后重跑一次」在这个项目上本线**做不到,也不能假装做到** ——
这不是「没等到」,是实测到的现象:看门狗量到的 9 分钟零变动窗口之后 **17 分钟**语料又长了 3 个用例(§8.5),
而在那之前 19:22→19:30 这 8 分钟里语料就改了 3 次,最长的零变动间隔只有 70 秒(§8.4)。

---

## 1. 交付物与文件所有权

| 文件 | 动作 | sha256 跑前 | sha256 跑后 |
|---|---|---|---|
| `ekolang/test/run_all_expected.py` | **改**(唯一代码写者) | `a6c480543f78dd28a4ab628f0d11fefe17a6e432ba229899c846182625a6e4c1` | `0a2fdca790a163417173370a50ab1010ff957239a0d4caba8b818bd657941a5b` |
| `ekolang/interpreter/libstdc++-6.dll` | **新增**(复制) | 不存在 | `0f6565d34f27f94f15de75bf9dab725be93fecf9b5fbb23130ea598536e6995d` |
| `ekolang/interpreter/libgcc_s_seh-1.dll` | **新增**(复制) | 不存在 | `3974eaab76d816a2011dc313a8470b3ccd4ca88cbd5ba00c25815f8187dfa7cc` |
| `ekolang/interpreter/libwinpthread-1.dll` | **新增**(复制) | 不存在 | `05c11cf29aa7a1720e42e7004203f15d07ed409885050f5b7190ef4eed9e746d` |
| `ekolang/doc/b04-E1a-arena-default.md` | **新增**(本文件) | — | — |

**基线 exe 验收**(`:195` 要求跑前跑后不变):

```
1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79  ekolang\interpreter\ekoc.exe   (跑前 = 跑后)
1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79  ekolang\build\baseline\ekoc.exe (未碰)
```

runner 的 sha256 分两次,中间夹着 §4 P0-D 的修复:

```
a6c48054… -> f188f6e1…  (双后端默认 + GC-DIVERGENCE + DLL 预检 + exe 锚定)
f188f6e1… -> 0a2fdca7…  (native 侧 g++ 预检,§3.8)
```

`.expected` 一个字节都没改(§5 与 §8 给出清单与 sha256 对照)。`interpreter/**`、
`run_gc_matrix.py`、`test/gen_expected.py`、`test/mkexpected.py`、`test/*.eko`
全部只读。**唯一被本线写过的仓库文件就是上表这 5 个。**

---

## 2. 决策:为什么选「两个后端各跑一遍」

清单给了两条路。两条的**工作量一样**(都要跑两次),差别只在断言的形状。选 (b),三条理由:

1. **对称,不需要外部裁决。** (a) 必须先回答「哪个后端是规格」——这是个超出本线权限的
   问题。(b) 不用回答:任一方向的不一致都是失败,没有「默认后端说了不算」的可争地。
2. **(a) 的「对照格」会退化成没人看的第二份报告。** (b) 把它变成同一个断言里的两个输入。
3. **只有 (b) 能逐例挂模式断言。** 判据需要「同一用例、两个后端、两组 stats」才能下结论;
   (a) 的对照格天然是事后统计,不是断言。

`--gc` 选项给了三条:`both`(默认)/ `none` / `mark-sweep`,后两条是排查用的单后端逃生口。

---

## 3. 改了什么(以及每一条为什么)

### 3.1 默认 `--gc=both`,每例跑两次并各自对同一份 golden

新增断言 **`GC-DIVERGENCE`**:同一份源码、同一份语义,只换内存后端就得到不同 stdout ⇒ 红。
**这一条此前不存在于任何门禁**,而它正是 E1 说的「相同既可能是等价成立也可能是压根没跑到」的根源。

### 3.2 `--gc-stats` 每例都带,统计块从**尾部**摘掉

`--gc-stats` 的统计块打在 **stdout**(`interpreter/Interpreter.hpp:960-964` 用 `std::cout`),
所以带它就一定不再与 golden 逐字节相同。两个选择:

- (i) 另跑一次带 stats 的 —— 进程数变 4 次/例;
- (ii) 一次运行同时拿「可比对的 stdout」和「后端判据」—— 摘掉尾部统计块。

选 (ii)。摘除用**从尾部锚定的整块正则**,不是「`find(marker)` 之后全切」:
后者遇到程序自己打印过 `=== GC Stats ===` 会把真输出截掉,而且是静默的。`split_stats()`
有单元测试覆盖这两种输入(§7.1 的 M7)。

### 3.3 `cwd=ROOT` 写死 —— 这是**正确性要求**,不是习惯

见 §4 的 P0 发现。

### 3.4 exe 版本锚定,中途被换 ⇒ exit 2

`run_gc_matrix.py:446-451` 已有同一处理,本文件此前没有。清单 §8.2 要求只读线锚定 sha256;
门禁自己更该锚定——因为并发线会换 `interpreter/ekoc.exe`(`run_gc_matrix.py:39-41` 记录过
本批期间 sha 变过一轮)。**不一致是 exit 2,不是告警**:中途换了 exe,那么
「全部门禁都通过」这句话描述的是一个不存在的二进制组合。变异测试 M5 覆盖。

### 3.5 DLL 预检 + 可行动错误信息(清单 E5)

`interpreter\ekoc.exe` 是动态链接的,`interpreter\` 下原本 DLL 数 = 0,默认调用直接
`0xC0000135`,全部门禁用例会一起变成同一个 rc。本线做两件事:

1. **把 `build\baseline\` 那三个 MinGW DLL 复制到 `interpreter\` 旁**(一次性)。
2. **开跑前先 `ekoc --version` 一次**(1 个进程,~50ms)。rc 命中 `0xC0000135` 就打印
   「缺哪三个 DLL / 从哪复制 / 为什么」并 exit 2。

**不在运行时偷偷复制 DLL** —— 门禁在跑的时候改仓库是坏习惯,而且会让「谁动了什么」不可追。

> **踩到的坑(已修)**:`0xC0000135` 在两个宿主里是**两种数**。
> PowerShell `$LASTEXITCODE = -1073741515`(有符号),Python `returncode = 3221225781`(无符号)。
> 我第一版只写了有符号那个,结果预检**永远不会触发**——是变异测试 M8 把它抓出来的。
> 这正是「断言没被证明能红」的典型形态。

### 3.6 新增失败类别 `NOGC-REJECT`

`compiler/SemanticAnalyzer.hpp:647-649` 的 `checkNoGcLifetime()` **只在 `--gc=none` 下启用**
(有 GC 时那类写法完全正确,拦它是误报)。所以会出现「mark-sweep 绿 / arena 编译失败」这类
**只有双后端门禁才看得见**的结果。给它独立类别,不然会被归到 `ERROR(rc=1)` 里看不出来。

本轮 103 个用例**没有一个**命中这一类 `[实测]`;交付前那一轮(106 例,§8.5)仍然是 0。

### 3.7 native 侧不跟着跑两个后端

`interpreter/backends/` 下**零处**引用 `gcOptions()` / `GcStrategy` `[实测 grep]`,
所以 native 代码生成根本不读内存策略。唯一会读策略的前置阶段就是 §3.6 那个语义检查。
`--native-gc` 单独给,默认 `mark-sweep`(= 改动前的行为,**不改任何人的既有数字**);
想顺带过一遍 arena-gated 语义检查就显式 `--native-gc none` `[实测]`。

**所以 E1 的覆盖结论是 VM 侧的,这一点不含糊。**

### 3.8 native 侧 `g++` 预检(收尾时发现的 P0-D,见 §4)

native 编译由 ekoc 调起 `g++` 完成。缺 `g++` 时 ekoc 报的是「C++ 编译失败 (rc=1)」,
门禁的 `classify()` 看到「编译失败」就归成 `COMPILE-FAIL`,而那一类的注释写着
「是代码生成的缺陷」⇒ **一个环境问题被报成「每一个用例都是代码生成缺陷」**。
开跑前 `shutil.which("g++")` 一次,拿不到就 exit 2 并说明「这是环境问题,不是代码生成缺陷」。
VM 侧(默认 `--target vm`)不需要 `g++`,不预检,不受影响。

---

## 4. P0 发现(不在派单里,必须报)

### P0-A 门禁的 `cwd` 依赖:换个目录跑,静默掉 7 个用例,报错还指错了方向

`[实测]` 同一个 exe、同一个源文件**绝对路径**,只改 cwd:

| cwd | 结果 |
|---|---|
| `ekolang/` | **103/103 通过** |
| `ekolang/test/` | 103/103 通过 |
| `ekolang/interpreter/` | 103/103 通过 |
| 仓库根 `litematica-preview/` | **96/103**,7 个 `ERROR(rc=1)` |
| `D:\project` | 同上 |
| `%TEMP%`(**源文件就在旁边**) | 同上 |

其中 `test_astar.eko` 报:

```
错误 [241:22]: 无法识别的字符 '+='。检查是否误用了全角标点（例如 ，；）、中文引号，或拷贝代码时混进了不可见字符
```

**这条消息是错的。** 根因:`interpreter/compiler/Lexer.hpp:817-823` 的 `Lexer::config()`
用**相对路径**探测关键字表:

```cpp
const char* candidates[] = { "keywords.json", "../keywords.json", "../../keywords.json",
                             "./config/keywords.json", "config/keywords.json" };
```

而 `+=` 这个操作符**只**登记在 `ekolang/keywords.json` 的 `operators` 段里,
`applyBuiltin()` 不补它。cwd 不在 `ekolang/` 里面就探不到文件,Lexer 于是拒绝 `+=`,
并把原因归给「全角标点」——**指向了一个完全无关的方向**。

`run_gc_matrix.py:35-37` 早就写过这条约束(「cwd 必须是 ekolang 或 ekolang/test」),
`run_all_expected.py` 此前没有。本线在 runner 里写死 `cwd=ROOT` 并在文件头留下原因,
实测三个不同 cwd 全部 103/103 `exit=0`(§7.2)。

**产品层的修法**(关键字表改成编译期内置,或至少让失败消息说「没找到 keywords.json」)
在 `interpreter/**` 内,**不在本线权限内**。建议单开一条。

### P0-B `nogc_eq_chan` 的实测 flake 率是 13.0%,不是 3%

`[实测]` 300 次/后端,同一 exe、同一 golden:

```
nogc_eq_chan --gc=none       reps=300  OK=261  MISMATCH=39  rc!=0=0   flake=13.00%
nogc_eq_chan --gc=mark-sweep reps=300  OK=261  MISMATCH=39  rc!=0=0   flake=13.00%
```

**两个后端完全一样**(39/300),所以这与内存后端无关,是协程调度。清单 E2 记的 3% 与本轮实测
差 4 倍多——**取实测值**。

两种失配形态(都实测到了):

```
形态一(纯交错):expected='nogc_eq_chan done' got='H8-recv-4242'   (第 13/14/15 行整块换位)
形态二(值丢失):expected='H8-recv-4242'        got='H8-recv-nil'  (收到 nil 而不是值)
```

形态二不是顺序问题,是**真的收到 nil**。这条比 E2 描述的「记录了一个 3% 不成立的行为」更严重。

**对本线的代价(必须说清)**:门禁每例从跑 1 次变成跑 2 次,所以单次门禁调用撞上它的概率
从 `1-(1-0.13)¹ = 13%` 变成 `1-(1-0.13)² = 24.3%` `[分析]`。
`nogc_eq_chan` 本身**已经**标了 `diff: unordered`(`test/nogc_eq_chan.eko:1`),所以形态一被现有
规则吃掉;形态二吃掉不掉。

**本线不动它**:`nogc_eq_chan.{eko,expected}` 不是本线文件,且改它属于 E2 的授权范围。
**这是「改完之后门禁更容易变红」的一个诚实代价,不是通过放宽断言解决的。**

### P0-C 门禁在本线窗口内红了 5 次 —— **前四次原因互不相同**,只有 2 次是 flaky;第五次还没消解

先是一次 10 连跑:

```
run 1 rc=1  [FAIL] nogc_alias_arena_adjacent.eko  vm/none=MISMATCH vm/mark-sweep=MISMATCH
run 2..6    rc=0
run 7 rc=1  [FAIL] nogc_eq_chan.eko              vm/none=OK vm/mark-sweep=MISMATCH
run 8..10   rc=0
==== 10 次里红了 2 次 ====
```

**第一次(`nogc_alias_arena_adjacent`)= 真 flaky,根因未定位。**
单独跑 **200 次/后端,flake 0.00%** `[实测]` —— 排除了「内在不确定性」,
但**没排除「进程压力」**。这条我留作遗留(§10.2)。

**第二次(`nogc_eq_chan`)= 清单 E2 已知的 13% flake**(§P0-B),不是新问题。

### 第三次红灯:`nogc_root_survives_churn` —— 100% 确定性失败,不是 flaky

```
[FAIL] nogc_root_survives_churn.eko vm/none=MISMATCH vm/mark-sweep=MISMATCH
    VM/NONE line 1: expected='pre_arr 1 8'  got='root_control_violations 1'
    VM/NONE line 2: expected='pre_map 20 21' got='root_control_passed 1'
    VM/NONE line 3: expected='pre_str_len 19' got='pre_arr 1 8'
```

`[实测]` 单独跑 **100 次/后端,100% 失败,两个后端一模一样**。
真实原因是**并发线刚给这个 `.eko` 加了输出,`.expected` 还没跟上**
(`.eko` 5299→10808 B @18:40:20,`.expected` 320→472 B @18:40:57,
**`.expected` 是在我这次失败之后 37 秒才更新的**)。这是**版本不同步的窗口**,
不是产品缺陷,也不是 flaky。同一现象后来又发生一次(t5→t6:
`.eko` 10808→12003 B @19:01:50,`.expected` 472→473→513 B @18:55,快照 t6 追平后 103/103 绿)。

### 第四次(已消解):`nogc_scope_loop_reuse` 的编译器 255 寄存器上限

我此前把这个用例记成「第 27 个在两个后端下都编译不过」,并据此把 §5 的结论写成 26/27。
**那个结论现在作废。** `[实测]` 在快照 t5/t6 的语料上该文件 **rc=0、两个后端输出逐字节相同、
且都与 golden 相同**;连跑 5 次稳定 rc=0。它在 t1→t4 期间确实编译不过
(`错误 [265:31]: 寄存器用尽（本编译单元已分配 255 个，上限就是 255）`),
那是并发线把它从 2490 B 改到 16213 B 的那个窗口里的事,**与内存后端无关,也不是本线造成的**。
⇒ **正确的说法是:27/27 全部成立,零个矛盾。** t1 时那一版的 26/27 只是并发线编辑窗口的投影。

**所以「门禁红了」这件事,本轮出现过四个互不相同的成因,必须分开归因:**

| 现象 | 性质 | 是不是本线造成的 | 现状态 |
|---|---|---|---|
| `nogc_eq_chan` 13% | 真 flaky,清单 E2 已知 | 不是,但本线把暴露概率从 13% 抬到 24.3% | 未修(属 E2) |
| `nogc_alias_arena_adjacent` 负载相关 | 真 flaky,**根因未定位** | 不是 | 未修(§10.2) |
| `nogc_root_survives_churn` | 并发线改语料的**版本不同步窗口**(出现两次) | 不是 | 已消解 |
| `nogc_scope_loop_reuse` | 并发线编辑窗口导致越过编译器寄存器上限 | 不是 | 已随对方修复而消解 |
| **`nogc_scope_shadow_redeclare`** | 同第三条,只是换了文件,已定位到行(§8.2) | 不是 | **交付时仍然是红的** |

**结论:在并发线静止之前,这个门禁的任何一次红灯都不能直接归因给任何一方;
但每次红灯都必须先分类再上报,不能笼统说「门禁不稳定」。**

**第五次(新)可以归因到具体行号,所以它不再是「归因不决」类**:
`nogc_scope_shadow_redeclare.eko` 的第 116 / 134 / 230 / 248 行是四条
`print(..., _pre, ...)`,golden 生成之后才被加进 `.eko`,
所以 golden 比实跑输出少恰好这 4 行。
**本线没有装作不知道这件事**(§8.2)。

### P0-D 缺 `g++` 被报成「每个用例都是代码生成缺陷」—— 本线自己发现并修掉

`[实测]` 本次会话的默认 `PATH` 里**没有 `g++`**(`where g++` 找不到;
它在 `C:\Environment\cpp\mingw64\bin`,不在默认 PATH 中)。此时:

```
$ python test\run_all_expected.py --target native --only test_simple
[FAIL] test_simple.eko              native/mark-sweep=COMPILE-FAIL
    NA/MARK-SWEEP: COMPILE-FAIL (exit=1)
```

**「COMPILE-FAIL」在 runner 自己的注释里被定义成「ekoc 生成的 C++ 编译不过(g++ 报错),
是代码生成的缺陷」**。可实际上 ekoc 只是因为**找不到 `g++` 可执行文件**才失败的,
它自己报的是「C++ 编译失败 (rc=1)」,原始输出末尾是:

```
'g++' 不是内部或外部命令，也不是可运行的程序或批处理文件。
```

全量跑 `--target both` 时,这就是 **全部门禁用例全部 COMPILE-FAIL**(交付时 106 例),
从报告上读起来像「native 代码生成全面崩了」。**一个环境问题,报成了一个产品缺陷。**
这与 P0-A(Lexer 把「找不到 keywords.json」报成「全角标点」)是同一类毛病:
**错误消息指向了一个完全无关的方向。**

本线的处理(§3.8):`--target native|both` 时开跑前 `shutil.which("g++")` 一次,
拿不到就 **exit 2** + 说明「这是环境问题不是代码生成缺陷」+ 给出两条可照做的解法
(把 MinGW 目录加进 PATH / 只跑 VM)。`[实测]` 修完后:无 `g++` 时 `exit=2`,
补上 PATH 后同一命令 `exit=0`。VM 侧(默认)不预检,不受影响。
变异测试 M9 覆盖(5/5)。

**产品层的修法**(ekoc 区分「找不到编译器」与「编译出错」)在 `interpreter/**` 内,
**不在本线权限内**。建议单开一条。

---

## 5. 最重要的产出:27 个 `nogc_*` 在 arena 下的逐例比对

`[实测]` 每个用例在 `--gc=none` 与 `--gc=mark-sweep` 下各跑一次,带 `--gc-stats`,
摘掉统计块后对 stdout 做**行尾归一化**再取 sha256;比对采用**门禁自己的规则**
(含 `diff: unordered` 的按行多重集比,见 §5.1 的坑)。

**语料快照 t10(2026-10-01 19:31)**,表重测于 19:31–19:33。exe `1992e8cc…0fcf79`。每例 sha256 前 12 位见附录 A。
**这一版的 27 个用例全部 rc=0,全部与 golden 逐字节相同。**

| # | 用例 | rc(arena) | rc(ms) | arena=gld | ms=gld | arena=ms | arena collections | ms collections | stats 可分辨 |
|---|---|---|---|---|---|---|---|---|---|
| 1 | `nogc_alias_arena_adjacent` | 0 | 0 | OK | OK | **OK** | 0 | 19 | 是 |
| 2 | `nogc_alias_closure_capture_ref` | 0 | 0 | OK | OK | **OK** | 0 | 0 | 否 |
| 3 | `nogc_alias_two_refs_mutate` | 0 | 0 | OK | OK | **OK** | 0 | 0 | 否 |
| 4 | `nogc_alias_write_through` | 0 | 0 | OK | OK | **OK** | 0 | 0 | 否 |
| 5 | `nogc_eq_array` | 0 | 0 | OK | OK | **OK** | 0 | 6 | 是 |
| 6 | `nogc_eq_chan` | 0 | 0 | OK | OK | **OK** | 0 | 194 | 是 |
| 7 | `nogc_eq_closure` | 0 | 0 | OK | OK | **OK** | 0 | 193 | 是 |
| 8 | `nogc_eq_ctrlflow` | 0 | 0 | OK | OK | **OK** | 0 | 0 | 否 |
| 9 | `nogc_eq_map` | 0 | 0 | OK | OK | **OK** | 0 | 6 | 是 |
| 10 | `nogc_eq_nested` | 0 | 0 | OK | OK | **OK** | 0 | 194 | 是 |
| 11 | `nogc_eq_scalar` | 0 | 0 | OK | OK | **OK** | 0 | 6 | 是 |
| 12 | `nogc_eq_string` | 0 | 0 | OK | OK | **OK** | 0 | 4 | 是 |
| 13 | `nogc_escape_return_array` | 0 | 0 | OK | OK | **OK** | 0 | 0 | 否 |
| 14 | `nogc_mode_oracle` | 0 | 0 | OK | OK | **OK** | 0 | 11 | 是 |
| 15 | `nogc_oom_adjacent_no_overlap` | 0 | 0 | OK | OK | **OK** | 0 | 19 | 是 |
| 16 | `nogc_oom_align_16` | 0 | 0 | OK | OK | **OK** | 0 | 267 | 是 |
| 17 | `nogc_oom_alloc_zero` | 0 | 0 | OK | OK | **OK** | 0 | 12 | 是 |
| 18 | `nogc_oom_controlled` | 0 | 0 | OK | OK | **OK** | 0 | 5 | 是 |
| 19 | `nogc_oom_no_free_in_none` | 0 | 0 | OK | OK | **OK** | 0 | 100 | 是 |
| 20 | `nogc_oom_small_block` | 0 | 0 | OK | OK | **OK** | 0 | 70 | 是 |
| 21 | `nogc_root_constants` | 0 | 0 | OK | OK | **OK** | 0 | 7 | 是 |
| 22 | `nogc_root_gc_parity` | 0 | 0 | OK | OK | **OK** | 0 | 7 | 是 |
| 23 | `nogc_root_globals` | 0 | 0 | OK | OK | **OK** | 0 | 0 | 否 |
| 24 | `nogc_root_string_intern` | 0 | 0 | OK | OK | **OK** | 0 | 7 | 是 |
| 25 | `nogc_root_survives_churn` | 0 | 0 | OK | OK | **OK** | 0 | 7 | 是 |
| 26 | `nogc_scope_loop_reuse` | 0 | 0 | OK | OK | **OK** | 0 | 163 | 是 |
| 27 | `nogc_scope_shadow_redeclare` | 0 | 0 | OK | OK | **OK** | 0 | 0 | 否 |

**汇总(本表,语料快照 t10)**:

```
raw stdout identical arena vs mark-sweep      : 27/27
门禁规则(含 unordered) arena == mark-sweep     : 27/27
门禁规则 arena == golden                      : 27/27
门禁规则 mark-sweep == golden                 : 27/27
rc arena == rc mark-sweep                     : 27/27
--gc-stats 可分辨(证明 arena 跑过)             : 20/27
stats 两后端相同(不可判定)                      : 7/27
DIVERGENT cases: none
```

**重测差异(t6 -> t10)**:`e1a_cross.py nogc` 完整重跑一遍,两次结果逐字段对比,
**27 个用例里只有 1 个变了**:

`nogc_scope_shadow_redeclare` 的 stdout sha256 `e3103a6a4c18` -> `22ee30fe23b5`
(对应 §8.2 那次 `.eko` 变更;两个后端仍然逐字节相同,且都与 golden 相同)。
**要励「27/27 全绿」这个结论在 t6 和 t10 两个版本上都成立,且零个 DIVERGENT。**
剩下 26 个用例的 rc / sha / stats 逐字节一致——
**并发线的编辑高度集中在少数文件上,不是全库漂移**(§8.1)。

**27 个用例没有一个 stdout 是空串**(`nogc_scope_loop_reuse` 的 sha256 从空串的
`e3b0c44298fc` 变成了 `66a68e70805f`),所以这里的 27/27 **不是**「空串也相同」凑出来的。
§5.2 那条编译失败已在并发线修好后消解,详见 §4 P0-C 第四次。

**这一版与本线早期那一轮(并发线动手之前)结论完全一致,都是 27/27 全绿、零矛盾。**
中间那次 26/27 是并发线编辑窗口的投影,不是后端差异。

### 5.1 回答派单的问题:哪些 golden 在 arena 下不一致?

**零个。** 没有任何一个 `.expected` 是「arena 下不成立」的。27/27 的 arena 输出与
golden 逐字节相同,27/27 的 mark-sweep 输出也与 golden 逐字节相同,且两个后端彼此相同。

**按隔离纪律,本线停在这里,不碰任何 `.expected`。**

### 5.1.1 一个必须说清的坑:我自己先算错了

第一遍我用**裸 sha256** 比对(不套 unordered 规则),`test_goroutine.eko` 报「arena ≠ mark-sweep」。
它是假阳性:该文件第 1 行就标了 `diff: unordered`,真并发打印顺序天生不确定
(`run_all_expected.py` 原有注释记录:连跑 5 次能拿到 5 种排列)。套上门禁自己的规则后 103/103 一致。

**这条同时是 `run_gc_matrix.py:172-190` 的一个真缺陷**:`declare_decision()` 用
`'import "' in src` 在**原始源码**上判断,而 12 个 `nogc_*.eko` 的**注释里**就写着
`import "gc"` 字样 → 会把这些用例误判成「源码已有 import」。`nogc_mode_oracle.eko:19`
的注释就是一个例子。正确做法是先剥注释再匹配。**该文件不是本线的,只报不改。**

### 5.2 `nogc_scope_loop_reuse.eko` 曾经两个后端都编译不过 —— 已随对方修复而消解

**这一节保留,因为它是一条真实发生过的红灯,而不是删掉让它消失。**

`[实测]` 在快照 t1~t4 的那一版语料上,该用例稳定复现编译失败,60/60、8/8,
带不带 `--gc`、带不带 `--gc-stats` 全都一样:

```
错误 [265:31]: 寄存器用尽（本编译单元已分配 255 个，上限就是 255）。寄存器编号在字节码里只占
一个字节，且编译器不回收它们，所以限制的是*整个文件的语句总数*而不是表达式有多复杂。
```

**与内存后端无关**:`--gc=mark-sweep` 同样失败。而 `--gc=mark-sweep` 恰好就是
**本线改动前 runner 的等价行为**(改动前不传任何 `--gc*`,`GcOptions.hpp:58` 默认 mark-sweep)。
⇒ 那条红灯不是本线引入的,本线也没有把它弄绿。

**根因**是另一条线正在改这个文件:本线测量期间它从 **2490 B 涨到 13958 B 再到 16213 B**,
中间那几版越过了编译器的 255 寄存器上限。

`[实测]` **快照 t5/t6 上它已经好了**:rc=0,两后端输出逐字节相同且与 golden 相同,
连跑 5 次稳定 rc=0,stats 显示 `arena coll=0 alive=600035` / `ms coll=163 alive=1334`
—— 是唯一一个 arena 侧存活对象超过 60 万的用例。

⇒ **给那条线的反馈:文件曾越过 255 寄存器/编译单元的上限,现已回到限制内。
这个上限是按「整个文件的语句总数」算的,不是表达式复杂度,加语句时要留意。**

---

## 6. `--gc-stats` 实测数据:证明 arena 真的被执行了

清单 E1 的原话:「相同」既可能是「等价成立」也可能是「arena 压根没跑到」,
**单看 stdout 永远分不开,必须看 stats**。

### 6.1 判据必须是**差分**,不是单值阈值

**单看一遍的 stats 是分不出来的**:分配量小的程序在 mark-sweep 下也可能 `collections=0`
(压根没触发回收),arena 下同样 `collections=0`——两者逐字节相同。
所以判据只能是**同一用例、两个后端、两组 stats 的差分**:

| 差分结果 | 结论 |
|---|---|
| 两边 stats 不同 | **arena 确实被实例化**(硬证据) |
| 两边 stats 相同 | **不可判定**——不是通过,也不是失败,是「结构上无法证明」 |

不可判定的一律**原样打出来**,不折算进绿灯。折算就是把「没证明」写成「证明了」。

### 6.2 单个判据:`--gc-stats` 差分 → **20/27**

见 §5 表最后一列(快照 t10)。不可判定的 7 个及原因 `[实测]`:

```
nogc_alias_closure_capture_ref   两边都是 collections=0 objects_alive=26
nogc_alias_two_refs_mutate       两边都是 collections=0 objects_alive=17
nogc_alias_write_through         两边都是 collections=0 objects_alive=18
nogc_eq_ctrlflow                 两边都是 collections=0 objects_alive=95
nogc_escape_return_array         两边都是 collections=0 objects_alive=226
nogc_root_globals                两边都是 collections=0 objects_alive=15
nogc_scope_shadow_redeclare      两边都是 collections=0 objects_alive=65
```

原因:这些程序分配量太小,mark-sweep 从不触发回收,于是「arena 的累计分配量」与
「GC 的存活峰值」**完全相等,差分为零宽**。

(`nogc_scope_loop_reuse` 原来也在这一列里,因为当时编译失败拿不到 stats;
快照 t6 上它已可运行,且 arena 侧存活对象 60 万,差分明显 ⇒ 这一列从 8 个减到 7 个,
可分辨的从 19 增到 20。)

### 6.3 第二个独立判据:`--max-heap` → 再证明 3 个,合计 **23/27**

`--max-heap` 的接线是完整的 `[实测 grep]`:`Interpreter.hpp:513-515` → `VM.hpp:178` /
`VMOptimized.hpp:3056` → `gc_->setMaxHeap` → `NoneGC.hpp:206` → `arena_.setMaxHeap`。
而两边的**检查口径不同** `[分析]`:

- `core/ArenaAllocator.hpp:313-318`:`want > max_heap_ || live > max_heap_ - want`
  —— `live` 是**累计**,arena 从不 free;
- `core/HeapGC.hpp:474`:`bytes_allocated_ + size > max_heap_`
  —— sweep 时 `bytes_allocated_` 会被减(`IAllocator.hpp:65-75` 记录了这个不一致)。

⇒ 必然存在一个窗口 `(GC存活峰值, arena累计量]`,在窗口内同一个 `--max-heap=N`:
**arena OOM,mark-sweep 活下来**。这种分裂只可能在两边真的用了不同分配器时发生。

`[实测]` 二分找 mark-sweep 能活的最小 N,再在同一个 N 上问 arena
(快照 t6;二分上限 `E1A_HI=128MiB`,否则三个分配量大的用例会被「4 MiB 都活不下来」误判成 SKIP):

```
用例                                 N(ms 活)  判定
nogc_alias_arena_adjacent            5680     PROVEN  arena rc=1 / ms rc=0
nogc_eq_array                        5768     PROVEN  arena rc=1 / ms rc=0
nogc_eq_chan                      1248144     PROVEN  arena rc=1 / ms rc=0
nogc_eq_closure                   1247688     PROVEN  arena rc=1 / ms rc=0
nogc_eq_ctrlflow                     4648     PROVEN  arena rc=1 / ms rc=0   <- stats 判据外的
nogc_eq_map                          2784     PROVEN  arena rc=1 / ms rc=0
nogc_eq_nested                    1252312     PROVEN  arena rc=1 / ms rc=0
nogc_eq_scalar                        776     PROVEN  arena rc=1 / ms rc=0
nogc_eq_string                      60548     PROVEN  arena rc=1 / ms rc=0
nogc_escape_return_array            11760     PROVEN  arena rc=1 / ms rc=0   <- stats 判据外的
nogc_mode_oracle                      936     PROVEN  arena rc=1 / ms rc=0
nogc_oom_adjacent_no_overlap      19002128     PROVEN  arena rc=1 / ms rc=0
nogc_oom_align_16                  100344     PROVEN  arena rc=1 / ms rc=0
nogc_oom_alloc_zero                 29620     PROVEN  arena rc=1 / ms rc=0
nogc_oom_no_free_in_none           805848     PROVEN  arena rc=1 / ms rc=0
nogc_oom_small_block              20864880     PROVEN  arena rc=1 / ms rc=0
nogc_root_constants                 1088     PROVEN  arena rc=1 / ms rc=0
nogc_root_gc_parity                 2208     PROVEN  arena rc=1 / ms rc=0
nogc_root_string_intern              1104     PROVEN  arena rc=1 / ms rc=0
nogc_root_survives_churn             2984     PROVEN  arena rc=1 / ms rc=0
nogc_scope_loop_reuse               1720     PROVEN  arena rc=1 / ms rc=0   <- 修复后新增
nogc_scope_shadow_redeclare           400     PROVEN  arena rc=1 / ms rc=0   <- stats 判据外的
-------------------------------------------------------------
PROVEN 22   no-split 5   (27 = 22 + 5)
```

**两个判据的并集 = 23/27。** 差集很小但很说明问题:

| 用例 | stats 差分 | `--max-heap` | 说明 |
|---|---|---|---|
| `nogc_eq_ctrlflow` / `escape_return_array` / `scope_shadow_redeclare` | 不可判定 | **PROVEN** | 只有第二个判据能证明 |
| `nogc_oom_controlled` | 可分辨 | no-split | 只有第一个判据能证明(见 6.4) |
| `nogc_scope_loop_reuse` | 可分辨 | PROVEN | 两个都成立 |

### 6.4 剩下 4 个:**结构上不可判定**,这是「做不到」的部分

`nogc_alias_closure_capture_ref` / `nogc_alias_two_refs_mutate` /
`nogc_alias_write_through` / `nogc_root_globals`

`[实测]` 它们的 `--max-heap` 二分结果是 **both survive**(no-split),即 arena 的累计量
与 mark-sweep 的存活峰值**逐字节相等**(272 / 368 / 664 / 704 字节)。

**为什么做不到**:这四个程序一次回收都不触发。对「从不回收的程序」而言,
「arena 的累计分配」与「GC 从不释放的累计」**在定义上就是同一个数**——
两种分配器在这种程序上的可观测行为**按构造完全一致**。这不是判据不够聪明,是**没有信号**。

试过并排除的手段:

| 手段 | 为什么不行 |
|---|---|
| `bytes_freed` | 两边都是 0(arena 永不 free;GC 也没触发过回收) |
| `collections` | 两边都是 0 |
| `objects_alive` | 两边逐字段相同 |
| `--max-heap` | 无分裂窗口(§6.3) |
| `--gc-arena-size` | arena 块大小只影响内部分块,语言层没有指针,不可观测 |
| 分配地址连续性 | 同上,语言层拿不到地址 |
| 计时 | 这四个程序总共几百字节,没有可测量的工作量 |

**这四个的 arena 覆盖,证据只有一条 `[分析]`**:
`Interpreter.hpp:482-492` 的 `createGC()` 是一个**穷尽 switch,`GcStrategy::None` 无条件
`new NoneGC(...)`,没有任何回退分支**,而 `--gc` 的解析在 `main.cpp:260-280` 是严格的
(打错就报错退出,不是「认不出来就当默认」)。加上:同一个 exe、同一条 argv,
后端选择只可能由 `.eko` 源码决定,而源码不能改变 `createGC()` 走哪个分支。
⇒ **全局成立,逐例不可证。** 我把它写成「不可判定」而不是「通过」。

`nogc_oom_controlled` 单独说一句 `[实测]`:ms 侧 `collections=5` 但
`bytes_freed=0` 且 `objects_alive=60017` 与 arena 侧**完全相同**——**回收了 5 次,
一个字节都没释放**。它被 stats 差分判为「可分辨」只因为 `collections` 字段不同;
而 `--max-heap` 二分到 24480088 字节仍是 both survive(no-split),
说明它和上面四个是同一类程序:一次回收都没真正放掉东西。
这与清单 E14 是同一个用例(E14 说它「不断言 OOM 却输出 OOM_CONTROLLED_OK」),
本线只记录现象,不归本线处置。

### 6.5 全量用例(交付时 106 个)

`[实测]` 快照 t6 语料(103 例)、19:05 那次完整门禁运行内:

```
硬证据 differential   22   两后端 stats 不同 ⇒ arena 确实被实例化
不可判定 inconclusive  81   两后端 stats 逐字段相同 ⇒ 结构上区分不了
无判据   no-stats        0   stats 块全部拿到
```

**这个数字会逐轮摆动 ±1~2**,因为 `nogc_eq_chan` / `nogc_alias_arena_adjacent` 本身
flaky(§4),偶尔某个用例的红/绿会让 stats 差分的有无翻转。固定它没有意义,所以
runner 只报当轮实测值,不写死(清单 §7:门禁数字是移动靶)。

---

## 7. 验收对照

| 验收项 | 结果 |
|---|---|
| `python test\run_all_expected.py` 不设任何环境变量给出真实结果 | **是**。快照 t6 语料下连续 4 次 `exit=0` 103/103(§9) |
| 报告里能逐例证明 arena 真的被执行了 | **23/27 硬证据**(两个独立判据的并集),剩 4 个写明「结构上不可判定」并给出为什么(§6.4) |
| 基线 exe sha256 跑前跑后不变 | **是**,`1992e8cc…0fcf79` |
| 没改任何 `.expected` | **是**,见 §5 与 §8 的清单 |

### 7.1 变异测试:证明新断言不是摆设

**红线**:不许为了报出绿灯而放宽断言。反过来,新写的断言如果没被证明过能变红,
它和没有断言是同一件事——甚至更坏,因为它让人以为有防线。

`[实测]` **9 组变异,32 项全过**(2026-10-01 19:54 重跑,`%TEMP%\opencode\e1a_mutate.py`,
**仓库外**,只读仓库;§11 说明它为什么值得搬进仓库):

| 变异 | 断言 | 结果 |
|---|---|---|
| M1 | arena 与 ms 输出不同 ⇒ 报 `GC-DIVERGENCE` + 非零退出 | PASS(4/4) |
| M2 | 两个后端都与 golden 不同 ⇒ 两条 lane 都 MISMATCH + 逐行 diff | PASS(3/3) |
| M3 | arena 侧语义错误 ⇒ 归类 `NOGC-REJECT` + 进「需要人判断」桶 | PASS(3/3) |
| M4 | 两边 stats 相同 ⇒ exit 0 但计入 inconclusive,且明写「不是通过」 | PASS(4/4) |
| M5 | exe 中途被换 ⇒ exit 2 + 报 P0 | PASS(2/2) |
| M6 | 统计块形状不匹配 ⇒ 计入 `no-stats`,不静默当 0 | PASS(1/1) |
| M7 | `split_stats` 不截断程序自己的输出;尾部块正确摘除 | PASS(4/4) |
| M8 | DLL 预检拒绝启动 + 点明 3 个 DLL + 给出可照做的 `Copy-Item` | PASS(6/6) |
| M9 | 缺 `g++` ⇒ exit 2 + 点明「不是代码生成缺陷」+ 给出只跑 VM 的逃生口 | PASS(5/5) |

**M8 抓到了一个真 bug**(§3.5 的有符号/无符号坑)。这就是变异测试的价值。

**M8 自己也被变异测试抓到过一次 —— 是本线自己的漏洞。** `[实测]` 19:03 重跑时它 FAIL 了:
M8 依赖一个手工造的 fixture(`%TEMP%\opencode\dlltest\ekoc.exe`,一个旁边没有 MinGW DLL
的 exe 副本),而那个目录在本线的临时清理里被我删掉了 ⇒ **脚本从「可复现」退化成
「只在我机器上曾经能跑一次」**。已改成脚本自己造 fixture、自己断言
「fixture 真的缺 DLL(不该能启动)」、`finally` 里清掉,现为 6/6。
**教训:凡是脚本自己造的东西,就该由脚本自己造;否则「跑过一次」被误当成「能再跑」。**

### 7.2 其余回归验证 `[实测]`

| 验证 | 结果 |
|---|---|
| cwd 无关性 | 仓库根 / `ekolang/test` / `C:\` 三处均 103/103 `exit=0` |
| `--gc=none` 单后端 | 103/103 `exit=0` |
| `--gc=mark-sweep` 单后端(= 改动前等价行为) | 103/103 `exit=0` |
| `--target native`(`--only test_simple`,**PATH 含 g++**) | 1/1 `exit=0` |
| `--target native --native-gc both`(`--only test_simple`,PATH 含 g++) | 1/1 `exit=0` |
| `--target both`(`--only test_simple`,PATH 含 g++) | 1/1 `exit=0` |
| `--target native`(PATH **不含** g++) | `exit=2` + 可行动提示(§4 P0-D);**不是** 103 个 COMPILE-FAIL |
| 交付前那一轮(语料 t13,**106 例**) | `[实测]` `106 cases: 106 passed / 0 failed`、`exit=0`,`vm-only 0 / vm-bad 0 / both-bad 0`,`NOGC-REJECT 0`,`GC-DIVERGENCE 0`,`ekoc.exe` 跑前跑后 sha256 一致(§8.5) |
| 性能 | `[实测]` 各 5 次:单 lane `--gc=none` **5 s**(5/5/5/5/5)、单 lane `--gc=mark-sweep` **6 s**(6/5/6/6/5)、默认双 lane **11 s**(11/11/11/11/10)。本文件原头注释写「63 例全量约 2s / 103 例约 3s」,**实测比那个乐观值慢 2~4 倍**(进程启动是大头),已按实测修正。native 侧每例多一次 g++,103 例约 353 s,故 native 不参与双后端(§3.7) |

**为什么 native 那几行只在 `--only test_simple` 上验证**:全量 native 要跑 103 次 g++,
约 353 s(§3.7),且与 E1 的 VM 侧结论无关。VM 侧才是 E1 的覆盖范围。

### 7.3 这份报告自己的断言:反向验证 + 结构扫描 `[实测]`

上面的 M1–M9 证明的是**门禁**的断言能变红。本节证明的是**本报告**的断言能变红——
不然一张自己都没被咬过的表,和一个没有断言是同一件事。

**反向验证** `%TEMP%\opencode\verify_negative.py`:把报告**复制一份**,故意改坏 11 处
(§6.2 的 `objects_alive` / `collections` / 删掉一条 inconclusive、§5 表的
`arena=gld` / `arena=ms` / `collections`、§6.3 的一个 N 值、附录 A 的一个 sha /
两行对调 / 删一行 / 改一个用例名),然后跑 `verify_tables.py` 与 `verify_appendix.py`:
**11 处全部变红,未改动的报告仍然绿**。反向验证跑完把副本删掉,不碰正本。

**结构扫描** `%TEMP%\opencode\scan_report.py`(检查 U+FFFD、``` 围栏配对、
转义残留、表格竖线数、字符糊块、连续空行)配 `%TEMP%\opencode\scan_selftest.py`:
**8 种故意损坏全部变红,8 种良性改动全部保持绿**,正本 `rc=0` 且 16 个表格块**确实被访问过**。
两个阈值的边界都测了上下两侧(7 个单字行不报、12 个单字行报;3 个空行不报、4 个空行报),
还测了「整文件 LF 化」「多出一对配平围栏」「代码段里多个竖线」这些**不该报**的改动。
块数不是写死的常量:先跑一遍未改动的报告量出来,再拿去当所有用例的尺子。

#### 这里抓到本线自己的一个**空断言**(而且它一直空着)

`scan_report.py` 的表格竖线数检查(编号 [9])**从加进去到今天为止一直是空转的**:
它对**任何**输入都只会打印 `none`,包括一份被我故意改坏的表。成因不是逻辑写错,
是一个字符:

| 项 | 值 |
|---|---|
| 症状 | 故意把 §5 表第 1 行截成 6 格,扫描器仍报 `none` |
| 成因 | 本报告是 **100% CRLF**(1085 个 CRLF、0 个裸 LF);检查用的分隔行正则是 `^\|[-: |]+\|$`,而 Python 的 `$` **不匹配尾随的 `\r`**,于是它一个表格块都没匹配上 |
| 证据 | 修前 `blocks=0`;修后先量到 15,补上本节这张表后变成 16(每加一张表 +1,数目本身也是量出来的)。改坏一行时修前 `bad=0`、修后 `bad=1` |
| 修法 | 正则改成 `^\|[-: |]+\|\s*$`;并且**把访问到的表格块数一起打印出来**,块数为 0 时扫描器 `exit 2`(空转),不再装作「干净」 |
| 修法二 | 同一个自测还逼出第二个真问题:上面这张表引用了正则,字符类里有一个**裸竖线**,而原检查直接数 `|`,会把代码段里的竖线当成单元格分隔符而误报。改成**数竖线之前先摘掉行内代码段**,并补一条反向用例(代码段里多个竖线 ⇒ 必须不报) |
| 怎么发现的 | **不是**读代码看出来的,是自测里「改坏了却没变红」和「没改坏却报了红」这两格逼出来的 |

**自测本身也错了两次,同一类病根,值得记下来**:

1. 第一版自测用 `io.open(路径)` **文本模式**读本报告,读进来时 CRLF 已被折成 LF——
   于是这份自测**在结构上就不可能复现它存在的理由**(那个 `\r` 依赖)。改成
   `rb` 读原始字节后,同样的用例立刻复现。
2. 第一版自测里围栏那一格写成了 `lambda t: ... if False else (lambda t: ...)`,
   Python 的 `lambda` 优先级最低,整个三元表达式被吞进 lambda 体里,返回的是
   **函数对象**而不是文本,于是抛 `TypeError: write() argument must be str, not function`。
   同一次改动里还有个纯显示 bug:取值用 `got.get(7)`(int 键)去查 `got.get("7")`
   建的 str 键字典,于是所有计数都打成 `None`,三格「MISSED」里有两格其实在响。

**这已经是本线第二次把「自己的测量工具坏了」误当成「被测对象坏了」**
(第一次是 `verify_negative.py` 的变异锚点写错,让它一度「报告被改坏也不红」)。
两次的教训是同一条:**先断言变异真的落在正文里,再相信结论;断言本身也要被反向验证。**

---

## 8. 版本锚定(清单 §8.2 硬要求)

**本线是写者**,锚定自己改的每个文件(§1 表)。另外:**测量期间语料一直在被别人改**,
所以额外拍了**十二份**语料快照(`test/*.eko` + `test/*.expected` 全量 sha256,
**t1–t12 为 248 个文件 = 145 `.eko` + 103 `.expected`**,t13 起 251 = 145 + 106,见 §8.5),外加一个后台看门狗每 60 秒
拍一次并重跑门禁(§8.1)。

**基线 exe 全程未变**:`1992e8cc…0fcf79`,十二份快照逐份核对一致 `[实测]`;
每轮门禁运行 runner 自己也打「跑前 = 跑后」,十几次全部一致。

### 8.1 语料变动 `[实测]`

十二份快照的时间:`t1 18:33:00` / `t2 18:33:29` / `t3 18:33:49` / `t4 18:41:06` /
`t5 18:42:32` / `t6 19:03:11` / `t7 19:14:00` / `t8 19:20:23` / `t9 19:21:31` /
`t10 19:29:16` / `t11 19:38:34` / `t12 19:53:37`。**`t10 → t12` 三份逐文件零差异**,
即本线最后这段窗口里语料确实没再被改(但这不等于「静止」,理由见 §8.4)。

**t1 → t12 之间共 12 个语料文件被改(6 个 `.eko` + 6 个 `.expected`),这 6 个 `.expected` 累计重新生成 9 次**(§8.5 之后又多了 4 个 `.eko` 和 3 个新 golden,
**全窗口 t1 → t14 合计 19 个文件**):

| 文件 | 变更链(大小 @ 最后修改时刻) | `.expected` 重新生成次数 |
|---|---|---|
| `nogc_root_survives_churn.eko` | 5299 @14:10 → 10808 @18:40:20 → 12003 @19:01:50 | — |
| `nogc_root_survives_churn.expected` | 320 @14:11:30 → 472 @18:40:57 → 473 @18:41:12 → 513 @18:55:00 | **3** |
| `nogc_scope_loop_reuse.eko` | 13958 @18:31:40 → 14680 @18:33:10 → 16213 @18:38:08 | — |
| `nogc_scope_loop_reuse.expected` | 61 @14:16:31 → 590 @18:37:50 | **1** |
| `nogc_oom_align_16.{eko,expected}` | 6589→10699 @18:35:37 / 119→124 @18:35:42 | **1** |
| `nogc_oom_controlled.{eko,expected}` | 4866→6899 @18:34:28 / 94→92 @18:34:34 | **1** |
| `nogc_oom_no_free_in_none.{eko,expected}` | 6085→7163 @18:36:16 / 125→121 @18:36:22 | **1** |
| `nogc_scope_shadow_redeclare.eko` | 3417 @14:17:17 → 12986 @19:16:57 → 13279 @19:21:26 → 13315 @19:21:55 → 13714 @19:24:35 | — |
| `nogc_scope_shadow_redeclare.expected` | 164 @14:17:47 → 633 @19:17:25 → 751 @19:28:02 | **2** |
| `nogc_alias_arena_adjacent.expected`(t1 之前) | 377 @14:11:48 → 1026 @18:27:48 | **1** |
| `exe` | 全程未变 | — |

**`t1..t14` 共 9 次 + t1 之前的 `alias_arena_adjacent` 1 次 = 本线窗口内 10 次 `.expected` 重新生成**;另有 3 个 `.expected` 是**全新新增**的(§8.5)。**所以被别的线碰过的 `.expected` 一共 10 个不同的文件。**

这些数字是 `snap_ledger.py` 从 12 份快照里**算**出来的,不是抄进报告的常量 —— 第一版那个脚本把快照标签列表**写死成开工时那几份**,我补到 t12 时它就悄悄少算了 1 次,是复核 §11 时才发现报告和脚本对不上,现已改成扫目录。

**本线窗口内被别的线改动的文件**(非本线所为,`LastWriteTime` + sha256 双重证据):

| 文件 | 本线开工时 | 快照 t6(19:03) | 谁 |
|---|---|---|---|
| `nogc_scope_loop_reuse.{eko,expected}` | 2490 B / 61 B | 16213 B / 590 B | 别的线 |
| `nogc_eq_chan.eko` | 7881 B / 14:21:39 | 9705 B / 18:31:24 | 别的线 |
| `nogc_alias_arena_adjacent.eko` | 5414 B / 14:11:08 | 23406 B / 18:27:27 | 别的线 |
| `nogc_alias_arena_adjacent.expected` | 377 B / 14:11:48 | **1026 B / 18:27:48** | 别的线(**重生成过 golden**) |
| `nogc_mode_oracle.eko` | 3381 B / 14:07:22 | 5689 B / 18:23:29 | 别的线 |
| `nogc_root_survives_churn.{eko,expected}` | 5299 B / 320 B | **12003 B / 513 B** | 别的线(**golden 重新生成 3 次**) |
| `nogc_oom_align_16.{eko,expected}` | 6589 B / 119 B | 10699 B / 124 B | 别的线 |
| `nogc_oom_controlled.{eko,expected}` | 4866 B / 94 B | 6899 B / 92 B | 别的线 |
| `nogc_oom_no_free_in_none.{eko,expected}` | 6085 B / 125 B | 7163 B / 121 B | 别的线 |
| `test_class_map.eko` | 680 B / 09-29 | 663 B / 18:20:26 | 别的线 |
| `run_gc_matrix.py` | 21387 B / 14:13:27 | 50522 B / 18:30:53 | 别的线 |
| `verify_mode_oracle.py` | 不存在 | 26753 B / 18:28:28 | 别的线(新增) |
| `nogc_scope_shadow_redeclare.{eko,expected}` | 3417 B / 164 B | **同左(t7 之前未动)** | 别的线,**t7 之后才动手**(§8.2) |

### 8.2 收尾时语料仍在动 —— 门禁红过一次,又被对方自己修绿了

`[实测]` 快照 t7(19:14)与 t6 逐文件一致,本线一度以为可以收口。**20 秒后就不对了。**

```
t8 19:20:23   nogc_scope_shadow_redeclare.eko      3417 B -> 12986 B  (19:16:57)
              nogc_scope_shadow_redeclare.expected   164 B ->   633 B  (19:17:25)  <- golden 又被重新生成
t9 19:21:31   nogc_scope_shadow_redeclare.eko     12986 B -> 13279 B  (19:21:26)   (golden 没跟上)
19:24:35      nogc_scope_shadow_redeclare.eko     13279 B -> 13714 B  (golden 还是没跟上)
```

于是 19:19 那一轮门禁 `102 passed / 1 failed`、**`exit=1`** `[实测]`。看门狗连续 5 轮复现,
每轮都是同一个用例、同一份差异 `[实测]`。

**成因已定位到行,不是 flaky、不是后端差异、不是缓存** `[实测]`:

* 实跑输出 761 B、golden 633 B;**差的是 4 行 `print(..., _pre, ...)`**
  (`shadow_array_pre` / `shadow_nested_pre` / `shadow_map_pre` / `shadow_type_pre`),
  它们在 `.eko` 第 116 / 134 / 230 / 248 行,是在 golden 生成之后才加进 `.eko` 的。
* **golden 恰好等于「实跑输出删掉这 4 行」**——逐字节相等 `[实测]`。
  也就是说 golden 是**加这 4 行之前**那一版 `.eko` 的正确产物,不是手编的、不是截断的、
  也不是拿 `--gc-stats` 的输出烤进去的(带 stats 是 861 B,不带是 761 B,都对不上)。
* golden 是实跑输出的**严格子序列**(只删、不改序、不改内容),排除了「重排 / 乱序」类解释。
* `--gc=none` 与 `--gc=mark-sweep` 输出**逐字节相同**(都是 761 B / `aa917a82cdac`),
  加 `--no-cache` 也一样 ⇒ 排除缓存、排除后端。
* 看门狗 5 轮稳定复现 ⇒ **不是 flaky**。

⇒ **这是 §4 P0-C 第三次红灯的同一个成因(语料 `.eko` 与 `.expected` 版本不同步窗口),
只不过换了个文件。**

**然后对方自己把它修绿了 —— 这正好验证了上面的诊断。** `[实测]` 看门狗记录:

```
19:28:02   nogc_scope_shadow_redeclare.expected  633 B -> 751 B   <- 对方重新生成了 golden
19:28:59   门禁 exit=0   103 passed / 0 failed        <- 同一分钟就绿了
19:30:08   门禁 exit=0   103 passed / 0 failed
```

**本线在这 10 分钟里一次都没碰过 `nogc_scope_shadow_redeclare.{eko,expected}`**
(§8.1 的台账可查:这两个文件的 5 次变动全部落在 19:16:57–19:28:02,本线在此期间的
唯一写操作是本报告和 `%TEMP%` 下的脚本)。**红灯的打开和关闭都不是本线造成的。**
这一段是「先分类再上报」最干净的一次演示:**因为没有代劳,「谁在什么时候改了什么」
才是可查的**,而且对方的修复动作正好落在诊断预测的那一步上。

**注意这条红灯同时暴露了一个流程事实:对方是「先改 `.eko`,隔几分钟再补 golden」,
中间这段时间门禁必然红。** 本线窗口内这个模式出现了 **4 次**
(`root_survives_churn` 两次、`scope_loop_reuse` 一次、`scope_shadow_redeclare` 一次),
每次都要靠「谁最后补 golden」来收尾。**这不是本线能修的**,但值得在流程上记一笔:
改 `.eko` 和补 `.expected` 应该是同一个动作。

### 8.3 这是隔离纪律的违反,必须报给管理者

清单 §8.1 要求「每个写者显式声明它拥有的文件,别的线一律只读」。本线只读的文件里,
**10 个 `.eko` 和 10 个 `.expected` 在测量期间被别人改写,其中 9 个 `.expected`
被重新生成过(累计 10 次),另 3 个是全新新增的**。清单 §5 隔离纪律第 5 条专门警告过
「永远不许用『跑一遍把输出存下来』的方式生成 `.expected`」——
**本线无法核实那 10 次是不是这么做的,只能报告这个事实。**
(`nogc_scope_shadow_redeclare` 那一次的取证反而说明对方**是**用脚本正确生成的:
golden 与当时那版 `.eko` 的实跑输出逐字节一致,只是后来 `.eko` 又被改了。)

### 8.4 后果:§5 的表锚定在 t10,**它不是「最终」语料**

清单 D2 / §8.5 说的「全部静止后重跑一次才是地面真相」。**看门狗跑了 14 轮、约 16 分钟,
原始记录如下**(`watch_corpus.py`,每 60 秒拍一次全量 sha256 并重跑门禁,只写 `%TEMP%`,
**全程不碰仓库**):

```
19:22:01  起始                248 个语料文件, exe 1992e8cc…   门禁 exit=1   102 passed / 1 failed
19:23:11  变动 0              门禁 exit=1   102 passed / 1 failed
19:24:20  变动 0              门禁 exit=1   102 passed / 1 failed
19:25:29  变动 1 (.eko)       门禁 exit=1   102 passed / 1 failed
19:26:39  变动 0              门禁 exit=1   102 passed / 1 failed
19:27:49  变动 0              门禁 exit=1   102 passed / 1 failed
19:28:59  变动 1 (.expected)  门禁 exit=0   103 passed / 0 failed   <- 对方补了 golden
19:30:08  变动 0              门禁 exit=0   103 passed / 0 failed
19:31:17  变动 0              门禁 exit=0   103 passed / 0 failed
19:32:27  变动 0              门禁 exit=0   103 passed / 0 failed
19:33:36  变动 0              门禁 exit=0   103 passed / 0 failed
19:34:46  变动 0              门禁 exit=0   103 passed / 0 failed
19:35:55  变动 0              门禁 exit=0   103 passed / 0 failed
19:37:04  变动 0              门禁 exit=0   103 passed / 0 failed
19:38:14  变动 0              门禁 exit=0   103 passed / 0 failed
```

**16 分钟里语料一共动了 3 次**(其中 1 次在窗口开始前),**门禁红了 5 轮、绿了 8 轮。**

**这份记录给出两个结论,方向相反,必须一起说:**

1. **「绿」不等于「稳」。** 同一个 `1992e8cc…` 二进制、同一份 runner,
   在这 16 分钟里从 102/103 变成 103/103。**唯一的自变量是语料。**
   所以「跑一次绿了」这个证据本身几乎没有信息量 —— §5 的表和附录 A
   **必须**配版本锚定读,否则读者无法判断它说的是哪一版语料。
2. **本轮最接近 D2 要求的窗口是最后 9 分钟**(19:28:59 → 19:38:14):
   零变动 + 8 轮连续 `exit=0`。**但 9 分钟不构成「全部静止」的证据** ——
   前面 5 分钟里它也静过 3 轮,然后又被改了一次。
   本线**不把 9 分钟说成「静止」**,只如实记为「最后一次变动之后 9 分钟未再变动」。

**因此 §5 的表和附录 A 已重测并重锚到快照 t10(19:31)**(§5 表只有 1 行变,见 §5 结尾的对照)。
**它仍然不是「最终」语料** —— 从 t10 到 t12 语料没有再动过,**但 19:55 对方又动了**(§8.5),所以这句话在写下的 19 分钟后就作废了。

**我没有去「协调」或「等待」**:那不是本线的职责,而且等待不会让结论更真。
**本线的交付是把测量方法、判据和已测数据落盘,让重跑是一条命令的事:**

```
cd ekolang && python -X utf8 test\run_all_expected.py
```

约 11 秒,`%TEMP%\opencode\watch_corpus.py` 可以在任何时候把它跑起来看当前状态。


### 8.5 收尾验证期间语料第三次变动 —— 门禁从 103 例变成 106 例,仍然全绿 `[实测]`

**这份报告写完结构扫描、跑完最后一轮反向验证之后,语料又动了。**
`corpus_snap.py t13`(19:57)与 `t12`(19:53:37)逐文件对比:

```
t12 19:53:37   248 files (145 .eko + 103 .expected)
  + nogc_lifetime_scalar_ok.expected    3 B  19:55:16
  + nogc_lifetime_param_ok.expected     2 B  19:55:27
  + nogc_lifetime_nostore_ok.expected   2 B  19:55:33
  ~ nogc_lifetime_escape.eko     571 B -> 961 B  19:56:29
  ~ nogc_lifetime_scalar_ok.eko  423 B -> 737 B  19:56:36
  ~ nogc_lifetime_param_ok.eko   297 B -> 488 B  19:56:47
  ~ nogc_lifetime_nostore_ok.eko 344 B -> 537 B  19:56:55
t13           251 files (145 .eko + 106 .expected)   exe 不变 1992e8cc...
```

**对 E1 结论的影响:零。** `[实测]` 理由三条,逐条可核:

1. **§5 那 27 个 `nogc_*` 一个字节都没动。** 新增/改写的全是 `nogc_lifetime_*`,
   它们不在 §5 表里,也不在附录 A 里。`verify_tables.py` 与 `verify_appendix.py`
   在这次变动**之后**重跑,仍然 `mismatches: none` / `VERDICT: OK`。
2. **新长的 3 个 golden 让门禁从 103 例变成 106 例,而门禁仍然是绿的**:
   `106 cases: 106 passed / 0 failed`,`exit=0`,`vm-only 0 / vm-bad 0 / both-bad 0`,
   `NOGC-REJECT 0`,`GC-DIVERGENCE 0`,`ekoc.exe` 跑前跑后 sha256 一致。
   **这是本线第一次在「不是自己测过的那份语料」上拿到绿** —— 也就是说 §3.1 那套双后端
   逻辑对新用例是自动生效的,不需要本线再改一行。
3. **新用例在覆盖口径上是 `inconclusive`,报告不把它算成 arena 的证据**:
   `nogc_lifetime_{scalar,param,nostore}_ok` 两个后端 `collections=0`、
   `objects_alive` 逐字段相同(4 / 3 / 3)。它们让 §6.5 的分母从 103 变 106,
   但**不改变 §6.2/§6.3 的 27 个 `nogc_*` 结论**,也不让 §6 的 23/27 变成 26/27。

**这一波把 §8.4 的结论 2 从「我不把它叫静止」升级成「它确实不是静止」**:
看门狗那 9 分钟零变动窗口(19:28:59 → 19:38:14)之后,语料在 **17 分钟** 后又动了。
清单 D2 说的「全部静止后重跑一次」,在这个项目上**不是一个可以等到的状态**,
是一个需要由管理者定义的规则(比如「语料仓冻结 24 小时」),不是本线能自己观测到的事实。

---


## 9. 收尾时的一次完整门禁运行(原始输出摘要)

`[实测]` 2026-10-01 19:05,语料快照 t6,`cd ekolang && python -X utf8 test\run_all_expected.py`,
不设任何环境变量:

```
ekoc : D:\project\litematica-preview\ekolang\interpreter\ekoc.exe
sha256 跑前 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
cwd   = D:\project\litematica-preview\ekolang   (硬约束：见本文件头部 §cwd)
gc    = both   target = vm   native-gc = mark-sweep

── 后端判据（arena 是不是真的跑了）─────────────────────────────
  硬证据 differential   22
  不可判定 inconclusive  81
  无判据   no-stats        0

  both-ok   103
  vm-only     0
  vm-bad      0
  both-bad    0

==== 103 cases: 103 passed / 0 failed (vm/both) ====
     ekoc.exe sha256 跑后 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79（与跑前一致，本轮结论有效）
exit=0
```

**这一轮(`exit=0`)是 t6 语料上的基线,不是收尾时的最后一轮。**
同一份 runner 在本线窗口内一共出现过 5 次红灯,成因见 §4 P0-C 与 §8.2,
**没有一次是本线引入的**,也没有一次是靠放宽断言弄绿的——每次都是先分类再上报。

**19:19 之后语料又被并发线改动(§8.2)。门禁先红了约 9 分钟,又被对方补上 golden 变绿。**
`[实测]` 看门狗原始记录:

```
19:22:01  起始               248 个语料文件, exe 1992e8cc…   门禁 exit=1   102 passed / 1 failed
19:23:11  变动 0             门禁 exit=1   102 passed / 1 failed
19:24:20  变动 0             门禁 exit=1   102 passed / 1 failed
19:25:29  变动 1 (.eko)      门禁 exit=1   102 passed / 1 failed
19:26:39  变动 0             门禁 exit=1   102 passed / 1 failed
19:27:49  变动 0             门禁 exit=1   102 passed / 1 failed
19:28:59  变动 1 (.expected) 门禁 exit=0   103 passed / 0 failed   <- 对方补了 golden
19:30:08  变动 0             门禁 exit=0   103 passed / 0 failed
```

**关键的是:同一个二进制、同一份 runner,门禁在这 8 分钟里从红变绿。**
形成差异的只是语料——而开红和关红都不是本线造成的(§8.2)。
这 8 轮里门禁只报出 `exit=1/1/1/1/1/0/0`,**没有任何一次是靠改断言换来的**。

红灯那几轮的差异定位(`exit=1` 时的原始输出):

```
[FAIL] nogc_scope_shadow_redeclare.eko vm/none=MISMATCH vm/mark-sweep=MISMATCH
    VM/NONE: MISMATCH (exit=0)
    VM/NONE line 7: expected='shadow_array_inner_len 1'  got='shadow_array_pre [1, 2, 3]'
    VM/NONE line 8: expected='shadow_array_outer_len 1'  got='shadow_array_inner_len 1'
    ...
    VM/NONE line 32: expected='<missing>'  got='SHADOW_OK'
```

**`exit=0` 那轮的原始输出摘要**(19:28:59,非上面 19:05 那轮):

```
ekoc : D:\project\litematica-preview\ekolang\interpreter\ekoc.exe
sha256 跑前 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79
cwd   = D:\project\litematica-preview\ekolang
gc    = both   target = vm   native-gc = mark-sweep

── 后端判据（arena 是不是真的跑了）─────────────────────────────────
  硬证据 differential   22
  不可判定 inconclusive  81
  无判据   no-stats        0

  both-ok   103
  vm-only     0
  vm-bad      0
  both-bad    0

==== 103 cases: 103 passed / 0 failed (vm/both) ====
     ekoc.exe sha256 跑后 = 1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79（与跑前一致，本轮结论有效）
exit=0
```

**这 8 分钟里 `differential` 从 21 变回 22、`inconclusive` 从 82 变回 81。**
这不是新问题——就是 §6.5 说的「每轮都在动」:它取决于当轮哪些用例正好会
flaky 地拍到一个无法分辨的 stats 结果。**runner 只报当轮实测值,不写死。**

**不过这个「绿」不能报成「B04 通过」,理由见 §12。**

---

## 10. 本线**没有**做到的(否定结论,和肯定结论同等重要)

1. **4/27 个 `nogc_*` 无法逐例证明 arena 执行**(§6.4)。试过 7 种手段,
   结论是「对从不回收的程序,两种分配器按构造不可区分」,**没有信号,不是判据不够好**。
2. **没定位 `nogc_alias_arena_adjacent.eko` 负载相关 flake 的根因**(§4 P0-C)。
   单独跑 200 次/后端 0% 失败,门禁里 10 次撞到 1 次。已排除「内在不确定性」,
   未排除「进程数/并发压力」。这条需要 E2 那条线一起看。
3. **没修 P0-A 的产品层根因**(`Lexer.hpp:817-823` 的 cwd 相对关键字表 +
   指错方向的错误消息)。我在 runner 里绕开了(cwd 写死),**产品缺陷仍在**,
   任何手敲 `ekoc` 的人换个目录还会踩。
4. **native 侧的 arena 覆盖没做**,也做不到有意义的程度(§3.7)。E1 的结论是 VM 侧的。
   顺带一提:native 侧能不能跑还取决于 `g++` 在不在 `PATH` 上,而它**默认不在**(§4 P0-D);
   门禁侧已经预检,但**产品侧仍然会把「找不到编译器」报成「编译失败」**。
5. **拿不到「当前语料」的地面真相**(§8.4)。
   这不是「没等待」,是**实测到做不到**:
   19:14 -> 19:24 这 10 分钟里语料改了 4 次,看门狗记录到的是
   「间歇性安静 + 反复再动」,不是安静。
   若对方后来静止了,重跑是一条命令:
   ```
   cd ekolang && python -X utf8 test\run_all_expected.py
   ```
   约 11 秒。**本线不替别人做这一步**(理由见 §8.4)。
6. **「两个后端 stdout 相同」这条判据本身不带「非空」约束。** §5 的 t1 版就栽在这儿:
   一个编译失败的用例两边都是空串,「arena == mark-sweep」假性成立。
   **门禁本身没被骗过去**——它对 `rc != 0` 一律判 FAIL,`e1a_cross.py` 也因为
   `arena_sha != golden_sha` 而把那一列如实记成 26/27。真正会被骗的是**任何只用
   「两边相同」当证据的读法**(我第一版报告就是这么写的,附录 A 记着这个坑)。
   要根治,得在门禁里显式断言「参与后端一致性比较的输出必须非空」。

---

## 附录 A:27 个 `nogc_*` 的 stdout sha256(前 12 位,语料快照 t10)

行尾归一化后、摘掉 `--gc-stats` 统计块的 sha256。**27 个用例两个后端的值全部相同**,
这也是「arena 与 mark-sweep stdout 逐字节相同 27/27」的直接凭据。

```
0350d180094d   nogc_alias_arena_adjacent         0f1538399672   nogc_alias_closure_capture_ref
c12e714567f5   nogc_alias_two_refs_mutate        74337a66a1b7   nogc_alias_write_through
0a3580b30006   nogc_eq_array                     bb374f10a3d1   nogc_eq_chan
ad0a325e6cd1   nogc_eq_closure                   3227d9392d66   nogc_eq_ctrlflow
f41523d9f830   nogc_eq_map                       f92155722858   nogc_eq_nested
ed23ef90ea24   nogc_eq_scalar                    0bf01d8087ed   nogc_eq_string
9e0178fd3837   nogc_escape_return_array          fb585ad08889   nogc_mode_oracle
d2f03086002f   nogc_oom_adjacent_no_overlap      7f8dac969b17   nogc_oom_align_16
1f5eb5836c9a   nogc_oom_alloc_zero               3aceb91d64ab   nogc_oom_controlled
5ddae9b36651   nogc_oom_no_free_in_none          f880bb72f6e5   nogc_oom_small_block
82e7c2f9358c   nogc_root_constants               b752c201891d   nogc_root_gc_parity
dc7c7c834ebf   nogc_root_globals                 2ca02183e76f   nogc_root_string_intern
f957786d72c4   nogc_root_survives_churn          66a68e70805f   nogc_scope_loop_reuse
22ee30fe23b5   nogc_scope_shadow_redeclare
```

**与 t1 那一版相比有 6 个值变了**,全部对应「被并发线改过」的文件:
`nogc_oom_align_16`(`b2232688fe3a`->`7f8dac969b17`)、`nogc_oom_controlled`
(`b14b412ef25c`->`3aceb91d64ab`)、`nogc_oom_no_free_in_none`(`dc94ae99a94f`->`5ddae9b36651`)、
`nogc_root_survives_churn`(`617b65d83687`->`f957786d72c4`)、`nogc_scope_loop_reuse`
(`e3b0c44298fc`->`66a68e70805f`)、`nogc_scope_shadow_redeclare`
(`e3103a6a4c18`->`22ee30fe23b5`)。**其余 21 个一字未变** ——
说明并发线的编辑高度集中在少数文件上,不是全库漂移(§8.1)。

**这 6 个里有一个值得单独记:`nogc_scope_shadow_redeclare` 的值是在 19:16–19:28 之间变的,
而它先变红、后被对方补 golden 变绿(§8.2)。** 也就是说附录里这个数字,
和门禁在那一刻红不红,是同一件事的两面。

**`nogc_scope_loop_reuse` 的 `e3b0c44298fc`(t1)是空输入的 sha256。**
那一版两个后端都编译失败、stdout 都是空串,「相同」是空串的相同,不是语义等价——
所以当时把它算进「27/27 相同」是**虚的**,§5 的汇总才不得不把 `arena == golden`
降成 26/27。**这一版它有真实内容了(`66a68e70805f`),27/27 不再含水分。**

**教训:「两个后端输出相同」这个判据本身不会告诉你「相同」是不是因为都等于空串。
必须配一条「拿到的输出非空」的检查,否则空输出会把一个红灯伪装成绿灯。**

**版本说明**:本线更早一轮(t1 之前)测量里 `nogc_alias_arena_adjacent` 是 `72f0f4199941`,
对应的是**旧的 5414 B 版本**;此后文件被并发线改到 23406 B,值变为 `0350d180094d`。
`nogc_eq_chan` / `nogc_scope_loop_reuse` 同样在窗口内被并发线改过。
**上表全部取自快照 t10,不是「最终」语料**(§8.4)。

---

## 11. 临时脚本在哪 / 为什么有一个没删

派单要求临时脚本放 `%TEMP%\opencode\`、不进仓库、`finally` 清理。**已清理**:

| 已删 | 内容 |
|---|---|
| `%TEMP%\opencode\astarcopy\`、`astar\` | cwd 依赖实验的源文件副本与输出 |
| `%TEMP%\opencode\art\` | native `--artifacts` 试跑产物 |
| `%TEMP%\opencode\diffsnap*.py` / `summ.py` / `shas.py` | 一次性的 diff / 汇总小脚本 |
| `%TEMP%\opencode\na\` | P0-D 复现时手动指定的 `--artifacts` 落点 |
| `%TEMP%\opencode\dbg_selftest*.py`、`dbg_soup.py` | 定位 §7.3 那个空断言时的一次性探针,结论已写进报告,脚本本身不留 |

> `dlltest\` **不再手工维护**了:它原来是我手工造的 fixture,在这次清理里被删掉,
> 结果把 §7.1 的 M8 变异测试变成了不可复现(§7.1 有详细记录)。现在 `e1a_mutate.py`
> 自己造、自己断言、自己清,跑完不留痕。

**保留**(需要管理者裁决,不该我单方面删):

| 保留 | 为什么 |
|---|---|
| `%TEMP%\opencode\e1a_mutate.py` | **§7.1 变异测试**。它是「新断言能变红」这一红线的唯一凭据,删了就没法复核。它只读仓库,跑一次约 40 秒。**建议搬进 `test/`**(例如 `test/mutate_gate.py`),但那不是本线拥有的文件 |
| `%TEMP%\opencode\e1a_cross.py` | §5 逐例表的生成脚本(两个后端 × `--gc-stats` × 行尾归一化 × 门禁口径比对)。输出 `e1a_cross_nogc.json` |
| `%TEMP%\opencode\e1a_maxheap.py` | §6.3 第二个判据(二分 `--max-heap`)。**必须带 `E1A_HI=134217728` 跑**,否则三个分配量大的用例会被「4 MiB 都活不下来」误判成 SKIP |
| `%TEMP%\opencode\corpus_snap.py` + `corpus_t1..t12.json` + `snap_diff.py` + `snap_facts.py` + `snap_ledger.py` | §8 版本锚定证据。`snap_ledger.py` 输出的是「哪些 `.expected` 被重新生成过、各多少次」的台账,直接对应 §8.1 的表 |
| `%TEMP%\opencode\watch_corpus.py` + `watch_log.txt` | **§8.2/§8.4 的证据**。每 60 秒拍一次全量 sha256 并重跑门禁,用来回答「语料会不会静止」。只写 `%TEMP%`,**不碰仓库** |
| `%TEMP%\opencode\dbg_shadow*.py` | §8.2 定位红灯成因用的取证脚本(排除 stats / 缓存 / 后端 / 重排 / 空输出五种解释) |
| `%TEMP%\opencode\gate_t8.txt` | §9 那轮**红**门禁的原始输出留档 |
| `%TEMP%\opencode\e1a_flake.py` / `flake1.py` | §4 P0-B 的 13% 测量 |
| `%TEMP%\opencode\verify_appendix.py` / `verify_tables.py` | **把本报告的表格反向核对回测量数据**:逐格比对 §5 的 27 行、§6.3 的 22 个 N 值、附录 A 的 27 个 sha256。跑一次约 1 秒,输出 `mismatches: none` 才算报告没写错 |
| `%TEMP%\opencode\verify_negative.py` | **上两条的反向验证**:把报告复制一份改坏 11 处,证明每一条都真的会红;副本用完即删,正本不动(§7.3) |
| `%TEMP%\opencode\scan_report.py` / `scan_selftest.py` | 报告的**结构**扫描(9 项)+ 自测(8 种损坏必红、8 种良性改动必绿)。§7.3 那个空断言就是它抓到的 |
| `%TEMP%\opencode\gate_t13.txt` / `gate_final3.txt` / `e1a_cross_t10.txt` / `maxheap_t5.txt` / `mutate_t11.txt` / `neg_t11.txt` / `scan_out.txt` | 上面几节的原始输出留档 |

**报告里的每个数字都能用上面某个脚本一条命令重跑;每个表格都能用 `verify_*.py`
反向核回测量数据;每一条 `verify_*` 又都被 `verify_negative.py` 证明过能变红。**

---

## 12. 给管理者的一句话

E1 的技术活做完了:**arena 覆盖从 0/27 变成默认门禁里的双后端对照,27 个 golden 零矛盾,
23/27 有逐例硬证据,4/27 写明「结构上不可判定」并给了为什么。**
在快照 t6 语料上默认门禁 `exit=0` 103/103,连续 4 次,不带任何环境变量;
**交付前那一轮语料已经长到 106 例,门禁 `106 passed / 0 failed`、`exit=0`(§8.5)**;
`ekoc.exe` 的 sha256 全程未变,没有碰过任何 `.expected`。

**但门禁的「绿」不是持久的,而且本线没有去修它。**
`nogc_scope_shadow_redeclare` 的 `.eko` 在它的 golden 生成之后被并发线加了 4 行 `print`,
门禁从 19:19 红到 19:28:59(约 9 分钟),成因已定位到行(§8.2)。
**红灯的打开和关闭都不是本线造成的**,本线在那 10 分钟里一次都没碰过那两个文件(§8.1 台账可查)。
**本线不代劳**,理由见 §8.4:`.expected` 是本线明令不许碰的,`.eko` 也不是本线的。

**这一轮不适合直接对外报「B04 通过」**,理由有四条,都不是本线能修的:

1. **门禁的「绿」不是持久的**(§9 看门狗 8 轮记录:同一个二进制下 `exit=1 × 5 -> exit=0 × 2`)。它绿是因为**对方补了 golden**,不是因为本线改了什么。一旦对方再动 `.eko` 而忘了补 golden,它会再红——这个模式本线窗口内出现了 **4 次**(§8.2)。
2. **语料在测量期间被别人动了 19 个文件,其中 10 个 `.expected` 被重新生成过(累计 10 次)或全新新增**(§8.1、§8.5)——
   清单 §8.1 的隔离纪律被违反了,得先查清楚哪条线越界、以及那些 golden 是不是用
   「跑一遍把输出存下来」的方式生成的(本线无法核实)。
3. **清单 D2 说的「全部静止后重跑一次」在这个项目上不是一个可以等到的状态**(§8.4、§8.5):
   看门狗量到的 9 分钟零变动窗口之后 17 分钟,语料又长了 3 个用例。
   看门狗测到的是间歇性安静 + 反复再动:19:22→19:30 这 8 分钟语料改了 3 次,
   最长的零变动间隔只有 70 秒。
   另:`nogc_eq_chan` 13% flake 是清单 E2 已知问题,本线把单次调用撞上它的概率
   从 13% 抬到了 24.3%(§4 P0-B);`nogc_alias_arena_adjacent` 还有一个负载相关
   flake 根因未定位(§10.2)。
4. **4/27 的 arena 覆盖只能靠代码路径论证**,拿不到运行期证据(§6.4)。
   要变成 27/27,得让这四个用例的分配量跨过回收阈值 —— 那是语料改动,不是门禁改动。

**本轮新报出的三个 P0**(都不在派单里,前两个只绕开未修、第三个已在门禁里修掉):

| P0 | 位置 | 状态 |
|---|---|---|
| Lexer 用 cwd 相对路径找 `keywords.json`,报错却说「全角标点」 | `interpreter/compiler/Lexer.hpp:817-823` | 门禁侧绕开(cwd 写死),**产品缺陷仍在** |
| 缺 `g++` 被报成「C++ 编译失败」,于是每个用例都成「代码生成缺陷」 | ekoc 调 g++ 的那一层 | **门禁侧已修**(§3.8 预检 + M9);产品侧仍应区分「找不到编译器」与「编译出错」 |
| `nogc_eq_chan` flake 率 13%(清单记 3%),且其中一种形态是**真的收到 nil** | 运行时 / 协程调度 | 未修(属 E2 授权范围) |

**建议单开四条线**:P0-A 的 Lexer cwd 依赖;ekoc 区分「找不到编译器」;
`nogc_alias_arena_adjacent` 的负载相关 flake 根因(与 E2 那条线合看);
以及把 `e1a_mutate.py` 提升为仓库内的常驻门禁(§11)。