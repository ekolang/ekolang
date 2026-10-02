# B2 逃逸分析落地施工单

> **性质:只读调研 + 施工单。本批未改任何 `interpreter/**`,未建任何 `.eko` / `.expected`,未改任何门禁。**
> **唯一产出:本文档。**
> **基线 exe:`build/baseline/ekoc.exe` sha256 `1992e8ccbe3c3b632e4ee8f1e97544e95e18547d9412ca0e50f27688dd0fcf79`**
> (跑前跑后各校验一次,一致 —— 见 §0.3)
> 测量脚本与全部临时用例在 `%TEMP%\opencode\b2probe\`,**不进仓库**。
> 未执行任何 git 写操作。

---

## §0 一句话结论与本轮怎么验的

### §0.0 结论

**B2 的算法侧(B1 的 `EscapeSummary`)已经存在且正确,但完全没接线;B2 缺的不是算法,是
「分配点粒度的判定 + 把判定搬进 VM 的通道 + `Value` 标记位」。另外方案 §6 V4 点名的
那条待修 bug 在今天的树上已经不存在(该行现在不是指针比较),V4 应当关闭而不是等修。**

更精确一点,给实施者三句话:

1. **`EscapeSummary.hpp` 是唯一的逃逸分析实现,实测零 include、零调用。** 它回答的是
   「函数 f 的第 i 个形参会不会被带出去」(per-**parameter**);B2 需要的是「这个 AST
   表达式产生的对象会不会逃出作用域」(per-**allocation-site**)。这不是同一个轴 ——
   B2 的核心工作量是把前者**消费**成后者,不是重写算法。
2. **今天 `--gc=none` 全 arena,所以任何只断言 stdout 的用例都无法区分「B2 存在」与
   「B2 不存在」。** 我实测了:同一段「局部数组存进返回 map」的代码,绕开那道编译期
   检查后在 `--gc=none` 下运行完全正确(§2.3)。⇒ 阶段 B 用例真正的阻塞不是「等 B2
   才能写出 stdout 断言」,而是「需要一个能失败的放置判据,而那个判据今天不存在」。
3. **13 例阶段 B 里,相当一部分根本不是被 B2 挡住的**,而是被语言/编译器/VM 的既有缺陷
   挡住(B2 修不了)。逐例归属见 §3.4。

### §0.1 本轮的纪律遵守

| 项 | 做法 |
|---|---|
| 固定 exe | 只用 `build/baseline/ekoc.exe`,跑前跑后比 sha256(§0.3) |
| cwd | 全部 `cwd = ekolang`(硬约束 9) |
| DLL | 基线 exe 旁边已有三个 MinGW 运行时 DLL,跑它**零 PATH 依赖**(§0.4) |
| 临时脚本 | `%TEMP%\opencode\b2probe\`,不进仓库 |
| 编译自己的 exe | `g++` 前设 `$env:PATH = "C:\Environment\cpp\mingw64\bin;$env:PATH"`;产物跑前也设 PATH(用了 `std::vector`/`std::string`,需要 `libstdc++-6.dll`) |
| 禁改文件 | `interpreter/**`、`test/run_all_expected.py`、`tools/ci_check.py`、任何非分配给我的 `.eko`/`.expected` —— **一个都没碰** |
| git | 只读(`git status --porcelain`) |

### §0.2 一个必须先说的观测:文件在我脚下被改

调研中途 `test/nogc_escape_return_array.eko` 从 86 行变成 109 行,
`func build(n)` 变成 `func build(n, base)`(B4 线在写)。我一度把「`build` 报了 2 个形参」
当成 `EscapeSummary` 的 bug,逐例 bisect 才发现是**文件变了、2 个形参是对的**。

⇒ 这条写进文档是因为:§1 的所有行号都可能随其它线漂移。**核对方式一律按符号名**
(`grep -n 'checkNoGcLifetime'`),不要按行号。这与 `gc-runtime-option.md` §5.1/§8.5
自己定的规矩一致。

### §0.3 基线 exe 校验(跑前 / 跑后)

```
# 跑前
PS> (Get-FileHash build\baseline\ekoc.exe -Algorithm SHA256).Hash
1992E8CCBE3C3B632E4EE8F1E97544E95E18547D9412CA0E50F27688DD0FCF79

# 全部测量跑完之后
PS> (Get-FileHash build\baseline\ekoc.exe -Algorithm SHA256).Hash
1992E8CCBE3C3B632E4EE8F1E97544E95E18547D9412CA0E50F27688DD0FCF79
```

**一致,本轮结论有效。**

### §0.4 基线 exe 的 DLL 依赖(顺带记一笔)

```
PS> Get-ChildItem build\baseline
ekoc.exe            1333206
libgcc_s_seh-1.dll   938161
libstdc++-6.dll     2597845
libwinpthread-1.dll   72171
SHA256.txt               66
```

三个 MinGW 运行时 DLL 与 exe 同目录 ⇒ Windows DLL 搜索顺序第 1 位命中 ⇒ **跑基线 exe
不需要改 PATH**。这条对实施者也有用:固定 exe 副本时**把 DLL 一起复制**,否则换机器就挂。

---

## §1 现状盘点

### §1.1 `interpreter/` 下逃逸分析的痕迹 —— 逐文件

先把「看起来像逃逸、其实不是」的命中清掉,免得实施者按 `grep escape` 找错方向。

| 文件 | `escape` 类命中 | 是不是指针逃逸分析 |
|---|---|---|
| `compiler/EscapeSummary.hpp` | 78 | ✅ **是。唯一的实现** |
| `compiler/SemanticAnalyzer.hpp` | 12 | ⚠ **半是**:只有 `checkNoGcLifetime`,见 §1.2 |
| `compiler/TypeChecker.hpp` | 29 | ❌ `TyEscape` = **类型标注**逃逸原因(`map[string]int` 标注解析失败之类) |
| `backends/NativeBackend.hpp` | 25 | ❌ C++ 字符串字面量 `escape()` + `stmtEscapes()`(控制流跳出) |
| `ast/ast.hpp` | 19 | ❌ `jsonEscape()` JSON 转义 |
| `compiler/Lexer.hpp` | 3 | ❌ `STRING_ESCAPE` 字符串字面量转义 |

```
PS> Get-ChildItem -Recurse -File -Path interpreter -Include *.hpp,*.cpp,*.h |
    Where-Object { $_.FullName -notmatch '\\build\\' } |
    Select-String -Pattern 'escape|Escape|ESCAPE' | Group-Object Filename |
    Sort-Object Count -Descending | Select-Object Count, Name
Count Name
----- ----
   78 EscapeSummary.hpp
   29 TypeChecker.hpp
   25 NativeBackend.hpp
   19 ast.hpp
   12 SemanticAnalyzer.hpp
    3 Lexer.hpp
```

**结论:逃逸分析的实现只有一个文件,`EscapeSummary.hpp`(70 850 B)。**

### §1.2 `EscapeSummary.hpp` 现在长什么样(实测它能独立驱动)

这个头文件**刻意做窄**:只依赖 `../ast/ast.hpp` + `../core/Opcode.hpp`,
不依赖 `Compiler.hpp` / `SemanticAnalyzer.hpp` / `TypeChecker.hpp`(它自己的文件头
L16-24 写明理由:「`SemanticAnalyzer.hpp` 已经 93 KB,而接入流水线是下一批的事」)。

**实测:它能独立编译并驱动。** 我用 `Lexer::analyze` + `parser::Parser::parse` +
`EscapeAnalyzer::analyze` 写了一个探针(在 `%TEMP%`,只 include 未改),3 分钟编出来:

```
PS> g++ -std=c++17 -O1 -I interpreter probe_escape.cpp -o probe_escape.exe
compile exit=0

PS> .\probe_escape.exe test\nogc_escape_return_array.eko
file=test\nogc_escape_return_array.eko parse=ok funcs=3 rounds=3 recomputes=3 trunc=0
      closures=0 recFuncs=1 params=4 escaping=3
  func build              params=2 fresh=1 capsLocals=0 rec=0 unk=0 | p0=NONE p1=RETURNS
  func sumOf              params=1 fresh=1 capsLocals=0 rec=0 unk=0 | p0=RETURNS
  func clobber            params=1 fresh=1 capsLocals=0 rec=1 unk=0 | p0=RETURNS
  uncoveredOpcodes=0
exit=0
```

(注:`build` 的 `params=2` 是因为文件中途被 B4 线改成 `build(n, base)`,见 §0.2。)

**对外接口清单(实施者要消费的就是这些):**

| 符号 | 位置 | 说明 |
|---|---|---|
| `enum class EscapeKind` | L79-86 | `NONE / STORES / RETURNS / CAPTURES / CROSSES / UNKNOWN` |
| `kindEscapes()` | L104 | **唯一逃逸判定入口**,只有 `NONE` 不算逃逸 |
| `FunctionSummary` | L120-143 | `params[]` / `returnsFreshObject` / `capturesLocals` / `recursive` / `hasUnknownConstruct` |
| `EscapeAnalyzer::analyze()` | L1300 | worklist 不动点,起点全 `UNKNOWN`(声音的上界) |
| `paramKind(fn, i)` / `find(fn)` | L1368 / L1361 | 查判定 |
| `hintParamMayHoldObject()` | L423 | 形参类型提示的注入口(B1 留空,TODO) |
| `opcodeSummary()` / `builtinSummary()` | L219 / L357 | opcode 与内建的摘要表,**已穷举** |
| `uncoveredOpcodes()` | L1375 | 覆盖自检,实测返回空 |
| `kRealOpcodeCount = 99` | L216 | 自检基准 |

**核心不变式(文件头 L26-33 自己写明,实施者必须继承):**

> 漏判逃逸 => 对象被提前释放 => **静默数据损坏**。
> 多判逃逸 => 分配多进一点 arena => 只浪费一点内存。
> 所以本文件里**每一个「不逃逸」的判定都必须有正面证据**,
> 凡是「说不清」的一律落到 `EscapeKind::UNKNOWN`,而 UNKNOWN 算逃逸。

**⚠ 一个内部不一致(小问题,但会误导人):**
L206/L216 说真实 opcode 是 **99**,而 L1380 的注释说「`OP_COUNT=206` 里只有 **92** 个是
真实 opcode」。实测:L1380 那个数字是**陈旧残留**。

```
PS> # 数 kExplicit 白名单条目
PS> ([regex]::Matches($k,'0x[0-9A-Fa-f]{2}')).Count
99
PS> .\probe_escape.exe <任意 .eko>   # uncoveredOpcodes 一栏
  uncoveredOpcodes=0
```

白名单 99 项、`uncoveredOpcodes()` 返回 0 ⇒ **99 是对的,L1380 的 92 是错的**。
实施者顺手改掉,否则将来有人按 92 去核对会以为漏了 7 个。

### §1.3 逃逸分析**没有**接进流水线的实测证据

```
# 全仓搜 include,排除自身
PS> Get-ChildItem -Recurse -File -Path . -Include *.hpp,*.cpp,*.h,*.py |
    Where-Object { $_.FullName -notmatch '\\build\\|\\\.git\\' } |
    Select-String -Pattern 'EscapeSummary'
rel          LineNumber Line
----         ---------- ----
             1349   warnings_.push_back("EscapeSummary: '" + funcs_[idx].name + "' δ… ")

# 全仓搜使用点(排除 EscapeSummary.hpp 自身)
PS> ... Select-String -Pattern 'EscapeAnalyzer|FunctionSummary|EscapeKind|escape::|paramKind'
(命中全部落在 TypeChecker.hpp 的 TyEscape,与逃逸分析无关)
```

**⇒ 没有任何文件 `#include` 它,没有任何调用点。**
`b01-escape-summary.md` §7 自己写了这件事:「**没接流水线**。摘要目前只被
`escape_summary.exe`(诊断工具)和验证脚本消费;编译器还不知道它存在。」

**且那个诊断工具的产物现在不在仓库里:**

```
PS> Test-Path build\agent-b01
False
```

`test/verify_escape_summary.py` 会 `shutil.copytree(interpreter)` 造镜像、插桩、
**自己编译一个插桩版 ekoc**,然后拿**工作区里的 `ekoc.exe`** 当对照。
在 16 线并发下(§4.5)这条路径**不可日常使用**;要复现 b01 的数据得先接受一次数分钟的
全量构建,以及对照物随时被替换的风险。

### §1.4 `GcOptions.hpp` 的 4 格优先级逻辑现在长什么样

**先纠正一处坐标系问题:** b04 方案 §4.1 写「一旦有人把 `GcOptions.hpp:205-209` 的
优先级反过来」—— 实测 `GcOptions.hpp` 只有 **211 行**,L205-209 正好是
`applyGcImportToOptions()`。**那条坐标在今天的树上仍然准确**,但只在这一处;
该文件其余引用按符号名找。

#### 文件结构(211 行,零项目依赖叶子头)

| 段 | 位置 | 内容 |
|---|---|---|
| 块大小单一来源 | L45 / L50 | `DEFAULT_ARENA_BLOCK_SIZE = 16MB`、`MIN_ARENA_BLOCK_SIZE = 64KB` |
| 策略枚举 | L52-55 | `enum class GcStrategy { MarkSweep, None }` —— **只有两个** |
| 选项结构 | L57-60 | `GcOptions{ strategy = MarkSweep, arenaBlockSize = 16MB }` |
| 策略名解析 | L83-88 | **只认 `mark-sweep` / `none`**,不前缀匹配、不折叠大小写、不「认不出当默认」 |
| 字节数解析 | L109-131 | 逐字符校验 + 自己做的溢出检查,**不用 `stoull`** |
| 全局落点 | L144-147 | `gcOptions()` 返回函数内 static —— **刻意的妥协**,文件头 L135-143 写明是为把 M1-D 的接线成本压到「1 个 include + 1 行读值」 |
| 内置包名 | L197-201 | `GC_BUILTIN_MODULE = "gc"`、`isGcBuiltinModule()` |
| **import 落点** | L205-209 | `applyGcImportToOptions()` |

#### 优先级规则的原文(L179-193,逐字)

```
// ## 优先级:程序 import **高于** `--gc`
//
//     程序 import "gc"   >   --gc=none / --gc=mark-sweep
//
// 理由:§3.2 已经否决了「import 只是声明意图」,import gc = 整个程序切 GC 模式。
// 如果命令行能悄悄把一个显式声明了 GC 的程序跑成无 GC,那么用户写下的
// `import "gc"` 就是一句** ineffective 的声明** —— 这正是本轮明令禁止的
// 「静默忽略」。宁可命令行被程序覆盖,也不能让声明不作数。
//
// 反过来(`--gc=none` 且程序**没有** import)不受影响:仍然走 none,
// 这是运维/测试需要的显式覆盖能力。
//
// 代价要说清:`--gc=none` 无法再用来把一个 import gc 的程序跑成 arena。
```

#### `applyGcImportToOptions()` 的实现(L205-209,逐字)

```cpp
// 应用 `import "gc"`。返回**策略是否发生了变化** —— 调用方需要据此重建 VM
// (VM 的 GC 在 Interpreter 构造时就定下了,晚改 gcOptions() 不会换掉它)。
inline bool applyGcImportToOptions() {
    if (gcOptions().strategy == GcStrategy::MarkSweep) return false;
    gcOptions().strategy = GcStrategy::MarkSweep;
    return true;
}
```

**这里有一个实现者必须知道的事实:优先级不是「比较」出来的,是「单向覆盖」写出来的。**
`import "gc"` 的唯一作用是把 `None` 拉回 `MarkSweep`;它**没有任何分支能把 `MarkSweep`
推到 `None`**。所以:

- 4 格矩阵的 B 格(已声明 + `--gc=none` ⇒ 实跑 GC)**不是一条优先级规则**,而是这个
  函数**只朝一个方向写**的副产品。
- 反过来要有人「顺手让命令行赢」,改法不是调换这个函数的逻辑,而是**在
  `Interpreter` 侧改成「先记命令行意图,再让 import 决定」的两阶段**。⇒
  **门禁的 B 格(§4.1)必须保留**,它防的正是这个形状的改动。
- 还有一个隐含前提写在这函数的注释里:「VM 的 GC 在 Interpreter 构造时就定下了,
  **晚改 `gcOptions()` 不会换掉它**」。⇒ 实施者若在 B2 里把后端选择往后挪,
  这条注释就不再成立,`applyGcImportToOptions` 的返回值语义也要跟着重定义。

#### 4 格的实测复现(baseline exe,cwd=ekolang)

`test/nogc_mode_oracle.eko`(B4 线已落的模式探针,自带 `.expected`):

```
---- --gc=mark-sweep ----        ---- --gc=none ----
oracle_last 10 1 10               oracle_last 10 1 10
ORACLE_OK                         ORACLE_OK
=== GC Stats ===                  === GC Stats ===
  bytes_allocated: 714936           bytes_allocated: 12240120
  bytes_freed: 11525184            bytes_freed: 0
  objects_alive: 1756               objects_alive: 30004
  collections: 11                   collections: 0
exit=0                             exit=0
```

⇒ B/C/D 三格的后端区分度实测确认。**注意:这一对数字与 `b04-test-rebuild-plan.md` §0.4
表里的 `1755 / 30003` 差 1** —— 那张表是在另一个基线/驱动上测的,
`nogc_mode_oracle.eko` 自己文件头里写的 `1756 / 30004` 与今天的实测一致。
**以用例文件头为准。**

`test/run_gc_matrix.py` 里已经把四个格子的期望值硬编码了(L142-145 写的是
`collections=5 / objects_alive=1517 / 30003`),那是**另一个探针**的数,别与上面混用。

### §1.5 `ArenaAllocator.hpp` 的块管理策略 —— 逐行审(b04 §6 V3 要求,原文「未逐行审」)

文件 **390 行**。以下全部是读码 + 自建探针实测(探针只 `#include`,不改文件)。

#### 1.5.1 数据结构与块链表

```cpp
struct alignas(alignof(std::max_align_t)) Block {
    Block* next;
    size_t capacity;   // data 可用字节数
    size_t used;       // 已交出的字节数(碰撞游标)
};
static size_t dataOffset() { return alignUp(sizeof(Block), kAlign); }
static uint8_t* dataOf(Block* b) { return reinterpret_cast<uint8_t*>(b) + dataOffset(); }
```

**刻意没有 `data` 成员**(L288-302 的注释记着为什么:初版用 `uint8_t data[1]`,
三个 `size_t` 占 24 字节而 `sizeof(Block)` 被填充到 32,于是 `dataOffset()` 返回 32 但
`blk->data` 在偏移 24 ⇒ **每一次分配都少 8 字节对齐**,实测所有指针 `mod 16 == 8`。
已改成「偏移只有一个来源」。)

- **单链表 `Block* next`,头插;`current_` 指向正在碰撞分配的块。**
- `alloc` 热路径只碰 `current_`(L197-216),O(1)。
- 容量判断写成减法 `want <= current_->capacity - off`(L201),防溢出。
- 大对象:`pickBlockSize(want) = want > block_size_ ? want : block_size_`,
  **单独开一块刚好装下它**(L322)。块大小**不做几何增长**(L24-32 写明理由:
  「要内存确定性」的可预测性 > 少几次 malloc)。
- **`last_off_` / `last_size_` 记录上一次分配**,只给 `free()` 的 LIFO 判定用。
- 哨兵 `kNoLast = SIZE_MAX` 而不是 0(L281-283:偏移 0 是每个新块的第一笔分配,
  用 0 当哨兵会让第一笔 free 误判)。

#### 1.5.2 `free()` 的形状(这是将来唯一的风险源)

```cpp
if (current_ && last_off_ != kNoLast && ptr == dataOf(current_) + last_off_ &&
    want == last_size_) {
    current_->used = last_off_;   // LIFO 回退
    ...
    last_off_ = kNoLast;          // 使重复 free 必然失配
    return;
}
free_ignored_++;                  // 其余静默忽略但计数
free_ignored_bytes_ += want;
```

- **LIFO 回退深度只有 1**(L94-112 写明):`alloc(p1); alloc(p2); free(p2); free(p1);`
  里只有第二次生效。两条出路:每作用域一个子 arena(倾向),或加记账栈。
- `alloc(0)` / `free(p,0)` 归一化成 1 字节(L198 / L220),理由写在 L118-122。
- OOM 两条路,都抛 `OutOfMemoryError`:**热路径也判** `maxHeap`(L207,注释记着这是自测
  抓到的 bug:初版只在 `allocSlow` 判,于是 `setMaxHeap` 形同虚设);系统 `bad_alloc` 捕获后转抛。

#### 1.5.3 实测:CHANGE §5 的两条契约今天成立

自建探针,64KB 块下限(逼出跨块),40000 次分配,尺寸 1..40 轮转:

```
$ g++ -std=c++17 -I interpreter probe_align2.cpp -o probe_align2.exe
$ ./probe_align2.exe
sizeof(Value)      = 16
alignof(Value)     = 8
alignof(max_align) = 16

allocations        = 40000
blockCount         = 18
reservedBytes      = 1180224
bytesAllocated     = 820000
intra-block non-monotonic = 0   <-- CHANGE §5 要求为 0
intra-block overlap       = 0   <-- CHANGE §5 要求为 0
global   non-monotonic    = 0
overlapping intervals     = 0   <-- CHANGE §5 要求为 0
GCD(low 8 bits)    = 0xF0 -> 4 bit(s) usable for tags
bytesFreed         = 0  (free 未被调用时应为 0)
freeIgnoredCount   = 0
```

**⇒ 「块内指针严格单调」与「相邻 alloc 区间不相交」两条都成立,18 个块、40 万字节、
跨 12 次块切换,零违例。**

> ⚠ **这个「0」的成立原因必须写清楚,否则会误当成永久性质:**
> `free()` 的 LIFO 回退**有能力**产生重叠(它就是为重用空间而存在的),
> 只是**今天没有任何调用路径触发它**。`b01`/`no-gc-default-feasibility.md` §3.4
> 独立实测过同样一件事:`gc.free(...)` / `gc->free(...)` / `getGC().free()`
> **全仓 0 个调用点**,`NoneGC::deallocateRaw` 有定义但没人调。
> ⇒ **一旦 B2 引入作用域释放,这个 0 就多了一个必须维护的前提,必须重测。** 见 §4 R3。

> 顺带记一个我自己踩的坑,它就是「探针也会骗人」的实例:
> 我第一版把「块内单调」写成 `b <= 前一段的终点`,于是**无对齐填充时相邻两段首尾相接**
> (`b == prev_end`)被误判成违例,报出 `intra-block non-monotonic = 2000`。
> 同时另一个计数器 `global non-monotonic = 0`(地址严格递增)与它矛盾,才暴露出来。
> **两个互相独立的计数器输出矛盾,是发现「其中一条判据写错了」的最快信号** ——
> 这条经验值得留给 B2 的探针作者。

#### 1.5.4 与 `b04` 方案 V3 的对照

V3 原文:「`nogc_alias_arena_adjacent` 能否真的撞出边界 bug | 需要 arena 空闲块复用才有
触发条件;当前 `ArenaAllocator` 的块管理策略未逐行审」。

**本节就是那份逐行审。结论:块管理策略本身是单调 bump + 头插,没有空闲块复用,
所以今天撞不出边界 bug。B2 引入作用域释放之后,V3 才重新变成一个真问题。**

### §1.6 `Value` 布局与标记位 —— §4.3 的第 3 个 bit 一点没做

`interpreter/core/Value.hpp` 全文 106 行:

```cpp
struct Value {
    ValueType type;            // NIL=0 INT=1 FLOAT=2 OBJECT=3 BOOL=4
    union {
        int64_t as_int;
        double  as_float;
        void*   as_object;     // ← 就是一个裸指针,没有低位标记
        bool    as_bool;
    };
    Value() : type(ValueType::NIL), as_int(0) {}
    static Value fromObject(void* obj) { ... }   // 没有 rawPtr()/fromRawPtr()
};
```

**实测:**

```
sizeof(Value)      = 16
alignof(Value)     = 8
alignof(max_align) = 16
arena 返回指针 GCD(low 8 bits) = 0xF0 -> 4 bit 可用
```

⇒ 与 `GC-LIBRARY-REFACTOR-SPEC.md` §4.2 的实测一致(它记的是「GCD=0x10 = 4 bit 可用,
需 2 bit,余 2 bit」;`CHANGE-DEFAULT…md` §4.3 说需 3 bit、余 1 bit)。**余量确认存在。**

**但三件配套的事一件都没有:**

| CHANGE §4.3 / SPEC §4.2 要求 | 现状(实测) |
|---|---|
| `Value` 第 3 个标记位(bit2 = 指向 GC 堆 vs 栈/arena) | ❌ **零标记位**,`as_object` 是裸 `void*` |
| 兼容层 `Value::rawPtr()` / `Value::fromRawPtr()` | ❌ **不存在** |
| `IAllocator` 契约写明「返回指针必须 16 字节对齐」 | ⚠ 契约**存在**(对齐条款在 `IAllocator.hpp`,实测分配器满足),但**没有 `static_assert` 或运行期断言**钉住 |

**为什么今天不需要、接了 B2 就必须要:** 默认走 mark-sweep、`--gc=none` 走 arena,
**两者今天从不共存**,所以 GC 永远不会扫到栈指针 ⇒ 不需要区分位。
**一旦 B2 让「不逃逸→栈」与 GC 共存**,运行时必须能回答「这个 `as_object` 是 GC 堆还是栈」
(`CHANGE…md` §4.3 原文:「如果答不出来,GC 一旦开启就会去扫栈上的野指针 ——
直接段错误或静默数据损坏」)。**这是 B2 的硬前置,不是可选项。**

### §1.7 `SemanticAnalyzer` 里唯一与无 GC 有关的检查(§3.3 第 1/4 项)

`checkNoGcLifetime()` —— 实测它**已经实现**,而且它是本轮最容易漏掉的一项
(`grep escape` 找不到它,因为消息里没有 "escape" 这个词)。

```
PS> Get-ChildItem -Recurse -File -Path interpreter,test -Include *.hpp,*.cpp,*.py,*.eko |
    Select-String -Pattern '不能把局部对象'
rel                                LineNumber Line
SemanticAnalyzer.hpp               741        addError("不能把局部对象 \"" + localName …
```

- 位置:`SemanticAnalyzer.hpp:647-751`,由 `analyze()` L594 在语句分析与类型检查之后调用。
- **它是 token 级的,不是 AST 级** —— 函数签名 `checkNoGcLifetime(const std::vector<Token>&)`,
  自己配对 `{`/`}` 扫。**它与 `EscapeSummary.hpp` 没有任何关系**(实测:它不 include 它)。
- 门控(L649):`if (gcOptions().strategy == GcStrategy::MarkSweep) return;`
  —— 只在真跑无 GC 时检查;`import "gc"` 经 `applyGcImportToOptions()` 把策略拉回
  `MarkSweep`,所以这一个条件同时表达了「无 import 且未开 GC」。
- 刻意保守(L621-632 自己列了不报的情形):只报
  `m := {}` + `x := [...]` + `m[...] = x` + `return m` 这一种最窄的写法。
  `m["k"] = f(x)` / `m["k"] = x[0]` / `m["k"].sub = x` / `new(T)` 一律不报。
- 报在**被存进去的那个局部标识符**上,消息给两种改法,与除零错误同族(`addError` 带行列)。

**实测它在工作:**

```
$ ekoc --no-cache --gc=none test\nogc_lifetime_escape.eko
错误 [13:11]: 不能把局部对象 "x"(数组)存进要返回的 map "m":当前程序没有 import "gc",
局部对象活不过它的作用域,函数返回后 "m"["..."] 里是一个已释放的指针,读取它不会报错
而是静默返回错数据。
    两种改法:(1) 顶部加 import "gc" 切回 GC;
              (2) 不把局部对象存进返回的 map(例如在外层构造、或只存标量)。
rc=1

$ ekoc --no-cache --gc=mark-sweep test\nogc_lifetime_escape.eko
{k: [1, 2, 3]}
rc=0
```

四个 `nogc_lifetime_*` 探针的完整矩阵(实测):

| 用例 | `--gc=none` | `--gc=mark-sweep` |
|---|---|---|
| `nogc_lifetime_escape` | **rc=1**(拦下) | rc=0 输出 `{k: [1, 2, 3]}` |
| `nogc_lifetime_nostore_ok` | rc=0 `3` | rc=0 `3` |
| `nogc_lifetime_param_ok` | rc=0 `7` | rc=0 `7` |
| `nogc_lifetime_scalar_ok` | rc=0 `42` | rc=0 `42` |

⇒ **「不许误报」的三条反例全部放行,正例被拦。检查 1/4 的行为是正确的。**

**但它可被绕过(实测):**

```
$ ekoc --no-cache --skip-semantic --gc=none test\nogc_lifetime_escape.eko
{k: [1, 2, 3]}
rc=0
```

⇒ 它是 lint 级护栏,不是门禁级强制。`--skip-semantic` 在门禁里若被使用,这道检查形同虚设。

---

## §2 缺口清单

对照 `CHANGE-DEFAULT-NOGC-AND-AOT.md` 的「新默认路径需要什么」逐条核。
**每条都标了「今天能不能写判据」,这是 B04 直接要的东西。**

### §2.0 一句话总览

| # | 缺口 | 严重度 | 今天有判据吗 |
|---|---|---|---|
| G1 | 分配点粒度的逃逸判定**不存在**(只有形参粒度) | **阻塞 B2 本体** | — |
| G2 | 没有 liveness/last-use ⇒ §4.4 的「循环体复用栈空间」是**另一个分析** | **阻塞 B2 本体** | — |
| G3 | `returnsFreshObject` 恒 `true`(硬编码) | 中 | — |
| G4 | 24 个对象创建点硬编码在 VM handler 里,字节码不承载放置决策 | **阻塞 B2 本体** | — |
| G5 | `Value` 零标记位(§4.3 的 bit2 未实现) | **阻塞 B2 本体**(前置) | — |
| G6 | §3.3 四项只做了 1 项,且那 1 项前提在今天是假的 | 高 | 部分 |
| G7 | 闭包不是一等公民 ⇒ §3.3 第 2 行**不可表达** | 高(**B2 修不了**) | ❌ |
| G8 | 多层 upvalue 链已坏(纯前端缺陷) | 高(**B2 修不了**) | ✅ 可写(红) |
| G9 | 诊断工具产物不在仓库,重建成本高、对照物会被并发替换 | 中 | — |
| **G10** | **栈分配对象是否计入 `objects_alive` 未定义** ⇒ 全部「放置」判据无从写起 | **阻塞 B04 判据** | — |

**G10 是本轮给 B04 的最重要的一条,下一节单独说,因为它决定了 13 例阶段 B 能不能开始写。**

### §2.1 G10:为什么「放置」判据今天无从写起(这是 B04 的真正阻塞点)

B04 方案 §2 的理由是「13 例阶段 B 用例在 B2 落地前**无法写出有意义的判据**」。
实测之后,这句话**方向对、归因错**。真正的原因是:

**今天 `--gc=none` 是全 arena,一个都不回收。** 所以「不逃逸→栈」这条路径**根本不存在**,
而一个只断言 stdout 的用例**天然测不出「这条路径没被走到」**——
因为 arena 让它本来就对。我实测了这条链的每一环:

**(a) 同样的代码,arena 下运行完全正确。** 把 §1.7 那道检查绕开(map 改成形参,
检查的 token 模式 `localMaps` 不命中),同一段「局部数组存进会被返回的 map」的代码:

```eko
func esc(n, m) {
  for i := 0; i < n; i = i + 1 {
    a := [i, i+1, i+2]
    m[i] = a
  }
  return m
}
m := {}
esc(2000, m)
print("k", len(m), "last", m[1999])
```

```
==== p1_param_bypass  --gc=none  rc=0
k 2000 last [1999, 2000, 2001]

==== p1_param_bypass  --gc=mark-sweep  rc=0
k 2000 last [1999, 2000, 2001]
```

**⇒ §1.7 那道检查的消息「局部对象活不过它的作用域」在今天是假的。**
它今天拒绝的是**能跑对的程序**;它要变成真正的检查,必须等 B2 让它的前提成立。
**这条检查实际上是 B2 的验收标准,而不是 B2 之前的障碍。**

**(b) `objects_alive` 对「逃逸/不逃逸」两种分配零区分度。** 这是唯一现成的放置 oracle,
实测:

```eko
// probe_loop:循环体内分配,循环外不引用 —— 「应该判不逃逸」的形状
func churn(n) {
  t := 0
  for i := 0; i < n; i = i + 1 {
    a := [i, i+1, i+2]
    t = t + a[0]
  }
  return t
}
print("t", churn(5000))
```

```
######## probe_loop  --gc=none ########        ######## probe_loop  --gc=mark-sweep ########
t 12497500                                     t 12497500
=== GC Stats ===                                === GC Stats ===
  bytes_allocated: 920000                         bytes_allocated: 920000
  bytes_freed: 0                                  bytes_freed: 0
  objects_alive: 5001                             objects_alive: 5001     ← 逐字节相同
  collections: 0                                  collections: 0
```

**5000 次「不逃逸」的数组分配,在两种后端下 `objects_alive` 都是 5001。**
这是必然的:今天没有栈分配路径,两种分配都进同一个后端、都 `registerObject`。

**(c) 但这个探针在 B2 落地后会立刻变得有区分度 —— 只要 B2 回答一个问题:**

> **栈分配的对象,算不算 `objects_alive`?**

机制已核实:`objects_alive` 由 `object_count_` 驱动,而 `object_count_` 只在
`NoneGC::registerObject()` 里 `++`(`NoneGC.hpp` L254-258),它只被
`ObjectFactory::registerOnce()`(`ObjectFactory.hpp` L81-92,经 L122/145/164)
的 3 个带 GC 的 `create` 调用。
**⇒ 栈分配的对象不走 `registerObject` ⇒ `objects_alive` 必然不含它。**

**所以 §2(b) 那个「5001 == 5001」在 B2 落地后会变成一个非常锐利的判据:**

| 程序 | 今天 | B2 落地后(若栈对象不计数) |
|---|---|---|
| `probe_loop`(循环体内分配,不逃逸) | `objects_alive=5001` | **塌到接近 0** |
| `probe_esc`(存进返回的 map,必逃逸) | `objects_alive≈5003` | **保持 ≈5003** |

**⇒ G10 就是 B04 全部 13 例阶段 B 的「放置」判据的形状。B2 必须先把这个语义定下来
(栈对象不 register ⇒ 不计入 `objects_alive`),否则门禁无从断言。**

**⇒ 由此得到本轮给 B04 最重要的一条结论:**

> **「等 B2 才能写阶段 B 用例」这个说法要拆成两半。**
> - **stdout 正确性断言:今天就能写,而且今天就该写。** 它们是 B2 落地的**回归网**,
>   不是阻塞物。写它们不需要 B2;恰恰相反,**B2 落地后需要它们来证明「没有搞坏」。
> - **放置断言:确实要等**,等 G1/G4/G5 + G10。
>
> 而**只写 stdout 断言的阶段 B 用例,即使全部写完、B2 也永远不落地,它们也会全绿。**
> 这是比「写不出来」更坏的情况 —— 它制造一道假防线。
> ⇒ **B04 应该现在就写 stdout 断言 + 一个显式的 known-missing 放置断言**,
> 让它随 B2 落地从红变绿。这比「等」有用得多。

### §2.2 G1:摘要的粒度与需求不匹配(核心缺口)

| | `EscapeSummary` 回答的 | B2 需要回答的 |
|---|---|---|
| 粒度 | **形参**:函数 f 的第 i 个形参 | **分配点**:AST 里第 k 个产生对象的表达式 |
| 例子 | `identity(p){return p}` ⇒ `p = RETURNS` | `[1,2,3]` 这个 ListExpr 判不判逃逸 |
| 用途 | 跨函数传播污点 | 决定这个对象的内存放哪 |

**B1 自己在 §7 写明了这一点:**「没做「按摘要决定栈/arena」的分配规则 —— §4.4 要求先有摘要,
**规则是下一步**。」

⇒ **B2 的第一个算法动作是把摘要消费成分配点表**,而不是扩展摘要。
消费规则(基于 §1.2 已有的 opcode 表)是现成的:
`opcodeSummary()` 里 14 个 `retainsOperand=true` 的 opcode 就是「沉降点」,
与 `EscapeKind` 的 `STORES/RETURNS/CAPTURES/CROSSES` 一一对应。

### §2.3 G2:§4.4 的「循环体内分配复用同一块栈空间」是**另一个分析**

`CHANGE…md` §4.4 判定表最后一行:

> | 循环体内分配,循环外不引用 | **不逃逸**(可复用同一块栈空间) |

**这句话有两层,第二层 B1 没有:**

1. 「不逃逸」= 指针不流出作用域 ⇒ **摘要能判**(形参粒度)。
2. 「可复用同一块栈空间」= **需要知道最后一次使用在哪** ⇒ **需要 liveness,摘要给不出。**

实测确认摘要里**没有 liveness 概念** —— 全文搜 `live` / `liveness` / `lastUse` / `栈槽` /
`reuse` / `复用`,只有两处命中,且都不是:

```
PS> Select-String -Path interpreter\compiler\EscapeSummary.hpp `
      -Pattern 'live|liveness|lastUse|栈槽|reuse|复用|作用域'
LineNumber Line
         9 // 逃逸分析的核心判定是「这个对象会不会活过它被分配的那个作用域」。
        55 // (实测:`error: 'uint8_t' was not declared in this scope`)。
```

⇒ **`nogc_scope_loop_reuse` 这一例(方案维度 2)卡的是 liveness,不是逃逸分析。**
即使 B2 的逃逸分析全部落地,只要没有 liveness,「复用同一块栈空间」这条优化就做不了
(只能「每轮分配新栈槽、栈帧按最大占用预留」——内存浪费,但**不会错**)。
**⇒ 这条要向 B04 交底:那一例的判据是「正确性」而不是「复用」,复用是性能/内存指标,
自动化判据要重新设计(见 §3.4)。**

### §2.4 G4:放置决策没有落地的通道(施工上最硬的一块)

**实测:24 个对象创建点硬编码在 VM handler 里。**

```
PS> Select-String -Path interpreter\vm\VMOptimized.hpp -Pattern 'Object::create\('
LineNumber Line
      905  StringObject* result = StringObject::create((sa + sb).c_str(), gc_.get());
     1003  StringObject* result = StringObject::create((sa + sb).c_str(), gc_.get());
     1526  MapObject* obj = MapObject::create(16, gc_.get());
     1575  ArrayObject* obj = ArrayObject::create(
     1629  StringObject::create(str->chars + idx, static_cast<uint32_t>(n), gc_.get()));
     1688  ArrayObject* grown = ArrayObject::create(u + 1, gc_.get());
     1754  StringObject* obj = StringObject::create(line.c_str(), gc_.get());
     1767  StringObject* obj = StringObject::create((sa + sb).c_str(), gc_.get());
     1854  MapObject* obj = MapObject::create(4, gc_.get());
     2072  ChannelObject* chan = ChannelObject::create(static_cast<size_t>(size));
     2227  ArrayObject* arr = ArrayObject::create(static_cast<uint32_t>(vals.size()), gc_.get());
     2271  MapObject* obj = MapObject::create(16, gc_.get());
     2352  ArrayObject* newArr = ArrayObject::create(arr->length + 1, gc_.get());
     2363  ArrayObject* newArr = ArrayObject::create(1, gc_.get());
     2378  ArrayObject* arr = ArrayObject::create(static_cast<uint32_t>(cap), gc_.get());
     2409  ArrayObject* newArr = ArrayObject::create(static_cast<uint32_t>(newLen), gc_.get());
     2438  StringObject::create(s->chars + low, ...
     2475  StringObject* obj = StringObject::create(s.c_str(), gc_.get());
     2489  StringObject* obj = StringObject::create(s.c_str(), gc_.get());
     2552  StringObject* chObj = StringObject::create(ch.c_str(), gc_.get());
     2618  StringObject* keyObj = StringObject::create(e->key, gc_.get());
     2680  FunctionObject* funcObj = FunctionObject::create("<closure>", fn.arity);
     2689  ClosureObject* clo = ClosureObject::create(funcObj, cells, uvCount);
     2897  registers[dst] = eko::objectToValue(eko::TaskObject::create(task));
```

**三个必须知道的结构事实:**

1. **没有 `OP_MAKE_MAP`。** map 字面量不在编译期产生 opcode,而是在运行时由
   `op_new_object`(L1526)/ `op_make_type`(L1854)/ `op_struct_new`(L2271)
   里的硬编码 `MapObject::create(16|4, gc)` 造出来。
   ⇒ **map 的分配点在字节码里根本不存在**,B2 想对它判逃逸,必须新增 opcode 或旁表。
2. **字符串是最 sneaky 的一类。** 至少 12 处 `StringObject::create`,其中
   `905/1003/1767` 是 `+` 拼接的临时结果、`1754` 是 `readline`、
   `2438/2475/2489` 是切片、`2552/2618` 是 map 键。
   **⇒ 「字符串拼接产生的不逃逸对象」是逃逸分析收益最大的一处,也是最容易被漏判的一处。**
   `no-gc-default-feasibility.md` §3.4 的实测数据支持这一点:
   `probe_speed_str.eko` 无 GC 下 145,000,000 字节 vs GC 下 303,688 字节(**477 倍**)。
3. **`FunctionObject::create` / `ClosureObject::create` / `new Upvalue` 走裸 `new`**,
   既不进 GC 也不进 arena ⇒ **今天不存在「捕获物被释放」这个失败模式**,它只泄漏。
   B2 若引入栈分配,这三处是**新的决策点**(闭包捕获物要不要栈分配?)

**⇒ G4 的施工含义:B2 必须先决定「决策怎么传进 opcode」。** 三条候选:

| 方案 | 代价 | 风险 |
|---|---|---|
| 新增一个 `OP_ALLOC_KIND` 前导 opcode | 要改 dispatch 表(影响 native 后端对齐) | 中 |
| 扩展现有 opcode 的操作数(加 1 个 escapes 位) | 要改全部 24 个 handler 的读参数逻辑 | 中,但**决策与分配同点、不会漏** |
| 旁表(编译期算好的 `(funcIdx, pc) -> escapes`) | 改动最小 | **漏一处就静默错**,必须有全覆盖断言 |

⇒ **本单倾向「扩展操作数 + 一份创建点清单双保险」**,理由见 §4 R4。

### §2.5 G6 续:§3.3 四项的逐项实测状态

`CHANGE…md` §3.3 的表格是「默认模式下,使用只有 GC 才能正确工作的写法,必须编译期报错」。

| # | 写法 | §3.3 要求的处置 | 实测现状 | 归谁 |
|---|---|---|---|---|
| 1 | 把局部对象存进返回的 map | **编译期报错** | ✅ **已实现**(`checkNoGcLifetime`,§1.7)。但 token 级、**前提今天是假的**、可被 `--skip-semantic` 绕过 | 已有,待 B2 让前提成立 |
| 2 | 闭包捕获局部变量且**闭包逃逸** | 逃逸分析判定后决定 | ❌ **零实现,且本语言不可表达**(见 §2.6) | 编译器前端线 |
| 3 | goroutine 捕获创建者作用域的对象 | **必须逃逸 → arena** | ❌ **零实现**(实测 `go worker(a)` 两模式都 rc=0 且输出正确) | B2(判定)+ VM 线 |
| 4 | `defer` 引用即将销毁的局部对象 | **必须逃逸 → arena** | ❌ **零实现**(实测 `defer show(a)` 两模式都 rc=0、输出一致) | B2(判定) |

**第 3、4 行的实测(都是「今天就对」的程序):**

```
==== p3_goroutine  --gc=none  rc=0          ----  a := [1,2,3]; go worker(a); print("launched")
launched                                       ----  func worker(a){ print("worker", a[0]) }
worker 1
==== p3_goroutine  --gc=mark-sweep  rc=0     （输出相同）

==== d1_defer_local_arr  --gc=none  rc=0     ----  func show(v){ print("deferred", v[0]) }
body                                            ----  func run(){ a := [4,5,6]; defer show(a); print("body") }
deferred 4                                      ----  run()
==== d1_defer_local_arr  --gc=mark-sweep  rc=0 （输出相同）
```

**⇒ 第 3、4 行的判据今天就能写,而且今天是绿的。** 这两例的价值在 B2 落地之后:
一旦「不逃逸→栈」生效,`go worker(a)` 与 `defer show(a)` 里的 `a` **必须**仍然正确
——漏判就会悬垂。**所以这两例现在就该写成回归网,而不是「等 B2」。**

**第 1 行那个「前提是假的」必须让实施者知道**,否则会做出错误决定:有人看到
「`--gc=none` 拒掉一个能跑对的程序」会去**放宽**它(把检查关掉,或加白名单)。
**正确的处置相反:保留它,并让它成为 B2 的验收标准** —— B2 落地后,那个被拒的程序
**真的**会读到悬垂指针,检查就变成真的了。

### §2.6 G7/G8:两处与 B2 无关、但会直接毁掉阶段 B 用例的语言缺陷

这两条我独立实测过(结论与 `doc/b04-d3b-stageB-criteria.md` 一致 —— 那是另一条线的
产物,方向相同的独立复现)。

#### G7:闭包不是一等公民 ⇒ §3.3 第 2 行**在本语言不可表达**

实测三条逃逸路线全部失败:

| 形状 | 实测 |
|---|---|
| `g := inner`(存进变量) | ❌ `错误 [7:3]: 未定义的函数 'g'` rc=1 |
| `return inner` + 外部 `h := run(); h()` | ❌ `错误 [9:1]: 未定义的函数 'h'` rc=1 |
| `callIt(inner)`(当实参传) | ❌ `错误 [2:3]: 未定义的函数 'f'` rc=1 |
| `var f = func(){...}` 匿名函数字面量 | ❌ 语法错(`test_escape_summary.eko` L134-136 已记录) |
| 在创建者体内直接 `inner()` 调用 | ✅ 唯一可行的形状 |

**⇒ 闭包只能被创建者在自己的函数体内按名字直接调用。**
B04 的 `nogc_escape_closure_capture` 要求「闭包创建、闭包返回后调用」——
**这个形状在 ekolang 里不存在,B2 落地也变不出来**(它是编译器前端的事)。
**⇒ 该例应当移交编译器前端线,不要挂在 B2 的阻塞链上。**

#### G8:多层 upvalue 链**今天就是坏的**(纯前端缺陷,与内存后端无关)

```eko
func run() {
  x := [1, 2, 3]
  func mid() {
    print("mid sees", x[0], x[1], x[2])
    func deep() {
      print("deep sees", x[0], x[1], x[2])
    }
    deep()
  }
  mid()
}
run()
```

```
==== n1_twolevel  --gc=none  rc=0            ==== n2_onelevel  --gc=none  rc=0
mid sees 1 2 3                                 mid sees 1 2 3
deep sees nil nil nil        ← ❌ 错           （一层：正确）
==== n1_twolevel  --gc=mark-sweep  rc=0
mid sees 1 2 3
deep sees nil nil nil        ← 两后端逐字节相同
```

- **一层正确、两层错误**;两种内存后端输��**完全相同** ⇒ 纯编译器缺陷。
- 对照:一层闭包的**写回共享单元**是好的(`mid` 改 `x[0]=99`,外层读到 `after 99`)。
- 根因(另一条线已定位,`b04-d3b` §1.3):`Compiler.hpp` 的 `addUpvalue` 只有 2 个调用点
  且都传 `isLocal=true`,`isLocal=false` 是死代码 ⇒ 没有「从父函数的 upvalue 再取一层」这条链。

**⇒ 对 B2 的影响:这一格今天就能写判据(而且今天是红的),但它测的是前端捕获解析,
不是逃逸分析。B2 修不了它。建议按 `b04-d3b` §5.2 的建议:先修前端再写用例,
否则会把一个 bug 固化进 golden。**

### §2.7 G9 的一句话

`build/agent-b01/` 不存在,`verify_escape_summary.py` 要自己造镜像 + 编译插桩版 ekoc
(数分钟),且对照物是**工作区里会被并发替换的 `interpreter/ekoc.exe`**。
⇒ **B2 的验收不该依赖它。** 建议 B2 自带一个更轻的验证器(见 §3.2 Step 2 的判据),
或者沿用 B1 的方法论但把对照物也固定成副本。

---

## §3 施工顺序建议

### §3.0 依赖图

```
Step 0  oracle 语义(栈对象算不算 objects_alive)   ← 无依赖,一句话决策,当天可完
   │
   ├─────────────────────────────┐
   ▼                             ▼
Step 1  Arena 不变式钉成常驻断言    Step 2  决策传递通道(24 个创建点怎么拿到 escapes 位)
   │                             │        ← 硬依赖 Step 0 的语义
   │                             ▼
   │                        Step 3  EscapeSummary 接线:算分配点表
   │                             │
   │                             ▼
   │                        Step 4  Value bit2 + 16 字节对齐契约钉住
   │                             │
   │                             ▼
   └──────────────────────► Step 5  §3.3 剩余 3 项 + checkNoGcLifetime 从 token 升到 AST
                                 │
                                 ▼
                            Step 6  栈分配本体
```

**B04 需要的是 Step 0 + Step 2 + Step 3** —— 见 §3.3。

### §3.1 逐步:做什么 + 可验证判据

判据都写成「能落成一个 `.eko` 或一个 selftest 断言」的形状,这是 B04 方案的要求。

#### Step 0:定义 oracle 语义(**无依赖,一句话,当天可完**)

**做什么:** 在 `Value.hpp` / `IGC.hpp` 的设计说明里写死一条:
「栈分配的对象不调 `registerObject`,因此**不计入** `objects_alive`;`objects_alive`
只统计 GC 堆与 arena 上的对象」。

**为什么它排第一:** §2.1(b) 实测 `objects_alive` 对逃逸/不逃逸零区分度。
**Step 0 不定,Step 2/3 做完也不知道该断言什么数。** 它是 B04 全部 13 例「放置」判据的
分母。

**判据(可自动化):**
- `test/nogc_mode_oracle.eko` 之类的探针能区分后端(已实测成立:`collections` 11 vs 0)。
- 新增一条:一个**已知不逃逸**的分配程序,`objects_alive` 在 B2 落地后必须塌到 K;
  在 B2 落地前实测是 N。**把 N 写进用例注释,把 K 留空并标注「待 B2 定义」。**

#### Step 1:把 arena 不变式钉成常驻断言(**无依赖,但有一个前置条件**)

**做什么:** 把 §1.5.3 那份探针变成正式断言。**优先扩 `test/arena_selftest.cpp`
(已存在,36 162 B),不要新建第二个 arena selftest** —— `gc-runtime-option.md` §4
自己写过「`test/arena_selftest.cpp` 为什么是正式文件而不是临时产物」。

**断言清单(全部实测通过,实施者照抄即可):**
```
sizeof(Value)==16  alignof(Value)==8  alignof(max_align_t)==16
arena 返回指针 GCD(low 8 bits) == 0xF0          -> 4 bit 可用
块内指针严格单调（起点递增）                      -> 违例 0
相邻 alloc 区间不相交（b >= prev_end）            -> 违例 0
alloc(0) 返回非空且唯一、free(p,0) 配对回收
连续三次 free 只回收最后一次（钉住深度 1 这个真实限制）
跨块后可回退
```

**⚠ 前置条件,必须写进 PR 描述:** 这份断言今天全绿,是因为 **`free()` 全仓零调用点**
(§1.5.3)。**它绿的原因是「没人踩」,不是「踩不到」。**
⇒ **Step 1 的 PR 里必须写明这一点,并在 §6.3 的 `free()` 被接上之后重跑一次。**
`gc-runtime-option.md` §12.1 有个很好的先例:那个断言的失败原因不是 bug 而是深度 1 限制,
他们**没有删掉它,而是把它改写成钉住真实限制**,将来改成任意深度时它会失败并提醒更新文档。
**照这个做法。**

#### Step 2:决策传递通道(**硬依赖 Step 0**)

**做什么:** 让每个分配点在运行时能拿到「这个对象逃不逃」的判定。
候选方案与代价见 §2.4 表。倾向:扩展 opcode 操作数 + 创建点清单双保险。

**判据(可自动化,与 VM 解耦):**
- 一个不依赖 VM 的 selftest:给定一个 `.eko` 的 AST,**打印每个分配点的 escapes 值**,
  与一张手写的期望表比对。
- **全覆盖断言:分配点表必须覆盖 AST 里每一个产生对象的表达式**,漏一个就 FAIL。
  这一条是 Step 2 的核心价值 —— G4 的 24 个硬编码创建点意味着「漏一处就静默错」。
- 具体到已知陷阱,期望表至少要包含:
  `+` 字符串拼接的临时结果(§2.4(2):12 处 `StringObject::create`)、map 字面量
  (运行时 `op_new_object`/`op_make_type`/`op_struct_new` 三处)、切片、`append` 的扩容对象
  (`VMOptimized.hpp:1688` / `2352` / `2363` / `2409` 这四处 `grown`/`newArr`)。

> **`append` 扩容那一处要单独想清楚。** 旧数组被新数组替换、别名还指着旧的
> (CHANGE §5 的别名可见性问题)。若新数组判成栈分配而旧的在 arena,两者寿命不同但语义相同;
> 若都判栈,旧槽在函数返回后失效 —— 而 `q = p; p[3] = 4` 之后 `q` 仍指向 `p`。
> **⇒ 这一处不是「判不判逃逸」的问题,是「对象不搬家」这个前提与栈分配的相容性问题。
> 建议 Step 2 把它列为必须先想清楚的第一项,或直接规定「发生扩容的对象一律 arena」。**

#### Step 3:把 `EscapeSummary` 接线(**硬依赖 Step 2**)

**做什么:** 在编译流水线里跑 `EscapeAnalyzer`,把结果消费成 Step 2 那张分配点表。

**注意两条实测过的约束:**
1. **它刻意不依赖 `SemanticAnalyzer` / `TypeChecker`**(文件头 L16-24)。
   而 `SemanticAnalyzer.hpp` 已经 94 320 B、`Compiler.hpp` 179 012 B。
   ⇒ **接线时要决定谁 include 谁**,否则会拉出一个新的循环依赖。
   建议放 `Compiler.hpp`(它已经是唯一发 opcode 的地方,且它必然能拿到 `ast::Program`)。
2. **`hintParamMayHoldObject()` 是个空注入口**(L420-425),B1 留给「接上 TypeChecker 的那一批」。
   接不接?接了能显著减少假阳性(b01 实测 32 个假阳性),但会引入对 TypeChecker 的依赖。
   **建议 Step 3 先不接**,把假阳性当作已知噪声记在文档里;接它是独立的一步。

**判据:**
- `test/test_escape_summary.eko` 的 11 条已知答案**保持不变**。
- `uncoveredOpcodes()` 仍为空(实测 `uncoveredOpcodes=0`)。
- 新增:分配点表对**全仓所有 `.eko`** 求值不崩、不超时、`trunc == 0`。
  (b01 的等价数据:118 个用例,重算 309 次,`trunc` 全 0。)
- 新增:分配点表的条目数 == AST 里产生对象的表达式总数(全覆盖)。

#### Step 4:`Value` bit2 + 对齐契约(**硬依赖 Step 3**)

**做什么:** 实现 §1.6 表格里那三件缺的事。

**判据:**
- `Value` 上加 `static_assert(sizeof(Value) == 16)`(余量只有 1 bit,涨到 24 就是 +50% 内存)。
- arena 指针 GCD 断言 == 0xF0(Step 1 已有,这里复用)。
- **专项用例:GC 模式下故意让 GC 扫到一个栈指针,断言是明确报错而不是段错误。**
  **这条现在写不了**(今天 GC 与 arena 从不共存),但它是 Step 4 的**唯一**有意义的验收 ——
  没有它,「bit2 生效了」只能靠读码确认。

#### Step 5:补齐 §3.3 剩余 3 项 + 把 `checkNoGcLifetime` 升到 AST 级(**硬依赖 Step 4**)

**做什么:**
- `checkNoGcLifetime` 从 token 级改成 AST 级。**理由:实测它现在只报最窄的一种写法**
  (§1.7),而「漏报」与「静默损坏」是同义的。
- 补第 3 行(goroutine 实参 ⇒ 无条件 escapes)与第 4 行(defer 引用 ⇒ 无条件 escapes)。
- **第 2 行(闭包逃逸)不要在 B2 里做** —— §2.6 实测它不可表达,做了也测不到。

**判据(每项两条:必须拦 + 必须放行):**
- 必须拦的 `.eko` 走 stderr/rc,必须放行的走 stdout 与 golden 一致。
- ⚠ **那 4 个现成的 `nogc_lifetime_*` 就是第 1 行的现成探针,但它们 4 个都没有 `.expected`。**
  补 golden 时**必须手写**(硬约束 6 禁止用 `gen_expected`/`mkexpected` 生成),
  而且 `nogc_lifetime_escape` 的输出**在两种后端下不同**(rc=1 vs rc=0 输出数据),
  所以它**不能**进 `run_all_expected.py` 那种「stdout == golden」的门禁 ——
  需要一个能断言 rc + stderr 的运行器形态(`verify_errmsg.py` 是现成参照)。

### §3.2 关于「怎么保证 B2 本身是对的」

B04 方案 §4.3 的四道防线是防「用改 golden 让测试变绿」的,**防不了逃逸分析本身错**。
逃逸分析错的形态是**静默数据损坏** —— 测试可能测不出来。这是 B2 独有的问题,单列。

**实测过的、可直接复用的三样:**

1. **差分(抓「漏判」方向)。** 同一用例双模式跑,stdout 逐字节相同。
   漏判逃逸 ⇒ 悬垂指针 ⇒ 双模式 stdout 会不同 ⇒ 报警。
   工具已具备:`test/run_gc_matrix.py`(实测存在,含 `strip_stats` /
   `parse_mode_assertion` / `is_unordered` / `lexical_preflight` / `corpus_manifest`)。
   **⚠ 它的第 4 格判据用的是硬编码数字**(L142-145 的 `collections=5 / objects_alive=1517`),
   那是另一个探针的值(§1.4 已说明),**实施者若换探针必须同步改**,否则门禁会假绿/假红。

2. **放置 oracle(抓「全判逃逸」方向 —— 差分抓不到它)。**
   一个「全部判逃逸」的实现,stdout 照样全对 ⇒ **差分对这种假实现完全无感**。
   唯一能抓它的是 §2.1(b) 的 `objects_alive` 塌陷。
   ⇒ **这是 Step 0 存在的全部理由。**

3. **阳性对照(抓「探针恒假」)。** B1 踩过两次这个坑,都写进了
   `b01-escape-summary.md`:
   - 「拿寄存器判实参,没有信息量」—— 判据恒假,`argOut` 全是 0;
   - 「挂在死代码上」—— `EkoTask::leaveFrame` 全文零调用点,探针从没被调用,
     `survived` 全 0 看起来像「测不出任何逃逸」。
   **B1 的处置值得照抄:判据不触发就直接 FAIL,不许拿那些 0 当证据。**
   ⇒ 具体到 B2:**一个「应该塌到 K 的程序」如果 `objects_alive` 没塌,
   不能解释成「B2 还没生效」就放过 —— 那正是恒假探针的样子。**

4. **我自己踩的一个探针 bug,留作反面教材**(§1.5.3):
   探针第一版输出 `intra-block non-monotonic = 2000`,与另一个计数器的 `0` 矛盾。
   **两个独立计数器矛盾 = 至少一条判据写错了。** B2 的探针也应该刻意做两份独立算法
   (比如「区间排序查重叠」与「逐段比较」)互相对照。

### §3.3 最小可交付:让 13 例阶段 B 能开始写的最小集合

**答案:Step 0 + Step 2 + Step 3。**

- Step 0 给出「放置」判据的分母(栈对象不计 `objects_alive`)。
- Step 2 给出分配点表 + 全覆盖断言。
- Step 3 给出那张表的计算。
- Step 4/5/6(bit2、§3.3 剩余项、栈分配本体)**都不阻塞 B04 写用例** ——
  Step 4/6 是 B2 自己要过的验收,Step 5 是 B2 的副产品。

**但按本轮实测,更准确的表述是:13 例阶段 B 里,真正被 Step 0/2/3 解锁的是
「放置判据」这一类;其余的阻塞在别处(见 §3.4)。**

### §3.4 13 例阶段 B 的阻塞归属(按判据性质分类,不是逐例)

B04 方案 §2 的汇总表:阶段 A 可写 26 例、阶段 B 13 例(维度 2 的 3 + 维度 3 的 7 +
维度 4 的 2 + 维度 6 的 1)。**本轮实测后,建议按「判据需要什么」重新分类:**

| 判据性质 | 需要什么 | 今天能不能写 | B2 解锁吗 |
|---|---|---|---|
| **stdout 正确性**(两模式逐字节相同) | 什么都不需要 | ✅ **能,而且今天就该写** | ❌ B2 不解锁;**B2 落地后需要它** |
| **放置正确性**(`objects_alive` 塌到 K) | Step 0 + 2 + 3 | ❌ | ✅ **B2 解锁的就是这一类** |
| **编译期报错**(§3.3 剩余 3 项) | Step 5 | ❌ | ✅ B2 解锁(第 3/4 行) |
| **被非 B2 缺陷挡住** | 别的线先修 | 见下 | ❌ **B2 修不了** |

**「被非 B2 缺陷挡住」的具体清单(本轮实测):**

| 阻塞 | 影响的阶段 B 用例 | 归谁 | 依据 |
|---|---|---|---|
| 闭包不是一等公民 | 维度 3 的 `closure_capture` | 编译器前端线 | §2.6 G7,三条逃逸路线实测全挂 |
| 多层 upvalue 链已坏 | 维度 3 的 `closure_nested` | 编译器前端线 | §2.6 G8,实测 `deep sees nil nil nil` |
| **缺 liveness** | 维度 2 的 `loop_reuse`(若判据写「复用」) | B2 之外 | §2.3 G2,摘要无 liveness 概念 |

**⇒ 给 B04 的一句交底:** 13 例里,维度 3 的 2 例闭包用例**与 B2 无关**,
建议立刻移交并从 B2 的阻塞链上摘掉 —— 否则 B2 落地之后它们仍然写不出来,
而阻塞链会一直显示「未完成」。

### §3.5 与其它线的冲突面

| 文件 | 冲突线 | 本单的处置 |
|---|---|---|
| `interpreter/compiler/EscapeSummary.hpp` | B1 线(实测 `git status` 显示 `test/verify_escape_summary.py` 处于 **modified**,B1 线仍在动) | **B2 实施者需与 B1 线约窗口**;本单未改 |
| `interpreter/vm/VMOptimized.hpp` | M1-B / VM 线 | 24 个创建点全在这里;改 opcode 操作数必须独占窗口 |
| `interpreter/core/Value.hpp` | 独占(很小) | `sizeof` 断言一改全仓库都要重编 |
| `interpreter/compiler/SemanticAnalyzer.hpp`(94 KB) | 多线 | Step 5 才碰 |
| `interpreter/ekoc.exe` | 并发替换 | **一律用 `build/baseline/` 的固定副本,并把三个 DLL 一起复制**(§0.4) |

---

## §4 风险

### R1 V4:方案 §6 点名的那条待修 bug,**在今天的树上已经不存在**

b04 方案 §6 原文:

> | **V4** | 16 字节对齐在 arena 下是否处处满足 | §4.3 记的 M1-B 线待修 bug(`ArenaAllocator.hpp:189` 指针比较缺 cast)未修 | M1-B 线 |

**实测这条应当关闭,不是「等修」:**

1. **`ArenaAllocator.hpp` 现在是 390 行,第 189 行是析构函数循环体里的 `b = next;`** ——
   不是指针比较。
   ```
   183:    ~ArenaAllocator() override {
   ...
   188:            ::operator delete(b);
   189:            b = next;
   ```
2. **全文件唯一的指针比较是 `free()` 里那一句**(L245):
   ```cpp
   ptr == dataOf(current_) + last_off_
   ```
   `ptr` 是 `void*`,`dataOf()` 返回 `uint8_t*`。C++ 里 `uint8_t*` **隐式转换到 `void*` 是
   标准允许的**,这个比较**不需要 cast**。加 cast 反而会让代码偏离它自己 L226-233 写下的
   那三条理由(把契约变成显式相等判定 / 让重复 free 天然不可能 / `last_off_` 是不可变历史)。
3. **对齐本身实测已满足**(§1.5.3):GCD(low 8 bits) = **0xF0 = 4 bit 可用**,
   跨 18 个块 40 万字节,零违例。

**⇒ 建议动作:**
- 把 V4 改成「**已实测通过**」,附本节的探针数据。
- 顺带修 `EscapeSummary.hpp:1380` 的陈旧注释(「只有 92 个是真实 opcode」,
  实测白名单 99 项、`uncoveredOpcodes()` 返回 0 ⇒ **99 是对的**,§1.2)。
- ⚠ **本单不改任何 `interpreter/**` 文件**,这两处只登记为待实施者处理。

### R2 静默数据损坏 ⇒ 测试可能测不出来(B2 的根本风险)

**这是本任务要求里最重要的一条,单列回答「你怎么保证 B2 本身是对的」。**

失败模式是**单向**的:逃逸判定**漏判** ⇒ 栈内存被后续帧覆盖 ⇒ 读出别人的中间值 ⇒
**不崩、不报错、退出码 0**。三个层次使它难测:

| 难测的原因 | 对策(§3.2 已给) |
|---|---|
| arena 让「全判逃逸」的实现也能 stdout 全对 ⇒ 差分对假实现无感 | **放置 oracle**:`objects_alive` 必须塌(Step 0 定义) |
| 探针可能恒假而不报错(B1 两次踩坑:`leaveFrame` 死代码、寄存器判实参) | **阳性对照**:判据不触发直接 FAIL,不许拿 0 当证据 |
| 「漏判」要跑到特定形状才触发,随机用例碰不到 | **定向用例**:每个 `retainsOperand=true` 的 opcode 一条 |

**但有一条是 B04 方案完全没提到的、本轮新增的风险:**

> **B2 引入栈分配会新造一条 GC 风险,而现有 76 个用例一个都不会触发它。**
> 默认路径下 GC 是开着的(`import "gc"`),若某个 `Value` 指向栈内存而 GC 去标记它,
> GC 会顺着野指针扫 —— 直接段错误或静默损坏。
> 今天 GC 与 arena 从不共存(默认 mark-sweep / `--gc=none` arena,二选一),
> 所以**现有全部用例都是绿的,不是因为安全,是因为这条路径不存在。**
> ⇒ **Step 4 必须有一条专项用例:GC 模式下故意让 GC 扫到栈指针,断言是明确报错
> 而不是崩溃。** §1.6 实测 `Value` 现在零标记位,`rawPtr()`/`fromRawPtr()` 也不存在 ——
> **这条用例今天写不出来,它就是 Step 4 的验收标准。**

### R3 `free()` 零调用点是一颗定时炸弹

§1.5.3 实测的两条不变式(块内单调、区间不相交)今天全绿,**但绿的原因是
`ArenaAllocator::free()` 全仓 0 个调用点**,而不是「实现保证不重叠」。
`free()` 的 LIFO 回退**有能力**产生重叠(它就是为重用空间而存在的),
只是没人调它。

**B2 落地会让它变成真的风险:** §4.4 要求「循环体内分配,循环外不引用 → 复用同一块栈空间」,
而复用要么靠 `free()`,要么靠子 arena。
**一旦 `free()` 被接上:**
- LIFO 深度 1 的限制立刻变成 bug(`alloc(p1); alloc(p2); free(p2); free(p1);` 只有第二次生效);
- §6.3 的 `defer release(r)` 只在**单层**作用域成立,嵌套作用域内层先析构就不够用。

⇒ **Step 1 的不变式断言必须在 `free()` 接上之后重跑**,并在测试里显式构造深度 2 的
free 序列(不是删掉那条断言,是像 `gc-runtime-option.md` §12.1 那样**把它改写成钉住
真实限制**)。

### R4 24 个硬编码创建点:漏一个就是静默错

§2.4 实测 VMOptimized.hpp 里有 24 处 `Object::create(...)`,**全部硬编码在 handler 里**,
字节码不承载放置决策。**漏掉任何一处 = 那一类对象永远走错误的放置策略**:
- 漏成「永远 arena」⇒ 安全,但优化全废,而且**没有任何报错**;
- 漏成「永远栈」⇒ **不安全**,且静默。

⇒ **B2 交付时必须附一份完整枚举清单**(就是 §2.4 那份 `grep` 输出),
并让 selftest 断言**清单条数不增不减**:新增创建点必须同时更新清单,
否则 review 时看不见这个洞。这是唯一能挡住「以后有人加一个 `create` 忘了接逃逸判定」的机制。

### R5 并发换 exe 会让结论失效

本轮所有实测都固定 `build/baseline/ekoc.exe` 并前后校验 sha256(§0.3)。
**实施者若图省事用工作区的 `interpreter/ekoc.exe`,结论随时作废** ——
本轮 `git status --porcelain` 就显示 `test/verify_escape_summary.py` 处于 **modified**,
说明 B1 线仍在动;而 `test/nogc_escape_return_array.eko` 在我调研途中从 86 行变成 109 行(§0.2)。

⇒ 固定副本时**把三个 MinGW DLL 一起复制**(§0.4),否则换台机器就 `0xC0000135`。

### R6 B2 会改动 `Compiler.hpp`(179 KB)与 `SemanticAnalyzer.hpp`(94 KB)

两个都是大文件、多线共用的热点。`EscapeSummary.hpp` 刻意不依赖它们(为了能独立 include),
**接线的方向一选错就会拉出循环依赖**。⇒ Step 3 之前必须与相关线约窗口。

---

## §5 本批改动清单

**代码改动:0 个文件。**
**`interpreter/**` 改动:0 个文件。**
**`.eko` 新建:0 个。** **`.expected` 新建 / 改动:0 个。**
**新建:1 个文件** —— `doc/b2-escape-analysis-plan.md`(本文)。

- 自建探针 `probe_align.cpp` / `probe_align2.cpp` / `probe_escape.cpp` 与全部临时 `.eko`
  在 `%TEMP%\opencode\b2probe\`,**不进仓库**。
- `cwd` = `ekolang`(硬约束 9);跑 `ekoc.exe` 只用 `build/baseline/` 固定副本(硬约束 2)。
- 自建 exe 编译前设 `$env:PATH = "C:\Environment\cpp\mingw64\bin;$env:PATH"`(管理层插播),
  运行前同样设(用了 `std::vector`/`std::string`,需要 `libstdc++-6.dll`)。
- **未碰** `test/run_all_expected.py`、`tools/ci_check.py`、任何 `interpreter/**`、
  任何不是分配给我的 `.eko` / `.expected`。
- **未执行任何 git 写操作**(`git status --porcelain` 只读)。
- 临时 `.eko` 全部**不含 `import`**,因此不需要 `test/lib/` 邻居(硬约束 8 对本批不适用);
  跑仓库里既有用例时 cwd 是 `ekolang` 且 `test/lib/` 就在 `test/` 下,自然满足。

---

## §6 本批**没有**验证的(不写「预计可行」)

| # | 未验证项 | 为什么验不了 |
|---|---|---|
| 1 | B2 落地后 13 例阶段 B 的真实 stdout / `objects_alive` 数值 | B2 未落地。**只给出「今天实测是 N、且两模式零区分度」这个事实**,不预测 K |
| 2 | 栈分配对象是否计入 `objects_alive` | **取决于 B2 的设计决定**(Step 0),我只核实了机制:它由 `registerObject` 驱动,走裸 `new` 的三处(Upvalue/Function/Closure)今天就不计数 |
| 3 | `EscapeSummary` 重建后的全量数据 | `build/agent-b01/` 不存在,`verify_escape_summary.py` 要 copytree + 编译插桩版 ekoc(数分钟),且对照物是会被并发替换的工作区 exe ⇒ 本批只做了等价的小探针(§1.2),**没有复现 b01 的 118 用例数据** |
| 4 | 多层 upvalue 链修好后是否真的正确 | 需要改 `Compiler.hpp`(B2/编译器线的地盘),本批只读码 + 实测现象,未改 |
| 5 | `make(chan T, 0)`(无缓冲)是否可用 | 只实测过 `make(chan T, size>0)`;本批未碰 channel |
| 6 | native 后端能否带逃逸分析 | `CHANGE…md` §2.7 的 3 项硬阻塞(native 内存独立 `new`、对象布局字段顺序相反、无 `marked` 字段)未动 |
| 7 | Step 2 三种传递方案的哪一种更优 | 需要改 `VMOptimized.hpp` 的 24 个 handler 才能比较,超出只读范围 |
| 8 | §3.3 第 2 行(闭包逃逸)补齐后长什么样 | **本语言不可表达**(§2.6),连「写一条测它的用例」都做不到 |
| 9 | 现有 76 个门禁用例在 B2 落地后是否仍全绿 | B2 未落地;且 §0.2 说明用例数是移动靶,任何写死的数字都会过期 |

---

## §7 给实施者的一页纸摘要

1. **算法已经有了,别重写。** `EscapeSummary.hpp` 70 KB,实测零 include。`b01-escape-summary.md` §7 自己写了「没接流水线」。
2. **B2 的第一个算法动作是把摘要「消费」成分配点表**,不是扩展摘要 —— 粒度不同(§2.2)。
3. **先定 oracle 语义(一句话),再做通道。** `objects_alive` 是唯一能抓住「全判逃逸」的判据,
   差分抓不到(§3.2-2)。
4. **§4.4 的「循环体复用栈空间」需要 liveness,摘要给不出** —— 它是另一个分析(§2.3)。
5. **24 个创建点硬编码在 VM handler 里**,map 甚至没有专属 opcode。
   交付时附完整清单 + 条数断言(§4 R4)。
6. **`Value` 零标记位**,`sizeof(Value)==16`、余量 4 bit。接栈分配前必须先做(§1.6)。
7. **那道「局部对象存进返回 map」的编译期检查,前提在今天是假的** ——
   它今天拒绝能跑对的程序。不要放宽它,**把它当成 B2 的验收标准**(§2.1a)。
8. **13 例阶段 B 里,2 例闭包用例与 B2 无关**,应移交编译器前端线(§3.4)。
9. **stdout 正确性断言今天就该写**,它们是 B2 的回归网;
   只有「放置」断言需要等。只写 stdout 断言的阶段 B 用例,
   **B2 永远不落地也会全绿** —— 那是假防线(§2.1 结论)。
10. **V4 应当关闭**:`ArenaAllocator.hpp:189` 现在是 `b = next;`,不是指针比较;
    对齐实测 GCD=0xF0 已满足(§4 R1)。
